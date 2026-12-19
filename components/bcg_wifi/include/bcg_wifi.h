#ifndef BCG_WIFI_H
#define BCG_WIFI_H

#include <stdbool.h>
#include <stddef.h>

#include "esp_err.h"

#define BCG_WIFI_MAX_SSID_LENGTH      32
#define BCG_WIFI_MAX_PASSWORD_LENGTH  64
#define BCG_WIFI_MAX_RETRY_COUNT      5

typedef enum {
    BCG_WIFI_STATE_UNINITIALIZED = 0,
    BCG_WIFI_STATE_DISCONNECTED,
    BCG_WIFI_STATE_CONNECTING,
    BCG_WIFI_STATE_CONNECTED,
    BCG_WIFI_STATE_PROVISIONING
} bcg_wifi_state_t;

/*
 * Called after the saved/configured network fails
 * BCG_WIFI_MAX_RETRY_COUNT times.
 */
typedef void (*bcg_wifi_fallback_callback_t)(void);

esp_err_t bcg_wifi_init(void);

void bcg_wifi_set_fallback_callback(
    bcg_wifi_fallback_callback_t callback
);

bool bcg_wifi_has_saved_credentials(void);

esp_err_t bcg_wifi_start_provisioning_ap(void);

esp_err_t bcg_wifi_save_credentials(
    const char *ssid,
    const char *password
);

esp_err_t bcg_wifi_connect_saved(void);

esp_err_t bcg_wifi_connect(
    const char *ssid,
    const char *password
);

esp_err_t bcg_wifi_clear_credentials(void);

bool bcg_wifi_is_connected(void);

bcg_wifi_state_t bcg_wifi_get_state(void);

unsigned int bcg_wifi_get_retry_count(void);

esp_err_t bcg_wifi_get_ip_address(
    char *buffer,
    size_t buffer_size
);

#endif
