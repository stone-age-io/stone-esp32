#ifndef STONE_ESP32_H
#define STONE_ESP32_H

/**
 * @file stone_esp32.h
 * @brief An ESP32 as a Thing on the Stone Age platform, over nats-esp32
 *
 * The platform's conventions for a Thing, and nothing else: its identity
 * from NVS, events under its subject prefix, its reported state in the twin,
 * and desired state from the twin, echoed when accepted. Anything this layer
 * does not do, the application does with the client itself: thing.nats().
 *
 * The plan: plans/esp32-platform-layer.md in the platform repo.
 */

#include <stdlib.h>
#include <string.h>

#include <functional>
#include <map>
#include <string>
#include <vector>

#include "esp_crt_bundle.h"
#include "espidf_nats.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "nvs.h"

/**
 * Who this device is on the platform. stone_config_from_nvs() fills it from
 * NVS namespace "stone", or the application fills it itself.
 */
struct StoneConfig {
    std::string creds;    // the Thing's .creds file, as the console downloads it
    std::string code;     // the Thing's code, e.g. "S01"
    std::string prefix;   // its resolved subject prefix, e.g. "sensor.S01"
    std::string servers;  // comma-separated URLs: nats://host:port or tls://host:port
    std::string ca;       // optional PEM CA for tls://; without it, ESP-IDF's certificate bundle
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
        if (on_connect) on_connect();
    }

    // Parses "nats://a:4222,tls://b:4222". Every URL has the same scheme,
    // because TLS is one setting for the whole client.
    bool parse_servers(std::vector<std::string>& hosts, std::vector<int>& ports, bool& tls) {
        const std::string& s = config.servers;
        size_t start = 0;
        int scheme = -1;  // 0 nats, 1 tls
        while (start <= s.size()) {
            size_t end = s.find(',', start);
            if (end == std::string::npos) end = s.size();
            std::string url = s.substr(start, end - start);
            start = end + 1;
            while (!url.empty() && url[0] == ' ') url.erase(0, 1);
            while (!url.empty() && url.back() == ' ') url.pop_back();
            if (url.empty()) continue;

            int this_scheme;
            if (url.compare(0, 7, "nats://") == 0) { this_scheme = 0; url.erase(0, 7); }
            else if (url.compare(0, 6, "tls://") == 0) { this_scheme = 1; url.erase(0, 6); }
            else { error_ = "a server URL must start nats:// or tls://"; return false; }
            if (scheme != -1 && scheme != this_scheme) { error_ = "server URLs mix nats:// and tls://"; return false; }
            scheme = this_scheme;

            int port = 4222;
            size_t colon = url.rfind(':');
            if (colon != std::string::npos) {
                port = atoi(url.c_str() + colon + 1);
                url.erase(colon);
            }
            if (url.empty() || port < 1 || port > 65535) { error_ = "a server URL has no host or a bad port"; return false; }
            hosts.push_back(url);
            ports.push_back(port);
        }
        if (hosts.empty()) { error_ = "no server URLs"; return false; }
        tls = scheme == 1;
        return true;
    }

public:
    explicit StoneThing(const StoneConfig& c) : config(c) {}
    ~StoneThing() {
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
        bool tls = false;
        if (!parse_servers(hosts, ports, tls)) return false;

        std::vector<nats_server_t> list;
        for (size_t i = 0; i < hosts.size(); i++) {
            list.push_back({hosts[i].c_str(), ports[i], NATS_TRANSPORT_TCP, NULL});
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
        client = new NATS(list.data(), list.size(), NULL, NULL, tls ? &tls_config : NULL);  // copies what it keeps
        client->on_connect = [this]() { connected(); };
        bool creds_ok = client->set_creds(config.creds.c_str());
        stone_detail::scrub(config.creds);  // the client holds its own copy
        if (!creds_ok) {
            error_ = "the .creds file does not hold a user JWT and NKey seed";
            delete client;
            client = NULL;
            return false;
        }
        if (!client->connect(wait_ms)) {
            error_ = client->last_error_string();
            return false;
        }
        return true;
    }

    /** Publishes on <prefix>.<suffix>, e.g. "events.door" -> sensor.S01.events.door. */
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

    /** The client, for anything this layer does not do. NULL before start(). */
    NATS* nats() { return client; }

    const char* code() const { return config.code.c_str(); }
    const char* prefix() const { return config.prefix.c_str(); }

    /** Why start() returned false. */
    const char* error() const { return error_; }
};

#endif  // STONE_ESP32_H
