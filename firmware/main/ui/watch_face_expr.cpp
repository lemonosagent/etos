#include "watch_face_expr.hpp"
#include "watch_ui.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>

namespace watch::expr {

namespace {

constexpr float PI = 3.14159265358979323846f;
constexpr float CX = 233.0f;
constexpr float CY = 233.0f;
constexpr float BASE_EYE_Y = 226.0f;
constexpr float EYE_HALF_GAP = 78.0f;

constexpr uint32_t BLUSH_COLOR = 0xFF7080;
constexpr uint32_t BLUSH_STRIPE = 0xFF91A0;
constexpr uint32_t SLEEP_EYE_COLOR = 0xA5B2AA;
constexpr uint32_t HEART_GLINT = 0xFFE1E1;
constexpr uint32_t HEART_MINI = 0xFF919B;

constexpr std::array<FaceInfo, EXPRESSION_COUNT> kFaces = {{
    {Expression::Idle,      "idle",      "待机呼吸",   "Idle",      ui::ACCENT_PRIMARY},
    {Expression::Listening, "listening", "倾听唤醒",   "Listening", ui::ACCENT_PRIMARY},
    {Expression::Thinking,  "thinking",  "思考推理",   "Thinking",  ui::SEMANTIC_INFO},
    {Expression::Speaking,  "speaking",  "语音回复",   "Speaking",  ui::ACCENT_PRIMARY},
    {Expression::Happy,     "happy",     "开心大笑",   "Happy",     ui::SEMANTIC_WARN},
    {Expression::Excited,   "excited",   "惊喜星星眼", "Excited",   ui::SEMANTIC_WARN},
    {Expression::Shy,       "shy",       "害羞脸红",   "Shy",       0xFF7080},
    {Expression::Wink,      "wink",      "俏皮眨眼",   "Wink",      ui::ACCENT_PRIMARY},
    {Expression::Sad,       "sad",       "委屈巴巴",   "Sad",       ui::SEMANTIC_INFO},
    {Expression::Angry,     "angry",     "生气鼓嘴",   "Angry",     ui::SEMANTIC_DANGER},
    {Expression::Surprised, "surprised", "惊讶哇塞",   "Surprised", ui::SEMANTIC_WARN},
    {Expression::Confused,  "confused",  "疑惑歪头",   "Confused",  ui::SEMANTIC_WARN},
    {Expression::Sleep,     "sleep",     "休眠晚安",   "Sleep",     ui::SEMANTIC_INFO},
    {Expression::Music,     "music",     "音乐律动",   "Music",     ui::SEMANTIC_PURPLE},
    {Expression::Love,      "love",      "喜欢比心",   "Love",      ui::SEMANTIC_DANGER},
    {Expression::Dizzy,     "dizzy",     "摇晃晕眩",   "Dizzy",     ui::SEMANTIC_WARN},
}};

inline float norm_deg(float deg)
{
    float d = std::fmod(deg, 360.0f);
    if (d < 0.0f) d += 360.0f;
    return d;
}

inline float lerp_exp(float cur, float target, float speed, float dt)
{
    const float k = 1.0f - std::exp(-speed * dt);
    return cur + (target - cur) * k;
}

inline uint32_t next_rand(uint32_t &seed)
{
    seed = seed * 1664525u + 1013904223u;
    return seed;
}

// --- LVGL 9 Primitive Helpers ---

void draw_pill(lv_layer_t *layer, float cx, float cy, float w, float h, uint32_t hex,
               lv_opa_t opa = LV_OPA_COVER, int radius = LV_RADIUS_CIRCLE)
{
    if (w < 1.0f || h < 1.0f || opa <= LV_OPA_MIN) return;
    lv_draw_rect_dsc_t d;
    lv_draw_rect_dsc_init(&d);
    d.bg_color = lv_color_hex(hex);
    d.bg_opa = opa;
    d.radius = radius;
    const int x1 = static_cast<int>(std::lround(cx - w * 0.5f));
    const int y1 = static_cast<int>(std::lround(cy - h * 0.5f));
    const int x2 = std::max(x1, static_cast<int>(std::lround(cx + w * 0.5f)) - 1);
    const int y2 = std::max(y1, static_cast<int>(std::lround(cy + h * 0.5f)) - 1);
    lv_area_t a{x1, y1, x2, y2};
    lv_draw_rect(layer, &d, &a);
}

void draw_circle(lv_layer_t *layer, float cx, float cy, float r, uint32_t hex, lv_opa_t opa = LV_OPA_COVER)
{
    draw_pill(layer, cx, cy, r * 2.0f, r * 2.0f, hex, opa, LV_RADIUS_CIRCLE);
}

void draw_ring_outline(lv_layer_t *layer, float cx, float cy, float r, int width, uint32_t hex,
                       lv_opa_t opa = LV_OPA_COVER)
{
    lv_draw_rect_dsc_t d;
    lv_draw_rect_dsc_init(&d);
    d.bg_opa = LV_OPA_TRANSP;
    d.border_color = lv_color_hex(hex);
    d.border_opa = opa;
    d.border_width = width;
    d.radius = LV_RADIUS_CIRCLE;
    const int x1 = static_cast<int>(std::lround(cx - r));
    const int y1 = static_cast<int>(std::lround(cy - r));
    const int x2 = static_cast<int>(std::lround(cx + r)) - 1;
    const int y2 = static_cast<int>(std::lround(cy + r)) - 1;
    lv_area_t a{x1, y1, x2, y2};
    lv_draw_rect(layer, &d, &a);
}

void draw_arc(lv_layer_t *layer, float cx, float cy, float r_mid, float start_deg, float end_deg,
              int width, uint32_t hex, lv_opa_t opa = LV_OPA_COVER, bool rounded = true)
{
    if (width <= 0 || opa <= LV_OPA_MIN) return;
    lv_draw_arc_dsc_t d;
    lv_draw_arc_dsc_init(&d);
    d.center = {static_cast<int32_t>(std::lround(cx)), static_cast<int32_t>(std::lround(cy))};
    d.radius = static_cast<uint16_t>(std::max(1.0f, std::round(r_mid + width * 0.5f)));
    d.width = width;
    d.color = lv_color_hex(hex);
    d.opa = opa;
    d.rounded = rounded ? 1 : 0;
    if (std::fabs(end_deg - start_deg) >= 359.5f) {
        d.start_angle = 0;
        d.end_angle = 360;
    } else {
        d.start_angle = norm_deg(start_deg);
        d.end_angle = norm_deg(end_deg);
        if (std::fabs(d.start_angle - d.end_angle) < 0.5f) return;
    }
    lv_draw_arc(layer, &d);
}

void draw_line(lv_layer_t *layer, float x1, float y1, float x2, float y2, int width,
               uint32_t hex, lv_opa_t opa = LV_OPA_COVER, bool rounded = true)
{
    if (width <= 0 || opa <= LV_OPA_MIN) return;
    lv_draw_line_dsc_t d;
    lv_draw_line_dsc_init(&d);
    d.p1 = {x1, y1};
    d.p2 = {x2, y2};
    d.width = width;
    d.color = lv_color_hex(hex);
    d.opa = opa;
    d.round_start = rounded ? 1 : 0;
    d.round_end = rounded ? 1 : 0;
    lv_draw_line(layer, &d);
}

void draw_tri(lv_layer_t *layer, float x0, float y0, float x1, float y1, float x2, float y2,
              uint32_t hex, lv_opa_t opa = LV_OPA_COVER)
{
    if (opa <= LV_OPA_MIN) return;
    lv_draw_triangle_dsc_t d;
    lv_draw_triangle_dsc_init(&d);
    d.p[0] = {x0, y0};
    d.p[1] = {x1, y1};
    d.p[2] = {x2, y2};
    d.color = lv_color_hex(hex);
    d.opa = opa;
    lv_draw_triangle(layer, &d);
}

void draw_rotated_quad(lv_layer_t *layer, float cx, float cy, float w, float h, float angle_deg,
                       uint32_t hex, lv_opa_t opa = LV_OPA_COVER)
{
    const float rad = angle_deg * PI / 180.0f;
    const float ca = std::cos(rad);
    const float sa = std::sin(rad);
    const float hw = w * 0.5f;
    const float hh = h * 0.5f;
    auto rot = [&](float x, float y) -> std::pair<float, float> {
        return {cx + x * ca - y * sa, cy + x * sa + y * ca};
    };
    const auto p0 = rot(-hw, -hh);
    const auto p1 = rot(hw, -hh);
    const auto p2 = rot(hw, hh);
    const auto p3 = rot(-hw, hh);
    draw_tri(layer, p0.first, p0.second, p1.first, p1.second, p2.first, p2.second, hex, opa);
    draw_tri(layer, p0.first, p0.second, p2.first, p2.second, p3.first, p3.second, hex, opa);
}

void draw_star4(lv_layer_t *layer, float cx, float cy, float r_outer, float r_inner,
                uint32_t hex, float angle_deg = 0.0f, lv_opa_t opa = LV_OPA_COVER)
{
    std::array<std::pair<float, float>, 8> pts{};
    for (int i = 0; i < 8; ++i) {
        const float r = (i % 2 == 0) ? r_outer : r_inner;
        const float a = (angle_deg + static_cast<float>(i) * 45.0f - 90.0f) * PI / 180.0f;
        pts[i] = {cx + r * std::cos(a), cy + r * std::sin(a)};
    }
    for (int i = 0; i < 8; ++i) {
        const auto &a = pts[i];
        const auto &b = pts[(i + 1) % 8];
        draw_tri(layer, cx, cy, a.first, a.second, b.first, b.second, hex, opa);
    }
}

void draw_heart(lv_layer_t *layer, float cx, float cy, float size, uint32_t hex, lv_opa_t opa = LV_OPA_COVER)
{
    // Clean geometric heart composed of 2 circles + 1 lower inverted triangle (fast on ESP32-S3)
    const float r = size * 0.27f;
    const float lx = cx - r * 0.88f;
    const float rx = cx + r * 0.88f;
    const float top_y = cy - size * 0.14f;
    draw_circle(layer, lx, top_y, r, hex, opa);
    draw_circle(layer, rx, top_y, r, hex, opa);
    draw_tri(layer, cx - r * 1.76f, top_y + r * 0.36f,
             cx + r * 1.76f, top_y + r * 0.36f,
             cx, cy + size * 0.48f, hex, opa);
    // Bridge center seam
    draw_tri(layer, lx, top_y - r * 0.2f, rx, top_y - r * 0.2f, cx, cy + size * 0.3f, hex, opa);
}

void draw_blush(lv_layer_t *layer, float lx, float rx, float y, float w, float h,
                uint32_t hex, lv_opa_t opa, bool stripes = false)
{
    for (float bx : {lx, rx}) {
        draw_pill(layer, bx, y, w, h, hex, opa);
        if (stripes) {
            for (float frac : {-0.22f, 0.0f, 0.22f}) {
                const float ox = bx + w * frac;
                draw_line(layer, ox - 3.5f, y + h * 0.26f, ox + 3.5f, y - h * 0.26f, 3, BLUSH_STRIPE, 175);
            }
        }
    }
}

void draw_music_note(lv_layer_t *layer, float cx, float cy, float s, uint32_t hex)
{
    draw_pill(layer, cx - 2.0f * s, cy + 10.5f * s, 16.0f * s, 12.5f * s, hex);
    draw_line(layer, cx + 4.2f * s, cy + 9.0f * s, cx + 4.2f * s, cy - 20.0f * s,
              std::max(3, static_cast<int>(std::lround(4.6f * s))), hex);
    // Flag curve (2 smooth segments)
    const int fw = std::max(3, static_cast<int>(std::lround(4.5f * s)));
    draw_line(layer, cx + 4.2f * s, cy - 20.0f * s, cx + 15.5f * s, cy - 13.0f * s, fw, hex);
    draw_line(layer, cx + 15.5f * s, cy - 13.0f * s, cx + 13.5f * s, cy - 2.0f * s, fw, hex);
}

void draw_spiral(lv_layer_t *layer, float cx, float cy, float r_max, int width, uint32_t hex,
                 float start_angle_deg, float turns = 2.25f)
{
    constexpr int steps = 36;
    float prev_x = cx;
    float prev_y = cy;
    for (int i = 1; i <= steps; ++i) {
        const float t = static_cast<float>(i) / static_cast<float>(steps);
        const float r = r_max * t;
        const float ang = (start_angle_deg * PI / 180.0f) + turns * 2.0f * PI * t;
        const float x = cx + r * std::cos(ang);
        const float y = cy + r * std::sin(ang);
        draw_line(layer, prev_x, prev_y, x, y, width, hex, LV_OPA_COVER, true);
        prev_x = x;
        prev_y = y;
    }
}

void draw_z_glyph(lv_layer_t *layer, float cx, float cy, float half, int width, uint32_t hex, lv_opa_t opa)
{
    const float x0 = cx - half;
    const float x1 = cx + half;
    const float y0 = cy - half;
    const float y1 = cy + half;
    draw_line(layer, x0, y0, x1, y0, width, hex, opa);
    draw_line(layer, x1, y0, x0, y1, width, hex, opa);
    draw_line(layer, x0, y1, x1, y1, width, hex, opa);
}

} // namespace

struct FaceWidget::State {
    FaceWidget *owner = nullptr;
    lv_obj_t *obj = nullptr;
    lv_timer_t *timer = nullptr;

