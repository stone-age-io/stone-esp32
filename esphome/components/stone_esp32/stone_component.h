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
  // The identity's fields, in the order of the page and of NVS namespace
  // "stone". The credential is last: it is written, never read back.
  enum Field : uint8_t { CODE, PREFIX, SERVERS, CA, CREDS, FIELDS };
  enum class Source : uint8_t { NONE, YAML, NVS };
  enum class State : uint8_t { STARTING, UNCONFIGURED, FAILED, RUNNING };
  static const char *const FIELD_KEYS[FIELDS];

  std::string *field_(Field f);
  // config_ is the YAML's values until setup() lays NVS over them; yaml_
  // keeps the YAML's, but for the credential, of which only has_yaml_creds_.
  StoneConfig yaml_;
  bool has_yaml_creds_{false};
  Source source_[FIELDS]{};
  std::atomic<State> state_{State::STARTING};
  const char *error_{""};  // a static string, why the state is not RUNNING

  // Lays NVS namespace "stone" over the YAML's values, key by key.
  void load_nvs_();

  // The page's two writes. They run on the web server's task. A field the
  // request leaves out keeps its value; an empty one goes back to the
  // YAML's, but an empty credential keeps the stored one. Nothing is written
  // unless the result passes stone_config_check(). On success *changed says
  // whether anything was written.
  bool web_save_(const bool set[FIELDS], std::string value[FIELDS], bool *changed, const char **error);
  bool web_forget_(const char **error);

  web_server_base::WebServerBase *base_{nullptr};
  StoneWebConfig *web_{nullptr};
#endif
};

}  // namespace stone_esp32
}  // namespace esphome
