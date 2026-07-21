#include "page_manager.hpp"
#include <cassert>

PageManager::PageManager()
{
  for (int i = 0; i < MAX_PAGES; i++)
  {
    stack_[i] = nullptr;
    pages_[i] = nullptr;
  }
}

PageManager::~PageManager()
{
  for (int i = 0; i < depth_; i++)
  {
    delete pages_[i];
  }
}

void PageManager::push(Page *page)
{
  if (depth_ >= MAX_PAGES)
  {
    delete page;
    return;
  }

  lv_obj_t *scr = lv_scr_act();

  // Create container that covers the whole screen
  lv_obj_t *cont = lv_obj_create(scr);
  lv_obj_set_size(cont, lv_pct(100), lv_pct(100));
  lv_obj_set_pos(cont, 0, 0);
  lv_obj_set_style_bg_opa(cont, LV_OPA_COVER, 0);
  lv_obj_set_style_border_width(cont, 0, 0);
  lv_obj_set_style_pad_all(cont, 0, 0);
  lv_obj_clear_flag(cont, LV_OBJ_FLAG_SCROLLABLE);

  if (depth_ > 0)
  {
    hide_page(depth_ - 1);
  }

  page->create(cont);

  stack_[depth_] = cont;
  pages_[depth_] = page;
  depth_++;
}

void PageManager::pop()
{
  if (depth_ <= 1)
    return;

  // Delete top page and its container
  depth_--;
  delete pages_[depth_];
  pages_[depth_] = nullptr;
  lv_obj_delete(stack_[depth_]);
  stack_[depth_] = nullptr;

  // Show the page below
  show_page(depth_ - 1);
}

bool PageManager::can_pop() const
{
  return depth_ > 1;
}

void PageManager::show_page(int idx)
{
  lv_obj_remove_flag(stack_[idx], LV_OBJ_FLAG_HIDDEN);
}

void PageManager::hide_page(int idx)
{
  lv_obj_add_flag(stack_[idx], LV_OBJ_FLAG_HIDDEN);
}