#include "runtime_ui_internal.hpp"
#include "app_failure.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <string_view>
#include <utility>
#include <vector>

namespace watch {
namespace service = esp_brookesia::service;
using ValueType = service::FunctionValueType;
using namespace runtime_ui_detail;

RuntimeUi::RuntimeUi(esp_brookesia::system::core::System &system)
    : ServiceBase({
        .name = "WatchUI", .description = "Shared watch pages, ring gauges, keypads, canvas, level, spectrum, avatar, hold-confirm and toasts",
        .version = "1.0.13",
    }), system_(system) {}

std::vector<service::FunctionSchema> RuntimeUi::get_function_schemas()
{
    return {
        {.name = "ShowPage", .description = "Replace the caller's system-styled round watch page",
         .parameters = {{.name = "Page", .type = ValueType::Object}}, .require_scheduler = false},
        {.name = "SetText", .description = "Update page labels without replacing the layout",
         .parameters = {{.name = "Values", .type = ValueType::Object}}, .require_scheduler = false},
        {.name = "Update", .description = "Incrementally update labels, row subtitles, ring progress, segments, dots or action icons",
         .parameters = {{.name = "Patch", .type = ValueType::Object}}, .require_scheduler = false},
        {.name = "ShowToast", .description = "Show a brief global status pill at the top of the watch",
         .parameters = {{.name = "Text", .type = ValueType::String},
                        {.name = "Kind", .type = ValueType::String, .default_value = std::string{"info"}}},
         .require_scheduler = false},
        {.name = "TakeAction", .description = "Read and remove the caller's next accepted tap or $back event",
         .require_scheduler = false, .return_value = service::FunctionReturnSchema{.type = ValueType::String}},
    };
}

RuntimeUi::FunctionHandlerMap RuntimeUi::get_function_handlers()
{
    return {
        [this](Params &&params) { return show_page(params); },
        [this](Params &&params) { return set_text(params); },
        [this](Params &&params) { return update_page(params); },
        [this](Params &&params) { return show_toast(params); },
        [this](Params &&) { return take_action(); },
    };
}

std::vector<service::EventSchema> RuntimeUi::get_event_schemas()
{
    return {{.name = "ActionReady", .description = "At least one app may have a queued action",
             .items = {{.name = "pending", .type = service::EventItemType::Boolean}}}};
}

RuntimeUi::Result RuntimeUi::take_action()
{
    auto owner = system_.get_current_runtime_app_owner();
    if (!owner) {
        return {.error_message = "A runtime app context is required"};
    }
    std::unique_lock lock(mutex_);
    auto app = pages_.find(*owner);
    if (app == pages_.end() || app->second.actions.empty()) {
        return {.success = true, .data = std::string{}};
    }
    auto id = std::move(app->second.actions.front());
    app->second.actions.pop_front();
    return {.success = true, .data = std::move(id)};
}

bool RuntimeUi::can_go_back(AppId owner)
{
    std::lock_guard lock(mutex_);
    auto app = pages_.find(owner);
    return app != pages_.end() && app->second.page && app->second.page->can_back;
}

bool RuntimeUi::trigger_back(AppId owner)
{
    uint32_t layout = 0;
    {
        std::lock_guard lock(mutex_);
        auto app = pages_.find(owner);
        if (app == pages_.end() || !app->second.page || !app->second.page->can_back) {
            return false;
        }
        layout = app->second.page->layout;
    }
    return post_action(owner, layout, "$back");
}

std::optional<RuntimeToast> RuntimeUi::take_toast()
{
    std::lock_guard lock(mutex_);
    auto out = std::move(pending_toast_);
    pending_toast_.reset();
    return out;
}

bool RuntimeUi::post_action(AppId owner, uint32_t layout, std::string_view id)
{
    const auto sent = watch::try_app_task([&] {
        {
            std::lock_guard lock(mutex_);
            auto app = pages_.find(owner);
            if (app == pages_.end() || !app->second.page || app->second.page->layout != layout ||
                    app->second.actions.size() >= MAX_ACTIONS) {
                return false;
            }
            app->second.actions.emplace_back(id);
        }
        publish_event("ActionReady", service::EventItemMap{{"pending", true}});
        return true;
    });
    return sent && *sent;
}

void RuntimeUi::bind_action(lv_obj_t *object, AppId owner, uint32_t layout, const std::string &id)
{
    struct Action {
        RuntimeUi *service;
        AppId owner;
        uint32_t layout;
        std::string id;
    };
    auto action = std::make_unique<Action>(this, owner, layout, id);
    if (!lv_obj_add_event_cb(object, [](lv_event_t *event) {
            delete static_cast<Action *>(lv_event_get_user_data(event));
        }, LV_EVENT_DELETE, action.get())) return;
    lv_obj_add_event_cb(object, [](lv_event_t *event) {
        const auto *action = static_cast<const Action *>(lv_event_get_user_data(event));
        action->service->post_action(action->owner, action->layout, action->id);
    }, LV_EVENT_SHORT_CLICKED, action.release());
}

void RuntimeUi::create_page(const RuntimePage &page, AppId owner, lv_obj_t *anchor, int weather_page)
{
    root_ = ui::pane(lv_obj_get_parent(anchor));
    lv_obj_set_style_bg_color(root_, lv_color_hex(ui::BG_CANVAS), LV_PART_MAIN);
    lv_obj_set_style_bg_opa(root_, LV_OPA_COVER, LV_PART_MAIN);
    lv_obj_add_flag(root_, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_move_to_index(root_, lv_obj_get_index(anchor));

    if (page.tmpl == PageTemplate::Weather) {
        create_weather_page(page, owner, weather_page);
        return;
    }
    if (create_custom_page(page, owner)) {
        return;
    }

    // --- Template 1: ETOS Ring Gauge Template (Timer, Pomodoro, Media) ---
    if (page.is_ring_template) {
        const uint32_t accent = page.ring ? page.ring->color : ui::ACCENT_PRIMARY;
        if (page.ring) {
            ring_arc_ = lv_arc_create(root_);
            lv_obj_remove_style_all(ring_arc_);
            lv_obj_remove_flag(ring_arc_, LV_OBJ_FLAG_CLICKABLE);
            lv_obj_set_size(ring_arc_, 456, 456);
            lv_obj_center(ring_arc_);
            lv_arc_set_rotation(ring_arc_, 270);
            lv_arc_set_bg_angles(ring_arc_, 0, 360);
            lv_arc_set_range(ring_arc_, 0, 100);
            lv_arc_set_value(ring_arc_, page.ring->percent);
            lv_obj_set_style_arc_width(ring_arc_, 10, LV_PART_MAIN);
            lv_obj_set_style_arc_color(ring_arc_, lv_color_hex(ui::SURFACE_2), LV_PART_MAIN);
            lv_obj_set_style_arc_width(ring_arc_, 10, LV_PART_INDICATOR);
            lv_obj_set_style_arc_color(ring_arc_, lv_color_hex(accent), LV_PART_INDICATOR);
            lv_obj_set_style_arc_rounded(ring_arc_, true, LV_PART_INDICATOR);
        }

        if (!page.segments.empty()) {
            const int count = static_cast<int>(page.segments.size());
            const int seg_w = count == 3 ? 82 : count == 2 ? 112 : 148;
            constexpr int seg_gap = 6;
            int x = -(count - 1) * (seg_w + seg_gap) / 2;
            for (const auto &seg : page.segments) {
                auto *pill = lv_button_create(root_);
                lv_obj_remove_style_all(pill);
                ui::place(pill, seg_w, 40, x, 70);
                lv_obj_set_style_radius(pill, LV_RADIUS_CIRCLE, LV_PART_MAIN);
                lv_obj_set_style_bg_opa(pill, LV_OPA_COVER, LV_PART_MAIN);
                lv_obj_set_style_bg_color(pill, lv_color_hex(seg.active ? accent : ui::SURFACE_1), LV_PART_MAIN);
                lv_obj_set_style_border_width(pill, seg.active ? 0 : 1, LV_PART_MAIN);
                lv_obj_set_style_border_color(pill, lv_color_hex(ui::STROKE_SUBTLE), LV_PART_MAIN);
                auto *lbl = ui::label(pill, seg.title.c_str(), ui::FONT_BODY,
                                      seg.active ? ui::ACCENT_FG : ui::FG_MUTED);
                fit_label(lbl, seg_w - 12, LV_TEXT_ALIGN_CENTER);
                lv_obj_center(lbl);
                labels_.emplace(seg.id, lbl);
                segments_.emplace(seg.id, pill);
                bind_action(pill, owner, page.layout, seg.id);
                x += seg_w + seg_gap;
            }
        } else if (!page.title.empty()) {
            auto *heading = ui::label(root_, page.title.c_str(), ui::FONT_TITLE, ui::FG_PRIMARY);
            fit_label(heading, 240, LV_TEXT_ALIGN_CENTER);
            lv_obj_align(heading, LV_ALIGN_TOP_MID, 0, 62);
        }

        if (page.value) {
            auto *val = ui::label(root_, page.value->c_str(), ui::hero_font(), ui::FG_PRIMARY);
            fit_label(val, 382, LV_TEXT_ALIGN_CENTER);
            lv_obj_align(val, LV_ALIGN_TOP_MID, 0, 158);
            labels_.emplace("value", val);
        }

        if (page.dots && page.dots->total > 0) {
            const int n = page.dots->total;
            constexpr int spacing = 18;
            int x = -(n - 1) * spacing / 2;
            for (int i = 0; i < n; ++i) {
                auto *dot = ui::rounded_strip(root_, i < page.dots->filled ? accent : ui::SURFACE_2);
                ui::place(dot, 9, 9, x, 240);
                dots_.push_back(dot);
                x += spacing;
            }
        }

        int status_y = page.dots ? 264 : 250;
        if (page.sub_value) {
            auto *name = ui::label(root_, page.sub_value->c_str(), ui::FONT_BODY, ui::FG_PRIMARY);
            fit_label(name, 320, LV_TEXT_ALIGN_CENTER);
            lv_obj_align(name, LV_ALIGN_TOP_MID, 0, status_y);
            labels_.emplace("sub_value", name);
            status_y += 26;
        }
        if (page.status) {
            auto *st = ui::label(root_, page.status->c_str(), ui::FONT_BODY, ui::FG_MUTED);
            fit_label(st, 328, LV_TEXT_ALIGN_CENTER);
            lv_obj_align(st, LV_ALIGN_TOP_MID, 0, status_y);
            labels_.emplace("status", st);
        }

        if (!page.actions.empty()) {
            const size_t n = page.actions.size();
            for (size_t i = 0; i < n; ++i) {
                const auto &act = page.actions[i];
                const int diameter = act.primary ? 84 : 64;
                int x = 0;
                if (n == 3) {
                    x = i == 0 ? -96 : i == 1 ? 0 : 96;
                } else if (n == 2) {
                    x = i == 0 ? -56 : 56;
                }
                const int y = 368 - diameter / 2;
                const uint32_t bg = act.primary ? accent : ui::SURFACE_1;
                const uint32_t fg = act.primary ? ui::ACCENT_FG : ui::FG_PRIMARY;
                const int border_w = act.primary ? 0 : 1;
                auto *btn = ui::circle_button(root_, diameter, action_display_text(act),
                                              act.primary ? ui::FONT_TITLE : ui::FONT_BODY,
                                              bg, fg, ui::STROKE_SUBTLE, border_w);
                lv_obj_align(btn, LV_ALIGN_TOP_MID, x, y);
                if (auto *lbl = lv_obj_get_child(btn, 0)) {
                    labels_.emplace(act.id, lbl);
                }
                if (act.hold_confirm) {
                    const std::string aid = act.id;
                    const std::string hint = act.hold_hint.empty() ? "长按确认" : act.hold_hint;
                    const uint32_t ring_col = act.primary ? ui::ACCENT_FG : accent;
                    ui::attach_hold_confirm(
                        btn, ring_col, true, 780,
                        [this, owner, layout = page.layout, aid] { post_action(owner, layout, aid); },
                        [this, hint] {
                            {
                                std::lock_guard lock(mutex_);
                                pending_toast_ = RuntimeToast{hint, ui::SEMANTIC_WARN};
                            }
                            if (on_dirty_) {
                                on_dirty_();
                            }
                        });
                } else {
                    bind_action(btn, owner, page.layout, act.id);
                }
            }
        }
        return;
    }

    // --- Template 2: Chord-Adaptive Circular Keypad (Calculator, PIN) ---
    if (!page.keypad.empty()) {
        const bool has_title = !page.title.empty();
        const bool has_preview = page.sub_value.has_value();
        if (has_title) {
            auto *heading = ui::label(root_, page.title.c_str(), ui::FONT_TITLE, ui::FG_PRIMARY);
            fit_label(heading, 246, LV_TEXT_ALIGN_CENTER);
            lv_obj_align(heading, LV_ALIGN_TOP_MID, 0, 38);
        }
        if (page.sub_value) {
            auto *sub = ui::label(root_, page.sub_value->c_str(), ui::FONT_BODY, ui::FG_MUTED);
            fit_label(sub, 304, LV_TEXT_ALIGN_CENTER);
            lv_obj_align(sub, LV_ALIGN_TOP_MID, 0, has_title ? 70 : 46);
            labels_.emplace("sub_value", sub);
        }
        if (page.value) {
            auto *val = ui::label(root_, page.value->c_str(), ui::FONT_DISPLAY, ui::FG_PRIMARY);
            fit_label(val, 346, LV_TEXT_ALIGN_CENTER);
            lv_obj_align(val, LV_ALIGN_TOP_MID, 0, has_title && has_preview ? 94 : 72);
            labels_.emplace("value", val);
        }
        int top = has_title && has_preview ? 150 : 132;
        constexpr int diameter = 54;
        constexpr int step = 62;
        constexpr int row_pitch = 59;
        for (const auto &row : page.keypad) {
            int x = -(static_cast<int>(row.size()) - 1) * step / 2;
            for (const auto &key : row) {
                uint32_t bg = ui::SURFACE_1;
                uint32_t fg = ui::FG_PRIMARY;
                uint32_t border = ui::STROKE_SUBTLE;
                int border_w = 1;
                if (key.key_style == KeyStyle::Accent) {
                    bg = ui::ACCENT_PRIMARY;
                    fg = ui::ACCENT_FG;
                    border_w = 0;
                } else if (key.key_style == KeyStyle::Op) {
                    bg = ui::ACCENT_SOFT;
                    fg = ui::ACCENT_PRIMARY;
                    border = ui::blend_hex(ui::SURFACE_1, ui::ACCENT_PRIMARY, 45);
                } else if (key.key_style == KeyStyle::Muted) {
                    bg = ui::SURFACE_2;
                    fg = ui::FG_PRIMARY;
                }
                auto *btn = ui::circle_button(root_, diameter, action_display_text(key),
                                              ui::FONT_BODY, bg, fg, border, border_w);
                lv_obj_align(btn, LV_ALIGN_TOP_MID, x, top);
                if (auto *lbl = lv_obj_get_child(btn, 0); lbl && !resolve_icon_symbol(key.icon)) {
                    labels_.emplace(key.id, lbl);
                }
                bind_action(btn, owner, page.layout, key.id);
                x += step;
            }
            top += row_pitch;
        }
        return;
    }

    const bool reader = page.tmpl == PageTemplate::Reader;
    auto *heading = ui::label(root_, page.title.c_str(), ui::FONT_TITLE, ui::FG_PRIMARY);
    fit_label(heading, page.can_back ? 188 : 260, LV_TEXT_ALIGN_CENTER);
    lv_obj_align(heading, LV_ALIGN_TOP_MID, page.can_back ? 25 : 0, 44);
    if (page.can_back) {
        auto *back = lv_button_create(root_);
        lv_obj_remove_style_all(back);
        lv_obj_set_size(back, 52, 40);
        lv_obj_align(back, LV_ALIGN_TOP_LEFT, 100, 38);
        lv_obj_set_ext_click_area(back, 12);
        lv_obj_set_style_radius(back, LV_RADIUS_CIRCLE, LV_PART_MAIN);
        lv_obj_set_style_bg_opa(back, LV_OPA_COVER, LV_PART_MAIN);
        lv_obj_set_style_bg_color(back, lv_color_hex(ui::SURFACE_1), LV_PART_MAIN);
        lv_obj_set_style_bg_color(back, lv_color_hex(ui::SURFACE_2), LV_STATE_PRESSED);
        lv_obj_set_style_border_width(back, 1, LV_PART_MAIN);
        lv_obj_set_style_border_color(back, lv_color_hex(ui::STROKE_SUBTLE), LV_PART_MAIN);
        auto *arrow = ui::label(back, LV_SYMBOL_LEFT, ui::FONT_BODY, ui::FG_PRIMARY);
        lv_obj_center(arrow);
        bind_action(back, owner, page.layout, "$back");
    }

    int top = ui::SETTINGS_LIST_TOP;
    if (page.value) {
        auto *label = ui::label(root_, page.value->c_str(), ui::FONT_DISPLAY, ui::FG_PRIMARY);
        fit_label(label, 300, LV_TEXT_ALIGN_CENTER);
        lv_obj_align(label, LV_ALIGN_TOP_MID, 0, top - 6);
        labels_.emplace("value", label);
        top += 54;
    }
    if (page.status) {
        auto *label = ui::label(root_, page.status->c_str(), ui::FONT_BODY, ui::FG_MUTED);
        fit_label(label, reader ? 336 : 280, LV_TEXT_ALIGN_CENTER);
        if (reader) {
            lv_obj_set_height(label, LV_SIZE_CONTENT);
            lv_label_set_long_mode(label, LV_LABEL_LONG_WRAP);
            lv_obj_update_layout(label);
        }
        lv_obj_align(label, LV_ALIGN_TOP_MID, 0, top - 4);
        labels_.emplace("status", label);
        top += reader ? lv_obj_get_height(label) + 8 : 30;
    }
    if (!page.buttons.empty()) {
        const bool pair = page.buttons.size() == 2;
        const int width = pair ? 144 : 276;
        for (size_t i = 0; i < page.buttons.size(); ++i) {
            const auto &button = page.buttons[i];
            auto *object = ui::button(root_, button.title.c_str(), button.primary ? ui::ACCENT_PRIMARY : ui::SURFACE_1);
            ui::place(object, width, 54, pair ? (i == 0 ? -77 : 77) : 0, top);
            auto *label = lv_obj_get_child(object, 0);
            fit_label(label, width - 16, LV_TEXT_ALIGN_CENTER);
            labels_.emplace(button.id, label);
            bind_action(object, owner, page.layout, button.id);
        }
        top += 66;
    }
    if (!page.rows.empty()) {
        const int list_top = std::min(top, ui::SETTINGS_LIST_BOTTOM - 80);
        auto *list = ui::card_list(root_, list_top);
        for (const auto &row : page.rows) {
            const char *sym = row.icon.empty() ? nullptr : resolve_icon_symbol(row.icon);
            const bool compact = !row.subtitle && !sym;
            int value_width = 0;
            if (!row.value.empty()) {
                lv_point_t size{};
                lv_text_get_size(&size, row.value.c_str(), ui::ui_font(ui::FONT_BODY), 0, 0,
                                 LV_COORD_MAX, LV_TEXT_FLAG_NONE);
                value_width = std::clamp<int32_t>(size.x + 4, 104, 144);
            }
            const int right_w = value_width > 0 ? value_width : row.selected ? 24 : 0;
            auto card = ui::card(list, row.title.c_str(), {
                .subtitle = row.subtitle ? row.subtitle->c_str() : nullptr,
                .icon_symbol = sym,
                .right_width = right_w,
                .compact = compact,
                .wrap_text = reader,
            });
            labels_.emplace(row.id, card.title);
            rows_.emplace(row.id, Row{card.root, card.subtitle});
            lv_obj_set_state(card.root, LV_STATE_CHECKED, row.selected);
            if (card.right) {
                if (!row.value.empty()) {
                    auto *value = ui::label(card.right, row.value.c_str(), ui::FONT_BODY, ui::FG_MUTED);
                    fit_label(value, value_width, LV_TEXT_ALIGN_RIGHT);
                    lv_obj_align(value, LV_ALIGN_RIGHT_MID, 0, 0);
                } else if (row.selected) {
                    auto *check = ui::label(card.right, LV_SYMBOL_OK, ui::FONT_BODY, ui::ACCENT_PRIMARY);
                    lv_obj_align(check, LV_ALIGN_RIGHT_MID, 0, 0);
                }
            }
            if (row.interactive) {
                bind_action(card.root, owner, page.layout, row.id);
            } else {
                lv_obj_remove_flag(card.root, LV_OBJ_FLAG_CLICKABLE);
            }
        }
        lv_obj_update_layout(list);
        ui::update_list_scrollbar(list);
    }
}

void RuntimeUi::sync_page(const RuntimePage &page)
{
    sync_custom_page(page);
    const uint32_t accent = page.ring ? page.ring->color : ui::ACCENT_PRIMARY;
    if (ring_arc_ && page.ring) {
        lv_arc_set_value(ring_arc_, page.ring->percent);
        lv_obj_set_style_arc_color(ring_arc_, lv_color_hex(accent), LV_PART_INDICATOR);
    }
    if (page.dots && dots_.size() == static_cast<size_t>(page.dots->total)) {
        for (size_t i = 0; i < dots_.size(); ++i) {
            const uint32_t col = static_cast<int>(i) < page.dots->filled ? accent : ui::SURFACE_2;
            lv_obj_set_style_bg_color(dots_[i], lv_color_hex(col), LV_PART_MAIN);
        }
    }
    for (const auto &seg : page.segments) {
        if (auto it = segments_.find(seg.id); it != segments_.end()) {
            lv_obj_set_style_bg_color(it->second, lv_color_hex(seg.active ? accent : ui::SURFACE_1), LV_PART_MAIN);
            lv_obj_set_style_border_width(it->second, seg.active ? 0 : 1, LV_PART_MAIN);
            if (auto lbl = labels_.find(seg.id); lbl != labels_.end()) {
                lv_obj_set_style_text_color(lbl->second, lv_color_hex(seg.active ? ui::ACCENT_FG : ui::FG_MUTED), LV_PART_MAIN);
            }
        }
    }
    for (const auto &act : page.actions) {
        if (auto it = labels_.find(act.id); it != labels_.end()) {
            const char *txt = action_display_text(act);
            if (std::string_view(txt) != lv_label_get_text(it->second)) {
                lv_label_set_text(it->second, txt);
            }
        }
    }
    for (const auto &row : page.rows) {
        if (auto it = rows_.find(row.id); it != rows_.end()) {
            const auto &card = it->second;
            lv_obj_set_state(card.root, LV_STATE_CHECKED, row.selected);
            if (row.subtitle && *row.subtitle != lv_label_get_text(card.subtitle)) {
                ui::set_card_subtitle(card.subtitle, *row.subtitle);
            }
        }
    }
    for (const auto &[id, label] : labels_) {
        // Action buttons with icons are updated above; update regular text labels here.
        if (std::ranges::any_of(page.actions, [&](const Widget &w) { return w.id == id && !w.icon.empty(); })) {
            continue;
        }
        if (const auto *text = page.text_for(id); text && *text != lv_label_get_text(label)) {
            ui::invalidate_card_cache(label);
            lv_label_set_text(label, text->c_str());
        }
    }
}

void RuntimeUi::clear_rendered_page()
{
    if (!root_) return;
    ui::suppress_taps_for(300);
    gallery_.reset();
    badge_.reset();
    lv_obj_del(root_);
    root_ = nullptr;
    ring_arc_ = nullptr;
    custom_view_ = nullptr;
    level_bubble_ = nullptr;
    avatar_face_.reset();
    last_blink_seq_ = 0;
    dots_.clear();
    segments_.clear();
    rows_.clear();
    labels_.clear();
    rendered_.reset();
}

bool RuntimeUi::release_for_app_start()
{
    clear_rendered_page();
    // Page destruction cancels media work. The workers release their buffers on exit.
    return !BadgePlayer::decoder_work_pending() && !PhotoGallery::load_work_pending();
}

bool RuntimeUi::render(AppId owner, lv_obj_t *anchor, bool visible)
{
    std::shared_ptr<const RuntimePage> page;
    {
        std::lock_guard lock(mutex_);
        if (auto app = pages_.find(owner); app != pages_.end()) {
            page = app->second.page;
        }
    }
    int weather_page = 0;
    if (rendered_ && (!page || rendered_->layout != page->layout)) {
        if (rendered_->weather && page && page->weather && rendered_->weather->city == page->weather->city) {
            weather_page = ui::app_pager_page();
        }
        clear_rendered_page();
    }
    if (!page) {
        return false;
    }
    if (!root_) {
        create_page(*page, owner, anchor, weather_page);
    } else if (page != rendered_) {
        sync_page(*page);
    }
    if (gallery_ && visible) gallery_->poll();
    if (visible) {
        lv_obj_remove_flag(root_, LV_OBJ_FLAG_HIDDEN);
    } else {
        lv_obj_add_flag(root_, LV_OBJ_FLAG_HIDDEN);
    }
    if (badge_) badge_->set_visible(visible);
    rendered_ = std::move(page);
    return visible;
}

void RuntimeUi::discard(AppId owner)
{
    std::lock_guard lock(mutex_);
    pages_.erase(owner);
}

} // namespace watch