    Expression expr = Expression::Idle;
    uint32_t last_tick_ms = 0;
    float time_s = 0.0f;
    float expr_time_s = 0.0f;

    // External inputs
    float target_gaze_x = 0.0f;  // -1..1
    float target_gaze_y = 0.0f;  // -1..1
    float gaze_x = 0.0f;
    float gaze_y = 0.0f;
    float target_audio = 0.0f;   // 0..1
    float audio = 0.0f;
    bool has_external_bars = false;
    std::array<float, 9> target_bars{};
    std::array<float, 9> bars{};

    // Animated transition & blink state
    bool auto_blink = true;
    float blink_timer = 2.8f;
    float blink_phase = -1.0f;   // -1 = inactive, 0..1 active
    bool pending_double_blink = false;
    float switch_pop = 0.0f;     // 1 -> 0 squash/stretch impulse on expression change

    // Idle autonomous micro-gaze
    float saccade_timer = 3.5f;
    float idle_gaze_x = 0.0f;
    float idle_gaze_y = 0.0f;
    uint32_t rng = 0x5A17E705u;

    bool dirty_full = true;

    bool uses_animated_rim() const
    {
        return expr == Expression::Listening || expr == Expression::Thinking ||
               expr == Expression::Speaking || expr == Expression::Music ||
               expr == Expression::Angry || expr == Expression::Excited ||
               expr == Expression::Love;
    }

