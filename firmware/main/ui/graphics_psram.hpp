#pragma once

#include <cstddef>
#include <cstdint>

#include "lvgl.h"

namespace watch::ui {

enum class PsramUse { Content, Cache };

// Call from a task, outside LVGL draw callbacks. Free the result with std::free.
uint8_t *allocate_graphics_psram(size_t bytes, const char *purpose, PsramUse use = PsramUse::Content);
bool can_warm_graphics_cache();

struct GraphicsPsramStats {
    uint32_t allocation_failures;
    uint32_t recovered_allocations;
    uint32_t reclaimed_bytes;
};

GraphicsPsramStats graphics_psram_stats();

#if LV_USE_SNAPSHOT
lv_draw_buf_t *take_graphics_snapshot(lv_obj_t *object, lv_color_format_t format);
#endif

} // namespace watch::ui
