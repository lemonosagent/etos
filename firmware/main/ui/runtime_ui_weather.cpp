#include "runtime_ui_internal.hpp"
#include "graphics_psram.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <memory>
#include <optional>
#include <string>
#include <string_view>

#include "src/misc/cache/instance/lv_image_cache.h"
#if LV_USE_SNAPSHOT
#include "src/core/lv_refr_private.h"
#include "src/display/lv_display_private.h"
#endif

namespace watch::ui {
namespace {

constexpr float kPi = 3.14159265358979323846f;

enum class WeatherKind : uint8_t {
    Sunny,
    ClearNight,
    PartlyCloudyDay,
    PartlyCloudyNight,
    Overcast,
    Rain,
    HeavyRain,
    Thunder,
    Snow,
    Fog,
    Sand,
};

int parse_weather_code(std::string_view code, int fallback = 0) noexcept
{
    int n = 0;
    const char *p = code.data();
    const char *end = p + code.size();
    while (p < end && (*p == ' ' || *p == '\t')) ++p;
    bool neg = false;
    if (p < end && (*p == '-' || *p == '+')) {
        neg = (*p == '-');
        ++p;
    }
    bool any = false;
    while (p < end && *p >= '0' && *p <= '9') {
        any = true;
        if (n < 100000) n = n * 10 + (*p - '0');
        ++p;
    }
    return any ? (neg ? -n : n) : fallback;
}

WeatherKind classify_weather(std::string_view code) noexcept
{
    if (code.empty()) return WeatherKind::PartlyCloudyDay;
    const int n = parse_weather_code(code, 0);
    if (n == 100) return WeatherKind::Sunny;
    if (n == 150) return WeatherKind::ClearNight;
    if (n == 101 || n == 102 || n == 103) return WeatherKind::PartlyCloudyDay;
    if (n == 151 || n == 152 || n == 153) return WeatherKind::PartlyCloudyNight;
    if (n == 104) return WeatherKind::Overcast;
    if (n == 302 || n == 303 || n == 304) return WeatherKind::Thunder;
    if ((n >= 306 && n <= 318) || n == 351) return WeatherKind::HeavyRain;
    if (n >= 300 && n <= 399) return WeatherKind::Rain;
    if (n >= 400 && n <= 499) return WeatherKind::Snow;
    if (n >= 503 && n <= 508) return WeatherKind::Sand;
    if (n >= 500 && n <= 515) return WeatherKind::Fog;
    return WeatherKind::PartlyCloudyDay;
}

int round_draw_coord(float value)
{
    // A snapshot may be captured left of the screen. Keep half-pixel ties
    // consistent when the same icon is translated back into view.
    return static_cast<int>(std::floor(value + 0.5f));
}

void draw_circle(lv_layer_t *layer, float cx, float cy, float r, uint32_t hex, lv_opa_t opa = LV_OPA_COVER)
{
    if (r < 0.8f || opa <= LV_OPA_MIN) return;
    lv_draw_rect_dsc_t d;
    lv_draw_rect_dsc_init(&d);
    d.bg_color = lv_color_hex(hex);
    d.bg_opa = opa;
    d.radius = LV_RADIUS_CIRCLE;
    const int x1 = round_draw_coord(cx - r);
    const int y1 = round_draw_coord(cy - r);
    const int x2 = std::max(x1, round_draw_coord(cx + r) - 1);
    const int y2 = std::max(y1, round_draw_coord(cy + r) - 1);
    lv_area_t a{x1, y1, x2, y2};
    lv_draw_rect(layer, &d, &a);
}

void draw_pill(lv_layer_t *layer, float x1, float y1, float x2, float y2, uint32_t hex, lv_opa_t opa = LV_OPA_COVER)
{
    lv_draw_rect_dsc_t d;
    lv_draw_rect_dsc_init(&d);
    d.bg_color = lv_color_hex(hex);
    d.bg_opa = opa;
    d.radius = LV_RADIUS_CIRCLE;
    lv_area_t a{
        round_draw_coord(x1),
        round_draw_coord(y1),
        round_draw_coord(x2),
        round_draw_coord(y2),
    };
    lv_draw_rect(layer, &d, &a);
}

void draw_line(lv_layer_t *layer, float x1, float y1, float x2, float y2, float width, uint32_t hex,
               lv_opa_t opa = LV_OPA_COVER)
{
    lv_draw_line_dsc_t d;
    lv_draw_line_dsc_init(&d);
    // LVGL's software line renderer truncates endpoints toward zero.
    // Floor them first so an off-screen snapshot uses the same pixels.
    d.p1 = {static_cast<lv_value_precise_t>(std::floor(x1)), static_cast<lv_value_precise_t>(std::floor(y1))};
    d.p2 = {static_cast<lv_value_precise_t>(std::floor(x2)), static_cast<lv_value_precise_t>(std::floor(y2))};
    d.width = std::max(1, static_cast<int>(std::lround(width)));
    d.color = lv_color_hex(hex);
    d.opa = opa;
    d.round_start = 1;
    d.round_end = 1;
    lv_draw_line(layer, &d);
}

void draw_sun_anim(lv_layer_t *layer, float cx, float cy, float r, bool rays, float phase)
{
    const float pulse = 0.5f + 0.5f * std::sin(phase * 2.0f * kPi);
    draw_circle(layer, cx, cy, r * (1.36f + 0.14f * pulse), 0xFF9E2C,
                static_cast<lv_opa_t>(38 + static_cast<int>(26 * pulse)));
    if (rays) {
        const float r1 = r * 1.28f;
        const float r2 = r * (1.62f + 0.10f * pulse);
        const float lw = std::max(1.8f, r * 0.20f);
        const float rot = phase * (kPi * 0.25f);
        for (int i = 0; i < 8; ++i) {
            const float rad = rot + static_cast<float>(i) * (kPi * 0.25f);
            draw_line(layer,
                      cx + r1 * std::cos(rad), cy + r1 * std::sin(rad),
                      cx + r2 * std::cos(rad), cy + r2 * std::sin(rad),
                      lw, 0xFFBE3B, LV_OPA_COVER);
        }
    }
    draw_circle(layer, cx, cy, r, 0xFF8C14, LV_OPA_COVER);
    draw_circle(layer, cx - r * 0.14f, cy - r * 0.14f, r * 0.64f, 0xFFB830, LV_OPA_80);
}

void draw_moon_anim(lv_layer_t *layer, float cx, float cy, float r, uint32_t cutout_bg, float phase)
{
    const float t1 = 0.5f + 0.5f * std::sin(phase * 2.0f * kPi);
    const float t2 = 0.5f + 0.5f * std::sin((phase + 0.35f) * 2.0f * kPi);
    const float bob = std::sin(phase * 2.0f * kPi) * r * 0.08f;
    draw_circle(layer, cx, cy + bob, r * 1.34f, 0xFFE58F, LV_OPA_20);
    draw_circle(layer, cx, cy + bob, r, 0xFFE8A3, LV_OPA_COVER);
    draw_circle(layer, cx + r * 0.42f, cy + bob - r * 0.22f, r * 0.84f, cutout_bg, LV_OPA_COVER);
    draw_circle(layer, cx + r * 0.88f, cy - r * 0.64f, std::max(1.3f, r * (0.11f + 0.06f * t1)),
                0xFFF3C4, static_cast<lv_opa_t>(110 + static_cast<int>(145 * t1)));
    draw_circle(layer, cx + r * 1.16f, cy + r * 0.06f, std::max(1.1f, r * (0.09f + 0.05f * t2)),
                0xB8D8FF, static_cast<lv_opa_t>(90 + static_cast<int>(165 * t2)));
}

void draw_cloud_puffy(lv_layer_t *layer, float cx, float cy, float w, uint32_t main_col, uint32_t shade_col)
{
    const float h = w * 0.46f;
    // Soft underside shadow
    draw_pill(layer, cx - w * 0.46f, cy + h * 0.06f, cx + w * 0.46f, cy + h * 0.58f, shade_col);
    // Plump rounded cloud puffs (matching the iconic minimal smartwatch style)
    draw_circle(layer, cx - w * 0.25f, cy + h * 0.08f, w * 0.23f, main_col);
    draw_circle(layer, cx + w * 0.24f, cy + h * 0.12f, w * 0.21f, main_col);
    draw_circle(layer, cx - w * 0.01f, cy - h * 0.12f, w * 0.28f, main_col);
    draw_pill(layer, cx - w * 0.44f, cy + h * 0.04f, cx + w * 0.44f, cy + h * 0.50f, main_col);
}

void draw_raindrop(lv_layer_t *layer, float x, float y, float s, lv_opa_t opa)
{
    if (opa <= LV_OPA_MIN) return;
    const float lw = std::max(2.2f, s * 0.062f);
    draw_line(layer, x, y, x - s * 0.045f, y + s * 0.095f, lw, 0x22B8FF, opa);
    draw_circle(layer, x - s * 0.045f, y + s * 0.095f, lw * 0.55f, 0x5CD6FF, opa);
}

} // namespace

static void draw_weather_icon_frame(lv_layer_t *layer, float cx, float cy, float size,
                                    std::string_view code, float phase, uint32_t background)
{
    const WeatherKind kind = classify_weather(code);
    const int n = code.empty() ? 101 : parse_weather_code(code, 101);
    const float s = size;
    const float p = phase - std::floor(phase);
    const float bob = std::sin(p * 2.0f * kPi) * s * 0.024f;
    const float sway = std::cos(p * 2.0f * kPi) * s * 0.014f;

    switch (kind) {
    case WeatherKind::Sunny:
        draw_sun_anim(layer, cx, cy, s * 0.25f, true, p);
        break;
    case WeatherKind::ClearNight:
        draw_moon_anim(layer, cx - s * 0.04f, cy + s * 0.02f, s * 0.28f, background, p);
        break;
    case WeatherKind::PartlyCloudyDay:
        // Iconic warm orange sun peeking top-left behind plump white cloud (matches reference photo!)
        draw_sun_anim(layer, cx - s * 0.22f, cy - s * 0.16f, s * 0.17f, false, p);
        draw_cloud_puffy(layer, cx + s * 0.03f + sway, cy + s * 0.06f + bob, s * 0.78f, 0xEFF3F8, 0xC8D1DC);
        break;
    case WeatherKind::PartlyCloudyNight:
        draw_moon_anim(layer, cx - s * 0.20f, cy - s * 0.18f, s * 0.18f, background, p);
        draw_cloud_puffy(layer, cx + s * 0.04f + sway, cy + s * 0.08f + bob, s * 0.76f, 0xD8E1EC, 0x9AA9BC);
        break;
    case WeatherKind::Overcast:
        draw_cloud_puffy(layer, cx + s * 0.12f - sway, cy - s * 0.10f - bob * 0.5f, s * 0.62f, 0x94A3B8, 0x64748B);
        draw_cloud_puffy(layer, cx - s * 0.06f + sway, cy + s * 0.10f + bob, s * 0.76f, 0xE8EEF5, 0xC1CCD9);
        break;
    case WeatherKind::Rain:
    case WeatherKind::HeavyRain: {
        const bool sun_shower = (kind == WeatherKind::Rain && (n == 300 || n == 301 || n == 305 || n == 350));
        if (sun_shower) {
            draw_sun_anim(layer, cx - s * 0.22f, cy - s * 0.22f, s * 0.165f, false, p);
        }
        draw_cloud_puffy(layer, cx + (sun_shower ? s * 0.03f : 0.0f) + sway * 0.7f,
                         cy - s * 0.08f + bob, s * 0.78f,
                         kind == WeatherKind::HeavyRain ? 0xD5DEE8 : 0xEFF3F8,
                         kind == WeatherKind::HeavyRain ? 0x9AA9BC : 0xC5CFD9);
        const int drops = kind == WeatherKind::HeavyRain ? 4 : 3;
        for (int i = 0; i < drops; ++i) {
            const float col = drops == 3 ? (static_cast<float>(i) - 1.0f) * 0.19f
                                         : (static_cast<float>(i) - 1.5f) * 0.16f;
            const float stagger = static_cast<float>(i) * (drops == 3 ? 0.33f : 0.25f);
            float f = p * 2.0f + stagger;
            f -= std::floor(f);
            // Smooth fade-in from cloud underside, fall downward, fade-out near bottom
            const float fade = (f < 0.18f) ? (f / 0.18f) : (f > 0.76f ? (1.0f - f) / 0.24f : 1.0f);
            const lv_opa_t opa = static_cast<lv_opa_t>(std::clamp(fade, 0.0f, 1.0f) * 255.0f);
            const float dx = cx + s * col - f * s * 0.06f;
            const float dy = cy + s * (0.14f + f * 0.22f);
            draw_raindrop(layer, dx, dy, s, opa);
        }
        break;
    }
    case WeatherKind::Thunder: {
        const float rumble = std::sin(p * 6.0f * kPi) * s * 0.012f;
        draw_cloud_puffy(layer, cx + rumble, cy - s * 0.10f + bob * 0.6f, s * 0.76f, 0xB6C2D0, 0x7A899D);
        // Periodic bright flash on the lightning bolt
        const bool flash = (p > 0.12f && p < 0.24f) || (p > 0.28f && p < 0.36f) || (p > 0.70f && p < 0.80f);
        const uint32_t bolt_col = flash ? 0xFFF29C : 0xFFCA3A;
        const lv_opa_t bolt_opa = flash ? LV_OPA_COVER : LV_OPA_80;
        const float lw = std::max(2.0f, s * 0.062f);
        draw_line(layer, cx + s * 0.03f, cy + s * 0.08f, cx - s * 0.09f, cy + s * 0.24f, lw, bolt_col, bolt_opa);
        draw_line(layer, cx - s * 0.09f, cy + s * 0.24f, cx + s * 0.04f, cy + s * 0.24f, lw, bolt_col, bolt_opa);
        draw_line(layer, cx + s * 0.04f, cy + s * 0.24f, cx - s * 0.06f, cy + s * 0.40f, lw, flash ? 0xFFFFFF : 0xFF9F1C, bolt_opa);
        for (int i = 0; i < 2; ++i) {
            float f = p * 2.0f + static_cast<float>(i) * 0.5f;
            f -= std::floor(f);
            const float fade = (f < 0.2f) ? (f / 0.2f) : (f > 0.78f ? (1.0f - f) / 0.22f : 1.0f);
            const float col = (i == 0 ? -0.24f : 0.24f);
            draw_raindrop(layer, cx + s * col - f * s * 0.05f, cy + s * (0.14f + f * 0.20f),
                          s * 0.9f, static_cast<lv_opa_t>(std::clamp(fade, 0.0f, 1.0f) * 235.0f));
        }
        break;
    }
    case WeatherKind::Snow: {
        draw_cloud_puffy(layer, cx + sway * 0.7f, cy - s * 0.08f + bob, s * 0.76f, 0xEFF4FA, 0xC6D4E4);
        const float r = std::max(1.8f, s * 0.046f);
        for (int i = 0; i < 4; ++i) {
            float f = p + static_cast<float>(i) * 0.25f;
            f -= std::floor(f);
            const float fade = (f < 0.16f) ? (f / 0.16f) : (f > 0.76f ? (1.0f - f) / 0.24f : 1.0f);
            const lv_opa_t opa = static_cast<lv_opa_t>(std::clamp(fade, 0.0f, 1.0f) * 255.0f);
            const float base_x = (static_cast<float>(i) - 1.5f) * 0.17f;
            const float flutter = std::sin((f * 2.0f + static_cast<float>(i) * 0.4f) * kPi) * s * 0.04f;
            draw_circle(layer, cx + s * base_x + flutter, cy + s * (0.14f + f * 0.25f),
                        r, (i % 2 == 0) ? 0xBAE6FD : 0xFFFFFF, opa);
        }
        break;
    }
    case WeatherKind::Fog:
    case WeatherKind::Sand: {
        const uint32_t bar_col = kind == WeatherKind::Sand ? 0xE0A868 : 0xA8B8C8;
        draw_cloud_puffy(layer, cx + sway * 0.6f, cy - s * 0.12f + bob * 0.5f, s * 0.70f, 0xDCE4EE, 0xA6B4C4);
        const float lw = std::max(2.0f, s * 0.058f);
        const float d0 = std::sin(p * 2.0f * kPi) * s * 0.045f;
        const float d1 = std::sin((p + 0.33f) * 2.0f * kPi) * s * 0.045f;
        const float d2 = std::sin((p + 0.66f) * 2.0f * kPi) * s * 0.045f;
        draw_line(layer, cx - s * 0.26f + d0, cy + s * 0.16f, cx + s * 0.26f + d0, cy + s * 0.16f, lw, bar_col, LV_OPA_90);
        draw_line(layer, cx - s * 0.20f + d1, cy + s * 0.27f, cx + s * 0.22f + d1, cy + s * 0.27f, lw, bar_col, LV_OPA_70);
        draw_line(layer, cx - s * 0.22f + d2, cy + s * 0.38f, cx + s * 0.16f + d2, cy + s * 0.38f, lw, bar_col, LV_OPA_50);
        break;
    }
    }
}

void draw_weather_icon_animated(lv_layer_t *layer, float cx, float cy, float size, std::string_view code, float phase)
{
    draw_weather_icon_frame(layer, cx, cy, size, code, phase, BG_CANVAS);
}

void draw_weather_icon(lv_layer_t *layer, float cx, float cy, float size, std::string_view code, uint32_t background)
{
    draw_weather_icon_frame(layer, cx, cy, size, code, 0.25f, background);
}

} // namespace watch::ui

