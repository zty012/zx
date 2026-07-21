#pragma once

#include "ui/page.hpp"
#include <functional>
#include <string>

class ClockPage : public Page
{
public:
  /** @param on_tap Called when the settings card is tapped. */
  explicit ClockPage(std::function<void()> on_tap = nullptr);

  void create(lv_obj_t *parent) override;

  /** Update the time display. Call this periodically. */
  void update();

private:
  void refresh_kdeconnect();
  lv_obj_t *label_time_ = nullptr;
  lv_obj_t *label_date_ = nullptr;
  lv_obj_t *label_battery_ = nullptr;
  lv_obj_t *label_kdeconnect_ = nullptr;
  lv_obj_t *label_media_title_ = nullptr;
  lv_obj_t *label_media_artist_ = nullptr;
  lv_obj_t *button_stop_ring_ = nullptr;
  lv_obj_t *media_buttons_[3] = {};
  std::string media_device_id_;
  std::function<void()> on_tap_;
};
