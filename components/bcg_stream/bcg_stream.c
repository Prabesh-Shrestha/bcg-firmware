#include "bcg_stream.h"

#include <errno.h>
#include <fcntl.h>
#include <inttypes.h>
#include <stdio.h>
#include <string.h>

#include "freertos/FreeRTOS.h"
#include "freertos/message_buffer.h"
#include "freertos/task.h"

#include "driver/gpio.h"
#include "driver/usb_serial_jtag.h"
#include "driver/usb_serial_jtag_vfs.h"
#include "esp_app_desc.h"
#include "esp_log.h"
#include "esp_rom_sys.h"
#include "esp_timer.h"
#include "lwip/sockets.h"

#include "bcg_config.h"
#include "bcg_provisioning.h"
#include "bcg_wifi.h"

static const char *TAG = "bcg_stream";

#define LINE_MAX_LEN        96
#define USB_BUFFER_BYTES    8192
#define TCP_BUFFER_BYTES    16384

static TaskHandle_t s_sampler_task = NULL;
static MessageBufferHandle_t s_usb_buffer = NULL;
static MessageBufferHandle_t s_tcp_buffer = NULL;
static volatile uint32_t s_samples = 0;
static volatile uint32_t s_dropped = 0;
static volatile int s_tcp_clients = 0;
static bool s_usb_driver = false;

uint32_t bcg_stream_sample_count(void) { return s_samples; }
uint32_t bcg_stream_dropped_count(void) { return s_dropped; }

/* ------------------------------------------------------------------ ADC */

/*
 * Same read sequence as the bcg_sensor_test bring-up firmware, which was
 * verified on the daisy-chained boards: CONVST high, wait for the conversion,
 * then clock 64 bits on each chain (8 at a time, alternating chains), sampling
 * DATA after the rising clock edge.
 */
static void read_chains(uint64_t *chain1, uint64_t *chain2)
{
    gpio_set_level(BCG_PIN_CONVST, 1);
    esp_rom_delay_us(10);                     /* ADS8866 tconv max 8.8 us */

    uint64_t x = 0;
    uint64_t y = 0;

    for (int byte = 0; byte < 8; byte++) {
        for (int bit = 0; bit < 8; bit++) {
            gpio_set_level(BCG_PIN_CLK1, 1);
            esp_rom_delay_us(1);
            x = (x << 1) | (uint64_t)gpio_get_level(BCG_PIN_DATA1);
            gpio_set_level(BCG_PIN_CLK1, 0);
            esp_rom_delay_us(1);
        }
        for (int bit = 0; bit < 8; bit++) {
            gpio_set_level(BCG_PIN_CLK2, 1);
            esp_rom_delay_us(1);
            y = (y << 1) | (uint64_t)gpio_get_level(BCG_PIN_DATA2);
            gpio_set_level(BCG_PIN_CLK2, 0);
            esp_rom_delay_us(1);
        }
    }

    gpio_set_level(BCG_PIN_CONVST, 0);

    *chain1 = x;
    *chain2 = y;
}

static void configure_pins(void)
{
    gpio_config_t outputs = {
        .pin_bit_mask = (1ULL << BCG_PIN_CONVST) |
                        (1ULL << BCG_PIN_CLK1) |
                        (1ULL << BCG_PIN_CLK2),
        .mode = GPIO_MODE_OUTPUT,
    };
    ESP_ERROR_CHECK(gpio_config(&outputs));

    gpio_config_t inputs = {
        .pin_bit_mask = (1ULL << BCG_PIN_DATA1) | (1ULL << BCG_PIN_DATA2),
        .mode = GPIO_MODE_INPUT,
    };
    ESP_ERROR_CHECK(gpio_config(&inputs));

    gpio_set_level(BCG_PIN_CONVST, 0);
    gpio_set_level(BCG_PIN_CLK1, 0);
    gpio_set_level(BCG_PIN_CLK2, 0);
}

/* -------------------------------------------------------------- outputs */

static void publish(const char *line, size_t length)
{
    bool dropped = false;

    if (s_usb_driver && usb_serial_jtag_is_connected()) {
        if (xMessageBufferSend(s_usb_buffer, line, length, 0) != length) {
            dropped = true;
        }
    }

    if (s_tcp_clients > 0) {
        if (xMessageBufferSend(s_tcp_buffer, line, length, 0) != length) {
            dropped = true;
        }
    }

    if (dropped) {
        s_dropped++;
    }
}

static void info_line(char *buffer, size_t size, size_t *length)
{
    char ip[20] = "-";
    const char *state = "offline";

    if (bcg_provisioning_is_running()) {
        state = "setup";
    } else if (bcg_wifi_is_connected()) {
        state = "online";
        if (bcg_wifi_get_ip_address(ip, sizeof(ip)) != ESP_OK) {
            strcpy(ip, "-");
        }
    }

    *length = (size_t)snprintf(
        buffer, size, "I,%s,%s,%s,%s\n",
        bcg_device_id(), esp_app_get_description()->version, ip, state
    );
}

