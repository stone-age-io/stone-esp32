// text_sensor: platform: stone_esp32 -- the Thing's state as text sensors.
#pragma once

#include "esphome/core/defines.h"
#ifdef USE_TEXT_SENSOR

#include <string>

#include "esphome/components/text_sensor/text_sensor.h"
#include "esphome/core/component.h"
#include "stone_component.h"

namespace esphome {
namespace stone_esp32 {

// Polls the component, and publishes a sensor only when its text changes, so
// the page and the log see a change once.
class StoneTextSensors : public PollingComponent {
 public:
  explicit StoneTextSensors(StoneComponent *parent) : parent_(parent) {}

  void set_status(text_sensor::TextSensor *s) { this->status_ = s; }
  void set_thing(text_sensor::TextSensor *s) { this->thing_ = s; }
  void set_credential(text_sensor::TextSensor *s) { this->credential_ = s; }

  void update() override {
    publish_(this->status_, this->parent_->status_text());
    publish_(this->thing_, this->parent_->code());
    publish_(this->credential_, this->parent_->credential_source());
  }

  float get_setup_priority() const override { return setup_priority::LATE; }

 protected:
  static void publish_(text_sensor::TextSensor *s, const std::string &text) {
    if (s != nullptr && (!s->has_state() || s->get_state() != text))
      s->publish_state(text);
  }

  StoneComponent *parent_;
  text_sensor::TextSensor *status_{nullptr};
  text_sensor::TextSensor *thing_{nullptr};
  text_sensor::TextSensor *credential_{nullptr};
};

}  // namespace stone_esp32
}  // namespace esphome

#endif  // USE_TEXT_SENSOR
