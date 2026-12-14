// Not stone_esp32.h: ESPHome puts this directory first on the include path,
// and a file of that name here would hide the library's header.
#pragma once

#include <atomic>
#include <functional>
#include <mutex>
#include <string>
#include <vector>

#include "esphome/core/automation.h"
#include "esphome/core/component.h"
#include "esphome/core/defines.h"
#include "stone_esp32.h"

#ifdef USE_STONE_ESP32_WEB_CONFIG
#include "esphome/components/web_server_base/web_server_base.h"
#endif

namespace esphome {
namespace stone_esp32 {

class StoneWebConfig;

class StoneComponent : public Component {
 public:
  void set_code(const std::string &v) { this->config_.code = v; }
  void set_prefix(const std::string &v) { this->config_.prefix = v; }
  void set_servers(const std::string &v) { this->config_.servers = v; }
  void set_creds(const std::string &v) { this->config_.creds = v; }
  void set_ca(const std::string &v) { this->config_.ca = v; }
  void set_restart_after_disconnected(uint32_t v) { this->restart_after_disconnected_s_ = v; }
  void add_desired(const std::string &prop, std::function<bool(const char *)> fn) {
    this->desired_.push_back({prop, std::move(fn)});
  }
  void add_command(const std::string &name, Trigger<std::string> *trigger) {
    this->commands_.push_back({name, trigger});
  }
#ifdef USE_STONE_ESP32_WEB_CONFIG
  void set_web_server_base(web_server_base::WebServerBase *base) { this->base_ = base; }
  void set_platform_url(const std::string &v) { this->platform_ = v; }
#endif

  void setup() override;
  void loop() override;
  void dump_config() override;
  float get_setup_priority() const override { return setup_priority::AFTER_WIFI; }

  // The actions. They run in ESPHome's loop; the library takes calls from
  // any task. False before setup(), or for a prop that is not a KV key.
  bool report(const std::string &prop, const std::string &json) {
    return this->thing_ != nullptr && this->thing_->report(prop.c_str(), json.c_str());
  }
  bool publish(const std::string &suffix, const std::string &data) {
    return this->thing_ != nullptr && this->thing_->publish(suffix.c_str(), data.c_str());
  }

  // The stone_esp32.connected condition.
  bool is_connected() {
    return this->thing_ != nullptr && this->thing_->nats() != nullptr && this->thing_->nats()->connected;
  }

  // The library, for anything the YAML does not do. NULL until setup(), and
  // stays NULL while web_config waits for an identity.
  StoneThing *thing() { return this->thing_; }

  // For people, in a few words: "Connected as M01", "Signing in to the
  // platform", "Not set up: open Stone Age settings", "Stopped: <why>". The
  // text sensor's status and the page's state line. Any task.
  std::string status_text();
  // The code the Thing runs as, which the sign-in may fill in. Any task.
  std::string code();
  // Where the credential comes from: the platform's URL, or ".creds file".
  std::string credential_source();

 protected:
  friend class StoneWebConfig;

  StoneConfig config_;
  StoneThing *thing_{nullptr};
  uint32_t restart_after_disconnected_s_{600};
  std::vector<std::pair<std::string, std::function<bool(const char *)>>> desired_;
  std::vector<std::pair<std::string, Trigger<std::string> *>> commands_;

  // Builds the Thing from config_ and starts it.
  void start_thing_();

