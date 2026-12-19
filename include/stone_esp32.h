#ifndef STONE_ESP32_H
#define STONE_ESP32_H

/**
 * @file stone_esp32.h
 * @brief An ESP32 as a Thing on the Stone Age platform, over nats-esp32
 *
 * The platform's conventions for a Thing, and nothing else: its identity
 * from NVS, events under its subject prefix, its reported state in the twin,
 * desired state from the twin, echoed when accepted, and its commands and
 * health as a NATS micro service. Anything this layer does not do, the
 * application does with the client itself: thing.nats().
 *
 * The plan: plans/esp32-platform-layer.md in the platform repo.
 */

#include <ctype.h>
#include <stdlib.h>
#include <string.h>

#include <functional>
#include <map>
#include <string>
#include <vector>

#include "bootloader_random.h"
#include "esp_app_desc.h"
#include "esp_crt_bundle.h"
#include "esp_http_client.h"
#include "esp_log.h"
#include "esp_system.h"
#include "esp_timer.h"
#include "esp_wifi.h"
#include "espidf_nats.h"
#include "espidf_nats/service.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "nvs.h"

/** This layer's version, which is also its micro service's version. */
#define STONE_ESP32_VERSION "0.3.2"

/** The micro service every Thing runs; the agent's is "stone-agent". */
#define STONE_ESP32_SERVICE "stone-esp32"

/**
 * Who this device is on the platform. stone_config_from_nvs() fills it from
 * NVS namespace "stone", or the application fills it itself.
 */
struct StoneConfig {
    std::string creds;    // the Thing's .creds file, as the console downloads it
    std::string code;     // the Thing's code, e.g. "S01"
    std::string prefix;   // its resolved subject prefix, e.g. "sensor.S01"
    std::string servers;  // comma-separated URLs: nats://, tls://, ws:// or wss://host:port[/path]
    std::string ca;       // optional PEM CA for tls:// and wss://; without it, ESP-IDF's certificate bundle
};

namespace stone_detail {

// One NVS string. Absent is not an error here: the caller decides.
inline esp_err_t get_str(nvs_handle_t h, const char* key, std::string& out) {
    size_t len = 0;
    esp_err_t err = nvs_get_str(h, key, NULL, &len);
    if (err != ESP_OK) return err;
    out.assign(len, '\0');
    err = nvs_get_str(h, key, &out[0], &len);
    if (err == ESP_OK) out.resize(len > 0 ? len - 1 : 0);  // len counts the NUL
    return err;
}

// A twin property name: KV key characters, dot-separated, no empty part.
inline bool valid_prop(const char* p) {
    if (p == NULL || p[0] == '\0' || p[0] == '.') return false;
    char prev = '\0';
    for (const char* c = p; *c; c++) {
        bool ok = (*c >= 'a' && *c <= 'z') || (*c >= 'A' && *c <= 'Z') || (*c >= '0' && *c <= '9') ||
                  *c == '-' || *c == '_' || *c == '/' || *c == '=' || *c == '.';
        if (!ok || (*c == '.' && prev == '.')) return false;
        prev = *c;
    }
    return prev != '.';
}

// Overwrites a string's bytes before it goes, for the credential.
inline void scrub(std::string& s) {
    if (!s.empty()) NATSUtil::secure_zero(&s[0], s.size());
    s.clear();
}

// Parses "nats://a:4222,tls://b:4222", or "wss://host[:443][/path]". Every
// URL has the same scheme, because the transport and TLS are one setting
// for the whole client. A ws:// or wss:// URL may carry the path Caddy or
// another proxy routes on; without one it is "/", as a browser dials. On
// failure *error says why (a static string).
inline bool parse_servers(const std::string& s, std::vector<std::string>& hosts, std::vector<int>& ports,
                          std::vector<std::string>& paths, bool& tls, bool& websocket, const char** error) {
    size_t start = 0;
    int scheme = -1;  // 0 nats, 1 tls, 2 ws, 3 wss
    while (start <= s.size()) {
        size_t end = s.find(',', start);
        if (end == std::string::npos) end = s.size();
        std::string url = s.substr(start, end - start);
        start = end + 1;
        while (!url.empty() && url[0] == ' ') url.erase(0, 1);
        while (!url.empty() && url.back() == ' ') url.pop_back();
        if (url.empty()) continue;

        int this_scheme;
        int default_port;
        if (url.compare(0, 7, "nats://") == 0) { this_scheme = 0; default_port = 4222; url.erase(0, 7); }
        else if (url.compare(0, 6, "tls://") == 0) { this_scheme = 1; default_port = 4222; url.erase(0, 6); }
        else if (url.compare(0, 5, "ws://") == 0) { this_scheme = 2; default_port = 80; url.erase(0, 5); }
        else if (url.compare(0, 6, "wss://") == 0) { this_scheme = 3; default_port = 443; url.erase(0, 6); }
        else { *error = "a server URL must start nats://, tls://, ws:// or wss://"; return false; }
        if (scheme != -1 && scheme != this_scheme) { *error = "server URLs mix schemes"; return false; }
        scheme = this_scheme;

        // The path, before the port: a host name never holds a slash.
        std::string path = "/";
        size_t slash = url.find('/');
        if (slash != std::string::npos) {
            path = url.substr(slash);
            url.erase(slash);
        }

        int port = default_port;
        size_t colon = url.rfind(':');
        if (colon != std::string::npos) {
            port = atoi(url.c_str() + colon + 1);
            url.erase(colon);
        }
        if (url.empty() || port < 1 || port > 65535) { *error = "a server URL has no host or a bad port"; return false; }
        hosts.push_back(url);
        ports.push_back(port);
        paths.push_back(path);
    }
    if (hosts.empty()) { *error = "no server URLs"; return false; }
    tls = scheme == 1 || scheme == 3;
    websocket = scheme == 2 || scheme == 3;
    return true;
}

// A Thing's code: one subject token, and one token of a twin key.
inline bool valid_code(const std::string& c) {
    return valid_prop(c.c_str()) && c.find('.') == std::string::npos;
}

// A subject prefix: dot-separated tokens, none empty, no wildcard, no space.
inline bool valid_prefix(const std::string& p) {
    if (p.empty() || p.front() == '.' || p.back() == '.' || p.find("..") != std::string::npos) return false;
    for (char c : p) {
        if (c <= ' ' || c == 0x7f || c == '*' || c == '>') return false;
    }
    return true;
}

// One NVS string, or erases the key when value is empty. Does not commit.
inline esp_err_t put_str(nvs_handle_t h, const char* key, const std::string& value) {
    if (value.empty()) {
        esp_err_t err = nvs_erase_key(h, key);
        return err == ESP_ERR_NVS_NOT_FOUND ? ESP_OK : err;
    }
    return nvs_set_str(h, key, value.c_str());
}

}  // namespace stone_detail

