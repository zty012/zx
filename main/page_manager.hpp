#pragma once

#include <cstdint>
#include <lvgl.h>
#include "ui/page.hpp"

/**
 * @brief Simple page stack manager for LVGL.
 *
 * Manages full-screen page layers with push/pop.
 * No animations — instant switching.
 *
 * Usage:
 *   PageManager pm;
 *   pm.push(new MyPage());
 *   pm.pop();
 */
class PageManager
{
public:
  PageManager();
  ~PageManager();

  /**
   * @brief Push a new page onto the stack.
   *        The PageManager takes ownership of the Page object.
   */
  void push(Page *page);

  /**
   * @brief Pop the top page, revealing the previous one.
   *        The popped Page is deleted.
   *        Does nothing if only the root page remains.
   */
  void pop();

  /** @return true if there is a page to go back to. */
  bool can_pop() const;

private:
  static constexpr int MAX_PAGES = 8;
  lv_obj_t *stack_[MAX_PAGES];
  Page *pages_[MAX_PAGES];
  int depth_ = 0;

  void show_page(int idx);
  void hide_page(int idx);
};
