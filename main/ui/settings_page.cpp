#include "ui/settings_page.hpp"
#include <algorithm>
#include "battery.hpp"
#include "display.hpp"
#include "driver/gpio.h"
#include "driver/rtc_io.h"
#include "esp_sleep.h"
#include "ip5306.hpp"
#include "kdeconnect_manager.hpp"
#include "lvgl.h"
#include "page_manager.hpp"
#include "sdkconfig.h"
#include <cstdio>
#include <esp_log.h>
#include <format>
#include <freertos/FreeRTOS.h>
#include <freertos/task.h>
#include <memory>
#include <unordered_map>
#include <utility>
#include <ui.hpp>

LV_FONT_DECLARE(lv_font_misans_14);

static const char* TAG = "settings";

// Keep LVGL rebuild short so IDLE1 can feed the task WDT.
static constexpr size_t kMaxWifiListItems = 20;
static constexpr size_t kWifiListYieldEvery = 4;

// ======================== Sleep helpers ========================

static constexpr gpio_num_t TP_INT_GPIO = (gpio_num_t)CONFIG_ZX_TP_INT_GPIO; // GPIO4

/** Pull TP_INT high, then wait until it stabilises high.
 *  Afterwards the pin is left as RTC input with pull-up so the touch
 *  controller can pull it low for wakeup. */
static void tp_int_pull_high_and_wait(void) {
  rtc_gpio_init(TP_INT_GPIO);
  rtc_gpio_set_direction(TP_INT_GPIO, RTC_GPIO_MODE_OUTPUT_ONLY);
  rtc_gpio_set_level(TP_INT_GPIO, 1);
  vTaskDelay(pdMS_TO_TICKS(10));

  // Switch back to input with pull-up so touch can drive it low for wakeup
  rtc_gpio_set_direction(TP_INT_GPIO, RTC_GPIO_MODE_INPUT_ONLY);
  gpio_set_pull_mode(TP_INT_GPIO, GPIO_PULLUP_ONLY);
  vTaskDelay(pdMS_TO_TICKS(5));
}

/** Restore TP_INT to normal GPIO input floating (as LGFX touch expects). */
static void tp_int_restore_input(void) {
  rtc_gpio_deinit(TP_INT_GPIO);
  gpio_reset_pin(TP_INT_GPIO);
  gpio_set_pull_mode(TP_INT_GPIO, GPIO_FLOATING);
}

/** Light Sleep: TP_INT pull-up → sleep → wake on TP_INT low (ext1). */
static void enter_light_sleep(void) {
  ESP_LOGI(TAG, "Light Sleep: pulling TP_INT high...");
  tp_int_pull_high_and_wait();

  // Use ext1 (RTC GPIO) — same as deep sleep, reliable on ESP32-S3
  ESP_ERROR_CHECK(esp_sleep_enable_ext1_wakeup(1ULL << TP_INT_GPIO, ESP_EXT1_WAKEUP_ANY_LOW));

  ESP_LOGI(TAG, "Entering Light Sleep");
  esp_light_sleep_start();

  // Woken up — restore TP_INT to input for LGFX touch
  ESP_LOGI(TAG, "Light Sleep wakeup");
  tp_int_restore_input();
}

/** Deep Sleep: TP_INT pull-up → deep sleep → wake on TP_INT low (ext1). */
extern "C" void enter_deep_sleep(void) {
  ESP_LOGI(TAG, "Deep Sleep: pulling TP_INT high...");
  tp_int_pull_high_and_wait();

  // Deep-sleep GPIO wakeup uses ext1 (RTC GPIO)
  ESP_ERROR_CHECK(esp_sleep_enable_ext1_wakeup(1ULL << TP_INT_GPIO, ESP_EXT1_WAKEUP_ANY_LOW));

  ESP_LOGI(TAG, "Entering Deep Sleep");
  esp_deep_sleep_start();
}

/** Boost Off: disable IP5306 boost → deep sleep, only USB cable can wake. */
static void enter_boost_off(void) {
  auto* pmic = pmic_get();
  if (pmic) {
    ESP_LOGI(TAG, "Boost Off: disabling IP5306 boost");
    pmic->setBoostMode(false);
  }

  // No GPIO wakeup — only USB plug-in (power cycle) will restart the system
  ESP_LOGI(TAG, "Boost Off: entering deep sleep (wake by USB cable)");
  esp_deep_sleep_start();
}