/**
 * Reads NVS namespace "stone": keys creds, code, prefix and servers, and
 * optionally ca. The application calls nvs_flash_init() first. On failure
 * returns false and says why in *error (a static string).
 */
inline bool stone_config_from_nvs(StoneConfig* out, const char** error) {
    static const char* const required[] = {"creds", "code", "prefix", "servers"};
    std::string* fields[] = {&out->creds, &out->code, &out->prefix, &out->servers};
    nvs_handle_t h;
    if (nvs_open("stone", NVS_READONLY, &h) != ESP_OK) {
        *error = "NVS namespace stone is missing: nothing was provisioned";
        return false;
    }
    bool ok = true;
    for (int i = 0; i < 4 && ok; i++) {
        if (stone_detail::get_str(h, required[i], *fields[i]) != ESP_OK || fields[i]->empty()) {
            static char msg[48];
            snprintf(msg, sizeof(msg), "NVS key stone/%s is missing", required[i]);
            *error = msg;
            ok = false;
        }
    }
    if (ok) stone_detail::get_str(h, "ca", out->ca);  // optional
    nvs_close(h);
    if (!ok) stone_detail::scrub(out->creds);
    return ok;
}

/**
 * Checks a config without connecting: creds, code, prefix and servers are
 * there, the code and the prefix can be subjects, the server URLs parse, and
 * creds holds both parts of a .creds file. start() still checks the JWT and
 * the seed themselves. On failure returns false and says why in *error (a
 * static string).
 */
inline bool stone_config_check(const StoneConfig& c, const char** error) {
    if (c.code.empty()) { *error = "the code is missing"; return false; }
    if (!stone_detail::valid_code(c.code)) {
        *error = "a code holds letters, digits, -, _, / and =";
        return false;
    }
    if (c.prefix.empty()) { *error = "the prefix is missing"; return false; }
    if (!stone_detail::valid_prefix(c.prefix)) {
        *error = "the prefix is not a subject: dot-separated tokens, no spaces, no * or >";
        return false;
    }
    if (c.servers.empty()) { *error = "the servers are missing"; return false; }
    std::vector<std::string> hosts, paths;
    std::vector<int> ports;
    bool tls, websocket;
    if (!stone_detail::parse_servers(c.servers, hosts, ports, paths, tls, websocket, error)) return false;
    if (c.creds.empty()) { *error = "the .creds file is missing"; return false; }
    if (c.creds.find("BEGIN NATS USER JWT") == std::string::npos ||
        c.creds.find("BEGIN USER NKEY SEED") == std::string::npos) {
        *error = "the .creds file does not hold a user JWT and NKey seed";
        return false;
    }
    if (!c.ca.empty() && c.ca.find("-----BEGIN CERTIFICATE-----") == std::string::npos) {
        *error = "the CA is not a PEM certificate";
        return false;
    }
    return true;
}

class StoneThing {
    StoneConfig config;
    NATS* client = NULL;
    const char* error_ = "";

    // The latest reported value per prop. Reported state is state, so on
    // every connect all of it is put again: a report made while offline is
    // sent then, with no tracking of what changed. report() runs on the
    // application's task and the resend on the client's, hence the lock.
    std::map<std::string, std::string> reported;
    SemaphoreHandle_t lock = xSemaphoreCreateMutex();

    std::string twin_key(const std::string& prop) const { return "thing." + config.code + "." + prop; }

    void put_reported(const std::string& prop, const std::string& json) {
        // The ack is not waited for: the next connect puts it again anyway.
        client->kv_put("twin", twin_key(prop).c_str(), json.c_str(), [](nats_msg_t) {});
    }

    // Desired-state handlers by prop, set before start() and only read after.
    std::map<std::string, std::function<bool(const char*)>> desired;
    int desired_watch = -1;

