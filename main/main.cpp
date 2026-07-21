/*
 * SPDX-FileCopyrightText: 2024 zx
 *
 * SPDX-License-Identifier: CC0-1.0
 *
 * Clock for zx ESP32-S3 board.
 */

#include "adc_shared.hpp"
#include "battery.hpp"
#include "buzzer.hpp"
#include "display.hpp"
#include "esp_log.h"
#include "esp_timer.h"
#include "ip5306.hpp"
#include "kdeconnect_manager.hpp"
#include "lgfx.hpp"
#include "lvgl.h"
#include "sdkconfig.h"
#include "ui.hpp"
#include "wifi_manager.hpp"
#include <stdio.h>

static const char* TAG = "zx_clock";

// ====================== app_main ======================

extern "C" void app_main(void) {
  ESP_LOGI(TAG, "=== zx Clock ===");

  // ---- Display & LVGL ----
  display_init();

  // ---- PMIC (IP5306) ----
  pmic_init();

  // ---- Battery ADC ----
  battery_init();

  // ---- Buzzer ----
  buzzer_init();

  // ---- Wi-Fi on CPU0 ----
  WifiManager::get().init();

  // ---- KDE Connect LAN service ----
  KdeConnectManager::get().init();

  // ---- UI ----
  ui_create();

  // ---- Start dedicated LVGL task on CPU1 ----
  display_start_lvgl_task();

  // ---- LVGL tick timer (1 ms, runs on whichever CPU) ----
  const esp_timer_create_args_t tick_args = {
    .callback = &lvgl_tick_cb,
    .arg = NULL,
    .dispatch_method = ESP_TIMER_TASK,
    .name = "lvgl_tick",
    .skip_unhandled_events = false,
  };
  esp_timer_handle_t tick_timer;
  ESP_ERROR_CHECK(esp_timer_create(&tick_args, &tick_timer));
  ESP_ERROR_CHECK(esp_timer_start_periodic(tick_timer, 1000));

  ESP_LOGI(TAG, "Clock ready");
}
