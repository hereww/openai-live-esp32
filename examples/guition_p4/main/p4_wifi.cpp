#include "p4_wifi.h"

#include <atomic>
#include <cstring>
#include <ctime>

#include "esp_event.h"
#include "esp_log.h"
#include "esp_netif.h"
#include "esp_netif_sntp.h"
#include "esp_wifi.h"
#include "esp_wifi_default.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

namespace {
static_assert(CONFIG_ESP_HOSTED_SDIO_SLOT == 1 &&
                  CONFIG_ESP_HOSTED_SDIO_BUS_WIDTH == 4 &&
                  CONFIG_ESP_HOSTED_SDIO_PIN_CLK == 18 &&
                  CONFIG_ESP_HOSTED_SDIO_PIN_CMD == 19 &&
                  CONFIG_ESP_HOSTED_SDIO_PIN_D0 == 14 &&
                  CONFIG_ESP_HOSTED_SDIO_PIN_D1 == 15 &&
                  CONFIG_ESP_HOSTED_SDIO_PIN_D2 == 16 &&
                  CONFIG_ESP_HOSTED_SDIO_PIN_D3 == 17 &&
                  CONFIG_ESP_HOSTED_SDIO_GPIO_RESET_SLAVE == 54,
              "Check the GUITION 4.3-inch C6 wiring in wifi.defaults");
constexpr char tag[] = "p4_wifi";
constexpr time_t min_clock = 1704067200; // 2024-01-01 UTC
enum Notice : uint32_t { start, disconnected, got_ip, stopped };

// The default STA name WIFI_STA_DEF is also used by the Live peer transport.
esp_netif_t *station;
TaskHandle_t worker;
std::atomic<bool> has_ip{false};
std::atomic<bool> synced{false};
std::atomic<bool> link_changed{false};

void on_sync(timeval *tv) {
  synced.store(tv && tv->tv_sec >= min_clock);
  if (synced.load())
    ESP_LOGI(tag, "Clock synchronized");
}

void on_event(void *, esp_event_base_t base, int32_t id, void *data) {
  if (base == WIFI_EVENT) {
    if (id == WIFI_EVENT_STA_START) {
      xTaskNotify(worker, start, eSetValueWithOverwrite);
    } else if (id == WIFI_EVENT_STA_DISCONNECTED) {
      has_ip.store(false);
      link_changed.store(true);
      xTaskNotify(worker, disconnected, eSetValueWithOverwrite);
    } else if (id == WIFI_EVENT_STA_STOP) {
      has_ip.store(false);
      link_changed.store(true);
      xTaskNotify(worker, stopped, eSetValueWithOverwrite);
    }
  } else if (base == IP_EVENT && id == IP_EVENT_STA_GOT_IP) {
    auto *event = static_cast<ip_event_got_ip_t *>(data);
    if (!event || event->esp_netif != station || !event->ip_info.ip.addr)
      return;
    if (event->ip_changed && has_ip.load())
      link_changed.store(true);
    has_ip.store(true);
    xTaskNotify(worker, got_ip, eSetValueWithOverwrite);
  } else if (base == IP_EVENT && id == IP_EVENT_STA_LOST_IP) {
    has_ip.store(false);
    link_changed.store(true);
  }
}

// Hosted Wi-Fi RPCs may block. Keep them off the GUI and event-loop tasks.
void connection_loop(void *) {
  TickType_t wait = portMAX_DELAY;
  unsigned retry_s = 1;
  for (;;) {
    uint32_t notice;
    if (xTaskNotifyWait(0, UINT32_MAX, &notice, wait) == pdTRUE) {
      if (notice == stopped) {
        wait = portMAX_DELAY;
        continue;
      }
      if (notice == got_ip) {
        wait = portMAX_DELAY;
        retry_s = 1;
        if (has_ip.load() && esp_netif_sntp_start() != ESP_OK)
          ESP_LOGW(tag, "Could not start SNTP");
        continue;
      }
      if (notice == disconnected) {
        wait = pdMS_TO_TICKS(1000 * retry_s);
        if (retry_s < 32)
          retry_s *= 2;
        continue;
      }
    }
    wait = portMAX_DELAY;
    if (!has_ip.load()) {
      const esp_err_t err = esp_wifi_connect();
      if (err != ESP_OK) {
        ESP_LOGW(tag, "Connection request failed (%s)", esp_err_to_name(err));
        wait = pdMS_TO_TICKS(1000 * retry_s);
        if (retry_s < 32)
          retry_s *= 2;
      }
    }
  }
}
} // namespace

