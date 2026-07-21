#pragma once

#include "lvgl.h"
#include "ui/page.hpp"
#include "wifi_manager.hpp"
#include <functional>
#include <memory>
#include <string>
#include <vector>

class SettingsPage : public Page {
public:
  explicit SettingsPage(std::function<void()> on_back = nullptr);
  ~SettingsPage() override;

  void create(lv_obj_t* parent) override;

private:
  void populate_wifi_list();
  void update_connection_info();
  void show_connecting_dialog(const std::string& ssid);
  void hide_connecting_dialog();
  void show_connect_failed_dialog();
  void connect_to_ap(const std::string& ssid, const char* password);
  void populate_kdeconnect_list();
  static void on_kde_device_click(lv_event_t* e);

  // Callback registration helper (needs private access)
  static void register_wifi_callbacks(SettingsPage* page, std::shared_ptr<bool> alive);

  // Callback helpers for WiFi list items
  static void on_wifi_item_click(lv_event_t* e);
  static void on_connect_btn_click(lv_event_t* e);
  static void on_connect_cancel(lv_event_t* e);

  std::function<void()> on_back_;
  std::shared_ptr<bool> alive_;

  lv_obj_t* list_wifi_ = nullptr;
  lv_obj_t* current_wifi_info_ = nullptr;
  lv_obj_t* wifi_switch_ = nullptr;
  lv_obj_t* connecting_msgbox_ = nullptr;
  lv_obj_t* list_kdeconnect_ = nullptr;

  // Battery tab widgets
  lv_obj_t* lbl_bat_voltage_ = nullptr;
  lv_obj_t* lbl_bat_pct_ = nullptr;
  lv_obj_t* lbl_pmic_charge_ = nullptr;
  lv_obj_t* lbl_pmic_bat_full_ = nullptr;
  lv_obj_t* lbl_pmic_load_ = nullptr;
  lv_timer_t* bat_timer_ = nullptr;

  // Track heap-allocated SSID strings for cleanup
  std::vector<std::string*> wifi_ssid_ptrs_;
  std::vector<std::string*> kde_device_id_ptrs_;

  bool registered_ = false;
};
