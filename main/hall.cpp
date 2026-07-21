/*
 * SPDX-FileCopyrightText: 2024 zx
 *
 * SPDX-License-Identifier: CC0-1.0
 *
 * Hall sensor driver — JSM601 linear hall effect sensor on ADC1_CH7 (GPIO8).
 */

#include "hall.hpp"
#include "adc_shared.hpp"
#include "esp_log.h"
#include "esp_timer.h"
#include "esp_adc/adc_oneshot.h"

static const char *TAG = "hall";

#define HALL_OVERSAMPLE_NUM 64

static int s_hall_cached = 0;

static void hall_timer_cb(void *arg)
{
    (void)arg;
    adc_oneshot_unit_handle_t adc1 = adc_shared_get_handle();
    if (!adc1)
        return;

    int sum = 0;
    for (int i = 0; i < HALL_OVERSAMPLE_NUM; i++)
    {
        int val = 0;
        adc_oneshot_read(adc1, ADC_CHANNEL_7, &val);
        sum += val;
    }
    s_hall_cached = sum / HALL_OVERSAMPLE_NUM;
}

void hall_init(void)
{
    adc_oneshot_unit_handle_t adc1 = adc_shared_get_handle();

    adc_oneshot_chan_cfg_t chan_cfg = {};
    chan_cfg.atten = ADC_ATTEN_DB_12;
    chan_cfg.bitwidth = ADC_BITWIDTH_12;
    adc_oneshot_config_channel(adc1, ADC_CHANNEL_7, &chan_cfg);

    const esp_timer_create_args_t args = {
        .callback = &hall_timer_cb,
        .arg = NULL,
        .dispatch_method = ESP_TIMER_TASK,
        .name = "hall_timer",
        .skip_unhandled_events = false,
    };
    esp_timer_handle_t timer;
    ESP_ERROR_CHECK(esp_timer_create(&args, &timer));
    ESP_ERROR_CHECK(esp_timer_start_periodic(timer, 5 * 1000 * 1000));

    // Initial read
    hall_timer_cb(NULL);

    ESP_LOGI(TAG, "Hall sensor initialised on ADC1_CH7, %d-sample avg every 5s",
             HALL_OVERSAMPLE_NUM);
}

int hall_read_raw(void)
{
    return s_hall_cached;
}
