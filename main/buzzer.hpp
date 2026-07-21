/*
 * SPDX-FileCopyrightText: 2024 zx
 *
 * SPDX-License-Identifier: CC0-1.0
 *
 * Buzzer driver — PWM via LEDC.
 */

#pragma once

#include <cstdint>

#ifdef __cplusplus
extern "C" {
#endif

/**
 * @brief Initialise buzzer PWM (LEDC).
 */
void buzzer_init(void);

/**
 * @brief Turn buzzer on/off.
 * @param on  true = enable PWM, false = disable
 */
void buzzer_set(bool on);

#ifdef __cplusplus
}
#endif