static void sample_timer_callback(void *argument)
{
    (void)argument;
    xTaskNotifyGive(s_sampler_task);
}

static void sampler_task(void *argument)
{
    (void)argument;

    char line[LINE_MAX_LEN];
    uint32_t seq = 0;
    int64_t last_info_us = 0;

    for (;;) {
        ulTaskNotifyTake(pdTRUE, portMAX_DELAY);

        int64_t t_us = esp_timer_get_time();
        uint64_t chain1 = 0;
        uint64_t chain2 = 0;
        read_chains(&chain1, &chain2);

        int length = snprintf(
            line, sizeof(line), "S,%" PRIu32 ",%" PRId64 ",%016" PRIx64 ",%016" PRIx64 "\n",
            seq++, t_us, chain1, chain2
        );
        publish(line, (size_t)length);
        s_samples++;

        if (t_us - last_info_us > (int64_t)BCG_STREAM_INFO_INTERVAL_S * 1000000) {
            last_info_us = t_us;
            size_t info_length = 0;
            info_line(line, sizeof(line), &info_length);
            publish(line, info_length);
        }
    }
}

/* USB: drain the message buffer into the USB serial driver without blocking. */
static void usb_writer_task(void *argument)
{
    (void)argument;

    char line[LINE_MAX_LEN];

    for (;;) {
        size_t length = xMessageBufferReceive(s_usb_buffer, line, sizeof(line), portMAX_DELAY);
        if (length > 0 && usb_serial_jtag_is_connected()) {
            /* 20 ms at most: if the computer stops reading, lines are dropped */
            usb_serial_jtag_write_bytes(line, length, pdMS_TO_TICKS(20));
        }
    }
}

/* ------------------------------------------------------------------ TCP */

static int s_clients[BCG_STREAM_MAX_CLIENTS];

static void close_client(int index)
{
    if (s_clients[index] >= 0) {
        close(s_clients[index]);
        s_clients[index] = -1;
        s_tcp_clients--;
        ESP_LOGI(TAG, "Viewer disconnected (%d connected)", s_tcp_clients);
    }
}

static void send_to_client(int index, const char *data, size_t length)
{
    if (s_clients[index] < 0) {
        return;
    }

    int sent = send(s_clients[index], data, length, MSG_DONTWAIT);

    if (sent == (int)length) {
        return;
    }

    if (sent < 0 && (errno == EAGAIN || errno == EWOULDBLOCK)) {
        s_dropped++;        /* link busy: skip this line for this viewer */
        return;
    }

    /* error, or a partial line that would corrupt the stream */
    close_client(index);
}

static void tcp_task(void *argument)
{
    (void)argument;

    for (int i = 0; i < BCG_STREAM_MAX_CLIENTS; i++) {
        s_clients[i] = -1;
    }

    int listener = -1;
    char line[LINE_MAX_LEN];

    for (;;) {
        if (listener < 0) {
            listener = socket(AF_INET, SOCK_STREAM, IPPROTO_IP);
            if (listener < 0) {
                vTaskDelay(pdMS_TO_TICKS(1000));
                continue;
            }
            int yes = 1;
            setsockopt(listener, SOL_SOCKET, SO_REUSEADDR, &yes, sizeof(yes));

            struct sockaddr_in address = {
                .sin_family = AF_INET,
                .sin_port = htons(BCG_STREAM_TCP_PORT),
                .sin_addr.s_addr = htonl(INADDR_ANY),
            };

            if (bind(listener, (struct sockaddr *)&address, sizeof(address)) != 0 ||
                listen(listener, 2) != 0) {
                close(listener);
                listener = -1;
                vTaskDelay(pdMS_TO_TICKS(1000));
                continue;
            }

            fcntl(listener, F_SETFL, fcntl(listener, F_GETFL, 0) | O_NONBLOCK);
            ESP_LOGI(TAG, "Data stream on TCP port %d", BCG_STREAM_TCP_PORT);
        }

        /* accept new viewers */
        struct sockaddr_in peer;
        socklen_t peer_length = sizeof(peer);
        int client = accept(listener, (struct sockaddr *)&peer, &peer_length);

        if (client >= 0) {
            int slot = -1;
            for (int i = 0; i < BCG_STREAM_MAX_CLIENTS; i++) {
                if (s_clients[i] < 0) {
                    slot = i;
                    break;
                }
            }

            if (slot < 0) {
                close(client);
            } else {
                int yes = 1;
                setsockopt(client, IPPROTO_TCP, TCP_NODELAY, &yes, sizeof(yes));
                s_clients[slot] = client;
                s_tcp_clients++;
                ESP_LOGI(TAG, "Viewer connected from %s (%d connected)",
                         inet_ntoa(peer.sin_addr), s_tcp_clients);

                size_t length = 0;
                info_line(line, sizeof(line), &length);
                send_to_client(slot, line, length);
            }
        }

        /* forward queued lines to every viewer */
        size_t length = xMessageBufferReceive(s_tcp_buffer, line, sizeof(line), pdMS_TO_TICKS(50));

        while (length > 0) {
            for (int i = 0; i < BCG_STREAM_MAX_CLIENTS; i++) {
                send_to_client(i, line, length);
            }
            length = xMessageBufferReceive(s_tcp_buffer, line, sizeof(line), 0);
        }

        /* notice viewers that went away (no data arrives from them) */
        for (int i = 0; i < BCG_STREAM_MAX_CLIENTS; i++) {
            if (s_clients[i] >= 0) {
                char scratch[16];
                int got = recv(s_clients[i], scratch, sizeof(scratch), MSG_DONTWAIT);
                if (got == 0 || (got < 0 && errno != EAGAIN && errno != EWOULDBLOCK)) {
                    close_client(i);
                }
            }
        }
    }
}

