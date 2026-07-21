/*
 * SPDX-FileCopyrightText: 2024 zx
 *
 * SPDX-License-Identifier: CC0-1.0
 *
 * LVGL display & touch implementation.
 */

#include "display.hpp"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "lgfx.hpp"
#include "nvs.h"
#include "nvs_flash.h"
#include "sdkconfig.h"
#include "ui.hpp"

static const char* TAG = "display";

static constexpr const char* NVS_NS = "display";
static constexpr const char* NVS_KEY_BRIGHTNESS = "brightness";
static constexpr uint8_t BRIGHTNESS_MIN = 1;
static constexpr uint8_t BRIGHTNESS_DEFAULT = 128;

lv_display_t* display = nullptr;

static uint8_t s_brightness = BRIGHTNESS_DEFAULT;

static uint8_t clamp_brightness(uint8_t level) {
  return level < BRIGHTNESS_MIN ? BRIGHTNESS_MIN : level;
}

static void ensure_nvs_flash(void) {
  esp_err_t ret = nvs_flash_init();
  if (ret == ESP_ERR_NVS_NO_FREE_PAGES || ret == ESP_ERR_NVS_NEW_VERSION_FOUND) {
    ESP_ERROR_CHECK(nvs_flash_erase());
    ret = nvs_flash_init();
  }
  if (ret != ESP_OK && ret != ESP_ERR_INVALID_STATE)
    ESP_LOGE(TAG, "nvs_flash_init failed: %s", esp_err_to_name(ret));
}

static uint8_t load_brightness_nvs(void) {
  ensure_nvs_flash();
  nvs_handle_t handle;
  if (nvs_open(NVS_NS, NVS_READONLY, &handle) != ESP_OK)
    return BRIGHTNESS_DEFAULT;
  uint8_t value = BRIGHTNESS_DEFAULT;
  if (nvs_get_u8(handle, NVS_KEY_BRIGHTNESS, &value) != ESP_OK)
    value = BRIGHTNESS_DEFAULT;
  nvs_close(handle);
  return clamp_brightness(value);
}

static TaskHandle_t s_lvgl_task = nullptr;
static TaskHandle_t s_nvs_task = nullptr;
static uint8_t s_nvs_pending = BRIGHTNESS_DEFAULT;

// NVS write disables flash cache; LVGL must not touch PSRAM during that window.
static void brightness_nvs_task(void* arg) {
  (void)arg;
  for (;;) {
    ulTaskNotifyTake(pdTRUE, portMAX_DELAY);
    const uint8_t level = s_nvs_pending;
    if (s_lvgl_task)
      vTaskSuspend(s_lvgl_task);
    ensure_nvs_flash();
    nvs_handle_t handle;
    if (nvs_open(NVS_NS, NVS_READWRITE, &handle) == ESP_OK) {
      if (nvs_set_u8(handle, NVS_KEY_BRIGHTNESS, level) == ESP_OK)
        nvs_commit(handle);
      nvs_close(handle);
    } else {
      ESP_LOGE(TAG, "Failed to open NVS for brightness");
    }
    if (s_lvgl_task)
      vTaskResume(s_lvgl_task);
  }
}

static void save_brightness_nvs(uint8_t level) {
  s_nvs_pending = level;
  if (!s_nvs_task) {
    const BaseType_t created =
      xTaskCreatePinnedToCore(brightness_nvs_task, "bright_nvs", 3072, nullptr, 3, &s_nvs_task, 0);
    if (created != pdPASS) {
      s_nvs_task = nullptr;
      ESP_LOGE(TAG, "Unable to create brightness NVS task");
      return;
    }
  }
  xTaskNotifyGive(s_nvs_task);
}

uint8_t display_get_brightness(void) { return s_brightness; }

void display_set_brightness(uint8_t level, bool persist) {
  s_brightness = clamp_brightness(level);
  tft.setBrightness(s_brightness);
  if (persist)
    save_brightness_nvs(s_brightness);
}

// ---------- Touch state (updated by my_touchpad_read) ----------

static uint16_t s_touch_x = 0;
static uint16_t s_touch_y = 0;
static bool s_touch_pr = false;

