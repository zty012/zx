#pragma once

#include "lvgl.h"

extern lv_obj_t* ime;
extern lv_obj_t* kb;

/**
 * @brief Initialize the UI: create the root page and start the page stack.
 */
void ui_create(void);

/**
 * @brief Periodic update (clock refresh, etc.). Called from a timer.
 */
void ui_update(void);
