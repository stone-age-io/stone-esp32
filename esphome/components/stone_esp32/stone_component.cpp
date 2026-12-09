#include "stone_component.h"

#include "esphome/core/log.h"

namespace esphome {
namespace stone_esp32 {

static const char *const TAG = "stone_esp32";

void StoneComponent::setup() {
  this->thing_ = new StoneThing(this->config_);  // copies the config
  this->thing_->restart_after_disconnected_s = this->restart_after_disconnected_s_;
  stone_detail::scrub(this->config_.creds);      // the Thing holds its own copy

  // Registered before start(), as the library requires.
  for (size_t i = 0; i < this->desired_.size(); i++) {
    // false: the loop decides, and echoes what it accepts.
    bool ok = this->thing_->on_desired(this->desired_[i].first.c_str(), [this, i](const char *json) {
      this->queue_({i, false, json == nullptr, json != nullptr ? json : ""});
      return false;
    });
    if (!ok) {
      ESP_LOGE(TAG, "desired \"%s\" is not a twin property name", this->desired_[i].first.c_str());
      this->mark_failed();
      return;
    }
  }
  for (size_t i = 0; i < this->commands_.size(); i++) {
    // The reply goes now, on the client's task: waiting there for the loop
    // would stall the client.
    bool ok = this->thing_->add_command(this->commands_[i].first.c_str(), [this, i](NATSServiceRequest &r) {
      this->queue_({i, true, false, std::string(r.data() != nullptr ? r.data() : "", r.size())});
      r.respond("{}");
    });
    if (!ok) {
      ESP_LOGE(TAG, "command \"%s\": a name is letters, digits, - and _, and not health",
               this->commands_[i].first.c_str());
      this->mark_failed();
      return;
    }
  }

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

void StoneComponent::loop() {
  std::vector<Pending> run;
  {
    std::lock_guard<std::mutex> guard(this->lock_);
    if (this->pending_.empty()) {
      // Nothing to run: off until queue_() turns it on. A queue_() after the
      // check above still turns it on, at the next pass.
      this->disable_loop();
      return;
    }
    run.swap(this->pending_);
  }
  for (auto &p : run) {
    if (p.command) {
      this->commands_[p.index].second->trigger(p.value);
      continue;
    }
    auto &d = this->desired_[p.index];
    bool accepted = d.second(p.deleted ? nullptr : p.value.c_str());
    // The echo the library would have made: the same prop, the same value.
    // A delete is not echoed, as in the library.
    if (accepted && !p.deleted)
      this->thing_->report(d.first.c_str(), p.value.c_str());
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
  for (auto &d : this->desired_)
    ESP_LOGCONFIG(TAG, "  Desired: %s", d.first.c_str());
  for (auto &c : this->commands_)
    ESP_LOGCONFIG(TAG, "  Command: %s.cmd.%s", this->config_.prefix.c_str(), c.first.c_str());
}

}  // namespace stone_esp32
}  // namespace esphome