// ======================== Ctor / Dtor ========================

SettingsPage::SettingsPage(std::function<void()> on_back) : on_back_(std::move(on_back)), alive_(std::make_shared<bool>(true)) {}

SettingsPage::~SettingsPage() {
  *alive_ = false;
  if (bat_timer_) {
    lv_timer_delete(bat_timer_);
    bat_timer_ = nullptr;
  }
  // Clear WifiManager callbacks so they won't fire after destruction
  WifiManager::get().on_scan_done = nullptr;
  WifiManager::get().on_connected = nullptr;
  WifiManager::get().on_disconnected = nullptr;
  KdeConnectManager::get().on_state_changed = nullptr;
  // Free heap-allocated SSID strings
  for (auto* p : wifi_ssid_ptrs_) {
    delete p;
  }
  wifi_ssid_ptrs_.clear();
  for (auto* p : kde_device_id_ptrs_) {
    delete p;
  }
  kde_device_id_ptrs_.clear();
}

// ======================== WifiManager callbacks (dispatched to CPU1 via lv_async) ========================

void SettingsPage::register_wifi_callbacks(SettingsPage* page, std::shared_ptr<bool> alive) {
  WifiManager::get().on_scan_done = [page, alive](const std::vector<WiFiAPRecord>&) {
    struct CbData {
      SettingsPage* page;
      std::shared_ptr<bool> alive;
    };
    auto* d = new CbData{page, alive};
    lv_async_call(
      [](void* arg) {
        auto* cd = static_cast<CbData*>(arg);
        if (cd->alive && *cd->alive)
          cd->page->populate_wifi_list();
        delete cd;
      },
      d);
  };

  WifiManager::get().on_connected = [page, alive](const WiFiConnectionInfo&) {
    struct CbData {
      SettingsPage* page;
      std::shared_ptr<bool> alive;
    };
    auto* d = new CbData{page, alive};
    lv_async_call(
      [](void* arg) {
        auto* cd = static_cast<CbData*>(arg);
        if (cd->alive && *cd->alive) {
          cd->page->hide_connecting_dialog();
          cd->page->update_connection_info();
          cd->page->populate_wifi_list();
        }
        delete cd;
      },
      d);
  };

  WifiManager::get().on_disconnected = [page, alive]() {
    struct CbData {
      SettingsPage* page;
      std::shared_ptr<bool> alive;
    };
    auto* d = new CbData{page, alive};
    lv_async_call(
      [](void* arg) {
        auto* cd = static_cast<CbData*>(arg);
        if (cd->alive && *cd->alive) {
          cd->page->hide_connecting_dialog();
          cd->page->show_connect_failed_dialog();
          cd->page->update_connection_info();
          cd->page->populate_wifi_list();
        }
        delete cd;
      },
      d);
  };
}

// ======================== create() ========================

