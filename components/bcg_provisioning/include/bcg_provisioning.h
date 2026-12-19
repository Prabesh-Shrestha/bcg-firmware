#ifndef BCG_PROVISIONING_H
#define BCG_PROVISIONING_H

#include <stdbool.h>

#include "esp_err.h"

esp_err_t bcg_provisioning_init(void);
esp_err_t bcg_provisioning_start(void);
esp_err_t bcg_provisioning_stop(void);

bool bcg_provisioning_is_running(void);

#endif
