idf_component_register(
    SRCS "bcg_ota.c"
    INCLUDE_DIRS "include"
    REQUIRES
        bcg_config
        bcg_wifi
        app_update
        esp_app_format
        esp_http_client
        esp_https_ota
        esp_timer
        mbedtls
)
