#include "p4_audio.h"

#include "driver/gpio.h"
#include "driver/i2s_std.h"
#include "esp_codec_dev_defaults.h"
#include "esp_log.h"
#include "esp_timer.h"
#include <algorithm>
#include <cstdlib>

namespace {
constexpr char tag[] = "p4_audio";
constexpr int rate = 24000;
constexpr size_t frames = rate / 50; // One 20 ms Live microphone frame
constexpr int descriptors = 6;
constexpr float output_db = -17.5f;
constexpr float mic_gain_db = 24.0f;
constexpr gpio_num_t amp = GPIO_NUM_11;

// The SDK serializes open/close and joins both audio workers before close.
// The workers run independently, each owning one I2S channel and its own PCM.
i2s_chan_handle_t tx{}, rx{};
const audio_codec_if_t *codec{};
bool running{};

// Peak values only. The right slot is the digital DAC reference, not a
// second microphone or proof that a physical speaker is connected.
struct OfflineLevels {
  int mic, reference;
};
OfflineLevels levels{};

void close_audio(void *context) {
  if (!running)
    return;
  running = false;
  if (codec->enable(codec, false) != ESP_CODEC_DEV_OK) {
    ESP_LOGW(tag, "ES8311 standby failed");
  }
  gpio_set_level(amp, 0);
  i2s_channel_disable(rx);
  i2s_channel_disable(tx);
  if (context == &levels)
    ESP_LOGI(tag, "Offline peaks: mic=%d DAC_ref=%d", levels.mic,
             levels.reference);
}

esp_err_t open_audio(void *context) {
  if (!codec || running)
    return ESP_ERR_INVALID_STATE;

  // A previous Stop may have left part of an utterance in the DMA ring.
  static const int16_t silence[frames * 2]{};
  for (int i = 0; i < descriptors; ++i) {
    size_t loaded{};
    const auto err =
        i2s_channel_preload_data(tx, silence, sizeof(silence), &loaded);
    if (err != ESP_OK)
      return err;
    if (loaded != sizeof(silence))
      return ESP_FAIL;
  }
  esp_err_t err = i2s_channel_enable(tx);
  if (err != ESP_OK)
    return err;
  err = i2s_channel_enable(rx);
  if (err != ESP_OK) {
    i2s_channel_disable(tx);
    return err;
  }
  running = true;

  esp_codec_dev_sample_info_t format{};
  format.sample_rate = rate;
  format.bits_per_sample = 16;
  format.channel = 2;
  format.mclk_multiple = 256;
  err = codec->set_fs(codec, &format);
  if (err == ESP_OK)
    err = codec->set_vol(codec, output_db);
  if (err == ESP_OK)
    err = codec->enable(codec, true);
  // Refresh the attenuator after the driver's start/reset sequence.
  if (err == ESP_OK)
    err = codec->set_vol(codec, output_db);
  if (err == ESP_OK)
    err = codec->set_mic_gain(codec, mic_gain_db);
  // The first ADC samples include the codec power-up transient. Drain the
  // DMA ring continuously so it cannot become the self-test quiet baseline
  // or the first sound sent to a session.
  int16_t discard[frames * 2];
  for (int i = 0; err == ESP_OK && i < 20; ++i) {
    size_t got{};
    err = i2s_channel_read(rx, discard, sizeof discard, &got, 150);
    if (err == ESP_OK && got != sizeof discard)
      err = ESP_FAIL;
  }
  if (context == &levels)
    levels = {};
  if (err != ESP_OK)
    close_audio(nullptr);
  return err;
}

esp_err_t read_audio(void *context, int16_t *pcm, size_t count) {
  if (!running)
    return ESP_ERR_INVALID_STATE;
  if (!pcm || count > frames)
    return ESP_ERR_INVALID_ARG;
  int16_t stereo[frames * 2];
  const size_t bytes = count * 2 * sizeof(int16_t);
  size_t got{};
  auto err = i2s_channel_read(rx, stereo, bytes, &got, 150);
  if (err != ESP_OK)
    return err;
  if (got != bytes)
    return ESP_FAIL;
  // ES8311 sends the ADC on the left. The right slot can carry a DAC reference.
  for (size_t i = 0; i < count; ++i)
    pcm[i] = stereo[2 * i];
  if (context == &levels) {
    for (size_t i = 0; i < count; ++i) {
      levels.mic = std::max(levels.mic, std::abs(int(pcm[i])));
      levels.reference =
          std::max(levels.reference, std::abs(int(stereo[2 * i + 1])));
    }
  }
  return ESP_OK;
}

esp_err_t write_audio(void *, const int16_t *pcm, size_t count) {
  if (!running)
    return ESP_ERR_INVALID_STATE;
  if (!pcm)
    return ESP_ERR_INVALID_ARG;
  // The first playback callback can combine 300 ms reserve + 120 ms Opus.
  const int64_t deadline = esp_timer_get_time() + 650000;
  int16_t stereo[frames * 2];
  while (count) {
    const auto n = std::min(count, frames);
    for (size_t i = 0; i < n; ++i)
      stereo[2 * i] = stereo[2 * i + 1] = pcm[i];
    const int64_t ms = (deadline - esp_timer_get_time()) / 1000;
    if (ms < 1)
      return ESP_ERR_TIMEOUT;
    const size_t bytes = n * 2 * sizeof(int16_t);
    size_t sent{};
    const auto err =
        i2s_channel_write(tx, stereo, bytes, &sent, std::min<int64_t>(ms, 100));
    if (err != ESP_OK)
      return err;
    if (sent != bytes)
      return ESP_FAIL;
    pcm += n;
    count -= n;
  }
  return ESP_OK;
}

esp_err_t setup_i2s() {
  i2s_chan_config_t channels =
      I2S_CHANNEL_DEFAULT_CONFIG(I2S_NUM_0, I2S_ROLE_MASTER);
  channels.auto_clear_after_cb = true;
  channels.dma_frame_num = frames;
  channels.dma_desc_num = descriptors;
  esp_err_t err = i2s_new_channel(&channels, &tx, &rx);
  if (err != ESP_OK)
    return err;

  // Guition JC4880P443C_I_W, 4.3" BSP. Shared clocks in full duplex.
  i2s_std_config_t mode{};
  mode.clk_cfg = I2S_STD_CLK_DEFAULT_CONFIG(rate);
  mode.slot_cfg = I2S_STD_PHILIPS_SLOT_DEFAULT_CONFIG(I2S_DATA_BIT_WIDTH_16BIT,
                                                      I2S_SLOT_MODE_STEREO);
  mode.gpio_cfg.mclk = GPIO_NUM_13;
  mode.gpio_cfg.bclk = GPIO_NUM_12;
  mode.gpio_cfg.ws = GPIO_NUM_10;
  mode.gpio_cfg.dout = GPIO_NUM_9;
  mode.gpio_cfg.din = GPIO_NUM_48;
  err = i2s_channel_init_std_mode(tx, &mode);
  if (err == ESP_OK)
    err = i2s_channel_init_std_mode(rx, &mode);
  return err;
}
} // namespace