    // One desired value, from the watch or a get, for a registered prop.
    void deliver(const std::string& prop, nats_msg_t m) {
        auto it = desired.find(prop);
        if (it == desired.end()) return;
        if (m.status != 0) return;  // 404: never set; anything else: no answer
        char op[8];
        if (NATSHeaders::get(m.headers, m.header_size, "KV-Operation", op, sizeof(op))) {
            it->second(NULL);  // DEL or PURGE: the operator removed it
            return;
        }
        std::string value(m.data != NULL ? m.data : "", m.size);
        if (it->second(value.c_str())) report(prop.c_str(), value.c_str());  // the echo
    }

    // Commands by name, set before start() and only read after. The service
    // is made on the first connect: the client restores its subscriptions
    // after a reconnect.
    std::vector<std::pair<std::string, nats_service_handler_t>> commands;
    NATSService* service = NULL;

    // The last disconnect, for health. Both written and read on the client's task.
    bool disconnected_once = false;
    nats_disconnect_reason_t last_reason = NATS_DISCONNECT_NETWORK;
    std::string last_text;

    // The watchdog. last_up_us is when the connection was last seen standing:
    // the timer refreshes it while connected, so the gap is the time down.
    volatile int64_t last_up_us = 0;
    esp_timer_handle_t watchdog = NULL;

    static void watchdog_tick(void* arg) { static_cast<StoneThing*>(arg)->check_connection(); }

    // An access point can keep a station associated and stop carrying its
    // traffic. No disconnect event arrives, so nothing re-runs DHCP, and the
    // client goes on retrying a name it can no longer resolve for as long as
    // it is left alone. Nothing short of a restart is known to clear that.
    void check_connection() {
        if (client != NULL && client->connected) {
            last_up_us = esp_timer_get_time();
            return;
        }
        if (restart_after_disconnected_s == 0) return;
        int64_t down_s = (esp_timer_get_time() - last_up_us) / 1000000;
        if (down_s < (int64_t)restart_after_disconnected_s) return;
        ESP_LOGE("stone", "disconnected for %ds: restarting", (int)down_s);
        // The reason has to reach the console, or a device in the field comes
        // back with nothing to say why. USB Serial/JTAG buffers, and
        // esp_restart() does not drain it.
        vTaskDelay(pdMS_TO_TICKS(100));
        esp_restart();
    }

    void start_service() {
        service = new NATSService(client, STONE_ESP32_SERVICE, STONE_ESP32_VERSION, "Stone Age ESP32 commands");
        service->add_metadata("code", config.code.c_str());
        // No queue group, as the agent: two devices with one code both
        // answer, and $SRV.PING shows both.
        NATSServiceGroup cmd = service->group((config.prefix + ".cmd").c_str(), "");
        cmd.add_endpoint("health", [this](NATSServiceRequest& r) { health(r); });
        for (auto& c : commands) cmd.add_endpoint(c.first.c_str(), c.second);
        service->start();
    }

    // Go's Duration.String() rounded to the second, as the agent's uptime.
    static std::string go_duration(int64_t s) {
        char buf[32];
        if (s >= 3600) snprintf(buf, sizeof(buf), "%dh%dm%ds", (int)(s / 3600), (int)(s % 3600 / 60), (int)(s % 60));
        else if (s >= 60) snprintf(buf, sizeof(buf), "%dm%ds", (int)(s / 60), (int)(s % 60));
        else snprintf(buf, sizeof(buf), "%ds", (int)s);
        return buf;
    }

    static void add_check(cJSON* checks, const char* name, const char* state, const std::string& detail, const char* fix) {
        cJSON* c = cJSON_CreateObject();
        cJSON_AddStringToObject(c, "name", name);
        cJSON_AddStringToObject(c, "state", state);
        if (!detail.empty()) cJSON_AddStringToObject(c, "detail", detail.c_str());
        if (fix != NULL) cJSON_AddStringToObject(c, "fix", fix);
        cJSON_AddItemToArray(checks, c);
    }

