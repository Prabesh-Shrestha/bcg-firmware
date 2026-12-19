#include "bcg_wifi.h"

#include <stdio.h>
#include <string.h>

#include "bcg_config.h"

#include "esp_event.h"
#include "esp_log.h"
#include "esp_netif.h"
#include "esp_wifi.h"
#include "nvs.h"

static const char *TAG = "bcg_wifi";

static bool s_initialized = false;
static bool s_wifi_started = false;
static bool s_should_connect = false;
static bool s_connected = false;
static bool s_fallback_triggered = false;

static unsigned int s_retry_count = 0;

static bcg_wifi_state_t s_state =
    BCG_WIFI_STATE_UNINITIALIZED;

static esp_netif_t *s_station_netif = NULL;
static esp_netif_t *s_ap_netif = NULL;

static char s_ip_address[16] = "0.0.0.0";

static esp_event_handler_instance_t s_wifi_event_instance;
static esp_event_handler_instance_t s_ip_event_instance;

static bcg_wifi_fallback_callback_t s_fallback_callback = NULL;

static esp_err_t load_credentials(
    char *ssid,
    size_t ssid_size,
    char *password,
    size_t password_size
)
{
    if (ssid == NULL ||
        password == NULL ||
        ssid_size == 0 ||
        password_size == 0) {
        return ESP_ERR_INVALID_ARG;
    }

    nvs_handle_t handle;

    esp_err_t result = nvs_open(
        BCG_WIFI_NVS_NAMESPACE,
        NVS_READONLY,
        &handle
    );

    if (result != ESP_OK) {
        return result;
    }

    size_t stored_ssid_size = ssid_size;
    size_t stored_password_size = password_size;

    result = nvs_get_str(
        handle,
        BCG_WIFI_NVS_SSID_KEY,
        ssid,
        &stored_ssid_size
    );

    if (result == ESP_OK) {
        result = nvs_get_str(
            handle,
            BCG_WIFI_NVS_PASSWORD_KEY,
            password,
            &stored_password_size
        );
    }

    nvs_close(handle);

    return result;
}

static void trigger_fallback_provisioning(void)
{
    if (s_fallback_triggered) {
        return;
    }

    s_fallback_triggered = true;
    s_should_connect = false;
    s_connected = false;
    s_state = BCG_WIFI_STATE_PROVISIONING;

    ESP_LOGW(
        TAG,
        "Home Wi-Fi failed after %u attempts",
        s_retry_count
    );

    ESP_LOGW(
        TAG,
        "Stopping automatic retries and entering setup mode"
    );

    if (s_fallback_callback != NULL) {
        s_fallback_callback();
    } else {
        ESP_LOGE(
            TAG,
            "No fallback callback has been registered"
        );
    }
}

