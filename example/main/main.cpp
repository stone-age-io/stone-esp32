// A complete Thing: its identity from NVS (see the README: Provisioning), an
// event on <prefix>.events.heartbeat, and every part of the layer once.
//
//   - desired "interval": the seconds between heartbeats, 5 to 3600. An
//     operator sets it in the console; an accepted value is echoed to the
//     twin, and a refused one is not, so the console shows it differs.
//   - reported "free_heap", with each heartbeat.
//   - command "reboot": sensor.S01.cmd.reboot, for example.
//   - "health" is always there.

#include <stdio.h>
#include <stdlib.h>

#include <atomic>

#include "esp_event.h"
#include "esp_log.h"
#include "esp_netif.h"
#include "esp_system.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "nvs_flash.h"
#include "protocol_examples_common.h"
#include "stone_esp32.h"

static const char* TAG = "thing";

static std::atomic<int> interval_s{30};

extern "C" void app_main(void) {
    ESP_ERROR_CHECK(nvs_flash_init());
    ESP_ERROR_CHECK(esp_netif_init());
    ESP_ERROR_CHECK(esp_event_loop_create_default());
    ESP_ERROR_CHECK(example_connect());  // Wi-Fi, from menuconfig

    StoneConfig config;
    const char* error = NULL;
    if (!stone_config_from_nvs(&config, &error)) {
        ESP_LOGE(TAG, "%s", error);
        return;
    }
    static StoneThing thing(config);

    // Before start(): the layer reads them on every connect.
    thing.on_desired("interval", [](const char* json) {
        if (json == NULL) return false;  // deleted: keep the current one
        int s = atoi(json);
        if (s < 5 || s > 3600) return false;
        interval_s = s;
        return true;
    });
    thing.add_command("reboot", [](NATSServiceRequest& r) {
        r.respond("{\"rebooting\":true}");
        // Not here: this runs on the client's task, which must send the reply.
        xTaskCreate([](void*) { vTaskDelay(pdMS_TO_TICKS(500)); esp_restart(); }, "reboot", 2048, NULL, 5, NULL);
    });

    if (!thing.start()) {
        if (thing.nats() == NULL) {  // the config cannot work
            ESP_LOGE(TAG, "%s", thing.error());
            return;
        }
        ESP_LOGW(TAG, "not connected yet (%s): the client keeps trying", thing.error());
    }
    ESP_LOGI(TAG, "Thing %s, publishing on %s.>", thing.code(), thing.prefix());

    for (unsigned n = 0;; n++) {
        char buf[32];
        snprintf(buf, sizeof(buf), "{\"n\":%u}", n);
        thing.publish("events.heartbeat", buf);
        snprintf(buf, sizeof(buf), "%u", (unsigned)esp_get_free_heap_size());
        thing.report("free_heap", buf);
        vTaskDelay(pdMS_TO_TICKS(interval_s * 1000));
    }
}