    // <prefix>.cmd.health: the agent's report shape, with a fixed set of
    // checks, sorted by name as the agent sorts them. None fails, so ready
    // is always true: a device that can answer is up.
    void health(NATSServiceRequest& r) {
        char d[160];
        const char* worst = "ok";
        cJSON* checks = cJSON_CreateArray();

        uint32_t free_heap = esp_get_free_heap_size(), lowest = esp_get_minimum_free_heap_size();
        snprintf(d, sizeof(d), "%u bytes free, lowest %u", (unsigned)free_heap, (unsigned)lowest);
        if (lowest < 16384) {
            worst = "warn";
            add_check(checks, "heap", "warn", d, "The heap came within 16 KB of running out: look for a leak, or use smaller buffers.");
        } else {
            add_check(checks, "heap", "ok", d, NULL);
        }

        std::string detail = std::to_string(client->get_metrics().reconnections) + " reconnections";
        if (disconnected_once) {
            detail += std::string(", last disconnect: ") + NATS::disconnect_reason_string(last_reason);
            if (!last_text.empty()) detail += " (" + last_text + ")";
        }
        if (disconnected_once && last_reason == NATS_DISCONNECT_AUTH) {
            worst = "warn";
            add_check(checks, "nats", "warn", detail, "The server refused the credential before it was accepted again: check the Thing's .creds in the console.");
        } else {
            add_check(checks, "nats", "ok", detail, NULL);
        }

        wifi_ap_record_t ap;
        if (esp_wifi_sta_get_ap_info(&ap) != ESP_OK) {
            add_check(checks, "wifi", "skipped", "not on Wi-Fi", NULL);
        } else {
            snprintf(d, sizeof(d), "RSSI %d dBm", ap.rssi);
            if (ap.rssi < -80) {
                worst = "warn";
                add_check(checks, "wifi", "warn", d, "The signal is weak: move the device or the access point.");
            } else {
                add_check(checks, "wifi", "ok", d, NULL);
            }
        }

        cJSON* rep = cJSON_CreateObject();
        cJSON_AddBoolToObject(rep, "ready", true);
        cJSON_AddStringToObject(rep, "state", worst);
        cJSON_AddStringToObject(rep, "version", esp_app_get_description()->version);
        cJSON_AddStringToObject(rep, "uptime", go_duration(esp_timer_get_time() / 1000000).c_str());
        cJSON_AddItemToObject(rep, "checks", checks);
        char* json = cJSON_PrintUnformatted(rep);
        cJSON_Delete(rep);
        if (json != NULL) {
            r.respond(json);
            cJSON_free(json);
        }
    }

    // On the client's task, once the server has accepted the connection.
    void connected() {
        xSemaphoreTake(lock, portMAX_DELAY);
        std::map<std::string, std::string> all = reported;
        xSemaphoreGive(lock);
        for (auto& kv : all) put_reported(kv.first, kv.second);

        if (!desired.empty()) {
            // Watch first, then read: a write between the two is seen by the
            // watch, and a duplicate is harmless. The client restores the
            // watch after a reconnect; the reads are done every time, for
            // what changed while the device was away.
            std::string prefix = "$KV.twin_desired." + twin_key("");
            if (desired_watch < 0) {
                desired_watch = client->kv_watch("twin_desired", (twin_key("") + ">").c_str(), [this, prefix](nats_msg_t m) {
                    if (strncmp(m.subject, prefix.c_str(), prefix.size()) == 0) deliver(m.subject + prefix.size(), m);
                });
            }
            for (auto& d : desired) {
                std::string prop = d.first;
                client->kv_get("twin_desired", twin_key(prop).c_str(), [this, prop](nats_msg_t m) { deliver(prop, m); });
            }
        }
        if (service == NULL) start_service();
        if (on_connect) on_connect();
    }

    bool parse_servers(std::vector<std::string>& hosts, std::vector<int>& ports,
                       std::vector<std::string>& paths, bool& tls, bool& websocket) {
        return stone_detail::parse_servers(config.servers, hosts, ports, paths, tls, websocket, &error_);
    }

public:
    explicit StoneThing(const StoneConfig& c) : config(c) {}
    ~StoneThing() {
        if (watchdog != NULL) {
            esp_timer_stop(watchdog);
            esp_timer_delete(watchdog);
        }
        delete service;
        delete client;
        stone_detail::scrub(config.creds);
        vSemaphoreDelete(lock);
    }

    /**
     * Called on the client's task each time the connection comes up, after
     * the reported state has been put again. Set it before start(). The
     * layer owns the client's own on_connect: do not set that one.
     */
    std::function<void()> on_connect;

    /**
     * Called on the client's task each time the connection ends, and why.
     * Set it before start(). The layer owns the client's own on_disconnect.
     */
    std::function<void(nats_disconnect_reason_t, const char*)> on_disconnect;

    /**
     * Called on the client's task when the server refuses the credential:
     * expired, revoked, or not valid ("Authorization Violation", "User
     * Authentication Expired", ...), with the server's text. A device that
     * gets its credential from the platform signs in again and hands the new
     * one to set_creds(). Every refused attempt calls it, every few seconds
     * while the client retries, so limit what it starts. Set it before
     * start(). The layer owns the client's own on_error.
     */
    std::function<void(const char*)> on_auth_refused;

    /**
     * Replaces the credential, from any task, while connected or not: the
     * next connection attempt uses it, and the client keeps retrying as it
     * does after any disconnect. False before start(), or if the .creds file
     * does not hold a JWT and a seed; the old credential then stays.
     */
    bool set_creds(const std::string& creds) {
        if (client == NULL) return false;
        return client->set_creds(creds.c_str());
    }

    /**
     * Restarts the device once it has been disconnected this many seconds;
     * 0 turns it off. Set it before start(). The default is ten minutes.
     *
     * This is for the outage the client cannot retry its way out of: an
     * access point that keeps the station associated while dropping its
     * traffic leaves the network stack holding addresses that no longer
     * work, and no amount of retrying resolves a name again. A restart
     * clears it in seconds, so a device in a ceiling does not wait for a
     * visit. It fires on a device that has never connected too.
     */
    uint32_t restart_after_disconnected_s = 600;
    StoneThing(const StoneThing&) = delete;
    StoneThing& operator=(const StoneThing&) = delete;