static void wifi_event_handler(
    void *argument,
    esp_event_base_t event_base,
    int32_t event_id,
    void *event_data
)
{
    (void)argument;

    if (event_base == WIFI_EVENT) {
        switch (event_id) {
            case WIFI_EVENT_AP_START:
                ESP_LOGI(
                    TAG,
                    "Provisioning AP started: %s",
                    bcg_setup_ssid()
                );

                ESP_LOGI(
                    TAG,
                    "Setup page: http://192.168.4.1"
                );
                break;

            case WIFI_EVENT_AP_STACONNECTED: {
                wifi_event_ap_staconnected_t *event =
                    (wifi_event_ap_staconnected_t *)event_data;

                ESP_LOGI(
                    TAG,
                    "Phone/client connected to setup AP, AID=%d",
                    event->aid
                );
                break;
            }

            case WIFI_EVENT_AP_STADISCONNECTED: {
                wifi_event_ap_stadisconnected_t *event =
                    (wifi_event_ap_stadisconnected_t *)event_data;

                ESP_LOGI(
                    TAG,
                    "Phone/client disconnected from setup AP, AID=%d",
                    event->aid
                );
                break;
            }

            case WIFI_EVENT_STA_START:
                if (s_should_connect) {
                    ESP_LOGI(
                        TAG,
                        "Station started; beginning connection attempt"
                    );

                    s_state = BCG_WIFI_STATE_CONNECTING;

                    esp_err_t result = esp_wifi_connect();

                    if (result != ESP_OK) {
                        ESP_LOGE(
                            TAG,
                            "esp_wifi_connect failed: %s",
                            esp_err_to_name(result)
                        );
                    }
                }
                break;

            case WIFI_EVENT_STA_DISCONNECTED: {
                wifi_event_sta_disconnected_t *event =
                    (wifi_event_sta_disconnected_t *)event_data;

                s_connected = false;

                snprintf(
                    s_ip_address,
                    sizeof(s_ip_address),
                    "0.0.0.0"
                );

                if (!s_should_connect) {
                    if (!s_fallback_triggered) {
                        s_state = BCG_WIFI_STATE_DISCONNECTED;
                    }

                    break;
                }

                s_retry_count++;

                ESP_LOGW(
                    TAG,
                    "Home Wi-Fi connection attempt %u/%u failed, reason=%d",
                    s_retry_count,
                    BCG_WIFI_MAX_RETRY_COUNT,
                    event->reason
                );

                if (s_retry_count >= BCG_WIFI_MAX_RETRY_COUNT) {
                    trigger_fallback_provisioning();
                    break;
                }

                s_state = BCG_WIFI_STATE_CONNECTING;

                ESP_LOGI(
                    TAG,
                    "Retrying home Wi-Fi connection..."
                );

                esp_err_t result = esp_wifi_connect();

                /* NOT_STARTED: Wi-Fi is being shut down (restart); nothing to do */
                if (result != ESP_OK && result != ESP_ERR_WIFI_NOT_STARTED) {
                    ESP_LOGE(
                        TAG,
                        "Wi-Fi retry could not start: %s",
                        esp_err_to_name(result)
                    );
                }

                break;
            }

            default:
                break;
        }

        return;
    }

    if (event_base == IP_EVENT &&
        event_id == IP_EVENT_STA_GOT_IP) {
        ip_event_got_ip_t *event =
            (ip_event_got_ip_t *)event_data;

        snprintf(
            s_ip_address,
            sizeof(s_ip_address),
            IPSTR,
            IP2STR(&event->ip_info.ip)
        );

        s_retry_count = 0;
        s_fallback_triggered = false;
        s_connected = true;
        s_state = BCG_WIFI_STATE_CONNECTED;

        ESP_LOGI(TAG, "Connected to home Wi-Fi");
        ESP_LOGI(
            TAG,
            "Station IP address: %s",
            s_ip_address
        );
    }
}

esp_err_t bcg_wifi_init(void)
{
    if (s_initialized) {
        return ESP_OK;
    }

    esp_err_t result = esp_netif_init();

    if (result != ESP_OK &&
        result != ESP_ERR_INVALID_STATE) {
        return result;
    }

    result = esp_event_loop_create_default();

    if (result != ESP_OK &&
        result != ESP_ERR_INVALID_STATE) {
        return result;
    }

    s_station_netif =
        esp_netif_create_default_wifi_sta();

    s_ap_netif =
        esp_netif_create_default_wifi_ap();

    if (s_station_netif == NULL ||
        s_ap_netif == NULL) {
        ESP_LOGE(
            TAG,
            "Failed to create Wi-Fi network interfaces"
        );

        return ESP_FAIL;
    }

    wifi_init_config_t wifi_init_configuration =
        WIFI_INIT_CONFIG_DEFAULT();

    result = esp_wifi_init(
        &wifi_init_configuration
    );

    if (result != ESP_OK) {
        return result;
    }

    result = esp_event_handler_instance_register(
        WIFI_EVENT,
        ESP_EVENT_ANY_ID,
        wifi_event_handler,
        NULL,
        &s_wifi_event_instance
    );

    if (result != ESP_OK) {
        return result;
    }

    result = esp_event_handler_instance_register(
        IP_EVENT,
        IP_EVENT_STA_GOT_IP,
        wifi_event_handler,
        NULL,
        &s_ip_event_instance
    );

    if (result != ESP_OK) {
        return result;
    }

    result = esp_wifi_set_storage(
        WIFI_STORAGE_RAM
    );

    if (result != ESP_OK) {
        return result;
    }

    s_retry_count = 0;
    s_fallback_triggered = false;
    s_state = BCG_WIFI_STATE_DISCONNECTED;
    s_initialized = true;

    ESP_LOGI(TAG, "Wi-Fi driver initialized");

    return ESP_OK;
}

