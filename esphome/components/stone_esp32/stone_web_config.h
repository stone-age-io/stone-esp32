// The page at /stone that sets the Thing's identity: web_config: true.
#pragma once

#include "esphome/core/defines.h"
#ifdef USE_STONE_ESP32_WEB_CONFIG

#include <string>

#include "esphome/components/web_server_base/web_server_base.h"
#include "stone_component.h"

namespace esphome {
namespace stone_esp32 {

// GET  /stone          the page
// GET  /stone/config   the identity as JSON, without the credential
// POST /stone/config   JSON with the fields to change; saves, then restarts
// POST /stone/forget   erases what the page saved; restarts on the YAML's
//
// Added with add_handler(), so web_server's auth and origin checks guard
// every one. It all runs on the web server's task, one request at a time.
class StoneWebConfig : public AsyncWebHandler {
 public:
  explicit StoneWebConfig(StoneComponent *parent) : parent_(parent) {}

  bool canHandle(AsyncWebServerRequest *request) const override;
  void handleRequest(AsyncWebServerRequest *request) override;
  void handleBody(AsyncWebServerRequest *request, uint8_t *data, size_t len, size_t index, size_t total) override;
  bool isRequestHandlerTrivial() const override { return false; }

 protected:
  void send_config_(AsyncWebServerRequest *request);
  void save_(AsyncWebServerRequest *request);
  void forget_(AsyncWebServerRequest *request);
  void restart_soon_();

  StoneComponent *parent_;
  // A POST body, which arrives in chunks before handleRequest().
  std::string body_;
};

}  // namespace stone_esp32
}  // namespace esphome

#endif  // USE_STONE_ESP32_WEB_CONFIG
