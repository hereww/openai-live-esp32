#pragma once

#include "driver/i2c_master.h"
#include "live_esp32.h"

#ifdef __cplusplus
extern "C" {
#endif

// Configure once, before live_esp32_init(). The shared I2C bus stays
// caller-owned.
esp_err_t p4_audio_init(i2c_master_bus_handle_t bus, live_esp32_config_t *cfg);

#ifdef __cplusplus
}
#endif