void bcg_wifi_set_fallback_callback(
    bcg_wifi_fallback_callback_t callback
)
{
    s_fallback_callback = callback;
}

bool bcg_wifi_has_saved_credentials(void)
{
    char ssid[BCG_WIFI_MAX_SSID_LENGTH + 1] = {0};

    char password[
        BCG_WIFI_MAX_PASSWORD_LENGTH + 1
    ] = {0};

    esp_err_t result = load_credentials(
        ssid,
        sizeof(ssid),
        password,
        sizeof(password)
    );

    return result == ESP_OK &&
           strlen(ssid) > 0;
}

esp_err_t bcg_wifi_start_provisioning_ap(void)
{
    if (!s_initialized) {
        return ESP_ERR_INVALID_STATE;
    }

    wifi_config_t ap_configuration = {0};

    snprintf(
        (char *)ap_configuration.ap.ssid,
        sizeof(ap_configuration.ap.ssid),
        "%s",
        bcg_setup_ssid()
    );

    snprintf(
        (char *)ap_configuration.ap.password,
        sizeof(ap_configuration.ap.password),
        "%s",
        BCG_PROVISIONING_AP_PASSWORD
    );

    ap_configuration.ap.ssid_len =
        strlen(bcg_setup_ssid());

    ap_configuration.ap.channel =
        BCG_PROVISIONING_AP_CHANNEL;

    ap_configuration.ap.max_connection =
        BCG_PROVISIONING_MAX_CLIENTS;

    ap_configuration.ap.authmode =
        WIFI_AUTH_WPA2_PSK;

    ap_configuration.ap.pmf_cfg.required = false;

    s_should_connect = false;
    s_connected = false;
    s_state = BCG_WIFI_STATE_PROVISIONING;

    esp_err_t result = esp_wifi_set_mode(
        WIFI_MODE_APSTA
    );

    if (result != ESP_OK) {
        return result;
    }

    result = esp_wifi_set_config(
        WIFI_IF_AP,
        &ap_configuration
    );

    if (result != ESP_OK) {
        return result;
    }

    if (!s_wifi_started) {
        result = esp_wifi_start();

        if (result != ESP_OK) {
            return result;
        }

        s_wifi_started = true;
    }

    ESP_LOGI(
        TAG,
        "Starting setup network '%s'",
        bcg_setup_ssid()
    );

    return ESP_OK;
}

esp_err_t bcg_wifi_save_credentials(
    const char *ssid,
    const char *password
)
{
    if (ssid == NULL || password == NULL) {
        return ESP_ERR_INVALID_ARG;
    }

    size_t ssid_length = strlen(ssid);
    size_t password_length = strlen(password);

    if (ssid_length == 0 ||
        ssid_length > BCG_WIFI_MAX_SSID_LENGTH ||
        password_length > BCG_WIFI_MAX_PASSWORD_LENGTH) {
        return ESP_ERR_INVALID_ARG;
    }

    nvs_handle_t handle;

    esp_err_t result = nvs_open(
        BCG_WIFI_NVS_NAMESPACE,
        NVS_READWRITE,
        &handle
    );

    if (result != ESP_OK) {
        return result;
    }

    result = nvs_set_str(
        handle,
        BCG_WIFI_NVS_SSID_KEY,
        ssid
    );

    if (result == ESP_OK) {
        result = nvs_set_str(
            handle,
            BCG_WIFI_NVS_PASSWORD_KEY,
            password
        );
    }

    if (result == ESP_OK) {
        result = nvs_commit(handle);
    }

    nvs_close(handle);

    if (result == ESP_OK) {
        ESP_LOGI(
            TAG,
            "Wi-Fi credentials saved"
        );
    }

    return result;
}

