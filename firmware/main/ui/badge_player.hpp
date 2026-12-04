#pragma once

#include <array>
#include <atomic>
#include <cstdint>
#include <memory>
#include <string>
#include <vector>

#include "lvgl.h"

namespace watch {

struct BadgeDecode;

class BadgePlayer {
public:
    BadgePlayer(lv_obj_t *parent, std::string path, bool chinese);
    ~BadgePlayer();

    void set_visible(bool visible);
    bool actively_playing() const;
    static bool decoder_work_pending();

private:
    void poll();
    void toggle_pause();
    void present_bands(const uint8_t *pixels);
    bool show_frame(uint32_t &number, uint32_t target);
    void record_loop(uint32_t number, int64_t now);
    void record_fixed_frame(uint32_t sequence, uint32_t source_sequence, int64_t now);
    static void count_flush(lv_event_t *event);

    struct DisplayBand {
        lv_obj_t *object = nullptr;
        lv_image_dsc_t image{};
    };
    std::vector<DisplayBand> display_bands_;
    std::shared_ptr<BadgeDecode> decode_;
    std::array<lv_image_dsc_t, 2> images_{};
    lv_obj_t *parent_ = nullptr;
    lv_obj_t *image_ = nullptr;
    lv_obj_t *message_ = nullptr;
    lv_obj_t *resume_ = nullptr;
    lv_timer_t *timer_ = nullptr;
    lv_display_t *display_ = nullptr;
    int64_t deadline_ = 0;
    int64_t loop_started_ = 0;
    uint32_t flushed_pixels_ = 0;
    uint32_t refreshes_ = 0;
    uint32_t next_sequence_ = 0;
    uint32_t shown_ = 0;
    uint32_t stale_ = 0;
    uint32_t first_sequence_ = 0;
    uint32_t largest_gap_us_ = 0;
    uint32_t smallest_gap_us_ = 0;
    uint32_t max_render_us_ = 0;
    int64_t last_presented_at_ = 0;
    int displayed_slot_ = -1;
    bool decode_started_ = false;
    bool displayed_ = false;
    bool visible_ = false;
    std::atomic<bool> paused_{false};
    bool chinese_ = false;
};

} // namespace watch
