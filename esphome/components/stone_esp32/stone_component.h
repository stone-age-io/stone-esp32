// Not stone_esp32.h: ESPHome puts this directory first on the include path,
// and a file of that name here would hide the library's header.
#pragma once

#include <functional>
#include <mutex>
#include <string>
#include <vector>

#include "esphome/core/automation.h"
#include "esphome/core/component.h"
#include "stone_esp32.h"

namespace esphome {
namespace stone_esp32 {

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

  // The library, for anything the YAML does not do. NULL until setup().
  StoneThing *thing() { return this->thing_; }

 protected:
  StoneConfig config_;
  StoneThing *thing_{nullptr};
  uint32_t restart_after_disconnected_s_{600};
  std::vector<std::pair<std::string, std::function<bool(const char *)>>> desired_;
  std::vector<std::pair<std::string, Trigger<std::string> *>> commands_;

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
};

}  // namespace stone_esp32
}  // namespace esphome
