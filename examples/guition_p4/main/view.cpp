#include "view.h"
#include "CaptionFont.hpp"
#include <algorithm>
#include <cstdlib>
#include <cstring>

namespace {
constexpr uint32_t bg = 0x10151d, ink = 0xf4f7fc, dim = 0x9bafc3,
                   accent = 0x8ee8d2, soft = 0x24313e;
struct Button {
  lv_obj_t *obj;
  lv_obj_t *label;
  Action action;
};
Button call{}, mic{}, audio{}, peer{};
lv_obj_t *network, *headline, *detail, *who, *text, *note;
lv_obj_t *bars[31];
void (*action_handler)(Action);
const lv_font_t *captions;
uint32_t revision = UINT32_MAX;
static live_transcript_t transcript;

lv_obj_t *block(lv_obj_t *parent, int x, int y, int w, int h, uint32_t color,
                int radius) {
  auto *o = lv_obj_create(parent);
  lv_obj_remove_style_all(o);
  lv_obj_set_pos(o, x, y);
  lv_obj_set_size(o, w, h);
  lv_obj_set_style_bg_color(o, lv_color_hex(color), 0);
  lv_obj_set_style_bg_opa(o, LV_OPA_COVER, 0);
  lv_obj_set_style_radius(o, radius, 0);
  lv_obj_set_scrollable(o, false);
  return o;
}
lv_obj_t *label(lv_obj_t *p, int x, int y, int w, const char *s, uint32_t color,
                const lv_font_t *font,
                lv_text_align_t align = LV_TEXT_ALIGN_LEFT) {
  auto *l = lv_label_create(p);
  lv_obj_set_pos(l, x, y);
  lv_obj_set_width(l, w);
  lv_obj_set_style_text_color(l, lv_color_hex(color), 0);
  lv_obj_set_style_text_font(l, font, 0);
  lv_obj_set_style_text_align(l, align, 0);
  lv_obj_set_style_text_line_space(l, 5, 0);
  lv_label_set_text(l, s);
  return l;
}
void assign(lv_obj_t *l, const char *s) {
  if (strcmp(lv_label_get_text(l), s))
    lv_label_set_text(l, s);
}
void button(Button &b, lv_obj_t *p, int x, int y, int w, int h, Action a,
            const char *s, bool primary = false) {
  b.action = a;
  b.obj = block(p, x, y, w, h, primary ? accent : soft, 20);
  lv_obj_set_clickable(b.obj, true);
  lv_obj_set_style_bg_opa(b.obj, LV_OPA_70, LV_STATE_PRESSED);
  lv_obj_set_style_opa(b.obj, LV_OPA_50, LV_STATE_DISABLED);
  b.label = label(b.obj, 0, 0, w, s, primary ? bg : ink, captions,
                  LV_TEXT_ALIGN_CENTER);
  lv_obj_center(b.label);
  lv_obj_add_event_cb(
      b.obj,
      [](lv_event_t *ev) {
        auto *btn = static_cast<Button *>(lv_event_get_user_data(ev));
        action_handler(btn->action);
      },
      LV_EVENT_CLICKED, &b);
}
void enabled(Button &b, bool on) { lv_obj_set_disabled(b.obj, !on); }
// Display the tail of the latest utterance. Never cut inside a UTF-8 codepoint.
const char *tail(const char *s) {
  const char *p = s + strlen(s);
  int units = 0;
  while (p > s && units < 80) {
    --p;
    if ((*p & 0xc0) == 0x80)
      continue;
    units += (*p == '\n' ? 30 : ((*p & 0x80) ? 2 : 1));
  }
  return p;
}
} // namespace

