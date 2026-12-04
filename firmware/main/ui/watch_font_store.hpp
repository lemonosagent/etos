#pragma once

#include "lvgl.h"

namespace watch::fonts {

/**
 * Loads the external LittleFS Chinese fonts (/littlefs/system/fonts/watch_zh_{20,28}.wfnt).
 * Safe to call after LittleFS is mounted; falls back gracefully to the tiny built-in font if missing.
 */
void init();

const lv_font_t *zh_20();
const lv_font_t *zh_28();

} // namespace watch::fonts
