/*
 * BCG Shell OTA firmware.
 *
 * Shipped on the device before the data server exists. It:
 *   1. samples the daisy-chained sensor boards from boot and streams the
 *      data live to the BCG viewer over USB and Wi-Fi (bcg_stream);
 *   2. connects to the saved Wi-Fi, or opens the setup network
 *      (BCG-Setup-XXXX, page at http://192.168.4.1) to enter one;
 *   3. checks GitHub for a released firmware and installs it (bcg_ota).
 */

#include <stdint.h>

#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

#include "esp_app_desc.h"
#include "esp_err.h"
#include "esp_log.h"
#include "esp_system.h"
#include "esp_timer.h"
#include "esp_wifi.h"
#include "nvs_flash.h"

#include "bcg_config.h"
#include "bcg_ota.h"
#include "bcg_provisioning.h"
#include "bcg_stream.h"
#include "bcg_wifi.h"

static const char *TAG = "bcg_shell_ota";

static TaskHandle_t s_fallback_task_handle = NULL;

static void initialize_nvs(void)
{
    esp_err_t result = nvs_flash_init();

    if (result == ESP_ERR_NVS_NO_FREE_PAGES ||
        result == ESP_ERR_NVS_NEW_VERSION_FOUND) {
        /*
         * This erases the saved Wi-Fi details. NEW_VERSION_FOUND only happens
         * when NVS was written by a newer ESP-IDF than this firmware, so build
         * every firmware for this device with the same ESP-IDF version.
         */
        ESP_LOGE(
            TAG,
            "NVS unusable (%s); erasing saved settings",
            esp_err_to_name(result)
        );

        ESP_ERROR_CHECK(nvs_flash_erase());
        result = nvs_flash_init();
    }

    ESP_ERROR_CHECK(result);
}

static void wifi_fallback_task(void *argument)
{
    (void)argument;

    ESP_LOGW(TAG, "Starting Wi-Fi setup mode after connection failures");

    esp_err_t result = bcg_provisioning_start();

    if (result != ESP_OK) {
        ESP_LOGE(
            TAG,
            "Could not start fallback provisioning: %s",
            esp_err_to_name(result)
        );
    }

    s_fallback_task_handle = NULL;
    vTaskDelete(NULL);
}

static void wifi_fallback_callback(void)
{
    if (s_fallback_task_handle != NULL) {
        return;
    }

    if (xTaskCreate(
            wifi_fallback_task,
            "wifi_fallback",
            6144,
            NULL,
            5,
            &s_fallback_task_handle) != pdPASS) {
        s_fallback_task_handle = NULL;
        ESP_LOGE(TAG, "Failed to create Wi-Fi fallback task");
    }
}

static int setup_network_client_count(void)
{
    wifi_sta_list_t stations;

    if (esp_wifi_ap_get_sta_list(&stations) != ESP_OK) {
        return 0;
    }

    return stations.num;
}

/*
 * The device is unattended. If it is sitting in setup mode with saved Wi-Fi
 * details and nobody is using the setup network, reboot so it tries the saved
 * network again instead of waiting forever (router outage, power cut, etc.).
 */
static void supervise_setup_mode(void)
{
    int64_t idle_since_us = 0;

    while (true) {
        vTaskDelay(pdMS_TO_TICKS(10000));

        bool idle_in_setup =
            bcg_provisioning_is_running() &&
            bcg_wifi_has_saved_credentials() &&
            setup_network_client_count() == 0;

        if (!idle_in_setup) {
            idle_since_us = 0;
            continue;
        }

        int64_t now_us = esp_timer_get_time();

        if (idle_since_us == 0) {
            idle_since_us = now_us;
            continue;
        }

        if (now_us - idle_since_us >
            (int64_t)BCG_PROVISIONING_IDLE_REBOOT_S * 1000000) {
            ESP_LOGW(
                TAG,
                "Setup mode idle for %d s with saved Wi-Fi; rebooting to "
                "retry it",
                BCG_PROVISIONING_IDLE_REBOOT_S
            );

            esp_restart();
        }
    }
}

void app_main(void)
{
    initialize_nvs();

    /* Sampling first: it must never wait on the network. */
    ESP_ERROR_CHECK(bcg_stream_start());

    ESP_LOGI(
        TAG,
        "Starting %s %s on %s",
        BCG_DEVICE_NAME,
        esp_app_get_description()->version,
        bcg_device_id()
    );

    ESP_ERROR_CHECK(bcg_ota_init());
    ESP_ERROR_CHECK(bcg_wifi_init());
    ESP_ERROR_CHECK(bcg_stream_start_network());

    bcg_wifi_set_fallback_callback(wifi_fallback_callback);

    ESP_ERROR_CHECK(bcg_provisioning_init());

    if (bcg_wifi_has_saved_credentials()) {
        ESP_LOGI(TAG, "Saved Wi-Fi credentials found");

        esp_err_t result = bcg_wifi_connect_saved();

        if (result != ESP_OK) {
            ESP_LOGE(
                TAG,
                "Could not start saved Wi-Fi connection: %s",
                esp_err_to_name(result)
            );

            ESP_ERROR_CHECK(bcg_provisioning_start());
        }
    } else {
        ESP_LOGI(TAG, "No saved Wi-Fi credentials; starting setup mode");
        ESP_ERROR_CHECK(bcg_provisioning_start());
    }

    ESP_ERROR_CHECK(bcg_ota_start());

    ESP_LOGI(TAG, "Shell OTA running: streaming data, watching for firmware releases");

    supervise_setup_mode();
}
