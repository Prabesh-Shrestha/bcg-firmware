#include "bcg_ota.h"

#include <string.h>

#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

#include "bcg_config.h"
#include "bcg_wifi.h"

#include "esp_app_desc.h"
#include "esp_crt_bundle.h"
#include "esp_http_client.h"
#include "esp_https_ota.h"
#include "esp_log.h"
#include "esp_ota_ops.h"
#include "esp_system.h"
#include "esp_timer.h"

static const char *TAG = "bcg_ota";

#define OTA_TASK_STACK_SIZE     8192
#define OTA_TASK_PRIORITY       4
#define WIFI_POLL_MS            5000
#define BUSY_RETRY_MS           60000
#define PENDING_RETRY_MS        60000

typedef enum {
    CHECK_FAILED = 0,     /* Could not reach the server or read an image */
    CHECK_UP_TO_DATE,     /* Reached the server, nothing to install */
    CHECK_INSTALL_FAILED, /* Reached the server, download/flash failed */
} check_result_t;

static bool s_initialized = false;
static TaskHandle_t s_task = NULL;
static bcg_ota_busy_callback_t s_busy_callback = NULL;
static bool s_pending_verify = false;
static int64_t s_boot_time_us = 0;

static uint32_t seconds_since_boot(void)
{
    return (uint32_t)((esp_timer_get_time() - s_boot_time_us) / 1000000);
}

static void confirm_running_firmware(void)
{
    if (!s_pending_verify) {
        return;
    }

    esp_err_t result = esp_ota_mark_app_valid_cancel_rollback();

    if (result == ESP_OK) {
        s_pending_verify = false;
        ESP_LOGI(TAG, "New firmware confirmed; rollback cancelled");
    } else {
        ESP_LOGE(
            TAG,
            "Could not confirm firmware: %s",
            esp_err_to_name(result)
        );
    }
}

static bool is_previously_rejected(const char *version)
{
    const esp_partition_t *invalid = esp_ota_get_last_invalid_partition();

    if (invalid == NULL) {
        return false;
    }

    esp_app_desc_t invalid_description;

    if (esp_ota_get_partition_description(
            invalid,
            &invalid_description) != ESP_OK) {
        return false;
    }

    return strncmp(
               invalid_description.version,
               version,
               sizeof(invalid_description.version)) == 0;
}

static check_result_t check_and_install(void)
{
    const esp_app_desc_t *running = esp_app_get_description();

    esp_http_client_config_t http_configuration = {
        .url = BCG_OTA_URL,
        .crt_bundle_attach = esp_crt_bundle_attach,
        .timeout_ms = 20000,
        /* GitHub redirects to a long signed URL with large headers */
        .buffer_size = 4096,
        .buffer_size_tx = 4096,
        .max_redirection_count = 5,
        .keep_alive_enable = true,
    };

    esp_https_ota_config_t ota_configuration = {
        .http_config = &http_configuration,
    };

    ESP_LOGI(TAG, "Checking for update (running %s)", running->version);

    esp_https_ota_handle_t handle = NULL;

    esp_err_t result = esp_https_ota_begin(&ota_configuration, &handle);

    if (result != ESP_OK) {
        ESP_LOGW(
            TAG,
            "Update check failed: %s (no release published yet, or "
            "server unreachable)",
            esp_err_to_name(result)
        );

        return CHECK_FAILED;
    }

    esp_app_desc_t available;

    result = esp_https_ota_get_img_desc(handle, &available);

    if (result != ESP_OK) {
        ESP_LOGW(
            TAG,
            "Could not read the release image header: %s",
            esp_err_to_name(result)
        );

        esp_https_ota_abort(handle);
        return CHECK_FAILED;
    }

    /* The server answered with a valid image: the network path works. */
    confirm_running_firmware();

    if (strncmp(
            available.version,
            running->version,
            sizeof(available.version)) == 0) {
        ESP_LOGI(TAG, "Firmware is up to date (%s)", running->version);
        esp_https_ota_abort(handle);
        return CHECK_UP_TO_DATE;
    }

    if (is_previously_rejected(available.version)) {
        ESP_LOGW(
            TAG,
            "Release %s was rolled back earlier on this device; skipping. "
            "Publish a new version to retry.",
            available.version
        );

        esp_https_ota_abort(handle);
        return CHECK_UP_TO_DATE;
    }

    ESP_LOGI(
        TAG,
        "Installing %s (%s) over %s",
        available.version,
        available.project_name,
        running->version
    );

    int image_size = esp_https_ota_get_image_size(handle);
    int last_logged_percent = -10;

    while (true) {
        result = esp_https_ota_perform(handle);

        if (result != ESP_ERR_HTTPS_OTA_IN_PROGRESS) {
            break;
        }

        if (image_size > 0) {
            int percent =
                (int)((int64_t)esp_https_ota_get_image_len_read(handle) *
                      100 / image_size);

            if (percent >= last_logged_percent + 10) {
                last_logged_percent = percent - (percent % 10);
                ESP_LOGI(TAG, "Download %d%%", last_logged_percent);
            }
        }
    }

    if (result != ESP_OK ||
        !esp_https_ota_is_complete_data_received(handle)) {
        ESP_LOGE(
            TAG,
            "Download failed: %s",
            esp_err_to_name(result)
        );

        esp_https_ota_abort(handle);
        return CHECK_INSTALL_FAILED;
    }

    result = esp_https_ota_finish(handle);

    if (result != ESP_OK) {
        ESP_LOGE(
            TAG,
            "Image rejected: %s",
            esp_err_to_name(result)
        );

        return CHECK_INSTALL_FAILED;
    }

    ESP_LOGI(
        TAG,
        "Update to %s installed; rebooting",
        available.version
    );

    vTaskDelay(pdMS_TO_TICKS(1000));
    esp_restart();

    return CHECK_UP_TO_DATE; /* not reached */
}