/* --------------------------------------------------------------- beacon */

static void beacon_task(void *argument)
{
    (void)argument;

    int sock = -1;

    for (;;) {
        vTaskDelay(pdMS_TO_TICKS(BCG_STREAM_BEACON_INTERVAL_MS));

        if (!bcg_wifi_is_connected()) {
            continue;
        }

        if (sock < 0) {
            sock = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
            if (sock < 0) {
                continue;
            }
            int yes = 1;
            setsockopt(sock, SOL_SOCKET, SO_BROADCAST, &yes, sizeof(yes));
        }

        char ip[20];
        if (bcg_wifi_get_ip_address(ip, sizeof(ip)) != ESP_OK) {
            continue;
        }

        char message[96];
        int length = snprintf(
            message, sizeof(message), "BCGBEACON,%s,%s,%s,%d",
            bcg_device_id(), esp_app_get_description()->version, ip, BCG_STREAM_TCP_PORT
        );

        struct sockaddr_in destination = {
            .sin_family = AF_INET,
            .sin_port = htons(BCG_STREAM_BEACON_PORT),
            .sin_addr.s_addr = htonl(INADDR_BROADCAST),
        };

        if (sendto(sock, message, length, 0,
                   (struct sockaddr *)&destination, sizeof(destination)) < 0) {
            close(sock);
            sock = -1;
        }
    }
}

/* ---------------------------------------------------------------- start */

esp_err_t bcg_stream_start(void)
{
    configure_pins();

    usb_serial_jtag_driver_config_t usb_config = USB_SERIAL_JTAG_DRIVER_CONFIG_DEFAULT();
    usb_config.tx_buffer_size = 4096;
    usb_config.rx_buffer_size = 256;

    if (usb_serial_jtag_driver_install(&usb_config) == ESP_OK) {
        /* console logs now go through the driver too (dropped if nobody reads) */
        usb_serial_jtag_vfs_use_driver();
        s_usb_driver = true;
    } else {
        ESP_LOGW(TAG, "USB serial driver not installed; USB data stream disabled");
    }

    s_usb_buffer = xMessageBufferCreate(USB_BUFFER_BYTES);
    s_tcp_buffer = xMessageBufferCreate(TCP_BUFFER_BYTES);

    if (s_usb_buffer == NULL || s_tcp_buffer == NULL) {
        return ESP_ERR_NO_MEM;
    }

    /* sampler runs above Wi-Fi so the sample clock stays steady */
    if (xTaskCreate(sampler_task, "bcg_sampler", 4096, NULL,
                    configMAX_PRIORITIES - 2, &s_sampler_task) != pdPASS ||
        xTaskCreate(usb_writer_task, "bcg_usb_out", 3072, NULL, 4, NULL) != pdPASS) {
        return ESP_ERR_NO_MEM;
    }

    const esp_timer_create_args_t timer_args = {
        .callback = sample_timer_callback,
        .name = "bcg_sample",
    };
    esp_timer_handle_t timer;
    ESP_ERROR_CHECK(esp_timer_create(&timer_args, &timer));
    ESP_ERROR_CHECK(esp_timer_start_periodic(timer, 1000000 / BCG_SAMPLE_RATE_HZ));

    ESP_LOGI(TAG, "Sampling %d Hz on 2 chains; streaming on USB", BCG_SAMPLE_RATE_HZ);

    return ESP_OK;
}

esp_err_t bcg_stream_start_network(void)
{
    if (xTaskCreate(tcp_task, "bcg_tcp_out", 4096, NULL, 5, NULL) != pdPASS ||
        xTaskCreate(beacon_task, "bcg_beacon", 3072, NULL, 3, NULL) != pdPASS) {
        return ESP_ERR_NO_MEM;
    }

    return ESP_OK;
}
