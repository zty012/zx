/*
 * SPDX-FileCopyrightText: 2024 zx
 *
 * SPDX-License-Identifier: CC0-1.0
 *
 * Battery voltage reader — ADC1_CH0 (GPIO1) with voltage divider.
 */

#pragma once

/**
 * @brief Initialise ADC unit for battery voltage measurement.
 */
void battery_init(void);

/**
 * @brief Read battery voltage in millivolts.
 * @return Battery voltage (mV), or 0 if not initialised.
 */
int battery_read_mv(void);

/**
 * @brief Estimate battery capacity percentage from voltage.
 * @return 0–100 (percent), or 0 on error.
 */
int battery_read_pct(void);
