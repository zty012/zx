/*
 * SPDX-FileCopyrightText: 2024 zx
 *
 * SPDX-License-Identifier: CC0-1.0
 *
 * Battery voltage reader — ADC1_CH0 (GPIO1) with voltage divider.
 *
 * Battery voltage = ADC_mV * (R1 + R2) / R2
 * Default: R1 = R2 = 10kΩ, so VBAT = ADC_mV * 2
 */

#include "battery.hpp"
#include "adc_shared.hpp"
#include "esp_adc/adc_cali.h"
#include "esp_adc/adc_cali_scheme.h"
#include "esp_adc/adc_oneshot.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "sdkconfig.h"

static const char* TAG = "battery";

static adc_cali_handle_t s_cali_bat = nullptr;
static int s_bat_mv_cached = 0;

#define BAT_OVERSAMPLE_NUM 64

// GPIO1 → ADC1_CH0 on ESP32-S3
static const adc_channel_t BAT_ADC_CHANNEL = ADC_CHANNEL_0;

static void battery_timer_cb(void* arg) {
  (void)arg;
  adc_oneshot_unit_handle_t adc1 = adc_shared_get_handle();
  if (!adc1)
    return;

  int sum_mv = 0;
  int count = 0;

  for (int i = 0; i < BAT_OVERSAMPLE_NUM; i++) {
    int raw = 0;
    if (adc_oneshot_read(adc1, BAT_ADC_CHANNEL, &raw) != ESP_OK)
      continue;

    int adc_mv = 0;
    if (s_cali_bat) {
      if (adc_cali_raw_to_voltage(s_cali_bat, raw, &adc_mv) != ESP_OK)
        adc_mv = raw * 3100 / 4095;
    } else {
      adc_mv = raw * 3100 / 4095;
    }

    sum_mv += adc_mv;
    count++;
  }

  if (count == 0) {
    s_bat_mv_cached = 0;
    return;
  }

  int avg_adc_mv = sum_mv / count;

  s_bat_mv_cached = (uint64_t)avg_adc_mv * (CONFIG_ZX_BAT_DIVIDER_R1 + CONFIG_ZX_BAT_DIVIDER_R2) / CONFIG_ZX_BAT_DIVIDER_R2;
}

void battery_init(void) {
  adc_oneshot_unit_handle_t adc1 = adc_shared_get_handle();

  adc_oneshot_chan_cfg_t chan_cfg = {};
  chan_cfg.atten = ADC_ATTEN_DB_12;
  chan_cfg.bitwidth = ADC_BITWIDTH_12;
  ESP_ERROR_CHECK(adc_oneshot_config_channel(adc1, BAT_ADC_CHANNEL, &chan_cfg));

  // ---- Calibration (eFuse curve) ----
  adc_cali_curve_fitting_config_t cali_cfg = {};
  cali_cfg.unit_id = ADC_UNIT_1;
  cali_cfg.chan = BAT_ADC_CHANNEL;
  cali_cfg.atten = ADC_ATTEN_DB_12;
  cali_cfg.bitwidth = ADC_BITWIDTH_12;

  esp_err_t ret = adc_cali_create_scheme_curve_fitting(&cali_cfg, &s_cali_bat);
  if (ret != ESP_OK) {
    ESP_LOGW(TAG, "Calibration scheme failed (%s), using raw approximation", esp_err_to_name(ret));
    s_cali_bat = nullptr;
  }

  const esp_timer_create_args_t args = {
    .callback = &battery_timer_cb,
    .arg = NULL,
    .dispatch_method = ESP_TIMER_TASK,
    .name = "battery_timer",
    .skip_unhandled_events = false,
  };
  esp_timer_handle_t timer;
  ESP_ERROR_CHECK(esp_timer_create(&args, &timer));
  ESP_ERROR_CHECK(esp_timer_start_periodic(timer, 5 * 1000 * 1000));

  // Initial read
  battery_timer_cb(NULL);

  ESP_LOGI(TAG, "Battery voltage init on ADC1_CH0, divider %d/%d, %d-sample avg every 5s", CONFIG_ZX_BAT_DIVIDER_R1,
           CONFIG_ZX_BAT_DIVIDER_R2, BAT_OVERSAMPLE_NUM);
}

int battery_read_mv(void) { return s_bat_mv_cached; }

/** Li-ion discharge curve (voltage → percentage), interpolated. */
static int battery_voltage_to_pct(int mv) {
  // Voltage → percentage lookup table (mV → %)
  // Standard 3.7V Li-ion with 4.20V full charge, 3.00V cutoff
  static constexpr int kPoints[][2] = {
    {4200, 100}, {4100, 90}, {3950, 80}, {3850, 70}, {3750, 60}, {3650, 50}, {3550, 40}, {3450, 30}, {3350, 20}, {3200, 10}, {3000, 0},
  };
  static constexpr int kNum = sizeof(kPoints) / sizeof(kPoints[0]);

  if (mv >= kPoints[0][0])
    return 100;
  if (mv <= kPoints[kNum - 1][0])
    return 0;

  for (int i = 0; i < kNum - 1; i++) {
    if (mv >= kPoints[i + 1][0] && mv <= kPoints[i][0]) {
      // Linear interpolation between kPoints[i] and kPoints[i+1]
      int dy = kPoints[i + 1][1] - kPoints[i][1];
      int dx = kPoints[i + 1][0] - kPoints[i][0];
      if (dx == 0)
        return kPoints[i][1];
      return kPoints[i][1] + (mv - kPoints[i][0]) * dy / dx;
    }
  }
  return 0;
}

int battery_read_pct(void) { return battery_voltage_to_pct(s_bat_mv_cached); }