    /**
     * Builds the client from the config and connects. It returns false for a
     * config that cannot work (error() says why), or if it is not connected
     * within wait_ms. In that second case the client keeps trying on its own
     * task, as it does after any disconnect: call start() once.
     */
    bool start(unsigned long wait_ms = 15000) {
        if (client != NULL) { error_ = "already started"; return false; }
        std::vector<std::string> hosts;
        std::vector<int> ports;
        std::vector<std::string> paths;
        bool tls = false;
        bool websocket = false;
        if (!parse_servers(hosts, ports, paths, tls, websocket)) return false;

        std::vector<nats_server_t> list;
        for (size_t i = 0; i < hosts.size(); i++) {
            list.push_back({hosts[i].c_str(), ports[i],
                            websocket ? NATS_TRANSPORT_WEBSOCKET : NATS_TRANSPORT_TCP,
                            websocket ? paths[i].c_str() : NULL});
        }
        nats_tls_config_t tls_config = {};
        if (tls) {
            tls_config.enabled = true;
            if (!config.ca.empty()) {
                tls_config.ca_cert = config.ca.c_str();
                tls_config.ca_cert_len = config.ca.size() + 1;  // PEM: with the NUL
            } else {
                tls_config.crt_bundle_attach = (void*)esp_crt_bundle_attach;
            }
        }
        if (websocket) {
#ifdef CONFIG_ESP_WEBSOCKET_CLIENT_ENABLE
            // Owns its transport, so it cannot be built with new NATS().
            client = NATS::create_websocket(list.data(), list.size(), NULL, NULL, tls ? &tls_config : NULL);
            if (client == NULL) { error_ = "the WebSocket transport could not be created"; return false; }
#else
            error_ = "ws:// needs esp_websocket_client, which this build does not have";
            return false;
#endif
        } else {
            client = new NATS(list.data(), list.size(), NULL, NULL, tls ? &tls_config : NULL);  // copies what it keeps
        }
        client->on_connect = [this]() { connected(); };
        client->on_disconnect = [this](nats_disconnect_reason_t reason, const char* text) {
            disconnected_once = true;
            last_reason = reason;
            last_text = text != NULL ? text : "";
            if (on_disconnect) on_disconnect(reason, text);
        };
        client->on_error = [this](nats_error_code_t code, const char* text) {
            if (code == NATS_ERR_AUTH_FAILED && on_auth_refused) on_auth_refused(text != NULL ? text : "");
        };
        bool creds_ok = client->set_creds(config.creds.c_str());
        stone_detail::scrub(config.creds);  // the client holds its own copy
        if (!creds_ok) {
            error_ = "the .creds file does not hold a user JWT and NKey seed";
            delete client;
            client = NULL;
            return false;
        }
        // Replies to its own inbox, so a role can let it read only its own:
        // the README's NATS role.
        if (!client->set_inbox_prefix(("_INBOX_" + config.code).c_str())) {
            error_ = "the code cannot be part of a NATS subject";
            delete client;
            client = NULL;
            return false;
        }
        // Started before the first connect, not after it: a device that never
        // reaches the server at boot needs the watchdog as much as one that
        // loses it later.
        last_up_us = esp_timer_get_time();
        if (restart_after_disconnected_s > 0 && watchdog == NULL) {
            esp_timer_create_args_t args = {};
            args.callback = &watchdog_tick;
            args.arg = this;
            args.name = "stone_wd";
            // Half a minute is fine against ten; a setting shorter than the
            // tick would never come due, so a short one ticks faster. Only a
            // test sets a short one.
            uint64_t period_us = 30 * 1000000ULL;
            if (restart_after_disconnected_s < 60) {
                period_us = (uint64_t)restart_after_disconnected_s * 1000000ULL / 3;
                if (period_us < 500000ULL) period_us = 500000ULL;
            }
            if (esp_timer_create(&args, &watchdog) == ESP_OK) {
                esp_timer_start_periodic(watchdog, period_us);
            }
        }
        if (!client->connect(wait_ms)) {
            error_ = client->last_error_string();
            return false;
        }
        return true;
    }

    /** Publishes on <prefix>.<suffix>, e.g. "evt.door" -> sensor.S01.evt.door. */
    bool publish(const char* suffix, const char* data) {
        if (client == NULL || suffix == NULL || suffix[0] == '\0') return false;
        std::string subject = config.prefix + "." + suffix;
        client->publish(subject.c_str(), data);
        return true;
    }

    /**
     * Reported state: puts json in the twin bucket at thing.<code>.<prop>,
     * e.g. report("temp", "21.5"). Only this device writes that bucket's keys.
     * While disconnected the value is kept, and the latest one per prop is
     * sent on the next connect. False for a prop that is not a KV key.
     */
    bool report(const char* prop, const char* json) {
        if (!stone_detail::valid_prop(prop) || json == NULL) return false;
        // Store first, then send if connected: a connect that happens in
        // between finds it stored, so no report can fall between the two.
        xSemaphoreTake(lock, portMAX_DELAY);
        reported[prop] = json;
        xSemaphoreGive(lock);
        if (client != NULL && client->connected) put_reported(prop, json);
        return true;
    }

