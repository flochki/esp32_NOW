idf_component_register(
    SRCS
        "main.c"
        "protocol.c"
        "relay_driver.c"
        "touch_driver.c"
        "espnow_link.c"
        "state_manager.c"
        "http_server.c"
        "config_store.c"
        "provisioning.c"
    INCLUDE_DIRS
        "."
        "include"
    REQUIRES
        esp_driver_gpio
        esp_driver_rmt
        esp_timer
        esp_wifi
        esp_netif
        esp_event
        esp_http_server
        nvs_flash
        espressif__cjson
    PRIV_REQUIRES
        wpa_supplicant)

target_link_libraries(${COMPONENT_LIB} INTERFACE "-u esp_netif_create_default_wifi_ap")
