#include "ui.hpp"
#include "lvgl.h"
#include "kdeconnect_manager.hpp"
#include "page_manager.hpp"
#include "ui/clock_page.hpp"
#include "ui/settings_page.hpp"
#include <string>

LV_FONT_DECLARE(lv_font_misans_14);

static PageManager pm;
static ClockPage* g_clock = nullptr;

static void show_pairing_request(const KdeConnectPairRequest& request) {
  struct PairDialogData {
    KdeConnectPairRequest request;
  };
  auto* data = new PairDialogData{request};
  lv_async_call(
    [](void* arg) {
      auto* data = static_cast<PairDialogData*>(arg);
      lv_obj_t* msgbox = lv_msgbox_create(nullptr);
      lv_obj_set_style_text_font(msgbox, &lv_font_misans_14, 0);
      lv_msgbox_add_title(msgbox, "KDE Connect 配对请求");
      std::string text = "允许与 \"" + data->request.device_name + "\" 配对？\n验证码: " + data->request.verification_key + "\n" +
        data->request.address;
      lv_msgbox_add_text(msgbox, text.c_str());
      lv_obj_t* accept = lv_msgbox_add_footer_button(msgbox, "允许");
      lv_obj_add_event_cb(
        accept,
        [](lv_event_t* event) {
          KdeConnectManager::get().respond_to_pairing(true);
          auto* button = static_cast<lv_obj_t*>(lv_event_get_current_target(event));
          lv_msgbox_close(lv_obj_get_parent(lv_obj_get_parent(button)));
        },
        LV_EVENT_CLICKED, nullptr);
      lv_obj_t* reject = lv_msgbox_add_footer_button(msgbox, "拒绝");
      lv_obj_add_event_cb(
        reject,
        [](lv_event_t* event) {
          KdeConnectManager::get().respond_to_pairing(false);
          auto* button = static_cast<lv_obj_t*>(lv_event_get_current_target(event));
          lv_msgbox_close(lv_obj_get_parent(lv_obj_get_parent(button)));
        },
        LV_EVENT_CLICKED, nullptr);
      delete data;
    },
    data);
}

// IME 全局变量
lv_obj_t* ime = nullptr;
lv_obj_t* kb = nullptr;

// Helper: push settings page onto the stack
static void push_settings_page() {
  pm.push(new SettingsPage([] { pm.pop(); }));
}

// ======================== create UI ========================

void ui_create(void) {
  lv_obj_t* scr = lv_scr_act();
  lv_obj_set_style_bg_color(scr, lv_color_hex(0x000000), 0);
  lv_obj_set_style_text_font(scr, &lv_font_misans_14, 0);

  //   ime = lv_ime_pinyin_create(lv_screen_active());
  kb = lv_keyboard_create(lv_layer_sys());
  lv_obj_set_align(kb, LV_ALIGN_BOTTOM_MID);
  lv_obj_set_size(kb, lv_pct(50), lv_pct(30));
  lv_obj_add_flag(kb, LV_OBJ_FLAG_CLICKABLE);
  lv_obj_add_flag(kb, LV_OBJ_FLAG_HIDDEN);
  //   lv_ime_pinyin_set_keyboard(ime, kb);

  // Root page = clock
  g_clock = new ClockPage(push_settings_page);
  pm.push(g_clock);
  KdeConnectManager::get().on_pairing_requested = show_pairing_request;
}

// ======================== update UI ========================

void ui_update(void) {
  if (g_clock)
    g_clock->update();
}
