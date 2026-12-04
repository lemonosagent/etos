#pragma once

#include "runtime_ui.hpp"
#include "watch_ui.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstring>
#include <optional>
#include <set>
#include <string>
#include <string_view>
#include <vector>

namespace watch::runtime_ui_detail {

constexpr size_t MAX_ROWS = 20;
constexpr size_t MAX_SEGMENTS = 3;
constexpr size_t MAX_RING_ACTIONS = 3;
constexpr size_t MAX_DOTS = 6;
constexpr size_t MAX_KEYPAD_ROWS = 5;
constexpr size_t MAX_KEYPAD_COLUMNS = 4;
constexpr size_t MAX_ACTIONS = 12;
constexpr size_t MAX_TEXT_BYTES = 160;
constexpr size_t MAX_ID_BYTES = 32;

enum class KeyStyle : uint8_t { Num, Op, Muted, Accent };

struct Widget {
    std::string id;
    std::string title;
    std::optional<std::string> subtitle;
    std::string value;
    std::string icon;
    KeyStyle key_style = KeyStyle::Num;
    bool interactive = false;
    bool primary = false;
    bool active = false;
    bool selected = false;
    bool hold_confirm = false;
    std::string hold_hint;
};

struct RingSpec {
    int percent = 0; // 0..100
    uint32_t color = ui::ACCENT_PRIMARY;
};

struct DotsSpec {
    int total = 0;
    int filled = 0;
};

struct WeatherDaySpec {
    std::string label;
    std::string icon;
    std::string temp_min;
    std::string temp_max;
};

struct WeatherTomorrowSpec {
    std::string date;
    std::string icon;
    std::string temp_min;
    std::string temp_max;
    std::string condition;
    std::string humidity;
    std::string uv;
};

struct WeatherHourSpec {
    std::string hour;
    std::string temp;
    std::string icon;
};

struct WeatherSpec {
    std::string city;
    std::string area;
    std::string observed;
    std::string notice;
    std::string temp;
    std::string temp_min;
    std::string temp_max;
    std::string condition;
    std::string icon;
    std::string feels;
    std::string humidity;
    std::string wind;
    std::string wind_dir;
    std::string wind_scale;
    std::string pressure;
    std::string visibility;
    std::string uv;
    std::string sunrise;
    std::string sunset;
    std::string feels_label;
    std::string humidity_label;
    std::string wind_label;
    std::string forecast_label;
    std::string uv_label;
    std::string pressure_label;
    std::string visibility_label;
    std::string sun_label;
    std::string refresh_label;
    std::string source_label;
    std::string tomorrow_label;
    std::string forecast_unavailable;
    std::optional<WeatherTomorrowSpec> tomorrow;
    std::vector<WeatherDaySpec> forecast;
    std::vector<WeatherHourSpec> hourly;
    std::vector<std::string> credits;
};

enum class PageTemplate : uint8_t { Standard, Reader, Ring, Keypad, Canvas, Crosshair, Level, Spectrum, Photos, Badge, Avatar, Weather };

uint32_t resolve_semantic_color(std::string_view name);
const char *resolve_icon_symbol(std::string_view name);
void fit_label(lv_obj_t *label, int width, lv_text_align_t alignment);
const char *action_display_text(const Widget &widget);

} // namespace watch::runtime_ui_detail

namespace watch {

using runtime_ui_detail::DotsSpec;
using runtime_ui_detail::KeyStyle;
using runtime_ui_detail::PageTemplate;
using runtime_ui_detail::RingSpec;
using runtime_ui_detail::WeatherDaySpec;
using runtime_ui_detail::WeatherSpec;
using runtime_ui_detail::Widget;

struct RuntimePage {
    uint32_t layout = 0;
    PageTemplate tmpl = PageTemplate::Standard;
    std::string title;
    bool can_back = false;
    bool is_ring_template = false;
    bool crosshair_light = false;
    int bubble_x = 0;
    int bubble_y = 0;
    bool level_ok = false;
    std::array<uint8_t, 24> bars1{};
    std::array<uint8_t, 24> bars2{};
    bool has_bars1 = false;
    expr::Expression avatar_expr = expr::Expression::Idle;
    int gaze_x = 0;
    int gaze_y = 0;
    int audio_level = 0;
    bool auto_blink = true;
    uint32_t blink_seq = 0;
    std::optional<std::string> sub_value;
    std::optional<std::string> value;
    std::optional<std::string> status;
    std::optional<RingSpec> ring;
    std::optional<DotsSpec> dots;
    std::optional<WeatherSpec> weather;
    std::vector<Widget> segments;
    std::vector<Widget> actions;
    std::vector<Widget> buttons;
    std::vector<Widget> rows;
    std::vector<std::vector<Widget>> keypad;

    auto *text_for(this auto &page, std::string_view id)
    {
        using Text = decltype(&page.title);
        if (id == "value") {
            return page.value ? &*page.value : Text{};
        }
        if (id == "sub_value") {
            return page.sub_value ? &*page.sub_value : Text{};
        }
        if (id == "status") {
            return page.status ? &*page.status : Text{};
        }
        for (auto *widgets : {&page.buttons, &page.rows, &page.segments, &page.actions}) {
            auto found = std::ranges::find(*widgets, id, &Widget::id);
            if (found != widgets->end()) {
                return &found->title;
            }
        }
        for (auto &row : page.keypad) {
            auto found = std::ranges::find(row, id, &Widget::id);
            if (found != row.end()) {
                return &found->title;
            }
        }
        return Text{};
    }
};

} // namespace watch
