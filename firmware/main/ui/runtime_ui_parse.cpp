#include "runtime_ui_internal.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <limits>
#include <optional>
#include <set>
#include <string_view>
#include <utility>
#include <vector>

namespace watch::runtime_ui_detail {

uint32_t resolve_semantic_color(std::string_view name)
{
    if (name == "danger") {
        return ui::SEMANTIC_DANGER;
    }
    if (name == "warn") {
        return ui::SEMANTIC_WARN;
    }
    if (name == "info") {
        return ui::SEMANTIC_INFO;
    }
    if (name == "purple") {
        return ui::SEMANTIC_PURPLE;
    }
    return ui::ACCENT_PRIMARY;
}

const char *resolve_icon_symbol(std::string_view name)
{
    if (name == "play") return LV_SYMBOL_PLAY;
    if (name == "pause") return LV_SYMBOL_PAUSE;
    if (name == "reset" || name == "refresh") return LV_SYMBOL_REFRESH;
    if (name == "skip" || name == "next") return LV_SYMBOL_NEXT;
    if (name == "prev") return LV_SYMBOL_PREV;
    if (name == "stop") return LV_SYMBOL_STOP;
    if (name == "minus") return LV_SYMBOL_MINUS;
    if (name == "plus") return LV_SYMBOL_PLUS;
    if (name == "settings") return LV_SYMBOL_SETTINGS;
    if (name == "list") return LV_SYMBOL_LIST;
    if (name == "check" || name == "ok") return LV_SYMBOL_OK;
    if (name == "backspace") return LV_SYMBOL_BACKSPACE;
    if (name == "wifi") return LV_SYMBOL_WIFI;
    if (name == "volume") return LV_SYMBOL_VOLUME_MAX;
    if (name == "power") return LV_SYMBOL_POWER;
    if (name == "bell") return LV_SYMBOL_BELL;
    if (name == "trash") return LV_SYMBOL_TRASH;
    if (name == "folder" || name == "dir") return LV_SYMBOL_DIRECTORY;
    if (name == "file" || name == "text") return LV_SYMBOL_FILE;
    if (name == "audio" || name == "music") return LV_SYMBOL_AUDIO;
    if (name == "image" || name == "picture") return LV_SYMBOL_IMAGE;
    if (name == "upload") return LV_SYMBOL_UPLOAD;
    if (name == "download") return LV_SYMBOL_DOWNLOAD;
    if (name == "edit") return LV_SYMBOL_EDIT;
    if (name == "eye") return LV_SYMBOL_EYE_OPEN;
    if (name == "charge") return LV_SYMBOL_CHARGE;
    if (name == "gps") return LV_SYMBOL_GPS;
    if (name == "loop") return LV_SYMBOL_LOOP;
    return nullptr;
}

void fit_label(lv_obj_t *label, int width, lv_text_align_t alignment)
{
    const auto *font = lv_obj_get_style_text_font(label, LV_PART_MAIN);
    lv_obj_set_size(label, width, lv_font_get_line_height(font));
    lv_label_set_long_mode(label, LV_LABEL_LONG_DOT);
    lv_obj_set_style_text_align(label, alignment, LV_PART_MAIN);
}

const char *action_display_text(const Widget &widget)
{
    if (!widget.icon.empty()) {
        if (const char *sym = resolve_icon_symbol(widget.icon)) {
            return sym;
        }
    }
    return widget.title.c_str();
}

} // namespace watch::runtime_ui_detail

