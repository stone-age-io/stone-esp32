#ifndef STONE_ESP32_H
#define STONE_ESP32_H

/**
 * @file stone_esp32.h
 * @brief An ESP32 as a Thing on the Stone Age platform, over nats-esp32
 *
 * The platform's conventions for a Thing, and nothing else: its identity
 * from NVS, events under its subject prefix. Anything this layer does not do,
 * the application does with the client itself: thing.nats().
 *
 * The plan: plans/esp32-platform-layer.md in the platform repo.
 */

#include <stdlib.h>
#include <string.h>

#include <string>
#include <vector>

#include "esp_crt_bundle.h"
#include "espidf_nats.h"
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
    }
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

    /** The client, for anything this layer does not do. NULL before start(). */
    NATS* nats() { return client; }

    const char* code() const { return config.code.c_str(); }
    const char* prefix() const { return config.prefix.c_str(); }

    /** Why start() returned false. */
    const char* error() const { return error_; }
};

#endif  // STONE_ESP32_H
