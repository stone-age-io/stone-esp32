// The puppet: does what the Go tests in tests/qemu tell it to over the serial
// console, and prints what happened. It writes NVS the way provisioning does,
// then reads it back with stone_config_from_nvs(), so the tests go through
// real NVS. Copied from nats-esp32's puppet; the commands are this layer's.
//
// Commands, one per line, fields separated by spaces. Values are base64.
//
//   nvs <key> <b64 value>      set a string in NVS namespace "stone"
//   nvsclear                   erase the namespace
//   dns <ip>                   the resolver, for a server given by name
//   platform <b64 url> <b64 identity> <b64 password> <b64 ca>
//                              (- for an empty field)
//                              stone_platform_bootstrap(), with the code from
//                              NVS if set; stores the code and the creds in NVS
//                              -> @ok <code>  or  @err <why>
//   hasseed                    -> @ok yes|no: NVS key stone/seed is set
//   start                      stone_config_from_nvs(), then StoneThing::start()
//                              -> @ok  or  @err <why>
//   creds <b64 .creds>         StoneThing::set_creds() -> @ok, or @err
//   publish <suffix> <b64 data>
//   report <prop> <b64 json>   -> @ok, or @err for a prop that is not a KV key
//   desired <prop> <1|0>       before start: accept (1) or refuse (0) its values
//   command <name>             before start: a command that answers with its request
//   watchdog <seconds>         before start: restart after this long disconnected
//                              (0, the puppet's default, turns it off)
//   flush                      (PING/PONG with the server)
//   disconnect                 (stays closed)
//   stat                       -> @ok heap_free=<n> sockets=<n>
//
// Replies (lines starting with @, everything else is log output):
//   @ready                     boot finished, network up
//   @ok [...]  /  @err <reason>
//   @event connected           (thing.on_connect)
//   @event disconnected <reason>
//   @event authrefused         (thing.on_auth_refused: the server refused the credential)
//   @event desired <prop> <b64 value, or - when deleted>

#include <fcntl.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <string>
#include <vector>

#include "driver/uart.h"
#include "driver/uart_vfs.h"
#include "esp_event.h"
#include "esp_log.h"
#include "esp_netif.h"
#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "lwip/sockets.h"
#include "mbedtls/base64.h"
#include "nvs_flash.h"
#include "protocol_examples_common.h"
#include "stone_esp32.h"

static const size_t LINE_MAX_LEN = 12288;

static QueueHandle_t lines;  // char* lines from the serial reader task
static StoneThing* thing = NULL;

// Off unless a scenario asks for it: the library's own default is ten
// minutes, longer than any test runs.
static uint32_t watchdog_s = 0;

struct DesiredReg { std::string prop; bool accept; };
static std::vector<DesiredReg> desired_regs;  // applied by the next start
static std::vector<std::string> command_regs;  // likewise

// ---------- output ----------

// One protocol line, written whole: the client task logs too.
static SemaphoreHandle_t out_lock = NULL;  // made first thing in app_main
static void out(const char* fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    int n = vsnprintf(NULL, 0, fmt, ap);
    va_end(ap);
    if (n < 0) return;
    char* line = (char*)malloc(n + 2);
    if (line == NULL) return;
    va_start(ap, fmt);
    vsnprintf(line, n + 1, fmt, ap);
    va_end(ap);
    line[n] = '\n';
    line[n + 1] = '\0';
    xSemaphoreTake(out_lock, portMAX_DELAY);
    fputs(line, stdout);
    fflush(stdout);
    xSemaphoreGive(out_lock);
    free(line);
}

// Decoded base64 as a NUL-terminated string, or NULL. Caller frees.
static char* unb64(const char* in) {
    size_t olen = 0;
    size_t inlen = strlen(in);
    mbedtls_base64_decode(NULL, 0, &olen, (const unsigned char*)in, inlen);
    char* buf = (char*)malloc(olen + 1);
    if (mbedtls_base64_decode((unsigned char*)buf, olen + 1, &olen, (const unsigned char*)in, inlen) != 0) {
        free(buf);
        return NULL;
    }
    buf[olen] = '\0';
    return buf;
}

static int open_sockets() {
    int n = 0;
    for (int fd = LWIP_SOCKET_OFFSET; fd < LWIP_SOCKET_OFFSET + CONFIG_LWIP_MAX_SOCKETS; fd++) {
        if (fcntl(fd, F_GETFL, 0) >= 0) n++;
    }
    return n;
}

// ---------- commands ----------

static void cmd_nvs(char* args) {
    char* key = strtok(args, " ");
    char* value64 = strtok(NULL, " ");
    if (key == NULL || value64 == NULL) { out("@err usage"); return; }
    char* value = unb64(value64);
    if (value == NULL) { out("@err base64"); return; }
    nvs_handle_t h;
    esp_err_t err = nvs_open("stone", NVS_READWRITE, &h);
    if (err == ESP_OK) {
        err = nvs_set_str(h, key, value);
        if (err == ESP_OK) err = nvs_commit(h);
        nvs_close(h);
    }
    free(value);
    if (err == ESP_OK) out("@ok");
    else out("@err %s", esp_err_to_name(err));
}

