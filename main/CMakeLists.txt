idf_component_register(
    SRCS "app_main.c"
    INCLUDE_DIRS "."
    REQUIRES
        freertos
        nvs_flash
        esp_wifi
        esp_timer
        bcg_config
        bcg_wifi
        bcg_provisioning
        bcg_ota
        bcg_stream
        esp_app_format
)