    void reset_for_expression(Expression next)
    {
        expr = next;
        expr_time_s = 0.0f;
        switch_pop = 1.0f;
        blink_phase = -1.0f;
        dirty_full = true;
        if (obj) {
            lv_obj_invalidate(obj);
        }
    }

    void step(float dt)
    {
        time_s += dt;
        expr_time_s += dt;

        const float prev_gx = gaze_x;
        const float prev_gy = gaze_y;
        const float prev_audio = audio;
        const float prev_blink = blink_phase;
        const float prev_pop = switch_pop;

        // Smooth switch elastic impulse
        if (switch_pop > 0.004f) {
            switch_pop = lerp_exp(switch_pop, 0.0f, 11.0f, dt);
        } else {
            switch_pop = 0.0f;
        }

        // Idle micro-saccades when user hasn't explicitly steered gaze
        float goal_gx = target_gaze_x;
        float goal_gy = target_gaze_y;
        if (expr == Expression::Idle && std::fabs(target_gaze_x) < 0.05f && std::fabs(target_gaze_y) < 0.05f) {
            saccade_timer -= dt;
            if (saccade_timer <= 0.0f) {
                const uint32_t r = next_rand(rng);
                if ((r & 3u) == 0u) {
                    idle_gaze_x = 0.0f;
                    idle_gaze_y = 0.0f;
                    saccade_timer = 2.5f + static_cast<float>((r >> 4) & 0xFFu) / 128.0f;
                } else {
                    const float rx = (static_cast<float>((r >> 8) & 0xFFu) / 127.5f - 1.0f) * 0.42f;
                    const float ry = (static_cast<float>((r >> 16) & 0xFFu) / 127.5f - 1.0f) * 0.22f;
                    idle_gaze_x = rx;
                    idle_gaze_y = ry;
                    saccade_timer = 1.4f + static_cast<float>((r >> 24) & 0xFFu) / 160.0f;
                }
            }
            goal_gx = idle_gaze_x;
            goal_gy = idle_gaze_y;
        }

        gaze_x = lerp_exp(gaze_x, goal_gx, 9.0f, dt);
        gaze_y = lerp_exp(gaze_y, goal_gy, 9.0f, dt);
        audio = lerp_exp(audio, target_audio, 16.0f, dt);

        // Smooth audio bars
        bool bars_moved = false;
        for (size_t i = 0; i < bars.size(); ++i) {
            float target = target_bars[i];
            if (!has_external_bars && (expr == Expression::Listening || expr == Expression::Music)) {
                const float fi = static_cast<float>(i);
                const float base_amp = (expr == Expression::Music) ? 0.52f : 0.40f;
                const float wave = 0.5f + 0.5f * std::sin(time_s * (expr == Expression::Music ? 7.5f : 5.5f) + fi * 0.95f)
                                              * std::cos(time_s * 3.1f - fi * 0.55f);
                const float env = 1.0f - 0.14f * std::fabs(fi - 4.0f);
                target = std::clamp((0.20f + base_amp * wave) * env, 0.12f, 1.0f);
            }
            const float next = lerp_exp(bars[i], target, 18.0f, dt);
            if (std::fabs(next - bars[i]) > 0.008f) bars_moved = true;
            bars[i] = next;
        }

        // Auto-blink for eye-open expressions
        const bool blinkable = expr == Expression::Idle || expr == Expression::Listening ||
                               expr == Expression::Thinking || expr == Expression::Sad ||
                               expr == Expression::Angry || expr == Expression::Confused ||
                               expr == Expression::Surprised;
        if (blink_phase >= 0.0f) {
            blink_phase += dt / 0.24f; // 240ms crisp blink
            if (blink_phase >= 1.0f) {
                if (pending_double_blink) {
                    pending_double_blink = false;
                    blink_phase = 0.0f;
                } else {
                    blink_phase = -1.0f;
                }
            }
        } else if (auto_blink && blinkable) {
            blink_timer -= dt;
            if (blink_timer <= 0.0f) {
                blink_phase = 0.0f;
                const uint32_t r = next_rand(rng);
                pending_double_blink = (expr == Expression::Idle) && ((r & 7u) == 0u);
                blink_timer = 2.6f + static_cast<float>((r >> 8) & 0xFFu) / 96.0f;
            }
        }

        if (!obj) return;

        // Always animate dynamic expressions; during calm Idle only redraw when moving/blinking
        const bool continuous = expr != Expression::Idle;
        const bool moved = dirty_full || continuous || bars_moved ||
                           blink_phase >= 0.0f || prev_blink >= 0.0f ||
                           switch_pop > 0.0f || prev_pop > 0.0f ||
                           std::fabs(gaze_x - prev_gx) > 0.004f ||
                           std::fabs(gaze_y - prev_gy) > 0.004f ||
                           std::fabs(audio - prev_audio) > 0.008f;
        if (!moved) return;

        if (dirty_full || uses_animated_rim() || expr == Expression::Surprised || expr == Expression::Sleep) {
            dirty_full = false;
            lv_obj_invalidate(obj);
        } else {
            // Only redraw face center box (saves ~48% fill rate on ESP32-S3 QSPI AMOLED)
            lv_area_t face_box{48, 88, 418, 386};
            lv_obj_invalidate_area(obj, &face_box);
        }
    }

