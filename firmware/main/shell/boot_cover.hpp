#pragma once

#include "lvgl.h"

namespace watch::app {
lv_obj_t *show_boot_cover(lv_display_t *display);
void set_boot_progress(int percent);
void hide_boot_cover(lv_obj_t *cover);
}
