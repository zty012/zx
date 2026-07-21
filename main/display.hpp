/*
 * SPDX-FileCopyrightText: 2024 zx
 *
 * SPDX-License-Identifier: CC0-1.0
 *
 * LVGL display & touch integration layer.
 * Initialises LGFX ST7796 panel, LVGL buffers, flush/touch callbacks,
 * and tick/handler timers.
 */

#pragma once

#include <cstdint>
#include <lvgl.h>

// LVGL display handle (created in display_init)
extern lv_display_t* display;

/**
 * @brief Initialise LGFX panel + LVGL (display, buffers, touch input).
 */
void display_init(void);

/**
 * @brief Start a dedicated FreeRTOS task on CPU1 to handle LVGL processing
 *        (lv_timer_handler + ui_update). Call this once after ui_create().
 */
void display_start_lvgl_task(void);

/** @brief Current backlight brightness (1–255). */
uint8_t display_get_brightness(void);

/**
 * @brief Set backlight brightness (clamped to 1–255).
 * @param persist If true, also write the value to NVS.
 */
void display_set_brightness(uint8_t level, bool persist = true);

// ---------- LVGL callbacks (public so esp_timer can reach them) ----------

void my_disp_flush(lv_display_t* disp, const lv_area_t* area, uint8_t* px_map);
void my_touchpad_read(lv_indev_t* indev, lv_indev_data_t* data);

// ---------- esp_timer callbacks ----------

void lvgl_tick_cb(void* arg);

// ---------- Touch state accessors (for hw_monitor) ----------

uint16_t display_touch_x(void);
uint16_t display_touch_y(void);
bool display_touch_pressed(void);
