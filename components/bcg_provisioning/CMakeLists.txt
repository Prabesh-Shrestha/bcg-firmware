idf_component_register(
    SRCS "bcg_provisioning.c"
    INCLUDE_DIRS "include"
    REQUIRES
        bcg_config
        bcg_wifi
        esp_http_server
        esp_timer
)
