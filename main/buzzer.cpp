/*
 * SPDX-FileCopyrightText: 2024 zx
 *
 * SPDX-License-Identifier: CC0-1.0
 *
 * Buzzer driver — PWM via LEDC.
 *
 * GPIO configured via Kconfig symbol CONFIG_ZX_BUZZ_GPIO.
 */

#include "buzzer.hpp"
#include "sdkconfig.h"
#include "driver/ledc.h"

static const ledc_channel_t BUZZ_CHAN = LEDC_CHANNEL_0;
static const ledc_timer_t  BUZZ_TIMER = LEDC_TIMER_0;

void buzzer_init(void)
{
    ledc_timer_config_t timer_cfg = {};
    timer_cfg.speed_mode     = LEDC_LOW_SPEED_MODE;
    timer_cfg.duty_resolution = LEDC_TIMER_13_BIT;
    timer_cfg.timer_num      = BUZZ_TIMER;
    timer_cfg.freq_hz        = 3000;
    timer_cfg.clk_cfg        = LEDC_AUTO_CLK;
    ledc_timer_config(&timer_cfg);

    ledc_channel_config_t chan_cfg = {};
    chan_cfg.gpio_num   = CONFIG_ZX_BUZZ_GPIO;
    chan_cfg.speed_mode = LEDC_LOW_SPEED_MODE;
    chan_cfg.channel    = BUZZ_CHAN;
    chan_cfg.timer_sel  = BUZZ_TIMER;
    chan_cfg.duty       = 0;
    chan_cfg.hpoint     = 0;
    ledc_channel_config(&chan_cfg);
}

void buzzer_set(bool on)
{
    if (on)
    {
        ledc_set_duty(LEDC_LOW_SPEED_MODE, BUZZ_CHAN, 4096);
        ledc_update_duty(LEDC_LOW_SPEED_MODE, BUZZ_CHAN);
    }
    else
    {
        ledc_set_duty(LEDC_LOW_SPEED_MODE, BUZZ_CHAN, 0);
        ledc_update_duty(LEDC_LOW_SPEED_MODE, BUZZ_CHAN);
    }
}
