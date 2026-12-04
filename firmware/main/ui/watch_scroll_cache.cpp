#include "watch_ui.hpp"
#include "app_failure.hpp"

#if LV_USE_SNAPSHOT
#include "esp_heap_caps.h"
#include "graphics_psram.hpp"
#include "src/misc/cache/instance/lv_image_cache.h"

#include <algorithm>
#include <memory>
#include <utility>
#include <vector>

namespace watch::ui {
namespace {

constexpr size_t max_cached_rows = 16;
constexpr lv_obj_flag_t cached_card_flag = LV_OBJ_FLAG_USER_2;
constexpr lv_state_t cached_card_state = LV_STATE_USER_2;

struct CachedCard {
    lv_obj_t *card;
    lv_draw_buf_t *pixels;
    std::vector<lv_obj_t *> hidden_children;
    lv_state_t appearance;
};

std::vector<lv_obj_t *> lists;
std::vector<CachedCard> cards;
lv_obj_t *active_list = nullptr;
lv_obj_t *capturing = nullptr;

auto find_card(const lv_obj_t *card)
{
    return std::find_if(cards.begin(), cards.end(), [card](const CachedCard &entry) {
        return entry.card == card;
    });
}

lv_state_t appearance(const lv_obj_t *card)
{
    return static_cast<lv_state_t>(lv_obj_get_state(card) & (LV_STATE_CHECKED | LV_STATE_USER_1));
}

void discard_card(std::vector<CachedCard>::iterator entry, bool restore)
{
    auto cached = std::move(*entry);
    cards.erase(entry);
    if (restore) {
        lv_obj_remove_state(cached.card, cached_card_state);
        for (auto *child : cached.hidden_children) {
            if (lv_obj_is_valid(child)) {
                lv_obj_remove_flag(child, LV_OBJ_FLAG_HIDDEN);
            }
        }
    }
    lv_image_cache_drop(cached.pixels);
    lv_draw_buf_destroy(cached.pixels);
}

void draw_card(lv_event_t *event)
{
    auto *card = lv_event_get_current_target_obj(event);
    lv_area_t area;
    lv_obj_get_coords(card, &area);
    if (capturing == card) {
        // The settings overlay is opaque. Bake its color into the corners of each card.
        lv_draw_rect_dsc_t background;
        lv_draw_rect_dsc_init(&background);
        background.bg_color = lv_color_hex(BACKGROUND);
        background.bg_opa = LV_OPA_COVER;
        lv_draw_rect(lv_event_get_layer(event), &background, &area);
    } else if (const auto cached = find_card(card); cached != cards.end()) {
        lv_draw_image_dsc_t image;
        lv_draw_image_dsc_init(&image);
        image.src = cached->pixels;
        lv_draw_image(lv_event_get_layer(event), &image, &area);
    }
}

void capture_card(lv_obj_t *card)
{
    const auto area_bytes = static_cast<size_t>(lv_obj_get_width(card)) * lv_obj_get_height(card) * 2;
    constexpr auto external = MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT;
    constexpr size_t snapshot_overhead = 16 * 1024;
    if (heap_caps_get_free_size(external) < app_psram_headroom + area_bytes + snapshot_overhead ||
            heap_caps_get_largest_free_block(external) < area_bytes + snapshot_overhead) return;

    capturing = card;
    std::unique_ptr<lv_draw_buf_t, decltype(&lv_draw_buf_destroy)> pixels(
        take_graphics_snapshot(card, LV_COLOR_FORMAT_RGB565), lv_draw_buf_destroy);
    capturing = nullptr;
    if (!pixels) {
        return;
    }
    if (pixels->header.w != lv_obj_get_width(card) || pixels->header.h != lv_obj_get_height(card)) {
        return;
    }
    const auto saved = watch::try_app_task([&] {
        CachedCard cached{card, pixels.get(), {}, appearance(card)};
        const auto count = lv_obj_get_child_count(card);
        cached.hidden_children.reserve(count);
        for (uint32_t i = 0; i < count; ++i) {
            auto *child = lv_obj_get_child(card, i);
            if (!lv_obj_has_flag(child, LV_OBJ_FLAG_HIDDEN)) cached.hidden_children.push_back(child);
        }
        cards.push_back(std::move(cached));
        return true;
    });
    if (!saved) return;
    pixels.release();
    for (auto *child : cards.back().hidden_children) {
        lv_obj_add_flag(child, LV_OBJ_FLAG_HIDDEN);
    }
    lv_obj_add_state(card, cached_card_state);
}

void warm_scroll_cache(lv_timer_t *)
{
    if (touch_down.load(std::memory_order_relaxed)) return;
    // Do not spend time generating textures while a finger or a fling is moving a list.
    for (auto *input = lv_indev_get_next(nullptr); input; input = lv_indev_get_next(input)) {
        if (lv_indev_get_type(input) == LV_INDEV_TYPE_POINTER && lv_indev_get_state(input) == LV_INDEV_STATE_PRESSED) {
            return;
        }
    }
    const auto visible = std::find_if(lists.rbegin(), lists.rend(), [](lv_obj_t *list) {
        return lv_obj_is_visible(list);
    });
    auto *list = visible != lists.rend() ? *visible : nullptr;
    if (list != active_list) {
        while (!cards.empty()) {
            discard_card(cards.end() - 1, true);
        }
        active_list = list;
    }
    if (!list || is_list_scrolling(list) || any_list_scrolling() || !can_warm_graphics_cache()) {
        return;
    }

    if (lv_obj_has_flag(list, HORIZ_PAGER_FLAG)) {
        const int pages = static_cast<int>(lv_obj_get_child_count(list));
        if (pages <= 0) {
            return;
        }
        const int page_w = lv_obj_get_content_width(list) > 0 ? static_cast<int>(lv_obj_get_content_width(list)) : SCREEN_SIZE;
        const int cur = std::clamp<int>((static_cast<int>(lv_obj_get_scroll_x(list)) + page_w / 2) / page_w, 0, pages - 1);
        for (int step = 0; step < pages; ++step) {
            const int p = (cur + (step % 2 == 0 ? step / 2 : -(step + 1) / 2) + pages) % pages;
            auto *page = lv_obj_get_child(list, p);
            if (!page) continue;
            const uint32_t tile_count = lv_obj_get_child_count(page);
            for (uint32_t t = 0; t < tile_count; ++t) {
                auto *tile = lv_obj_get_child(page, t);
                if (!tile || !lv_obj_has_flag(tile, cached_card_flag) || (appearance(tile) & LV_STATE_USER_1) ||
                        find_card(tile) != cards.end()) {
                    continue;
                }
                if (cards.size() >= max_cached_rows) {
                    return;
                }
                capture_card(tile);
                return;
            }
        }
        return;
    }

    const int count = lv_obj_get_child_count(list);
    const int window = std::min(count, static_cast<int>(max_cached_rows));
    const int visible_row = std::max<int>(0, lv_obj_get_scroll_y(list) / (SETTINGS_CARD_HEIGHT + SETTINGS_CARD_GAP));
    const int first = std::clamp(visible_row - 2, 0, count - window);
    // Cache the rows on screen first, then build ahead in both directions.
    for (int i = 0; i < window; ++i) {
        const int index = first + (visible_row - first + i) % window;
        auto *card = lv_obj_get_child(list, index);
        if (!lv_obj_has_flag(card, cached_card_flag) || appearance(card) & LV_STATE_USER_1 ||
                find_card(card) != cards.end()) {
            continue;
        }
        if (cards.size() == max_cached_rows) {
            const auto outside = std::find_if(cards.begin(), cards.end(), [first, window](const CachedCard &entry) {
                const auto index = lv_obj_get_index(entry.card);
                return index < first || index >= first + window;
            });
            if (outside == cards.end()) {
                return;
            }
            discard_card(outside, true);
        }
        capture_card(card);
        return;
    }
}

} // namespace

void register_list_cache(lv_obj_t *list)
{
    if (!lv_obj_add_event_cb(list, [](lv_event_t *event) {
            auto *list = lv_event_get_current_target_obj(event);
            std::erase(lists, list);
            if (active_list == list) {
                active_list = nullptr;
            }
        }, LV_EVENT_DELETE, nullptr)) {
        return;
    }
    (void)watch::try_app_task([&] {
        lists.push_back(list);
        return true;
    });
}

void register_card_cache(lv_obj_t *card)
{
    lv_obj_add_flag(card, cached_card_flag);
    lv_obj_set_style_bg_opa(card, LV_OPA_TRANSP, cached_card_state);
    lv_obj_set_style_border_opa(card, LV_OPA_TRANSP, cached_card_state);
    lv_obj_add_event_cb(card, draw_card, LV_EVENT_DRAW_MAIN_BEGIN, nullptr);
    lv_obj_add_event_cb(card, [](lv_event_t *event) {
        auto *card = lv_event_get_current_target_obj(event);
        if (const auto cached = find_card(card); cached != cards.end()) {
            discard_card(cached, false);
        }
    }, LV_EVENT_DELETE, nullptr);
    lv_obj_add_event_cb(card, [](lv_event_t *event) {
        auto *card = lv_event_get_current_target_obj(event);
        const auto cached = find_card(card);
        if (cached != cards.end() && cached->appearance != appearance(card)) {
            discard_card(cached, true);
        }
    }, LV_EVENT_STATE_CHANGED, nullptr);
}

void invalidate_card_cache(lv_obj_t *widget)
{
    for (auto *object = widget; object; object = lv_obj_get_parent(object)) {
        if (lv_obj_has_flag(object, cached_card_flag)) {
            if (const auto cached = find_card(object); cached != cards.end()) {
                discard_card(cached, true);
            }
            return;
        }
    }
}

size_t reclaim_offscreen_scroll_cache()
{
    size_t released = 0;
    // Drop cached rows and tiles that are clipped or belong to a hidden page.
    for (size_t i = cards.size(); i > 0; --i) {
        if (i > cards.size()) i = cards.size();
        if (i == 0) break;
        const auto entry = cards.begin() + (i - 1);
        if (lv_obj_is_visible(entry->card)) continue;
        released += entry->pixels->data_size;
        discard_card(entry, true);
    }
    return released;
}

void set_scroll_cache_active(bool active)
{
    static lv_timer_t *timer = nullptr;
    if (active && !timer) {
        timer = lv_timer_create(warm_scroll_cache, 22, nullptr);
    } else if (timer && lv_timer_get_paused(timer) == active) {
        if (active) {
            lv_timer_resume(timer);
        } else {
            lv_timer_pause(timer);
            while (!cards.empty()) {
                discard_card(cards.end() - 1, true);
            }
            active_list = nullptr;
        }
    }
}

} // namespace watch::ui

#else
namespace watch::ui {
void register_list_cache(lv_obj_t *) {}
void register_card_cache(lv_obj_t *) {}
void invalidate_card_cache(lv_obj_t *) {}
void set_scroll_cache_active(bool) {}
size_t reclaim_offscreen_scroll_cache() { return 0; }
} // namespace watch::ui
#endif
