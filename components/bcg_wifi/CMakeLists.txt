idf_component_register(
    SRCS "bcg_wifi.c"
    INCLUDE_DIRS "include"
    REQUIRES
        bcg_config
        esp_wifi
        esp_event
        esp_netif
        nvs_flash
)