  // The hand-off. The library calls back on the client's task, and ESPHome
  // entities may be touched only from its loop: the callbacks queue, and
  // loop() runs what they queued.
  struct Pending {
    size_t index;       // into desired_, or commands_ when command is true
    bool command;
    bool deleted;       // desired: the key was deleted
    std::string value;  // desired: the JSON; command: the request's data
  };
  std::mutex lock_;
  std::vector<Pending> pending_;
  void queue_(Pending p) {
    {
      std::lock_guard<std::mutex> guard(this->lock_);
      this->pending_.push_back(std::move(p));
    }
    // loop() turns itself off when the queue is empty. This turns it back on
    // at the next pass, and is safe from the client's task.
    this->enable_loop_soon_any_context();
  }

#ifdef USE_STONE_ESP32_WEB_CONFIG
  // The fields, in the order of the page and of NVS namespace "stone". The
  // secrets come last: written, never read back.
  enum Field : uint8_t { CODE, PREFIX, SERVERS, CA, PLATFORM, IDENTITY, CREDS, PASSWORD, FIELDS };
  static bool secret_(int f) { return f >= CREDS; }
  enum class Source : uint8_t { NONE, YAML, NVS };
  enum class State : uint8_t { STARTING, UNCONFIGURED, FAILED, RUNNING, SIGNING_IN };
  static const char *const FIELD_KEYS[FIELDS];

  std::string *field_(Field f);
  // config_ is the YAML's values until setup() lays NVS over them; yaml_
  // keeps the YAML's, but for the credential, of which only has_yaml_creds_.
  StoneConfig yaml_;
  bool has_yaml_creds_{false};
  std::string platform_, identity_, password_;  // the platform sign-in
  std::string yaml_platform_;
  Source source_[FIELDS]{};
  std::atomic<State> state_{State::STARTING};
  std::atomic<const char *> error_{""};  // a static string, why the state is not RUNNING
  std::mutex config_lock_;  // config_.code and the error, between the loop and the page

  // Platform mode: an email is set. It never comes from the YAML, so an image
  // with platform_url: in it still starts in manual mode.
  bool platform_mode_() const { return !this->identity_.empty(); }

  // Lays NVS namespace "stone" over the YAML's values, key by key.
  void load_nvs_();

  // Whether the identity can start, or in platform mode sign in: the
  // credential, or in platform mode the platform's fields, stand in when
  // stored. A static string in *error when not.
  static bool check_(StoneConfig next, const std::string &platform, const std::string &identity, bool has_secret,
                     const char **error);

  // The page's two writes. They run on the web server's task. A field the
  // request leaves out keeps its value; an empty one goes back to the
  // YAML's, but an empty secret keeps the stored one. Nothing is written
  // unless the result passes check_(). On success *changed says whether
  // anything was written.
  bool web_save_(const bool set[FIELDS], std::string value[FIELDS], bool *changed, const char **error);
  bool web_forget_(const char **error);

  // Platform mode with no stored credential: a task signs in, gets the
  // credential, stores the code and the credential in NVS, and hands back
  // to loop(), which starts the Thing. Retries while the platform cannot be
  // reached; stops on a refusal, which the page shows.
  //
  // refresh: the NATS server refused the stored credential (a role change,
  // Regenerate, a revoke, an expiry). The task signs in again and gives the
  // running client the new credential. A refusal from the platform erases
  // the dead credential and stops the client and the watchdog: the next
  // start signs in from scratch, once.
  struct Bootstrap {
    StoneComponent *parent;
    StonePlatform platform;
    std::string code;
    bool refresh;
  };
  static void bootstrap_task_(void *arg);
  bool start_sign_in_(Bootstrap *b);  // false if the task could not start; b is freed either way then
  // On the client's task, for each refused attempt: starts one refresh at a
  // time, the first at once, then after 1 min, doubling to 1 h, until a
  // connection resets the wait.
  void auth_refused_(const char *text);
  std::atomic<bool> signing_in_{false};
  int64_t next_refresh_us_{0};  // the client's task only
  uint32_t refresh_wait_s_{0};  // the client's task only
  // HTTPS with the certificate bundle on the task's own stack. On an
  // ESP32-C6 a sign-in that enrolled used about 3.9 KB of it; the task logs
  // what it had to spare.
  static const uint32_t BOOTSTRAP_STACK = 8192;
  std::atomic<bool> bootstrapped_{false};  // the task stored a credential: loop() starts the Thing
  std::atomic<uint32_t> retry_s_{0};       // the task's wait before its next try, for the page

  web_server_base::WebServerBase *base_{nullptr};
  StoneWebConfig *web_{nullptr};
#endif
};

}  // namespace stone_esp32
}  // namespace esphome