esp_err_t p4_audio_init(i2c_master_bus_handle_t bus) {
  if (!bus)
    return ESP_ERR_INVALID_ARG;
  if (codec)
    return ESP_ERR_INVALID_STATE;
  // esp_codec_dev uses the shifted control address, IDF probes the 7-bit value.
  esp_err_t err = i2c_master_probe(bus, ES8311_CODEC_DEFAULT_ADDR >> 1, 100);
  if (err != ESP_OK) {
    ESP_LOGE(tag, "ES8311 did not respond at 0x18 (%s)", esp_err_to_name(err));
    return err;
  }

  audio_codec_i2c_cfg_t ctrl_cfg{};
  ctrl_cfg.bus_handle = bus;
  ctrl_cfg.addr = ES8311_CODEC_DEFAULT_ADDR;
  const auto *ctrl = audio_codec_new_i2c_ctrl(&ctrl_cfg);
  if (!ctrl)
    return ESP_FAIL;
  const auto *gpio = audio_codec_new_gpio();
  err = gpio ? setup_i2s() : ESP_ERR_NO_MEM;
  if (err == ESP_OK) {
    // Use esp_codec_dev for ES8311 control and IDF for fixed-format, timed I/O.
    es8311_codec_cfg_t chip{};
    chip.ctrl_if = ctrl;
    chip.gpio_if = gpio;
    chip.codec_mode = ESP_CODEC_DEV_WORK_MODE_BOTH;
    chip.pa_pin = amp;
    chip.pa_reverted = false;
    chip.use_mclk = true;
    chip.hw_gain.pa_voltage = 5.0f;
    chip.hw_gain.codec_dac_voltage = 3.3f;
    codec = es8311_codec_new(&chip);
    if (!codec)
      err = ESP_FAIL;
  }
  if (err != ESP_OK) {
    if (rx)
      i2s_del_channel(rx);
    if (tx)
      i2s_del_channel(tx);
    rx = tx = nullptr;
    if (gpio)
      audio_codec_delete_gpio_if(gpio);
    audio_codec_delete_ctrl_if(ctrl);
    return err;
  }
  ESP_LOGI(tag, "ES8311 ready, 24 kHz duplex, amplifier off");
  return ESP_OK;
}

void p4_audio_bind(live_esp32_config_t *cfg, bool offline) {
  cfg->context = offline ? &levels : nullptr;
  cfg->audio_open = open_audio;
  cfg->audio_close = close_audio;
  cfg->read = read_audio;
  cfg->write = write_audio;
}
