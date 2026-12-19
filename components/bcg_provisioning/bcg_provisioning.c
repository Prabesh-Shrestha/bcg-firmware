#include "bcg_provisioning.h"

#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "bcg_config.h"
#include "bcg_wifi.h"

#include "esp_http_server.h"
#include "esp_log.h"
#include "esp_system.h"
#include "esp_timer.h"

static const char *TAG = "bcg_provisioning";

static httpd_handle_t s_server = NULL;
static bool s_initialized = false;

static const char SETUP_PAGE[] =
"<!DOCTYPE html>"
"<html lang=\"en\">"
"<head>"
"<meta charset=\"UTF-8\">"
"<meta name=\"viewport\" content=\"width=device-width,initial-scale=1\">"
"<title>BCG Device Setup</title>"
"<style>"
"body{font-family:Arial,sans-serif;background:#f4f6f8;margin:0;padding:20px;}"
".card{max-width:430px;margin:40px auto;background:white;padding:28px;"
"border-radius:14px;box-shadow:0 6px 25px rgba(0,0,0,.12);}"
"h1{font-size:24px;margin-top:0;color:#17202a;}"
"p{color:#566573;line-height:1.5;}"
"label{display:block;margin-top:18px;margin-bottom:6px;font-weight:bold;}"
"input{box-sizing:border-box;width:100%;padding:12px;border:1px solid #bbb;"
"border-radius:7px;font-size:16px;}"
"button{width:100%;margin-top:22px;padding:13px;border:0;border-radius:7px;"
"background:#1769aa;color:white;font-size:16px;font-weight:bold;}"
".note{font-size:13px;color:#6c757d;margin-top:18px;}"
"</style>"
"</head>"
"<body>"
"<div class=\"card\">"
"<h1>BCG Device Setup</h1>"
"<p>Enter the Wi-Fi network this device should use. It will restart and connect to it.</p>"
"<form method=\"POST\" action=\"/save\">"
"<label for=\"ssid\">Home Wi-Fi name</label>"
"<input id=\"ssid\" name=\"ssid\" type=\"text\" maxlength=\"32\" required>"
"<label for=\"password\">Wi-Fi password</label>"
"<input id=\"password\" name=\"password\" type=\"password\" maxlength=\"64\">"
"<button type=\"submit\">Save and connect</button>"
"</form>"
"<p class=\"note\">The ESP32-C6 supports 2.4 GHz Wi-Fi. Use the 2.4 GHz network name if your router separates its bands.</p>"
"</div>"
"</body>"
"</html>";

static const char SUCCESS_PAGE[] =
"<!DOCTYPE html>"
"<html lang=\"en\">"
"<head>"
"<meta charset=\"UTF-8\">"
"<meta name=\"viewport\" content=\"width=device-width,initial-scale=1\">"
"<title>Wi-Fi Saved</title>"
"<style>"
"body{font-family:Arial,sans-serif;background:#f4f6f8;padding:20px;}"
".card{max-width:430px;margin:40px auto;background:white;padding:28px;"
"border-radius:14px;box-shadow:0 6px 25px rgba(0,0,0,.12);}"
"h1{color:#1e8449;}p{color:#566573;line-height:1.5;}"
"</style>"
"</head>"
"<body>"
"<div class=\"card\">"
"<h1>Settings saved</h1>"
"<p>The device is restarting now and will connect to your Wi-Fi.</p>"
"<p>You can reconnect your phone to your normal network. If the password was wrong, the setup network will appear again in about a minute.</p>"
"</div>"
"</body>"
"</html>";

static int hex_value(char character)
{
    if (character >= '0' && character <= '9') {
        return character - '0';
    }

    if (character >= 'a' && character <= 'f') {
        return character - 'a' + 10;
    }

    if (character >= 'A' && character <= 'F') {
        return character - 'A' + 10;
    }

    return -1;
}

