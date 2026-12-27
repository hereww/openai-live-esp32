#pragma once
#include "esp_err.h"
#include "live_esp32.h"

enum class Action { Call, Mic, AudioTest, PeerTest };
struct ViewState {
  live_esp32_status_t sdk{};
  bool ready = false, provisioned = false, audio = false, local_test = false;
  const char *notice = nullptr;
};
void view_create(void (*on_action)(Action));
void view_refresh(const ViewState &state);
