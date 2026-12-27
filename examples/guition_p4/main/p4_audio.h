#pragma once

#include "driver/i2c_master.h"
#include "live_esp32.h"

#ifdef __cplusplus
extern "C" {
#endif

// Probe the codec once. The shared I2C bus stays caller-owned.
esp_err_t p4_audio_init(i2c_master_bus_handle_t bus);
// Only attach the local level probe for an unprovisioned SDK instance.
void p4_audio_bind(live_esp32_config_t *cfg, bool offline);

#ifdef __cplusplus
}
#endif
