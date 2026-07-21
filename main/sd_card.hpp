/*
 * SPDX-FileCopyrightText: 2024 zx
 *
 * SPDX-License-Identifier: CC0-1.0
 *
 * SD card driver — SPI mode on SPI3_HOST.
 */

#pragma once

#include <cstdint>

/**
 * @brief Initialise SD card via SPI and mount FATFS.
 *
 * Checks card-detect pin first, then sets up SPI bus, mounts,
 * and stores capacity info for later retrieval.
 */
void sd_card_init(void);

/** @brief Whether the SD card was mounted successfully. */
bool sd_card_mounted(void);

/** @brief Human-readable SD card status / capacity string. */
const char *sd_card_info(void);
