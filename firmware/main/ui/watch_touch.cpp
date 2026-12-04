#include "watch_touch.hpp"
#include "watch_ui.hpp"

#include <algorithm>
#include <array>
#include <atomic>
#include <cmath>
#include <optional>
#include <vector>

#include "esp_timer.h"
#include "src/core/lv_obj_scroll_private.h"

namespace watch::ui {
std::atomic_bool touch_down{false};
namespace {

struct AxisDrag {
    int finger_at_anchor;
    int scroll_at_anchor;
    int limit;
    uint32_t last_move_at;
    int last_position;
    int velocity = 0;

    int position(int finger_coord, uint32_t now, int minimum = 0)
    {
        const int desired = scroll_at_anchor + finger_at_anchor - finger_coord;
        const int bounded = std::clamp(desired, minimum, limit);
        if (desired != bounded) {
            // A reversal at either end starts moving immediately.
            finger_at_anchor = finger_coord;
            scroll_at_anchor = bounded;
        }
        const int delta = bounded - last_position;
        const auto elapsed = now - last_move_at;
        // Repeated samples and one-pixel noise should not change the release velocity.
        if (std::abs(delta) >= 2 && elapsed != 0) {
            const int instantaneous = delta * 1000 / static_cast<int>(elapsed);
            if (velocity == 0 || (delta > 0) != (velocity > 0)) {
                velocity = instantaneous;
            } else {
                constexpr uint32_t filter_ms = 28;
                const int weight = static_cast<int>(std::min(elapsed, filter_ms));
                velocity += (instantaneous - velocity) * weight / static_cast<int>(filter_ms);
            }
            last_move_at = now;
            last_position = bounded;
        }
        return bounded;
    }

    int release_speed(uint32_t release_time) const
    {
        constexpr uint32_t release_grace_ms = 36;
        constexpr uint32_t pause_ms = 68;
        constexpr int minimum_speed = 120;
        constexpr int maximum_speed = 2250;
        const auto idle = release_time - last_move_at;
        if (idle >= pause_ms) {
            return 0;
        }
        const int remaining = static_cast<int>(pause_ms - std::max(idle, release_grace_ms));
        const int speed = std::clamp(velocity, -maximum_speed, maximum_speed) * remaining /
                          static_cast<int>(pause_ms - release_grace_ms);
        return std::abs(speed) >= minimum_speed ? speed : 0;
    }
};

struct PointerFilter {
    lv_indev_t *input;
    lv_indev_read_cb_t read;
    TouchContact contact{};

    lv_obj_t *list = nullptr;
    lv_obj_t *list_press_target = nullptr;
    std::optional<AxisDrag> list_drag{};
    std::optional<int> pending_scroll_y{};
    std::optional<uint32_t> last_list_drag_ms{};
    bool list_tap_blocked = false;

    lv_obj_t *pager = nullptr;
    lv_obj_t *pager_press_target = nullptr;
    std::optional<AxisDrag> pager_drag{};
    std::optional<int> pending_scroll_x{};
    std::optional<uint32_t> last_pager_drag_ms{};
    int pager_start_scroll_x = 0;
    int pager_min_scroll_x = 0;
    bool pager_tap_blocked = false;
    bool pager_vertical_locked = false;

