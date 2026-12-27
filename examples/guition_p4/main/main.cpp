#include "cJSON.h"
#include "driver/usb_serial_jtag.h"
#include "esp_event.h"
#include "esp_log.h"
#include "esp_netif.h"
#include "esp_timer.h"
#include "lvgl.h"
#include "nvs_flash.h"
#include "p4_audio.h"
#include "p4_screen.h"
#include "p4_wifi.h"
#include "view.h"
#include <atomic>
#include <cstdio>
#include <cstring>

namespace {
constexpr char tag[] = "guition_live";
live_esp32_config_t config{};
ViewState view{};
bool initialized = false, usb = false;
std::atomic<bool> wifi_failed{false};
struct Secrets {
  char ssid[33], password[64], key[512];
};
Secrets secrets{};

void wipe(void *addr, size_t len) {
  auto *p = static_cast<volatile unsigned char *>(addr);
  while (len--)
    *p++ = 0;
}
esp_err_t no_signaling(void *, bool, const char *, char *, size_t, size_t *,
                       int *) {
  return ESP_ERR_NOT_SUPPORTED;
}
bool initialize(bool online) {
  if (initialized)
    return false;
  config.api_key = online ? secrets.key : nullptr;
  config.exchange_sdp = online ? nullptr : no_signaling;
  p4_audio_bind(&config, !online);
  config.instructions =
      "You are a concise voice assistant. Speak Mandarin Chinese by default, "
      "and switch languages when the user asks. Keep spoken responses short.";
  config.wake_on_speech = false;
  // Single owner for both LVGL and all user requests. No auto-start or
  // preconnect.
  esp_err_t err = live_esp32_init(&config);
  if (err != ESP_OK) {
    ESP_LOGE(tag, "SDK init failed: %s", esp_err_to_name(err));
    view.notice = "语音服务初始化失败";
    return false;
  }
  initialized = true;
  view.provisioned = online;
  return true;
}
void on_action(Action a) {
  if (!view.audio)
    return;
  live_esp32_status(&view.sdk);
  if (a == Action::Mic) {
    if (view.sdk.active)
      live_esp32_mute(!view.sdk.muted);
    return;
  }
  if (view.sdk.busy) {
    if (a == Action::Call)
      live_esp32_stop();
    return;
  }
  if (a == Action::Call && (!view.ready || !view.provisioned))
    return;
  if (!initialized && !initialize(false))
    return;
  view.notice = nullptr;
  view.local_test = a != Action::Call;
  esp_err_t result = ESP_ERR_INVALID_STATE;
  if (a == Action::AudioTest)
    result = live_esp32_audio_test();
  if (a == Action::PeerTest)
    result = live_esp32_peer_test();
  if (a == Action::Call)
    result = live_esp32_start();
  if (result != ESP_OK)
    view.notice = "无法启动，请稍后重试";
}
void connect_task(void *) {
  esp_err_t err = p4_wifi_start(secrets.ssid, secrets.password);
  wipe(secrets.password, sizeof secrets.password);
  wipe(secrets.ssid, sizeof secrets.ssid);
  if (err != ESP_OK) {
    ESP_LOGE(tag, "Wi-Fi setup failed: %s", esp_err_to_name(err));
    wifi_failed = true;
  }
  vTaskDelete(nullptr);
}
void accept_settings(const char *payload) {
  if (initialized || !view.audio) {
    puts("P4:RESET_REQUIRED");
    return;
  }
  cJSON *obj = cJSON_ParseWithOpts(payload, nullptr, true);
  if (!cJSON_IsObject(obj)) {
    cJSON_Delete(obj);
    puts("P4:REJECTED");
    return;
  }
  auto get = [obj](const char *name) {
    return cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(obj, name));
  };
  char *ssid = get("ssid"), *pass = get("password"), *key = get("key");
  bool valid = ssid && ssid[0] && strlen(ssid) < sizeof secrets.ssid && pass &&
               (!*pass || strlen(pass) >= 8) &&
               strlen(pass) < sizeof secrets.password && key && key[0] &&
               strlen(key) < sizeof secrets.key;
  if (valid) {
    for (const unsigned char *p = (const unsigned char *)key; *p; p++)
      if (*p < 33 || *p > 126)
        valid = false;
  }
  if (valid) {
    strcpy(secrets.ssid, ssid);
    strcpy(secrets.password, pass);
    strcpy(secrets.key, key);
  }
  if (pass)
    wipe(pass, strlen(pass));
  if (key)
    wipe(key, strlen(key));
  cJSON_Delete(obj);
  if (!valid || !initialize(true)) {
    wipe(&secrets, sizeof secrets);
    puts("P4:REJECTED");
    return;
  }
  if (xTaskCreate(connect_task, "connect_c6", 8192, nullptr, 4, nullptr) !=
      pdPASS) {
    wifi_failed = true;
    wipe(&secrets, sizeof secrets);
    puts("P4:INIT_FAILED");
    return;
  }
  puts("P4:CONFIG_ACCEPTED");
}
// Never forward a network session's status or transcript to the USB console.
void report_diagnostic() {
  if (view.provisioned || !initialized || !view.local_test) {
    puts("P4:DIAG_UNAVAILABLE");
    return;
  }
  live_esp32_status_t state{};
  live_esp32_status(&state);
  if (state.busy) {
    puts("P4:DIAG_BUSY");
    return;
  }
  printf("P4:DIAG samples=%lu %s\n", (unsigned long)state.played_samples,
         state.status);
}
void serial_input() {
  static char line[1536];
  static size_t used = 0;
  static bool dropping = false;
  char input[256];
  const int n = usb_serial_jtag_read_bytes(input, sizeof input, 0);
  if (n <= 0)
    return;
  for (int i = 0; i < n; ++i) {
    char c = input[i];
    if (c == '\r')
      continue;
    if (c != '\n') {
      if (c == 0 || used == sizeof(line) - 1)
        dropping = true;
      else if (!dropping)
        line[used++] = c;
      continue;
    }
    line[used] = 0;
    if (!dropping) {
      if (!strcmp(line, "p4 status")) {
        puts(!view.audio        ? "P4:AUDIO_ERROR"
             : wifi_failed      ? "P4:WIFI_ERROR"
             : view.ready       ? "P4:ONLINE"
             : view.provisioned ? "P4:JOINING"
             : initialized      ? "P4:RESET_REQUIRED"
                                : "P4:WAIT_CONFIG_V1");
      } else if (!strncmp(line, "p4 setup ", 9))
        accept_settings(line + 9);
      else if (!strcmp(line, "p4 peer"))
        on_action(Action::PeerTest);
      else if (!strcmp(line, "p4 audio"))
        on_action(Action::AudioTest);
      else if (!strcmp(line, "p4 diag"))
        report_diagnostic();
      else if (!strcmp(line, "p4 stop") && initialized)
        live_esp32_stop();
    }
    wipe(line, sizeof line);
    used = 0;
    dropping = false;
    fflush(stdout);
  }
  wipe(input, sizeof input);
}
void refresh() {
  const bool ready = view.provisioned && p4_wifi_ready();
  if (ready != view.ready) {
    live_esp32_network_changed(ready);

    if (ready) {
      puts("P4:ONLINE");
      fflush(stdout);
    }
    view.ready = ready;
  }
  if (wifi_failed)
    view.notice = "联网失败，请重启并重新配置";
  if (initialized)
    live_esp32_status(&view.sdk);
  if (!ready && view.sdk.busy && !view.local_test)
    live_esp32_stop();
  view_refresh(view);
}
} // namespace

