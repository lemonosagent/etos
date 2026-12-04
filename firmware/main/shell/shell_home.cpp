#include "app_slots.hpp"
#include "launcher_icons.hpp"
#include "shell_state.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstring>

namespace watch::app {

Shell shell;
watch::Settings preferences;
BackgroundTasks bg_tasks;

const char *tr(watch::Text text)
{
    return text.get(preferences.language);
}

void bind_locale(lv_obj_t *object, watch::Text text, void (*set_text)(lv_obj_t *, const char *))
{
    set_text(object, tr(text));
    shell.translations.push_back({object, text, set_text});
}

lv_obj_t *label(lv_obj_t *parent, watch::Text text, const lv_font_t *font, uint32_t color)
{
    auto *object = label(parent, "", font, color);
    bind_locale(object, text);
    return object;
}

void button_event(lv_event_t *notification)
{
    const auto *event = static_cast<const UiEvent *>(lv_event_get_user_data(notification));
    post_control_input(*event);
}

namespace {
std::mutex input_mutex;
struct PendingInput {
    std::optional<UiEvent> event;
    std::optional<UiEvent> next_preview;
    bool queued = false;
};
// One slot per slider, plus wake, back and the six configurable side-button gestures.
std::array<PendingInput, 10> pending_input;
}

void post_control_input(UiEvent event)
{
    unsigned slot;
    switch (event.action) {
    case Action::BrightnessPreview: slot = 0; break;
    case Action::VolumePreview: slot = 1; break;
    case Action::Brightness: slot = 0; break;
    case Action::Volume: slot = 1; break;
    case Action::Wake: slot = 2; break;
    case Action::Back: slot = 3; break;
    case Action::ButtonGesture: slot = 4 + event.value; break;
    default:
        xQueueSend(shell.events, &event, 0);
        return;
    }
    if (slot >= pending_input.size()) {
        return;
    }
    std::lock_guard lock(input_mutex);
    auto &input = pending_input[slot];
    if (slot >= 2 && !input.event && xQueueSend(shell.events, &event, 0) == pdTRUE) {
        return;
    }
    const bool preview = event.action == Action::BrightnessPreview || event.action == Action::VolumePreview;
    if (preview && input.event && (input.event->action == Action::Brightness || input.event->action == Action::Volume)) {
        input.next_preview = event; // A new drag must not erase the previous release.
    } else {
        input.event = event;
        input.next_preview.reset();
    }
    if (!input.queued) {
        const UiEvent marker{Action::ReadPendingInput, core::INVALID_APP_ID, static_cast<int>(slot)};
        input.queued = xQueueSend(shell.events, &marker, 0) == pdTRUE;
    }
}

bool read_control_input(UiEvent &event, TickType_t wait)
{
    // If the FIFO filled, the value is still in its slot. Reinsert a marker
    // when space opens, behind actions which were already accepted.
    {
        std::lock_guard lock(input_mutex);
        for (size_t i = 0; i < pending_input.size(); ++i) {
            auto &input = pending_input[i];
            if (input.event && !input.queued) {
                const UiEvent marker{Action::ReadPendingInput, core::INVALID_APP_ID, static_cast<int>(i)};
                if (xQueueSend(shell.events, &marker, 0) != pdTRUE) {
                    break;
                }
                input.queued = true;
            }
        }
    }
    if (xQueueReceive(shell.events, &event, wait) != pdTRUE) {
        return false;
    }
    if (event.action == Action::ReadPendingInput) {
        std::lock_guard lock(input_mutex);
        auto &input = pending_input[event.value];
        input.queued = false;
        if (!input.event) {
            return false;
        }
        event = *input.event;
        input.event = input.next_preview;
        input.next_preview.reset();
    }
    return true;
}

void bind_action(lv_obj_t *object, lv_event_code_t code, UiEvent event)
{
    auto *command = new UiEvent(event);
    lv_obj_add_event_cb(object, button_event, code, command);
    lv_obj_add_event_cb(object, [](lv_event_t *deleted) {
        delete static_cast<UiEvent *>(lv_event_get_user_data(deleted));
    }, LV_EVENT_DELETE, command);
}

lv_obj_t *button(lv_obj_t *parent, const char *title, uint32_t color, UiEvent event)
{
    auto *object = button(parent, title, color);
    bind_action(object, LV_EVENT_SHORT_CLICKED, event);
    return object;
}

lv_obj_t *button(lv_obj_t *parent, watch::Text title, uint32_t color, UiEvent event)
{
    auto *object = button(parent, "", color, event);
    bind_locale(lv_obj_get_child(object, 0), title);
    return object;
}

lv_obj_t *home_handle(lv_obj_t *parent)
{
    auto *handle = pane(parent);
    lv_obj_align(handle, LV_ALIGN_BOTTOM_MID, 0, -15);
    lv_obj_set_size(handle, 108, 33);
    auto *strip = rounded_strip(handle, FOREGROUND);
    lv_obj_set_size(strip, 84, 7);
    lv_obj_center(strip);
    lv_obj_remove_flag(handle, LV_OBJ_FLAG_CLICKABLE);
    return handle;
}

void update_page_indicator(lv_event_t *)
{
    const unsigned pages = shell.launcher_pages.load();
    const int width = lv_obj_get_content_width(shell.app_list);
    if (width <= 0) {
        return;
    }
    const int offset = lv_obj_get_scroll_x(shell.app_list);
    const int page = std::clamp((offset + width / 2) / width, 0, static_cast<int>(pages) - 1);
    shell.launcher_page.store(page + 1);
    if (pages > 7) {
        auto *count = lv_obj_get_child(shell.page_indicator, 0);
        if (!count) {
            return;
        }
        char text[32];
        std::snprintf(text, sizeof(text), "%d / %u", page + 1, pages);
        if (std::string_view(text) != lv_label_get_text(count)) {
            lv_label_set_text(count, text);
        }
        return;
    }
    for (unsigned i = 0; i < lv_obj_get_child_count(shell.page_indicator); ++i) {
        auto *dot = lv_obj_get_child(shell.page_indicator, i);
        const bool selected = i == static_cast<unsigned>(page);
        lv_obj_set_size(dot, selected ? 20 : 6, 6);
        lv_obj_set_style_bg_color(dot, lv_color_hex(selected ? ACCENT : INACTIVE_INDICATOR), LV_PART_MAIN);
    }
}

void initialize_panel(lv_obj_t *top);

void initialize_launcher_status()
{
    shell.launcher_clock = label(shell.launcher, "--:--", &lv_font_montserrat_28, FOREGROUND);
    lv_obj_align(shell.launcher_clock, LV_ALIGN_TOP_MID, 0, 43);

    auto *signal = pane(shell.launcher);
    place(signal, 43, 22, -83, 49);
    lv_obj_remove_flag(signal, LV_OBJ_FLAG_CLICKABLE);
    for (size_t i = 0; i < shell.launcher_wifi_dots.size(); ++i) {
        auto *dot = rounded_strip(signal, INACTIVE_INDICATOR);
        lv_obj_set_size(dot, 7, 7);
        lv_obj_align(dot, LV_ALIGN_LEFT_MID, 12 * static_cast<int>(i), 0);
        shell.launcher_wifi_dots[i] = dot;
    }

    auto *battery = pane(shell.launcher);
    place(battery, 50, 22, 83, 49);
    lv_obj_remove_flag(battery, LV_OBJ_FLAG_CLICKABLE);
    auto *outline = pane(battery);
    lv_obj_remove_flag(outline, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_set_size(outline, 33, 16);
    lv_obj_align(outline, LV_ALIGN_LEFT_MID, 2, 0);
    lv_obj_set_style_border_width(outline, 2, LV_PART_MAIN);
    lv_obj_set_style_border_color(outline, lv_color_hex(MUTED), LV_PART_MAIN);
    lv_obj_set_style_radius(outline, 5, LV_PART_MAIN);
    auto *terminal = rounded_strip(battery, MUTED);
    lv_obj_set_size(terminal, 3, 7);
    lv_obj_align(terminal, LV_ALIGN_LEFT_MID, 36, 0);
    shell.launcher_battery_fill = rounded_strip(battery, FOREGROUND);
    lv_obj_set_height(shell.launcher_battery_fill, 8);
    lv_obj_align(shell.launcher_battery_fill, LV_ALIGN_LEFT_MID, 6, 0);
    lv_obj_add_flag(shell.launcher_battery_fill, LV_OBJ_FLAG_HIDDEN);
    shell.launcher_battery_placeholder = label(battery, "?", ui::FONT_BODY, MUTED);
    lv_obj_align(shell.launcher_battery_placeholder, LV_ALIGN_LEFT_MID, 14, 0);
    shell.launcher_battery_bolt = label(battery, LV_SYMBOL_CHARGE, &lv_font_montserrat_14, ACCENT);
    lv_obj_align(shell.launcher_battery_bolt, LV_ALIGN_RIGHT_MID, 0, 0);
    lv_obj_add_flag(shell.launcher_battery_bolt, LV_OBJ_FLAG_HIDDEN);
}

unsigned wifi_dot_count(std::optional<int> rssi)
{
    if (!rssi) {
        return 0;
    }
    return 1u + (*rssi >= -75) + (*rssi >= -65) + (*rssi >= -55);
}

std::array<lv_obj_t *, 4> create_wifi_bars(lv_obj_t *parent, unsigned signal)
{
    std::array<lv_obj_t *, 4> bars{};
    for (size_t i = 0; i < bars.size(); ++i) {
        auto *bar = rounded_strip(parent, INACTIVE_INDICATOR);
        lv_obj_set_size(bar, 4, 4 + 3 * i);
        lv_obj_set_style_radius(bar, 1, LV_PART_MAIN);
        lv_obj_set_style_bg_color(bar, lv_color_hex(ACCENT), LV_STATE_USER_1);
        lv_obj_align(bar, LV_ALIGN_BOTTOM_LEFT, 7 * static_cast<int>(i), -33);
        lv_obj_set_state(bar, LV_STATE_USER_1, i < signal);
        bars[i] = bar;
    }
    return bars;
}

void update_launcher_status(unsigned signal, const std::optional<PowerStatus> &power)
{
    if (signal != shell.rendered_wifi_dots) {
        for (size_t i = 0; i < shell.launcher_wifi_dots.size(); ++i) {
            const auto color = i < signal ? FOREGROUND : INACTIVE_INDICATOR;
            lv_obj_set_style_bg_color(shell.launcher_wifi_dots[i], lv_color_hex(color), LV_PART_MAIN);
        }
        shell.rendered_wifi_dots = signal;
    }
    if (power != shell.rendered_power) {
        const auto level = power ? power->percentage : std::nullopt;
        const unsigned percent = level.value_or(0);
        const bool charging = power && power->charging;
        lv_obj_set_flag(shell.launcher_battery_fill, LV_OBJ_FLAG_HIDDEN, percent == 0);
        lv_obj_set_width(shell.launcher_battery_fill, std::max(1u, (25 * percent + 50) / 100));
        const uint32_t color = charging ? ACCENT : percent <= 15 ? ui::SEMANTIC_DANGER : FOREGROUND;
        lv_obj_set_style_bg_color(shell.launcher_battery_fill, lv_color_hex(color), LV_PART_MAIN);
        lv_label_set_text(shell.launcher_battery_placeholder, power && !power->present ? "-" : "?");
        lv_obj_set_flag(shell.launcher_battery_placeholder, LV_OBJ_FLAG_HIDDEN, level.has_value());
        lv_obj_set_flag(shell.launcher_battery_bolt, LV_OBJ_FLAG_HIDDEN, !power || !power->external);
        lv_obj_set_style_text_color(shell.launcher_battery_bolt, lv_color_hex(charging ? ACCENT : MUTED), LV_PART_MAIN);
        shell.rendered_power = power;
    }
}

void initialize_shell(lv_display_t *display)
{
    shell.root = pane(lv_display_get_screen_active(display));
    lv_obj_set_style_bg_color(shell.root, lv_color_hex(BACKGROUND), LV_PART_MAIN);
    lv_obj_set_style_bg_opa(shell.root, LV_OPA_COVER, LV_PART_MAIN);
    shell.home = pane(shell.root);

    bind_action(shell.home, LV_EVENT_LONG_PRESSED, open_setting(Panel::Clock));
    bind_action(shell.home, LV_EVENT_SHORT_CLICKED, {Action::ShowApps});
    create_clock_dial();

    // Top rim battery arc (r=222 -> 452px outer diameter, -45..+45 deg around 12 o'clock)
    shell.watch_battery_arc = lv_arc_create(shell.home);
    lv_obj_remove_style_all(shell.watch_battery_arc);
    lv_obj_remove_flag(shell.watch_battery_arc, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_set_size(shell.watch_battery_arc, 452, 452);
    lv_obj_center(shell.watch_battery_arc);
    lv_arc_set_rotation(shell.watch_battery_arc, 225);
    lv_arc_set_bg_angles(shell.watch_battery_arc, 0, 90);
    lv_arc_set_range(shell.watch_battery_arc, 0, 100);
    lv_arc_set_value(shell.watch_battery_arc, 0);
    lv_obj_set_style_arc_width(shell.watch_battery_arc, 7, LV_PART_MAIN);
    lv_obj_set_style_arc_color(shell.watch_battery_arc, lv_color_hex(ui::SURFACE_2), LV_PART_MAIN);
    lv_obj_set_style_arc_rounded(shell.watch_battery_arc, true, LV_PART_MAIN);
    lv_obj_set_style_arc_width(shell.watch_battery_arc, 7, LV_PART_INDICATOR);
    lv_obj_set_style_arc_color(shell.watch_battery_arc, lv_color_hex(ACCENT), LV_PART_INDICATOR);
    lv_obj_set_style_arc_rounded(shell.watch_battery_arc, true, LV_PART_INDICATOR);

    shell.power = label(shell.home, "", &lv_font_montserrat_20, ACCENT);
    lv_obj_align(shell.power, LV_ALIGN_TOP_MID, 0, 44);

    // Live Background Activity Capsule (visible only when an app opts into background audio/timer)
    shell.watch_bg_pill = lv_button_create(shell.home);
    lv_obj_remove_style_all(shell.watch_bg_pill);
    lv_obj_set_size(shell.watch_bg_pill, LV_SIZE_CONTENT, 38);
    lv_obj_set_style_max_width(shell.watch_bg_pill, 236, LV_PART_MAIN);
    lv_obj_align(shell.watch_bg_pill, LV_ALIGN_TOP_MID, 0, 92);
    lv_obj_set_style_radius(shell.watch_bg_pill, LV_RADIUS_CIRCLE, LV_PART_MAIN);
    lv_obj_set_style_bg_opa(shell.watch_bg_pill, LV_OPA_COVER, LV_PART_MAIN);
    lv_obj_set_style_bg_color(shell.watch_bg_pill, lv_color_hex(ui::SURFACE_1), LV_PART_MAIN);
    lv_obj_set_style_bg_color(shell.watch_bg_pill, lv_color_hex(ui::SURFACE_2), LV_STATE_PRESSED);
    lv_obj_set_style_border_width(shell.watch_bg_pill, 1, LV_PART_MAIN);
    lv_obj_set_style_border_color(shell.watch_bg_pill, lv_color_hex(ui::STROKE_SUBTLE), LV_PART_MAIN);
    lv_obj_set_style_pad_hor(shell.watch_bg_pill, 16, LV_PART_MAIN);
    lv_obj_set_style_pad_column(shell.watch_bg_pill, 8, LV_PART_MAIN);
    lv_obj_set_flex_flow(shell.watch_bg_pill, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(shell.watch_bg_pill, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    shell.watch_bg_icon = label(shell.watch_bg_pill, LV_SYMBOL_BELL, &lv_font_montserrat_14, ACCENT);
    shell.watch_bg_label = label(shell.watch_bg_pill, "", &lv_font_montserrat_20, FOREGROUND);
    lv_label_set_long_mode(shell.watch_bg_label, LV_LABEL_LONG_DOT);
    lv_obj_set_style_max_width(shell.watch_bg_label, 176, LV_PART_MAIN);
    bind_action(shell.watch_bg_pill, LV_EVENT_SHORT_CLICKED, {Action::OpenBgApp});
    lv_obj_add_flag(shell.watch_bg_pill, LV_OBJ_FLAG_HIDDEN);

    // Hero tabular clock + date
    shell.clock = label(shell.home, "--:--", ui::hero_font(), FOREGROUND);
    lv_obj_align(shell.clock, LV_ALIGN_TOP_MID, 0, 158);
    shell.date = label(shell.home, tr(words::time_connect_wifi), &lv_font_montserrat_20, MUTED);
    lv_obj_align(shell.date, LV_ALIGN_TOP_MID, 0, 240);

    // Dual pure-icon circular quick buttons (64x64, ICON_MD 28px, no cramped text on Watch Face)
    shell.watch_wifi_btn = ui::circle_button(shell.home, 64, LV_SYMBOL_WIFI, &lv_font_montserrat_28,
                                             ui::SURFACE_1, MUTED, ui::STROKE_SUBTLE, 1);
    lv_obj_align(shell.watch_wifi_btn, LV_ALIGN_TOP_MID, -56, 298);
    bind_action(shell.watch_wifi_btn, LV_EVENT_SHORT_CLICKED, open_setting(Panel::Wifi));

    auto *apps_btn = ui::circle_button(shell.home, 64, LV_SYMBOL_LIST, &lv_font_montserrat_28,
                                       ui::ACCENT_SOFT, ACCENT, ui::blend_hex(ui::SURFACE_1, ACCENT, 45), 1);
    shell.watch_apps_btn = apps_btn;
    lv_obj_align(apps_btn, LV_ALIGN_TOP_MID, 56, 298);
    bind_action(apps_btn, LV_EVENT_SHORT_CLICKED, {Action::ShowApps});

    // Subtle bottom swipe-up cue
    auto *cue = label(shell.home, LV_SYMBOL_UP, &lv_font_montserrat_14, INACTIVE_INDICATOR);
    shell.watch_cue = cue;
    lv_obj_align(cue, LV_ALIGN_TOP_MID, 0, 412);

    update_clock_face(nullptr, "--:--");

    shell.launcher = pane(shell.root);
    lv_obj_set_style_bg_color(shell.launcher, lv_color_hex(BACKGROUND), LV_PART_MAIN);
    lv_obj_set_style_bg_opa(shell.launcher, LV_OPA_COVER, LV_PART_MAIN);
    shell.app_list = ui::grid(shell.launcher, update_page_indicator);
    lv_obj_set_height(shell.app_list, LV_PCT(100));

    initialize_launcher_status();

    shell.page_indicator = pane(shell.launcher);
    lv_obj_remove_flag(shell.page_indicator, LV_OBJ_FLAG_CLICKABLE);
    place(shell.page_indicator, 204, 20, 0, 402);
    lv_obj_set_flex_flow(shell.page_indicator, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(shell.page_indicator, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_set_style_pad_column(shell.page_indicator, 8, LV_PART_MAIN);
    lv_obj_add_flag(shell.launcher, LV_OBJ_FLAG_HIDDEN);
    initialize_panel(lv_display_get_layer_top(display));
}

void app_tile_hop_exec(void *object, int32_t offset_y)
{
    lv_obj_set_style_translate_y(static_cast<lv_obj_t *>(object), offset_y, LV_PART_MAIN);
}

void bind_launcher_tile_action(lv_obj_t *tile, UiEvent event)
{
    auto *command = new UiEvent(event);
    lv_obj_add_event_cb(tile, [](lv_event_t *notification) {
        auto *target = lv_event_get_current_target_obj(notification);
        auto *cmd = static_cast<UiEvent *>(lv_event_get_user_data(notification));
        if (!target || !cmd || lv_anim_get(target, app_tile_hop_exec) != nullptr) {
            return;
        }
        // Prevent double-tapping another tile while the launch hop animation is in flight.
        ui::suppress_taps_for(220);

        lv_anim_t hop;
        lv_anim_init(&hop);
        lv_anim_set_var(&hop, target);
        lv_anim_set_values(&hop, 0, -14);
        lv_anim_set_duration(&hop, 90);
        lv_anim_set_path_cb(&hop, lv_anim_path_ease_out);
        lv_anim_set_exec_cb(&hop, app_tile_hop_exec);
        lv_anim_set_user_data(&hop, cmd);
        lv_anim_set_completed_cb(&hop, [](lv_anim_t *anim) {
            auto *t = static_cast<lv_obj_t *>(anim->var);
            const auto *queued = static_cast<const UiEvent *>(lv_anim_get_user_data(anim));
            if (queued) {
                post_control_input(*queued);
            }
            lv_anim_t settle;
            lv_anim_init(&settle);
            lv_anim_set_var(&settle, t);
            lv_anim_set_values(&settle, -14, 0);
            lv_anim_set_duration(&settle, 95);
            lv_anim_set_path_cb(&settle, lv_anim_path_ease_in);
            lv_anim_set_exec_cb(&settle, app_tile_hop_exec);
            lv_anim_set_completed_cb(&settle, [](lv_anim_t *done) {
                auto *obj = static_cast<lv_obj_t *>(done->var);
                lv_obj_set_style_translate_y(obj, 0, LV_PART_MAIN);
            });
            if (!lv_anim_start(&settle)) {
                lv_obj_set_style_translate_y(t, 0, LV_PART_MAIN);
            }
        });
        if (!lv_anim_start(&hop)) {
            lv_obj_set_style_translate_y(target, 0, LV_PART_MAIN);
            post_control_input(*cmd);
        }
    }, LV_EVENT_SHORT_CLICKED, command);
    lv_obj_add_event_cb(tile, [](lv_event_t *deleted) {
        delete static_cast<UiEvent *>(lv_event_get_user_data(deleted));
    }, LV_EVENT_DELETE, command);
}

void app_tile(lv_obj_t *parent, unsigned index, const char *name, const char *glyph, uint32_t color,
              UiEvent action, const ui::LauncherArtwork *artwork = nullptr, const char *image_path = nullptr)
{
    auto *tile = ui::grid_tile(parent, index, name, glyph, color, artwork, image_path);
    bind_launcher_tile_action(tile, action);
}

struct AppTileVisual {
    const char *glyph = nullptr;
    bool use_dial = false;
    uint32_t color = ui::ACCENT_PRIMARY;
};

AppTileVisual resolve_app_visual(const AppItem &app, const char *fallback_glyph)
{
    constexpr std::array<uint32_t, 5> palette{
        ui::ACCENT_PRIMARY, ui::SEMANTIC_INFO, ui::SEMANTIC_DANGER, ui::SEMANTIC_WARN, ui::SEMANTIC_PURPLE
    };
    uint32_t hash = 2166136261u;
    for (const unsigned char byte : app.manifest_id) {
        hash = (hash ^ byte) * 16777619u;
    }
    AppTileVisual vis{fallback_glyph, false, palette[hash % palette.size()]};

    const std::string_view spec(app.icon_id);
    if (spec.empty()) {
        return vis;
    }
    const auto colon = spec.find(':');
    const std::string_view icon = colon == std::string_view::npos ? spec : spec.substr(0, colon);
    const std::string_view col = colon == std::string_view::npos ? std::string_view{} : spec.substr(colon + 1);

    if (icon == "dial" || icon == "timer" || icon == "clock") {
        vis.glyph = nullptr;
        vis.use_dial = true;
    } else if (icon == "plus" || icon == "calc" || icon == "add") {
        vis.glyph = LV_SYMBOL_PLUS;
    } else if (icon == "bell" || icon == "alarm") {
        vis.glyph = LV_SYMBOL_BELL;
    } else if (icon == "charge" || icon == "bolt") {
        vis.glyph = LV_SYMBOL_CHARGE;
    } else if (icon == "power" || icon == "key") {
        vis.glyph = LV_SYMBOL_POWER;
    } else if (icon == "gps" || icon == "crosshair") {
        vis.glyph = LV_SYMBOL_GPS;
    } else if (icon == "edit" || icon == "draw" || icon == "pen") {
        vis.glyph = LV_SYMBOL_EDIT;
    } else if (icon == "audio" || icon == "mic" || icon == "spectrum") {
        vis.glyph = LV_SYMBOL_AUDIO;
    } else if (icon == "loop" || icon == "level") {
        vis.glyph = LV_SYMBOL_LOOP;
    } else if (icon == "play" || icon == "music") {
        vis.glyph = LV_SYMBOL_PLAY;
    } else if (icon == "refresh" || icon == "stopwatch") {
        vis.glyph = LV_SYMBOL_REFRESH;
    } else if (icon == "eye" || icon == "nomi" || icon == "breathe") {
        vis.glyph = LV_SYMBOL_EYE_OPEN;
    } else if (icon == "folder" || icon == "directory" || icon == "files") {
        vis.glyph = LV_SYMBOL_DIRECTORY;
    } else if (icon == "file") {
        vis.glyph = LV_SYMBOL_FILE;
    } else if (icon == "wifi") {
        vis.glyph = LV_SYMBOL_WIFI;
    } else if (icon == "settings") {
        vis.glyph = LV_SYMBOL_SETTINGS;
    } else if (icon == "list") {
        vis.glyph = LV_SYMBOL_LIST;
    } else if (icon == "image") {
        vis.glyph = LV_SYMBOL_IMAGE;
    } else if (icon == "download") {
        vis.glyph = LV_SYMBOL_DOWNLOAD;
    } else if (icon == "upload") {
        vis.glyph = LV_SYMBOL_UPLOAD;
    } else if (icon == "trash") {
        vis.glyph = LV_SYMBOL_TRASH;
    } else if (icon == "ok" || icon == "check") {
        vis.glyph = LV_SYMBOL_OK;
    } else if (icon == "weather" || icon == "sun" || icon == "cloud") {
        vis.glyph = "$weather";
    }

    if (col == "accent" || col == "green") {
        vis.color = ui::ACCENT_PRIMARY;
    } else if (col == "info" || col == "blue") {
        vis.color = ui::SEMANTIC_INFO;
    } else if (col == "danger" || col == "red") {
        vis.color = ui::SEMANTIC_DANGER;
    } else if (col == "warn" || col == "amber" || col == "orange") {
        vis.color = ui::SEMANTIC_WARN;
    } else if (col == "purple") {
        vis.color = ui::SEMANTIC_PURPLE;
    } else if (col == "muted") {
        vis.color = MUTED;
    } else if (col.size() == 7 && col.front() == '#') {
        uint32_t hex = 0;
        bool valid = true;
        for (size_t i = 1; i < 7; ++i) {
            const char c = col[i];
            const int d = (c >= '0' && c <= '9') ? (c - '0') :
                          (c >= 'a' && c <= 'f') ? (10 + c - 'a') :
                          (c >= 'A' && c <= 'F') ? (10 + c - 'A') : -1;
            if (d < 0) {
                valid = false;
                break;
            }
            hex = (hex << 4) | static_cast<uint32_t>(d);
        }
        if (valid) {
            vis.color = hex;
        }
    }
    return vis;
}

void populate_app_loading_icon(lv_obj_t *parent, const core::AppManifest &manifest)
{
    if (!parent) return;
    lv_obj_clean(parent);
    if (const auto *artwork = ui::launcher_artwork(manifest.id)) {
        lv_obj_center(ui::app_icon_badge(parent, nullptr, artwork->color, artwork));
        return;
    }
    AppItem item{};
    item.manifest_id = manifest.id;
    item.icon_id = manifest.icon_id;
    item.icon_initial = manifest.name.empty() ? '\0' : manifest.name.front();
    char initial[2]{item.icon_initial, '\0'};
    if (initial[0] >= 'a' && initial[0] <= 'z') {
        initial[0] -= 'a' - 'A';
    }
    const bool has_initial = (initial[0] >= 'A' && initial[0] <= 'Z') || (initial[0] >= '0' && initial[0] <= '9');
    const auto vis = resolve_app_visual(item, has_initial ? initial : LV_SYMBOL_DIRECTORY);

    std::string icon_path;
    if (!watch::system_apps::reserved(manifest.id) && !manifest.app_path.empty()) {
        icon_path = manifest.app_path + "/";
        if (manifest.icon_path.ends_with(".png")) {
            icon_path += manifest.icon_path;
        } else {
            if (!manifest.resource_dir.empty()) icon_path += manifest.resource_dir + "/";
            icon_path += "launcher.png";
        }
    }
    lv_obj_center(ui::app_icon_badge(parent, vis.use_dial ? nullptr : vis.glyph, vis.color, nullptr, icon_path.c_str()));
}

void draw_apps(const std::vector<AppItem> &apps)
{
    constexpr unsigned tiles_per_page = app_slots::per_page;
    const unsigned pages = std::max<unsigned>(1, (apps.size() + tiles_per_page - 1) / tiles_per_page);
    const unsigned previous = std::clamp(shell.launcher_page.load(), 1u, pages);
    lv_obj_clean(shell.app_list);
    lv_obj_clean(shell.page_indicator);

    for (unsigned page_index = 0; page_index < pages; ++page_index) {
        auto *page = ui::grid_page(shell.app_list, page_index);
        const unsigned start = page_index * tiles_per_page;
        for (unsigned slot = 0; slot < tiles_per_page && start + slot < apps.size(); ++slot) {
            const auto &app = apps[start + slot];
            const auto action = app.manifest_id == watch::system_apps::settings ? UiEvent{Action::Settings} :
                                app.manifest_id == watch::system_apps::clock ? open_setting(Panel::Clock) :
                                UiEvent{Action::Open, app.id};
            if (const auto *artwork = ui::launcher_artwork(app.manifest_id)) {
                app_tile(page, slot, app.name.c_str(), nullptr, artwork->color, action, artwork);
                continue;
            }
            char initial[2]{app.icon_initial, '\0'};
            if (initial[0] >= 'a' && initial[0] <= 'z') {
                initial[0] -= 'a' - 'A';
            }
            const bool has_initial = (initial[0] >= 'A' && initial[0] <= 'Z') || (initial[0] >= '0' && initial[0] <= '9');
            const auto vis = resolve_app_visual(app, has_initial ? initial : LV_SYMBOL_DIRECTORY);
            app_tile(page, slot, app.name.c_str(), vis.use_dial ? nullptr : vis.glyph, vis.color, action,
                     nullptr, app.launcher_icon_path.c_str());
        }
    }
    if (pages > 7) {
        label(shell.page_indicator, "", ui::FONT_BODY, MUTED);
    } else if (pages > 1) {
        for (unsigned i = 0; i < pages; ++i) {
            rounded_strip(shell.page_indicator, INACTIVE_INDICATOR);
        }
    }
    shell.launcher_pages.store(pages);
    lv_obj_update_layout(shell.app_list);
    lv_obj_scroll_to_x(shell.app_list, (previous - 1) * lv_obj_get_content_width(shell.app_list), LV_ANIM_OFF);
    update_page_indicator(nullptr);
}

void text_if_changed(lv_obj_t *object, std::string_view value)
{
    if (value != lv_label_get_text(object)) {
        ui::invalidate_card_cache(object);
        const std::string text(value);
        lv_label_set_text(object, text.c_str());
    }
}

void draw_installed_apps(const std::vector<AppItem> &apps)
{
    const int scroll_y = lv_obj_get_scroll_y(shell.installed_list);
    lv_obj_clean(shell.installed_list);
    for (const auto &app : apps) {
        if (watch::system_apps::reserved(app.manifest_id)) {
            const auto row = ui::card(shell.installed_list, app.name.c_str(),
                                      {.subtitle = tr(words::system_app), .subtitle_font = ui::FONT_BODY});
            lv_obj_remove_flag(row.root, LV_OBJ_FLAG_CLICKABLE);
            continue;
        }
        const auto &detail = app.version.empty() ? app.manifest_id : app.version;
        const auto row = ui::card(shell.installed_list, app.name.c_str(),
                                  {.subtitle = detail.c_str(), .right_width = 16, .subtitle_font = ui::FONT_BODY});
        auto *chevron = label(row.right, LV_SYMBOL_RIGHT, &lv_font_montserrat_14, MUTED);
        lv_obj_align(chevron, LV_ALIGN_RIGHT_MID, 0, 0);
        bind_action(row.root, LV_EVENT_SHORT_CLICKED, {Action::Remove, app.id});
    }
    lv_obj_set_flag(shell.no_installed_apps, LV_OBJ_FLAG_HIDDEN, !apps.empty());
    lv_obj_update_layout(shell.installed_list);
    lv_obj_scroll_to_y(shell.installed_list, scroll_y, LV_ANIM_OFF);
    ui::update_list_scrollbar(shell.installed_list);
}

lv_obj_t *panel_page(lv_obj_t *parent, watch::Text title, bool show_back)
{
    auto page = ui::page(parent, tr(title), show_back, [](lv_event_t *) {
        const UiEvent back{Action::Back};
        post_control_input(back);
    });
    bind_locale(page.heading, title);
    return page.root;
}

} // namespace watch::app