    /**
     * Desired state: cb gets the value operators set at thing.<code>.<prop>
     * in the twin_desired bucket, on every connect (what changed while away)
     * and whenever it changes. Return true to accept it: the layer echoes it
     * to the same key in twin, which is what the console compares to say
     * "differs". Return false to refuse it, and nothing is echoed. A deleted
     * key calls cb(NULL). Register before start(). cb runs on the client's
     * task: keep it short.
     *
     * Pair a desired key with an echo, never with a measurement: desired
     * "setpoint" echoes "setpoint", while the measured temperature is a
     * report() of its own.
     */
    bool on_desired(const char* prop, std::function<bool(const char*)> cb) {
        if (client != NULL || !stone_detail::valid_prop(prop) || !cb) return false;
        desired[prop] = cb;
        return true;
    }

    /**
     * A command: an endpoint of the Thing's micro service, on
     * <prefix>.cmd.<name>, e.g. "reboot" -> sensor.S01.cmd.reboot. cb
     * answers with r.respond() or r.respond_error(), on the client's task.
     * "health" is the layer's own. Register before start().
     */
    bool add_command(const char* name, nats_service_handler_t cb) {
        if (client != NULL || name == NULL || name[0] == '\0' || strcmp(name, "health") == 0 || !cb) return false;
        for (const char* p = name; *p; p++) {  // micro's rule for an endpoint name
            if (!isalnum((unsigned char)*p) && *p != '-' && *p != '_') return false;
        }
        commands.push_back({name, cb});
        return true;
    }

    /** The client, for anything this layer does not do. NULL before start(). */
    NATS* nats() { return client; }

    const char* code() const { return config.code.c_str(); }
    const char* prefix() const { return config.prefix.c_str(); }

    /** Why start() returned false. */
    const char* error() const { return error_; }
};

/**
 * The platform a Thing signs in to for its NATS credential: the agent's
 * nats.auth.type "platform" (agent/docs/credentials.md), on an ESP32.
 */
struct StonePlatform {
    std::string url;       // https://platform.example.com
    std::string identity;  // the Thing's login email
    std::string password;  // the Thing's password, printed once when it was made
    std::string ca;        // optional PEM CA for url; without it, ESP-IDF's certificate bundle
};