void view_create(void (*handler)(Action)) {
  action_handler = handler;
  captions = &live_caption_view::transcript_font<live_font_22>();
  lv_obj_t *s = lv_screen_active();
  lv_obj_set_scrollable(s, false);
  lv_obj_set_style_bg_color(s, lv_color_hex(bg), 0);
  label(s, 28, 31, 265, "OpenAI Live", ink, &live_font_36);
  network = label(s, 276, 40, 174, "", accent, captions, LV_TEXT_ALIGN_RIGHT);
  block(s, 28, 98, 424, 1, soft, 0);
  headline = label(s, 28, 132, 424, "", ink, captions, LV_TEXT_ALIGN_CENTER);
  for (int i = 0; i < 31; i++)
    bars[i] = block(s, 42 + i * 13, 215, 6, 8, accent, 3);
  detail = label(s, 24, 283, 432, "", dim, captions, LV_TEXT_ALIGN_CENTER);
  lv_obj_set_height(detail, 65);
  auto *panel = block(s, 24, 365, 432, 185, 0x19232f, 22);
  who = label(panel, 18, 14, 396, "", accent, captions);
  text = label(panel, 18, 54, 396, "", ink, captions);
  lv_obj_set_height(text, 120);
  button(call, s, 24, 574, 282, 77, Action::Call, "开始对话", true);
  button(mic, s, 320, 574, 136, 77, Action::Mic, "静音");
  button(audio, s, 24, 666, 209, 65, Action::AudioTest, "音频自检");
  button(peer, s, 247, 666, 209, 65, Action::PeerTest, "通信自检");
  note = label(s, 14, 755, 452, "", dim, captions, LV_TEXT_ALIGN_CENTER);
}
void view_refresh(const ViewState &s) {
  const auto &v = s.sdk;
  assign(network, s.ready         ? "Wi-Fi 已连接"
                  : s.provisioned ? "连接中"
                                  : "离线模式");
  assign(headline, !s.audio                 ? "音频设备未就绪"
                   : s.local_test && v.busy ? "正在本地自检"
                   : v.active               ? (v.muted     ? "已静音"
                                               : v.standby ? "等待语音唤醒"
                                                           : "正在对话")
                   : v.busy                 ? "正在连接或结束会话"
                   : s.ready                ? "可以开始对话"
                                            : "本地测试可用");
  const char *hint = s.notice ? s.notice
                     : (v.status[0] && strcmp(v.status, "Ready - tap Start"))
                         ? v.status
                     : s.ready       ? "轻触下方按钮开始"
                     : s.provisioned ? "正在连接网络并校时"
                                     : "通过 USB 配置网络和密钥";
  assign(detail, hint);
  unsigned level =
      v.busy ? std::min<uint32_t>(65u, (v.mic_peak + v.decoded_peak) / 220u)
             : 0;
  for (int i = 0; i < 31; i++) {
    int f = (16 - std::abs(i - 15));
    int h = 6 + f * (6 + int(level)) * (6 + ((i * 7) % 9)) / 180;
    if (lv_obj_get_height(bars[i]) != h) {
      lv_obj_set_height(bars[i], h);
      lv_obj_set_y(bars[i], 220 - h / 2);
    }
  }
  if (revision != v.transcript_revision) {
    live_esp32_transcripts(&transcript);
    revision = transcript.revision;
  }
  if (transcript.count) {
    auto *b = &transcript.blocks[transcript.count - 1];
    for (unsigned i = transcript.count; i > 0; --i)
      if (transcript.blocks[i - 1].speaker == transcript.last_speaker) {
        b = &transcript.blocks[i - 1];
        break;
      }
    assign(who, b->speaker == LIVE_SPEAKER_USER ? "你" : "OpenAI Live");
    assign(text, tail(b->text));
  } else {
    assign(who, s.ready ? "实时字幕" : "设备自检");
    assign(text,
           s.ready ? "开始后，对话内容会显示在这里。"
                   : "音频自检会播放短音并检测麦克风。通信自检只在本机运行。");
  }
  enabled(call, v.busy || (s.audio && s.ready));
  enabled(mic, v.active && !s.local_test);
  enabled(audio, s.audio && !v.busy);
  enabled(peer, s.audio && !v.busy);
  assign(call.label,
         v.busy ? (s.local_test ? "停止自检" : "结束对话") : "开始对话");
  assign(mic.label, v.muted ? "取消静音" : "静音");
  static bool was_busy = false;
  if (was_busy != v.busy) {
    lv_obj_set_style_bg_color(call.obj,
                              lv_color_hex(v.busy ? 0xffab94 : accent), 0);
    was_busy = v.busy;
  }
  assign(note, s.local_test && !s.provisioned && !v.busy
                   ? "配置网络和密钥前请先重启设备"
               : s.local_test ? "本地自检不会上传音频"
               : v.busy       ? "会话使用云端服务，结束后停止传输"
                              : "仅在点击开始后建立云端会话");
}
