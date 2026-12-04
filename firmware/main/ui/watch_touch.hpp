#pragma once

#include <algorithm>
#include <cstdint>
#include <cstdlib>

namespace watch::ui {

struct TouchSample {
    int x;
    int y;
    uint32_t time_ms;
    bool pressed;
};

enum class ListMotion { Pending, Horizontal, Vertical };

class TouchContact {
public:
    TouchSample update(TouchSample sample, bool scroll_in_progress)
    {
        if (sample.pressed) {
            if (!down_) {
                start_ = filtered_ = sample;
                min_x_ = max_x_ = sample.x;
                min_y_ = max_y_ = sample.y;
                down_ = true;
                cancelled_ = scroll_in_progress;
                list_motion_ = ListMotion::Pending;
                tap_ = false;
            }
            release_pending_ = false;
            update_position(sample);
            return {filtered_.x, filtered_.y, sample.time_ms, true};
        }
        if (!down_) {
            return sample;
        }
        if (!release_pending_) {
            released_at_ = sample.time_ms;
            release_pending_ = true;
        }
        if (sample.time_ms - released_at_ < RELEASE_DEBOUNCE_MS) {
            return {filtered_.x, filtered_.y, sample.time_ms, true};
        }

        tap_duration_ = released_at_ - start_.time_ms;
        tap_ = !cancelled_ && tap_duration_ >= MIN_TAP_MS && tap_duration_ <= MAX_TAP_MS;
        down_ = false;
        release_pending_ = false;
        return {filtered_.x, filtered_.y, sample.time_ms, false};
    }

    bool accepts_tap() const { return tap_; }
    bool accepts_hold() const { return down_ && !cancelled_ && !release_pending_; }
    bool is_down() const { return down_; }
    uint32_t released_at() const { return released_at_; }
    bool moved_on_list_scroll_axis() const { return max_y_ - min_y_ >= LIST_TAP_SPAN_PX; }
    bool moved_any_axis() const
    {
        return (max_x_ - min_x_) >= GESTURE_SPAN_PX || (max_y_ - min_y_) >= GESTURE_SPAN_PX;
    }
    const TouchSample &start() const { return start_; }
    ListMotion list_motion() const { return list_motion_; }

    bool accepts_list_tap() const
    {
        const auto dx = static_cast<int64_t>(max_x_) - min_x_;
        const auto dy = static_cast<int64_t>(max_y_) - min_y_;
        return accepts_tap() && tap_duration_ >= MIN_LIST_TAP_MS &&
               dx * dx + dy * dy < LIST_TAP_SPAN_PX * LIST_TAP_SPAN_PX;
    }

private:
    static constexpr int TAP_RADIUS_PX = 8;
    static constexpr int LIST_TAP_SPAN_PX = 6;
    static constexpr int GESTURE_SPAN_PX = 12;
    static constexpr int LIST_SCROLL_START_PX = 6;
    static constexpr int LIST_HORIZONTAL_START_PX = 12;
    static constexpr int POSITION_DEADBAND_PX = 2;
    static constexpr uint32_t RELEASE_DEBOUNCE_MS = 20;
    static constexpr uint32_t MIN_TAP_MS = 28;
    static constexpr uint32_t MIN_LIST_TAP_MS = 45;
    static constexpr uint32_t MAX_TAP_MS = 350;

    static int64_t distance_squared(const TouchSample &first, const TouchSample &second)
    {
        const auto dx = static_cast<int64_t>(first.x) - second.x;
        const auto dy = static_cast<int64_t>(first.y) - second.y;
        return dx * dx + dy * dy;
    }

    void update_position(const TouchSample &sample)
    {
        // Once a stroke leaves the tap radius, returning to its origin cannot turn it into a tap.
        cancelled_ |= distance_squared(sample, start_) >= TAP_RADIUS_PX * TAP_RADIUS_PX;
        min_x_ = std::min(min_x_, sample.x);
        max_x_ = std::max(max_x_, sample.x);
        min_y_ = std::min(min_y_, sample.y);
        max_y_ = std::max(max_y_, sample.y);
        if (list_motion_ == ListMotion::Pending) {
            const int dx = std::abs(sample.x - start_.x);
            const int dy = std::abs(sample.y - start_.y);
            if (dy >= LIST_SCROLL_START_PX && dy >= dx) {
                list_motion_ = ListMotion::Vertical;
            } else if (dx >= LIST_HORIZONTAL_START_PX && dx > dy) {
                list_motion_ = ListMotion::Horizontal;
            }
        }
        if (distance_squared(sample, filtered_) >= POSITION_DEADBAND_PX * POSITION_DEADBAND_PX) {
            filtered_ = sample;
        }
    }

    TouchSample start_{};
    TouchSample filtered_{};
    int min_x_ = 0;
    int max_x_ = 0;
    int min_y_ = 0;
    int max_y_ = 0;
    uint32_t released_at_ = 0;
    uint32_t tap_duration_ = 0;
    bool down_ = false;
    bool cancelled_ = false;
    ListMotion list_motion_ = ListMotion::Pending;
    bool release_pending_ = false;
    bool tap_ = false;
};

} // namespace watch::ui
