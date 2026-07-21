/*
 * SPDX-FileCopyrightText: 2024 zx
 *
 * SPDX-License-Identifier: CC0-1.0
 *
 * Hall sensor driver — JSM601 linear hall effect sensor on ADC1_CH7 (GPIO8).
 */

#pragma once

/**
 * @brief Initialise ADC unit for hall sensor.
 */
void hall_init(void);

/**
 * @brief Read hall sensor raw ADC value (12-bit, 0-4095).
 * @return raw ADC reading, or 0 if not initialised.
 */
int hall_read_raw(void);
