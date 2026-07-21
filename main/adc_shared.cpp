/*
 * SPDX-FileCopyrightText: 2024 zx
 *
 * SPDX-License-Identifier: CC0-1.0
 *
 * Shared ADC1 oneshot unit — hall sensor (CH7) and battery (CH0)
 * share the same ADC1 unit to avoid "adc1 is already in use".
 */

#include "adc_shared.hpp"
#include "esp_log.h"

static const char *TAG = "adc_shared";

static adc_oneshot_unit_handle_t s_adc1 = nullptr;
static bool s_initialised = false;

void adc_shared_init(void)
{
  if (s_initialised)
    return;

  adc_oneshot_unit_init_cfg_t init_cfg = {};
  init_cfg.unit_id = ADC_UNIT_1;
  ESP_ERROR_CHECK(adc_oneshot_new_unit(&init_cfg, &s_adc1));

  s_initialised = true;
  ESP_LOGI(TAG, "ADC1 oneshot unit created (shared by hall & battery)");
}

adc_oneshot_unit_handle_t adc_shared_get_handle(void)
{
  if (!s_initialised)
    adc_shared_init();
  return s_adc1;
}