    void render(lv_layer_t *layer) const
    {
        // Full pure-black AMOLED canvas
        lv_draw_rect_dsc_t bg;
        lv_draw_rect_dsc_init(&bg);
        bg.bg_color = lv_color_hex(ui::BG_CANVAS);
        bg.bg_opa = LV_OPA_COVER;
        lv_area_t full{0, 0, ui::SCREEN_SIZE - 1, ui::SCREEN_SIZE - 1};
        lv_draw_rect(layer, &bg, &full);

        // Compute blink squeeze factor (0 = open, 1 = fully closed)
        float blink_k = 0.0f;
        if (blink_phase >= 0.0f) {
            blink_k = std::sin(blink_phase * PI);
        }

        // Elastic squash & stretch on expression switch
        const float pop_wave = switch_pop * std::sin(expr_time_s * 24.0f);
        const float scale_x = 1.0f + 0.09f * pop_wave + 0.08f * blink_k;
        const float scale_y = std::max(0.08f, (1.0f - 0.10f * pop_wave) * (1.0f - 0.90f * blink_k));

        // 2.5D parallax offset from gaze (-1..1 -> +-26px X, +-18px Y)
        const float gx_px = gaze_x * 26.0f;
        const float gy_px = gaze_y * 18.0f;
        // Perspective eye scale when turning head horizontally
        const float persp_l = 1.0f - gaze_x * 0.07f;
        const float persp_r = 1.0f + gaze_x * 0.07f;

        const float lx = CX - EYE_HALF_GAP + gx_px;
        const float rx = CX + EYE_HALF_GAP + gx_px;
        const float by = BASE_EYE_Y + gy_px;

        auto draw_rim = [&](float start_d, float end_d, uint32_t col, int width, lv_opa_t opa, bool track = false) {
            if (track) {
                draw_arc(layer, CX, CY, 222.0f, 0.0f, 360.0f, width, ui::SURFACE_2, LV_OPA_COVER, false);
            }
            draw_arc(layer, CX, CY, 222.0f, start_d, end_d, width, col, opa, true);
        };

        switch (expr) {
        case Expression::Idle: {
            const float breath = std::sin(time_s * 1.9f) * 2.5f;
            draw_rim(-130.0f, -50.0f, ui::ACCENT_PRIMARY, 5, 80);
            draw_pill(layer, lx, by + breath, 68.0f * scale_x * persp_l, 94.0f * scale_y, ui::FG_PRIMARY);
            draw_pill(layer, rx, by + breath, 68.0f * scale_x * persp_r, 94.0f * scale_y, ui::FG_PRIMARY);
            break;
        }

        case Expression::Listening: {
            const float pulse = std::sin(time_s * 5.0f) * 3.0f;
            const float sweep = std::sin(time_s * 2.6f) * 14.0f;
            draw_rim(-200.0f + sweep, 20.0f + sweep, ui::ACCENT_PRIMARY, 8, LV_OPA_COVER, true);
            const float ly = by - 14.0f - pulse * 0.4f;
            draw_pill(layer, lx - 2.0f, ly, 74.0f * scale_x * persp_l, 102.0f * scale_y, ui::FG_PRIMARY);
            draw_pill(layer, rx + 2.0f, ly, 74.0f * scale_x * persp_r, 102.0f * scale_y, ui::FG_PRIMARY);
            // 7 live audio waveform bars
            constexpr int n_bars = 7;
            constexpr float bw = 10.0f;
            constexpr float bgap = 10.0f;
            const float start_x = CX - (n_bars * bw + (n_bars - 1) * bgap) * 0.5f + bw * 0.5f;
            for (int i = 0; i < n_bars; ++i) {
                const float v = std::clamp(bars[i + 1], 0.12f, 1.0f);
                const float bh = 12.0f + v * 46.0f;
                const lv_opa_t opa = (i >= 1 && i <= 5) ? LV_OPA_COVER : 150;
                draw_pill(layer, start_x + static_cast<float>(i) * (bw + bgap), 344.0f, bw, bh, ui::ACCENT_PRIMARY, opa);
            }
            break;
        }

        case Expression::Thinking: {
            const float spin = std::fmod(time_s * 95.0f, 360.0f);
            draw_rim(spin - 85.0f, spin + 15.0f, ui::SEMANTIC_INFO, 8, LV_OPA_COVER, true);
            const float dx = 24.0f + std::sin(time_s * 1.4f) * 6.0f;
            const float dy = -18.0f + std::cos(time_s * 1.8f) * 3.0f;
            const float elx = lx + dx;
            const float erx = rx + dx;
            const float ely = by + dy;
            draw_pill(layer, elx, ely, 56.0f * scale_x, 74.0f * scale_y, ui::FG_PRIMARY);
            draw_pill(layer, erx, ely - 4.0f, 64.0f * scale_x, 82.0f * scale_y, ui::FG_PRIMARY);
            // Lower-lid thoughtful squint mask
            draw_rotated_quad(layer, elx, ely + 42.0f, 82.0f, 28.0f, -4.0f, ui::BG_CANVAS);
            draw_rotated_quad(layer, erx, ely + 42.0f, 88.0f, 26.0f, -4.0f, ui::BG_CANVAS);
            // 3 pulsing thinking dots
            for (int i = 0; i < 3; ++i) {
                const float phase = 0.5f + 0.5f * std::sin(time_s * 4.5f - static_cast<float>(i) * 1.1f);
                const float r_dot = 7.0f + 4.5f * phase;
                const auto opa = static_cast<lv_opa_t>(105 + static_cast<int>(150.0f * phase));
                draw_circle(layer, CX - 32.0f + static_cast<float>(i) * 32.0f, 336.0f - phase * 4.0f,
                            r_dot, ui::SEMANTIC_INFO, opa);
            }
            break;
        }

        case Expression::Speaking: {
            const float talk = has_external_bars || target_audio > 0.02f
                                   ? audio
                                   : (0.45f + 0.45f * std::fabs(std::sin(time_s * 8.5f) * std::cos(time_s * 3.7f)));
            const float bounce = -talk * 4.0f;
            draw_rim(-165.0f, -15.0f, ui::ACCENT_PRIMARY, 7, LV_OPA_COVER);
            draw_rim(35.0f, 145.0f, ui::ACCENT_PRIMARY, 7, static_cast<lv_opa_t>(95 + static_cast<int>(110.0f * talk)));
            const float ly = by - 10.0f + bounce;
            draw_pill(layer, lx, ly, 68.0f * scale_x * persp_l, 84.0f * scale_y, ui::FG_PRIMARY);
            draw_pill(layer, rx, ly, 68.0f * scale_x * persp_r, 84.0f * scale_y, ui::FG_PRIMARY);
            // Friendly bottom smile mask
            draw_circle(layer, lx, ly + 64.0f, 50.0f, ui::BG_CANVAS);
            draw_circle(layer, rx, ly + 64.0f, 50.0f, ui::BG_CANVAS);
            draw_blush(layer, lx - 14.0f, rx + 14.0f, ly + 44.0f, 46.0f, 22.0f, ui::ACCENT_PRIMARY, 52);
            // Live amplitude-driven voice capsule mouth
            const float mw = 38.0f + talk * 22.0f;
            const float mh = 12.0f + talk * 20.0f;
            draw_pill(layer, CX + gx_px * 0.6f, 316.0f + gy_px * 0.5f, mw, mh, ui::ACCENT_PRIMARY);
            break;
        }

        case Expression::Happy: {
            const float hop = -std::fabs(std::sin(time_s * 4.2f)) * 7.0f;
            draw_rim(-140.0f, -40.0f, ui::SEMANTIC_WARN, 6, 130);
            const float ly = by + 10.0f + hop;
            draw_arc(layer, lx, ly + 12.0f, 42.0f, 200.0f, 340.0f, 20, ui::FG_PRIMARY);
            draw_arc(layer, rx, ly + 12.0f, 42.0f, 200.0f, 340.0f, 20, ui::FG_PRIMARY);
            draw_blush(layer, lx - 14.0f, rx + 14.0f, ly + 42.0f, 54.0f, 26.0f, BLUSH_COLOR, 90);
            draw_arc(layer, CX + gx_px * 0.7f, ly + 32.0f, 22.0f, 25.0f, 155.0f, 8, ui::FG_PRIMARY, 225);
            break;
        }

        case Expression::Excited: {
            const float pulse = 1.0f + 0.08f * std::sin(time_s * 6.5f);
            const float rot = std::sin(time_s * 3.0f) * 8.0f;
            draw_rim(-160.0f, -20.0f, ui::SEMANTIC_WARN, 7, LV_OPA_COVER);
            const float ly = by - 4.0f;
            draw_star4(layer, lx, ly, 54.0f * pulse * scale_x, 19.0f * pulse, ui::FG_PRIMARY, rot);
            draw_star4(layer, rx, ly, 54.0f * pulse * scale_x, 19.0f * pulse, ui::FG_PRIMARY, -rot);
            draw_star4(layer, lx, ly, 24.0f * pulse, 9.0f * pulse, ui::SEMANTIC_WARN, rot);
            draw_star4(layer, rx, ly, 24.0f * pulse, 9.0f * pulse, ui::SEMANTIC_WARN, -rot);
            // Twinkling mini sparkles
            const float tw1 = 0.75f + 0.35f * std::sin(time_s * 7.2f);
            const float tw2 = 0.75f + 0.35f * std::cos(time_s * 6.0f + 1.0f);
            draw_star4(layer, CX, 132.0f, 16.0f * tw1, 5.5f * tw1, ui::ACCENT_PRIMARY, 0.0f);
            draw_star4(layer, rx + 56.0f, 156.0f, 12.0f * tw2, 4.0f * tw2, ui::SEMANTIC_WARN, 15.0f);
            draw_star4(layer, lx - 58.0f, 286.0f, 11.0f * tw1, 3.8f * tw1, ui::SEMANTIC_WARN, -15.0f);
            draw_blush(layer, lx - 14.0f, rx + 14.0f, ly + 62.0f, 48.0f, 22.0f, BLUSH_COLOR, 90);
            break;
        }

        case Expression::Shy: {
            const float sway = std::sin(time_s * 2.2f) * 6.0f;
            const float ly = by + 18.0f;
            const float dx = -10.0f + sway;
            draw_arc(layer, lx + dx, ly - 4.0f, 36.0f, 195.0f, 345.0f, 15, ui::FG_PRIMARY);
            draw_arc(layer, rx + dx, ly - 4.0f, 36.0f, 195.0f, 345.0f, 15, ui::FG_PRIMARY);
            draw_blush(layer, lx - 16.0f + sway * 0.4f, rx + 16.0f + sway * 0.4f,
                       ly + 32.0f, 66.0f, 32.0f, BLUSH_COLOR, 125, true);
            const float mx = CX + gx_px * 0.6f + sway * 0.5f;
            draw_arc(layer, mx - 10.0f, ly + 32.0f, 10.0f, 15.0f, 170.0f, 6, ui::FG_PRIMARY);
            draw_arc(layer, mx + 10.0f, ly + 32.0f, 10.0f, 10.0f, 165.0f, 6, ui::FG_PRIMARY);
            break;
        }

        case Expression::Wink: {
            const float ly = by;
            draw_pill(layer, lx, ly, 66.0f * scale_x * persp_l, 92.0f * scale_y, ui::FG_PRIMARY);
            // Crisp playful '>' chevron wink
            draw_line(layer, rx - 30.0f, ly - 22.0f, rx + 22.0f, ly + 2.0f, 18, ui::FG_PRIMARY);
            draw_line(layer, rx + 22.0f, ly + 2.0f, rx - 28.0f, ly + 24.0f, 18, ui::FG_PRIMARY);
            const float sp = 0.8f + 0.3f * std::sin(time_s * 6.0f);
            draw_star4(layer, rx + 46.0f, ly - 54.0f, 17.0f * sp, 6.0f * sp, ui::ACCENT_PRIMARY, time_s * 20.0f);
            draw_blush(layer, lx - 18.0f, rx + 18.0f, ly + 54.0f, 48.0f, 22.0f, BLUSH_COLOR, 90);
            break;
        }

        case Expression::Sad: {
            draw_rim(45.0f, 135.0f, ui::SEMANTIC_INFO, 6, 145);
            const float droop = std::sin(time_s * 2.0f) * 3.0f;
            const float ly = by + 14.0f + droop;
            draw_pill(layer, lx, ly, 68.0f * scale_x * persp_l, 82.0f * scale_y, ui::FG_PRIMARY);
            draw_pill(layer, rx, ly, 68.0f * scale_x * persp_r, 82.0f * scale_y, ui::FG_PRIMARY);
            // Outward slanted black upper eyelid masks (/ \)
            draw_rotated_quad(layer, lx - 10.0f, ly - 38.0f, 112.0f, 48.0f, -22.0f, ui::BG_CANVAS);
            draw_rotated_quad(layer, rx + 10.0f, ly - 38.0f, 112.0f, 48.0f, 22.0f, ui::BG_CANVAS);
            // Gentle pulsing teardrop on right eye corner
            const float tear_y = ly + 32.0f + std::fmod(time_s * 10.0f, 14.0f);
            const float tx = rx + 36.0f;
            draw_circle(layer, tx, tear_y + 11.0f, 10.5f, ui::SEMANTIC_INFO);
            draw_tri(layer, tx, tear_y - 12.0f, tx - 9.5f, tear_y + 8.0f, tx + 9.5f, tear_y + 8.0f, ui::SEMANTIC_INFO);
            draw_arc(layer, CX + gx_px * 0.6f, ly + 72.0f, 22.0f, 215.0f, 325.0f, 7, ui::FG_MUTED);
            break;
        }

        case Expression::Angry: {
            const float shake = std::sin(time_s * 26.0f) * (expr_time_s < 0.8f ? 4.5f : 1.5f);
            const auto rim_opa = static_cast<lv_opa_t>(180 + static_cast<int>(75.0f * std::sin(time_s * 6.0f)));
            draw_rim(-155.0f, -25.0f, ui::SEMANTIC_DANGER, 8, rim_opa);
            const float ly = by + 4.0f;
            draw_pill(layer, lx + shake, ly, 72.0f * scale_x, 84.0f * scale_y, ui::FG_PRIMARY);
            draw_pill(layer, rx + shake, ly, 72.0f * scale_x, 84.0f * scale_y, ui::FG_PRIMARY);
            // Sharp inward slanted black eyelid masks (\ /)
            draw_rotated_quad(layer, lx + 10.0f + shake, ly - 38.0f, 116.0f, 50.0f, 24.0f, ui::BG_CANVAS);
            draw_rotated_quad(layer, rx - 10.0f + shake, ly - 38.0f, 116.0f, 50.0f, -24.0f, ui::BG_CANVAS);
            draw_blush(layer, lx - 10.0f + shake, rx + 10.0f + shake, ly + 54.0f, 46.0f, 18.0f, ui::SEMANTIC_DANGER, 92);
            // Pulsing anger emblem (4 curved arcs)
            const float ap = 1.0f + 0.12f * std::sin(time_s * 10.0f);
            const float ax = rx + 46.0f;
            const float ay = ly - 76.0f;
            const float ar = 15.0f * ap;
            draw_arc(layer, ax - ar, ay - ar, ar, 12.0f, 78.0f, 6, ui::SEMANTIC_DANGER);
            draw_arc(layer, ax + ar, ay - ar, ar, 102.0f, 168.0f, 6, ui::SEMANTIC_DANGER);
            draw_arc(layer, ax + ar, ay + ar, ar, 192.0f, 258.0f, 6, ui::SEMANTIC_DANGER);
            draw_arc(layer, ax - ar, ay + ar, ar, 282.0f, 348.0f, 6, ui::SEMANTIC_DANGER);
            break;
        }

        case Expression::Surprised: {
            const float ly = by - 10.0f;
            const float r_eye = 45.0f * (1.0f + 0.05f * std::sin(time_s * 6.0f));
            const float r_pupil = 15.0f * (1.0f - 0.12f * std::sin(time_s * 6.0f));
            draw_pill(layer, lx, ly, r_eye * 2.0f * scale_x, r_eye * 2.0f * scale_y, ui::FG_PRIMARY);
            draw_pill(layer, rx, ly, r_eye * 2.0f * scale_x, r_eye * 2.0f * scale_y, ui::FG_PRIMARY);
            if (blink_k < 0.55f) {
                draw_circle(layer, lx, ly, r_pupil, ui::BG_CANVAS);
                draw_circle(layer, rx, ly, r_pupil, ui::BG_CANVAS);
            }
            // Tiny 'o' mouth
            draw_ring_outline(layer, CX + gx_px * 0.6f, ly + 87.0f, 14.0f, 7, ui::FG_PRIMARY);
            // 3 radial shock ticks at top
            const float tick_pop = std::sin(time_s * 8.0f) * 4.0f;
            for (float deg : {-112.0f, -90.0f, -68.0f}) {
                const float rad = deg * PI / 180.0f;
                const float r1 = 154.0f + tick_pop;
                const float r2 = 182.0f + tick_pop;
                draw_line(layer, CX + r1 * std::cos(rad), CY + r1 * std::sin(rad),
                          CX + r2 * std::cos(rad), CY + r2 * std::sin(rad), 8, ui::SEMANTIC_WARN);
            }
            break;
        }

        case Expression::Confused: {
            const float ly = by + 4.0f;
            draw_pill(layer, lx, ly + 6.0f, 62.0f * scale_x, 52.0f * scale_y, ui::FG_PRIMARY);
            draw_pill(layer, rx, ly - 8.0f, 70.0f * scale_x, 94.0f * scale_y, ui::FG_PRIMARY);
            // Floating geometric '?' mark
            const float qbob = std::sin(time_s * 3.4f) * 5.0f;
            const float qx = rx + 46.0f;
            const float qy = ly - 82.0f + qbob;
            draw_arc(layer, qx, qy, 18.0f, 195.0f, 60.0f, 7, ui::SEMANTIC_WARN);
            draw_line(layer, qx + 9.0f, qy + 15.0f, qx, qy + 28.0f, 7, ui::SEMANTIC_WARN);
            draw_circle(layer, qx, qy + 44.5f, 4.5f, ui::SEMANTIC_WARN);
            break;
        }

        case Expression::Sleep: {
            const float breath = std::sin(time_s * 1.3f) * 4.0f;
            const float ly = by + 12.0f + breath;
            draw_arc(layer, lx, ly - 14.0f, 38.0f, 20.0f, 160.0f, 13, SLEEP_EYE_COLOR);
            draw_arc(layer, rx, ly - 14.0f, 38.0f, 20.0f, 160.0f, 13, SLEEP_EYE_COLOR);
            // Floating stepped Z z z
            const float z_drift = std::fmod(time_s * 10.0f, 16.0f);
            draw_z_glyph(layer, rx + 18.0f, ly - 54.0f - z_drift * 0.4f, 9.0f, 4, ui::FG_MUTED, 175);
            draw_z_glyph(layer, rx + 42.0f, ly - 82.0f - z_drift * 0.7f, 13.0f, 5, ui::FG_MUTED, 225);
            draw_z_glyph(layer, rx + 72.0f, ly - 114.0f - z_drift, 17.0f, 6, ui::SEMANTIC_INFO, 235);
            break;
        }

        case Expression::Music: {
            const float beat = std::sin(time_s * 7.2f);
            const float bob_y = -std::fabs(beat) * 8.0f;
            const float sway_x = beat * 8.0f;
            draw_rim(-170.0f + sway_x, -10.0f + sway_x, ui::SEMANTIC_PURPLE, 7, LV_OPA_COVER);
            const float ly = by - 6.0f + bob_y;
            draw_arc(layer, lx - 4.0f + sway_x, ly + 14.0f, 40.0f, 192.0f, 332.0f, 19, ui::FG_PRIMARY);
            draw_arc(layer, rx + 4.0f + sway_x, ly + 6.0f, 40.0f, 208.0f, 348.0f, 19, ui::FG_PRIMARY);
            draw_blush(layer, lx - 18.0f + sway_x, rx + 18.0f + sway_x, ly + 42.0f, 48.0f, 22.0f, ui::SEMANTIC_PURPLE, 80);
            // Bobbing music notes
            draw_music_note(layer, rx + 48.0f, ly - 64.0f - beat * 7.0f, 1.15f, ui::SEMANTIC_PURPLE);
            draw_music_note(layer, lx - 54.0f, ly - 44.0f + beat * 7.0f, 0.88f, ui::ACCENT_PRIMARY);
            // 9 purple/lime equalizer bars
            constexpr int n_eq = 9;
            constexpr float bw = 8.0f;
            constexpr float bgap = 9.0f;
            const float start_x = CX - (n_eq * bw + (n_eq - 1) * bgap) * 0.5f + bw * 0.5f;
            for (int i = 0; i < n_eq; ++i) {
                const float v = std::clamp(bars[i], 0.14f, 1.0f);
                const float bh = 12.0f + v * 46.0f;
                const uint32_t col = (i % 2 == 0) ? ui::SEMANTIC_PURPLE : ui::ACCENT_PRIMARY;
                draw_pill(layer, start_x + static_cast<float>(i) * (bw + bgap), 344.0f, bw, bh, col);
            }
            break;
        }

        case Expression::Love: {
            const float beat = 1.0f + 0.10f * std::pow(std::max(0.0f, std::sin(time_s * 5.2f)), 2.0f);
            draw_rim(-145.0f, -35.0f, ui::SEMANTIC_DANGER, 6, 155);
            const float ly = by + 2.0f;
            draw_heart(layer, lx, ly, 82.0f * beat, ui::SEMANTIC_DANGER);
            draw_heart(layer, rx, ly, 82.0f * beat, ui::SEMANTIC_DANGER);
            // Glossy catchlight dots
            draw_circle(layer, lx - 15.0f * beat, ly - 15.0f * beat, 6.5f * beat, HEART_GLINT, 210);
            draw_circle(layer, rx - 15.0f * beat, ly - 15.0f * beat, 6.5f * beat, HEART_GLINT, 210);
            // Floating mini heart above center
            const float hfloat = std::sin(time_s * 3.6f) * 6.0f;
            draw_heart(layer, CX, 134.0f + hfloat, 28.0f, HEART_MINI);
            draw_blush(layer, lx - 18.0f, rx + 18.0f, ly + 56.0f, 52.0f, 24.0f, BLUSH_COLOR, 92);
            break;
        }

        case Expression::Dizzy: {
            const float ly = by + 2.0f;
            const float spin = time_s * 240.0f;
            draw_spiral(layer, lx, ly, 42.0f, 9, ui::FG_PRIMARY, spin);
            draw_spiral(layer, rx, ly, 42.0f, 9, ui::FG_PRIMARY, 180.0f - spin);
            // Orbiting stars above
            const float ox = std::cos(time_s * 4.5f) * 44.0f;
            const float oy = std::sin(time_s * 4.5f) * 9.0f;
            draw_star4(layer, CX - ox, 132.0f + oy, 13.0f, 4.5f, ui::SEMANTIC_WARN, spin * 0.5f);
            draw_star4(layer, CX + ox, 132.0f - oy, 15.0f, 5.0f, ui::ACCENT_PRIMARY, -spin * 0.5f);
            // Wavy dizzy mouth (12 segments)
            constexpr int segs = 12;
            float px = CX - 32.0f;
            float py = ly + 76.0f;
            for (int i = 1; i <= segs; ++i) {
                const float t = static_cast<float>(i) / static_cast<float>(segs);
                const float nx = CX - 32.0f + 64.0f * t;
                const float ny = ly + 76.0f + 8.0f * std::sin(t * 3.0f * PI + time_s * 7.0f);
                draw_line(layer, px, py, nx, ny, 6, ui::FG_MUTED);
                px = nx;
                py = ny;
            }
            break;
        }

        case Expression::Count:
            break;
        }
    }
};

const FaceInfo &info(Expression expr)
{
    const size_t idx = static_cast<size_t>(expr);
    return kFaces[idx < kFaces.size() ? idx : 0];
}

std::optional<Expression> from_name(std::string_view name)
{
    for (const auto &f : kFaces) {
        if (name == f.key) {
            return f.id;
        }
    }
    return std::nullopt;
}

FaceWidget::FaceWidget(lv_obj_t *parent)
{
    canvas_ = ui::pane(parent);
    state_ = new State{};
    state_->owner = this;
    state_->obj = canvas_;
    state_->last_tick_ms = lv_tick_get();
    state_->bars.fill(0.25f);
    state_->target_bars.fill(0.25f);

    lv_obj_set_user_data(canvas_, state_);

    lv_obj_add_event_cb(canvas_, [](lv_event_t *event) {
        auto *st = static_cast<State *>(lv_event_get_user_data(event));
        if (!st) return;
        st->render(lv_event_get_layer(event));
    }, LV_EVENT_DRAW_MAIN, state_);

    state_->timer = lv_timer_create([](lv_timer_t *timer) {
        auto *st = static_cast<State *>(lv_timer_get_user_data(timer));
        if (!st || !st->obj || !lv_obj_is_visible(st->obj)) return;
        const uint32_t now = lv_tick_get();
        const uint32_t elapsed = now - st->last_tick_ms;
        st->last_tick_ms = now;
        const float dt = std::clamp(static_cast<float>(elapsed) * 0.001f, 0.008f, 0.080f);
        st->step(dt);
    }, 33, state_);

    lv_obj_add_event_cb(canvas_, [](lv_event_t *event) {
        auto *st = static_cast<State *>(lv_event_get_user_data(event));
        if (!st) return;
        if (st->owner) {
            st->owner->canvas_ = nullptr;
            st->owner->state_ = nullptr;
            st->owner = nullptr;
        }
        if (st->timer) {
            lv_timer_delete(st->timer);
            st->timer = nullptr;
        }
        st->obj = nullptr;
        delete st;
    }, LV_EVENT_DELETE, state_);
}

FaceWidget::~FaceWidget()
{
    if (canvas_) lv_obj_delete(canvas_);
}

Expression FaceWidget::expression() const
{
    return state_ ? state_->expr : Expression::Idle;
}

void FaceWidget::set_expression(Expression expr)
{
    if (!state_ || expr >= Expression::Count) return;
    if (state_->expr != expr) {
        state_->reset_for_expression(expr);
    }
}

void FaceWidget::next_expression()
{
    if (!state_) return;
    const size_t next = (static_cast<size_t>(state_->expr) + 1u) % EXPRESSION_COUNT;
    state_->reset_for_expression(static_cast<Expression>(next));
}

void FaceWidget::prev_expression()
{
    if (!state_) return;
    const size_t cur = static_cast<size_t>(state_->expr);
    const size_t prev = (cur + EXPRESSION_COUNT - 1u) % EXPRESSION_COUNT;
    state_->reset_for_expression(static_cast<Expression>(prev));
}

void FaceWidget::set_gaze(int x, int y)
{
    if (!state_) return;
    state_->target_gaze_x = static_cast<float>(std::clamp(x, -100, 100)) * 0.01f;
    state_->target_gaze_y = static_cast<float>(std::clamp(y, -100, 100)) * 0.01f;
}

void FaceWidget::set_audio_level(int level)
{
    if (!state_) return;
    state_->target_audio = static_cast<float>(std::clamp(level, 0, 100)) * 0.01f;
}

void FaceWidget::set_bars(const uint8_t *bars, size_t count)
{
    if (!state_) return;
    if (!bars || count == 0) {
        state_->has_external_bars = false;
        return;
    }
    state_->has_external_bars = true;
    for (size_t i = 0; i < state_->target_bars.size(); ++i) {
        const size_t src = (i * count) / state_->target_bars.size();
        state_->target_bars[i] = static_cast<float>(std::min<uint8_t>(bars[src], 100u)) * 0.01f;
    }
}

void FaceWidget::set_auto_blink(bool enabled)
{
    if (!state_) return;
    state_->auto_blink = enabled;
}

void FaceWidget::trigger_blink()
{
    if (!state_) return;
    state_->blink_phase = 0.0f;
}

} // namespace watch::expr