uint16_t display_touch_x(void) { return s_touch_x; }
uint16_t display_touch_y(void) { return s_touch_y; }
bool display_touch_pressed(void) { return s_touch_pr; }

// ====================== LVGL callbacks ======================

void my_disp_flush(lv_display_t* disp, const lv_area_t* area, uint8_t* px_map) {
  uint32_t w = lv_area_get_width(area);
  uint32_t h = lv_area_get_height(area);

  tft.setAddrWindow(area->x1, area->y1, w, h);
  tft.pushPixelsDMA((const uint16_t*)px_map, w * h, true);
  tft.waitDMA();

  lv_display_flush_ready(disp);
}

void my_touchpad_read(lv_indev_t* indev, lv_indev_data_t* data) {
  (void)indev;
  uint16_t tx, ty;
  if (tft.getTouch(&tx, &ty)) {
    s_touch_x = tx;
    s_touch_y = ty;
    s_touch_pr = true;
    data->state = LV_INDEV_STATE_PR;
    data->point.x = tx;
    data->point.y = ty;
  } else {
    s_touch_pr = false;
    data->state = LV_INDEV_STATE_REL;
  }
}

// ====================== esp_timer callbacks ======================

void lvgl_tick_cb(void* arg) {
  (void)arg;
  lv_tick_inc(1);
}

// ====================== CPU1 LVGL task ======================

static void lvgl_task(void* arg) {
  (void)arg;
  uint32_t frame = 0;
  while (1) {
    lv_timer_handler();

    // Refresh clock UI every ~500 ms (50 frames × 10 ms)
    if (frame++ % 50 == 0) {
      ui_update();
    }

    vTaskDelay(pdMS_TO_TICKS(10));
  }
}

void display_start_lvgl_task(void) {
  // Allocate task stack from PSRAM (8 MB available)
  static StackType_t* stack = (StackType_t*)heap_caps_malloc(8192 * sizeof(StackType_t), MALLOC_CAP_SPIRAM);
  static StaticTask_t task_buf;

  s_lvgl_task = xTaskCreateStaticPinnedToCore(lvgl_task, "lvgl_task", 8192, NULL, 5, stack, &task_buf, 1);
  ESP_LOGI(TAG, "LVGL task pinned to CPU1 (stack in PSRAM)");
}

// ====================== Initialisation ======================

void display_init(void) {
  // ---- Display ----
  tft.init();
  tft.setRotation(3);
  tft.initDMA();
  s_brightness = load_brightness_nvs();
  tft.setBrightness(s_brightness);
  ESP_LOGI(TAG, "Brightness: %u", s_brightness);

  // ---- LVGL ----
  lv_init();

  display = lv_display_create(480, 320);
  lv_display_set_flush_cb(display, my_disp_flush);

  // Two PSRAM drawing buffers with PARTIAL render mode.
  // Each buffer = 480 * 80 * 2 = 76,800 bytes (75 KB)
  size_t buf_size = 480 * 80 * sizeof(lv_color_t);
  uint8_t* buf1 = (uint8_t*)heap_caps_malloc(buf_size, MALLOC_CAP_SPIRAM);
  uint8_t* buf2 = (uint8_t*)heap_caps_malloc(buf_size, MALLOC_CAP_SPIRAM);

  if (buf1 && buf2) {
    lv_display_set_buffers(display, buf1, buf2, buf_size, LV_DISPLAY_RENDER_MODE_PARTIAL);
    ESP_LOGI(TAG, "PARTIAL mode: PSRAM draw buffers (%zu KB each)", buf_size / 1024);
  } else {
    free(buf1);
    free(buf2);
    ESP_LOGE(TAG, "Failed to allocate PSRAM draw buffers");
  }

  lv_indev_t* indev = lv_indev_create();
  lv_indev_set_type(indev, LV_INDEV_TYPE_POINTER);
  lv_indev_set_display(indev, display);
  lv_indev_set_read_cb(indev, my_touchpad_read);

  ESP_LOGI(TAG, "Display & LVGL initialised");
}
