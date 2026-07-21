#pragma once

#include <lvgl.h>

/**
 * @brief Abstract base class for a full-screen page.
 *
 * Each page is a class that creates its own LVGL content
 * inside a container obtained from the PageManager.
 */
class Page
{
public:
  virtual ~Page() = default;

  /**
   * @brief Create the page content inside the given parent container.
   * @param parent  The lv_obj_t container that covers the full screen.
   */
  virtual void create(lv_obj_t *parent) = 0;
};