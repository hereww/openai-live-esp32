#pragma once

#include "driver/i2c_master.h"
#include "esp_err.h"

// Native portrait (480 x 800). Call once, after lv_init(), on the LVGL task.
// The app owns the shared I2C bus, LVGL tick source and timer loop.
esp_err_t p4_screen_init(i2c_master_bus_handle_t bus);
