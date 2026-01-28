# See the build system documentation in IDF programming guide
# for more information about component CMakeLists.txt files.

idf_component_register(
    SRCS main.c app_mqtt.c app_camera.c app_sht3x.c bh1750.c app_config.c app_ble_config.c app_offline_queue.c        # list the source files of this component
    INCLUDE_DIRS "."        # optional, add here public include directories
    PRIV_INCLUDE_DIRS   # optional, add here private include directories
    REQUIRES esp_wifi nvs_flash esp_netif esp_event driver mqtt json mbedtls esp_adc esp_driver_i2c esp32-camera esp_psram esp_http_client bt spiffs # optional, list the public requirements (component names)
    PRIV_REQUIRES       # optional, list the private requirements
)
