#include "ui/clock_page.hpp"
#include "battery.hpp"
#include "kdeconnect_manager.hpp"
#include "lvgl.h"
#include "page_manager.hpp"
#include <cstdio>
#include <time.h>

LV_FONT_DECLARE(lv_font_misans_14);
LV_FONT_DECLARE(lv_font_roboto_72);

ClockPage::ClockPage(std::function<void()> on_tap) : on_tap_(std::move(on_tap)) {}

void ClockPage::create(lv_obj_t* parent) {
  lv_obj_set_style_bg_color(parent, lv_color_hex(0x10131c), 0);
  lv_obj_set_style_pad_all(parent, 0, 0);

  // 4x3 grid on 480x320
  constexpr int pad = 10;
  constexpr int gap = 8;
  constexpr int cols = 4;
  constexpr int rows = 3;
  constexpr int cell_w = (480 - 2 * pad - (cols - 1) * gap) / cols; // 109
  constexpr int cell_h = (320 - 2 * pad - (rows - 1) * gap) / rows; // 94

  auto cell_x = [](int col) { return pad + col * (cell_w + gap); };
  auto cell_y = [](int row) { return pad + row * (cell_h + gap); };
  auto span_w = [](int n) { return n * cell_w + (n - 1) * gap; };
  auto span_h = [](int n) { return n * cell_h + (n - 1) * gap; };

  auto make_card = [parent](int x, int y, int width, int height, lv_color_t color) {
    lv_obj_t* card = lv_obj_create(parent);
    lv_obj_set_size(card, width, height);
    lv_obj_set_pos(card, x, y);
    lv_obj_set_style_radius(card, 18, 0);
    lv_obj_set_style_bg_color(card, color, 0);
    lv_obj_set_style_border_width(card, 0, 0);
    lv_obj_set_style_pad_all(card, 10, 0);
    lv_obj_clear_flag(card, LV_OBJ_FLAG_SCROLLABLE);
    return card;
  };

  // Clock 3x2 @ (0,0)
  lv_obj_t* time_card = make_card(cell_x(0), cell_y(0), span_w(3), span_h(2), lv_color_hex(0x202a4a));
  lv_obj_t* time_title = lv_label_create(time_card);
  lv_label_set_text(time_title, "现在");
  lv_obj_set_style_text_color(time_title, lv_color_hex(0xa9b8f7), 0);
  label_time_ = lv_label_create(time_card);
  lv_obj_set_style_text_font(label_time_, &lv_font_roboto_72, 0);
  lv_obj_set_style_text_color(label_time_, lv_color_white(), 0);
  lv_obj_align(label_time_, LV_ALIGN_CENTER, 0, 0);
  label_date_ = lv_label_create(time_card);
  lv_obj_set_style_text_color(label_date_, lv_color_hex(0xcdd6ff), 0);
  lv_obj_align(label_date_, LV_ALIGN_BOTTOM_MID, 0, 0);

  // Battery 1x1 @ (3,0)
  lv_obj_t* battery_card = make_card(cell_x(3), cell_y(0), span_w(1), span_h(1), lv_color_hex(0x173c35));
  lv_obj_t* battery_title = lv_label_create(battery_card);
  lv_label_set_text(battery_title, LV_SYMBOL_BATTERY_FULL " 电量");
  lv_obj_set_style_text_color(battery_title, lv_color_hex(0x9fe8ce), 0);
  label_battery_ = lv_label_create(battery_card);
  lv_obj_set_style_text_font(label_battery_, &lv_font_misans_14, 0);
  lv_obj_align(label_battery_, LV_ALIGN_BOTTOM_LEFT, 0, 0);

  // KDE Connect 1x1 @ (3,1) — remaining cell next to clock
  lv_obj_t* kde_card = make_card(cell_x(3), cell_y(1), span_w(1), span_h(1), lv_color_hex(0x3b294a));
  lv_obj_t* kde_title = lv_label_create(kde_card);
  lv_label_set_text(kde_title, "KDE");
  lv_obj_set_style_text_color(kde_title, lv_color_hex(0xe4c9ff), 0);
  label_kdeconnect_ = lv_label_create(kde_card);
  lv_label_set_long_mode(label_kdeconnect_, LV_LABEL_LONG_DOT);
  lv_obj_set_width(label_kdeconnect_, cell_w - 20);
  lv_obj_align(label_kdeconnect_, LV_ALIGN_LEFT_MID, 0, 4);
  button_stop_ring_ = lv_button_create(kde_card);
  lv_obj_set_size(button_stop_ring_, cell_w - 20, 24);
  lv_obj_align(button_stop_ring_, LV_ALIGN_BOTTOM_MID, 0, 0);
  lv_obj_set_style_bg_color(button_stop_ring_, lv_color_hex(0xd54864), 0);
  lv_obj_t* stop_label = lv_label_create(button_stop_ring_);
  lv_label_set_text(stop_label, "停止");
  lv_obj_center(stop_label);
  lv_obj_add_event_cb(button_stop_ring_, [](lv_event_t*) { KdeConnectManager::get().stop_ringing(); }, LV_EVENT_CLICKED, nullptr);

  // Media 2x1 @ (0,2)
  // Column flex:
  //   Row1 header: "媒体" + controls (fixed height)
  //   Row2 track title (flex grow — can push artist down / claim leftover height)
  //   Row3 artist (fixed one-line; clipped when title overflows)
  lv_obj_t* media_card = make_card(cell_x(0), cell_y(2), span_w(2), span_h(1), lv_color_hex(0x40301c));
  lv_obj_set_flex_flow(media_card, LV_FLEX_FLOW_COLUMN);
  lv_obj_set_flex_align(media_card, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_START);
  lv_obj_set_style_pad_row(media_card, 4, 0);
  lv_obj_clear_flag(media_card, LV_OBJ_FLAG_SCROLLABLE);

  constexpr int media_btn_w = 30;
  constexpr int media_btn_h = 24;
  constexpr int media_btn_gap = 4;

  lv_obj_t* media_header = lv_obj_create(media_card);
  lv_obj_set_width(media_header, lv_pct(100));
  lv_obj_set_height(media_header, media_btn_h);
  lv_obj_set_style_bg_opa(media_header, LV_OPA_TRANSP, 0);
  lv_obj_set_style_border_width(media_header, 0, 0);
  lv_obj_set_style_pad_all(media_header, 0, 0);
  lv_obj_set_flex_flow(media_header, LV_FLEX_FLOW_ROW);
  lv_obj_set_flex_align(media_header, LV_FLEX_ALIGN_SPACE_BETWEEN, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
  lv_obj_clear_flag(media_header, LV_OBJ_FLAG_SCROLLABLE);
  lv_obj_set_flex_grow(media_header, 0);

  lv_obj_t* media_header_label = lv_label_create(media_header);
  lv_label_set_text(media_header_label, LV_SYMBOL_AUDIO " 媒体");
  lv_obj_set_style_text_color(media_header_label, lv_color_hex(0xffd691), 0);

  lv_obj_t* media_buttons_row = lv_obj_create(media_header);
  lv_obj_set_size(media_buttons_row, 3 * media_btn_w + 2 * media_btn_gap, media_btn_h);
  lv_obj_set_style_bg_opa(media_buttons_row, LV_OPA_TRANSP, 0);
  lv_obj_set_style_border_width(media_buttons_row, 0, 0);
  lv_obj_set_style_pad_all(media_buttons_row, 0, 0);
  lv_obj_set_style_pad_column(media_buttons_row, media_btn_gap, 0);
  lv_obj_set_flex_flow(media_buttons_row, LV_FLEX_FLOW_ROW);
  lv_obj_set_flex_align(media_buttons_row, LV_FLEX_ALIGN_END, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
  lv_obj_clear_flag(media_buttons_row, LV_OBJ_FLAG_SCROLLABLE);

  const char* media_actions[] = {LV_SYMBOL_PREV, LV_SYMBOL_PLAY, LV_SYMBOL_NEXT};
  const char* protocol_actions[] = {"Previous", "PlayPause", "Next"};
  for (int index = 0; index < 3; ++index) {
    lv_obj_t* button = lv_button_create(media_buttons_row);
    media_buttons_[index] = button;
    lv_obj_set_size(button, media_btn_w, media_btn_h);
    lv_obj_set_style_pad_all(button, 0, 0);
    lv_obj_t* label = lv_label_create(button);
    lv_label_set_text(label, media_actions[index]);
    lv_obj_center(label);
    lv_obj_add_event_cb(
      button,
      [](lv_event_t* event) {
        auto* action = static_cast<const char*>(lv_event_get_user_data(event));
        auto* button = static_cast<lv_obj_t*>(lv_event_get_current_target(event));
        auto* page = static_cast<ClockPage*>(lv_obj_get_user_data(lv_obj_get_parent(lv_obj_get_parent(lv_obj_get_parent(button)))));
        if (page && !page->media_device_id_.empty())
          KdeConnectManager::get().media_action(page->media_device_id_, action);
      },
      LV_EVENT_CLICKED, const_cast<char*>(protocol_actions[index]));
  }

  // Track title: wrap onto multiple lines when needed. Height is decided in
  // refresh_kdeconnect() so a long title can claim the artist row's space.
  label_media_title_ = lv_label_create(media_card);
  lv_label_set_long_mode(label_media_title_, LV_LABEL_LONG_WRAP);
  lv_obj_set_width(label_media_title_, lv_pct(100));
  lv_obj_set_style_text_color(label_media_title_, lv_color_hex(0xffe8b8), 0);
  lv_obj_set_flex_grow(label_media_title_, 0);
  lv_obj_clear_flag(label_media_title_, LV_OBJ_FLAG_SCROLLABLE);
  lv_label_set_text(label_media_title_, "暂无媒体");

  // Artist: single line. Hidden when the title already needs the remaining height.
  label_media_artist_ = lv_label_create(media_card);
  lv_label_set_long_mode(label_media_artist_, LV_LABEL_LONG_DOT);
  lv_obj_set_width(label_media_artist_, lv_pct(100));
  lv_obj_set_height(label_media_artist_, 16);
  lv_obj_set_style_text_color(label_media_artist_, lv_color_hex(0xc9a86c), 0);
  lv_obj_set_flex_grow(label_media_artist_, 0);
  lv_obj_clear_flag(label_media_artist_, LV_OBJ_FLAG_SCROLLABLE);
  lv_label_set_text(label_media_artist_, "");

  lv_obj_set_user_data(media_card, this);

  // Settings 2x1 @ (2,2)
  lv_obj_t* settings_card = make_card(cell_x(2), cell_y(2), span_w(2), span_h(1), lv_color_hex(0x252936));
  lv_obj_t* settings_title = lv_label_create(settings_card);
  lv_label_set_text(settings_title, LV_SYMBOL_SETTINGS " 设置");
  lv_obj_set_style_text_font(settings_title, &lv_font_misans_14, 0);
  lv_obj_center(settings_title);
  if (on_tap_) {
    lv_obj_add_event_cb(
      settings_card,
      [](lv_event_t* e) {
        auto* self = static_cast<ClockPage*>(lv_event_get_user_data(e));
        if (self->on_tap_)
          self->on_tap_();
      },
      LV_EVENT_CLICKED, this);
  }
  update();
}

void ClockPage::update() {
  if (!label_time_)
    return;

  time_t now;
  struct tm timeinfo;
  time(&now);
  localtime_r(&now, &timeinfo);

  char buf[16];
  snprintf(buf, sizeof(buf), "%02u:%02u:%02u", timeinfo.tm_hour, timeinfo.tm_min, timeinfo.tm_sec);
  lv_label_set_text(label_time_, buf);
  char date_buf[40];
  snprintf(date_buf, sizeof(date_buf), "%04d-%02d-%02d", timeinfo.tm_year + 1900, timeinfo.tm_mon + 1, timeinfo.tm_mday);
  lv_label_set_text(label_date_, date_buf);
  snprintf(buf, sizeof(buf), "%d%%  %d mV", battery_read_pct(), battery_read_mv());
  lv_label_set_text(label_battery_, buf);
  refresh_kdeconnect();
}

void ClockPage::refresh_kdeconnect() {
  const auto devices = KdeConnectManager::get().devices();
  int online = 0;
  const KdeConnectDevice* media_device = nullptr;
  for (const auto& device : devices) {
    if (device.paired && device.connected)
      ++online;
    if (device.paired && device.connected && !device.player.empty())
      media_device = &device;
  }
  char status[32];
  snprintf(status, sizeof(status), "%d在线/%d发现", online, static_cast<int>(devices.size()));
  lv_label_set_text(label_kdeconnect_, status);
  lv_obj_set_flag(button_stop_ring_, LV_OBJ_FLAG_HIDDEN, !KdeConnectManager::get().is_ringing());
  if (media_device) {
    media_device_id_ = media_device->id;
    const char* title = !media_device->title.empty()   ? media_device->title.c_str()
                        : !media_device->player.empty() ? media_device->player.c_str()
                                                       : "未知标题";
    const char* artist = media_device->artist.empty() ? "未知艺人" : media_device->artist.c_str();
    lv_label_set_text(label_media_title_, title);
    lv_label_set_text(label_media_artist_, artist);

    // Measure natural wrapped title height. If there is not enough room for a
    // full one-line artist row under it, hide the artist so it never stacks.
    lv_obj_t* card = lv_obj_get_parent(label_media_title_);
    lv_obj_update_layout(card);
    const lv_coord_t content_h = lv_obj_get_content_height(card);
    const lv_coord_t header_h = 24;
    const lv_coord_t pad_row = 4;
    const lv_coord_t artist_h = 16;
    const lv_coord_t available_for_title_with_artist = content_h - header_h - pad_row - pad_row - artist_h;
    const lv_coord_t available_for_title_only = content_h - header_h - pad_row;

    // Temporarily unrestricted so LVGL reports the wrapped content height.
    lv_obj_set_height(label_media_title_, LV_SIZE_CONTENT);
    lv_obj_update_layout(label_media_title_);
    const lv_coord_t natural_title_h = lv_obj_get_height(label_media_title_);

    if (natural_title_h <= available_for_title_with_artist && artist[0] != '\0') {
      lv_obj_set_height(label_media_title_, natural_title_h);
      lv_obj_remove_flag(label_media_artist_, LV_OBJ_FLAG_HIDDEN);
    } else {
      lv_obj_set_height(label_media_title_, LV_MIN(natural_title_h, available_for_title_only));
      lv_obj_add_flag(label_media_artist_, LV_OBJ_FLAG_HIDDEN);
    }

    // Middle control reflects playback state: pause while playing, play while paused.
    if (media_buttons_[1]) {
      lv_obj_t* play_label = lv_obj_get_child(media_buttons_[1], 0);
      if (play_label)
        lv_label_set_text(play_label, media_device->playing ? LV_SYMBOL_PAUSE : LV_SYMBOL_PLAY);
    }

    for (auto* button : media_buttons_)
      lv_obj_remove_state(button, LV_STATE_DISABLED);
  } else {
    media_device_id_.clear();
    lv_label_set_text(label_media_title_, "暂无媒体");
    lv_label_set_text(label_media_artist_, "");
    lv_obj_set_height(label_media_title_, LV_SIZE_CONTENT);
    lv_obj_add_flag(label_media_artist_, LV_OBJ_FLAG_HIDDEN);
    if (media_buttons_[1]) {
      lv_obj_t* play_label = lv_obj_get_child(media_buttons_[1], 0);
      if (play_label)
        lv_label_set_text(play_label, LV_SYMBOL_PLAY);
    }
    for (auto* button : media_buttons_)
      lv_obj_add_state(button, LV_STATE_DISABLED);
  }
}