void SettingsPage::create(lv_obj_t* parent) {
  lv_obj_set_style_bg_color(parent, lv_color_hex(0x0a0a1a), 0);

  // ---- Tabview with left sidebar ----
  lv_obj_t* tabview = lv_tabview_create(parent);
  lv_obj_set_size(tabview, lv_pct(100), lv_pct(100));
  lv_tabview_set_tab_bar_position(tabview, LV_DIR_LEFT);
  lv_tabview_set_tab_bar_size(tabview, lv_pct(20));
  lv_obj_set_style_text_font(tabview, &lv_font_misans_14, 0);

  // ---- WiFi tab ----
  lv_obj_t* tab_wifi = lv_tabview_add_tab(tabview, LV_SYMBOL_WIFI " WiFi");
  lv_obj_set_style_bg_color(tab_wifi, lv_color_hex(0x0a0a1a), 0);
  lv_obj_set_style_text_font(tab_wifi, &lv_font_misans_14, 0);

  list_wifi_ = lv_list_create(tab_wifi);
  lv_obj_set_size(list_wifi_, lv_pct(100), lv_pct(100));
  lv_obj_set_user_data(list_wifi_, this);

  // Populate initial list and register callbacks
  populate_wifi_list();
  register_wifi_callbacks(this, alive_);

  // ---- Back button ----
  lv_obj_t* button_back = lv_button_create(parent);
  lv_obj_set_size(button_back, 80, 36);
  lv_obj_set_style_radius(button_back, 18, 0);
  lv_obj_set_style_bg_color(button_back, lv_color_hex(0xff0055), 0);
  lv_obj_align(button_back, LV_ALIGN_BOTTOM_LEFT, 10, -10);
  lv_obj_set_style_bg_opa(button_back, LV_OPA_80, 0);

  lv_obj_t* label_back = lv_label_create(button_back);
  lv_label_set_text(label_back, LV_SYMBOL_LEFT " 返回");
  lv_obj_center(label_back);

  if (on_back_) {
    lv_obj_add_event_cb(
      button_back,
      [](lv_event_t* e) {
        auto* self = static_cast<SettingsPage*>(lv_event_get_user_data(e));
        if (self->on_back_)
          self->on_back_();
      },
      LV_EVENT_CLICKED, this);
  }

  // ---- Trigger scan ----
  WifiManager::get().start_scan();

  // ---- Display tab ----
  lv_obj_t* tab_display = lv_tabview_add_tab(tabview, LV_SYMBOL_EYE_OPEN " 显示");
  lv_obj_set_style_bg_color(tab_display, lv_color_hex(0x0a0a1a), 0);
  lv_obj_set_style_text_font(tab_display, &lv_font_misans_14, 0);

  lv_obj_t* cont_display = lv_obj_create(tab_display);
  lv_obj_set_size(cont_display, lv_pct(100), lv_pct(100));
  lv_obj_set_style_border_width(cont_display, 0, 0);
  lv_obj_set_style_bg_opa(cont_display, LV_OPA_TRANSP, 0);
  lv_obj_set_flex_flow(cont_display, LV_FLEX_FLOW_COLUMN);
  lv_obj_set_flex_align(cont_display, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
  lv_obj_set_style_pad_all(cont_display, 12, 0);
  lv_obj_set_style_pad_row(cont_display, 12, 0);

  lv_obj_t* lbl_brightness = lv_label_create(cont_display);
  char bright_buf[24];
  uint8_t cur_bright = display_get_brightness();
  snprintf(bright_buf, sizeof(bright_buf), "亮度: %u%%", (unsigned)((cur_bright * 100 + 127) / 255));
  lv_label_set_text(lbl_brightness, bright_buf);

  lv_obj_t* slider_brightness = lv_slider_create(cont_display);
  lv_obj_set_width(slider_brightness, lv_pct(90));
  lv_slider_set_range(slider_brightness, 1, 255);
  lv_slider_set_value(slider_brightness, cur_bright, LV_ANIM_OFF);
  lv_obj_set_user_data(slider_brightness, lbl_brightness);
  auto brightness_cb = [](lv_event_t* e) {
    lv_obj_t* slider = static_cast<lv_obj_t*>(lv_event_get_target(e));
    auto* label = static_cast<lv_obj_t*>(lv_obj_get_user_data(slider));
    int32_t value = lv_slider_get_value(slider);
    const bool persist = lv_event_get_code(e) == LV_EVENT_RELEASED;
    display_set_brightness(static_cast<uint8_t>(value), persist);
    if (label) {
      char buf[24];
      snprintf(buf, sizeof(buf), "亮度: %u%%", (unsigned)((value * 100 + 127) / 255));
      lv_label_set_text(label, buf);
    }
  };
  lv_obj_add_event_cb(slider_brightness, brightness_cb, LV_EVENT_VALUE_CHANGED, nullptr);
  lv_obj_add_event_cb(slider_brightness, brightness_cb, LV_EVENT_RELEASED, nullptr);

  // ---- KDE Connect tab ----
  lv_obj_t* tab_kdeconnect = lv_tabview_add_tab(tabview, "KDE");
  lv_obj_set_style_bg_color(tab_kdeconnect, lv_color_hex(0x0a0a1a), 0);
  lv_obj_set_style_text_font(tab_kdeconnect, &lv_font_misans_14, 0);
  list_kdeconnect_ = lv_list_create(tab_kdeconnect);
  lv_obj_set_size(list_kdeconnect_, lv_pct(100), lv_pct(100));
  lv_obj_set_user_data(list_kdeconnect_, this);
  populate_kdeconnect_list();

  KdeConnectManager::get().on_state_changed = [page = this, alive = alive_] {
    lv_async_call(
      [](void* data) {
        auto* state = static_cast<std::pair<SettingsPage*, std::shared_ptr<bool>>*>(data);
        if (*state->second)
          state->first->populate_kdeconnect_list();
        delete state;
      },
      new std::pair<SettingsPage*, std::shared_ptr<bool>>{page, alive});
  };

  // ---- Sleep tab ----
  lv_obj_t* tab_sleep = lv_tabview_add_tab(tabview, LV_SYMBOL_CHARGE " 休眠");
  lv_obj_set_style_bg_color(tab_sleep, lv_color_hex(0x0a0a1a), 0);
  lv_obj_set_style_text_font(tab_sleep, &lv_font_misans_14, 0);

  // Vertical list for the three sleep options
  lv_obj_t* list_sleep = lv_list_create(tab_sleep);
  lv_obj_set_size(list_sleep, lv_pct(100), lv_pct(100));
  lv_obj_set_style_pad_all(list_sleep, 8, 0);

  // ---- Light Sleep ----
  lv_obj_t* btn_ls = lv_list_add_btn(list_sleep, LV_SYMBOL_PLAY, "Light Sleep");
  lv_obj_set_user_data(btn_ls, this);
  lv_obj_add_event_cb(btn_ls, [](lv_event_t* e) { enter_light_sleep(); }, LV_EVENT_CLICKED, nullptr);

  // ---- Deep Sleep ----
  lv_obj_t* btn_ds = lv_list_add_btn(list_sleep, LV_SYMBOL_PLAY, "Deep Sleep");
  lv_obj_add_event_cb(btn_ds, [](lv_event_t* e) { enter_deep_sleep(); }, LV_EVENT_CLICKED, nullptr);

  // ---- Boost Off ----
  lv_obj_t* btn_bo = lv_list_add_btn(list_sleep, LV_SYMBOL_POWER, "Boost Off");
  lv_obj_add_event_cb(btn_bo, [](lv_event_t* e) { enter_boost_off(); }, LV_EVENT_CLICKED, nullptr);

  // ---- Battery tab ----
  lv_obj_t* tab_battery = lv_tabview_add_tab(tabview, LV_SYMBOL_BATTERY_FULL " 电池");
  lv_obj_set_style_bg_color(tab_battery, lv_color_hex(0x0a0a1a), 0);
  lv_obj_set_style_text_font(tab_battery, &lv_font_misans_14, 0);

  lv_obj_t* cont_bat = lv_obj_create(tab_battery);
  lv_obj_set_size(cont_bat, lv_pct(100), lv_pct(100));
  lv_obj_set_style_border_width(cont_bat, 0, 0);
  lv_obj_set_style_bg_opa(cont_bat, LV_OPA_TRANSP, 0);
  lv_obj_set_flex_flow(cont_bat, LV_FLEX_FLOW_COLUMN);
  lv_obj_set_flex_align(cont_bat, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
  lv_obj_set_style_pad_all(cont_bat, 12, 0);
  lv_obj_set_style_pad_row(cont_bat, 8, 0);

  // PMIC status
  lbl_pmic_charge_ = lv_label_create(cont_bat);
  lv_label_set_text(lbl_pmic_charge_, "充电: --");

  lbl_pmic_bat_full_ = lv_label_create(cont_bat);
  lv_label_set_text(lbl_pmic_bat_full_, "满电: --");

  lbl_pmic_load_ = lv_label_create(cont_bat);
  lv_label_set_text(lbl_pmic_load_, "负载: --");

  // Voltage
  lbl_bat_voltage_ = lv_label_create(cont_bat);
  lv_label_set_text(lbl_bat_voltage_, "电压: -- mV");

  // Percentage
  lbl_bat_pct_ = lv_label_create(cont_bat);
  lv_label_set_text(lbl_bat_pct_, "电量: --%");

  // Periodic timer to refresh battery data
  bat_timer_ = lv_timer_create(
    [](lv_timer_t* t) {
      auto* self = static_cast<SettingsPage*>(lv_timer_get_user_data(t));
      if (!self || !self->lbl_pmic_charge_ || !self->lbl_pmic_bat_full_ || !self->lbl_pmic_load_ || !self->lbl_bat_voltage_ ||
          !self->lbl_bat_pct_)
        return;

      // Guard against PMIC not yet initialised
      auto* pmic = pmic_get();
      if (!pmic)
        return;

      // IP5306 data
      bool chg = pmic->isCharging();
      bool full = pmic->isBatteryFull();
      bool load = pmic->isLightLoad();

      lv_label_set_text(self->lbl_pmic_charge_, chg ? "充电: " LV_SYMBOL_OK " 是" : "充电: " LV_SYMBOL_CLOSE " 否");
      lv_label_set_text(self->lbl_pmic_bat_full_, full ? "满电: " LV_SYMBOL_OK " 是" : "满电: " LV_SYMBOL_CLOSE " 否");
      lv_label_set_text(self->lbl_pmic_load_, load ? "负载: " LV_SYMBOL_CHARGE " 轻载" : "负载: " LV_SYMBOL_OK " 正常");

      // Battery voltage & percentage
      int mv = battery_read_mv();
      int pct = battery_read_pct();
      char buf[32];
      snprintf(buf, sizeof(buf), "电压: %d mV", mv);
      lv_label_set_text(self->lbl_bat_voltage_, buf);
      snprintf(buf, sizeof(buf), "电量: %d%%", pct);
      lv_label_set_text(self->lbl_bat_pct_, buf);
    },
    2000, this);
}

void SettingsPage::populate_kdeconnect_list() {
  if (!list_kdeconnect_)
    return;
  for (auto* p : kde_device_id_ptrs_) {
    delete p;
  }
  kde_device_id_ptrs_.clear();
  lv_obj_clean(list_kdeconnect_);

  const std::string local_name = KdeConnectManager::get().device_name();
  std::string heading = "本机: " + local_name;
  lv_obj_t* name_button = lv_list_add_btn(list_kdeconnect_, LV_SYMBOL_EDIT, heading.c_str());
  lv_obj_add_event_cb(
    name_button,
    [](lv_event_t*) {
      lv_obj_t* msgbox = lv_msgbox_create(nullptr);
      lv_obj_set_style_text_font(msgbox, &lv_font_misans_14, 0);
      lv_msgbox_add_title(msgbox, "设备名称");
      lv_obj_t* textarea = lv_textarea_create(msgbox);
      lv_textarea_set_one_line(textarea, true);
      lv_textarea_set_max_length(textarea, 32);
      lv_textarea_set_text(textarea, KdeConnectManager::get().device_name().c_str());
      lv_keyboard_set_textarea(kb, textarea);
      lv_obj_remove_flag(kb, LV_OBJ_FLAG_HIDDEN);
      lv_obj_t* save = lv_msgbox_add_footer_button(msgbox, "保存");
      lv_obj_add_event_cb(
        save,
        [](lv_event_t* event) {
          auto* box = static_cast<lv_obj_t*>(lv_event_get_user_data(event));
          lv_obj_t* textarea = nullptr;
          const uint32_t count = lv_obj_get_child_count(box);
          for (uint32_t i = 0; i < count; ++i) {
            lv_obj_t* child = lv_obj_get_child(box, i);
            if (lv_obj_check_type(child, &lv_textarea_class)) {
              textarea = child;
              break;
            }
          }
          if (textarea)
            KdeConnectManager::get().set_device_name(lv_textarea_get_text(textarea));
          lv_obj_add_flag(kb, LV_OBJ_FLAG_HIDDEN);
          lv_msgbox_close(box);
        },
        LV_EVENT_CLICKED, msgbox);
      lv_obj_t* cancel = lv_msgbox_add_footer_button(msgbox, "取消");
      lv_obj_add_event_cb(
        cancel,
        [](lv_event_t* event) {
          lv_obj_add_flag(kb, LV_OBJ_FLAG_HIDDEN);
          lv_msgbox_close(static_cast<lv_obj_t*>(lv_event_get_user_data(event)));
        },
        LV_EVENT_CLICKED, msgbox);
    },
    LV_EVENT_CLICKED, nullptr);
  lv_list_add_text(list_kdeconnect_, "点击设备可配对或解除配对");

  const auto devices = KdeConnectManager::get().devices();
  if (devices.empty()) {
    lv_list_add_text(list_kdeconnect_, "正在搜索 KDE Connect 设备...");
    return;
  }
  for (const auto& device : devices) {
    std::string text = device.name;
    text += device.paired ? "\n已配对" : "\n未配对";
    if (device.pair_requested)
      text += " · 等待安全连接";
    if (device.pair_confirmation_pending)
      text += " · 等待确认";
    text += device.connected ? " · 已连接" : (device.online ? " · 已发现" : " · 离线");
    auto* id = new std::string(device.id);
    lv_obj_t* button = lv_list_add_btn(list_kdeconnect_, LV_SYMBOL_BLUETOOTH, text.c_str());
    lv_obj_add_event_cb(button, on_kde_device_click, LV_EVENT_CLICKED, id);
    kde_device_id_ptrs_.push_back(id);
    if (device.paired && device.online) {
      auto* find_id = new std::string(device.id);
      std::string find_text = "查找 " + device.name;
      lv_obj_t* find_button = lv_list_add_btn(list_kdeconnect_, LV_SYMBOL_AUDIO, find_text.c_str());
      lv_obj_add_event_cb(
        find_button,
        [](lv_event_t* event) {
          auto* id = static_cast<std::string*>(lv_event_get_user_data(event));
          if (id)
            KdeConnectManager::get().find_device(*id);
        },
        LV_EVENT_CLICKED, find_id);
      kde_device_id_ptrs_.push_back(find_id);
    }
  }
}

void SettingsPage::on_kde_device_click(lv_event_t* e) {
  auto* id = static_cast<std::string*>(lv_event_get_user_data(e));
  if (!id)
    return;
  const auto devices = KdeConnectManager::get().devices();
  auto it = std::find_if(devices.begin(), devices.end(), [&](const KdeConnectDevice& device) { return device.id == *id; });
  if (it == devices.end())
    return;
  if (it->paired) {
    KdeConnectManager::get().unpair(*id);
  } else {
    KdeConnectManager::get().request_pair(*id);
  }
}

// ======================== populate_wifi_list() ========================

void SettingsPage::populate_wifi_list() {
  if (!list_wifi_)
    return;

  ESP_LOGI(TAG, "Populating WiFi list");

  // Free old tracked SSID strings
  for (auto* p : wifi_ssid_ptrs_) {
    delete p;
  }
  wifi_ssid_ptrs_.clear();

  // Remove all children from the list
  lv_obj_clean(list_wifi_);

  // ---- WiFi on/off switch ----
  lv_obj_t* btn_switch = lv_list_add_btn(list_wifi_, LV_SYMBOL_POWER, "启用 WiFi");
  wifi_switch_ = lv_switch_create(btn_switch);
  lv_obj_remove_flag(wifi_switch_, LV_OBJ_FLAG_CLICKABLE);
  lv_obj_set_flex_align(btn_switch, LV_FLEX_ALIGN_SPACE_BETWEEN, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);

  // Set switch state based on Wi-Fi enabled status
  if (WifiManager::get().is_wifi_enabled()) {
    lv_obj_add_state(wifi_switch_, LV_STATE_CHECKED);
  } else {
    lv_obj_clear_state(wifi_switch_, LV_STATE_CHECKED);
  }

  lv_obj_add_event_cb(
    btn_switch,
    [](lv_event_t* e) {
      auto* sw = static_cast<lv_obj_t*>(lv_event_get_user_data(e));
      if (lv_obj_has_state(sw, LV_STATE_CHECKED)) {
        lv_obj_add_state(sw, LV_STATE_CHECKED);
        WifiManager::get().enable_wifi();
      } else {
        lv_obj_clear_state(sw, LV_STATE_CHECKED);
        WifiManager::get().disable_wifi();
      }
    },
    LV_EVENT_CLICKED, wifi_switch_);

  // ---- Current connection info ----
  update_connection_info();

  // ---- Scan results ----
  auto results = WifiManager::get().get_scan_results();
  auto conn_info = WifiManager::get().get_connection_info();

  if (results.empty()) {
    lv_obj_t* label_hint = lv_label_create(list_wifi_);
    lv_label_set_text(label_hint, "正在扫描...");
    lv_obj_set_style_text_color(label_hint, lv_color_hex(0x888888), 0);
    lv_obj_set_width(label_hint, lv_pct(100));
    lv_obj_set_style_pad_all(label_hint, 12, 0);
    return;
  }

  // Dedupe by SSID (keep strongest RSSI), drop empty/connected SSIDs.
  std::unordered_map<std::string, WiFiAPRecord> best_by_ssid;
  best_by_ssid.reserve(results.size());
  for (const auto& ap : results) {
    if (ap.ssid.empty())
      continue;
    if (conn_info.connected && ap.ssid == conn_info.ssid)
      continue;
    auto it = best_by_ssid.find(ap.ssid);
    if (it == best_by_ssid.end() || ap.rssi > it->second.rssi)
      best_by_ssid[ap.ssid] = ap;
  }

  std::vector<WiFiAPRecord> filtered;
  filtered.reserve(best_by_ssid.size());
  for (auto& kv : best_by_ssid)
    filtered.push_back(std::move(kv.second));

  std::sort(filtered.begin(), filtered.end(),
            [](const WiFiAPRecord& a, const WiFiAPRecord& b) { return a.rssi > b.rssi; });
  if (filtered.size() > kMaxWifiListItems)
    filtered.resize(kMaxWifiListItems);

  for (size_t i = 0; i < filtered.size(); ++i) {
    const auto& ap = filtered[i];
    auto* ssid_str = new std::string(ap.ssid);
    lv_obj_t* btn = lv_list_add_btn(list_wifi_, LV_SYMBOL_WIFI, ap.ssid.c_str());
    lv_obj_add_event_cb(btn, on_wifi_item_click, LV_EVENT_CLICKED, ssid_str);
    wifi_ssid_ptrs_.push_back(ssid_str);

    // Yield so IDLE1 can reset the task WDT during long list builds.
    if ((i + 1) % kWifiListYieldEvery == 0)
      vTaskDelay(1);
  }
}

// ======================== update_connection_info() ========================

void SettingsPage::update_connection_info() {
  auto info = WifiManager::get().get_connection_info();

  if (info.connected) {
    std::string text = info.ssid + "\nIP: " + info.ip + "\nMAC: " + info.mac;
    current_wifi_info_ = lv_list_add_button(list_wifi_, LV_SYMBOL_OK, text.c_str());
    lv_obj_set_style_text_color(current_wifi_info_, lv_color_hex(0x00ff88), 0);
  } else {
    current_wifi_info_ = lv_list_add_button(list_wifi_, LV_SYMBOL_CLOSE, "未连接");
    lv_obj_set_style_text_color(current_wifi_info_, lv_color_hex(0x888888), 0);
  }
}

// ======================== Connecting dialog ========================

void SettingsPage::show_connecting_dialog(const std::string& ssid) {
  connecting_msgbox_ = lv_msgbox_create(nullptr);
  lv_obj_set_style_text_font(connecting_msgbox_, &lv_font_misans_14, 0);
  lv_msgbox_add_title(connecting_msgbox_, ("正在连接到 " + ssid).c_str());
  lv_msgbox_add_text(connecting_msgbox_, "请稍候...");
}

void SettingsPage::hide_connecting_dialog() {
  if (connecting_msgbox_) {
    lv_obj_t* parent = lv_obj_get_parent(connecting_msgbox_);
    lv_msgbox_close(connecting_msgbox_);
    if (parent)
      lv_obj_del(parent);
    connecting_msgbox_ = nullptr;
  }
}

void SettingsPage::show_connect_failed_dialog() {
  lv_obj_t* msgbox = lv_msgbox_create(nullptr);
  lv_obj_set_style_text_font(msgbox, &lv_font_misans_14, 0);
  lv_msgbox_add_title(msgbox, "连接失败");
  lv_msgbox_add_text(msgbox, "请检查密码后重试");

  lv_obj_t* btn_ok = lv_msgbox_add_footer_button(msgbox, "确定");
  lv_obj_add_event_cb(
    btn_ok,
    [](lv_event_t* e) {
      auto* mb = static_cast<lv_obj_t*>(lv_event_get_current_target(e));
      lv_obj_t* parent = lv_obj_get_parent(lv_obj_get_parent(mb));
      lv_msgbox_close(mb);
      lv_obj_del(parent);
    },
    LV_EVENT_CLICKED, nullptr);
}

// ======================== connect_to_ap ========================

void SettingsPage::connect_to_ap(const std::string& ssid, const char* password) {
  WifiManager::get().connect(ssid, password ? password : "");
  show_connecting_dialog(ssid);
}

// ======================== Static event callbacks ========================

void SettingsPage::on_wifi_item_click(lv_event_t* e) {
  auto* ssid = static_cast<std::string*>(lv_event_get_user_data(e));
  if (!ssid || ssid->empty())
    return;

  // Retrieve SettingsPage from the list's user data
  auto* btn = static_cast<lv_obj_t*>(lv_event_get_current_target(e));
  lv_obj_t* list = lv_obj_get_parent(btn);
  auto* page = static_cast<SettingsPage*>(lv_obj_get_user_data(list));
  if (!page)
    return;

  // ---- Create password dialog ----
  lv_obj_t* msgbox = lv_msgbox_create(nullptr);
  lv_obj_set_style_text_font(msgbox, &lv_font_misans_14, 0);
  lv_msgbox_add_title(msgbox, ssid->c_str());

  lv_obj_t* ta_password = lv_textarea_create(msgbox);
  lv_textarea_set_one_line(ta_password, true);
  lv_textarea_set_password_mode(ta_password, true);
  lv_textarea_set_placeholder_text(ta_password, "密码");

  lv_keyboard_set_textarea(kb, ta_password);
  lv_obj_remove_flag(kb, LV_OBJ_FLAG_HIDDEN);

  // Store page reference in msgbox user_data
  lv_obj_set_user_data(msgbox, page);

  // "连接" button
  lv_obj_t* button_connect = lv_msgbox_add_footer_button(msgbox, "连接");
  lv_obj_add_event_cb(button_connect, on_connect_btn_click, LV_EVENT_CLICKED, msgbox);

  // "取消" button
  lv_obj_t* button_cancel = lv_msgbox_add_footer_button(msgbox, "取消");
  lv_obj_add_event_cb(button_cancel, on_connect_cancel, LV_EVENT_CLICKED, msgbox);
}

void SettingsPage::on_connect_btn_click(lv_event_t* e) {
  auto* msgbox = static_cast<lv_obj_t*>(lv_event_get_user_data(e));
  if (!msgbox)
    return;

  auto* page = static_cast<SettingsPage*>(lv_obj_get_user_data(msgbox));
  if (!page)
    return;

  // Get SSID from the title
  lv_obj_t* title = lv_msgbox_get_title(msgbox);
  if (!title)
    return;
  const char* ssid_text = lv_label_get_text(title);

  // Get password textarea and read its content before closing
  lv_obj_t* ta_password = nullptr;
  uint32_t child_cnt = lv_obj_get_child_count(msgbox);
  for (uint32_t i = 0; i < child_cnt; i++) {
    lv_obj_t* child = lv_obj_get_child(msgbox, i);
    if (lv_obj_check_type(child, &lv_textarea_class)) {
      ta_password = child;
      break;
    }
  }
  const char* pwd = ta_password ? lv_textarea_get_text(ta_password) : "";

  // Save strings BEFORE closing msgbox (text buffer becomes invalid after close)
  std::string ssid_copy = ssid_text ? ssid_text : "";
  std::string pwd_copy = pwd ? pwd : "";

  // Hide keyboard and close password dialog
  lv_obj_add_flag(kb, LV_OBJ_FLAG_HIDDEN);
  lv_msgbox_close(msgbox);

  // Connect
  if (!ssid_copy.empty()) {
    page->connect_to_ap(ssid_copy, pwd_copy.c_str());
  }
}

void SettingsPage::on_connect_cancel(lv_event_t* e) {
  auto* msgbox = static_cast<lv_obj_t*>(lv_event_get_user_data(e));
  if (!msgbox)
    return;

  lv_obj_add_flag(kb, LV_OBJ_FLAG_HIDDEN);
  lv_msgbox_close(msgbox);
}
