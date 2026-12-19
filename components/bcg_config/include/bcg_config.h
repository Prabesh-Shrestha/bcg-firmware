#ifndef BCG_CONFIG_H
#define BCG_CONFIG_H

/*
 * Shell OTA firmware configuration.
 *
 * The Wi-Fi NVS namespace/keys match bcg_home_node and the original shell,
 * so Wi-Fi details saved here are reused by any later firmware installed over
 * the air.
 */

/* Device identity: "BCG-XXXX" from the last two bytes of the Wi-Fi MAC */
#define BCG_DEVICE_NAME                  "shell-ota"
#define BCG_DEVICE_ID_PREFIX             "BCG-"
const char *bcg_device_id(void);         /* e.g. "BCG-1A2B" */
const char *bcg_setup_ssid(void);        /* e.g. "BCG-Setup-1A2B" */

/* Wi-Fi setup network (opened when the saved Wi-Fi cannot be reached) */
#define BCG_PROVISIONING_AP_SSID_PREFIX  "BCG-Setup-"
#define BCG_PROVISIONING_AP_PASSWORD     "BCGsetup123"
#define BCG_PROVISIONING_AP_CHANNEL      1
#define BCG_PROVISIONING_MAX_CLIENTS     4
#define BCG_PROVISIONING_AP_IP           "192.168.4.1"

/*
 * If Wi-Fi details are saved but the device has been in setup mode this long
 * with no phone connected to the setup network, reboot and try the saved
 * network again (e.g. the router was off for a while).
 */
#define BCG_PROVISIONING_IDLE_REBOOT_S   (5 * 60)

/* NVS */
#define BCG_WIFI_NVS_NAMESPACE           "bcg_wifi"
#define BCG_WIFI_NVS_SSID_KEY            "ssid"
#define BCG_WIFI_NVS_PASSWORD_KEY        "password"

/*
 * Over-the-air updates.
 *
 * The device downloads the asset named bcg_firmware.bin from the release
 * marked "Latest" on GitHub, and installs it if its version differs from the
 * running one. The repository must be public.
 */
#define BCG_OTA_GITHUB_REPO              "Prabesh-Shrestha/bcg-firmware"
#define BCG_OTA_URL \
    "https://github.com/" BCG_OTA_GITHUB_REPO "/releases/latest/download/bcg_firmware.bin"

/* How often to look for a new release once online */
#define BCG_OTA_CHECK_INTERVAL_S         (6 * 60 * 60)
/* Retry delay after a failed check (no network, no release yet, ...) */
#define BCG_OTA_RETRY_INTERVAL_S         (15 * 60)
/* Delay between Wi-Fi coming up and the first check */
#define BCG_OTA_FIRST_CHECK_DELAY_S      10
/*
 * A freshly installed firmware must reach the update server within this time
 * or it is rolled back to the previous one.
 */
#define BCG_OTA_VERIFY_TIMEOUT_S         (15 * 60)

/*
 * Sensor sampling (main board -> RJ45 -> daisy-chained sensor boards).
 * Same pins and timing as the bcg_sensor_test bring-up firmware.
 */
#define BCG_PIN_CONVST                   0
#define BCG_PIN_DATA1                    1
#define BCG_PIN_CLK1                     21
#define BCG_PIN_DATA2                    2
#define BCG_PIN_CLK2                     22
#define BCG_SAMPLE_RATE_HZ               256

/* Live data stream for the BCG viewer */
#define BCG_STREAM_TCP_PORT              3333
#define BCG_STREAM_BEACON_PORT           3334
#define BCG_STREAM_BEACON_INTERVAL_MS    2000
#define BCG_STREAM_INFO_INTERVAL_S       5
#define BCG_STREAM_MAX_CLIENTS           3

#endif