static void cmd_nvsclear() {
    nvs_handle_t h;
    if (nvs_open("stone", NVS_READWRITE, &h) == ESP_OK) {
        nvs_erase_all(h);
        nvs_commit(h);
        nvs_close(h);
    }
    out("@ok");
}

// The NVS string for key, or "" when it is not set.
static std::string nvs_get(const char* key) {
    std::string value;
    nvs_handle_t h;
    if (nvs_open("stone", NVS_READONLY, &h) != ESP_OK) return value;
    size_t len = 0;
    if (nvs_get_str(h, key, NULL, &len) == ESP_OK && len > 0) {
        value.resize(len);
        if (nvs_get_str(h, key, &value[0], &len) == ESP_OK) value.resize(len - 1);
        else value.clear();
    }
    nvs_close(h);
    return value;
}

static void cmd_platform(char* args) {
    char* f[4];
    f[0] = strtok(args, " ");
    for (int i = 1; i < 4; i++) f[i] = strtok(NULL, " ");
    if (f[3] == NULL) { out("@err usage"); return; }
    char* v[4] = {};
    for (int i = 0; i < 4; i++) {
        if (strcmp(f[i], "-") == 0) v[i] = strdup("");
        else v[i] = unb64(f[i]);
    }
    if (v[0] == NULL || v[1] == NULL || v[2] == NULL || v[3] == NULL) {
        for (int i = 0; i < 4; i++) free(v[i]);
        out("@err base64");
        return;
    }
    StonePlatform p;
    p.url = v[0];
    p.identity = v[1];
    p.password = v[2];
    p.ca = v[3];
    for (int i = 0; i < 4; i++) free(v[i]);

    StoneConfig config;
    config.code = nvs_get("code");
    const char* error = NULL;
    if (!stone_platform_bootstrap(p, &config, &error)) {
        out("@err %s", error);
        return;
    }
    nvs_handle_t h;
    esp_err_t err = nvs_open("stone", NVS_READWRITE, &h);
    if (err == ESP_OK) {
        err = nvs_set_str(h, "code", config.code.c_str());
        if (err == ESP_OK) err = nvs_set_str(h, "creds", config.creds.c_str());
        if (err == ESP_OK) err = nvs_commit(h);
        nvs_close(h);
    }
    if (err == ESP_OK) out("@ok %s", config.code.c_str());
    else out("@err %s", esp_err_to_name(err));
}

static void cmd_dns(char* args) {
    char* ip = strtok(args, " ");
    if (ip == NULL) { out("@err usage"); return; }
    esp_netif_dns_info_t dns = {};
    dns.ip.type = ESP_IPADDR_TYPE_V4;
    dns.ip.u_addr.ip4.addr = esp_ip4addr_aton(ip);
    esp_netif_set_dns_info(get_example_netif(), ESP_NETIF_DNS_MAIN, &dns);
    out("@ok");
}

static void cmd_start() {
    StoneConfig config;
    const char* error = NULL;
    if (!stone_config_from_nvs(&config, &error)) {
        out("@err %s", error);
        return;
    }
    delete thing;
    thing = new StoneThing(config);
    thing->restart_after_disconnected_s = watchdog_s;
    thing->on_connect = []() { out("@event connected"); };
    thing->on_disconnect = [](nats_disconnect_reason_t reason, const char*) {
        out("@event disconnected %s", NATS::disconnect_reason_string(reason));
    };
    thing->on_auth_refused = [](const char*) { out("@event authrefused"); };
    for (auto& name : command_regs) {
        thing->add_command(name.c_str(), [](NATSServiceRequest& r) { r.respond(std::string(r.data(), r.size()).c_str()); });
    }
    for (auto& r : desired_regs) {
        std::string prop = r.prop;
        bool accept = r.accept;
        thing->on_desired(prop.c_str(), [prop, accept](const char* value) {
            if (value == NULL) {
                out("@event desired %s -", prop.c_str());
            } else {
                size_t olen = 0;
                mbedtls_base64_encode(NULL, 0, &olen, (const unsigned char*)value, strlen(value));
                std::string enc(olen, '\0');
                mbedtls_base64_encode((unsigned char*)&enc[0], olen, &olen, (const unsigned char*)value, strlen(value));
                enc.resize(olen);
                out("@event desired %s %s", prop.c_str(), enc.empty() ? "-" : enc.c_str());
            }
            return accept;
        });
    }
    bool ok = thing->start();
    if (ok) out("@ok");
    else out("@err %s", thing->error());
}

static void cmd_creds(char* args) {
    char* creds64 = strtok(args, " ");
    if (thing == NULL || creds64 == NULL) { out("@err usage"); return; }
    char* creds = unb64(creds64);
    if (creds == NULL) { out("@err base64"); return; }
    bool ok = thing->set_creds(creds);
    NATSUtil::secure_zero(creds, strlen(creds));
    free(creds);
    if (ok) out("@ok");
    else out("@err creds");
}

