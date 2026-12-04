#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <string_view>

#include "lvgl.h"

namespace watch::expr {

enum class Expression : uint8_t {
    Idle = 0,
    Listening,
    Thinking,
    Speaking,
    Happy,
    Excited,
    Shy,
    Wink,
    Sad,
    Angry,
    Surprised,
    Confused,
    Sleep,
    Music,
    Love,
    Dizzy,
    Count,
};

struct FaceInfo {
    Expression id;
    const char *key;
    const char *zh;
    const char *en;
    uint32_t accent;
};

constexpr size_t EXPRESSION_COUNT = static_cast<size_t>(Expression::Count);

const FaceInfo &info(Expression expr);
std::optional<Expression> from_name(std::string_view name);

/**
 * Standalone real-time NOMI-style parametric expression renderer for 466x466 round AMOLED.
 *
 * Uses pure LVGL 9 draw primitives (lv_draw_rect, lv_draw_arc, lv_draw_line, lv_draw_triangle)
 * with spring-damped transitions, automatic blinking, 2.5D gaze parallax, and live audio bars.
 * Owns its internal animation timer and cleans up automatically when the LVGL object is deleted.
 */
class FaceWidget {
public:
    explicit FaceWidget(lv_obj_t *parent);
    ~FaceWidget();
    FaceWidget(const FaceWidget &) = delete;
    FaceWidget &operator=(const FaceWidget &) = delete;

    lv_obj_t *obj() const { return canvas_; }
    Expression expression() const;

    void set_expression(Expression expr);
    void next_expression();
    void prev_expression();
    void set_gaze(int x, int y);                         // -100..100
    void set_audio_level(int level);                     // 0..100
    void set_bars(const uint8_t *bars, size_t count);    // 0..100 spectrum bars
    void set_auto_blink(bool enabled);
    void trigger_blink();

    struct State;

private:
    lv_obj_t *canvas_ = nullptr;
    State *state_ = nullptr;
};

} // namespace watch::expr
