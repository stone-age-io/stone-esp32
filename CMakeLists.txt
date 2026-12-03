cmake_minimum_required(VERSION 3.16)

# Header-only. nats-esp32 comes from the manifest (idf_component.yml) as a
# public dependency, so anything that includes stone_esp32.h gets it too.
idf_component_register(
    INCLUDE_DIRS include
    REQUIRES nvs_flash mbedtls esp_app_format esp_timer esp_wifi
)