namespace watch {
using namespace runtime_ui_detail;

namespace {

constexpr int kW = ui::SCREEN_SIZE;
constexpr int kH = ui::SCREEN_SIZE;
constexpr float kCx = 233.0f;
constexpr float kCy = 233.0f;
constexpr float kPi = 3.14159265358979323846f;

struct Rgb {
    float r, g, b;
};

Rgb hex_rgb(uint32_t hex)
{
    return {
        static_cast<float>((hex >> 16) & 0xFF),
        static_cast<float>((hex >> 8) & 0xFF),
        static_cast<float>(hex & 0xFF),
    };
}

Rgb lerp_rgb(const Rgb &a, const Rgb &b, float t)
{
    t = std::clamp(t, 0.0f, 1.0f);
    return {a.r + (b.r - a.r) * t, a.g + (b.g - a.g) * t, a.b + (b.b - a.b) * t};
}

Rgb temp_grad(float t)
{
    t = std::clamp(t, 0.0f, 1.0f);
    if (t < 0.34f) return lerp_rgb(hex_rgb(0x42B6FF), hex_rgb(0x7DE3C6), t / 0.34f);
    if (t < 0.68f) return lerp_rgb(hex_rgb(0x7DE3C6), hex_rgb(0xF6C85F), (t - 0.34f) / 0.34f);
    return lerp_rgb(hex_rgb(0xF6C85F), hex_rgb(0xEC7B32), (t - 0.68f) / 0.32f);
}

Rgb uv_grad(float t)
{
    t = std::clamp(t, 0.0f, 1.0f);
    if (t < 0.25f) return lerp_rgb(hex_rgb(0x4ADE80), hex_rgb(0xFACC15), t / 0.25f);
    if (t < 0.55f) return lerp_rgb(hex_rgb(0xFACC15), hex_rgb(0xFB923C), (t - 0.25f) / 0.30f);
    if (t < 0.80f) return lerp_rgb(hex_rgb(0xFB923C), hex_rgb(0xF87171), (t - 0.55f) / 0.25f);
    return lerp_rgb(hex_rgb(0xF87171), hex_rgb(0xC084FC), (t - 0.80f) / 0.20f);
}

// RGB565 matches the display draw buffers, allowing LVGL to copy opaque rows directly.
struct BitmapPage {
    static constexpr int rows_per_band = 64;
    static constexpr int stride = kW * sizeof(uint16_t);