bool p4_wifi_ready(void) {
  // Preserve a lost-IP edge even if a new lease arrived between UI polls.
  if (link_changed.exchange(false))
    return false;
  return has_ip.load() && synced.load() && std::time(nullptr) >= min_clock;
}

esp_err_t p4_wifi_start(const char *ssid, const char *password) {
  if (station)
    return ESP_ERR_INVALID_STATE;
  if (!ssid || !*ssid || !password)
    return ESP_ERR_INVALID_ARG;
  wifi_config_t config{};
  const size_t name_len = std::strlen(ssid), pass_len = std::strlen(password);
  if (name_len > sizeof(config.sta.ssid) ||
      (pass_len && (pass_len < 8 || pass_len >= sizeof(config.sta.password))))
    return ESP_ERR_INVALID_ARG;

  esp_sntp_config_t time_config = ESP_NETIF_SNTP_DEFAULT_CONFIG_MULTIPLE(
      3, ESP_SNTP_SERVER_LIST("ntp.aliyun.com", "time.cloudflare.com",
                              "pool.ntp.org"));
  time_config.start = false; // Wait for a usable IPv4 address and DNS.
  time_config.wait_for_sync = false;
  time_config.sync_cb = on_sync;
  esp_err_t err = esp_netif_sntp_init(&time_config);
  if (err != ESP_OK)
    return err;

  wifi_init_config_t init = WIFI_INIT_CONFIG_DEFAULT();
  init.nvs_enable = 0;
  station = esp_netif_create_default_wifi_sta();
  err = station ? esp_wifi_init(&init) : ESP_ERR_NO_MEM;
  if (err != ESP_OK)
    goto cleanup;
  err = esp_wifi_set_storage(WIFI_STORAGE_RAM);
  if (err != ESP_OK)
    goto driver_cleanup;
  err = esp_wifi_set_mode(WIFI_MODE_STA);
  if (err != ESP_OK)
    goto driver_cleanup;

  std::memcpy(config.sta.ssid, ssid, name_len);
  std::memcpy(config.sta.password, password, pass_len);
  config.sta.threshold.authmode =
      pass_len ? WIFI_AUTH_WPA2_PSK : WIFI_AUTH_OPEN;
  config.sta.sae_pwe_h2e = WPA3_SAE_PWE_BOTH;
  err = esp_wifi_set_config(WIFI_IF_STA, &config);
  for (volatile uint8_t &byte : config.sta.password)
    byte = 0;
  if (err != ESP_OK)
    goto driver_cleanup;
  if (xTaskCreate(connection_loop, "p4_wifi", 4096, nullptr, 4, &worker) !=
      pdPASS) {
    err = ESP_ERR_NO_MEM;
    goto driver_cleanup;
  }
  err = esp_event_handler_register(WIFI_EVENT, ESP_EVENT_ANY_ID, on_event,
                                   nullptr);
  if (err != ESP_OK)
    goto task_cleanup;
  err =
      esp_event_handler_register(IP_EVENT, ESP_EVENT_ANY_ID, on_event, nullptr);
  if (err != ESP_OK)
    goto wifi_cleanup;
  err = esp_wifi_start();
  if (err == ESP_OK) {
    // Avoid accumulating live audio packets until the next DTIM.
    if (esp_wifi_set_ps(WIFI_PS_NONE) != ESP_OK)
      ESP_LOGW(tag, "Using default Wi-Fi power save");
    return ESP_OK;
  }
  esp_event_handler_unregister(IP_EVENT, ESP_EVENT_ANY_ID, on_event);
wifi_cleanup:
  esp_event_handler_unregister(WIFI_EVENT, ESP_EVENT_ANY_ID, on_event);
task_cleanup:
  vTaskDelete(worker);
  worker = nullptr;
driver_cleanup:
  esp_wifi_deinit();
cleanup:
  esp_netif_destroy_default_wifi(station);
  station = nullptr;
  esp_netif_sntp_deinit();
  has_ip.store(false);
  synced.store(false);
  return err;
}
