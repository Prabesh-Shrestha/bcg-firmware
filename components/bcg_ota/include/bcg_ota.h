#ifndef BCG_OTA_H
#define BCG_OTA_H

#include <stdbool.h>

#include "esp_err.h"

/*
 * Over-the-air updates from a fixed HTTPS URL (a GitHub "latest release"
 * download link, see BCG_OTA_URL).
 *
 * - Checks shortly after Wi-Fi connects, then every BCG_OTA_CHECK_INTERVAL_S.
 * - Reads only the image header first and stops if the version matches the
 *   running firmware, or matches a firmware that was previously rolled back.
 * - After installing, reboots into the new firmware. The new firmware must
 *   also run bcg_ota: it confirms itself once it reaches the update server,
 *   otherwise it is rolled back after BCG_OTA_VERIFY_TIMEOUT_S (or on any
 *   crash/reboot before that).
 */

/* Return true while the device must not be interrupted (e.g. recording). */
typedef bool (*bcg_ota_busy_callback_t)(void);

esp_err_t bcg_ota_init(void);

void bcg_ota_set_busy_callback(bcg_ota_busy_callback_t callback);

esp_err_t bcg_ota_start(void);

/* Wake the OTA task and check for an update now. */
void bcg_ota_check_now(void);

#endif