    struct Band {
        lv_image_dsc_t image{};
        uint8_t *pixels = nullptr;
    };
    std::array<Band, (kH + rows_per_band - 1) / rows_per_band> bands{};

    explicit BitmapPage(ui::PsramUse use = ui::PsramUse::Content)
    {
        int y = 0;
        for (auto &band : bands) {
            const int height = std::min(rows_per_band, kH - y);
            const uint32_t bytes = height * stride;
            band.pixels = ui::allocate_graphics_psram(bytes, "weather bitmap band", use);
            if (!band.pixels) {
                release();
                return;
            }
            std::memset(band.pixels, 0, bytes);
            band.image.header.magic = LV_IMAGE_HEADER_MAGIC;
            band.image.header.cf = LV_COLOR_FORMAT_RGB565;
            band.image.header.w = kW;
            band.image.header.h = height;
            band.image.header.stride = stride;
            band.image.data_size = bytes;
            band.image.data = band.pixels;
            y += height;
        }
    }

    BitmapPage(const BitmapPage &) = delete;
    BitmapPage &operator=(const BitmapPage &) = delete;
    ~BitmapPage() { release(); }
    bool ready() const { return bands.back().pixels != nullptr; }

    void release()
    {
        for (auto &band : bands) {
            if (!band.pixels) continue;
            lv_image_cache_drop(&band.image);
            std::free(band.pixels);
            band = {};
        }
    }

    inline void blend_px(int x, int y, const Rgb &c, float a)
    {
        if (a <= 0.004f || x < 0 || y < 0 || x >= kW || y >= kH) return;
        auto *pixels = reinterpret_cast<uint16_t *>(bands[y / rows_per_band].pixels);
        uint16_t &dst = pixels[(y % rows_per_band) * kW + x];
        if (a >= 0.996f) {
            const uint32_t r = static_cast<uint32_t>(std::clamp(c.r, 0.0f, 255.0f));
            const uint32_t g = static_cast<uint32_t>(std::clamp(c.g, 0.0f, 255.0f));
            const uint32_t b = static_cast<uint32_t>(std::clamp(c.b, 0.0f, 255.0f));
            dst = static_cast<uint16_t>(((r & 0xF8u) << 8) | ((g & 0xFCu) << 3) | (b >> 3));
            return;
        }
        const uint16_t v = dst;
        const float dr = static_cast<float>((v >> 8) & 0xF8u);
        const float dg = static_cast<float>((v >> 3) & 0xFCu);
        const float db = static_cast<float>((v << 3) & 0xF8u);
        const float ia = 1.0f - a;
        const uint32_t r = static_cast<uint32_t>(std::clamp(dr * ia + c.r * a, 0.0f, 255.0f));
        const uint32_t g = static_cast<uint32_t>(std::clamp(dg * ia + c.g * a, 0.0f, 255.0f));
        const uint32_t b = static_cast<uint32_t>(std::clamp(db * ia + c.b * a, 0.0f, 255.0f));
        dst = static_cast<uint16_t>(((r & 0xF8u) << 8) | ((g & 0xFCu) << 3) | (b >> 3));
    }

    void fill_disc(float cx, float cy, float r, const Rgb &c, float alpha = 1.0f)
    {
        const int x0 = std::max(0, static_cast<int>(std::floor(cx - r - 1.5f)));
        const int y0 = std::max(0, static_cast<int>(std::floor(cy - r - 1.5f)));
        const int x1 = std::min(kW - 1, static_cast<int>(std::ceil(cx + r + 1.5f)));
        const int y1 = std::min(kH - 1, static_cast<int>(std::ceil(cy + r + 1.5f)));
        for (int y = y0; y <= y1; ++y) {
            const float dy = static_cast<float>(y) + 0.5f - cy;
            for (int x = x0; x <= x1; ++x) {
                const float dx = static_cast<float>(x) + 0.5f - cx;
                const float d = std::sqrt(dx * dx + dy * dy);
                const float cov = std::clamp(r + 0.6f - d, 0.0f, 1.0f);
                if (cov > 0.0f) blend_px(x, y, c, cov * alpha);
            }
        }
    }

    void fill_glow(float cx, float cy, float r, const Rgb &c, float peak_alpha)
    {
        const int x0 = std::max(0, static_cast<int>(std::floor(cx - r)));
        const int y0 = std::max(0, static_cast<int>(std::floor(cy - r)));
        const int x1 = std::min(kW - 1, static_cast<int>(std::ceil(cx + r)));
        const int y1 = std::min(kH - 1, static_cast<int>(std::ceil(cy + r)));
        const float inv_r = 1.0f / std::max(1.0f, r);
        for (int y = y0; y <= y1; ++y) {
            const float dy = static_cast<float>(y) + 0.5f - cy;
            for (int x = x0; x <= x1; ++x) {
                const float dx = static_cast<float>(x) + 0.5f - cx;
                const float n = std::sqrt(dx * dx + dy * dy) * inv_r;
                if (n < 1.0f) {
                    const float falloff = (1.0f - n) * (1.0f - n);
                    blend_px(x, y, c, falloff * peak_alpha);
                }
            }
        }
    }

