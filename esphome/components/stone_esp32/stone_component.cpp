#include "stone_component.h"

#include "esphome/core/log.h"

namespace esphome {
namespace stone_esp32 {

static const char *const TAG = "stone_esp32";

void StoneComponent::setup() {
  this->thing_ = new StoneThing(this->config_);  // copies the config
  stone_detail::scrub(this->config_.creds);      // the Thing holds its own copy

  // start(0) does not wait: setup() must not block. If the network is not up
  // yet, the client keeps trying on its own task, as after any disconnect.
  if (!this->thing_->start(0)) {
    if (this->thing_->nats() == nullptr) {  // the config cannot work
      ESP_LOGE(TAG, "%s", this->thing_->error());
      this->mark_failed();
      return;
    }
    ESP_LOGD(TAG, "Not connected yet (%s): the client keeps trying", this->thing_->error());
  }
}

void StoneComponent::dump_config() {
  // Never the credential.
  ESP_LOGCONFIG(TAG,
                "Stone Age Thing:\n"
                "  Code: %s\n"
                "  Prefix: %s\n"
                "  Servers: %s\n"
                "  CA: %s",
                this->config_.code.c_str(), this->config_.prefix.c_str(), this->config_.servers.c_str(),
                this->config_.ca.empty() ? "the certificate bundle" : "from the YAML");
}

}  // namespace stone_esp32
}  // namespace esphome
