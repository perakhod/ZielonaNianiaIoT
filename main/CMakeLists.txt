idf_component_register(
    SRCS
        main.c
        app_mqtt.c
        app_config.c
        app_ble_config.c
    INCLUDE_DIRS "."
    REQUIRES
        esp_wifi
        nvs_flash
        esp_netif
        esp_event
        driver
        mqtt
        bt
)