    void draw_capsule(float x1, float y1, float x2, float y2, float r, const Rgb &c, float alpha = 1.0f)
    {
        const int bx0 = std::max(0, static_cast<int>(std::floor(std::min(x1, x2) - r - 1.5f)));
        const int by0 = std::max(0, static_cast<int>(std::floor(std::min(y1, y2) - r - 1.5f)));
        const int bx1 = std::min(kW - 1, static_cast<int>(std::ceil(std::max(x1, x2) + r + 1.5f)));
        const int by1 = std::min(kH - 1, static_cast<int>(std::ceil(std::max(y1, y2) + r + 1.5f)));
        const float vx = x2 - x1, vy = y2 - y1;
        const float len2 = vx * vx + vy * vy;
        for (int y = by0; y <= by1; ++y) {
            const float py = static_cast<float>(y) + 0.5f;
            for (int x = bx0; x <= bx1; ++x) {
                const float px = static_cast<float>(x) + 0.5f;
                float t = len2 > 1e-4f ? ((px - x1) * vx + (py - y1) * vy) / len2 : 0.0f;
                t = std::clamp(t, 0.0f, 1.0f);
                const float dx = px - (x1 + vx * t);
                const float dy = py - (y1 + vy * t);
                const float d = std::sqrt(dx * dx + dy * dy);
                const float cov = std::clamp(r + 0.6f - d, 0.0f, 1.0f);
                if (cov > 0.0f) blend_px(x, y, c, cov * alpha);
            }
        }
    }

    // Exact centerline-radius arc (angle in degrees: 0=right, 90=down, 180=left, 270=top; sweep > 0 clockwise).
    template <typename ColorFn>
    void draw_grad_arc(float cx, float cy, float radius, float thickness,
                       float start_deg, float sweep_deg, ColorFn &&color_at,
                       float alpha = 1.0f, bool round_caps = true)
    {
        if (sweep_deg <= 0.1f) return;
        const float half_w = thickness * 0.5f;
        const float r_in = radius - half_w;
        const float r_out = radius + half_w;
        const float pad = half_w + 2.0f;
        const int x0 = std::max(0, static_cast<int>(std::floor(cx - radius - pad)));
        const int y0 = std::max(0, static_cast<int>(std::floor(cy - radius - pad)));
        const int x1 = std::min(kW - 1, static_cast<int>(std::ceil(cx + radius + pad)));
        const int y1 = std::min(kH - 1, static_cast<int>(std::ceil(cy + radius + pad)));
        const float r_in2 = std::max(0.0f, (r_in - 1.5f) * (r_in - 1.5f));
        const float r_out2 = (r_out + 1.5f) * (r_out + 1.5f);
        const bool full = sweep_deg >= 359.5f;
        const float s0_rad = start_deg * (kPi / 180.0f);
        const float s1_rad = (start_deg + sweep_deg) * (kPi / 180.0f);
        const float cap0x = cx + radius * std::cos(s0_rad), cap0y = cy + radius * std::sin(s0_rad);
        const float cap1x = cx + radius * std::cos(s1_rad), cap1y = cy + radius * std::sin(s1_rad);
        const float norm_start = std::fmod(std::fmod(start_deg, 360.0f) + 360.0f, 360.0f);

        for (int y = y0; y <= y1; ++y) {
            const float dy = static_cast<float>(y) + 0.5f - cy;
            const float dy2 = dy * dy;
            for (int x = x0; x <= x1; ++x) {
                const float dx = static_cast<float>(x) + 0.5f - cx;
                const float d2 = dx * dx + dy2;
                if (d2 < r_in2 || d2 > r_out2) continue;
                float ang = std::atan2(dy, dx) * (180.0f / kPi);
                if (ang < 0.0f) ang += 360.0f;
                float rel = ang - norm_start;
                if (rel < 0.0f) rel += 360.0f;

                float cov = 0.0f;
                float t = 0.0f;
                if (full || rel <= sweep_deg) {
                    const float dist = std::sqrt(d2);
                    const float radial_dist = std::abs(dist - radius);
                    cov = std::clamp(half_w + 0.6f - radial_dist, 0.0f, 1.0f);
                    t = std::clamp(rel / std::max(1.0f, sweep_deg), 0.0f, 1.0f);
                } else if (round_caps) {
                    const float px = static_cast<float>(x) + 0.5f;
                    const float py = static_cast<float>(y) + 0.5f;
                    const float c0 = std::hypot(px - cap0x, py - cap0y);
                    const float c1 = std::hypot(px - cap1x, py - cap1y);
                    if (c0 < half_w + 0.8f) {
                        cov = std::clamp(half_w + 0.6f - c0, 0.0f, 1.0f);
                        t = 0.0f;
                    } else if (c1 < half_w + 0.8f) {
                        cov = std::clamp(half_w + 0.6f - c1, 0.0f, 1.0f);
                        t = 1.0f;
                    }
                }
                if (cov > 0.0f) {
                    blend_px(x, y, color_at(t), cov * alpha);
                }
            }
        }
    }

    void draw_droplet_glyph(float cx, float cy)
    {
        fill_disc(cx, cy + 5.0f, 6.5f, hex_rgb(0x46B6FF));
        fill_disc(cx, cy - 0.5f, 4.4f, hex_rgb(0x46B6FF));
        fill_disc(cx, cy - 5.2f, 2.2f, hex_rgb(0x46B6FF));
        fill_disc(cx - 2.0f, cy + 4.5f, 1.6f, hex_rgb(0xC6ECFF), 0.85f);
    }

    void draw_mini_sun_glyph(float cx, float cy)
    {
        fill_disc(cx, cy, 4.2f, hex_rgb(0xFFC145));
        for (int i = 0; i < 8; ++i) {
            const float a = static_cast<float>(i) * (kPi * 0.25f);
            draw_capsule(cx + 6.4f * std::cos(a), cy + 6.4f * std::sin(a),
                         cx + 9.2f * std::cos(a), cy + 9.2f * std::sin(a), 1.0f, hex_rgb(0xFFC145));
        }
    }