extern "C" void app_main(void) {
  // The shared adapter can log transcript deltas and session identifiers.
  esp_log_level_set("LiveVoice", ESP_LOG_NONE);
  i2c_master_bus_config_t bc{};
  bc.i2c_port = I2C_NUM_0;
  bc.sda_io_num = GPIO_NUM_7;
  bc.scl_io_num = GPIO_NUM_8;
  bc.clk_source = I2C_CLK_SRC_DEFAULT;
  bc.glitch_ignore_cnt = 7;
  bc.flags.enable_internal_pullup = true;
  i2c_master_bus_handle_t bus = nullptr;
  ESP_ERROR_CHECK(i2c_new_master_bus(&bc, &bus));
  lv_init();
  lv_tick_set_cb([]() -> uint32_t { return esp_timer_get_time() / 1000; });
  ESP_ERROR_CHECK(p4_screen_init(bus));
  view_create(on_action);
  view.audio = p4_audio_init(bus) == ESP_OK;
  // Never erase the stock firmware's NVS if the layout cannot be read.
  const auto nvs_err = nvs_flash_init();
  if (nvs_err != ESP_OK)
    ESP_LOGW(tag, "NVS unavailable: %s", esp_err_to_name(nvs_err));
  ESP_ERROR_CHECK(esp_netif_init());
  ESP_ERROR_CHECK(esp_event_loop_create_default());
  usb_serial_jtag_driver_config_t uc = USB_SERIAL_JTAG_DRIVER_CONFIG_DEFAULT();
  uc.rx_buffer_size = 2048;
  usb = usb_serial_jtag_is_driver_installed() ||
        usb_serial_jtag_driver_install(&uc) == ESP_OK;
  if (!usb)
    view.notice = "USB 配置通道不可用";
  refresh();
  ESP_LOGI(tag, "Live UI initialized, audio=%d, USB=%d. No active session.",
           view.audio, usb);
  uint32_t last = lv_tick_get();
  for (;;) {
    if (usb)
      serial_input();
    if (lv_tick_elaps(last) >= 125) {
      refresh();
      last = lv_tick_get();
    }
    lv_timer_handler();
    vTaskDelay(pdMS_TO_TICKS(8));
  }
}
