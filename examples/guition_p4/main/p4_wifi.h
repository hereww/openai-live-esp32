#pragma once

#include "esp_err.h"
#include <stdbool.h>

#ifdef __cplusplus
extern "C" {
#endif

// Call once from a task after esp_netif_init and the default event loop.
// An explicit empty password selects an open network. No credentials are saved.
// ESP_OK means the station was started, not that it has an address yet.
esp_err_t p4_wifi_start(const char *ssid, const char *password);

// Poll from one task. Requires an IPv4 address and a clock synchronized by
// SNTP. Reports a lost/replaced address for at least one poll so Live can
// reconnect.
bool p4_wifi_ready(void);

#ifdef __cplusplus
}
#endif