namespace stone_detail {

// The most of a platform answer read: a Thing record with its NATS identity
// holds a JWT and, when the platform holds the key, a .creds file.
static const size_t PLATFORM_MAX_REPLY = 16384;

// An answer can hold a token, a JWT or a .creds file, so it is scrubbed.
struct PlatformReply {
    int status = 0;
    std::string body;
    ~PlatformReply() { scrub(body); }
};

// A Thing's NATS identity, the fields of nats_users the bootstrap reads.
struct PlatformUser {
    bool found = false;
    bool device_key = false;
    std::string public_key, jwt, creds_file;
    ~PlatformUser() { scrub(creds_file); }
};

inline std::string json_str(const cJSON* o, const char* key) {
    const cJSON* v = cJSON_GetObjectItemCaseSensitive(o, key);
    return cJSON_IsString(v) && v->valuestring != NULL ? v->valuestring : "";
}

// Zeroes every string in a cJSON tree, then frees it: the tree can hold the
// password, the token or a credential.
inline void json_scrub(cJSON* j) {
    for (; j != NULL; j = j->next) {
        if (j->valuestring != NULL) NATSUtil::secure_zero(j->valuestring, strlen(j->valuestring));
        json_scrub(j->child);
    }
}
inline void json_delete_scrubbed(cJSON* j) {
    json_scrub(j);
    cJSON_Delete(j);
}

// cJSON's text for j, freed and zeroed, into a std::string the caller scrubs.
inline std::string json_print_scrubbed(cJSON* j) {
    std::string out;
    char* text = cJSON_PrintUnformatted(j);
    if (text != NULL) {
        out = text;
        NATSUtil::secure_zero(text, strlen(text));
        cJSON_free(text);
    }
    json_delete_scrubbed(j);
    return out;
}

inline void read_user(const cJSON* o, PlatformUser* u) {
    u->found = cJSON_IsObject(o);
    u->device_key = cJSON_IsTrue(cJSON_GetObjectItemCaseSensitive(o, "device_key"));
    u->public_key = json_str(o, "public_key");
    u->jwt = json_str(o, "jwt");
    scrub(u->creds_file);
    u->creds_file = json_str(o, "creds_file");
}

// "the platform answered HTTP <status>", for a status with nothing more to say.
inline const char* platform_status_error(int status) {
    static char msg[48];
    snprintf(msg, sizeof(msg), "the platform answered HTTP %d", status);
    return msg;
}

// One HTTPS request to base + path. True when an answer came, whatever its
// status; false when none did, and *error says why. No redirects: a platform
// that moves sends the Thing's password nowhere it was not given.
inline bool platform_request(const std::string& base, const std::string& ca, esp_http_client_method_t method,
                             const std::string& path, const std::string& token, const std::string& body,
                             PlatformReply* reply, const char** error) {
    std::string url = base + path;
    esp_http_client_config_t cfg = {};
    cfg.url = url.c_str();
    cfg.method = method;
    cfg.timeout_ms = 15000;
    cfg.buffer_size_tx = 1024;  // the request line and the token's header
    cfg.disable_auto_redirect = true;
    if (!ca.empty()) cfg.cert_pem = ca.c_str();
    else cfg.crt_bundle_attach = esp_crt_bundle_attach;
    esp_http_client_handle_t c = esp_http_client_init(&cfg);
    if (c == NULL) { *error = "the HTTP client could not be created"; return false; }
    if (!body.empty()) esp_http_client_set_header(c, "Content-Type", "application/json");
    if (!token.empty()) esp_http_client_set_header(c, "Authorization", token.c_str());  // PocketBase: no "Bearer"

    bool ok = false;
    if (esp_http_client_open(c, (int)body.size()) != ESP_OK) {
        *error = "the platform could not be reached";
    } else if (!body.empty() && esp_http_client_write(c, body.data(), (int)body.size()) != (int)body.size()) {
        *error = "the request to the platform could not be sent";
    } else if (esp_http_client_fetch_headers(c) < 0) {
        *error = "the platform did not answer";
    } else {
        reply->status = esp_http_client_get_status_code(c);
        char buf[512];
        ok = true;
        for (;;) {
            int n = esp_http_client_read(c, buf, sizeof(buf));
            if (n < 0) { *error = "the platform's answer broke off"; ok = false; break; }
            if (n == 0) break;
            if (reply->body.size() + (size_t)n > PLATFORM_MAX_REPLY) {
                *error = "the platform's answer is too large";
                ok = false;
                break;
            }
            reply->body.append(buf, (size_t)n);
        }
        NATSUtil::secure_zero(buf, sizeof(buf));
    }
    esp_http_client_close(c);
    esp_http_client_cleanup(c);
    return ok;
}

// A new user seed. esp_random() is a true RNG only while the radio is on;
// on Ethernet it is off, so the bootloader's entropy source stands in for
// the moment, which must not run alongside Wi-Fi.
inline bool new_user_seed(std::string* seed) {
    wifi_mode_t mode;
    bool radio = esp_wifi_get_mode(&mode) == ESP_OK && mode != WIFI_MODE_NULL;
    if (!radio) bootloader_random_enable();
    char buf[NATSNKeys::KEY_BUF_SIZE];
    bool ok = NATSNKeys::create_user_seed(buf, sizeof(buf));
    if (!radio) bootloader_random_disable();
    if (ok) seed->assign(buf);
    NATSUtil::secure_zero(buf, sizeof(buf));
    return ok;
}

// The device-held seed, in NVS key stone/seed.
inline bool store_seed(const std::string& seed) {
    nvs_handle_t h;
    if (nvs_open("stone", NVS_READWRITE, &h) != ESP_OK) return false;
    bool ok = put_str(h, "seed", seed) == ESP_OK && nvs_commit(h) == ESP_OK;
    nvs_close(h);
    return ok;
}
inline bool load_seed(std::string* seed) {
    nvs_handle_t h;
    if (nvs_open("stone", NVS_READONLY, &h) != ESP_OK) return false;
    bool ok = get_str(h, "seed", *seed) == ESP_OK && !seed->empty();
    nvs_close(h);
    return ok;
}

// The .creds file for a JWT and a seed, as Go's jwt.FormatUserConfig writes it.
inline std::string format_user_creds(const std::string& jwt, const std::string& seed) {
    return "-----BEGIN NATS USER JWT-----\n" + jwt +
           "\n------END NATS USER JWT------\n\n"
           "************************* IMPORTANT *************************\n"
           "NKEY Seed printed below can be used to sign and prove identity.\n"
           "NKEYs are sensitive and should be treated as secrets.\n\n"
           "-----BEGIN USER NKEY SEED-----\n" +
           seed +
           "\n------END USER NKEY SEED------\n\n"
           "*************************************************************\n";
}

}  // namespace stone_detail

/**
 * Gets the Thing's NATS credential from the platform, as the agent's first
 * boot does: signs in as the Thing, and takes the .creds the platform holds
 * or, for an identity made with device_key, enrolls a key this device makes.
 *
 * The rule for a device-held key is the agent's: if the platform has no key
 * for this Thing, make a new one, write it to NVS key stone/seed, then enroll
 * it with POST /api/me/keys. Never send again a key the platform dropped. If
 * the platform holds this device's key, use it; if it holds another, stop.
 *
 * config->code, if set, must be the code of the Thing that signs in. On
 * success config->code is that code and config->creds the credential, which
 * the caller stores (NVS key stone/creds, for stone_config_from_nvs()); the
 * prefix, the servers and the CA are the caller's. Blocks for up to three
 * HTTPS requests: call it from a task, after the network is up and
 * nvs_flash_init(). On failure returns false and says why in *error (a
 * static string); config is unchanged. *transient, if given, says whether
 * trying again later can help: the platform was not reached, or answered
 * 5xx or 429. Otherwise something must change first (a password, a key).
 */
