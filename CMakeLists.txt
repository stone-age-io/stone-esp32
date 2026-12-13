cmake_minimum_required(VERSION 3.16)

# Header-only. nats-esp32 comes from the manifest (idf_component.yml) as a
# public dependency, so anything that includes stone_esp32.h gets it too.
idf_component_register(
    INCLUDE_DIRS include
    # esp_http_client and bootloader_support: the platform bootstrap. Nothing
    # of either is linked unless stone_platform_bootstrap() is called.
    REQUIRES nvs_flash mbedtls esp_app_format esp_timer esp_wifi esp_http_client
             bootloader_support
)
