// Not stone_esp32.h: ESPHome puts this directory first on the include path,
// and a file of that name here would hide the library's header.
#pragma once

#include <string>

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

  void setup() override;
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

  // The library, for anything the YAML does not do. NULL until setup().
  StoneThing *thing() { return this->thing_; }

 protected:
  StoneConfig config_;
  StoneThing *thing_{nullptr};
};

}  // namespace stone_esp32
}  // namespace esphome