    std::optional<uint32_t> last_gesture_ms{};
    uint32_t last_read_at = 0;
};

std::vector<PointerFilter> pointers;
std::atomic<int> active_flings{0};
std::atomic<bool> active_drag{false};
std::atomic<int64_t> tap_suppress_until_us{0};
std::atomic<int> current_app_pager_page{0};
constexpr uint32_t list_settle_ms = 180;
constexpr uint32_t pager_settle_ms = 220;
constexpr uint32_t gesture_settle_ms = 190;
constexpr uint8_t default_scroll_start_px = 9;
constexpr uint32_t normal_touch_poll_ms = 12;
constexpr uint32_t drag_touch_poll_ms = 8;

void set_touch_poll_period(lv_indev_t *input, uint32_t period)
{
    if (auto *timer = lv_indev_get_read_timer(input)) {
        lv_timer_set_period(timer, period);
    }
}

auto find_pointer(const lv_indev_t *input)
{
    return std::find_if(pointers.begin(), pointers.end(), [input](const PointerFilter &pointer) {
        return pointer.input == input;
    });
}

bool is_card_list(const lv_obj_t *object)
{
    return object && lv_obj_has_flag(object, CARD_LIST_FLAG);
}

lv_obj_t *card_list_ancestor(lv_obj_t *object)
{
    for (; object; object = lv_obj_get_parent(object)) {
        if (is_card_list(object)) {
            return object;
        }
    }
    return nullptr;
}

bool is_horiz_pager(const lv_obj_t *object)
{
    return object && lv_obj_has_flag(object, HORIZ_PAGER_FLAG) &&
           (lv_obj_get_scroll_dir(const_cast<lv_obj_t *>(object)) & LV_DIR_HOR) != 0;
}

lv_obj_t *pager_ancestor(lv_obj_t *object)
{
    for (; object; object = lv_obj_get_parent(object)) {
        if (is_horiz_pager(object)) {
            return object;
        }
    }
    return nullptr;
}

bool list_is_settling(const lv_display_t *display, uint32_t now)
{
    return std::any_of(pointers.begin(), pointers.end(), [display, now](const PointerFilter &pointer) {
        return lv_indev_get_display(pointer.input) == display &&
               ((pointer.list_drag && pointer.contact.is_down()) ||
                (pointer.last_list_drag_ms && now - *pointer.last_list_drag_ms < list_settle_ms));
    });
}

bool pager_is_settling(const lv_display_t *display, uint32_t now)
{
    return std::any_of(pointers.begin(), pointers.end(), [display, now](const PointerFilter &pointer) {
        return lv_indev_get_display(pointer.input) == display &&
               ((pointer.pager_drag && pointer.contact.is_down()) ||
                (pointer.last_pager_drag_ms && now - *pointer.last_pager_drag_ms < pager_settle_ms));
    });
}

bool gesture_is_settling(const lv_display_t *display, uint32_t now)
{
    if (esp_timer_get_time() < tap_suppress_until_us.load(std::memory_order_relaxed)) {
        return true;
    }
    return std::any_of(pointers.begin(), pointers.end(), [display, now](const PointerFilter &pointer) {
        return lv_indev_get_display(pointer.input) == display &&
               pointer.last_gesture_ms && now - *pointer.last_gesture_ms < gesture_settle_ms;
    });
}

void clear_pressed_visual(lv_obj_t *target)
{
    if (target && lv_obj_is_valid(target)) {
        lv_obj_remove_state(target, LV_STATE_PRESSED);
    }
}

void move_list_during_fling(void *object, int32_t y)
{
    auto *list = static_cast<lv_obj_t *>(object);
    if (lv_obj_is_visible(list)) {
        lv_obj_scroll_to_y(list, y, LV_ANIM_OFF);
    } else {
        lv_anim_delete(list, move_list_during_fling);
    }
}

// Drag and snap positions are bounded once per stroke. Report motion here;
// the final page and indicator are committed once when the snap finishes.
void move_pager_to(lv_obj_t *pager, int x)
{
    lv_obj_scroll_by_raw(pager, lv_obj_get_scroll_x(pager) - x, 0);
}

void move_pager_during_snap(void *object, int32_t x)
{
    auto *pager = static_cast<lv_obj_t *>(object);
    if (lv_obj_is_visible(pager)) {
        move_pager_to(pager, x);
    } else {
        lv_anim_delete(pager, move_pager_during_snap);
    }
}

void apply_list_scroll(PointerFilter &pointer)
{
    if (pointer.pending_scroll_y) {
        const int y = *pointer.pending_scroll_y;
        pointer.pending_scroll_y.reset();
        if (pointer.list && lv_obj_is_visible(pointer.list)) {
            lv_obj_scroll_to_y(pointer.list, y, LV_ANIM_OFF);
        }
    }
}

void apply_pager_scroll(PointerFilter &pointer)
{
    if (pointer.pending_scroll_x) {
        const int x = *pointer.pending_scroll_x;
        pointer.pending_scroll_x.reset();
        if (pointer.pager && lv_obj_is_visible(pointer.pager)) {
            move_pager_to(pointer.pager, x);
        }
    }
}

void recompute_active_drag()
{
    active_drag.store(std::any_of(pointers.begin(), pointers.end(), [](const PointerFilter &p) {
        return (p.list && (p.pending_scroll_y || (p.list_drag && p.contact.is_down()))) ||
               (p.pager && (p.pending_scroll_x || (p.pager_drag && p.contact.is_down())));
    }), std::memory_order_relaxed);
}

// Starts an animation and only counts it as an active fling if LVGL actually accepted it,
// so a failed allocation can never leave any_list_scrolling() stuck at true.
bool start_counted_anim(lv_anim_t &animation)
{
    active_flings.fetch_add(1, std::memory_order_relaxed);
    if (lv_anim_start(&animation)) return true;
    active_flings.fetch_sub(1, std::memory_order_relaxed);
    return false;
}

void start_list_fling(PointerFilter &pointer)
{
    if (!pointer.list_drag) {
        pointer.pending_scroll_y.reset();
        return;
    }
    const auto drag = *pointer.list_drag;
    pointer.list_drag.reset();
    if (!pointer.list || !lv_obj_is_visible(pointer.list)) {
        pointer.pending_scroll_y.reset();
        return;
    }
    apply_list_scroll(pointer);
    const int speed = drag.release_speed(pointer.contact.released_at());
    if (speed == 0) {
        return;
    }
    const int start = lv_obj_get_scroll_y(pointer.list);
    const int direction = speed > 0 ? 1 : -1;
    const int available = direction > 0 ? drag.limit - start : start;
    const int velocity = std::abs(speed);
    // Slow drags settle firmly. Faster flicks keep their momentum for longer.
    const int speed_range = std::clamp(velocity, 350, 1450) - 350;
    const int deceleration = 8200 - speed_range * (8200 - 3400) / (1450 - 350);
    const int distance = std::min(available, velocity * velocity / (2 * deceleration));
    if (distance <= 0) {
        return;
    }

    const auto end_speed = std::sqrt(static_cast<float>(velocity * velocity - 2 * deceleration * distance));
    const auto duration = static_cast<uint32_t>(1000.0f * (velocity - end_speed) / deceleration);
    lv_anim_t animation;
    lv_anim_init(&animation);
    lv_anim_set_var(&animation, pointer.list);
    lv_anim_set_exec_cb(&animation, move_list_during_fling);
    lv_anim_set_path_cb(&animation, lv_anim_path_ease_out);
    lv_anim_set_values(&animation, start, start + direction * distance);
    lv_anim_set_duration(&animation, std::max(duration, uint32_t{16}));
    lv_anim_set_completed_cb(&animation, [](lv_anim_t *animation) {
        const auto *display = lv_obj_get_display(static_cast<lv_obj_t *>(animation->var));
        const auto now = lv_tick_get();
        for (auto &pointer : pointers) {
            if (lv_indev_get_display(pointer.input) == display) {
                pointer.last_list_drag_ms = now;
            }
        }
    });
    lv_anim_set_deleted_cb(&animation, [](lv_anim_t *) {
        active_flings.fetch_sub(1, std::memory_order_relaxed);
    });
    start_counted_anim(animation);
}

void animate_pager_to(lv_obj_t *pager, int current_x, int target_x, int page_w)
{
    const int dist = std::abs(target_x - current_x);
    if (!lv_obj_is_visible(pager)) {
        lv_anim_delete(pager, move_pager_during_snap);
        lv_obj_scroll_to_x(pager, target_x, LV_ANIM_OFF);
        return;
    }
    if (dist == 0) {
        lv_obj_send_event(pager, LV_EVENT_SCROLL_END, nullptr);
        return;
    }
    lv_anim_delete(pager, move_pager_during_snap);
    const uint32_t duration = static_cast<uint32_t>(std::clamp(90 + dist * 90 / std::max(1, page_w), 95, 175));
    lv_anim_t animation;
    lv_anim_init(&animation);
    lv_anim_set_var(&animation, pager);
    lv_anim_set_exec_cb(&animation, move_pager_during_snap);
    lv_anim_set_path_cb(&animation, lv_anim_path_ease_out);
    lv_anim_set_values(&animation, current_x, target_x);
    lv_anim_set_duration(&animation, duration);
    lv_anim_set_completed_cb(&animation, [](lv_anim_t *animation) {
        auto *obj = static_cast<lv_obj_t *>(animation->var);
        const auto *display = lv_obj_get_display(obj);
        const auto now = lv_tick_get();
        for (auto &pointer : pointers) {
            if (lv_indev_get_display(pointer.input) == display) {
                pointer.last_pager_drag_ms = now;
            }
        }
        if (lv_obj_is_visible(obj)) {
            lv_obj_send_event(obj, LV_EVENT_SCROLL_END, nullptr);
        }
    });
    lv_anim_set_deleted_cb(&animation, [](lv_anim_t *) {
        active_flings.fetch_sub(1, std::memory_order_relaxed);
    });
    if (!start_counted_anim(animation)) lv_obj_scroll_to_x(pager, target_x, LV_ANIM_OFF);
}

void start_pager_snap(PointerFilter &pointer)
{
    auto *pager = pointer.pager;
    if (!pager || !pointer.pager_drag) {
        pointer.pager_drag.reset();
        pointer.pending_scroll_x.reset();
        return;
    }
    if (!lv_obj_is_visible(pager)) {
        // Pager hid mid-drag (sleep, power menu, app launch): settle on the nearest page and
        // clear drag state so input and periodic shell updates never stay blocked.
        const int page_w = lv_obj_get_content_width(pager) > 0 ? lv_obj_get_content_width(pager) : SCREEN_SIZE;
        const int x = lv_obj_get_scroll_x(pager);
        const int target = std::clamp(((x + page_w / 2) / page_w) * page_w, 0, pointer.pager_drag->limit);
        pointer.pager_drag.reset();
        pointer.pending_scroll_x.reset();
        lv_anim_delete(pager, move_pager_during_snap);
        lv_obj_scroll_to_x(pager, target, LV_ANIM_OFF);
        return;
    }
    apply_pager_scroll(pointer);
    const auto &drag = *pointer.pager_drag;
    const int page_w = lv_obj_get_content_width(pager) > 0 ? lv_obj_get_content_width(pager) : SCREEN_SIZE;
    const int last_page = std::max(0, (drag.limit + page_w / 2) / page_w);
    const int current_x = lv_obj_get_scroll_x(pager);
    const int start_page = std::clamp((pointer.pager_start_scroll_x + page_w / 2) / page_w, 0, last_page);
    const int speed = drag.release_speed(pointer.contact.released_at());
    const int drag_delta = current_x - pointer.pager_start_scroll_x;
    const uint32_t stroke_ms = std::max<uint32_t>(1, pointer.contact.released_at() - pointer.contact.start().time_ms);
    const int avg_speed = static_cast<int>(static_cast<int64_t>(drag_delta) * 1000 / stroke_ms);
    constexpr int distance_threshold = 22; // ~1.7 mm on 1.75" dial — effortless short swipe
    constexpr int flick_min_dx = 12;

    int target_page = start_page;
    const int half_page = page_w / 2;
    if (drag_delta >= half_page ||
        (drag_delta >= flick_min_dx &&
         (speed >= 55 || (drag_delta >= distance_threshold && speed > -120) || (avg_speed >= 65 && speed >= 0)))) {
        target_page = std::min(start_page + 1, last_page);
    } else if (drag_delta <= -half_page ||
               (drag_delta <= -flick_min_dx &&
                (speed <= -55 || (drag_delta <= -distance_threshold && speed < 120) || (avg_speed <= -65 && speed <= 0)))) {
        target_page = std::max(start_page - 1, 0);
    }

    const int target_x = std::clamp(target_page * page_w, 0, last_page * page_w);
    pointer.last_pager_drag_ms = lv_tick_get();
    pointer.pager_drag.reset();
    pointer.pending_scroll_x.reset();
    animate_pager_to(pager, current_x, target_x, page_w);
}

void settle_pager_if_misaligned(lv_obj_t *pager)
{
    if (!pager || !lv_obj_is_valid(pager)) return;
    const int page_w = lv_obj_get_content_width(pager) > 0 ? lv_obj_get_content_width(pager) : SCREEN_SIZE;
    const int current_x = lv_obj_get_scroll_x(pager);
    if (current_x % page_w == 0) return;
    lv_obj_update_layout(pager);
    const int limit = std::max<int>(0, current_x + static_cast<int>(lv_obj_get_scroll_right(pager)));
    const int last_page = std::max(0, (limit + page_w / 2) / page_w);
    const int nearest_page = std::clamp((current_x + page_w / 2) / page_w, 0, last_page);
    animate_pager_to(pager, current_x, nearest_page * page_w, page_w);
}

void read_list_drag(PointerFilter &pointer, ListMotion previous_motion, int finger_y, uint32_t now)
{
    auto *list = pointer.list;
    (void)previous_motion;
    if (!pointer.list_drag) {
        lv_anim_delete(list, move_list_during_fling);
        lv_obj_update_layout(list);
        const int offset = lv_obj_get_scroll_y(list);
        const int bottom = lv_obj_get_scroll_bottom(list);
        const int limit = std::max(0, offset + bottom);
        const auto &start = pointer.contact.start();
        pointer.list_drag = AxisDrag{start.y, offset, limit, start.time_ms, offset};
        pointer.list_tap_blocked = true;
        clear_pressed_visual(pointer.list_press_target);
        set_touch_poll_period(pointer.input, drag_touch_poll_ms);
    }
    if (pointer.list_drag) {
        const int y = pointer.list_drag->position(finger_y, now);
        if (y == lv_obj_get_scroll_y(list)) {
            pointer.pending_scroll_y.reset();
        } else if (!pointer.pending_scroll_y) {
            pointer.pending_scroll_y = y;
            lv_display_send_event(lv_indev_get_display(pointer.input), LV_EVENT_REFR_REQUEST, nullptr);
        } else {
            pointer.pending_scroll_y = y;
        }
    }
}

void read_pager_drag(PointerFilter &pointer, int finger_x, uint32_t now)
{
    auto *pager = pointer.pager;
    if (!pointer.pager_drag) {
        // A re-touch during release debounce must cancel any in-flight snap before dragging again.
        lv_anim_delete(pager, move_pager_during_snap);
        lv_obj_update_layout(pager);
        const int offset = lv_obj_get_scroll_x(pager);
        const int right = lv_obj_get_scroll_right(pager);
        const int limit = std::max(0, offset + right);
        const auto &start = pointer.contact.start();
        pointer.pager_start_scroll_x = offset;
        const int width = lv_obj_get_content_width(pager) > 0 ? lv_obj_get_content_width(pager) : SCREEN_SIZE;
        const int max_origin = limit / width;
        const int origin = std::clamp((offset + width / 2) / width, 0, max_origin);
        const int max_scroll_x = std::min(limit, (origin + 1) * width);
        pointer.pager_min_scroll_x = std::clamp((origin - 1) * width, 0, max_scroll_x);
        pointer.pager_drag = AxisDrag{start.x, offset, max_scroll_x, start.time_ms, offset};
        pointer.pager_tap_blocked = true;
        clear_pressed_visual(pointer.pager_press_target);
        set_touch_poll_period(pointer.input, drag_touch_poll_ms);
    }
    if (pointer.pager_drag) {
        const int x = pointer.pager_drag->position(finger_x, now, pointer.pager_min_scroll_x);
        pointer.last_pager_drag_ms = now;
        if (x == lv_obj_get_scroll_x(pager)) {
            pointer.pending_scroll_x.reset();
        } else if (!pointer.pending_scroll_x) {
            pointer.pending_scroll_x = x;
            lv_display_send_event(lv_indev_get_display(pointer.input), LV_EVENT_REFR_REQUEST, nullptr);
        } else {
            pointer.pending_scroll_x = x;
        }
    }
}

void read_touch(lv_indev_t *input, lv_indev_data_t *data)
{
    const auto found = find_pointer(input);
    if (found == pointers.end()) {
        data->state = LV_INDEV_STATE_RELEASED;
        return;
    }
    auto &pointer = *found;
    pointer.read(input, data);
    const auto now = lv_tick_get();
    pointer.last_read_at = now;
    const bool pressed = data->state == LV_INDEV_STATE_PRESSED;
    const int finger_x = data->point.x;
    const int finger_y = data->point.y;
    const bool was_down = pointer.contact.is_down();
    if (pointer.last_list_drag_ms && now - *pointer.last_list_drag_ms >= list_settle_ms) {
        pointer.last_list_drag_ms.reset();
    }
    if (pointer.last_pager_drag_ms && now - *pointer.last_pager_drag_ms >= pager_settle_ms) {
        pointer.last_pager_drag_ms.reset();
    }
    if (pointer.last_gesture_ms && now - *pointer.last_gesture_ms >= gesture_settle_ms) {
        pointer.last_gesture_ms.reset();
    }
    const auto *display = lv_indev_get_display(input);
    if (pressed && !was_down) {
        apply_list_scroll(pointer);
        apply_pager_scroll(pointer);
        pointer.list = nullptr;
        pointer.list_drag.reset();
        pointer.list_press_target = nullptr;
        pointer.list_tap_blocked = list_is_settling(display, now) || gesture_is_settling(display, now);

        pointer.pager = nullptr;
        pointer.pager_drag.reset();
        pointer.pager_press_target = nullptr;
        pointer.pager_vertical_locked = false;
        pointer.pager_tap_blocked = pager_is_settling(display, now) || gesture_is_settling(display, now);
    }
    const auto previous_motion = pointer.contact.list_motion();
    const auto sample = pointer.contact.update({finger_x, finger_y, now, pressed},
                                               lv_indev_get_scroll_obj(input) != nullptr);
    const auto motion = pointer.contact.list_motion();
    if (was_down && pointer.contact.moved_any_axis()) {
        pointer.last_gesture_ms = now;
    }
    if (was_down && pointer.list && pointer.contact.moved_on_list_scroll_axis()) {
        // A drag against the end of a list may move the finger without moving the list.
        pointer.last_list_drag_ms = now;
    }
    data->point = {sample.x, sample.y};
    if (was_down && pointer.list) {
        if (pressed && motion == ListMotion::Vertical) {
            read_list_drag(pointer, previous_motion, finger_y, now);
        } else if (!sample.pressed && pointer.list_drag) {
            set_touch_poll_period(input, normal_touch_poll_ms);
            start_list_fling(pointer);
        }
        // The custom vertical path moves the list once per frame. LVGL still handles horizontal Back.
        const auto &start = pointer.contact.start();
        data->point = {motion == ListMotion::Horizontal ? sample.x : start.x, start.y};
    } else if (was_down && pointer.pager) {
        const auto &start = pointer.contact.start();
        const bool in_vertical_edge = start.y < EDGE_VERTICAL_PX || start.y >= SCREEN_SIZE - EDGE_VERTICAL_PX;
        const bool other_dragging = std::any_of(pointers.begin(), pointers.end(), [&](const PointerFilter &p) {
            return &p != &pointer && p.pager_drag.has_value();
        });
        if (other_dragging) {
            pointer.pager_tap_blocked = true;
            clear_pressed_visual(pointer.pager_press_target);
            if (!sample.pressed) {
                set_touch_poll_period(input, normal_touch_poll_ms);
                if (pointer.pager_drag) {
                    start_pager_snap(pointer);
                } else {
                    settle_pager_if_misaligned(pointer.pager);
                }
            }
        } else if (pressed) {
            // ONLY trust coordinates while hardware reports pressed == true (never on release!).
            const int dx = std::abs(finger_x - start.x);
            const int dy = std::abs(finger_y - start.y);
            if (!pointer.pager_drag) {
                // Early vertical drift cancels taps, but a later clearly horizontal
                // motion still belongs to the pager. Reserve vertical edge swipes.
                const bool horizontal = in_vertical_edge || pointer.pager_vertical_locked
                    ? dx > dy : dx * 4 >= dy * 3;
                if (dx >= 6 && horizontal) {
                    read_pager_drag(pointer, finger_x, now);
                } else if (!pointer.pager_vertical_locked && dy >= 16 && dy > dx) {
                    pointer.pager_vertical_locked = true;
                    pointer.pager_tap_blocked = true;
                    clear_pressed_visual(pointer.pager_press_target);
                }
            } else {
                read_pager_drag(pointer, finger_x, now);
            }
        } else if (!sample.pressed) {
            // A raw release can bounce. Commit once, when this contact has actually ended.
            set_touch_poll_period(input, normal_touch_poll_ms);
            if (pointer.pager_drag) {
                start_pager_snap(pointer);
            } else {
                settle_pager_if_misaligned(pointer.pager);
            }
        }
        // Own horizontal paging exclusively; freeze LVGL pointer so LVGL never fights or mis-snaps.
        data->point = {start.x, start.y};
    }
    recompute_active_drag();
    data->state = sample.pressed ? LV_INDEV_STATE_PRESSED : LV_INDEV_STATE_RELEASED;
}

void filter_action(lv_event_t *event)
{
    auto *input = static_cast<lv_indev_t *>(lv_event_get_current_target(event));
    const auto code = lv_event_get_code(event);
    const auto found = find_pointer(input);
    if (found == pointers.end()) {
        return;
    }
    if (code == LV_EVENT_DELETE) {
        pointers.erase(found);
        recompute_active_drag();
        return;
    }
    auto &pointer = *found;
    auto *target = static_cast<lv_obj_t *>(lv_event_get_param(event));
    const auto now = lv_tick_get();
    const auto *display = lv_indev_get_display(input);

    if (code == LV_EVENT_PRESSED) {
        if (auto *list = card_list_ancestor(target)) {
            pointer.list = list;
            pointer.list_press_target = target;
            if (lv_anim_delete(list, move_list_during_fling)) {
                pointer.list_tap_blocked = true;
                pointer.last_list_drag_ms = now;
                clear_pressed_visual(target);
            } else if (pointer.list_tap_blocked) {
                clear_pressed_visual(target);
            }
        } else if (auto *pager = pager_ancestor(target)) {
            pointer.pager = pager;
            pointer.pager_press_target = target;
            if (lv_anim_delete(pager, move_pager_during_snap)) {
                pointer.pager_tap_blocked = true;
                pointer.last_pager_drag_ms = now;
                clear_pressed_visual(target);
            } else if (pointer.pager_tap_blocked) {
                clear_pressed_visual(target);
            }
        }
        return;
    }

    const auto &contact = pointer.contact;
    const bool is_tap = code == LV_EVENT_SHORT_CLICKED || code == LV_EVENT_CLICKED;
    bool accepted = !gesture_is_settling(display, now) &&
                    (is_tap ? contact.accepts_tap() : contact.accepts_hold());
    if (accepted && is_tap && card_list_ancestor(target)) {
        accepted = pointer.list_press_target == target && !pointer.list_tap_blocked &&
                   !pointer.list_drag && contact.accepts_list_tap() && !list_is_settling(display, now);
    } else if (accepted && is_tap && pager_ancestor(target)) {
        // The pager already rejects drags and taps made during a snap. Let a
        // fresh tap use the regular button timing even on a paged launcher.
        accepted = pointer.pager_press_target == target && !pointer.pager_tap_blocked &&
                   !pointer.pager_drag && !pointer.pager_vertical_locked &&
                   !pager_is_settling(display, now);
    }
    if (!accepted) {
        lv_indev_stop_processing(input);
    }
}

} // namespace

void set_app_pager_page(int page)
{
    current_app_pager_page.store(std::max(0, page), std::memory_order_relaxed);
}

int app_pager_page()
{
    return current_app_pager_page.load(std::memory_order_relaxed);
}

void suppress_taps_for(uint32_t duration_ms)
{
    const int64_t until = esp_timer_get_time() + static_cast<int64_t>(duration_ms) * 1000LL;
    int64_t prev = tap_suppress_until_us.load(std::memory_order_relaxed);
    while (until > prev && !tap_suppress_until_us.compare_exchange_weak(prev, until, std::memory_order_relaxed)) {
    }
}

bool is_tap_suppressed()
{
    return esp_timer_get_time() < tap_suppress_until_us.load(std::memory_order_relaxed);
}

bool touch_allows_confirmation(lv_indev_t *input, bool released)
{
    if (is_tap_suppressed()) return false;
    if (!input) return true;
    auto found = find_pointer(input);
    if (found == pointers.end()) return false;
    if (gesture_is_settling(lv_indev_get_display(input), lv_tick_get())) return false;
    return released ? found->contact.accepts_tap() : found->contact.accepts_hold();
}

void configure_touch(lv_display_t *display)
{
    constexpr uint8_t scroll_slowdown_percent = 30;

    if (std::none_of(pointers.begin(), pointers.end(), [display](const PointerFilter &pointer) {
            return lv_indev_get_display(pointer.input) == display;
        })) {
        lv_display_add_event_cb(display, [](lv_event_t *event) {
            const auto *display = static_cast<lv_display_t *>(lv_event_get_current_target(event));
            // Snapshot inputs: lv_indev_read may run callbacks that mutate `pointers`.
            std::array<lv_indev_t *, 8> inputs{};
            size_t count = 0;
            for (const auto &pointer : pointers) {
                if (count < inputs.size() && lv_indev_get_display(pointer.input) == display) {
                    inputs[count++] = pointer.input;
                }
            }
            for (size_t i = 0; i < count; ++i) {
                auto it = find_pointer(inputs[i]);
                if (it == pointers.end()) {
                    continue;
                }
                // Poll right before drawing a held list or pager, even if the input timer is not due yet.
                if ((it->list || it->pager) && it->contact.is_down() && !lv_indev_active() &&
                        lv_tick_get() - it->last_read_at > 1) {
                    lv_indev_read(inputs[i]);
                    it = find_pointer(inputs[i]);
                    if (it == pointers.end()) {
                        continue;
                    }
                }
                apply_list_scroll(*it);
                apply_pager_scroll(*it);
            }
            recompute_active_drag();
        }, LV_EVENT_REFR_START, nullptr);
    }
    for (auto *input = lv_indev_get_next(nullptr); input; input = lv_indev_get_next(input)) {
        if (lv_indev_get_type(input) != LV_INDEV_TYPE_POINTER || lv_indev_get_display(input) != display ||
                find_pointer(input) != pointers.end()) {
            continue;
        }
        if (auto read = lv_indev_get_read_cb(input)) {
            pointers.push_back({input, read});
            lv_indev_set_read_cb(input, read_touch);
            lv_indev_set_scroll_limit(input, default_scroll_start_px);
            lv_indev_set_scroll_throw(input, scroll_slowdown_percent);
            set_touch_poll_period(input, normal_touch_poll_ms);
            for (auto code : {LV_EVENT_PRESSED, LV_EVENT_SHORT_CLICKED, LV_EVENT_CLICKED, LV_EVENT_LONG_PRESSED,
                              LV_EVENT_LONG_PRESSED_REPEAT, LV_EVENT_DELETE}) {
                lv_indev_add_event_cb(input, filter_action, code, nullptr);
            }
        }
    }
}

bool is_list_scrolling(const lv_obj_t *list)
{
    return lv_anim_get(const_cast<lv_obj_t *>(list), move_list_during_fling) ||
           std::any_of(pointers.begin(), pointers.end(), [list](const PointerFilter &pointer) {
        return pointer.list == list &&
               (pointer.pending_scroll_y || (pointer.list_drag && pointer.contact.is_down()));
    });
}

bool any_list_scrolling()
{
    return active_drag.load(std::memory_order_relaxed) || active_flings.load(std::memory_order_relaxed) > 0;
}

void attach_list_input(lv_obj_t *list)
{
    lv_obj_add_event_cb(list, [](lv_event_t *event) {
        const auto *list = lv_event_get_current_target_obj(event);
        for (auto &pointer : pointers) {
            if (pointer.list == list) {
                pointer.list = nullptr;
                pointer.list_drag.reset();
                pointer.pending_scroll_y.reset();
                pointer.list_press_target = nullptr;
                set_touch_poll_period(pointer.input, normal_touch_poll_ms);
            }
        }
        recompute_active_drag();
    }, LV_EVENT_DELETE, nullptr);
}

void attach_pager_input(lv_obj_t *pager)
{
    lv_obj_add_event_cb(pager, [](lv_event_t *event) {
        const auto *pager = lv_event_get_current_target_obj(event);
        for (auto &pointer : pointers) {
            if (pointer.pager == pager) {
                pointer.pager = nullptr;
                pointer.pager_drag.reset();
                pointer.pending_scroll_x.reset();
                pointer.pager_press_target = nullptr;
                set_touch_poll_period(pointer.input, normal_touch_poll_ms);
            }
        }
        recompute_active_drag();
    }, LV_EVENT_DELETE, nullptr);
}

} // namespace watch::ui