static void url_decode(
    const char *source,
    char *destination,
    size_t destination_size
)
{
    if (source == NULL || destination == NULL ||
        destination_size == 0) {
        return;
    }

    size_t destination_index = 0;

    while (*source != '\0' &&
           destination_index + 1 < destination_size) {
        if (*source == '+') {
            destination[destination_index++] = ' ';
            source++;
            continue;
        }

        if (*source == '%' &&
            source[1] != '\0' &&
            source[2] != '\0') {
            int high = hex_value(source[1]);
            int low = hex_value(source[2]);

            if (high >= 0 && low >= 0) {
                destination[destination_index++] =
                    (char)((high << 4) | low);

                source += 3;
                continue;
            }
        }

        destination[destination_index++] = *source;
        source++;
    }

    destination[destination_index] = '\0';
}

static esp_err_t extract_form_value(
    const char *body,
    const char *key,
    char *output,
    size_t output_size
)
{
    if (body == NULL || key == NULL ||
        output == NULL || output_size == 0) {
        return ESP_ERR_INVALID_ARG;
    }

    char search_key[48];

    int written = snprintf(
        search_key,
        sizeof(search_key),
        "%s=",
        key
    );

    if (written <= 0 ||
        (size_t)written >= sizeof(search_key)) {
        return ESP_ERR_INVALID_SIZE;
    }

    const char *value_start = strstr(body, search_key);

    if (value_start == NULL) {
        return ESP_ERR_NOT_FOUND;
    }

    value_start += strlen(search_key);

    const char *value_end = strchr(value_start, '&');

    size_t encoded_length =
        value_end == NULL
            ? strlen(value_start)
            : (size_t)(value_end - value_start);

    char encoded_value[128];

    if (encoded_length >= sizeof(encoded_value)) {
        return ESP_ERR_INVALID_SIZE;
    }

    memcpy(encoded_value, value_start, encoded_length);
    encoded_value[encoded_length] = '\0';

    url_decode(
        encoded_value,
        output,
        output_size
    );

    return ESP_OK;
}

static esp_err_t root_handler(httpd_req_t *request)
{
    ESP_LOGI(TAG, "Setup page opened");

    httpd_resp_set_type(request, "text/html");
    httpd_resp_set_hdr(
        request,
        "Cache-Control",
        "no-store"
    );

    return httpd_resp_send(
        request,
        SETUP_PAGE,
        HTTPD_RESP_USE_STRLEN
    );
}

static void restart_callback(void *argument)
{
    (void)argument;
    esp_restart();
}

static esp_err_t save_handler(httpd_req_t *request)
{
    if (request->content_len <= 0 ||
        request->content_len > 512) {
        httpd_resp_send_err(
            request,
            HTTPD_400_BAD_REQUEST,
            "Invalid form data"
        );

        return ESP_FAIL;
    }

    char body[513];

    int total_received = 0;

    while (total_received < request->content_len) {
        int received = httpd_req_recv(
            request,
            body + total_received,
            request->content_len - total_received
        );

        if (received == HTTPD_SOCK_ERR_TIMEOUT) {
            continue;
        }

        if (received <= 0) {
            httpd_resp_send_err(
                request,
                HTTPD_500_INTERNAL_SERVER_ERROR,
                "Failed to receive form data"
            );

            return ESP_FAIL;
        }

        total_received += received;
    }

    body[total_received] = '\0';

    char ssid[BCG_WIFI_MAX_SSID_LENGTH + 1] = {0};
    char password[BCG_WIFI_MAX_PASSWORD_LENGTH + 1] = {0};

    esp_err_t result = extract_form_value(
        body,
        "ssid",
        ssid,
        sizeof(ssid)
    );

    if (result != ESP_OK || strlen(ssid) == 0) {
        httpd_resp_send_err(
            request,
            HTTPD_400_BAD_REQUEST,
            "Wi-Fi name is required"
        );

        return ESP_FAIL;
    }

    result = extract_form_value(
        body,
        "password",
        password,
        sizeof(password)
    );

    if (result == ESP_ERR_NOT_FOUND) {
        password[0] = '\0';
        result = ESP_OK;
    }

    if (result != ESP_OK) {
        httpd_resp_send_err(
            request,
            HTTPD_400_BAD_REQUEST,
            "Invalid Wi-Fi password"
        );

        return ESP_FAIL;
    }

    ESP_LOGI(TAG, "Received Wi-Fi configuration for '%s'", ssid);

    result = bcg_wifi_save_credentials(ssid, password);

    if (result != ESP_OK) {
        ESP_LOGE(
            TAG,
            "Failed to save credentials: %s",
            esp_err_to_name(result)
        );

        httpd_resp_send_err(
            request,
            HTTPD_500_INTERNAL_SERVER_ERROR,
            "Failed to save Wi-Fi settings"
        );

        return ESP_FAIL;
    }

    /*
     * Send the page before beginning connection work so the phone receives
     * a complete response while still attached to the setup network.
     */
    httpd_resp_set_type(request, "text/html");

    esp_err_t response_result = httpd_resp_send(
        request,
        SUCCESS_PAGE,
        HTTPD_RESP_USE_STRLEN
    );

    /*
     * Restart so the device boots cleanly into station mode with the new
     * network (the setup network closes). Delay so the page reaches the phone.
     */
    ESP_LOGI(TAG, "Wi-Fi saved; restarting in 3 s to connect");

    const esp_timer_create_args_t restart_args = {
        .callback = restart_callback,
        .name = "prov_restart",
    };
    esp_timer_handle_t restart_timer;

    if (esp_timer_create(&restart_args, &restart_timer) == ESP_OK) {
        esp_timer_start_once(restart_timer, 3 * 1000 * 1000);
    } else {
        esp_restart();
    }

    return response_result;
}