namespace watch {
namespace service = esp_brookesia::service;
using namespace runtime_ui_detail;

namespace {

bool valid_id(std::string_view id)
{
    return !id.empty() && id.size() <= MAX_ID_BYTES &&
           std::ranges::all_of(id, [](char c) {
        return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
               (c >= '0' && c <= '9') || c == '_' || c == '-' || c == '.';
    });
}

bool valid_text(const boost::json::value &value)
{
    const auto *text = value.if_string();
    return text && text->size() <= MAX_TEXT_BYTES && text->find('\0') == std::string_view::npos;
}

bool read_text(const boost::json::object &object, const char *key, std::string &out, bool required = false)
{
    const auto *value = object.if_contains(key);
    if (!value) {
        return !required;
    }
    if (!valid_text(*value) || (required && value->as_string().empty())) {
        return false;
    }
    out = value->as_string();
    return true;
}

std::optional<int> read_int(const boost::json::object &object, const char *key)
{
    const auto *value = object.if_contains(key);
    if (!value) {
        return std::nullopt;
    }
    constexpr int min = std::numeric_limits<int>::min();
    constexpr int max = std::numeric_limits<int>::max();
    if (const auto *i = value->if_int64(); i && *i >= min && *i <= max) return static_cast<int>(*i);
    if (const auto *u = value->if_uint64(); u && *u <= static_cast<unsigned>(max)) return static_cast<int>(*u);
    if (const auto *d = value->if_double(); d && std::isfinite(*d)) {
        const double rounded = std::round(*d);
        if (rounded >= min && rounded <= max) return static_cast<int>(rounded);
    }
    return std::nullopt;
}

bool read_widget_array(const boost::json::array &array, bool buttons, std::set<std::string> &ids,
                       std::vector<Widget> &widgets)
{
    widgets.reserve(array.size());
    for (const auto &entry : array) {
        const auto *object = entry.if_object();
        Widget widget;
        if (!object || !read_text(*object, "id", widget.id, true) || !valid_id(widget.id) ||
                !ids.insert(widget.id).second) {
            return false;
        }
        if (!read_text(*object, "icon", widget.icon)) {
            return false;
        }
        const bool need_title = widget.icon.empty();
        if (!read_text(*object, "title", widget.title, need_title)) {
            return false;
        }
        if (buttons) {
            if (const auto *primary = object->if_contains("primary")) {
                if (!primary->is_bool()) {
                    return false;
                }
                widget.primary = primary->as_bool();
            }
            if (const auto *active = object->if_contains("active")) {
                if (!active->is_bool()) {
                    return false;
                }
                widget.active = active->as_bool();
            }
            if (const auto *hc = object->if_contains("hold_confirm")) {
                if (!hc->is_bool()) {
                    return false;
                }
                widget.hold_confirm = hc->as_bool();
            }
            if (!read_text(*object, "hold_hint", widget.hold_hint)) {
                return false;
            }
            std::string style;
            if (!read_text(*object, "style", style)) {
                return false;
            }
            if (widget.primary || style == "accent") {
                widget.key_style = KeyStyle::Accent;
            } else if (style == "op") {
                widget.key_style = KeyStyle::Op;
            } else if (style == "muted") {
                widget.key_style = KeyStyle::Muted;
            }
            widget.interactive = true;
        } else {
            std::string subtitle;
            if (!read_text(*object, "subtitle", subtitle) || !read_text(*object, "value", widget.value)) {
                return false;
            }
            if (!subtitle.empty()) {
                widget.subtitle = std::move(subtitle);
            }
            if (const auto *action = object->if_contains("action")) {
                if (!action->is_bool()) {
                    return false;
                }
                widget.interactive = action->as_bool();
            }
            if (const auto *selected = object->if_contains("selected")) {
                if (!selected->is_bool()) {
                    return false;
                }
                widget.selected = selected->as_bool();
            }
        }
        widgets.push_back(std::move(widget));
    }
    return true;
}

bool read_widgets(const boost::json::object &source, const char *key, bool buttons, size_t max_count,
                  std::set<std::string> &ids, std::vector<Widget> &widgets)
{
    const auto *value = source.if_contains(key);
    if (!value) {
        return true;
    }
    const auto *array = value->if_array();
    return array && array->size() <= max_count && read_widget_array(*array, buttons, ids, widgets);
}

bool read_keypad(const boost::json::value &value, std::set<std::string> &ids, std::vector<std::vector<Widget>> &keypad)
{
    const auto *rows = value.if_array();
    if (!rows || rows->empty() || rows->size() > MAX_KEYPAD_ROWS) {
        return false;
    }
    for (const auto &row : *rows) {
        const auto *keys = row.if_array();
        if (!keys || keys->empty() || keys->size() > MAX_KEYPAD_COLUMNS ||
                !read_widget_array(*keys, true, ids, keypad.emplace_back())) {
            return false;
        }
    }
    return true;
}

const boost::json::object *object_param(const service::FunctionParameterMap &params, const char *name)
{
    const auto param = params.find(name);
    return param == params.end() ? nullptr : std::get_if<boost::json::object>(&param->second);
}

} // namespace

RuntimeUi::Result RuntimeUi::show_page(const Params &params)
{
    auto owner = system_.get_current_runtime_app_owner();
    if (!owner) {
        return {.error_message = "A runtime app context is required"};
    }
    const auto *source = object_param(params, "Page");
    if (!source) {
        return {.error_message = "Missing Page object"};
    }
    RuntimePage page;
    std::set<std::string> ids{"value", "sub_value", "status"};

    std::string tmpl;
    if (!read_text(*source, "template", tmpl)) {
        return {.error_message = "Invalid template name"};
    }
    if (const auto *back = source->if_contains("can_back")) {
        if (!back->is_bool()) {
            return {.error_message = "can_back must be boolean"};
        }
        page.can_back = back->as_bool();
    }

    const bool has_custom_tmpl = tmpl == "canvas" || tmpl == "crosshair" || tmpl == "level" ||
                                 tmpl == "spectrum" || tmpl == "photos" || tmpl == "badge" || tmpl == "avatar" ||
                                 tmpl == "expression" || tmpl == "weather";
    const bool has_ring_fields = !has_custom_tmpl && (tmpl == "ring" || source->if_contains("ring") ||
                                 source->if_contains("segments") || source->if_contains("actions"));
    const bool title_required = !has_custom_tmpl && !has_ring_fields && !source->if_contains("keypad");
    if (!read_text(*source, "title", page.title, title_required) ||
            !read_widgets(*source, "buttons", true, 2, ids, page.buttons) ||
            !read_widgets(*source, "rows", false, MAX_ROWS, ids, page.rows) ||
            !read_widgets(*source, "segments", true, MAX_SEGMENTS, ids, page.segments) ||
            !read_widgets(*source, "actions", true, MAX_RING_ACTIONS, ids, page.actions)) {
        return {.error_message = "Invalid page title, buttons, segments, actions or rows"};
    }

    for (const auto &key : {"value", "sub_value", "status"}) {
        if (const auto *value = source->if_contains(key)) {
            if (!valid_text(*value)) {
                return {.error_message = "Page text fields must be short strings"};
            }
            if (std::string_view(key) == "value") {
                page.value.emplace(value->as_string());
            } else if (std::string_view(key) == "sub_value") {
                page.sub_value.emplace(value->as_string());
            } else {
                page.status.emplace(value->as_string());
            }
        }
    }

    if (const auto *ring_val = source->if_contains("ring")) {
        const auto *ring_obj = ring_val->if_object();
        if (!ring_obj) {
            return {.error_message = "ring must be an object"};
        }
        RingSpec spec;
        if (const auto pct = read_int(*ring_obj, "percent")) {
            spec.percent = std::clamp(*pct, 0, 100);
        }
        std::string color_name;
        if (!read_text(*ring_obj, "color", color_name)) {
            return {.error_message = "Invalid ring color"};
        }
        spec.color = resolve_semantic_color(color_name);
        page.ring = spec;
    }

    if (const auto *dots_val = source->if_contains("dots")) {
        const auto *dots_obj = dots_val->if_object();
        if (!dots_obj) {
            return {.error_message = "dots must be an object"};
        }
        const int total = std::clamp(read_int(*dots_obj, "total").value_or(0), 0, static_cast<int>(MAX_DOTS));
        const int filled = std::clamp(read_int(*dots_obj, "filled").value_or(0), 0, total);
        if (total > 0) {
            page.dots = DotsSpec{total, filled};
        }
    }

    if (const auto *keypad = source->if_contains("keypad")) {
        if (has_ring_fields || page.status || !page.buttons.empty() || !page.rows.empty() ||
                !read_keypad(*keypad, ids, page.keypad)) {
            return {.error_message = "A keypad allows 1–5 rows of 1–4 buttons and optional value/sub_value"};
        }
    }

    page.is_ring_template = has_ring_fields;
    if (tmpl == "canvas") page.tmpl = PageTemplate::Canvas;
    else if (tmpl == "crosshair") page.tmpl = PageTemplate::Crosshair;
    else if (tmpl == "level") page.tmpl = PageTemplate::Level;
    else if (tmpl == "spectrum") page.tmpl = PageTemplate::Spectrum;
    else if (tmpl == "photos") page.tmpl = PageTemplate::Photos;
    else if (tmpl == "badge") page.tmpl = PageTemplate::Badge;
    else if (tmpl == "avatar" || tmpl == "expression") page.tmpl = PageTemplate::Avatar;
    else if (tmpl == "weather") page.tmpl = PageTemplate::Weather;
    else if (has_ring_fields) page.tmpl = PageTemplate::Ring;
    else if (!page.keypad.empty()) page.tmpl = PageTemplate::Keypad;
    else if (tmpl == "reader") page.tmpl = PageTemplate::Reader;

    if (page.tmpl == PageTemplate::Avatar) {
        std::string expr_name;
        if (!read_text(*source, "expression", expr_name)) {
            return {.error_message = "Invalid expression name"};
        }
        if (!expr_name.empty()) {
            const auto parsed = expr::from_name(expr_name);
            if (!parsed) {
                return {.error_message = "Unknown expression"};
            }
            page.avatar_expr = *parsed;
        }
        if (const auto gx = read_int(*source, "gaze_x")) {
            page.gaze_x = std::clamp(*gx, -100, 100);
        }
        if (const auto gy = read_int(*source, "gaze_y")) {
            page.gaze_y = std::clamp(*gy, -100, 100);
        }
        if (const auto al = read_int(*source, "audio_level")) {
            page.audio_level = std::clamp(*al, 0, 100);
        }
        if (const auto *ab = source->if_contains("auto_blink"); ab && ab->is_bool()) {
            page.auto_blink = ab->as_bool();
        }
    }

    if (page.tmpl == PageTemplate::Weather) {
        WeatherSpec w;
        const auto *wobj = source->if_contains("weather") ? source->if_contains("weather")->if_object() : nullptr;
        if (wobj) {
            auto opt = [&](const char *k, std::string &dst) {
                return read_text(*wobj, k, dst);
            };
            if (!opt("city", w.city) || !opt("area", w.area) || !opt("observed", w.observed) ||
                    !opt("notice", w.notice) || !opt("temp", w.temp) || !opt("temp_min", w.temp_min) ||
                    !opt("temp_max", w.temp_max) || !opt("condition", w.condition) || !opt("icon", w.icon) ||
                    !opt("feels", w.feels) || !opt("humidity", w.humidity) || !opt("wind", w.wind) ||
                    !opt("wind_dir", w.wind_dir) || !opt("wind_scale", w.wind_scale) ||
                    !opt("pressure", w.pressure) || !opt("visibility", w.visibility) || !opt("uv", w.uv) ||
                    !opt("sunrise", w.sunrise) || !opt("sunset", w.sunset) ||
                    !opt("feels_label", w.feels_label) || !opt("humidity_label", w.humidity_label) ||
                    !opt("wind_label", w.wind_label) || !opt("forecast_label", w.forecast_label) ||
                    !opt("uv_label", w.uv_label) || !opt("pressure_label", w.pressure_label) ||
                    !opt("visibility_label", w.visibility_label) || !opt("sun_label", w.sun_label) ||
                    !opt("refresh_label", w.refresh_label) || !opt("source_label", w.source_label) ||
                    !opt("tomorrow_label", w.tomorrow_label) || !opt("forecast_unavailable", w.forecast_unavailable)) {
                return {.error_message = "Invalid weather fields"};
            }
            if (const auto *forecast = wobj->if_contains("tomorrow")) {
                const auto *day = forecast->if_object();
                WeatherTomorrowSpec tomorrow;
                if (!day || !read_text(*day, "date", tomorrow.date) || !read_text(*day, "icon", tomorrow.icon) ||
                        !read_text(*day, "min", tomorrow.temp_min) || !read_text(*day, "max", tomorrow.temp_max) ||
                        !read_text(*day, "condition", tomorrow.condition) || !read_text(*day, "humidity", tomorrow.humidity) ||
                        !read_text(*day, "uv", tomorrow.uv)) {
                    return {.error_message = "Invalid tomorrow forecast"};
                }
                if (!tomorrow.temp_min.empty() || !tomorrow.temp_max.empty() || !tomorrow.condition.empty() ||
                        !tomorrow.icon.empty() || !tomorrow.humidity.empty() || !tomorrow.uv.empty()) {
                    w.tomorrow = std::move(tomorrow);
                }
            }
            if (const auto *fc = wobj->if_contains("forecast")) {
                const auto *arr = fc->if_array();
                if (!arr || arr->size() > 5) {
                    return {.error_message = "Invalid weather forecast"};
                }
                for (const auto &entry : *arr) {
                    const auto *dobj = entry.if_object();
                    WeatherDaySpec day;
                    if (!dobj || !read_text(*dobj, "label", day.label) || !read_text(*dobj, "icon", day.icon) ||
                            !read_text(*dobj, "min", day.temp_min) || !read_text(*dobj, "max", day.temp_max)) {
                        return {.error_message = "Invalid forecast day"};
                    }
                    w.forecast.push_back(std::move(day));
                }
            }
            if (const auto *hr = wobj->if_contains("hourly")) {
                const auto *arr = hr->if_array();
                if (!arr || arr->size() > 12) {
                    return {.error_message = "Invalid weather hourly"};
                }
                for (const auto &entry : *arr) {
                    const auto *hobj = entry.if_object();
                    WeatherHourSpec h;
                    if (!hobj || !read_text(*hobj, "hour", h.hour) || !read_text(*hobj, "temp", h.temp) ||
                            !read_text(*hobj, "icon", h.icon)) {
                        return {.error_message = "Invalid hourly item"};
                    }
                    w.hourly.push_back(std::move(h));
                }
            }
            if (const auto *cr = wobj->if_contains("credits")) {
                const auto *arr = cr->if_array();
                if (!arr || arr->size() > 8) {
                    return {.error_message = "Invalid weather credits"};
                }
                for (const auto &entry : *arr) {
                    if (!valid_text(entry)) {
                        return {.error_message = "Invalid credit string"};
                    }
                    if (!entry.as_string().empty()) {
                        w.credits.emplace_back(entry.as_string());
                    }
                }
            }
        }
        if (w.city.empty()) w.city = page.title;
        page.weather = std::move(w);
    }

    {
        auto next_page = std::make_shared<RuntimePage>(std::move(page));
        std::lock_guard lock(mutex_);
        next_page->layout = ++next_layout_;
        auto &app = pages_[*owner];
        app.page = std::move(next_page);
        app.actions.clear();
    }
    if (on_dirty_) {
        on_dirty_();
    }
    return {.success = true};
}

RuntimeUi::Result RuntimeUi::set_text(const Params &params)
{
    auto owner = system_.get_current_runtime_app_owner();
    if (!owner) {
        return {.error_message = "A runtime app context is required"};
    }
    const auto *values = object_param(params, "Values");
    if (!values || values->size() > MAX_ROWS + 6) {
        return {.error_message = "Expected a set of page labels"};
    }
    {
        std::lock_guard lock(mutex_);
        auto app = pages_.find(*owner);
        if (app == pages_.end() || !app->second.page) {
            return {.error_message = "Show a page before updating its text"};
        }
        auto page = std::make_shared<RuntimePage>(*app->second.page);
        for (const auto &item : *values) {
            auto *label = page->text_for(item.key());
            if (!label || !valid_text(item.value())) {
                return {.error_message = "Unknown label or invalid text"};
            }
            *label = item.value().as_string();
        }
        app->second.page = std::move(page);
    }
    if (on_dirty_) {
        on_dirty_();
    }
    return {.success = true};
}

RuntimeUi::Result RuntimeUi::update_page(const Params &params)
{
    auto owner = system_.get_current_runtime_app_owner();
    if (!owner) {
        return {.error_message = "A runtime app context is required"};
    }
    const auto *patch = object_param(params, "Patch");
    if (!patch) {
        return {.error_message = "Missing Patch object"};
    }
    std::unique_lock lock(mutex_);
    auto app = pages_.find(*owner);
    if (app == pages_.end() || !app->second.page) {
        return {.error_message = "Show a page before updating it"};
    }
    auto page = std::make_shared<RuntimePage>(*app->second.page);
    if (const auto *vals = patch->if_contains("values")) {
        const auto *obj = vals->if_object();
        if (!obj) {
            return {.error_message = "values must be an object"};
        }
        for (const auto &item : *obj) {
            auto *label = page->text_for(item.key());
            if (!label || !valid_text(item.value())) {
                return {.error_message = "Unknown label or invalid text"};
            }
            *label = item.value().as_string();
        }
    }
    if (const auto *subtitles = patch->if_contains("row_subtitles")) {
        const auto *obj = subtitles->if_object();
        if (!obj || obj->size() > page->rows.size()) {
            return {.error_message = "row_subtitles must be an object keyed by row ID"};
        }
        for (const auto &item : *obj) {
            auto row = std::ranges::find(page->rows, item.key(), &Widget::id);
            if (row == page->rows.end() || !row->subtitle || !valid_text(item.value())) {
                return {.error_message = "Unknown row subtitle or invalid text"};
            }
            *row->subtitle = item.value().as_string();
        }
    }
    if (const auto pct = read_int(*patch, "ring_percent")) {
        if (!page->ring) {
            page->ring = RingSpec{};
        }
        page->ring->percent = std::clamp(*pct, 0, 100);
    }
    if (const auto *col = patch->if_contains("ring_color")) {
        if (!valid_text(*col)) {
            return {.error_message = "Invalid ring_color"};
        }
        if (!page->ring) {
            page->ring = RingSpec{};
        }
        page->ring->color = resolve_semantic_color(col->as_string());
    }
    if (const auto filled = read_int(*patch, "dots_filled"); filled && page->dots) {
        page->dots->filled = std::clamp(*filled, 0, page->dots->total);
    }
    if (const auto *seg = patch->if_contains("active_segment")) {
        if (!valid_text(*seg)) {
            return {.error_message = "Invalid active_segment"};
        }
        const std::string_view active_id = seg->as_string();
        for (auto &segment : page->segments) {
            segment.active = segment.id == active_id;
        }
    }
    if (const auto *icons = patch->if_contains("action_icons")) {
        const auto *obj = icons->if_object();
        if (!obj) {
            return {.error_message = "action_icons must be an object"};
        }
        for (const auto &item : *obj) {
            if (!valid_text(item.value())) {
                return {.error_message = "Invalid icon name"};
            }
            auto found = std::ranges::find(page->actions, item.key(), &Widget::id);
            if (found != page->actions.end()) {
                found->icon = item.value().as_string();
            }
        }
    }
    if (const auto *selected_row = patch->if_contains("selected_row")) {
        if (!valid_text(*selected_row)) {
            return {.error_message = "Invalid selected_row"};
        }
        const std::string_view id = selected_row->as_string();
        for (auto &row : page->rows) {
            row.selected = row.id == id;
        }
    }
    if (const auto bx = read_int(*patch, "bubble_x")) {
        page->bubble_x = std::clamp(*bx, -100, 100);
    }
    if (const auto by = read_int(*patch, "bubble_y")) {
        page->bubble_y = std::clamp(*by, -100, 100);
    }
    if (const auto *ok = patch->if_contains("level_ok"); ok && ok->is_bool()) {
        page->level_ok = ok->as_bool();
    }
    if (const auto *light = patch->if_contains("light"); light && light->is_bool()) {
        page->crosshair_light = light->as_bool();
    }
    auto read_bars = [&](const char *key, std::array<uint8_t, 24> &dst) -> bool {
        if (const auto *v = patch->if_contains(key)) {
            if (const auto *arr = v->if_array()) {
                dst.fill(0);
                for (size_t i = 0; i < dst.size() && i < arr->size(); ++i) {
                    const auto &sample = (*arr)[i];
                    double value = 0;
                    if (const auto *n = sample.if_int64()) value = static_cast<double>(*n);
                    else if (const auto *u = sample.if_uint64()) value = static_cast<double>(*u);
                    else if (const auto *d = sample.if_double(); d && std::isfinite(*d)) value = *d;
                    dst[i] = static_cast<uint8_t>(std::clamp(value, 0.0, 100.0));
                }
                return !arr->empty();
            }
        }
        return false;
    };
    if (const auto *v = patch->if_contains("bars1"); v && v->is_array()) {
        page->has_bars1 = read_bars("bars1", page->bars1);
    }
    read_bars("bars2", page->bars2);
    if (const auto *expr_val = patch->if_contains("expression")) {
        if (!valid_text(*expr_val)) {
            return {.error_message = "Invalid expression"};
        }
        const auto parsed = expr::from_name(expr_val->as_string());
        if (!parsed) {
            return {.error_message = "Unknown expression"};
        }
        page->avatar_expr = *parsed;
    }
    if (const auto gx = read_int(*patch, "gaze_x")) {
        page->gaze_x = std::clamp(*gx, -100, 100);
    }
    if (const auto gy = read_int(*patch, "gaze_y")) {
        page->gaze_y = std::clamp(*gy, -100, 100);
    }
    if (const auto al = read_int(*patch, "audio_level")) {
        page->audio_level = std::clamp(*al, 0, 100);
    }
    if (const auto *ab = patch->if_contains("auto_blink"); ab && ab->is_bool()) {
        page->auto_blink = ab->as_bool();
    }
    if (const auto *bl = patch->if_contains("blink"); bl && bl->is_bool() && bl->as_bool()) {
        ++page->blink_seq;
    }
    app->second.page = std::move(page);
    lock.unlock();
    if (on_dirty_) {
        on_dirty_();
    }
    return {.success = true};
}

RuntimeUi::Result RuntimeUi::show_toast(const Params &params)
{
    auto owner = system_.get_current_runtime_app_owner();
    if (!owner) {
        return {.error_message = "A runtime app context is required"};
    }
    const auto text_it = params.find("Text");
    const auto *text = text_it == params.end() ? nullptr : std::get_if<std::string>(&text_it->second);
    if (!text || text->empty() || text->size() > MAX_TEXT_BYTES) {
        return {.error_message = "Expected a short Toast text"};
    }
    std::string_view kind = "info";
    if (const auto kind_it = params.find("Kind"); kind_it != params.end()) {
        if (const auto *k = std::get_if<std::string>(&kind_it->second)) {
            kind = *k;
        }
    }
    const uint32_t color = kind == "error" ? ui::SEMANTIC_DANGER :
                           kind == "warn" ? ui::SEMANTIC_WARN :
                           kind == "success" ? ui::ACCENT_PRIMARY : ui::SEMANTIC_INFO;
    {
        std::lock_guard lock(mutex_);
        pending_toast_ = RuntimeToast{*text, color};
    }
    if (on_dirty_) {
        on_dirty_();
    }
    return {.success = true};
}

} // namespace watch
