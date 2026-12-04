#include "graphics_psram.hpp"
#include "watch_ui.hpp"

#include <atomic>
#include <cstdlib>

#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_lv_adapter.h"
#include "esp_timer.h"

#if LV_USE_SNAPSHOT
#include "src/core/lv_obj_draw_private.h"
#include "src/draw/lv_draw_buf_private.h"
#endif

namespace watch::ui {
namespace {
constexpr char tag[] = "GraphicsPSRAM";
constexpr uint32_t psram_caps = MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT;
constexpr size_t cache_headroom = 128 * 1024;
constexpr int64_t cache_cooldown_us = 750'000;
std::atomic<int64_t> cache_resume_at{0};
std::atomic<uint32_t> allocation_failures{0};
std::atomic<uint32_t> recovered_allocations{0};
std::atomic<uint32_t> reclaimed_bytes{0};

bool interaction_active()
{
    return touch_down.load(std::memory_order_relaxed) || any_list_scrolling();
}

uint8_t *allocate(size_t bytes)
{
    return static_cast<uint8_t *>(heap_caps_aligned_alloc(16, bytes, psram_caps));
}
} // namespace

bool can_warm_graphics_cache()
{
    return esp_timer_get_time() >= cache_resume_at.load(std::memory_order_relaxed) &&
           heap_caps_get_free_size(psram_caps) >= cache_headroom;
}

uint8_t *allocate_graphics_psram(size_t bytes, const char *purpose, PsramUse use)
{
    if (use == PsramUse::Cache) {
        const auto free = heap_caps_get_free_size(psram_caps);
        if (esp_timer_get_time() < cache_resume_at.load(std::memory_order_relaxed) ||
            free < cache_headroom || bytes > free - cache_headroom) return nullptr;
    }
    if (auto *pixels = allocate(bytes)) return pixels;

    allocation_failures.fetch_add(1, std::memory_order_relaxed);
    cache_resume_at.store(esp_timer_get_time() + cache_cooldown_us, std::memory_order_relaxed);
    const auto free = heap_caps_get_free_size(psram_caps);
    const auto largest = heap_caps_get_largest_free_block(psram_caps);
    size_t released = 0;
    if (use == PsramUse::Content && !interaction_active() && esp_lv_adapter_is_initialized() &&
        esp_lv_adapter_lock(25) == ESP_OK) {
        // The same recursive lock also permits calls from the LVGL task and shell.
        if (!interaction_active()) released = reclaim_offscreen_scroll_cache();
        esp_lv_adapter_unlock();
    }
    reclaimed_bytes.fetch_add(released, std::memory_order_relaxed);
    if (use == PsramUse::Content) {
        if (auto *pixels = allocate(bytes)) {
            recovered_allocations.fetch_add(1, std::memory_order_relaxed);
            ESP_LOGI(tag, "%s: recovered %zu-byte request, free %zu, largest %zu, reclaimed %zu",
                     purpose, bytes, free, largest, released);
            return pixels;
        }
    }
    ESP_LOGW(tag, "%s: %zu-byte request failed, free %zu, largest %zu, reclaimed %zu",
             purpose, bytes, free, largest, released);
    return nullptr;
}

GraphicsPsramStats graphics_psram_stats()
{
    return {allocation_failures.load(std::memory_order_relaxed),
            recovered_allocations.load(std::memory_order_relaxed),
            reclaimed_bytes.load(std::memory_order_relaxed)};
}

#if LV_USE_SNAPSHOT
lv_draw_buf_t *take_graphics_snapshot(lv_obj_t *object, lv_color_format_t format)
{
    static const auto handlers = [] {
        auto callbacks = *lv_draw_buf_get_handlers();
        callbacks.buf_malloc_cb = [](size_t bytes, lv_color_format_t) -> void * {
            return allocate_graphics_psram(bytes, "UI snapshot", PsramUse::Cache);
        };
        callbacks.buf_free_cb = std::free;
        return callbacks;
    }();
    lv_obj_update_layout(object);
    const int32_t margin = lv_obj_get_ext_draw_size(object);
    const int32_t width = lv_obj_get_width(object) + 2 * margin;
    const int32_t height = lv_obj_get_height(object) + 2 * margin;
    if (width <= 0 || height <= 0) return nullptr;
    auto *pixels = lv_draw_buf_create_ex(&handlers, width, height, format, LV_STRIDE_AUTO);
    if (pixels && lv_snapshot_take_to_draw_buf(object, format, pixels) != LV_RESULT_OK) {
        lv_draw_buf_destroy(pixels);
        return nullptr;
    }
    return pixels;
}
#endif

} // namespace watch::ui
