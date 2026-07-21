/*
 * SPDX-FileCopyrightText: 2024 zx
 *
 * SPDX-License-Identifier: CC0-1.0
 *
 * Shared ADC1 oneshot unit — hall sensor (CH7) and battery (CH0)
 * share the same ADC1 unit to avoid "adc1 is already in use".
 */

#pragma once

#include "esp_adc/adc_oneshot.h"

/**
 * @brief Get the shared ADC1 oneshot handle.
 * Creates the unit on first call, returns existing handle afterwards.
 */
adc_oneshot_unit_handle_t adc_shared_get_handle(void);

/**
 * @brief Initialise (if not already) the shared ADC1 unit.
 * Safe to call multiple times.
 */
void adc_shared_init(void);
