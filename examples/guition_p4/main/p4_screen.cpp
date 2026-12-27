// SPDX-FileCopyrightText: 2023-2024 Espressif Systems (Shanghai) CO LTD
// SPDX-License-Identifier: Apache-2.0
//
// The ST7701S registers and timings below come from GUITION's JC4880P443C_I_W
// ESP-IDF_5.5.4/esp_brookesia_phone BSP (guitionofficial/P4-series, V2.2).
// Source commit c2dfeca968a0dc30fbb50c05a740cc91c1d3c43c, component
// espressif__esp_lcd_st7701/esp_lcd_st7701_mipi.c, panel data only.
// Modified to supply the panel data to the registry driver. This example
// binds the hardware directly to the application's LVGL 9 event loop.
#include "p4_screen.h"

#include "driver/gpio.h"
#include "esp_attr.h"
#include "esp_check.h"
#include "esp_lcd_io_i2c.h"
#include "esp_lcd_mipi_dsi.h"
#include "esp_lcd_panel_io.h"
#include "esp_lcd_panel_ops.h"
#include "esp_lcd_st7701.h"
#include "esp_lcd_touch_gt911.h"
#include "esp_ldo_regulator.h"
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "lvgl.h"

namespace {
constexpr char tag[] = "p4_screen";
constexpr int width = 480;
constexpr int height = 800;
constexpr gpio_num_t backlight = GPIO_NUM_23;

template <size_t N>
constexpr st7701_lcd_init_cmd_t command(int reg, const char (&payload)[N],
                                        unsigned delay_ms = 0) {
  // Count embedded zero bytes, excluding only the string terminator.
  return {reg, payload, N - 1, delay_ms};
}

constexpr st7701_lcd_init_cmd_t panel_commands[] = {
    command(0xFF, "\x77\x01\x00\x00\x13"),
    command(0xEF, "\x08"),
    command(0xFF, "\x77\x01\x00\x00\x10"),
    command(0xC0, "\x63\x00"),
    command(0xC1, "\x0d\x02"),
    command(0xC2, "\x10\x08"),
    command(0xCC, "\x10"),
    command(0xB0,
            "\x80\x09\x53\x0c\xd0\x07\x0c\x09\x09\x28\x06\xd4\x13\x69\x2b\x71"),
    command(0xB1,
            "\x80\x94\x5a\x10\xd3\x06\x0a\x08\x08\x25\x03\xd3\x12\x66\x6a\x0d"),
    command(0xFF, "\x77\x01\x00\x00\x11"),
    command(0xB0, "\x5d"),
    command(0xB1, "\x58"),
    command(0xB2, "\x87"),
    command(0xB3, "\x80"),
    command(0xB5, "\x4e"),
    command(0xB7, "\x85"),
    command(0xB8, "\x21"),
    command(0xB9, "\x10\x1f"),
    command(0xBB, "\x03"),
    command(0xBC, "\x00"),
    command(0xC1, "\x78"),
    command(0xC2, "\x78"),
    command(0xD0, "\x88"),
    command(0xE0, "\x00\x3a\x02"),
    command(0xE1, "\x04\xa0\x00\xa0\x05\xa0\x00\xa0\x00\x40\x40"),
    command(0xE2, "\x30\x00\x40\x40\x32\xa0\x00\xa0\x00\xa0\x00\xa0\x00"),
    command(0xE3, "\x00\x00\x33\x33"),
    command(0xE4, "\x44\x44"),
    command(0xE5,
            "\x09\x2e\xa0\xa0\x0b\x30\xa0\xa0\x05\x2a\xa0\xa0\x07\x2c\xa0\xa0"),
    command(0xE6, "\x00\x00\x33\x33"),
    command(0xE7, "\x44\x44"),
    command(0xE8,
            "\x08\x2d\xa0\xa0\x0a\x2f\xa0\xa0\x04\x29\xa0\xa0\x06\x2b\xa0\xa0"),
    command(0xEB, "\x00\x00\x4e\x4e\x00\x00\x00"),
    command(0xEC, "\x08\x01"),
    command(0xED,
            "\xb0\x2b\x98\xa4\x56\x7f\xff\xff\xff\xff\xf7\x65\x4a\x89\xb2\x0b"),
    command(0xEF, "\x08\x08\x08\x45\x3f\x54"),
    command(0xFF, "\x77\x01\x00\x00\x00"),
    command(0x11, "\x00", 120),
    command(0x29, "\x00", 20),
};

struct Screen {
  esp_ldo_channel_handle_t power;
  esp_lcd_dsi_bus_handle_t dsi;
  esp_lcd_panel_io_handle_t dbi;
  esp_lcd_panel_handle_t panel;
  esp_lcd_panel_io_handle_t touch_io;
  esp_lcd_touch_handle_t touch;
  lv_display_t *display;
  lv_indev_t *pointer;
  SemaphoreHandle_t frame_done;
};

Screen screen{};

bool IRAM_ATTR frame_complete(esp_lcd_panel_handle_t,
                              esp_lcd_dpi_panel_event_data_t *, void *context) {
  BaseType_t wake = pdFALSE;
  xSemaphoreGiveFromISR(static_cast<SemaphoreHandle_t>(context), &wake);
  return wake == pdTRUE;
}

void flush(lv_display_t *display, const lv_area_t *, uint8_t *pixels) {
  // DIRECT mode updates one of the DPI driver's two PSRAM framebuffers.
  // Publish only a complete frame, then wait for scan-out to release the old
  // one.
  if (lv_display_flush_is_last(display)) {
    static bool frame_seen = false;
    static bool timed_out = false;
    esp_err_t err =
        esp_lcd_panel_draw_bitmap(screen.panel, 0, 0, width, height, pixels);
    if (err == ESP_OK) {
      xSemaphoreTake(screen.frame_done, 0); // Discard an older completion.
      if (xSemaphoreTake(screen.frame_done, pdMS_TO_TICKS(80)) == pdTRUE) {
        if (!frame_seen || timed_out)
          ESP_LOGI(tag, "DSI scan-out active");
        frame_seen = true;
        timed_out = false;
      } else if (!timed_out) {
        ESP_LOGW(tag, "DSI frame timeout");
        timed_out = true;
      }
    } else {
      ESP_LOGE(tag, "DSI frame failed: %s", esp_err_to_name(err));
    }
  }
  lv_display_flush_ready(display);
}

void read_pointer(lv_indev_t *, lv_indev_data_t *data) {
  static lv_point_t last{};
  static bool seen_touch = false;
  esp_lcd_touch_point_data_t point{};
  uint8_t count = 0;
  data->state = LV_INDEV_STATE_RELEASED;
  if (esp_lcd_touch_read_data(screen.touch) == ESP_OK &&
      esp_lcd_touch_get_data(screen.touch, &point, &count, 1) == ESP_OK &&
      count && point.x < width && point.y < height) {
    last = {point.x, point.y};
    data->state = LV_INDEV_STATE_PRESSED;
    if (!seen_touch) {
      ESP_LOGI(tag, "GT911 first touch detected");
      seen_touch = true;
    }
  }
  data->point = last;
}

esp_err_t start_panel() {
  gpio_config_t light{};
  light.pin_bit_mask = 1ULL << backlight;
  light.mode = GPIO_MODE_OUTPUT;
  ESP_RETURN_ON_ERROR(gpio_config(&light), tag, "backlight GPIO");
  ESP_RETURN_ON_ERROR(gpio_set_level(backlight, 0), tag, "backlight off");

  esp_ldo_channel_config_t supply{};
  supply.chan_id = 3;
  supply.voltage_mv = 2500;
  ESP_RETURN_ON_ERROR(esp_ldo_acquire_channel(&supply, &screen.power), tag,
                      "DSI LDO3");

  esp_lcd_dsi_bus_config_t dsi{};
  dsi.num_data_lanes = 2;
  dsi.phy_clk_src = MIPI_DSI_PHY_CLK_SRC_DEFAULT;
  dsi.lane_bit_rate_mbps = 750;
  ESP_RETURN_ON_ERROR(esp_lcd_new_dsi_bus(&dsi, &screen.dsi), tag, "DSI bus");

  esp_lcd_dbi_io_config_t dbi{};
  dbi.lcd_cmd_bits = 8;
  dbi.lcd_param_bits = 8;
  ESP_RETURN_ON_ERROR(esp_lcd_new_panel_io_dbi(screen.dsi, &dbi, &screen.dbi),
                      tag, "DBI");

  esp_lcd_dpi_panel_config_t dpi{};
  dpi.dpi_clk_src = MIPI_DSI_DPI_CLK_SRC_DEFAULT;
  dpi.dpi_clock_freq_mhz = 28;
  dpi.pixel_format = LCD_COLOR_PIXEL_FORMAT_RGB565;
  dpi.num_fbs = 2;
  dpi.video_timing.h_size = width;
  dpi.video_timing.v_size = height;
  dpi.video_timing.hsync_back_porch = 42;
  dpi.video_timing.hsync_pulse_width = 12;
  dpi.video_timing.hsync_front_porch = 42;
  dpi.video_timing.vsync_back_porch = 8;
  dpi.video_timing.vsync_pulse_width = 2;
  dpi.video_timing.vsync_front_porch = 166;

  st7701_vendor_config_t vendor{};
  vendor.init_cmds = panel_commands;
  vendor.init_cmds_size = sizeof(panel_commands) / sizeof(panel_commands[0]);
  vendor.mipi_config.dsi_bus = screen.dsi;
  vendor.mipi_config.dpi_config = &dpi;
  vendor.flags.use_mipi_interface = 1;
  esp_lcd_panel_dev_config_t panel{};
  panel.reset_gpio_num = GPIO_NUM_5;
  panel.rgb_ele_order = LCD_RGB_ELEMENT_ORDER_RGB;
  panel.bits_per_pixel = 16;
  panel.vendor_config = &vendor;
  ESP_RETURN_ON_ERROR(
      esp_lcd_new_panel_st7701(screen.dbi, &panel, &screen.panel), tag,
      "ST7701S");
  ESP_RETURN_ON_ERROR(esp_lcd_panel_reset(screen.panel), tag, "LCD reset");
  // GUITION's BSP waits 120 ms after reset. Driver 1.1.5 already waits 10 ms.
  vTaskDelay(pdMS_TO_TICKS(110));
  ESP_RETURN_ON_ERROR(esp_lcd_panel_init(screen.panel), tag, "LCD init");

  screen.frame_done = xSemaphoreCreateBinary();
  ESP_RETURN_ON_FALSE(screen.frame_done, ESP_ERR_NO_MEM, tag,
                      "frame semaphore");
  esp_lcd_dpi_panel_event_callbacks_t events{};
  events.on_frame_buf_complete = frame_complete;
  return esp_lcd_dpi_panel_register_event_callbacks(screen.panel, &events,
                                                    screen.frame_done);
}

esp_err_t start_touch(i2c_master_bus_handle_t bus) {
  // Manually initialize the GT911 IO fields in IDF 5.5 order for C++.
  esp_lcd_panel_io_i2c_config_t io{};
  io.dev_addr = ESP_LCD_TOUCH_IO_I2C_GT911_ADDRESS;
  io.control_phase_bytes = 1;
  io.lcd_cmd_bits = 16;
  io.flags.disable_control_phase = 1;
  io.scl_speed_hz = 400000;
  io.transaction_timeout_ms = 50;
  ESP_RETURN_ON_ERROR(esp_lcd_new_panel_io_i2c(bus, &io, &screen.touch_io), tag,
                      "GT911 I2C");

  esp_lcd_touch_config_t cfg{};
  cfg.x_max = width;
  cfg.y_max = height;
  cfg.rst_gpio_num = GPIO_NUM_NC;
  cfg.int_gpio_num = GPIO_NUM_NC;
  return esp_lcd_touch_new_i2c_gt911(screen.touch_io, &cfg, &screen.touch);
}

esp_err_t bind_lvgl() {
  void *front = nullptr;
  void *back = nullptr;
  ESP_RETURN_ON_ERROR(
      esp_lcd_dpi_panel_get_frame_buffer(screen.panel, 2, &front, &back), tag,
      "DPI framebuffers");
  screen.display = lv_display_create(width, height);
  ESP_RETURN_ON_FALSE(screen.display, ESP_ERR_NO_MEM, tag, "LVGL display");
  lv_display_set_color_format(screen.display, LV_COLOR_FORMAT_RGB565);
  lv_display_set_buffers(screen.display, back, front,
                         width * height * sizeof(uint16_t),
                         LV_DISPLAY_RENDER_MODE_DIRECT);
  lv_display_set_flush_cb(screen.display, flush);
  screen.pointer = lv_indev_create();
  ESP_RETURN_ON_FALSE(screen.pointer, ESP_ERR_NO_MEM, tag, "LVGL pointer");
  lv_indev_set_type(screen.pointer, LV_INDEV_TYPE_POINTER);
  lv_indev_set_display(screen.pointer, screen.display);
  lv_indev_set_read_cb(screen.pointer, read_pointer);
  return gpio_set_level(backlight, 1);
}

void cleanup() {
  if (screen.pointer)
    lv_indev_delete(screen.pointer);
  if (screen.display)
    lv_display_delete(screen.display);
  if (screen.touch)
    esp_lcd_touch_del(screen.touch);
  if (screen.touch_io)
    esp_lcd_panel_io_del(screen.touch_io);
  if (screen.panel)
    esp_lcd_panel_del(screen.panel);
  if (screen.frame_done)
    vSemaphoreDelete(screen.frame_done);
  if (screen.dbi)
    esp_lcd_panel_io_del(screen.dbi);
  if (screen.dsi)
    esp_lcd_del_dsi_bus(screen.dsi);
  if (screen.power)
    esp_ldo_release_channel(screen.power);
  gpio_reset_pin(backlight);
  screen = {};
}
} // namespace

esp_err_t p4_screen_init(i2c_master_bus_handle_t bus) {
  if (!bus)
    return ESP_ERR_INVALID_ARG;
  if (screen.display)
    return ESP_ERR_INVALID_STATE;
  esp_err_t err = start_panel();
  if (err == ESP_OK)
    err = start_touch(bus);
  if (err == ESP_OK)
    err = bind_lvgl();
  if (err != ESP_OK) {
    ESP_LOGE(tag, "Screen init failed: %s", esp_err_to_name(err));
    cleanup();
    return err;
  }
  ESP_LOGI(tag, "JC4880P443C 480x800 RGB565 ST7701S and GT911 ready");
  return ESP_OK;
}