/*
 * Sleep until delay_ms has passed by the clock, or until bcg_ota_check_now().
 * A bare ulTaskNotifyTake() is not enough: other ESP-IDF code can leave a
 * notification on this task, which ended the 6 h wait after ~2 minutes.
 */
static volatile bool s_check_requested = false;

static void wait_until_next_check(uint32_t delay_ms)
{
    int64_t deadline_us = esp_timer_get_time() + (int64_t)delay_ms * 1000;

    while (!s_check_requested && esp_timer_get_time() < deadline_us) {
        int64_t left_ms = (deadline_us - esp_timer_get_time()) / 1000;
        if (left_ms > 60000) {
            left_ms = 60000;
        }
        if (left_ms < 1) {
            left_ms = 1;
        }
        ulTaskNotifyTake(pdTRUE, pdMS_TO_TICKS(left_ms));
    }

    s_check_requested = false;
}

static void ota_task(void *argument)
{
    (void)argument;

    bool was_connected = false;

    while (true) {
        if (s_pending_verify &&
            seconds_since_boot() > BCG_OTA_VERIFY_TIMEOUT_S) {
            ESP_LOGE(
                TAG,
                "New firmware never reached the update server in %u s; "
                "rolling back",
                (unsigned)BCG_OTA_VERIFY_TIMEOUT_S
            );

            esp_ota_mark_app_invalid_rollback_and_reboot();
        }

        if (!bcg_wifi_is_connected()) {
            was_connected = false;
            ulTaskNotifyTake(pdTRUE, pdMS_TO_TICKS(WIFI_POLL_MS));
            continue;
        }

        if (!was_connected) {
            was_connected = true;
            vTaskDelay(pdMS_TO_TICKS(BCG_OTA_FIRST_CHECK_DELAY_S * 1000));

            if (!bcg_wifi_is_connected()) {
                continue;
            }
        }

        /* A new firmware must be confirmed even while busy. */
        if (!s_pending_verify &&
            s_busy_callback != NULL &&
            s_busy_callback()) {
            ESP_LOGI(TAG, "Device busy; postponing update check");
            ulTaskNotifyTake(pdTRUE, pdMS_TO_TICKS(BUSY_RETRY_MS));
            continue;
        }

        check_result_t result = check_and_install();

        uint32_t delay_ms;

        if (s_pending_verify) {
            delay_ms = PENDING_RETRY_MS;
        } else if (result == CHECK_UP_TO_DATE) {
            delay_ms = BCG_OTA_CHECK_INTERVAL_S * 1000U;
        } else {
            delay_ms = BCG_OTA_RETRY_INTERVAL_S * 1000U;
        }

        wait_until_next_check(delay_ms);
    }
}

esp_err_t bcg_ota_init(void)
{
    if (s_initialized) {
        return ESP_OK;
    }

    s_boot_time_us = esp_timer_get_time();

    const esp_partition_t *running = esp_ota_get_running_partition();
    const esp_app_desc_t *description = esp_app_get_description();

    esp_ota_img_states_t state;

    if (esp_ota_get_state_partition(running, &state) == ESP_OK &&
        state == ESP_OTA_IMG_PENDING_VERIFY) {
        s_pending_verify = true;
    }

    ESP_LOGI(
        TAG,
        "Running %s %s from %s%s",
        description->project_name,
        description->version,
        running->label,
        s_pending_verify ? " (new, awaiting confirmation)" : ""
    );

    ESP_LOGI(TAG, "Update URL: %s", BCG_OTA_URL);

    s_initialized = true;

    return ESP_OK;
}

void bcg_ota_set_busy_callback(bcg_ota_busy_callback_t callback)
{
    s_busy_callback = callback;
}

esp_err_t bcg_ota_start(void)
{
    if (!s_initialized) {
        return ESP_ERR_INVALID_STATE;
    }

    if (s_task != NULL) {
        return ESP_OK;
    }

    BaseType_t created = xTaskCreate(
        ota_task,
        "bcg_ota",
        OTA_TASK_STACK_SIZE,
        NULL,
        OTA_TASK_PRIORITY,
        &s_task
    );

    if (created != pdPASS) {
        s_task = NULL;
        return ESP_ERR_NO_MEM;
    }

    return ESP_OK;
}

void bcg_ota_check_now(void)
{
    s_check_requested = true;
    if (s_task != NULL) {
        xTaskNotifyGive(s_task);
    }
}
