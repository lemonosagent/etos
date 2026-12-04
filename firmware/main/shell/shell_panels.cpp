#include "shell_state.hpp"
#include "system_apps.hpp"
#include "iphone_bridge.h"
#include "watch_ble.h"
#include "utf8_text.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdio>
#include <sys/stat.h>

#include "boost/json.hpp"
#include "esp_lv_adapter.h"
#include "esp_timer.h"
#include "src/core/lv_obj_event_private.h"

namespace watch::app {

namespace {

struct StandbyMeta {
    ClockFace face;
    watch::Text title;
    watch::Text category;
    uint32_t accent;
};

constexpr std::array<StandbyMeta, static_cast<size_t>(ClockFace::Count)> kStandbyMetas{{
    {ClockFace::Analog,         words::analog_face,        words::cat_time,    ui::SEMANTIC_WARN},
    {ClockFace::Digital,        words::digital_face,       words::cat_time,    ui::ACCENT_PRIMARY},
    {ClockFace::Orbit,          words::orbit_face,         words::cat_time,    ui::ACCENT_PRIMARY},
    {ClockFace::PhotoPure,      words::photo_pure_face,    words::cat_photo,   ui::SEMANTIC_PURPLE},
    {ClockFace::PhotoStandby,   words::photo_face,         words::cat_photo,   ui::SEMANTIC_PURPLE},
    {ClockFace::WeatherSplit,   words::weather_split_face, words::cat_weather, ui::SEMANTIC_INFO},
    {ClockFace::TimeWeather,    words::time_weather_face,  words::cat_weather, ui::SEMANTIC_INFO},
    {ClockFace::WeatherStandby, words::weather_face,       words::cat_weather, ui::SEMANTIC_INFO},
}};

void pv_arc(lv_layer_t *layer, float cx, float cy, int r, int w, float a0, float a1,
            uint32_t col, lv_opa_t opa = LV_OPA_COVER, bool rounded = true)
{
    lv_draw_arc_dsc_t d;
    lv_draw_arc_dsc_init(&d);
    d.center = {static_cast<int32_t>(std::lround(cx)), static_cast<int32_t>(std::lround(cy))};
    d.radius = r;
    d.width = w;
    d.rounded = rounded ? 1 : 0;
    d.start_angle = a0;
    d.end_angle = a1;
    d.color = lv_color_hex(col);
    d.opa = opa;
    lv_draw_arc(layer, &d);
}

void pv_dot(lv_layer_t *layer, float cx, float cy, float r, uint32_t col, lv_opa_t opa = LV_OPA_COVER)
{
    lv_draw_rect_dsc_t d;
    lv_draw_rect_dsc_init(&d);
    d.bg_color = lv_color_hex(col);
    d.bg_opa = opa;
    d.radius = LV_RADIUS_CIRCLE;
    const lv_area_t a{
        static_cast<int32_t>(std::lround(cx - r)),
        static_cast<int32_t>(std::lround(cy - r)),
        static_cast<int32_t>(std::lround(cx + r)),
        static_cast<int32_t>(std::lround(cy + r)),
    };
    lv_draw_rect(layer, &d, &a);
}

void pv_line(lv_layer_t *layer, float x1, float y1, float x2, float y2, float w, uint32_t col,
             lv_opa_t opa = LV_OPA_COVER)
{
    lv_draw_line_dsc_t d;
    lv_draw_line_dsc_init(&d);
    d.p1 = {x1, y1};
    d.p2 = {x2, y2};
    d.width = std::max<int32_t>(1, static_cast<int32_t>(std::lround(w)));
    d.round_start = 1;
    d.round_end = 1;
    d.color = lv_color_hex(col);
    d.opa = opa;
    lv_draw_line(layer, &d);
}

void draw_standby_preview_cb(lv_event_t *event)
{
    const auto face = static_cast<ClockFace>(reinterpret_cast<uintptr_t>(lv_event_get_user_data(event)));
    auto *obj = lv_event_get_current_target_obj(event);
    auto *layer = lv_event_get_layer(event);
    lv_area_t coords{};
    lv_obj_get_coords(obj, &coords);
    const float cx = (coords.x1 + coords.x2) * 0.5f;
    const float cy = (coords.y1 + coords.y2) * 0.5f;
    constexpr float kPi = 3.14159265f;

    // Pure AMOLED black dial interior
    pv_dot(layer, cx, cy, 114.0f, 0x050708);

    switch (face) {
    case ClockFace::Analog: {
        for (int i = 0; i < 60; ++i) {
            const bool major = (i % 5 == 0);
            const float rad = (static_cast<float>(i) * 6.0f - 90.0f) * (kPi / 180.0f);
            const float r1 = major ? 96.0f : 103.0f;
            const float r2 = 109.0f;
            pv_line(layer, cx + r1 * std::cos(rad), cy + r1 * std::sin(rad),
                    cx + r2 * std::cos(rad), cy + r2 * std::sin(rad),
                    major ? 3.0f : 1.0f, i == 0 ? ui::SEMANTIC_WARN : (major ? FOREGROUND : MUTED));
        }
        // Classic 10:10 watch hands
        pv_line(layer, cx, cy, cx - 42.0f, cy - 26.0f, 6.0f, FOREGROUND);
        pv_line(layer, cx, cy, cx + 56.0f, cy - 42.0f, 4.0f, FOREGROUND);
        pv_line(layer, cx - 10.0f, cy + 12.0f, cx + 18.0f, cy - 78.0f, 2.0f, ui::SEMANTIC_WARN);
        pv_dot(layer, cx, cy, 5.0f, ui::SEMANTIC_WARN);
        break;
    }
    case ClockFace::Digital: {
        pv_arc(layer, cx, cy, 108, 4, 225, 315, ui::SURFACE_2);
        pv_arc(layer, cx, cy, 108, 4, 225, 298, ACCENT);
        pv_dot(layer, cx - 28.0f, cy + 56.0f, 15.0f, ui::SURFACE_2);
        pv_dot(layer, cx + 28.0f, cy + 56.0f, 15.0f, ui::ACCENT_SOFT);
        pv_dot(layer, cx + 28.0f, cy + 56.0f, 4.0f, ACCENT);
        break;
    }
    case ClockFace::Orbit: {
        for (int i = 0; i < 60; ++i) {
            const bool major = (i % 5 == 0);
            const float rad = (static_cast<float>(i) * 6.0f - 90.0f) * (kPi / 180.0f);
            const float r1 = major ? 98.0f : 104.0f;
            const float r2 = 109.0f;
            pv_line(layer, cx + r1 * std::cos(rad), cy + r1 * std::sin(rad),
                    cx + r2 * std::cos(rad), cy + r2 * std::sin(rad),
                    major ? 2.5f : 1.0f, i == 0 ? ui::SEMANTIC_WARN : (major ? FOREGROUND : MUTED));
        }
        // Highlighted amber second sweep marker
        const float srad = -36.0f * (kPi / 180.0f);
        pv_line(layer, cx + 96.0f * std::cos(srad), cy + 96.0f * std::sin(srad),
                cx + 110.0f * std::cos(srad), cy + 110.0f * std::sin(srad), 3.0f, ui::SEMANTIC_WARN);
        break;
    }
    case ClockFace::PhotoPure:
    case ClockFace::PhotoStandby: {
        const bool with_clock = (face == ClockFace::PhotoStandby);
        const float py = with_clock ? (cy - 16.0f) : cy;
        const float pr = with_clock ? 50.0f : 64.0f;
        pv_dot(layer, cx - 58.0f, cy - 62.0f, 1.5f, 0xCBD5E1, LV_OPA_70);
        pv_dot(layer, cx + 64.0f, cy - 54.0f, 1.8f, 0xFFE8A3, LV_OPA_80);
        pv_dot(layer, cx + 72.0f, cy + 16.0f, 1.4f, 0xCBD5E1, LV_OPA_60);
        pv_dot(layer, cx - 70.0f, cy + 8.0f, 1.4f, 0x93C5FD, LV_OPA_70);
        // Glowing blue planet on pure black AMOLED space
        pv_dot(layer, cx, py, pr + 6.0f, 0x1D4ED8, LV_OPA_40);
        pv_dot(layer, cx, py, pr, 0x2563EB);
        pv_dot(layer, cx - pr * 0.28f, py - pr * 0.24f, pr * 0.44f, 0x3B82F6, LV_OPA_80);
        pv_dot(layer, cx + pr * 0.24f, py - pr * 0.04f, pr * 0.36f, 0x60A5FA, LV_OPA_70);
        pv_dot(layer, cx - pr * 0.16f, py + pr * 0.20f, pr * 0.32f, 0x34D399, LV_OPA_70);
        pv_dot(layer, cx + pr * 0.12f, py - pr * 0.36f, pr * 0.28f, 0xE2E8F0, LV_OPA_70);
        pv_dot(layer, cx - pr * 0.36f, py + pr * 0.36f, pr * 0.24f, 0xF8FAFC, LV_OPA_60);
        if (with_clock) {
            lv_draw_rect_dsc_t pill;
            lv_draw_rect_dsc_init(&pill);
            pill.bg_color = lv_color_hex(0x0B0F12);
            pill.bg_opa = LV_OPA_80;
            pill.radius = LV_RADIUS_CIRCLE;
            const lv_area_t pa{
                static_cast<int32_t>(cx - 48), static_cast<int32_t>(cy + 38),
                static_cast<int32_t>(cx + 48), static_cast<int32_t>(cy + 78),
            };
            lv_draw_rect(layer, &pill, &pa);
        }
        break;
    }
    case ClockFace::WeatherSplit: {
        // Pure AMOLED minimal split preview (exact reference photo layout!)
        ui::draw_weather_icon(layer, cx + 44.0f, cy - 26.0f, 52.0f, "300");
        break;
    }
    case ClockFace::TimeWeather: {
        // Minimal centered weather icon + slim horizontal temperature bar
        ui::draw_weather_icon(layer, cx, cy - 52.0f, 46.0f, "300");
        pv_line(layer, cx - 34.0f, cy + 68.0f, cx - 10.0f, cy + 68.0f, 3.0f, 0x46B8FF);
        pv_line(layer, cx - 10.0f, cy + 68.0f, cx + 14.0f, cy + 68.0f, 3.0f, 0xF4C860);
        pv_line(layer, cx + 14.0f, cy + 68.0f, cx + 34.0f, cy + 68.0f, 3.0f, 0xEA7B34);
        pv_dot(layer, cx + 12.0f, cy + 68.0f, 3.5f, 0xFFFFFF);
        break;
    }
    case ClockFace::WeatherStandby: {
        // Minimal weather focus: big hero weather icon above clean temperature
        ui::draw_weather_icon(layer, cx, cy - 34.0f, 58.0f, "300");
        break;
    }
    case ClockFace::Count:
        break;
    }
}

const StandbyMeta &meta_for_face(ClockFace face)
{
    for (const auto &m : kStandbyMetas) {
        if (m.face == face) return m;
    }
    return kStandbyMetas[0];
}

std::optional<ClockFace> parse_standby_face_id(std::string_view id)
{
    if (id == "photo_pure") return ClockFace::PhotoPure;
    if (id == "photo") return ClockFace::PhotoStandby;
    if (id == "weather_split") return ClockFace::WeatherSplit;
    if (id == "time_weather") return ClockFace::TimeWeather;
    if (id == "weather") return ClockFace::WeatherStandby;
    return std::nullopt;
}

void collect_faces_from_manifest(std::string_view raw, std::vector<ClockFace> &out)
{
    boost::system::error_code ec;
    auto doc = boost::json::parse(raw, ec);
    if (ec || !doc.is_object()) return;
    const auto *arr_val = doc.as_object().if_contains("standby_faces");
    if (!arr_val || !arr_val->is_array()) return;
    for (const auto &item : arr_val->as_array()) {
        if (!item.is_string()) continue;
        if (auto face = parse_standby_face_id(item.as_string())) {
            if (std::ranges::find(out, *face) == out.end()) {
                out.push_back(*face);
            }
        }
    }
}

void sync_standby_gallery()
{
    if (shell.standby_faces.empty()) return;
    const int count = static_cast<int>(shell.standby_faces.size());
    const int idx = std::clamp(shell.standby_preview_index, 0, count - 1);
    shell.standby_preview_index = idx;
    const ClockFace preview_face = shell.standby_faces[static_cast<size_t>(idx)];
    const auto &meta = meta_for_face(preview_face);
    const bool is_active = (preferences.clock_face == preview_face);

    if (shell.standby_title) {
        text_if_changed(shell.standby_title, tr(meta.title));
    }
    if (shell.standby_category) {
        text_if_changed(shell.standby_category, tr(meta.category));
        lv_obj_set_style_text_color(shell.standby_category, lv_color_hex(meta.accent), LV_PART_MAIN);
    }
    if (shell.standby_apply_btn && shell.standby_apply_label) {
        if (is_active) {
            lv_obj_set_style_bg_color(shell.standby_apply_btn, lv_color_hex(ui::SURFACE_2), LV_PART_MAIN);
            lv_obj_set_style_border_width(shell.standby_apply_btn, 1, LV_PART_MAIN);
            lv_obj_set_style_border_color(shell.standby_apply_btn, lv_color_hex(ACCENT), LV_PART_MAIN);
            lv_obj_set_style_text_color(shell.standby_apply_label, lv_color_hex(ACCENT), LV_PART_MAIN);
            const std::string txt = std::string(LV_SYMBOL_OK) + "  " + tr(words::active_standby);
            text_if_changed(shell.standby_apply_label, txt);
        } else {
            lv_obj_set_style_bg_color(shell.standby_apply_btn, lv_color_hex(ACCENT), LV_PART_MAIN);
            lv_obj_set_style_border_width(shell.standby_apply_btn, 0, LV_PART_MAIN);
            lv_obj_set_style_text_color(shell.standby_apply_label, lv_color_hex(BACKGROUND), LV_PART_MAIN);
            text_if_changed(shell.standby_apply_label, tr(words::set_standby));
        }
    }
    shell.standby_page.store(idx, std::memory_order_relaxed);
    for (size_t i = 0; i < shell.standby_dots.size(); ++i) {
        if (auto *dot = shell.standby_dots[i]) {
            const bool sel = (static_cast<int>(i) == idx);
            lv_obj_set_size(dot, sel ? 14 : 6, 6);
            lv_obj_set_style_bg_color(dot, lv_color_hex(sel ? FOREGROUND : INACTIVE_INDICATOR), LV_PART_MAIN);
        }
        if (i < shell.standby_rings.size() && shell.standby_rings[i]) {
            const bool active_face = (shell.standby_faces[i] == preferences.clock_face);
            const int32_t want_w = active_face ? 3 : 2;
            if (lv_obj_get_style_border_width(shell.standby_rings[i], LV_PART_MAIN) != want_w) {
                ui::invalidate_card_cache(shell.standby_rings[i]);
                lv_obj_set_style_border_width(shell.standby_rings[i], want_w, LV_PART_MAIN);
                lv_obj_set_style_border_color(shell.standby_rings[i],
                                              lv_color_hex(active_face ? ACCENT : ui::STROKE_SUBTLE), LV_PART_MAIN);
            }
        }
    }
}

void on_standby_page_changed(lv_event_t *event)
{
    auto *pager = lv_event_get_current_target_obj(event);
    if (!pager || shell.standby_faces.empty()) return;
    const int width = lv_obj_get_content_width(pager) > 0 ? lv_obj_get_content_width(pager) : ui::SCREEN_SIZE;
    const int max_page = static_cast<int>(shell.standby_faces.size()) - 1;
    const int scroll_x = lv_obj_get_scroll_x(pager);
    const int page = std::clamp((scroll_x + width / 2) / width, 0, max_page);
    if (page != shell.standby_preview_index) {
        shell.standby_preview_index = page;
        shell.standby_page.store(page, std::memory_order_relaxed);
    }
    sync_standby_gallery();
}

void rebuild_standby_gallery()
{
    shell.standby_faces = shell.available_standby_faces;
    lv_obj_clean(shell.standby_pager);
    lv_obj_clean(shell.standby_dot_bar);
    shell.standby_rings.clear();
    shell.standby_dots.clear();

    for (size_t i = 0; i < shell.standby_faces.size(); ++i) {
        const ClockFace face = shell.standby_faces[i];
        auto *slide = ui::grid_page(shell.standby_pager, static_cast<unsigned>(i));
        lv_obj_set_size(slide, ui::SCREEN_SIZE, 348);
        lv_obj_set_x(slide, static_cast<int32_t>(i) * ui::SCREEN_SIZE);

        // Snapshot-cached 240x240 wrapper so swiping across Analog/Orbit/Weather runs at locked 60 FPS!
        auto *card_box = pane(slide);
        lv_obj_remove_flag(card_box, LV_OBJ_FLAG_CLICKABLE);
        lv_obj_set_size(card_box, 240, 240);
        lv_obj_align(card_box, LV_ALIGN_TOP_MID, 0, 94);

        auto *bezel = pane(card_box);
        lv_obj_remove_flag(bezel, LV_OBJ_FLAG_CLICKABLE);
        lv_obj_set_size(bezel, 240, 240);
        lv_obj_center(bezel);
        lv_obj_set_style_radius(bezel, LV_RADIUS_CIRCLE, LV_PART_MAIN);
        lv_obj_set_style_bg_color(bezel, lv_color_hex(0x050708), LV_PART_MAIN);
        lv_obj_set_style_bg_opa(bezel, LV_OPA_COVER, LV_PART_MAIN);
        lv_obj_set_style_border_width(bezel, 2, LV_PART_MAIN);
        lv_obj_set_style_border_color(bezel, lv_color_hex(ui::STROKE_SUBTLE), LV_PART_MAIN);
        lv_obj_add_event_cb(bezel, draw_standby_preview_cb, LV_EVENT_DRAW_MAIN,
                            reinterpret_cast<void *>(static_cast<uintptr_t>(face)));
        shell.standby_rings.push_back(bezel);

        if (face == ClockFace::Digital) {
            auto *t = label(bezel, "10:09", &lv_font_montserrat_48, FOREGROUND);
            lv_obj_align(t, LV_ALIGN_CENTER, 0, -8);
        } else if (face == ClockFace::Orbit) {
            auto *h = label(bezel, "10", &lv_font_montserrat_48, FOREGROUND);
            lv_obj_align(h, LV_ALIGN_CENTER, 0, -24);
            auto *m = label(bezel, "09", &lv_font_montserrat_48, ACCENT);
            lv_obj_align(m, LV_ALIGN_CENTER, 0, 22);
        } else if (face == ClockFace::PhotoStandby) {
            auto *t = label(bezel, "10:09", &lv_font_montserrat_28, FOREGROUND);
            lv_obj_align(t, LV_ALIGN_CENTER, 0, 58);
        } else if (face == ClockFace::WeatherSplit) {
            auto *h = label(bezel, "07", &lv_font_montserrat_48, 0xFFFFFF);
            lv_obj_align(h, LV_ALIGN_CENTER, -44, -29);
            auto *m = label(bezel, "28", &lv_font_montserrat_48, 0xFFFFFF);
            lv_obj_align(m, LV_ALIGN_CENTER, -44, 29);
            auto *d = label(bezel, "06·26", ui::FONT_BODY, 0xFFFFFF);
            lv_obj_align(d, LV_ALIGN_CENTER, 44, 18);
            auto *w = label(bezel, "24°C", ui::FONT_BODY, 0xC8D0D8);
            lv_obj_align(w, LV_ALIGN_CENTER, 44, 38);
        } else if (face == ClockFace::TimeWeather) {
            auto *t = label(bezel, "07:28", &lv_font_montserrat_48, 0xFFFFFF);
            lv_obj_align(t, LV_ALIGN_CENTER, 0, 2);
            auto *w = label(bezel, "06·26  24°C", ui::FONT_BODY, 0xC8D0D8);
            lv_obj_align(w, LV_ALIGN_CENTER, 0, 40);
        } else if (face == ClockFace::WeatherStandby) {
            auto *t = label(bezel, "07:28", ui::FONT_BODY, MUTED);
            lv_obj_align(t, LV_ALIGN_TOP_MID, 0, 22);
            auto *w = label(bezel, "24°C", &lv_font_montserrat_48, 0xFFFFFF);
            lv_obj_align(w, LV_ALIGN_CENTER, 2, 24);
            auto *c = label(bezel, "18° / 28°", ui::FONT_BODY, MUTED);
            lv_obj_align(c, LV_ALIGN_CENTER, 0, 66);
        }

        ui::register_card_cache(card_box);

        auto *dot = rounded_strip(shell.standby_dot_bar, INACTIVE_INDICATOR);
        lv_obj_set_size(dot, 6, 6);
        shell.standby_dots.push_back(dot);
    }
}

} // namespace

void refresh_standby_catalog(const WatchCore &system)
{
    const auto revision = shell.standby_catalog_revision.load();
    if (revision == shell.standby_catalog_seen) return;
    std::vector<ClockFace> faces{BUILTIN_CLOCK_FACES.begin(), BUILTIN_CLOCK_FACES.end()};
    std::vector<std::string> paths;
    for (const auto &app : system.list_apps()) {
        const auto &manifest = app.manifest;
        if (manifest.kind != core::AppKind::Runtime || manifest.app_path.empty()) continue;
        const auto path = manifest.app_path + "/manifest.json";
        if (watch::system_apps::reserved(manifest.id)) {
            if (auto raw = watch::system_apps::resource(path)) collect_faces_from_manifest(*raw, faces);
        } else {
            paths.push_back(path);
        }
    }
    std::sort(paths.begin(), paths.end());
    for (const auto &path : paths) {
        struct stat info{};
        if (stat(path.c_str(), &info) != 0) continue;
        if (!S_ISREG(info.st_mode) || info.st_size <= 0 || info.st_size > 16384) continue;
        std::unique_ptr<FILE, decltype(&fclose)> file(fopen(path.c_str(), "rb"), fclose);
        if (!file) continue;
        std::string raw(static_cast<size_t>(info.st_size), '\0');
        if (fread(raw.data(), 1, raw.size(), file.get()) != raw.size()) continue;
        collect_faces_from_manifest(raw, faces);
    }
    if (revision != shell.standby_catalog_revision.load()) return;
    shell.available_standby_faces = std::move(faces);
    shell.standby_catalog_seen = revision;
}

std::string timeout_label(int seconds)
{
    if (seconds == 0) {
        return tr(words::never);
    }
    return seconds < 60 ? std::to_string(seconds) + tr(words::seconds) : std::to_string(seconds / 60) + tr(words::minutes);
}

lv_obj_t *setting_menu_row(lv_obj_t *parent, watch::Text title, const char *symbol, uint32_t icon_color,
                           Panel destination, lv_event_cb_t draw_badge = nullptr)
{
    const auto row = ui::card(parent, tr(title), {
        .subtitle = "",
        .icon_symbol = symbol,
        .icon_color = icon_color,
        .right_width = 16,
        .subtitle_font = ui::FONT_BODY,
    });
    bind_locale(row.title, title);
    bind_action(row.root, LV_EVENT_SHORT_CLICKED, open_setting(destination));
    if (draw_badge && row.badge) {
        lv_obj_add_event_cb(row.badge, draw_badge, LV_EVENT_DRAW_MAIN_END, nullptr);
    }
    auto *chevron = label(row.right, LV_SYMBOL_RIGHT, &lv_font_montserrat_14, MUTED);
    lv_obj_align(chevron, LV_ALIGN_RIGHT_MID, 0, 0);
    return row.subtitle;
}

lv_obj_t *settings_caption(lv_obj_t *list, const char *text)
{
    auto *caption = label(list, text, ui::FONT_BODY, MUTED);
    lv_obj_set_width(caption, LV_PCT(100));
    lv_obj_set_style_pad_hor(caption, 20, LV_PART_MAIN);
    return caption;
}

struct SliderDispatch {
    Action preview;
    Action commit;
    int64_t last_preview_us = 0;
};

lv_obj_t *level_slider(lv_obj_t *page, int y, Action preview_action, Action commit_action, int minimum)
{
    auto *slider = lv_slider_create(page);
    lv_obj_remove_flag(slider, LV_OBJ_FLAG_GESTURE_BUBBLE);
    lv_slider_set_range(slider, minimum, 100);
    lv_obj_set_style_bg_color(slider, lv_color_hex(ui::SURFACE_2), LV_PART_MAIN);
    lv_obj_set_style_bg_color(slider, lv_color_hex(ACCENT), LV_PART_INDICATOR);
    lv_obj_set_style_bg_color(slider, lv_color_hex(FOREGROUND), LV_PART_KNOB);
    lv_obj_set_ext_click_area(slider, 19);
    place(slider, 286, 18, 0, y);

    auto *dispatch = new SliderDispatch{preview_action, commit_action, 0};
    lv_obj_add_event_cb(slider, [](lv_event_t *event) {
        auto *d = static_cast<SliderDispatch *>(lv_event_get_user_data(event));
        const int64_t now = esp_timer_get_time();
        if (now - d->last_preview_us < 50'000) {
            return;
        }
        d->last_preview_us = now;
        const auto value = lv_slider_get_value(lv_event_get_target_obj(event));
        const UiEvent command{d->preview, core::INVALID_APP_ID, value};
        post_control_input(command);
    }, LV_EVENT_VALUE_CHANGED, dispatch);
    lv_obj_add_event_cb(slider, [](lv_event_t *event) {
        auto *d = static_cast<SliderDispatch *>(lv_event_get_user_data(event));
        const auto value = lv_slider_get_value(lv_event_get_target_obj(event));
        const UiEvent command{d->commit, core::INVALID_APP_ID, value};
        post_control_input(command);
    }, LV_EVENT_RELEASED, dispatch);
    lv_obj_add_event_cb(slider, [](lv_event_t *event) {
        delete static_cast<SliderDispatch *>(lv_event_get_user_data(event));
    }, LV_EVENT_DELETE, dispatch);
    return slider;
}

LevelPage level_page(lv_obj_t *parent, watch::Text title, Action preview_action, Action commit_action, int minimum)
{
    auto *page = panel_page(parent, title);
    auto *value = label(page, "", ui::FONT_DISPLAY, ACCENT);
    lv_obj_align(value, LV_ALIGN_TOP_MID, 0, 139);
    auto *slider = level_slider(page, 245, preview_action, commit_action, minimum);
    const auto low = std::to_string(minimum) + "%";
    auto *min_label = label(page, low.c_str(), ui::FONT_BODY, MUTED);
    auto *max_label = label(page, "100%", ui::FONT_BODY, MUTED);
    lv_obj_align(min_label, LV_ALIGN_TOP_MID, -133, 289);
    lv_obj_align(max_label, LV_ALIGN_TOP_MID, 130, 289);
    return {page, {slider, value}};
}

void draw_sun_glyph(lv_layer_t *layer, float cx, float cy, uint32_t color)
{
    pv_dot(layer, cx, cy, 5.0f, color);

    constexpr float diagonal = 0.7071f;
    constexpr std::array<std::array<float, 2>, 8> directions{{
        {1, 0}, {diagonal, diagonal}, {0, 1}, {-diagonal, diagonal},
        {-1, 0}, {-diagonal, -diagonal}, {0, -1}, {diagonal, -diagonal},
    }};
    for (const auto &[dx, dy] : directions) {
        pv_line(layer, cx + 8 * dx, cy + 8 * dy, cx + 11 * dx, cy + 11 * dy, 2, color);
    }
}

void draw_brightness_icon_cb(lv_event_t *event)
{
    lv_area_t bounds{};
    lv_obj_get_coords(lv_event_get_current_target_obj(event), &bounds);
    draw_sun_glyph(lv_event_get_layer(event), bounds.x1 + 33.0f, (bounds.y1 + bounds.y2) * 0.5f, ACCENT);
}

void draw_brightness_badge_cb(lv_event_t *event)
{
    lv_area_t bounds{};
    lv_obj_get_coords(lv_event_get_current_target_obj(event), &bounds);
    draw_sun_glyph(lv_event_get_layer(event), (bounds.x1 + bounds.x2) * 0.5f,
                   (bounds.y1 + bounds.y2) * 0.5f, ui::SEMANTIC_WARN);
}

void draw_awake_icon_cb(lv_event_t *event)
{
    auto *button = lv_event_get_current_target_obj(event);
    auto *layer = lv_event_get_layer(event);
    lv_area_t bounds{};
    lv_obj_get_coords(button, &bounds);
    const int32_t cx = (bounds.x1 + bounds.x2) / 2;
    const int32_t cy = (bounds.y1 + bounds.y2) / 2;
    const uint32_t color = lv_obj_has_state(button, LV_STATE_CHECKED) ? ui::ACCENT_FG : FOREGROUND;

    lv_draw_rect_dsc_t screen;
    lv_draw_rect_dsc_init(&screen);
    screen.bg_opa = LV_OPA_TRANSP;
    screen.border_color = lv_color_hex(color);
    screen.border_width = 2;
    screen.radius = 3;
    const lv_area_t frame{cx - 13, cy - 10, cx + 13, cy + 6};
    lv_draw_rect(layer, &screen, &frame);
    pv_line(layer, cx, cy + 6, cx, cy + 10, 2, color);
    pv_line(layer, cx - 5, cy + 10, cx + 5, cy + 10, 2, color);
}

LevelControl quick_capsule_slider(lv_obj_t *page, watch::Text title, const char *symbol, uint32_t fill_color,
                                  int y, Action preview_action, Action commit_action, int minimum)
{
    auto *slider = lv_slider_create(page);
    lv_obj_remove_style_all(slider);
    lv_obj_remove_flag(slider, LV_OBJ_FLAG_GESTURE_BUBBLE);
    lv_slider_set_range(slider, minimum, 100);
    place(slider, 320, 58, 0, y);
    lv_obj_set_style_radius(slider, LV_RADIUS_CIRCLE, LV_PART_MAIN);
    lv_obj_set_style_bg_opa(slider, LV_OPA_COVER, LV_PART_MAIN);
    lv_obj_set_style_bg_color(slider, lv_color_hex(ui::SURFACE_1), LV_PART_MAIN);
    lv_obj_set_style_border_width(slider, 1, LV_PART_MAIN);
    lv_obj_set_style_border_color(slider, lv_color_hex(ui::STROKE_SUBTLE), LV_PART_MAIN);
    lv_obj_set_style_radius(slider, LV_RADIUS_CIRCLE, LV_PART_INDICATOR);
    lv_obj_set_style_bg_opa(slider, LV_OPA_COVER, LV_PART_INDICATOR);
    lv_obj_set_style_bg_color(slider, lv_color_hex(fill_color), LV_PART_INDICATOR);
    lv_obj_set_style_opa(slider, LV_OPA_TRANSP, LV_PART_KNOB);

    if (symbol) {
        auto *ic = label(slider, symbol, &lv_font_montserrat_20, FOREGROUND);
        lv_obj_remove_flag(ic, LV_OBJ_FLAG_CLICKABLE);
        lv_obj_align(ic, LV_ALIGN_LEFT_MID, 22, 0);
    }
    auto *caption = label(slider, title, &lv_font_montserrat_20, FOREGROUND);
    lv_obj_remove_flag(caption, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_align(caption, LV_ALIGN_LEFT_MID, 54, 0);
    auto *value = label(slider, "", &lv_font_montserrat_20, FOREGROUND);
    lv_obj_remove_flag(value, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_align(value, LV_ALIGN_RIGHT_MID, -22, 0);

    auto *dispatch = new SliderDispatch{preview_action, commit_action, 0};
    lv_obj_add_event_cb(slider, [](lv_event_t *event) {
        auto *d = static_cast<SliderDispatch *>(lv_event_get_user_data(event));
        const int64_t now = esp_timer_get_time();
        if (now - d->last_preview_us < 50'000) {
            return;
        }
        d->last_preview_us = now;
        const auto val = lv_slider_get_value(lv_event_get_target_obj(event));
        const UiEvent command{d->preview, core::INVALID_APP_ID, val};
        post_control_input(command);
    }, LV_EVENT_VALUE_CHANGED, dispatch);
    lv_obj_add_event_cb(slider, [](lv_event_t *event) {
        auto *d = static_cast<SliderDispatch *>(lv_event_get_user_data(event));
        const auto val = lv_slider_get_value(lv_event_get_target_obj(event));
        const UiEvent command{d->commit, core::INVALID_APP_ID, val};
        post_control_input(command);
    }, LV_EVENT_RELEASED, dispatch);
    lv_obj_add_event_cb(slider, [](lv_event_t *event) {
        delete static_cast<SliderDispatch *>(lv_event_get_user_data(event));
    }, LV_EVENT_DELETE, dispatch);

    return {slider, value};
}

lv_obj_t *quick_toggle_tile(lv_obj_t *page, int x, const char *symbol, UiEvent event)
{
    auto *btn = ui::circle_button(page, 72, symbol, &lv_font_montserrat_28,
                                  ui::SURFACE_1, FOREGROUND, ui::STROKE_SUBTLE, 1);
    lv_obj_align(btn, LV_ALIGN_TOP_MID, x, 110);
    lv_obj_set_style_bg_color(btn, lv_color_hex(ACCENT), LV_STATE_CHECKED);
    lv_obj_set_style_border_width(btn, 0, LV_STATE_CHECKED);
    if (auto *ic = lv_obj_get_child(btn, 0)) {
        lv_obj_set_style_text_color(ic, lv_color_hex(ui::ACCENT_FG), LV_STATE_CHECKED);
    }
    bind_action(btn, LV_EVENT_SHORT_CLICKED, event);
    return btn;
}

void set_quick_toggle_active(lv_obj_t *btn, bool active)
{
    if (lv_obj_has_state(btn, LV_STATE_CHECKED) == active) {
        return;
    }
    lv_obj_set_state(btn, LV_STATE_CHECKED, active);
    if (auto *ic = lv_obj_get_child(btn, 0)) {
        lv_obj_set_style_text_color(ic, lv_color_hex(active ? ui::ACCENT_FG : FOREGROUND), LV_PART_MAIN);
    }
}

ChoiceRow choice_row(lv_obj_t *list, const char *title, UiEvent event)
{
    const auto row = ui::card(list, title, {.right_width = 24, .compact = true});
    bind_action(row.root, LV_EVENT_SHORT_CLICKED, event);
    auto *check = label(row.right, LV_SYMBOL_OK, &lv_font_montserrat_20, ACCENT);
    lv_obj_align(check, LV_ALIGN_RIGHT_MID, 0, 0);
    return {row.root, row.title, check};
}

void update_choice(const ChoiceRow &row, bool active)
{
    lv_obj_set_flag(row.check, LV_OBJ_FLAG_HIDDEN, !active);
    lv_obj_set_state(row.root, LV_STATE_CHECKED, active);
}

ui::Card settings_value_row(lv_obj_t *list, watch::Text title)
{
    const auto row = ui::card(list, tr(title), {.subtitle = "-", .subtitle_font = ui::FONT_BODY});
    lv_obj_remove_flag(row.root, LV_OBJ_FLAG_CLICKABLE);
    bind_locale(row.title, title);
    lv_obj_set_style_text_color(row.title, lv_color_hex(MUTED), LV_PART_MAIN);
    lv_obj_set_style_text_color(row.subtitle, lv_color_hex(FOREGROUND), LV_PART_MAIN);
    return row;
}

lv_obj_t *hold_confirm_button(lv_obj_t *parent, watch::Text title, uint32_t color, UiEvent event)
{
    auto *control = ui::button(parent, tr(title), color);
    bind_locale(lv_obj_get_child(control, 0), title);
    ui::attach_hold_confirm(
        control, ui::FG_PRIMARY, false, 780,
        [event] {
            if (xQueueSend(shell.events, &event, 0) != pdTRUE) {
                shell.toast.show(tr(words::confirm_queue_busy), ui::SEMANTIC_WARN, 1600);
            }
        },
        [] { shell.toast.show(tr(words::hold_to_confirm), ui::SEMANTIC_WARN, 1600); });
    return control;
}

void place_confirmation_actions(lv_obj_t *parent, UiEvent event)
{
    place(button(parent, words::cancel, ui::SURFACE_1, {Action::Back}), 116, 56, -91, 322);
    place(hold_confirm_button(parent, words::hold_to_confirm, ui::SEMANTIC_DANGER, event), 170, 56, 61, 322);
}

void power_circle(lv_obj_t *page, watch::Text title, const char *symbol, uint32_t accent, int x, Action action)
{
    constexpr int diameter = 124;
    auto *control = ui::button(page, tr(title), ui::SURFACE_1);
    bind_locale(lv_obj_get_child(control, 0), title);
    place(control, diameter, diameter, x, 164);
    lv_obj_set_style_radius(control, LV_RADIUS_CIRCLE, LV_PART_MAIN);
    lv_obj_set_style_border_width(control, 2, LV_PART_MAIN);
    lv_obj_set_style_border_color(control, lv_color_hex(accent), LV_PART_MAIN);
    lv_obj_align(lv_obj_get_child(control, 0), LV_ALIGN_CENTER, 0, 26);

    auto *halo = ui::icon_badge(control, 52, symbol, &lv_font_montserrat_28, accent, ui::SURFACE_1);
    lv_obj_align(halo, LV_ALIGN_CENTER, 0, -16);

    lv_obj_add_flag(control, LV_OBJ_FLAG_ADV_HITTEST);
    lv_obj_add_event_cb(control, [](lv_event_t *event) {
        auto *hit = lv_event_get_hit_test_info(event);
        lv_area_t bounds{};
        lv_obj_get_coords(lv_event_get_target_obj(event), &bounds);
        const int dx = 2 * hit->point->x - bounds.x1 - bounds.x2;
        const int dy = 2 * hit->point->y - bounds.y1 - bounds.y2;
        hit->res = dx * dx + dy * dy <= diameter * diameter;
    }, LV_EVENT_HIT_TEST, nullptr);

    ui::attach_hold_confirm(
        control, accent, true, 780,
        [action] {
            const UiEvent ev{action};
            if (xQueueSend(shell.events, &ev, 0) != pdTRUE) {
                shell.toast.show(tr(words::confirm_queue_busy), ui::SEMANTIC_WARN, 1600);
            }
        },
        [] { shell.toast.show(tr(words::hold_to_confirm), ui::SEMANTIC_WARN, 1600); });
}

void initialize_panel(lv_obj_t *top)
{
    shell.overlay = pane(top);
    lv_obj_set_style_bg_color(shell.overlay, lv_color_hex(BACKGROUND), LV_PART_MAIN);
    lv_obj_set_style_bg_opa(shell.overlay, LV_OPA_COVER, LV_PART_MAIN);
    lv_obj_add_flag(shell.overlay, LV_OBJ_FLAG_CLICKABLE);

    shell.settings = panel_page(shell.overlay, words::settings, false);
    auto *settings_list = ui::card_list(shell.settings);
    setting_menu_row(settings_list, words::background_activity, LV_SYMBOL_LIST, ui::SEMANTIC_INFO, Panel::Background);
    shell.wifi_summary = setting_menu_row(settings_list, words::wifi, LV_SYMBOL_WIFI, ui::SEMANTIC_INFO, Panel::Wifi);
    bind_locale(setting_menu_row(settings_list, words::bluetooth, LV_SYMBOL_BLUETOOTH, ui::SEMANTIC_INFO, Panel::Bluetooth),
                words::connected_devices, ui::set_card_subtitle);
    shell.brightness_summary = setting_menu_row(settings_list, words::brightness, "", ui::SEMANTIC_WARN,
                                                Panel::Brightness, draw_brightness_badge_cb);
    shell.volume_summary = setting_menu_row(settings_list, words::volume, LV_SYMBOL_VOLUME_MAX, ui::SEMANTIC_PURPLE, Panel::Volume);
    shell.timeout_summary = setting_menu_row(settings_list, words::timeout, LV_SYMBOL_POWER, ui::ACCENT_PRIMARY, Panel::Timeout);
    shell.language_summary = setting_menu_row(settings_list, words::language, LV_SYMBOL_KEYBOARD, ui::SEMANTIC_INFO, Panel::Language);
    bind_locale(setting_menu_row(settings_list, words::storage, LV_SYMBOL_DRIVE, ui::SEMANTIC_WARN, Panel::Storage),
                words::storage_summary, ui::set_card_subtitle);
    setting_menu_row(settings_list, words::installed_apps, LV_SYMBOL_LIST, ui::ACCENT_PRIMARY, Panel::InstalledApps);
    bind_locale(setting_menu_row(settings_list, words::controls, LV_SYMBOL_SETTINGS, ui::ACCENT_PRIMARY, Panel::Controls),
                words::bottom_mode, ui::set_card_subtitle);
    shell.about_summary = setting_menu_row(settings_list, words::about, LV_SYMBOL_LIST, MUTED, Panel::About);

    shell.quick = pane(shell.overlay);
    auto *header = pane(shell.quick);
    place(header, 272, 38, 0, 50);
    lv_obj_remove_flag(header, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_set_flex_flow(header, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(header, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_set_style_pad_column(header, 16, LV_PART_MAIN);
    shell.quick_clock = label(header, "--:--", &lv_font_montserrat_28, FOREGROUND);
    shell.quick_power = label(header, "--%", &lv_font_montserrat_20, MUTED);
    shell.quick_wifi_btn = quick_toggle_tile(shell.quick, -123, LV_SYMBOL_WIFI, {Action::ToggleWifi});
    shell.quick_mute_btn = quick_toggle_tile(shell.quick, -41, LV_SYMBOL_MUTE, {Action::ToggleMute});
    shell.quick_awake_btn = quick_toggle_tile(shell.quick, 41, nullptr, {Action::ToggleKeepAwake});
    lv_obj_add_event_cb(shell.quick_awake_btn, draw_awake_icon_cb, LV_EVENT_DRAW_MAIN_END, nullptr);
    quick_toggle_tile(shell.quick, 123, LV_SYMBOL_SETTINGS, {Action::Settings});

    shell.quick_brightness = quick_capsule_slider(
        shell.quick, words::brightness, nullptr, ui::ACCENT_SOFT, 214,
        Action::BrightnessPreview, Action::Brightness, 5);
    lv_obj_add_event_cb(shell.quick_brightness.slider, draw_brightness_icon_cb, LV_EVENT_DRAW_MAIN_END, nullptr);
    shell.quick_volume = quick_capsule_slider(
        shell.quick, words::volume, LV_SYMBOL_VOLUME_MAX, ui::SURFACE_2, 290,
        Action::VolumePreview, Action::Volume, 0);
    auto *quick_close_cue = rounded_strip(shell.quick, INACTIVE_INDICATOR);
    place(quick_close_cue, 56, 5, 0, 420);

    shell.clock_page = pane(shell.overlay);
    lv_obj_set_style_bg_color(shell.clock_page, lv_color_hex(BACKGROUND), LV_PART_MAIN);
    lv_obj_set_style_bg_opa(shell.clock_page, LV_OPA_COVER, LV_PART_MAIN);

    // Horizontal swipe visual preview gallery (full upper 3/4 touch zone, cached at 60 FPS)
    shell.standby_pager = ui::grid(shell.clock_page, on_standby_page_changed);
    lv_obj_set_size(shell.standby_pager, ui::SCREEN_SIZE, 348);
    lv_obj_set_pos(shell.standby_pager, 0, 0);

    // Top category + standby style title (non-clickable so touches pass straight to standby_pager)
    shell.standby_category = label(shell.clock_page, "", ui::FONT_BODY, ui::SEMANTIC_WARN);
    lv_obj_remove_flag(shell.standby_category, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_set_width(shell.standby_category, 220);
    lv_obj_set_style_text_align(shell.standby_category, LV_TEXT_ALIGN_CENTER, LV_PART_MAIN);
    lv_obj_align(shell.standby_category, LV_ALIGN_TOP_MID, 0, 26);

    shell.standby_title = label(shell.clock_page, "", ui::FONT_TITLE, FOREGROUND);
    lv_obj_remove_flag(shell.standby_title, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_set_width(shell.standby_title, 260);
    lv_obj_set_style_text_align(shell.standby_title, LV_TEXT_ALIGN_CENTER, LV_PART_MAIN);
    lv_obj_align(shell.standby_title, LV_ALIGN_TOP_MID, 0, 52);

    // Bottom "Set as Default Standby" button
    shell.standby_apply_btn = lv_button_create(shell.clock_page);
    lv_obj_remove_style_all(shell.standby_apply_btn);
    lv_obj_set_size(shell.standby_apply_btn, 224, 48);
    lv_obj_align(shell.standby_apply_btn, LV_ALIGN_TOP_MID, 0, 354);
    lv_obj_set_style_radius(shell.standby_apply_btn, LV_RADIUS_CIRCLE, LV_PART_MAIN);
    lv_obj_set_style_bg_opa(shell.standby_apply_btn, LV_OPA_COVER, LV_PART_MAIN);
    lv_obj_set_style_bg_color(shell.standby_apply_btn, lv_color_hex(ACCENT), LV_PART_MAIN);
    lv_obj_set_style_opa(shell.standby_apply_btn, LV_OPA_80, LV_STATE_PRESSED);
    shell.standby_apply_label = label(shell.standby_apply_btn, tr(words::set_standby),
                                      &lv_font_montserrat_20, BACKGROUND);
    lv_obj_center(shell.standby_apply_label);
    lv_obj_add_event_cb(shell.standby_apply_btn, [](lv_event_t *) {
        const auto index = static_cast<size_t>(shell.standby_preview_index);
        if (index < shell.standby_faces.size() && !ui::is_tap_suppressed()) {
            post_control_input({Action::SetClockFace, core::INVALID_APP_ID,
                                static_cast<int>(shell.standby_faces[index])});
        }
    }, LV_EVENT_SHORT_CLICKED, nullptr);

    // Bottom dynamic gallery page indicator
    shell.standby_dot_bar = pane(shell.clock_page);
    lv_obj_remove_flag(shell.standby_dot_bar, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_set_size(shell.standby_dot_bar, 180, 12);
    lv_obj_align(shell.standby_dot_bar, LV_ALIGN_TOP_MID, 0, 418);
    lv_obj_set_flex_flow(shell.standby_dot_bar, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(shell.standby_dot_bar, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_set_style_pad_column(shell.standby_dot_bar, 7, LV_PART_MAIN);

    shell.language_page = panel_page(shell.overlay, words::language);
    auto *languages = ui::card_list(shell.language_page);
    shell.language_checks[0] = choice_row(languages, "English",
        {Action::SetLanguage, core::INVALID_APP_ID, static_cast<int>(watch::Language::English)});
    shell.language_checks[1] = choice_row(languages, "简体中文",
        {Action::SetLanguage, core::INVALID_APP_ID, static_cast<int>(watch::Language::Chinese)});

    shell.brightness = level_page(shell.overlay, words::brightness, Action::BrightnessPreview, Action::Brightness, 5);
    shell.volume = level_page(shell.overlay, words::volume, Action::VolumePreview, Action::Volume, 0);
    shell.timeout_page = panel_page(shell.overlay, words::screen_off);
    auto *timeouts = ui::card_list(shell.timeout_page);
    for (size_t i = 0; i < watch::SCREEN_TIMEOUTS.size(); ++i) {
        const int seconds = watch::SCREEN_TIMEOUTS[i];
        const auto title = timeout_label(seconds);
        shell.timeout_checks[i] = choice_row(timeouts, title.c_str(),
            {Action::Timeout, core::INVALID_APP_ID, seconds});
    }

    shell.wifi = panel_page(shell.overlay, words::wifi);
    auto *toggle = button(shell.wifi, "Turn on", ACCENT, {Action::ToggleWifi});
    place(toggle, 150, 49, -83, 94);
    shell.wifi_toggle = lv_obj_get_child(toggle, 0);
    auto *mode = button(shell.wifi, "", SURFACE, {Action::SwitchWifiMode});
    place(mode, 166, 49, 83, 94);
    shell.wifi_mode = lv_obj_get_child(mode, 0);
    shell.wifi_scan = button(shell.wifi, words::scan, SURFACE, {Action::Scan});
    place(shell.wifi_scan, 88, 44, 116, 151);
    shell.wifi_status = label(shell.wifi, "", ui::FONT_BODY, MUTED);
    lv_obj_set_width(shell.wifi_status, 224);
    lv_obj_align(shell.wifi_status, LV_ALIGN_TOP_MID, -46, 158);
    shell.network_list = ui::card_list(shell.wifi, 209);
    shell.wifi_hotspot_list = ui::card_list(shell.wifi, 209);
    shell.wifi_hotspot_name = ui::card(shell.wifi_hotspot_list, "",
                                      {.subtitle = "", .right_width = 16, .wrap_text = true});
    bind_locale(shell.wifi_hotspot_name.title, words::wifi_hotspot_name);
    lv_obj_center(label(shell.wifi_hotspot_name.right, LV_SYMBOL_RIGHT, &lv_font_montserrat_14, MUTED));
    bind_action(shell.wifi_hotspot_name.root, LV_EVENT_SHORT_CLICKED, {Action::EditHotspotName});
    shell.wifi_hotspot_password = ui::card(shell.wifi_hotspot_list, "",
                                          {.subtitle = "", .right_width = 16, .wrap_text = true});
    bind_locale(shell.wifi_hotspot_password.title, words::wifi_hotspot_password);
    lv_obj_center(label(shell.wifi_hotspot_password.right, LV_SYMBOL_RIGHT, &lv_font_montserrat_14, MUTED));
    bind_action(shell.wifi_hotspot_password.root, LV_EVENT_SHORT_CLICKED, {Action::EditHotspotPassword});

    shell.bluetooth = panel_page(shell.overlay, words::bluetooth);
    shell.bluetooth_scan = button(shell.bluetooth, words::bluetooth_scan, ACCENT, {Action::BluetoothScan});
    place(shell.bluetooth_scan, 156, 48, -83, 94);
    shell.bluetooth_stop = button(shell.bluetooth, words::bluetooth_stop, SURFACE, {Action::BluetoothStop});
    place(shell.bluetooth_stop, 156, 48, 83, 94);
    shell.bluetooth_status = label(shell.bluetooth, "", ui::FONT_BODY, MUTED);
    lv_obj_set_width(shell.bluetooth_status, SETTINGS_CARD_WIDTH);
    lv_obj_set_style_text_align(shell.bluetooth_status, LV_TEXT_ALIGN_CENTER, 0);
    lv_obj_align(shell.bluetooth_status, LV_ALIGN_TOP_MID, 0, 157);
    shell.bluetooth_list = ui::card_list(shell.bluetooth, 192);

    shell.wifi_details = panel_page(shell.overlay, words::wifi_details_title);
    auto *addresses = ui::card_list(shell.wifi_details);
    shell.wifi_details_connection = ui::card(addresses, "", {.subtitle = "", .wrap_text = true});
    lv_obj_remove_flag(shell.wifi_details_connection.root, LV_OBJ_FLAG_CLICKABLE);
    shell.wifi_details_connect = ui::card(addresses, "", {.compact = true});
    bind_action(shell.wifi_details_connect.root, LV_EVENT_SHORT_CLICKED, {Action::WifiConnectSaved});
    shell.wifi_details_forget = ui::card(addresses, "", {.icon_symbol = LV_SYMBOL_TRASH,
                                                       .icon_color = ui::SEMANTIC_DANGER, .compact = true});
    bind_locale(shell.wifi_details_forget.title, words::wifi_forget);
    bind_action(shell.wifi_details_forget.root, LV_EVENT_SHORT_CLICKED, {Action::WifiForget});
    for (size_t i = 0; i < wifi_address_titles.size(); ++i) {
        shell.wifi_address_rows[i] = settings_value_row(addresses, wifi_address_titles[i]);
    }

    const auto editor = ui::page(shell.overlay, "", true, [](lv_event_t *) { post_control_input({Action::Back}); });
    shell.password_page = editor.root;
    shell.password_heading = editor.heading;
    shell.password_title = label(shell.password_page, "", ui::FONT_BODY, MUTED);
    lv_obj_set_width(shell.password_title, 280);
    lv_label_set_long_mode(shell.password_title, LV_LABEL_LONG_DOT);
    lv_obj_set_style_text_align(shell.password_title, LV_TEXT_ALIGN_CENTER, LV_PART_MAIN);
    lv_obj_align(shell.password_title, LV_ALIGN_TOP_MID, 0, 82);
    shell.keyboard.create(shell.password_page);
    lv_obj_add_flag(shell.password_page, LV_OBJ_FLAG_HIDDEN);

    shell.about = panel_page(shell.overlay, words::about);
    auto *system_name = label(shell.about, SYSTEM_NAME, ui::FONT_TITLE, ACCENT);
    lv_obj_align(system_name, LV_ALIGN_TOP_MID, 0, 118);
    auto *device = label(shell.about, "Waveshare 1.75C", ui::FONT_BODY, FOREGROUND);
    lv_obj_align(device, LV_ALIGN_TOP_MID, 0, 165);
    auto *info = label(shell.about, words::hardware, ui::FONT_BODY, FOREGROUND);
    lv_obj_set_style_text_align(info, LV_TEXT_ALIGN_CENTER, LV_PART_MAIN);
    lv_obj_set_style_text_line_space(info, 7, LV_PART_MAIN);
    lv_obj_align(info, LV_ALIGN_TOP_MID, 0, 207);
    shell.about_memory = label(shell.about, "", ui::FONT_BODY, FOREGROUND);
    lv_obj_align(shell.about_memory, LV_ALIGN_TOP_MID, 0, 343);
    shell.about_power = label(shell.about, "", ui::FONT_BODY, MUTED);
    lv_obj_align(shell.about_power, LV_ALIGN_TOP_MID, 0, 377);

    shell.storage_page = panel_page(shell.overlay, words::storage);
    auto *storage_list = ui::card_list(shell.storage_page);
    shell.storage_used = settings_value_row(storage_list, words::storage_used).subtitle;
    shell.storage_available = settings_value_row(storage_list, words::storage_available).subtitle;
    const auto clean = ui::card(storage_list, tr(words::clean_residue), {.icon_symbol = LV_SYMBOL_TRASH,
                                                                     .icon_color = ui::SEMANTIC_DANGER});
    bind_locale(clean.title, words::clean_residue);
    bind_action(clean.root, LV_EVENT_SHORT_CLICKED, {Action::ClearResidue});
    shell.storage_result = settings_caption(storage_list, "");
    lv_obj_add_flag(shell.storage_result, LV_OBJ_FLAG_HIDDEN);

    // Unified Danger Confirmation Modal (06-confirm-toast.png) for Storage Residue Cleanup
    shell.storage_confirm = pane(shell.overlay);
    auto *clean_badge = ui::icon_badge(shell.storage_confirm, 64, LV_SYMBOL_TRASH, &lv_font_montserrat_28,
                                       ui::SEMANTIC_DANGER, ui::BG_CANVAS);
    lv_obj_set_style_border_width(clean_badge, 1, LV_PART_MAIN);
    lv_obj_set_style_border_color(clean_badge, lv_color_hex(ui::blend_hex(ui::BG_CANVAS, ui::SEMANTIC_DANGER, 45)), LV_PART_MAIN);
    lv_obj_align(clean_badge, LV_ALIGN_TOP_MID, 0, 110);
    auto *clean_title = label(shell.storage_confirm, words::clean_confirm, ui::FONT_TITLE, FOREGROUND);
    lv_obj_align(clean_title, LV_ALIGN_TOP_MID, 0, 188);
    auto *prompt = label(shell.storage_confirm, words::clean_prompt, ui::FONT_BODY, MUTED);
    lv_obj_set_width(prompt, 280);
    lv_obj_set_style_text_align(prompt, LV_TEXT_ALIGN_CENTER, LV_PART_MAIN);
    lv_obj_align(prompt, LV_ALIGN_TOP_MID, 0, 232);
    place_confirmation_actions(shell.storage_confirm, {Action::ConfirmClearResidue});

    shell.installed_apps = panel_page(shell.overlay, words::installed_apps);
    shell.app_management_status = label(shell.installed_apps, "", ui::FONT_BODY, MUTED);
    lv_obj_set_width(shell.app_management_status, 296);
    lv_obj_align(shell.app_management_status, LV_ALIGN_TOP_MID, 0, ui::SETTINGS_LIST_TOP);
    shell.installed_list = ui::card_list(shell.installed_apps);
    shell.no_installed_apps = label(shell.installed_apps, words::no_installed_apps, ui::FONT_BODY, MUTED);
    lv_obj_center(shell.no_installed_apps);

    // Unified Danger Confirmation Modal (06-confirm-toast.png) for App Uninstall
    shell.uninstall_page = pane(shell.overlay);
    auto *uninstall_badge = ui::icon_badge(shell.uninstall_page, 64, LV_SYMBOL_TRASH, &lv_font_montserrat_28,
                                           ui::SEMANTIC_DANGER, ui::BG_CANVAS);
    lv_obj_set_style_border_width(uninstall_badge, 1, LV_PART_MAIN);
    lv_obj_set_style_border_color(uninstall_badge, lv_color_hex(ui::blend_hex(ui::BG_CANVAS, ui::SEMANTIC_DANGER, 45)), LV_PART_MAIN);
    lv_obj_align(uninstall_badge, LV_ALIGN_TOP_MID, 0, 92);
    auto *uninstall_title = label(shell.uninstall_page, words::uninstall_app, ui::FONT_TITLE, FOREGROUND);
    lv_obj_align(uninstall_title, LV_ALIGN_TOP_MID, 0, 168);
    shell.uninstall_name = label(shell.uninstall_page, "", ui::FONT_BODY, FOREGROUND);
    lv_obj_set_size(shell.uninstall_name, 300, lv_font_get_line_height(ui_font(ui::FONT_BODY)));
    lv_label_set_long_mode(shell.uninstall_name, LV_LABEL_LONG_DOT);
    lv_obj_set_style_text_align(shell.uninstall_name, LV_TEXT_ALIGN_CENTER, LV_PART_MAIN);
    lv_obj_align(shell.uninstall_name, LV_ALIGN_TOP_MID, 0, 209);
    shell.uninstall_id = label(shell.uninstall_page, "", ui::FONT_BODY, MUTED);
    lv_obj_set_size(shell.uninstall_id, 300, 2 * lv_font_get_line_height(ui_font(ui::FONT_BODY)));
    lv_label_set_long_mode(shell.uninstall_id, LV_LABEL_LONG_DOT);
    lv_obj_set_style_text_align(shell.uninstall_id, LV_TEXT_ALIGN_CENTER, LV_PART_MAIN);
    lv_obj_align(shell.uninstall_id, LV_ALIGN_TOP_MID, 0, 239);
    auto *retained = label(shell.uninstall_page, words::data_retained, ui::FONT_BODY, MUTED);
    lv_obj_align(retained, LV_ALIGN_TOP_MID, 0, 291);
    place_confirmation_actions(shell.uninstall_page, {Action::ConfirmRemove});

    shell.controls = panel_page(shell.overlay, words::controls);
    auto *controls = ui::card_list(shell.controls);
    bind_locale(settings_caption(controls, ""), words::bottom_mode);
    for (size_t i = 0; i < bottom_titles.size(); ++i) {
        auto &row = shell.bottom_choices[i];
        row = choice_row(controls, "", {Action::SetBottomMode, core::INVALID_APP_ID, static_cast<int>(i)});
        bind_locale(row.title, bottom_titles[i]);
    }
    bind_locale(settings_caption(controls, ""), words::physical_buttons);
    for (size_t i = 0; i < button_titles.size(); ++i) {
        const auto row = ui::card(controls, "", {.subtitle = "", .right_width = 16, .subtitle_font = ui::FONT_BODY});
        bind_locale(row.title, button_titles[i]);
        lv_obj_center(label(row.right, LV_SYMBOL_RIGHT, &lv_font_montserrat_14, MUTED));
        bind_action(row.root, LV_EVENT_SHORT_CLICKED, {Action::PickButton, core::INVALID_APP_ID, static_cast<int>(i)});
        shell.button_summaries[i] = row.subtitle;
    }
    shell.binding_page = panel_page(shell.overlay, words::controls);
    auto *bindings = ui::card_list(shell.binding_page);
    shell.binding_heading = settings_caption(bindings, "");
    for (size_t i = 0; i < binding_titles.size(); ++i) {
        auto &row = shell.binding_choices[i];
        row = choice_row(bindings, "", {Action::SetButtonBinding, core::INVALID_APP_ID, static_cast<int>(i)});
        bind_locale(row.title, binding_titles[i]);
    }

    shell.background_page = panel_page(shell.overlay, {"Background", words::background_activity.chinese});
    shell.background_name = label(shell.background_page, "", ui::FONT_BODY, FOREGROUND);
    shell.background_detail = label(shell.background_page, "", ui::FONT_BODY, MUTED);
    for (auto *line : {shell.background_name, shell.background_detail}) {
        lv_obj_set_width(line, 306);
        lv_label_set_long_mode(line, LV_LABEL_LONG_WRAP);
        lv_obj_set_style_text_align(line, LV_TEXT_ALIGN_CENTER, LV_PART_MAIN);
    }
    lv_obj_align(shell.background_name, LV_ALIGN_TOP_MID, 0, 126);
    lv_obj_align(shell.background_detail, LV_ALIGN_TOP_MID, 0, 190);
    shell.background_stop = button(shell.background_page, words::background_end, ui::SEMANTIC_DANGER, {Action::BackgroundStop});
    shell.background_open = button(shell.background_page, words::background_open_app, ui::SURFACE_1, {Action::BackgroundOpen});
    place(shell.background_stop, 226, 54, 0, 261);
    place(shell.background_open, 226, 54, 0, 326);

    shell.system_handle = home_handle(top);
    shell.toast.create(top);
    shell.timer_alert = button(top, "", ui::SURFACE_2, {Action::OpenTimerAlert});
    place(shell.timer_alert, 276, 48, 0, 40);
    auto *timer_alert_label = lv_obj_get_child(shell.timer_alert, 0);
    lv_obj_set_width(timer_alert_label, 244);
    lv_obj_set_style_text_align(timer_alert_label, LV_TEXT_ALIGN_CENTER, LV_PART_MAIN);
    lv_label_set_long_mode(timer_alert_label, LV_LABEL_LONG_DOT);
    lv_obj_add_flag(shell.timer_alert, LV_OBJ_FLAG_HIDDEN);
    shell.power_page = pane(top);
    lv_obj_set_style_bg_color(shell.power_page, lv_color_hex(BACKGROUND), LV_PART_MAIN);
    lv_obj_set_style_bg_opa(shell.power_page, LV_OPA_COVER, LV_PART_MAIN);
    lv_obj_add_flag(shell.power_page, LV_OBJ_FLAG_CLICKABLE);
    auto *power_title = label(shell.power_page, words::power_menu, &lv_font_montserrat_28, FOREGROUND);
    lv_obj_align(power_title, LV_ALIGN_TOP_MID, 0, 62);
    power_circle(shell.power_page, words::shutdown, LV_SYMBOL_POWER, ui::SEMANTIC_DANGER, -86, Action::ShutDown);
    power_circle(shell.power_page, words::restart, LV_SYMBOL_REFRESH, ACCENT, 86, Action::Restart);
    place(button(shell.power_page, words::cancel, ui::SURFACE_1, {Action::CancelPower}), 150, 52, 0, 342);
    shell.power_error = label(shell.power_page, words::shutdown_failed, ui::FONT_BODY, ui::SEMANTIC_DANGER);
    lv_obj_align(shell.power_error, LV_ALIGN_TOP_MID, 0, 400);
    lv_obj_add_flag(shell.power_error, LV_OBJ_FLAG_HIDDEN);
    lv_obj_add_flag(shell.power_page, LV_OBJ_FLAG_HIDDEN);

    shell.sleep_blocker = pane(top);
    lv_obj_set_style_bg_color(shell.sleep_blocker, lv_color_black(), LV_PART_MAIN);
    lv_obj_set_style_bg_opa(shell.sleep_blocker, LV_OPA_COVER, LV_PART_MAIN);
    lv_obj_add_flag(shell.sleep_blocker, LV_OBJ_FLAG_CLICKABLE);
    bind_action(shell.sleep_blocker, LV_EVENT_RELEASED, {Action::Wake});
    lv_obj_add_flag(shell.sleep_blocker, LV_OBJ_FLAG_HIDDEN);

    // Full-screen firmware-update overlay (flushed into AMOLED GRAM right before esptool enters download mode)
    shell.flash_page = pane(top);
    lv_obj_set_style_bg_color(shell.flash_page, lv_color_hex(0x000000), LV_PART_MAIN);
    lv_obj_set_style_bg_opa(shell.flash_page, LV_OPA_COVER, LV_PART_MAIN);
    lv_obj_add_flag(shell.flash_page, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_add_event_cb(shell.flash_page, [](lv_event_t *event) {
        auto *layer = lv_event_get_layer(event);
        pv_arc(layer, 233.0f, 233.0f, 218, 6, 0, 360, ui::SURFACE_2, LV_OPA_COVER, false);
        pv_arc(layer, 233.0f, 233.0f, 218, 6, 210, 330, ACCENT, LV_OPA_COVER, true);
    }, LV_EVENT_DRAW_MAIN, nullptr);
    auto *flash_badge = ui::circle_button(shell.flash_page, 92, LV_SYMBOL_DOWNLOAD, &lv_font_montserrat_48,
                                          ui::ACCENT_SOFT, ACCENT, ACCENT, 2);
    lv_obj_remove_flag(flash_badge, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_align(flash_badge, LV_ALIGN_TOP_MID, 0, 108);
    auto *flash_title = label(shell.flash_page, words::flashing_title, &lv_font_montserrat_28, FOREGROUND);
    lv_obj_set_width(flash_title, 320);
    lv_obj_set_style_text_align(flash_title, LV_TEXT_ALIGN_CENTER, LV_PART_MAIN);
    lv_obj_align(flash_title, LV_ALIGN_TOP_MID, 0, 224);
    auto *flash_sub = label(shell.flash_page, words::flashing_subtitle, &lv_font_montserrat_20, MUTED);
    lv_obj_set_width(flash_sub, 300);
    lv_label_set_long_mode(flash_sub, LV_LABEL_LONG_WRAP);
    lv_obj_set_style_text_align(flash_sub, LV_TEXT_ALIGN_CENTER, LV_PART_MAIN);
    lv_obj_align(flash_sub, LV_ALIGN_TOP_MID, 0, 272);
    lv_obj_add_flag(shell.flash_page, LV_OBJ_FLAG_HIDDEN);

    shell.app_loading_page = pane(top);
    lv_obj_set_style_bg_color(shell.app_loading_page, lv_color_hex(BACKGROUND), LV_PART_MAIN);
    lv_obj_set_style_bg_opa(shell.app_loading_page, LV_OPA_COVER, LV_PART_MAIN);
    lv_obj_add_flag(shell.app_loading_page, LV_OBJ_FLAG_CLICKABLE);
    shell.app_loading_icon = pane(shell.app_loading_page);
    lv_obj_remove_flag(shell.app_loading_icon, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_set_size(shell.app_loading_icon, ui::APP_ICON_SIZE, ui::APP_ICON_SIZE);
    lv_obj_align(shell.app_loading_icon, LV_ALIGN_TOP_MID, 0, 114);
    shell.app_loading_title = label(shell.app_loading_page, "", &lv_font_montserrat_28, FOREGROUND);
    lv_obj_set_width(shell.app_loading_title, 340);
    lv_label_set_long_mode(shell.app_loading_title, LV_LABEL_LONG_DOT);
    lv_obj_set_style_text_align(shell.app_loading_title, LV_TEXT_ALIGN_CENTER, LV_PART_MAIN);
    lv_obj_align(shell.app_loading_title, LV_ALIGN_TOP_MID, 0, 238);
    auto *loading_hint = label(shell.app_loading_page, words::app_loading, &lv_font_montserrat_20, MUTED);
    lv_obj_set_width(loading_hint, 300);
    lv_obj_set_style_text_align(loading_hint, LV_TEXT_ALIGN_CENTER, LV_PART_MAIN);
    lv_obj_align(loading_hint, LV_ALIGN_TOP_MID, 0, 286);
    lv_obj_add_flag(shell.app_loading_page, LV_OBJ_FLAG_HIDDEN);

    lv_obj_add_flag(shell.overlay, LV_OBJ_FLAG_HIDDEN);
}

void draw_networks()
{
    const auto scroll = shell.reset_wifi_scroll ? 0 : lv_obj_get_scroll_y(shell.network_list);
    lv_obj_clean(shell.network_list);
    shell.listed_networks = preferences.saved_wifi_networks();
    settings_caption(shell.network_list,
                     tr(shell.listed_networks.empty() ? words::wifi_no_saved_networks : words::wifi_saved_networks));
    for (size_t i = 0; i < shell.listed_networks.size(); ++i) {
        const auto &network = shell.listed_networks[i];
        const auto action = preferences.wifi_action(network);
        const char *subtitle = action == WifiAction::Details ? tr(words::connected) :
            action == WifiAction::ReenterPassword ? tr(words::reenter_password) : nullptr;
        const auto row = ui::card(shell.network_list, network.ssid.c_str(),
                                  {.subtitle = subtitle, .right_width = 25, .compact = !subtitle,
                                   .subtitle_font = ui::FONT_BODY});
        bind_action(row.root, LV_EVENT_SHORT_CLICKED,
                    {Action::SelectNetwork, core::INVALID_APP_ID, static_cast<int>(i)});
        lv_obj_center(label(row.right, LV_SYMBOL_RIGHT, &lv_font_montserrat_14, MUTED));
    }
    bool first_nearby = true;
    const auto nearby_networks = preferences.wifi_networks_snapshot();
    for (const auto &network : nearby_networks) {
        if (preferences.wifi_network_saved(network)) continue;
        if (first_nearby) {
            settings_caption(shell.network_list, tr(words::wifi_nearby_networks));
            first_nearby = false;
        }
        const auto row = ui::card(shell.network_list, network.ssid.c_str(), {.right_width = 25, .compact = true});
        bind_action(row.root, LV_EVENT_SHORT_CLICKED,
                    {Action::SelectNetwork, core::INVALID_APP_ID, static_cast<int>(shell.listed_networks.size())});
        shell.listed_networks.push_back(network);
        create_wifi_bars(row.right, wifi_dot_count(network.rssi));
    }
    lv_obj_update_layout(shell.network_list);
    lv_obj_scroll_to_y(shell.network_list, scroll, LV_ANIM_OFF);
    ui::update_list_scrollbar(shell.network_list);
}

void update_level(const LevelControl &level, int saved, bool available)
{
    const bool adjusting = lv_slider_is_dragged(level.slider);
    if (!adjusting && lv_slider_get_value(level.slider) != saved) {
        lv_slider_set_value(level.slider, saved, LV_ANIM_OFF);
    }
    const auto value = adjusting ? lv_slider_get_value(level.slider) : saved;
    text_if_changed(level.value, available || adjusting ? std::to_string(value) + "%" : tr(words::unavailable));
}

std::string byte_size(uint64_t bytes)
{
    if (bytes < 1024 * 1024) {
        return std::to_string((bytes + 512) / 1024) + " KiB";
    }
    char text[24];
    std::snprintf(text, sizeof(text), "%.2f MiB", static_cast<double>(bytes) / (1024 * 1024));
    return text;
}

void update_panel(std::string_view power, const std::optional<watch::WifiAddresses> &wifi_addresses,
                  std::string_view hotspot_ip)
{
    const bool quick_over_password = shell.panel == Panel::Quick && shell.quick_parent == Panel::Password;
    const bool password_context_open = shell.panel == Panel::Password || quick_over_password;
    if (!password_context_open && shell.password_context_open) {
        shell.keyboard.reset();
    } else if ((quick_over_password || shell.in_standby()) && shell.wifi_input != WifiInput::HotspotName &&
               !lv_textarea_get_password_mode(shell.keyboard.field)) {
        shell.keyboard.set_masked(true);
    }
    lv_obj_set_flag(shell.overlay, LV_OBJ_FLAG_HIDDEN, shell.panel == Panel::None);
    lv_obj_set_flag(shell.settings, LV_OBJ_FLAG_HIDDEN, shell.panel != Panel::Settings);
    lv_obj_set_flag(shell.background_page, LV_OBJ_FLAG_HIDDEN, shell.panel != Panel::Background);
    lv_obj_set_flag(shell.quick, LV_OBJ_FLAG_HIDDEN, shell.panel != Panel::Quick);
    lv_obj_set_flag(shell.clock_page, LV_OBJ_FLAG_HIDDEN, shell.panel != Panel::Clock);
    if (shell.panel == Panel::Clock) {
        if (!shell.standby_page_was_open ||
                (shell.standby_faces != shell.available_standby_faces && !ui::any_list_scrolling() &&
                 !ui::touch_down.load())) {
            if (shell.standby_faces != shell.available_standby_faces) rebuild_standby_gallery();
            int initial = 0;
            for (size_t i = 0; i < shell.standby_faces.size(); ++i) {
                if (shell.standby_faces[i] == preferences.clock_face) {
                    initial = static_cast<int>(i);
                    break;
                }
            }
            shell.standby_preview_index = initial;
            if (shell.standby_pager) {
                lv_obj_update_layout(shell.standby_pager);
                lv_obj_scroll_to_x(shell.standby_pager, shell.standby_preview_index * ui::SCREEN_SIZE, LV_ANIM_OFF);
            }
            shell.standby_page_was_open = true;
        } else if (shell.standby_pager && !shell.standby_faces.empty() && !ui::any_list_scrolling() &&
                   !ui::touch_down.load() &&
                   esp_timer_get_time() - shell.last_touch_us.load() > 260000LL) {
            // Hard guard (only after touch has been idle >260ms): never stay stuck halfway between two faces.
            const int width = lv_obj_get_content_width(shell.standby_pager) > 0
                ? lv_obj_get_content_width(shell.standby_pager) : ui::SCREEN_SIZE;
            const int sx = lv_obj_get_scroll_x(shell.standby_pager);
            if (sx % width != 0) {
                const int max_page = static_cast<int>(shell.standby_faces.size()) - 1;
                const int page = std::clamp((sx + width / 2) / width, 0, max_page);
                lv_obj_scroll_to_x(shell.standby_pager, page * width, LV_ANIM_OFF);
                shell.standby_preview_index = page;
                shell.standby_page.store(page, std::memory_order_relaxed);
            }
        }
        sync_standby_gallery();
    } else {
        shell.standby_page_was_open = false;
    }
    lv_obj_set_flag(shell.language_page, LV_OBJ_FLAG_HIDDEN, shell.panel != Panel::Language);
    lv_obj_set_flag(shell.wifi, LV_OBJ_FLAG_HIDDEN, shell.panel != Panel::Wifi);
    lv_obj_set_flag(shell.bluetooth, LV_OBJ_FLAG_HIDDEN, shell.panel != Panel::Bluetooth);
    if (shell.panel == Panel::Bluetooth) {
        const auto role = watch_ble_role();
        const auto state = watch_ble_snapshot(WATCH_BLE_SETTINGS);
        static_assert(std::tuple_size_v<decltype(shell.bluetooth_rows)> == WATCH_BLE_MAX_DEVICES);
        char peer[18]{}, connection_text[64]{};
        if (role == WATCH_BLE_RECEIVER) iphone_radio_peer_address(peer);
        const char *message = tr(words::no_connected_devices);
        if (peer[0] || state.state == WATCH_BLE_CONNECTED) {
            std::snprintf(connection_text, sizeof(connection_text), "%s · %s",
                tr(words::connected), peer[0] ? peer : state.connected);
            message = connection_text;
        } else if (role == WATCH_BLE_FAULT) message = tr(words::bluetooth_unavailable);
        else if (role == WATCH_BLE_RECEIVER || role == WATCH_BLE_APP) message = tr(words::bluetooth_busy);
        else if (state.closing) message = tr(words::bluetooth_stopping);
        else if (state.state == WATCH_BLE_SCANNING) message = tr(words::scanning);
        else if (state.state == WATCH_BLE_CONNECTING) message = tr(words::connecting);
        else if (state.state == WATCH_BLE_CONNECT_FAILED) message = tr(words::bluetooth_connect_failed);
        text_if_changed(shell.bluetooth_status, message);
        const bool can_scan = !state.closing && (role == WATCH_BLE_IDLE ||
            (role == WATCH_BLE_SETTINGS && (state.state == WATCH_BLE_READY || state.state == WATCH_BLE_CONNECT_FAILED)));
        lv_obj_set_state(shell.bluetooth_scan, LV_STATE_DISABLED, !can_scan);
        lv_obj_set_state(shell.bluetooth_stop, LV_STATE_DISABLED, role != WATCH_BLE_SETTINGS || state.closing);
        text_if_changed(lv_obj_get_child(shell.bluetooth_stop, 0),
            tr(state.state == WATCH_BLE_CONNECTED ? words::bluetooth_disconnect : words::bluetooth_stop));
        for (size_t i = 0; i < shell.bluetooth_rows.size(); ++i) {
            auto &row = shell.bluetooth_rows[i];
            if (i >= state.count) {
                if (row.root) lv_obj_add_flag(row.root, LV_OBJ_FLAG_HIDDEN);
                shell.bluetooth_addresses[i][0] = '\0';
                continue;
            }
            const auto &device = state.devices[i];
            if (!row.root) {
                row = ui::card(shell.bluetooth_list, "", {.subtitle = "", .wrap_text = true});
                bind_action(row.root, LV_EVENT_SHORT_CLICKED,
                    {Action::BluetoothConnect, core::INVALID_APP_ID, static_cast<int>(i)});
            }
            lv_obj_remove_flag(row.root, LV_OBJ_FLAG_HIDDEN);
            const auto name = utf8_text(device.name, 32);
            text_if_changed(row.title, name.empty() ? device.address : name.c_str());
            ui::set_card_subtitle(row.subtitle, device.address);
            std::copy_n(device.address, sizeof(device.address), shell.bluetooth_addresses[i].begin());
            lv_obj_set_state(row.root, LV_STATE_DISABLED,
                state.closing || state.state == WATCH_BLE_CONNECTING || state.state == WATCH_BLE_CONNECTED);
        }
    } else if (shell.bluetooth_rows.front().root) {
        lv_obj_clean(shell.bluetooth_list);
        shell.bluetooth_rows = {};
        shell.bluetooth_addresses = {};
    }
    lv_obj_set_flag(shell.wifi_details, LV_OBJ_FLAG_HIDDEN, shell.panel != Panel::WifiDetails);
    lv_obj_set_flag(shell.brightness.page, LV_OBJ_FLAG_HIDDEN, shell.panel != Panel::Brightness);
    lv_obj_set_flag(shell.volume.page, LV_OBJ_FLAG_HIDDEN, shell.panel != Panel::Volume);
    lv_obj_set_flag(shell.timeout_page, LV_OBJ_FLAG_HIDDEN, shell.panel != Panel::Timeout);
    shell.password_context_open = password_context_open;
    lv_obj_set_flag(shell.password_page, LV_OBJ_FLAG_HIDDEN, shell.panel != Panel::Password);
    lv_obj_set_flag(shell.about, LV_OBJ_FLAG_HIDDEN, shell.panel != Panel::About);
    lv_obj_set_flag(shell.storage_page, LV_OBJ_FLAG_HIDDEN, shell.panel != Panel::Storage);
    lv_obj_set_flag(shell.storage_confirm, LV_OBJ_FLAG_HIDDEN, shell.panel != Panel::StorageConfirm);
    lv_obj_set_flag(shell.installed_apps, LV_OBJ_FLAG_HIDDEN, shell.panel != Panel::InstalledApps);
    lv_obj_set_flag(shell.uninstall_page, LV_OBJ_FLAG_HIDDEN, shell.panel != Panel::UninstallApp);
    lv_obj_set_flag(shell.controls, LV_OBJ_FLAG_HIDDEN, shell.panel != Panel::Controls);
    lv_obj_set_flag(shell.binding_page, LV_OBJ_FLAG_HIDDEN, shell.panel != Panel::ButtonBinding);
    if (shell.panel == Panel::Controls) {
        for (size_t i = 0; i < shell.bottom_choices.size(); ++i) {
            update_choice(shell.bottom_choices[i], i == static_cast<size_t>(preferences.bottom_mode));
        }
        for (size_t i = 0; i < shell.button_summaries.size(); ++i) {
            ui::set_card_subtitle(shell.button_summaries[i], tr(binding_titles[static_cast<size_t>(preferences.button_bindings[i])]));
        }
    } else if (shell.panel == Panel::ButtonBinding) {
        text_if_changed(shell.binding_heading, tr(button_titles[shell.selected_button]));
        const auto binding = preferences.button_bindings[shell.selected_button];
        for (size_t i = 0; i < shell.binding_choices.size(); ++i) {
            update_choice(shell.binding_choices[i], i == static_cast<size_t>(binding));
        }
    }
    if (shell.panel == Panel::Settings) {
        ui::set_card_subtitle(shell.wifi_summary, tr(!preferences.wifi_enabled ? words::off :
            preferences.wifi_hotspot_active() ? words::wifi_hotspot_on :
            preferences.wifi_connected ? words::connected : words::on));
        ui::set_card_subtitle(shell.brightness_summary, std::to_string(preferences.brightness) + "%");
        ui::set_card_subtitle(shell.volume_summary, shell.speaker_available ?
                              std::to_string(preferences.volume) + "%" : tr(words::unavailable));
        ui::set_card_subtitle(shell.timeout_summary, timeout_label(preferences.timeout_s));
        ui::set_card_subtitle(shell.language_summary, preferences.language == watch::Language::Chinese ? "简体中文" : "English");
        ui::set_card_subtitle(shell.about_summary, power);
    }
    if (shell.panel == Panel::Quick) {
        update_level(shell.quick_brightness, preferences.brightness, true);
        update_level(shell.quick_volume, preferences.volume, shell.speaker_available);
        set_quick_toggle_active(shell.quick_wifi_btn, preferences.wifi_enabled);
        set_quick_toggle_active(shell.quick_mute_btn, preferences.volume == 0);
        set_quick_toggle_active(shell.quick_awake_btn, preferences.timeout_s == 0);
    }
    if (shell.panel == Panel::Language) {
        const bool chinese = preferences.language == watch::Language::Chinese;
        update_choice(shell.language_checks[0], !chinese);
        update_choice(shell.language_checks[1], chinese);
    }
    if (shell.panel == Panel::Brightness) {
        update_level(shell.brightness.control, preferences.brightness, true);
    }
    if (shell.panel == Panel::Volume) {
        update_level(shell.volume.control, preferences.volume, shell.speaker_available);
    }
    if (shell.panel == Panel::Timeout) {
        for (size_t i = 0; i < watch::SCREEN_TIMEOUTS.size(); ++i) {
            const auto &row = shell.timeout_checks[i];
            text_if_changed(row.title, timeout_label(watch::SCREEN_TIMEOUTS[i]));
            update_choice(row, watch::SCREEN_TIMEOUTS[i] == preferences.timeout_s);
        }
    }
    if (shell.panel == Panel::About) {
        text_if_changed(shell.about_memory, std::string(tr(words::memory_used)) + "  " + byte_size(shell.used_heap_bytes));
        text_if_changed(shell.about_power, power);
    }
    if (shell.panel == Panel::Storage) {
        if (shell.storage_capacity) {
            const auto &capacity = *shell.storage_capacity;
            text_if_changed(shell.storage_used, byte_size(capacity.used_bytes) + " / " + byte_size(capacity.total_bytes));
            text_if_changed(shell.storage_available, byte_size(capacity.free_bytes));
        } else {
            text_if_changed(shell.storage_used, tr(words::unavailable));
            text_if_changed(shell.storage_available, tr(words::unavailable));
        }
        ui::set_card_subtitle(shell.storage_result, tr(shell.storage_message));
    }
    if (shell.panel == Panel::InstalledApps) {
        const auto extensions = std::ranges::count_if(shell.rendered_installed_apps, [](const AppItem &app) {
            return !system_apps::reserved(app.manifest_id);
        });
        char slots[96];
        const unsigned remove = app_slots::removals_for_new(extensions);
        const unsigned used = app_slots::built_in + extensions;
        if (!app_slots::indexed.load()) {
            std::snprintf(slots, sizeof(slots), "%s", tr({"Reading apps…", "正在读取应用…"}));
        } else if (remove) {
            std::snprintf(slots, sizeof(slots), tr({"%u/%u slots · Remove %u to install", "%u/%u 个名额 · 新装需先卸载 %u 个"}),
                          used, app_slots::total, remove);
        } else {
            std::snprintf(slots, sizeof(slots), tr({"%u/%u slots", "%u/%u 个名额"}), used, app_slots::total);
        }
        const auto message = std::string(tr(shell.app_management_message));
        const auto summary = message.empty() ? std::string(slots) : message + "\n" + slots;
        if (summary != lv_label_get_text(shell.app_management_status)) {
            text_if_changed(shell.app_management_status, summary);
            lv_obj_update_layout(shell.installed_apps);
            const int top = ui::SETTINGS_LIST_TOP + lv_obj_get_height(shell.app_management_status);
            place(shell.installed_list, SETTINGS_CARD_WIDTH, ui::SETTINGS_LIST_BOTTOM - top, 0, top);
            ui::update_list_scrollbar(shell.installed_list);
        }
    }
    if (shell.panel == Panel::UninstallApp && shell.remove_candidate) {
        text_if_changed(shell.uninstall_name, shell.remove_candidate->name);
        text_if_changed(shell.uninstall_id, shell.remove_candidate->manifest_id);
    }
    if (shell.panel == Panel::Wifi) {
        const bool hotspot = preferences.wifi_mode() == WifiMode::Hotspot;
        lv_obj_set_flag(shell.wifi_scan, LV_OBJ_FLAG_HIDDEN, hotspot);
        lv_obj_set_flag(shell.network_list, LV_OBJ_FLAG_HIDDEN, hotspot);
        lv_obj_set_flag(shell.wifi_hotspot_list, LV_OBJ_FLAG_HIDDEN, !hotspot);
        ui::update_list_scrollbar(shell.network_list);
        ui::update_list_scrollbar(shell.wifi_hotspot_list);
        const auto mode = hotspot ? words::wifi_hotspot_mode : words::wifi_station_mode;
        text_if_changed(shell.wifi_mode, std::string(tr(mode)) + " " LV_SYMBOL_REFRESH);
        auto status = preferences.wifi_status_text();
        if (hotspot && !hotspot_ip.empty()) status.append("\n").append(hotspot_ip);
        text_if_changed(shell.wifi_status, status);
        text_if_changed(shell.wifi_toggle, tr(preferences.wifi_enabled ? words::turn_off : words::turn_on));
        if (hotspot) {
            ui::set_card_subtitle(shell.wifi_hotspot_name.subtitle, preferences.wifi_hotspot_name());
            ui::set_card_subtitle(shell.wifi_hotspot_password.subtitle, preferences.wifi_hotspot_password());
            if (shell.reset_wifi_scroll) {
                lv_obj_scroll_to_y(shell.wifi_hotspot_list, 0, LV_ANIM_OFF);
                shell.reset_wifi_scroll = false;
            }
        } else if ((shell.reset_wifi_scroll || shell.rendered_network_revision != preferences.network_revision) &&
                   !ui::touch_down.load() && !ui::is_list_scrolling(shell.network_list)) {
            draw_networks();
            shell.rendered_network_revision = preferences.network_revision;
            shell.reset_wifi_scroll = false;
        }
    }
    if (shell.panel == Panel::WifiDetails && shell.selected_network) {
        const auto &network = *shell.selected_network;
        const auto current = preferences.wifi_target();
        const bool selected_current = current && current->ssid == network.ssid &&
            (current->authentication == WIFI_AUTH_OPEN) == (network.authentication == WIFI_AUTH_OPEN);
        const bool connected = selected_current && preferences.wifi_connected;
        const auto action = preferences.wifi_action(network);
        const auto status = selected_current && preferences.wifi_enabled ? preferences.wifi_connection_status() : words::wifi_saved;
        text_if_changed(shell.wifi_details_connection.title, network.ssid);
        ui::set_card_subtitle(shell.wifi_details_connection.subtitle, tr(status));
        const bool reenter = action == watch::WifiAction::ReenterPassword;
        lv_obj_set_flag(shell.wifi_details_connect.root, LV_OBJ_FLAG_HIDDEN,
                        action != watch::WifiAction::Reconnect && !reenter);
        text_if_changed(shell.wifi_details_connect.title, tr(reenter ? words::reenter_password : words::connect));
        lv_obj_set_flag(shell.wifi_details_forget.root, LV_OBJ_FLAG_HIDDEN, !preferences.wifi_network_saved(network));
        const auto values = wifi_addresses ? std::array<std::string_view, wifi_address_titles.size()>{
            wifi_addresses->ip, wifi_addresses->gateway, wifi_addresses->netmask,
            wifi_addresses->dns, wifi_addresses->backup_dns,
        } : std::array<std::string_view, wifi_address_titles.size()>{};
        for (size_t i = 0; i < values.size(); ++i) {
            lv_obj_set_flag(shell.wifi_address_rows[i].root, LV_OBJ_FLAG_HIDDEN, !connected);
            text_if_changed(shell.wifi_address_rows[i].subtitle, values[i].empty() ? "-" : values[i]);
        }
    }
}

void open_wifi_page()
{
    shell.reset_wifi_scroll = true;
    if (preferences.wifi_enabled && preferences.wifi_mode() == WifiMode::Station && preferences.wifi_network_name().empty()) {
        preferences.scan();
    }
}

void open_wifi_editor(WifiInput input, std::string_view initial, watch::Text hint)
{
    if (esp_lv_adapter_lock(100) != ESP_OK) return;
    auto &keyboard = shell.keyboard;
    const bool station = input == WifiInput::NetworkPassword;
    const bool name = input == WifiInput::HotspotName;
    const auto heading = station ? words::password : name ? words::wifi_hotspot_name : words::wifi_hotspot_password;
    shell.wifi_input = input;
    keyboard.reset();
    keyboard.set_masked(!name);
    place(keyboard.field, name ? 322 : 270, 50, name ? 0 : -30, 112);
    lv_obj_set_flag(keyboard.visibility, LV_OBJ_FLAG_HIDDEN, name);
    lv_textarea_set_max_length(keyboard.field, station ? 64 : name ? 32 : 63);
    lv_textarea_set_placeholder_text(keyboard.field, tr(name ? heading : words::enter_password));
    if (!initial.empty()) {
        const std::string value(initial);
        lv_textarea_set_text(keyboard.field, value.c_str());
    }
    text_if_changed(shell.password_heading, tr(heading));
    text_if_changed(shell.password_title, station && shell.selected_network ? shell.selected_network->ssid : "");
    text_if_changed(keyboard.submit, tr(station ? words::connect : words::save));
    text_if_changed(keyboard.hint, tr(hint));
    shell.panel = Panel::Password;
    esp_lv_adapter_unlock();
}

void select_wifi_network(const watch::Network &network)
{
    const auto action = preferences.wifi_action(network);
    switch (action) {
    case watch::WifiAction::None:
        break;
    case watch::WifiAction::Details:
        shell.selected_network = network;
        shell.panel = Panel::WifiDetails;
        break;
    case watch::WifiAction::Connect:
        preferences.connect(network, {});
        break;
    case watch::WifiAction::Reconnect:
        if (preferences.reconnect(network)) shell.panel = Panel::Wifi;
        break;
    case watch::WifiAction::Password:
    case watch::WifiAction::ReenterPassword:
        shell.selected_network = network;
        open_wifi_editor(WifiInput::NetworkPassword, {}, action == watch::WifiAction::ReenterPassword ?
                         words::wifi_auth_failed : watch::Text{"", ""});
        break;
    }
}

} // namespace watch::app
