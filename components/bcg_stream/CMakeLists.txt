idf_component_register(
    SRCS "bcg_stream.c"
    INCLUDE_DIRS "include"
    REQUIRES
        bcg_config
        bcg_wifi
        bcg_provisioning
        esp_driver_gpio
        esp_driver_usb_serial_jtag
        esp_app_format
        esp_timer
        lwip
)
