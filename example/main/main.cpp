// The smallest Thing: its identity from NVS (see the README: Provisioning),
// then an event on <prefix>.events.heartbeat every 30 seconds.

#include <stdio.h>

#include "esp_event.h"
#include "esp_log.h"
#include "esp_netif.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "nvs_flash.h"
#include "protocol_examples_common.h"
#include "stone_esp32.h"

static const char* TAG = "thing";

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
    if (!thing.start()) {
        if (thing.nats() == NULL) {  // the config cannot work
            ESP_LOGE(TAG, "%s", thing.error());
            return;
        }
        ESP_LOGW(TAG, "not connected yet (%s): the client keeps trying", thing.error());
    }
    ESP_LOGI(TAG, "Thing %s, publishing on %s.>", thing.code(), thing.prefix());

    for (unsigned n = 0;; n++) {
        char beat[32];
        snprintf(beat, sizeof(beat), "{\"n\":%u}", n);
        thing.publish("events.heartbeat", beat);
        vTaskDelay(pdMS_TO_TICKS(30000));
    }
}