esp_err_t bcg_wifi_connect(
    const char *ssid,
    const char *password
)
{
    if (!s_initialized ||
        ssid == NULL ||
        password == NULL) {
        return ESP_ERR_INVALID_ARG;
    }

    if (strlen(ssid) == 0 ||
        strlen(ssid) > BCG_WIFI_MAX_SSID_LENGTH ||
        strlen(password) > BCG_WIFI_MAX_PASSWORD_LENGTH) {
        return ESP_ERR_INVALID_ARG;
    }

    wifi_config_t station_configuration = {0};

    snprintf(
        (char *)station_configuration.sta.ssid,
        sizeof(station_configuration.sta.ssid),
        "%s",
        ssid
    );

    snprintf(
        (char *)station_configuration.sta.password,
        sizeof(station_configuration.sta.password),
        "%s",
        password
    );

    station_configuration.sta.threshold.authmode =
        WIFI_AUTH_OPEN;

    station_configuration.sta.pmf_cfg.capable = true;
    station_configuration.sta.pmf_cfg.required = false;

    s_retry_count = 0;
    s_fallback_triggered = false;
    s_should_connect = true;
    s_connected = false;
    s_state = BCG_WIFI_STATE_CONNECTING;

    wifi_mode_t current_mode;

    esp_err_t result = esp_wifi_get_mode(
        &current_mode
    );

    if (result != ESP_OK) {
        return result;
    }

    /*
     * Keep APSTA mode if the setup page is already active.
     * This lets the phone remain connected while the ESP tests
     * the submitted home network.
     */
    if (current_mode != WIFI_MODE_APSTA &&
        current_mode != WIFI_MODE_STA) {
        result = esp_wifi_set_mode(
            WIFI_MODE_STA
        );

        if (result != ESP_OK) {
            return result;
        }
    }

    result = esp_wifi_set_config(
        WIFI_IF_STA,
        &station_configuration
    );

    if (result != ESP_OK) {
        return result;
    }

    if (!s_wifi_started) {
        result = esp_wifi_start();

        if (result != ESP_OK) {
            return result;
        }

        s_wifi_started = true;

        /*
         * WIFI_EVENT_STA_START performs the initial connection.
         */
        return ESP_OK;
    }

    /*
     * Disconnect any previous station connection before applying
     * the new credentials. ESP_ERR_WIFI_NOT_CONNECT is harmless.
     */
    result = esp_wifi_disconnect();

    if (result != ESP_OK &&
        result != ESP_ERR_WIFI_NOT_CONNECT) {
        ESP_LOGW(
            TAG,
            "Previous station disconnect returned: %s",
            esp_err_to_name(result)
        );
    }

    ESP_LOGI(
        TAG,
        "Connecting to SSID '%s'",
        ssid
    );

    return esp_wifi_connect();
}

esp_err_t bcg_wifi_connect_saved(void)
{
    char ssid[BCG_WIFI_MAX_SSID_LENGTH + 1] = {0};

    char password[
        BCG_WIFI_MAX_PASSWORD_LENGTH + 1
    ] = {0};

    esp_err_t result = load_credentials(
        ssid,
        sizeof(ssid),
        password,
        sizeof(password)
    );

    if (result != ESP_OK) {
        ESP_LOGW(
            TAG,
            "No saved Wi-Fi credentials"
        );

        return result;
    }

    ESP_LOGI(
        TAG,
        "Loaded saved Wi-Fi network '%s'",
        ssid
    );

    result = esp_wifi_set_mode(
        WIFI_MODE_STA
    );

    if (result != ESP_OK) {
        return result;
    }

    return bcg_wifi_connect(
        ssid,
        password
    );
}

esp_err_t bcg_wifi_clear_credentials(void)
{
    nvs_handle_t handle;

    esp_err_t result = nvs_open(
        BCG_WIFI_NVS_NAMESPACE,
        NVS_READWRITE,
        &handle
    );

    if (result != ESP_OK) {
        return result;
    }

    result = nvs_erase_all(handle);

    if (result == ESP_OK) {
        result = nvs_commit(handle);
    }

    nvs_close(handle);

    if (result == ESP_OK) {
        ESP_LOGI(
            TAG,
            "Saved Wi-Fi credentials erased"
        );
    }

    return result;
}

bool bcg_wifi_is_connected(void)
{
    return s_connected;
}

bcg_wifi_state_t bcg_wifi_get_state(void)
{
    return s_state;
}

unsigned int bcg_wifi_get_retry_count(void)
{
    return s_retry_count;
}

esp_err_t bcg_wifi_get_ip_address(
    char *buffer,
    size_t buffer_size
)
{
    if (buffer == NULL ||
        buffer_size == 0) {
        return ESP_ERR_INVALID_ARG;
    }

    snprintf(
        buffer,
        buffer_size,
        "%s",
        s_ip_address
    );

    return s_connected
        ? ESP_OK
        : ESP_ERR_INVALID_STATE;
}
