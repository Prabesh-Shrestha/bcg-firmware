#include <stdint.h>
#include <stdio.h>

#include "esp_mac.h"

#include "bcg_config.h"

static char s_device_id[16];
static char s_setup_ssid[32];

static void load_identity(void)
{
    if (s_device_id[0] != '\0') {
        return;
    }

    uint8_t mac[6] = {0};
    esp_read_mac(mac, ESP_MAC_WIFI_STA);

    snprintf(s_device_id, sizeof(s_device_id), BCG_DEVICE_ID_PREFIX "%02X%02X", mac[4], mac[5]);
    snprintf(s_setup_ssid, sizeof(s_setup_ssid), BCG_PROVISIONING_AP_SSID_PREFIX "%02X%02X",
             mac[4], mac[5]);
}

const char *bcg_device_id(void)
{
    load_identity();
    return s_device_id;
}

const char *bcg_setup_ssid(void)
{
    load_identity();
    return s_setup_ssid;
}