    void draw_wind_glyph(float cx, float cy)
    {
        const Rgb col = hex_rgb(0x3AD8EC);
        draw_capsule(cx - 11.0f, cy - 4.5f, cx + 8.0f, cy - 4.5f, 1.2f, col);
        draw_capsule(cx + 4.5f, cy - 8.0f, cx + 9.0f, cy - 4.5f, 1.2f, col);
        draw_capsule(cx - 11.0f, cy + 1.0f, cx + 12.0f, cy + 1.0f, 1.2f, col);
        draw_capsule(cx + 7.5f, cy - 2.5f, cx + 12.0f, cy + 1.0f, 1.1f, col);
        draw_capsule(cx + 7.5f, cy + 4.5f, cx + 12.0f, cy + 1.0f, 1.1f, col);
        draw_capsule(cx - 11.0f, cy + 6.5f, cx + 4.5f, cy + 6.5f, 1.2f, col, 0.8f);
    }
};

std::pair<std::string, std::string> split_temp(const std::string &raw)
{
    size_t i = 0;
    if (i < raw.size() && (raw[i] == '-' || raw[i] == '+')) ++i;
    while (i < raw.size() && ((raw[i] >= '0' && raw[i] <= '9') || raw[i] == '.')) ++i;
    if (i == 0 || (i == 1 && (raw[0] == '-' || raw[0] == '+'))) {
        return {raw, ""};
    }
    return {raw.substr(0, i), raw.substr(i)};
}

std::optional<int> parse_first_int(const std::string &s)
{
    for (size_t i = 0; i < s.size(); ++i) {
        const char c = s[i];
        const bool digit = c >= '0' && c <= '9';
        const bool sign = (c == '-' || c == '+') && i + 1 < s.size() && s[i + 1] >= '0' && s[i + 1] <= '9';
        if (digit || sign) {
            char *end = nullptr;
            const long v = std::strtol(s.c_str() + i, &end, 10);
            if (end != s.c_str() + i) return static_cast<int>(v);
        }
    }
    return std::nullopt;
}

uint32_t accent_for_code(std::string_view code)
{
    if (code.empty()) return ui::SEMANTIC_INFO;
    const int n = std::atoi(std::string(code).c_str());
    if (n == 100 || (n >= 101 && n <= 103)) return ui::SEMANTIC_WARN;
    if (n >= 150 && n <= 153) return ui::SEMANTIC_PURPLE;
    if (n == 302 || n == 303 || n == 304) return ui::SEMANTIC_DANGER;
    if (n >= 400 && n <= 499) return 0x7DD3FC;
    if (n >= 503 && n <= 508) return 0xD4A373;
    if (n >= 500 && n <= 515) return ui::FG_MUTED;
    return ui::SEMANTIC_INFO;
}

struct WeatherIconState {
    std::string code;
    float size = 84.0f;
    bool halo = false;
    uint32_t accent = ui::SEMANTIC_INFO;
    uint32_t background = ui::BG_CANVAS;
};

void draw_weather_icon_cb(lv_event_t *event)
{
    const auto *st = static_cast<const WeatherIconState *>(lv_event_get_user_data(event));
    if (!st) return;
    auto *obj = static_cast<lv_obj_t *>(lv_event_get_target(event));
    auto *layer = lv_event_get_layer(event);
    lv_area_t coords{};
    lv_obj_get_coords(obj, &coords);
    const float cx = (coords.x1 + coords.x2) * 0.5f;
    const float cy = (coords.y1 + coords.y2) * 0.5f;
    if (st->halo) {
        lv_draw_rect_dsc_t bg;
        lv_draw_rect_dsc_init(&bg);
        bg.bg_color = lv_color_hex(ui::blend_hex(ui::BG_CANVAS, st->accent, 14));
        bg.bg_opa = LV_OPA_COVER;
        bg.radius = LV_RADIUS_CIRCLE;
        bg.border_width = 1;
        bg.border_color = lv_color_hex(ui::blend_hex(ui::STROKE_SUBTLE, st->accent, 25));
        bg.border_opa = LV_OPA_COVER;
        lv_draw_rect(layer, &bg, &coords);
    }
    ui::draw_weather_icon(layer, cx, cy, st->size, st->code, st->background);
}

lv_obj_t *make_weather_icon_widget(lv_obj_t *parent, int box_size, float icon_size,
                                   const std::string &code, bool halo, uint32_t accent,
                                   uint32_t background = ui::BG_CANVAS)
{
    auto st = std::make_unique<WeatherIconState>(WeatherIconState{code, icon_size, halo, accent, background});
    auto *box = ui::pane(parent);
    lv_obj_remove_flag(box, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_set_size(box, box_size, box_size);
    if (lv_obj_add_event_cb(box, [](lv_event_t *event) {
            delete static_cast<WeatherIconState *>(lv_event_get_user_data(event));
        }, LV_EVENT_DELETE, st.get())) {
        lv_obj_add_event_cb(box, draw_weather_icon_cb, LV_EVENT_DRAW_MAIN, st.get());
        st.release();
    }
    return box;
}

lv_obj_t *centered_label(lv_obj_t *parent, const char *text, const lv_font_t *font, uint32_t color,
                         int cx, int y, int width)
{
    auto *lbl = ui::label(parent, text, font, color);
    fit_label(lbl, width, LV_TEXT_ALIGN_CENTER);
    lv_obj_set_pos(lbl, cx - width / 2, y);
    return lbl;
}

std::string overview_temperature_range(const std::string &low, const std::string &high)
{
    if (low.empty()) return high;
    if (high.empty()) return low;
    const auto [low_value, low_unit] = split_temp(low);
    const auto high_unit = split_temp(high).second;
    return (low_unit == high_unit ? low_value : low) + "–" + high;
}

void build_weather_overview(lv_obj_t *parent, const WeatherSpec &w)
{
    constexpr uint32_t primary = 0xFFFFFF;
    constexpr uint32_t secondary = 0xA8B6C2;
    constexpr uint32_t icon_surface = 0x17232D;
    constexpr uint32_t card_surface = 0x0B1118;
    lv_obj_set_style_bg_color(parent, lv_color_hex(ui::BG_CANVAS), LV_PART_MAIN);
    lv_obj_set_style_bg_opa(parent, LV_OPA_COVER, LV_PART_MAIN);

    centered_label(parent, w.city.c_str(), ui::FONT_TITLE, primary, 233, 48, 254);
    if (!w.icon.empty()) {
        auto *icon = make_weather_icon_widget(parent, 76, 72.0f, w.icon, false, 0, icon_surface);
        lv_obj_set_style_radius(icon, LV_RADIUS_CIRCLE, LV_PART_MAIN);
        lv_obj_set_style_bg_color(icon, lv_color_hex(icon_surface), LV_PART_MAIN);
        lv_obj_set_style_bg_opa(icon, LV_OPA_COVER, LV_PART_MAIN);
        lv_obj_set_pos(icon, 121, 83);
    }
    auto *temp = ui::label(parent, w.temp.c_str(), ui::FONT_DISPLAY, primary);
    fit_label(temp, 164, w.icon.empty() ? LV_TEXT_ALIGN_CENTER : LV_TEXT_ALIGN_LEFT);
    lv_obj_set_pos(temp, w.icon.empty() ? 151 : 210, 91);

    const auto range = overview_temperature_range(w.temp_min, w.temp_max);
    if (!range.empty() && !w.condition.empty()) {
        centered_label(parent, w.condition.c_str(), ui::FONT_BODY, primary, 165, 163, 176);
        centered_label(parent, range.c_str(), ui::FONT_BODY, secondary, 314, 163, 120);
    } else {
        centered_label(parent, range.empty() ? w.condition.c_str() : range.c_str(), ui::FONT_BODY,
                       primary, 233, 163, 310);
    }

    const auto metric = [&](int x, const std::string &label, const std::string &value) {
        centered_label(parent, label.c_str(), ui::FONT_BODY, secondary, x, 198, 108);
        centered_label(parent, value.empty() ? "—" : value.c_str(), ui::FONT_TITLE, primary, x, 220, 108);
    };
    metric(115, w.humidity_label, w.humidity);
    metric(233, w.uv_label, w.uv);
    metric(351, w.feels_label, w.feels);

    constexpr int card_top = 260;
    constexpr int card_width = kW - 38;
    constexpr int card_radius = 24;
    auto *card = ui::pane(parent);
    lv_obj_remove_flag(card, LV_OBJ_FLAG_CLICKABLE);
    // Extend the bottom corners past the display so the round screen clips the card.
    ui::place(card, card_width, kH - card_top + card_radius, 0, card_top);
    lv_obj_set_style_radius(card, card_radius, LV_PART_MAIN);
    lv_obj_set_style_bg_color(card, lv_color_hex(card_surface), LV_PART_MAIN);
    lv_obj_set_style_bg_opa(card, LV_OPA_COVER, LV_PART_MAIN);
    lv_obj_set_style_border_color(card, lv_color_hex(0x293845), LV_PART_MAIN);
    lv_obj_set_style_border_width(card, 1, LV_PART_MAIN);
    lv_obj_set_style_border_opa(card, LV_OPA_50, LV_PART_MAIN);

    auto *title = ui::label(card, w.tomorrow_label.c_str(), ui::FONT_BODY, secondary);
    fit_label(title, 178, LV_TEXT_ALIGN_LEFT);
    lv_obj_set_pos(title, 40, 12);
    if (w.tomorrow) {
        const auto &day = *w.tomorrow;
        centered_label(card, day.date.c_str(), ui::FONT_BODY, secondary, card_width - 68, 12, 72);
        if (!day.icon.empty()) {
            auto *icon = make_weather_icon_widget(card, 64, 61.0f, day.icon, false, 0, card_surface);
            lv_obj_set_pos(icon, 46, 37);
        }
        auto *range_label = ui::label(card, overview_temperature_range(day.temp_min, day.temp_max).c_str(),
                                      ui::FONT_TITLE, primary);
        fit_label(range_label, 213, LV_TEXT_ALIGN_LEFT);
        lv_obj_set_pos(range_label, 129, 38);
        auto *condition = ui::label(card, day.condition.c_str(), ui::FONT_BODY, secondary);
        fit_label(condition, 213, LV_TEXT_ALIGN_LEFT);
        lv_obj_set_pos(condition, 129, 71);
        if (!day.humidity.empty()) {
            const auto text = w.humidity_label + " " + day.humidity;
            centered_label(card, text.c_str(), ui::FONT_BODY, primary, card_width / 2 - 79, 109, 145);
        }
        if (!day.uv.empty()) {
            const auto text = w.uv_label + " " + day.uv;
            centered_label(card, text.c_str(), ui::FONT_BODY, primary, card_width / 2 + 79, 109, 145);
        }
    } else {
        centered_label(card, w.forecast_unavailable.c_str(), ui::FONT_BODY, primary, card_width / 2, 64, 285);
    }
}

struct WeatherPageVisual {
    lv_obj_t *content = nullptr;
    lv_obj_t *background = nullptr;
    lv_obj_t *icon = nullptr;
    std::unique_ptr<BitmapPage> bitmap;
    lv_draw_buf_t *still_icon = nullptr;
    bool cache_pending = true;
};

struct WeatherPagerState {
    lv_obj_t *pager = nullptr;
    std::array<lv_obj_t *, 3> dots{};
    std::array<WeatherPageVisual, 3> visuals{};
    lv_timer_t *anim_timer = nullptr;
    std::string icon_code;
    float phase = 0.0f;
    int page_count = 1;
    int hourly_page = -1;
    int active_page = 0;
};

void mount_weather_bitmap(WeatherPageVisual &visual)
{
    if (!visual.bitmap || !visual.bitmap->ready()) return;
    visual.background = ui::pane(visual.content);
    lv_obj_remove_flag(visual.background, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_move_to_index(visual.background, 0);
    int y = 0;
    for (const auto &band : visual.bitmap->bands) {
        auto *image = lv_image_create(visual.background);
        lv_obj_remove_flag(image, LV_OBJ_FLAG_CLICKABLE);
        lv_image_set_src(image, &band.image);
        lv_obj_set_pos(image, 0, y);
        y += band.image.header.h;
    }
}

lv_obj_t *create_weather_content(lv_obj_t *page, WeatherPageVisual &visual)
{
    visual.content = ui::pane(page);
    lv_obj_remove_flag(visual.content, LV_OBJ_FLAG_CLICKABLE);
    mount_weather_bitmap(visual);
    return visual.content;
}

void draw_pager_anim_icon_cb(lv_event_t *event)
{
    auto *obj = lv_event_get_current_target_obj(event);
    const auto *st = static_cast<const WeatherPagerState *>(lv_event_get_user_data(event));
    if (!obj || !st) return;
    lv_area_t c{};
    lv_obj_get_coords(obj, &c);
    auto *layer = lv_event_get_layer(event);
    const auto &visual = st->visuals[obj == st->visuals[0].icon ? 0 : st->hourly_page];
    if (visual.still_icon && lv_obj_get_scroll_x(st->pager) % kW != 0) {
        lv_draw_image_dsc_t image;
        lv_draw_image_dsc_init(&image);
        image.src = visual.still_icon;
        lv_draw_image(layer, &image, &c);
        return;
    }
    const float cx = (c.x1 + c.x2) * 0.5f;
    const float cy = (c.y1 + c.y2) * 0.5f;
    const float sz = static_cast<float>(lv_obj_get_width(obj)) * 0.86f;
    ui::draw_weather_icon_animated(layer, cx, cy, sz, st->icon_code, st->phase);
}

#if LV_USE_SNAPSHOT
void cache_weather_content(WeatherPageVisual &visual)
{
    visual.cache_pending = false;
    if (!visual.background) {
        std::unique_ptr<BitmapPage> bitmap(new (std::nothrow) BitmapPage(ui::PsramUse::Cache));
        if (!bitmap || !bitmap->ready()) return;
        visual.bitmap = std::move(bitmap);
        mount_weather_bitmap(visual);
    }

    // Render the static widgets into the existing decor bands without allocating
    // another page or drawing a band back into itself.
    lv_obj_add_flag(visual.background, LV_OBJ_FLAG_HIDDEN);
    lv_obj_update_layout(visual.content);
    lv_area_t area;
    lv_obj_get_coords(visual.content, &area);
    auto *display = lv_obj_get_display(visual.content);
    auto *previous_display = lv_refr_get_disp_refreshing();
    auto *previous_layer = display->layer_head;
    lv_refr_set_disp_refreshing(display);
    for (const auto &band : visual.bitmap->bands) {
        area.y2 = area.y1 + band.image.header.h - 1;
        lv_draw_buf_t buffer{};
        lv_draw_buf_init(&buffer, kW, band.image.header.h, LV_COLOR_FORMAT_RGB565,
                         BitmapPage::stride, band.pixels, band.image.data_size);
        lv_layer_t layer;
        lv_layer_init(&layer);
        layer.draw_buf = &buffer;
        layer.color_format = LV_COLOR_FORMAT_RGB565;
        layer.buf_area = layer._clip_area = layer.phy_clip_area = area;
        lv_draw_unit_send_event(nullptr, LV_EVENT_CHILD_CREATED, &layer);
        display->layer_head = &layer;
        lv_obj_redraw(&layer, visual.content);
        layer.all_tasks_added = true;
        while (layer.draw_task_head) {
            lv_draw_dispatch_wait_for_request();
            lv_draw_dispatch();
        }
        display->layer_head = previous_layer;
        lv_draw_unit_send_event(nullptr, LV_EVENT_SCREEN_LOAD_START, &layer);
        lv_draw_unit_send_event(nullptr, LV_EVENT_CHILD_DELETED, &layer);
        lv_image_cache_drop(&band.image);
        area.y1 = area.y2 + 1;
    }
    lv_refr_set_disp_refreshing(previous_display);

    while (lv_obj_get_child_count(visual.content) > 1) {
        lv_obj_delete(lv_obj_get_child(visual.content, -1));
    }
    lv_obj_set_style_bg_opa(visual.content, LV_OPA_TRANSP, LV_PART_MAIN);
    lv_obj_remove_flag(visual.background, LV_OBJ_FLAG_HIDDEN);

    if (visual.icon) {
        visual.still_icon = ui::take_graphics_snapshot(visual.icon, LV_COLOR_FORMAT_ARGB8888);
    }
}
#endif

void select_weather_page(WeatherPagerState &state, int index)
{
    state.active_page = std::clamp(index, 0, state.page_count - 1);
    ui::set_app_pager_page(state.active_page);
    for (int i = 0; i < state.page_count; ++i) {
        if (auto *dot = state.dots[i]) {
            const bool selected = i == state.active_page;
            lv_obj_set_style_bg_opa(dot, selected ? LV_OPA_COVER : LV_OPA_40, LV_PART_MAIN);
            lv_obj_set_size(dot, selected ? 12 : 6, 6);
        }
    }
}

void on_weather_page_changed(lv_event_t *event)
{
    auto *state = static_cast<WeatherPagerState *>(lv_event_get_user_data(event));
    const int x = lv_obj_get_scroll_x(lv_event_get_current_target_obj(event));
    select_weather_page(*state, (x + kW / 2) / kW);
}

struct RadialSlot {
    int temp = 20;
    int hour = 12;
    std::string icon;
};

} // namespace

void RuntimeUi::create_weather_page(const RuntimePage &page, AppId owner, int initial_page)
{
    const WeatherSpec &w = page.weather ? *page.weather : WeatherSpec{};
    const uint32_t accent = accent_for_code(w.icon);

    if (w.temp.empty()) {
        auto *box = ui::pane(root_);
        lv_obj_remove_flag(box, LV_OBJ_FLAG_CLICKABLE);
        lv_obj_set_size(box, kW, kH);
        lv_obj_set_flex_flow(box, LV_FLEX_FLOW_COLUMN);
        lv_obj_set_flex_align(box, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
        lv_obj_set_style_pad_row(box, 14, LV_PART_MAIN);

        auto *city_lbl = ui::label(box, w.city.empty() ? "Weather" : w.city.c_str(),
                                   ui::FONT_TITLE, ui::FG_PRIMARY);
        fit_label(city_lbl, 240, LV_TEXT_ALIGN_CENTER);
        make_weather_icon_widget(box, 108, 92.0f, w.icon, true, accent);
        if (!w.notice.empty()) {
            auto *msg = ui::label(box, w.notice.c_str(), ui::FONT_BODY, ui::FG_MUTED);
            lv_obj_set_width(msg, 300);
            lv_label_set_long_mode(msg, LV_LABEL_LONG_WRAP);
            lv_obj_set_style_text_align(msg, LV_TEXT_ALIGN_CENTER, LV_PART_MAIN);
        }
        auto *btn = ui::button(box, w.refresh_label.empty() ? "Refresh" : w.refresh_label.c_str(), ui::ACCENT_PRIMARY);
        lv_obj_set_size(btn, 168, 52);
        bind_action(btn, owner, page.layout, "refresh");
        return;
    }

    const auto [temp_num, temp_unit] = split_temp(w.temp);
    (void)temp_unit;
    const int cur_t = parse_first_int(w.temp).value_or(20);
    const auto low_t = parse_first_int(w.temp_min);
    const auto high_t = parse_first_int(w.temp_max);
    const bool has_range = low_t && high_t;
    const int hum_val = parse_first_int(w.humidity).value_or(0);
    const int wind_val = parse_first_int(w.wind_scale).value_or(parse_first_int(w.wind).value_or(0));
    const auto uv_opt = parse_first_int(w.uv);

    std::array<RadialSlot, 8> slots{};
    size_t slot_count = 0;
    int ring_min = low_t.value_or(cur_t), ring_max = high_t.value_or(cur_t);
    for (const auto &hour : w.hourly) {
        if (slot_count == slots.size()) break;
        const auto temp = parse_first_int(hour.temp);
        const auto time = parse_first_int(hour.hour);
        if (!temp || !time || *time < 0 || *time > 23) continue;
        slots[slot_count++] = {*temp, *time, hour.icon.empty() ? w.icon : hour.icon};
        ring_min = std::min(ring_min, *temp);
        ring_max = std::max(ring_max, *temp);
    }
    const bool has_hourly = slot_count >= 2;
    const bool has_overview = !w.tomorrow_label.empty();
    auto pst_owner = std::make_unique<WeatherPagerState>();
    auto *pst = pst_owner.get();
    pst->page_count = 1 + has_overview + has_hourly;
    if (has_hourly) pst->hourly_page = pst->page_count - 1;
    pst->icon_code = w.icon;
    auto &current = pst->visuals[0];
    current.bitmap = std::make_unique<BitmapPage>();

    // =========================================================================
    // PRE-RENDER PAGE 0 BITMAP (Concept 1 — exact centerline arc + glow + rings)
    // =========================================================================
    if (current.bitmap->ready()) {
        auto &b = *current.bitmap;
        // 1. Smooth 180° Bezel Temperature Arc: exact centerline R=204, thickness 12px (9 o'clock -> 3 o'clock)
        if (has_range) {
            constexpr float kArcR = 204.0f;
            b.draw_grad_arc(kCx, kCy, kArcR, 12.0f, 180.0f, 180.0f,
                            [](float t) { return temp_grad(t); }, 1.0f, true);
            const int span_t = std::max(1, *high_t - *low_t);
            const float temp_frac = std::clamp(static_cast<float>(cur_t - *low_t) / span_t, 0.04f, 0.96f);
            const float dot_rad = (180.0f + temp_frac * 180.0f) * (kPi / 180.0f);
            const float dx = kCx + kArcR * std::cos(dot_rad);
            const float dy = kCy + kArcR * std::sin(dot_rad);
            b.fill_glow(dx, dy, 19.0f, hex_rgb(0xFFF3C8), 0.72f);
            b.fill_disc(dx, dy, 9.0f, hex_rgb(0xFFFFFF), 1.0f);
        }

        // 2. Bottom 3 Bold Circular Complication Rings (hero icon is rendered live & animated on top)
        constexpr float kRingR = 44.0f;
        // Left: Humidity
        const float lx = 120.0f, ly = 330.0f;
        b.draw_grad_arc(lx, ly, kRingR, 7.0f, 0.0f, 360.0f,
                        [](float) { return hex_rgb(0x16293F); }, 1.0f, false);
        if (hum_val > 0) {
            const float sweep = static_cast<float>(std::clamp(hum_val, 5, 100)) * 3.55f;
            b.draw_grad_arc(lx, ly, kRingR, 7.0f, 270.0f, sweep,
                            [](float t) { return lerp_rgb(hex_rgb(0x2D8CFF), hex_rgb(0x5AC8FF), t); }, 1.0f, true);
        }
        b.draw_droplet_glyph(lx, ly - 15.0f);

        // Center: UV Rainbow Ring (lowered to hug bottom circular bezel)
        const float mx = 233.0f, my = 374.0f;
        b.draw_grad_arc(mx, my, kRingR, 7.0f, 135.0f, 270.0f,
                        [](float t) { return uv_grad(t); }, 1.0f, true);
        if (uv_opt) {
            const float uf = std::clamp(static_cast<float>(*uv_opt) / 11.0f, 0.04f, 0.96f);
            const float urad = (135.0f + uf * 270.0f) * (kPi / 180.0f);
            const float ux = mx + kRingR * std::cos(urad);
            const float uy = my + kRingR * std::sin(urad);
            b.fill_glow(ux, uy, 9.0f, hex_rgb(0xFFFFFF), 0.55f);
            b.fill_disc(ux, uy, 4.8f, hex_rgb(0xFFFFFF), 1.0f);
        }
        b.draw_mini_sun_glyph(mx, my - 20.0f);

        // Right: Wind Ring
        const float rx = 346.0f, ry = 330.0f;
        b.draw_grad_arc(rx, ry, kRingR, 7.0f, 0.0f, 360.0f,
                        [](float) { return hex_rgb(0x122D32); }, 1.0f, false);
        if (wind_val > 0) {
            const float sweep = std::clamp(static_cast<float>(wind_val) / 8.0f, 0.14f, 0.98f) * 355.0f;
            b.draw_grad_arc(rx, ry, kRingR, 7.0f, 270.0f, sweep,
                            [](float t) { return lerp_rgb(hex_rgb(0x1EAEC4), hex_rgb(0x52F0FF), t); }, 1.0f, true);
        }
        b.draw_wind_glyph(rx, ry - 15.0f);
    }

    // =========================================================================
    // PRE-RENDER PAGE 1 BITMAP (Concept 3 — 8-Slot 24h Radial Weather Clock)
    // =========================================================================
    const float ring_span = static_cast<float>(std::max(1, ring_max - ring_min));
    const float slot_degrees = 360.0f / std::max<size_t>(1, slot_count);

    BitmapPage *hourly_bitmap = nullptr;
    if (has_hourly) {
        auto &bitmap = pst->visuals[pst->hourly_page].bitmap;
        bitmap = std::make_unique<BitmapPage>();
        hourly_bitmap = bitmap.get();
    }
    if (hourly_bitmap && hourly_bitmap->ready()) {
        auto &b = *hourly_bitmap;
        // Outer day/night segments leave a gap at each forecast slot.
        constexpr float kOuterR = 204.0f;
        for (size_t i = 0; i < slot_count; ++i) {
            const float deg = 270.0f + static_cast<float>(i) * slot_degrees;
            const bool is_day = slots[i].hour >= 6 && slots[i].hour < 19;
            const auto next_hour = slots[(i + 1) % slot_count].hour;
            const bool next_day = next_hour >= 6 && next_hour < 19;
            const Rgb c0 = hex_rgb(is_day ? 0xEB9C38 : 0x3A8EE8);
            const Rgb c1 = hex_rgb(next_day ? 0xEB9C38 : 0x3A8EE8);
            b.draw_grad_arc(kCx, kCy, kOuterR, 7.0f, deg + 11.0f, slot_degrees - 22.0f,
                            [&](float t) { return lerp_rgb(c0, c1, t); }, 0.95f, true);
        }

        // 2. Inner continuous 360° temperature gradient ring at exact centerline R=166, thickness 9px
        constexpr float kInnerR = 166.0f;
        b.draw_grad_arc(kCx, kCy, kInnerR, 9.0f, 270.0f, 360.0f, [&](float t) {
            const float f = t * static_cast<float>(slot_count);
            const auto i0 = static_cast<size_t>(f) % slot_count;
            const auto i1 = (i0 + 1) % slot_count;
            const float frac = f - std::floor(f);
            const float tf = slots[i0].temp * (1.0f - frac) + slots[i1].temp * frac;
            return temp_grad((tf - static_cast<float>(ring_min)) / ring_span);
        }, 1.0f, false);

        // 12 o'clock current-hour glowing marker dot DEAD-CENTER on R=166!
        b.fill_glow(kCx, kCy - kInnerR, 12.0f, hex_rgb(0xFFFFFF), 0.60f);
        b.fill_disc(kCx, kCy - kInnerR, 5.5f, hex_rgb(0xFFFFFF), 1.0f);

        // 3. Cyan/amber split dot (center hero icon is rendered live & animated on top)
        b.fill_disc(kCx - 50.0f, 294.0f, 5.5f, hex_rgb(0x42B6FF), 1.0f);
        b.fill_disc(kCx - 45.0f, 294.0f, 5.5f, hex_rgb(0xF6A23C), 0.85f);
    }

    // =========================================================================
    // Build the horizontal weather pager.
    // =========================================================================
    auto *pager = ui::grid(root_, nullptr);
    pst->pager = pager;
    lv_obj_set_size(pager, kW, kH);
    lv_obj_set_pos(pager, 0, 0);
    lv_obj_set_style_bg_color(pager, lv_color_hex(ui::BG_CANVAS), LV_PART_MAIN);
    lv_obj_set_style_bg_opa(pager, LV_OPA_COVER, LV_PART_MAIN);
    if (pst->page_count == 1) lv_obj_set_scroll_dir(pager, LV_DIR_NONE);
    if (!lv_obj_add_event_cb(pager, [](lv_event_t *event) {
        auto *st = static_cast<WeatherPagerState *>(lv_event_get_user_data(event));
        ui::set_app_pager_page(0);
        if (st->anim_timer) {
            lv_timer_delete(st->anim_timer);
            st->anim_timer = nullptr;
        }
        for (auto &visual : st->visuals) {
            if (visual.icon) lv_obj_remove_event_cb_with_user_data(visual.icon, draw_pager_anim_icon_cb, st);
            if (visual.background) lv_obj_clean(visual.background);
            if (visual.still_icon) {
                lv_image_cache_drop(visual.still_icon);
                lv_draw_buf_destroy(visual.still_icon);
            }
        }
        delete st;
    }, LV_EVENT_DELETE, pst)) {
        throw std::bad_alloc();
    }
    pst_owner.release();
    lv_obj_add_event_cb(pager, on_weather_page_changed, LV_EVENT_SCROLL_END, pst);

    const std::string low_str = low_t ? std::to_string(*low_t) + "°" : "";
    const std::string high_str = high_t ? std::to_string(*high_t) + "°" : "";

    // ----- PAGE 0 -----
    auto *p0 = ui::grid_page(pager, 0);
    lv_obj_set_size(p0, kW, kH);
    lv_obj_set_x(p0, 0);

    auto *current_content = create_weather_content(p0, current);
    current.icon = ui::pane(p0);
    lv_obj_remove_flag(current.icon, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_set_size(current.icon, 120, 120);
    lv_obj_set_pos(current.icon, 233 - 60, 112 - 60);
    lv_obj_add_event_cb(current.icon, draw_pager_anim_icon_cb, LV_EVENT_DRAW_MAIN, pst);

    if (has_range) {
        centered_label(current_content, low_str.c_str(), ui::FONT_BODY, 0x52B4E4, 38, 248, 60);
        centered_label(current_content, high_str.c_str(), ui::FONT_BODY, 0xEC863C, 428, 248, 60);
    }
    centered_label(current_content, w.city.empty() ? "Weather" : w.city.c_str(), ui::FONT_TITLE,
                   0xE8EEF2, 233, 166, 220);

    const std::string current_temp = temp_num + "°";
    centered_label(current_content, current_temp.c_str(), ui::FONT_DISPLAY, 0xFFFFFF, 233, 218, 180);

    // Tap center temperature to silently refresh
    auto *tap0 = ui::pane(p0);
    lv_obj_set_size(tap0, 190, 116);
    lv_obj_align(tap0, LV_ALIGN_TOP_MID, 0, 166);
    lv_obj_add_flag(tap0, LV_OBJ_FLAG_CLICKABLE);
    bind_action(tap0, owner, page.layout, "refresh");

    // Bottom 3 complication numeric labels
    centered_label(current_content, w.humidity.empty() ? "--" : w.humidity.c_str(), ui::FONT_BODY, 0xFFFFFF, 120, 334, 72);
    if (uv_opt) {
        const std::string uv_text = "UV " + std::to_string(*uv_opt);
        centered_label(current_content, uv_text.c_str(), ui::FONT_BODY, 0xFFC145, 233, 372, 72);
    } else {
        const std::string fl = split_temp(w.feels.empty() ? w.temp : w.feels).first + "°";
        centered_label(current_content, fl.c_str(), ui::FONT_BODY, 0xFFFFFF, 233, 376, 68);
    }
    const std::string wind_str = wind_val > 0 ? std::to_string(wind_val) : "--";
    centered_label(current_content, wind_str.c_str(), ui::FONT_BODY, 0xFFFFFF, 346, 334, 72);

    if (has_overview) {
        auto *overview = ui::grid_page(pager, 1);
        ui::place(overview, kW, kH, kW, 0);
        build_weather_overview(create_weather_content(overview, pst->visuals[1]), w);
        auto *tap = ui::pane(overview);
        ui::place(tap, 286, 140, 0, 50);
        lv_obj_add_flag(tap, LV_OBJ_FLAG_CLICKABLE);
        bind_action(tap, owner, page.layout, "refresh");
    }

    if (has_hourly) {
        // ----- HOURLY FORECAST -----
        auto *p1 = ui::grid_page(pager, pst->hourly_page);
        lv_obj_set_size(p1, kW, kH);
        lv_obj_set_x(p1, kW * pst->hourly_page);

        auto &hourly = pst->visuals[pst->hourly_page];
        auto *hourly_content = create_weather_content(p1, hourly);
        hourly.icon = ui::pane(p1);
        lv_obj_remove_flag(hourly.icon, LV_OBJ_FLAG_CLICKABLE);
        lv_obj_set_size(hourly.icon, 88, 88);
        lv_obj_set_pos(hourly.icon, 233 - 44, 182 - 44);
        lv_obj_add_event_cb(hourly.icon, draw_pager_anim_icon_cb, LV_EVENT_DRAW_MAIN, pst);

        // Draw conditions and temperatures even if the full-size ring bitmap could not be allocated.
        constexpr float icon_radius = 198.0f;
        constexpr float temperature_radius = 130.0f;
        constexpr int icon_box_size = 38;
        for (size_t i = 0; i < slot_count; ++i) {
            const float rad = (270.0f + static_cast<float>(i) * slot_degrees) * (kPi / 180.0f);
            const float dx = std::cos(rad);
            const float dy = std::sin(rad);
            auto *icon = make_weather_icon_widget(hourly_content, icon_box_size, 32.0f, slots[i].icon, false, 0);
            const int icon_x = static_cast<int>(std::lround(kCx + icon_radius * dx));
            const int icon_y = static_cast<int>(std::lround(kCy + icon_radius * dy));
            lv_obj_set_pos(icon, icon_x - icon_box_size / 2, icon_y - icon_box_size / 2);

            const int lx = static_cast<int>(std::lround(kCx + temperature_radius * dx));
            const int ly = static_cast<int>(std::lround(kCy + temperature_radius * dy));
            const std::string ts = std::to_string(slots[i].temp) + "°";
            centered_label(hourly_content, ts.c_str(), ui::FONT_BODY, i == 0 ? 0xFFFFFF : 0xD2DCE4, lx, ly - 11, 56);
        }

        centered_label(hourly_content, current_temp.c_str(), ui::FONT_DISPLAY, 0xFFFFFF, 237, 228, 160);
        if (has_range) {
            const std::string range_str = low_str + " / " + high_str;
            centered_label(hourly_content, range_str.c_str(), ui::FONT_BODY, 0xA8B6C2, 244, 282, 146);
        }

        auto *tap1 = ui::pane(p1);
        lv_obj_set_size(tap1, 160, 140);
        lv_obj_align(tap1, LV_ALIGN_CENTER, 0, 8);
        lv_obj_add_flag(tap1, LV_OBJ_FLAG_CLICKABLE);
        bind_action(tap1, owner, page.layout, "refresh");
    }

    if (pst->page_count > 1) {
        auto *dot_bar = ui::pane(root_);
        lv_obj_remove_flag(dot_bar, LV_OBJ_FLAG_CLICKABLE);
        lv_obj_set_size(dot_bar, 48, 10);
        lv_obj_align(dot_bar, LV_ALIGN_BOTTOM_MID, 0, -10);
        lv_obj_set_flex_flow(dot_bar, LV_FLEX_FLOW_ROW);
        lv_obj_set_flex_align(dot_bar, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
        lv_obj_set_style_pad_column(dot_bar, 8, LV_PART_MAIN);
        for (int i = 0; i < pst->page_count; ++i) {
            pst->dots[i] = ui::rounded_strip(dot_bar, 0xFFFFFF);
        }
    }
    lv_obj_update_layout(pager);
    const int index = std::clamp(initial_page, 0, pst->page_count - 1);
    lv_obj_scroll_to_x(pager, index * kW, LV_ANIM_OFF);
    select_weather_page(*pst, index);

    pst->anim_timer = lv_timer_create([](lv_timer_t *timer) {
        auto &st = *static_cast<WeatherPagerState *>(lv_timer_get_user_data(timer));
        if (!lv_obj_is_visible(st.pager) || ui::touch_down.load(std::memory_order_relaxed) ||
            ui::any_list_scrolling() || lv_obj_get_scroll_x(st.pager) % kW != 0) return;
#if LV_USE_SNAPSHOT
        // Warm one page per idle tick, starting with the visible page.
        for (int i = 0; st.page_count > 1 && i < st.page_count; ++i) {
            auto &visual = st.visuals[(st.active_page + i) % st.page_count];
            if (visual.cache_pending) {
                cache_weather_content(visual);
                return;
            }
        }
#endif
        if (auto *icon = st.visuals[st.active_page].icon) {
            st.phase += 0.018f;
            if (st.phase >= 1.0f) st.phase -= 1.0f;
            lv_obj_invalidate(icon);
        }
    }, 66, pst);
}

} // namespace watch