static void cmd_publish(char* args) {
    char* suffix = strtok(args, " ");
    char* data64 = strtok(NULL, " ");
    if (thing == NULL || suffix == NULL || data64 == NULL) { out("@err usage"); return; }
    char* data = unb64(data64);
    if (data == NULL) { out("@err base64"); return; }
    bool ok = thing->publish(suffix, data);
    free(data);
    if (ok) out("@ok");
    else out("@err publish");
}

static void cmd_report(char* args) {
    char* prop = strtok(args, " ");
    char* json64 = strtok(NULL, " ");
    if (thing == NULL || prop == NULL || json64 == NULL) { out("@err usage"); return; }
    char* json = unb64(json64);
    if (json == NULL) { out("@err base64"); return; }
    bool ok = thing->report(prop, json);
    free(json);
    if (ok) out("@ok");
    else out("@err report");
}

static void cmd_command(char* args) {
    char* name = strtok(args, " ");
    if (name == NULL) { out("@err usage"); return; }
    command_regs.push_back(name);
    out("@ok");
}

static void cmd_desired(char* args) {
    char* prop = strtok(args, " ");
    char* accept = strtok(NULL, " ");
    if (prop == NULL || accept == NULL) { out("@err usage"); return; }
    desired_regs.push_back({prop, strcmp(accept, "1") == 0});
    out("@ok");
}

static void handle(char* line) {
    char* sp = strchr(line, ' ');
    char* args = sp ? sp + 1 : line + strlen(line);
    if (sp) *sp = '\0';

    if (strcmp(line, "nvs") == 0) cmd_nvs(args);
    else if (strcmp(line, "nvsclear") == 0) cmd_nvsclear();
    else if (strcmp(line, "dns") == 0) cmd_dns(args);
    else if (strcmp(line, "platform") == 0) cmd_platform(args);
    else if (strcmp(line, "hasseed") == 0) out("@ok %s", nvs_get("seed").empty() ? "no" : "yes");
    else if (strcmp(line, "start") == 0) cmd_start();
    else if (strcmp(line, "publish") == 0) cmd_publish(args);
    else if (strcmp(line, "creds") == 0) cmd_creds(args);
    else if (strcmp(line, "report") == 0) cmd_report(args);
    else if (strcmp(line, "desired") == 0) cmd_desired(args);
    else if (strcmp(line, "command") == 0) cmd_command(args);
    else if (strcmp(line, "watchdog") == 0) {
        if (args == NULL) out("@err usage");
        else { watchdog_s = (uint32_t)strtoul(args, NULL, 10); out("@ok"); }
    }
    else if (strcmp(line, "flush") == 0) {
        if (thing && thing->nats() && thing->nats()->flush(5000)) out("@ok");
        else out("@err flush");
    }
    else if (strcmp(line, "disconnect") == 0) {
        if (thing && thing->nats()) thing->nats()->disconnect();
        out("@ok");
    }
    else if (strcmp(line, "stat") == 0) {
        out("@ok heap_free=%u sockets=%d", (unsigned)esp_get_free_heap_size(), open_sockets());
    }
    else out("@err unknown command %s", line);
}

// ---------- tasks ----------

static void serial_reader(void*) {
    static char buf[LINE_MAX_LEN];
    for (;;) {
        if (fgets(buf, sizeof(buf), stdin) == NULL) {
            vTaskDelay(pdMS_TO_TICKS(10));
            continue;
        }
        buf[strcspn(buf, "\r\n")] = '\0';
        if (buf[0] == '\0') continue;
        char* line = strdup(buf);
        xQueueSend(lines, &line, portMAX_DELAY);
    }
}

extern "C" void app_main(void) {
    out_lock = xSemaphoreCreateMutex();
    // Blocking line input on the console UART.
    ESP_ERROR_CHECK(uart_driver_install((uart_port_t)CONFIG_ESP_CONSOLE_UART_NUM, 4096, 0, 0, NULL, 0));
    uart_vfs_dev_use_driver(CONFIG_ESP_CONSOLE_UART_NUM);
    uart_vfs_dev_port_set_rx_line_endings(CONFIG_ESP_CONSOLE_UART_NUM, ESP_LINE_ENDINGS_LF);
    setvbuf(stdin, NULL, _IONBF, 0);

    ESP_ERROR_CHECK(nvs_flash_init());
    ESP_ERROR_CHECK(esp_netif_init());
    ESP_ERROR_CHECK(esp_event_loop_create_default());
    ESP_ERROR_CHECK(example_connect());

    lines = xQueueCreate(8, sizeof(char*));
    xTaskCreate(serial_reader, "serial", 4096, NULL, 5, NULL);
    out("@ready");

    for (;;) {
        char* line;
        if (xQueueReceive(lines, &line, portMAX_DELAY) == pdTRUE) {
            handle(line);
            free(line);
        }
    }
}
