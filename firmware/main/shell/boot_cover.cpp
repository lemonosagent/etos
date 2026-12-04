#include "boot_cover.hpp"
#include "shell_state.hpp"

#include <algorithm>
#include <atomic>
#include <cstring>
#include <memory>

#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_lv_adapter.h"
#include "src/libs/rle/lv_rle.h"
#include "src/misc/cache/instance/lv_image_cache.h"

extern const uint8_t etos_boot_start[] asm("_binary_etos_boot_bin_start");
extern const uint8_t etos_boot_end[] asm("_binary_etos_boot_bin_end");

namespace watch::app {
namespace {

lv_image_dsc_t boot_image{};
lv_obj_t *boot_arc = nullptr;
lv_timer_t *boot_arc_timer = nullptr;
std::atomic_int boot_target_permille{120};
float boot_display_permille = 0.0f;
std::unique_ptr<uint8_t, decltype(&heap_caps_free)> boot_pixels(nullptr, heap_caps_free);

bool decode_boot_image()
{
    struct Compression {
        uint32_t method;
        uint32_t packed_size;
        uint32_t pixel_bytes;
    };
    lv_image_header_t header{};
    Compression compression{};
    constexpr auto payload_offset = sizeof(header) + sizeof(compression);
    const auto total_bytes = static_cast<size_t>(etos_boot_end - etos_boot_start);
    if (total_bytes <= payload_offset) {
        return false;
    }
    std::memcpy(&header, etos_boot_start, sizeof(header));
    std::memcpy(&compression, etos_boot_start + sizeof(header), sizeof(compression));
    if (header.magic != LV_IMAGE_HEADER_MAGIC || header.cf != LV_COLOR_FORMAT_RGB565 ||
            header.w != 466 || header.h != 466 || header.stride != header.w * 2 ||
            compression.method != LV_IMAGE_COMPRESS_RLE ||
            compression.packed_size != total_bytes - payload_offset ||
            compression.pixel_bytes != header.stride * header.h) {
        return false;
    }

    // Decode once in PSRAM. Other application images still use LVGL's incremental decoder.
    boot_pixels.reset(static_cast<uint8_t *>(heap_caps_malloc(compression.pixel_bytes,
        MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT)));
    if (!boot_pixels || lv_rle_decompress(etos_boot_start + payload_offset, compression.packed_size,
            boot_pixels.get(), compression.pixel_bytes, 2) != compression.pixel_bytes) {
        boot_pixels.reset();
        return false;
    }
    header.flags &= ~LV_IMAGE_FLAGS_COMPRESSED;
    boot_image.header = header;
    boot_image.data_size = compression.pixel_bytes;
    boot_image.data = boot_pixels.get();
    return true;
}

} // namespace

lv_obj_t *show_boot_cover(lv_display_t *display)
{
    if (esp_lv_adapter_lock(1000) != ESP_OK) {
        return nullptr;
    }
    auto *cover = pane(lv_display_get_layer_sys(display));
    lv_obj_set_style_bg_color(cover, lv_color_hex(BACKGROUND), LV_PART_MAIN);
    lv_obj_set_style_bg_opa(cover, LV_OPA_COVER, LV_PART_MAIN);
    lv_obj_add_flag(cover, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_t *content;
    if (decode_boot_image()) {
        content = lv_image_create(cover);
        lv_image_set_src(content, &boot_image);
    } else {
        ESP_LOGW(TAG, "ETOS boot graphic unavailable, showing the name");
        content = label(cover, SYSTEM_NAME, &lv_font_montserrat_48, FOREGROUND);
    }
    lv_obj_center(content);

    boot_arc = lv_arc_create(cover);
    lv_obj_remove_style_all(boot_arc);
    lv_obj_remove_flag(boot_arc, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_set_size(boot_arc, 458, 458);
    lv_obj_center(boot_arc);
    lv_arc_set_rotation(boot_arc, 270);
    lv_arc_set_bg_angles(boot_arc, 0, 360);
    lv_arc_set_range(boot_arc, 0, 1000);
    boot_target_permille.store(120, std::memory_order_relaxed);
    boot_display_permille = 20.0f;
    lv_arc_set_value(boot_arc, 20);
    lv_obj_set_style_arc_width(boot_arc, 8, LV_PART_MAIN);
    lv_obj_set_style_arc_color(boot_arc, lv_color_hex(ui::SURFACE_2), LV_PART_MAIN);
    lv_obj_set_style_arc_opa(boot_arc, LV_OPA_70, LV_PART_MAIN);
    lv_obj_set_style_arc_width(boot_arc, 8, LV_PART_INDICATOR);
    lv_obj_set_style_arc_color(boot_arc, lv_color_hex(ui::ACCENT_PRIMARY), LV_PART_INDICATOR);
    lv_obj_set_style_arc_rounded(boot_arc, true, LV_PART_INDICATOR);
    lv_obj_set_style_arc_opa(boot_arc, LV_OPA_COVER, LV_PART_INDICATOR);
    lv_obj_set_style_bg_opa(boot_arc, LV_OPA_TRANSP, LV_PART_KNOB);

    if (auto *refresh = lv_display_get_refr_timer(display)) {
        lv_timer_set_period(refresh, 16);
    }
    boot_arc_timer = lv_timer_create([](lv_timer_t *) {
        if (!boot_arc) return;
        const float target = static_cast<float>(boot_target_permille.load(std::memory_order_relaxed));
        const float ceiling = target >= 1000.0f ? 1000.0f : std::min(960.0f, target + 80.0f);
        if (boot_display_permille < target) {
            const float factor = target >= 1000.0f ? 0.28f : 0.16f;
            boot_display_permille += std::max(1.8f, (target - boot_display_permille) * factor);
            if (boot_display_permille > target) boot_display_permille = target;
        } else if (boot_display_permille < ceiling) {
            boot_display_permille = std::min(ceiling, boot_display_permille + 1.5f);
        }
        const int next = static_cast<int>(boot_display_permille + 0.5f);
        if (lv_arc_get_value(boot_arc) != next) {
            lv_arc_set_value(boot_arc, next);
        }
    }, 16, nullptr);

    shell.scene.store("startup");
    esp_lv_adapter_unlock();
    return cover;
}

void set_boot_progress(int percent)
{
    const int target = std::clamp(percent, 0, 100) * 10;
    int prev = boot_target_permille.load(std::memory_order_relaxed);
    while (target > prev && !boot_target_permille.compare_exchange_weak(prev, target, std::memory_order_relaxed)) {}
}

void hide_boot_cover(lv_obj_t *cover)
{
    if (esp_lv_adapter_lock(-1) == ESP_OK) {
        if (boot_arc_timer) {
            lv_timer_delete(boot_arc_timer);
            boot_arc_timer = nullptr;
        }
        boot_arc = nullptr;
        lv_obj_delete(cover);
        lv_image_cache_drop(&boot_image);
        boot_pixels.reset();
        boot_image = {};
        ui::touch_down.store(false);
        esp_lv_adapter_unlock();
    }
}

} // namespace watch::app