inline bool stone_platform_bootstrap(const StonePlatform& p, StoneConfig* config, const char** error,
                                     bool* transient = nullptr) {
    using namespace stone_detail;
    bool again_ = false;
    if (transient == nullptr) transient = &again_;
    *transient = false;
    // No answer at all, or a server error or rate limit: worth another try.
    auto busy = [](int status) { return status >= 500 || status == 429; };
    if (p.url.compare(0, 8, "https://") != 0 || p.url.size() <= 8) {
        *error = "the platform URL must start https://";
        return false;
    }
    if (p.identity.empty() || p.password.empty()) {
        *error = "the Thing's email and password are both needed";
        return false;
    }
    std::string base = p.url;
    while (base.back() == '/') base.pop_back();

    // 1. Sign in, with the NATS identity expanded: the one call that carries it.
    cJSON* req = cJSON_CreateObject();
    cJSON_AddStringToObject(req, "identity", p.identity.c_str());
    cJSON_AddStringToObject(req, "password", p.password.c_str());
    std::string body = json_print_scrubbed(req);
    PlatformReply r;
    bool answered = platform_request(base, p.ca, HTTP_METHOD_POST,
                                     "/api/collections/things/auth-with-password?expand=nats_user", "", body, &r,
                                     error);
    scrub(body);
    if (!answered) { *transient = true; return false; }
    if (r.status == 400 || r.status == 401 || r.status == 403) {
        *error = "the platform refused the Thing's email or password";
        return false;
    }
    if (r.status == 404) { *error = "no Stone Age platform answers at that URL"; return false; }
    if (r.status != 200) { *transient = busy(r.status); *error = platform_status_error(r.status); return false; }

    cJSON* auth = cJSON_ParseWithLength(r.body.data(), r.body.size());
    const cJSON* record = cJSON_GetObjectItemCaseSensitive(auth, "record");
    std::string token = json_str(auth, "token");
    std::string code = json_str(record, "code");
    std::string user_id = json_str(record, "nats_user");
    PlatformUser u;
    read_user(cJSON_GetObjectItemCaseSensitive(cJSON_GetObjectItemCaseSensitive(record, "expand"), "nats_user"), &u);
    json_delete_scrubbed(auth);

    // 2. Who signed in. A wrong code would put this device's data on
    // another Thing, so it stops, as the agent does.
    const char* refused = NULL;
    if (token.empty() || code.empty()) refused = "the platform's answer is not a Thing signing in";
    else if (!config->code.empty() && config->code != code)
        refused = "the code set on this device is not the code of the Thing that signed in";
    else if (user_id.empty() || !u.found) refused = "the Thing has no NATS identity on the platform";
    if (refused != NULL) {
        scrub(token);
        *error = refused;
        return false;
    }

    std::string creds;
    if (!u.device_key) {
        // 3. The platform holds the key: its .creds is the credential.
        if (u.creds_file.empty()) refused = "the Thing's NATS identity has no credential on the platform";
        else creds = u.creds_file;
    } else {
        // 4. The device holds the key.
        std::string seed;
        if (u.public_key.empty()) {
            // Write first, then enroll: a crash in between leaves a key
            // nobody enrolled, and the next run finds the platform empty.
            char pub[NATSNKeys::KEY_BUF_SIZE];
            PlatformReply e, g;
            if (!new_user_seed(&seed) || !NATSNKeys::public_key(seed.c_str(), pub, sizeof(pub))) {
                refused = "a NATS key could not be made";
            } else if (!store_seed(seed)) {
                refused = "the new NATS key could not be stored in NVS";
            } else {
                cJSON* keys = cJSON_CreateObject();
                cJSON_AddStringToObject(keys, "nats_public_key", pub);
                std::string enroll = json_print_scrubbed(keys);
                if (!platform_request(base, p.ca, HTTP_METHOD_POST, "/api/me/keys", token, enroll, &e, error)) {
                    refused = *error;
                    *transient = true;
                } else if (e.status == 409) {
                    refused = "the platform has another key enrolled for this Thing: an owner or admin enrolled it. "
                              "Revoke it on the platform to let this device enroll its own";
                } else if (e.status != 200) {
                    refused = platform_status_error(e.status);
                    *transient = busy(e.status);
                } else if (!platform_request(base, p.ca, HTTP_METHOD_GET,
                                             "/api/collections/nats_users/records/" + user_id, token, "", &g,
                                             error)) {
                    refused = *error;
                    *transient = true;
                } else if (g.status != 200) {
                    refused = platform_status_error(g.status);
                    *transient = busy(g.status);
                } else {
                    // The identity again, for the JWT the platform signed.
                    cJSON* again = cJSON_ParseWithLength(g.body.data(), g.body.size());
                    read_user(again, &u);
                    json_delete_scrubbed(again);
                    if (u.public_key.empty()) refused = "the platform did not keep the enrolled key";
                }
            }
        } else if (!load_seed(&seed)) {
            refused = "the platform has a NATS key enrolled for this Thing, and this device has no seed for it. "
                      "Revoke the key on the platform, and the device enrolls a new one";
        }
        if (refused == NULL) {
            char mine[NATSNKeys::KEY_BUF_SIZE];
            if (!NATSNKeys::public_key(seed.c_str(), mine, sizeof(mine))) {
                refused = "the NATS seed stored on this device does not decode";
            } else if (u.public_key != mine) {
                refused = "the platform has another key enrolled for this Thing: an owner or admin enrolled it. "
                          "Revoke it on the platform to let this device enroll its own";
            } else if (u.jwt.empty()) {
                refused = "the NATS key is enrolled, and the platform has signed no JWT for it: "
                          "is the identity deactivated?";
            } else {
                creds = format_user_creds(u.jwt, seed);
            }
        }
        scrub(seed);
    }
    scrub(token);
    if (refused != NULL) {
        scrub(creds);
        *error = refused;
        return false;
    }
    config->code = code;
    scrub(config->creds);
    config->creds.swap(creds);
    return true;
}

#endif  // STONE_ESP32_H