static esp_err_t not_found_handler(
    httpd_req_t *request,
    httpd_err_code_t error
)
{
    (void)error;

    /* Any other path on the device goes to the setup page. */
    httpd_resp_set_status(request, "302 Found");
    httpd_resp_set_hdr(request, "Location", "/");
    httpd_resp_send(request, NULL, 0);

    return ESP_OK;
}

esp_err_t bcg_provisioning_init(void)
{
    s_initialized = true;

    ESP_LOGI(TAG, "Provisioning component initialized");

    return ESP_OK;
}

esp_err_t bcg_provisioning_start(void)
{
    if (!s_initialized) {
        return ESP_ERR_INVALID_STATE;
    }

    if (s_server != NULL) {
        return ESP_OK;
    }

    esp_err_t result = bcg_wifi_start_provisioning_ap();

    if (result != ESP_OK) {
        ESP_LOGE(
            TAG,
            "Failed to start setup AP: %s",
            esp_err_to_name(result)
        );

        return result;
    }

    httpd_config_t configuration =
        HTTPD_DEFAULT_CONFIG();

    configuration.stack_size = 8192;
    configuration.max_uri_handlers = 8;
    configuration.lru_purge_enable = true;

    result = httpd_start(
        &s_server,
        &configuration
    );

    if (result != ESP_OK) {
        ESP_LOGE(
            TAG,
            "Failed to start setup web server: %s",
            esp_err_to_name(result)
        );

        s_server = NULL;
        return result;
    }

    const httpd_uri_t root_uri = {
        .uri = "/",
        .method = HTTP_GET,
        .handler = root_handler,
        .user_ctx = NULL
    };

    const httpd_uri_t save_uri = {
        .uri = "/save",
        .method = HTTP_POST,
        .handler = save_handler,
        .user_ctx = NULL
    };

    result = httpd_register_uri_handler(
        s_server,
        &root_uri
    );

    if (result != ESP_OK) {
        bcg_provisioning_stop();
        return result;
    }

    result = httpd_register_uri_handler(
        s_server,
        &save_uri
    );

    if (result != ESP_OK) {
        bcg_provisioning_stop();
        return result;
    }

    httpd_register_err_handler(
        s_server,
        HTTPD_404_NOT_FOUND,
        not_found_handler
    );

    ESP_LOGI(TAG, "Setup web server started");
    ESP_LOGI(TAG, "Connect phone to: %s", bcg_setup_ssid());
    ESP_LOGI(TAG, "Setup password: %s", BCG_PROVISIONING_AP_PASSWORD);
    ESP_LOGI(TAG, "Open: http://" BCG_PROVISIONING_AP_IP);

    return ESP_OK;
}

esp_err_t bcg_provisioning_stop(void)
{
    if (s_server == NULL) {
        return ESP_OK;
    }

    esp_err_t result = httpd_stop(s_server);

    if (result == ESP_OK) {
        s_server = NULL;
        ESP_LOGI(TAG, "Provisioning web server stopped");
    }

    return result;
}

bool bcg_provisioning_is_running(void)
{
    return s_server != NULL;
}
