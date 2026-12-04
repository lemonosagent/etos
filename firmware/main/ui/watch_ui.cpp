#include "watch_ui.hpp"
#include "launcher_icons.hpp"
#include "watch_font_store.hpp"
#include "lvgl_private.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdlib>
#include <string>

LV_FONT_DECLARE(watch_hero_80)
LV_FONT_DECLARE(watch_split_112)

namespace watch::ui {
namespace {

// 17 precomputed screen points along right rim arc (center 233,233, r=221, -24..+24 deg, step 3 deg).
// Bounding box x=[431..460], y=[137..329] has ZERO overlap with 336px card_list (x=[65..401]).
struct RimPoint {
    int16_t x;
    int16_t y;
};
constexpr std::array<RimPoint, 17> RIM_ARC_POINTS{{
    {435, 143}, {439, 154}, {443, 165}, {446, 176},
    {449, 187}, {451, 198}, {453, 210}, {454, 221},
    {454, 233}, {454, 245}, {453, 256}, {451, 268},
    {449, 279}, {446, 290}, {443, 301}, {439, 312},
    {435, 323},
}};

struct CurvedScrollbar {
    lv_obj_t *canvas = nullptr;
    int thumb_start = 0;
    int thumb_end = 0;
    bool list_alive = true;
    bool canvas_alive = true;
};

lv_event_code_t scrollbar_sync_event()
{
    static const auto code = static_cast<lv_event_code_t>(lv_event_register_id());
    return code;
}

void draw_curved_scrollbar(lv_event_t *event)
{
    auto *bar = static_cast<const CurvedScrollbar *>(lv_event_get_user_data(event));
    if (!bar || !bar->list_alive || bar->thumb_end <= bar->thumb_start) {
        return;
    }
    auto *layer = lv_event_get_layer(event);
    lv_draw_line_dsc_t dsc;
    lv_draw_line_dsc_init(&dsc);
    dsc.width = 4;
    dsc.round_start = 1;
    dsc.round_end = 1;
    dsc.opa = LV_OPA_COVER;

    // Track (8 chord segments -> ultra-fast, smooth curve)
    dsc.color = lv_color_hex(SURFACE_2);
    for (size_t i = 0; i + 2 < RIM_ARC_POINTS.size(); i += 2) {
        dsc.p1.x = RIM_ARC_POINTS[i].x;
        dsc.p1.y = RIM_ARC_POINTS[i].y;
        dsc.p2.x = RIM_ARC_POINTS[i + 2].x;
        dsc.p2.y = RIM_ARC_POINTS[i + 2].y;
        lv_draw_line(layer, &dsc);
    }

    // Thumb
    dsc.color = lv_color_hex(FG_MUTED);
    const int s = std::clamp(bar->thumb_start, 0, static_cast<int>(RIM_ARC_POINTS.size()) - 2);
    const int e = std::clamp(bar->thumb_end, s + 1, static_cast<int>(RIM_ARC_POINTS.size()) - 1);
    for (int i = s; i < e; ++i) {
        dsc.p1.x = RIM_ARC_POINTS[i].x;
        dsc.p1.y = RIM_ARC_POINTS[i].y;
        dsc.p2.x = RIM_ARC_POINTS[i + 1].x;
        dsc.p2.y = RIM_ARC_POINTS[i + 1].y;
        lv_draw_line(layer, &dsc);
    }
}

void sync_curved_scrollbar(lv_obj_t *list, CurvedScrollbar *bar)
{
    if (!bar || !bar->list_alive || !bar->canvas_alive || !bar->canvas) {
        return;
    }
    if (lv_obj_has_flag(list, LV_OBJ_FLAG_HIDDEN)) {
        lv_obj_add_flag(bar->canvas, LV_OBJ_FLAG_HIDDEN);
        return;
    }
    const int top = std::max<int>(0, lv_obj_get_scroll_y(list));
    const int bottom = std::max<int>(0, lv_obj_get_scroll_bottom(list));
    const int max_scroll = top + bottom;
    if (max_scroll <= 4) {
        lv_obj_add_flag(bar->canvas, LV_OBJ_FLAG_HIDDEN);
        return;
    }
    const bool was_hidden = lv_obj_has_flag(bar->canvas, LV_OBJ_FLAG_HIDDEN);
    if (was_hidden) {
        lv_obj_remove_flag(bar->canvas, LV_OBJ_FLAG_HIDDEN);
    }

    constexpr int total_segs = static_cast<int>(RIM_ARC_POINTS.size()) - 1; // 16
    const int view_h = std::max<int>(1, lv_obj_get_height(list));
    const int total_h = view_h + max_scroll;
    const int thumb_segs = std::clamp((total_segs * view_h + total_h / 2) / total_h, 3, total_segs - 2);
    const int travel = total_segs - thumb_segs;
    const int start_idx = std::clamp((top * travel + max_scroll / 2) / max_scroll, 0, travel);
    const int end_idx = start_idx + thumb_segs;
    if (was_hidden || start_idx != bar->thumb_start || end_idx != bar->thumb_end) {
        bar->thumb_start = start_idx;
        bar->thumb_end = end_idx;
        lv_obj_invalidate(bar->canvas);
    }
}

void attach_circle_hittest(lv_obj_t *object)
{
    lv_obj_add_flag(object, LV_OBJ_FLAG_ADV_HITTEST);
    lv_obj_add_event_cb(object, [](lv_event_t *event) {
        auto *hit = lv_event_get_hit_test_info(event);
        lv_area_t bounds{};
        lv_obj_get_coords(lv_event_get_target_obj(event), &bounds);
        const int width = bounds.x2 - bounds.x1;
        const int dx = 2 * hit->point->x - bounds.x1 - bounds.x2;
        const int dy = 2 * hit->point->y - bounds.y1 - bounds.y2;
        hit->res = dx * dx + dy * dy <= width * width;
    }, LV_EVENT_HIT_TEST, nullptr);
}

} // namespace

const lv_font_t *ui_font(const lv_font_t *font)
{
    static const lv_font_t regular = [] {
        auto f = lv_font_montserrat_20;
        f.fallback = watch::fonts::zh_20();
        return f;
    }();
    static const lv_font_t heading = [] {
        auto f = lv_font_montserrat_28;
        f.fallback = watch::fonts::zh_28();
        return f;
    }();
    static const lv_font_t large = [] {
        auto f = lv_font_montserrat_48;
        f.fallback = watch::fonts::zh_28();
        return f;
    }();
    if (font == &lv_font_montserrat_20) {
        return &regular;
    }
    if (font == &lv_font_montserrat_28) {
        return &heading;
    }
    if (font == &lv_font_montserrat_48) {
        return &large;
    }
    return font;
}

const lv_font_t *hero_font()
{
    return &watch_hero_80;
}

const lv_font_t *split_clock_font()
{
    return &watch_split_112;
}

lv_obj_t *label(lv_obj_t *parent, const char *text, const lv_font_t *font, uint32_t color)
{
    auto *object = lv_label_create(parent);
    lv_label_set_text(object, text);
    lv_obj_set_style_text_font(object, ui_font(font), LV_PART_MAIN);
    lv_obj_set_style_text_color(object, lv_color_hex(color), LV_PART_MAIN);
    return object;
}

lv_obj_t *button(lv_obj_t *parent, const char *title, uint32_t color)
{
    auto *object = lv_button_create(parent);
    lv_obj_remove_style_all(object);
    lv_obj_set_style_bg_opa(object, LV_OPA_COVER, LV_PART_MAIN);
    lv_obj_set_style_bg_color(object, lv_color_hex(color), LV_PART_MAIN);
    const uint32_t pressed = color == ACCENT_PRIMARY ? blend_hex(ACCENT_PRIMARY, 0x000000, 18) :
                             color == SEMANTIC_DANGER ? blend_hex(SEMANTIC_DANGER, 0x000000, 18) : SURFACE_2;
    lv_obj_set_style_bg_color(object, lv_color_hex(pressed), LV_STATE_PRESSED);
    lv_obj_set_style_radius(object, LV_RADIUS_CIRCLE, LV_PART_MAIN);
    if (color == SURFACE_1 || color == SURFACE_2) {
        lv_obj_set_style_border_width(object, 1, LV_PART_MAIN);
        lv_obj_set_style_border_color(object, lv_color_hex(STROKE_SUBTLE), LV_PART_MAIN);
    }
    const bool dark_text = color == ACCENT_PRIMARY || color == SEMANTIC_DANGER;
    auto *text = label(object, title, FONT_BODY, dark_text ? ACCENT_FG : FG_PRIMARY);
    lv_obj_center(text);
    return object;
}

lv_obj_t *circle_button(lv_obj_t *parent, int diameter, const char *glyph, const lv_font_t *glyph_font,
                        uint32_t bg_color, uint32_t fg_color, uint32_t border_color, int border_width)
{
    auto *object = lv_button_create(parent);
    lv_obj_remove_style_all(object);
    lv_obj_set_size(object, diameter, diameter);
    lv_obj_set_style_radius(object, LV_RADIUS_CIRCLE, LV_PART_MAIN);
    lv_obj_set_style_bg_opa(object, LV_OPA_COVER, LV_PART_MAIN);
    lv_obj_set_style_bg_color(object, lv_color_hex(bg_color), LV_PART_MAIN);
    const uint32_t pressed = bg_color == ACCENT_PRIMARY ? blend_hex(ACCENT_PRIMARY, 0x000000, 18) :
                             bg_color == SEMANTIC_DANGER ? blend_hex(SEMANTIC_DANGER, 0x000000, 18) : SURFACE_2;
    lv_obj_set_style_bg_color(object, lv_color_hex(pressed), LV_STATE_PRESSED);
    if (border_width > 0) {
        lv_obj_set_style_border_width(object, border_width, LV_PART_MAIN);
        lv_obj_set_style_border_color(object, lv_color_hex(border_color), LV_PART_MAIN);
    }
    if (glyph && glyph[0] != '\0') {
        auto *icon = label(object, glyph, glyph_font ? glyph_font : &lv_font_montserrat_28, fg_color);
        lv_obj_center(icon);
    }
    attach_circle_hittest(object);
    return object;
}

lv_obj_t *icon_badge(lv_obj_t *parent, int diameter, const char *glyph, const lv_font_t *glyph_font,
                     uint32_t accent_color, uint32_t base_surface)
{
    auto *badge = rounded_strip(parent, blend_hex(base_surface, accent_color, 16));
    lv_obj_set_size(badge, diameter, diameter);
    if (glyph && glyph[0] != '\0') {
        auto *icon = label(badge, glyph, glyph_font ? glyph_font : &lv_font_montserrat_20, accent_color);
        lv_obj_center(icon);
    }
    return badge;
}

lv_obj_t *pane(lv_obj_t *parent)
{
    auto *object = lv_obj_create(parent);
    lv_obj_remove_style_all(object);
    lv_obj_remove_flag(object, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_set_size(object, LV_PCT(100), LV_PCT(100));
    return object;
}

void place(lv_obj_t *object, int width, int height, int x, int y)
{
    lv_obj_set_size(object, width, height);
    lv_obj_align(object, LV_ALIGN_TOP_MID, x, y);
}

lv_obj_t *rounded_strip(lv_obj_t *parent, uint32_t color)
{
    auto *strip = pane(parent);
    lv_obj_remove_flag(strip, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_set_style_bg_color(strip, lv_color_hex(color), LV_PART_MAIN);
    lv_obj_set_style_bg_opa(strip, LV_OPA_COVER, LV_PART_MAIN);
    lv_obj_set_style_radius(strip, LV_RADIUS_CIRCLE, LV_PART_MAIN);
    return strip;
}

Page page(lv_obj_t *parent, const char *title, bool show_back, lv_event_cb_t on_back)
{
    auto *root = pane(parent);
    lv_obj_remove_flag(root, LV_OBJ_FLAG_GESTURE_BUBBLE);
    auto *heading = label(root, title, FONT_TITLE, FG_PRIMARY);
    lv_obj_align(heading, LV_ALIGN_TOP_MID, 0, 44);
    if (show_back) {
        lv_obj_set_size(heading, 188, lv_font_get_line_height(ui_font(FONT_TITLE)));
        lv_obj_align(heading, LV_ALIGN_TOP_MID, 25, 44);
        lv_obj_set_style_text_align(heading, LV_TEXT_ALIGN_CENTER, LV_PART_MAIN);
        lv_label_set_long_mode(heading, LV_LABEL_LONG_DOT);

        // Strictly inside Safe Circle R=209: visual pill 52x40 at (100, 38), hit area expanded to 76x64
        auto *back = lv_button_create(root);
        lv_obj_remove_style_all(back);
        lv_obj_set_size(back, 52, 40);
        lv_obj_align(back, LV_ALIGN_TOP_LEFT, 100, 38);
        lv_obj_set_ext_click_area(back, 12);
        lv_obj_set_style_radius(back, LV_RADIUS_CIRCLE, LV_PART_MAIN);
        lv_obj_set_style_bg_opa(back, LV_OPA_COVER, LV_PART_MAIN);
        lv_obj_set_style_bg_color(back, lv_color_hex(SURFACE_1), LV_PART_MAIN);
        lv_obj_set_style_bg_color(back, lv_color_hex(SURFACE_2), LV_STATE_PRESSED);
        lv_obj_set_style_border_width(back, 1, LV_PART_MAIN);
        lv_obj_set_style_border_color(back, lv_color_hex(STROKE_SUBTLE), LV_PART_MAIN);
        auto *arrow = label(back, LV_SYMBOL_LEFT, &lv_font_montserrat_20, FG_PRIMARY);
        lv_obj_center(arrow);
        lv_obj_add_event_cb(back, on_back, LV_EVENT_SHORT_CLICKED, nullptr);
    }
    return {root, heading};
}

bool is_edge_back_swipe(int start_x, int start_y, int dx, int dy)
{
    const int cy = start_y - SCREEN_SIZE / 2;
    const int r = SCREEN_SIZE / 2;
    const int span = std::max(0, r * r - cy * cy);
    const int left_rim = r - static_cast<int>(std::sqrt(static_cast<float>(span)));
    return start_x < left_rim + BACK_EDGE_WIDTH + 6 && dx >= 40 && dx > std::abs(dy);
}

lv_obj_t *card_list(lv_obj_t *page, int top)
{
    auto *list = pane(page);
    place(list, SETTINGS_CARD_WIDTH, SETTINGS_LIST_BOTTOM - top, 0, top);
    lv_obj_add_flag(list, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_add_flag(list, CARD_LIST_FLAG);
    lv_obj_remove_flag(list, LV_OBJ_FLAG_SCROLL_ELASTIC);
    lv_obj_remove_flag(list, LV_OBJ_FLAG_SCROLL_MOMENTUM);
    lv_obj_remove_flag(list, LV_OBJ_FLAG_SCROLL_CHAIN_VER);
    lv_obj_set_scroll_dir(list, LV_DIR_VER);
    lv_obj_set_flex_flow(list, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_style_pad_top(list, 8, LV_PART_MAIN);
    lv_obj_set_style_pad_bottom(list, 64, LV_PART_MAIN);
    lv_obj_set_style_pad_row(list, SETTINGS_CARD_GAP, LV_PART_MAIN);
    lv_obj_set_style_bg_color(list, lv_color_hex(BG_CANVAS), LV_PART_MAIN);
    lv_obj_set_style_bg_opa(list, LV_OPA_COVER, LV_PART_MAIN);
    lv_obj_set_scrollbar_mode(list, LV_SCROLLBAR_MODE_OFF);
    attach_list_input(list);
    register_list_cache(list);

    // Zero-overlap right-rim curved scrollbar widget (x=431..460, y=137..329; never intersects card_list)
    auto *bar = new CurvedScrollbar{};
    bar->canvas = pane(page);
    lv_obj_remove_flag(bar->canvas, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_set_pos(bar->canvas, 431, 137);
    lv_obj_set_size(bar->canvas, 29, 192);
    lv_obj_add_flag(bar->canvas, LV_OBJ_FLAG_HIDDEN);
    lv_obj_add_event_cb(bar->canvas, draw_curved_scrollbar, LV_EVENT_DRAW_MAIN, bar);
    // Bind canvas and list lifetimes symmetrically so neither side can touch a freed object.
    lv_obj_add_event_cb(bar->canvas, [](lv_event_t *event) {
        auto *bar = static_cast<CurvedScrollbar *>(lv_event_get_user_data(event));
        bar->canvas = nullptr;
        bar->canvas_alive = false;
        if (!bar->list_alive) {
            delete bar;
        }
    }, LV_EVENT_DELETE, bar);

    auto sync_cb = [](lv_event_t *event) {
        sync_curved_scrollbar(lv_event_get_current_target_obj(event),
                              static_cast<CurvedScrollbar *>(lv_event_get_user_data(event)));
    };
    lv_obj_add_event_cb(list, sync_cb, LV_EVENT_SCROLL, bar);
    lv_obj_add_event_cb(list, sync_cb, LV_EVENT_LAYOUT_CHANGED, bar);
    lv_obj_add_event_cb(list, sync_cb, scrollbar_sync_event(), bar);
    lv_obj_add_event_cb(list, [](lv_event_t *event) {
        auto *bar = static_cast<CurvedScrollbar *>(lv_event_get_user_data(event));
        bar->list_alive = false;
        if (bar->canvas && bar->canvas_alive) {
            auto *canvas = bar->canvas;
            lv_obj_delete_async(canvas);
        } else {
            delete bar;
        }
    }, LV_EVENT_DELETE, bar);

    return list;
}

void update_list_scrollbar(lv_obj_t *list)
{
    if (list) {
        lv_obj_send_event(list, scrollbar_sync_event(), nullptr);
    }
}

void set_card_subtitle(lv_obj_t *subtitle, std::string_view text)
{
    lv_obj_set_flag(subtitle, LV_OBJ_FLAG_HIDDEN, text.empty());
    if (text != lv_label_get_text(subtitle)) {
        invalidate_card_cache(subtitle);
        const std::string content(text);
        lv_label_set_text(subtitle, content.c_str());
    }
}

void set_card_subtitle(lv_obj_t *subtitle, const char *text)
{
    set_card_subtitle(subtitle, std::string_view(text));
}

Card card(lv_obj_t *list, const char *title, CardLayout layout)
{
    constexpr int right_inset = 20;
    constexpr int column_gap = 8;
    const int height = layout.compact ? OPTION_CARD_HEIGHT : SETTINGS_CARD_HEIGHT;
    const int left_inset = layout.icon_symbol ? 72 : layout.left_inset;

    auto *row = lv_button_create(list);
    lv_obj_remove_style_all(row);
    lv_obj_set_size(row, LV_PCT(100), layout.wrap_text ? LV_SIZE_CONTENT : height);
    if (layout.wrap_text) {
        lv_obj_set_style_min_height(row, height, LV_PART_MAIN);
        lv_obj_set_style_pad_ver(row, 10, LV_PART_MAIN);
    }
    lv_obj_set_style_radius(row, RADIUS_CARD, LV_PART_MAIN);
    lv_obj_set_style_bg_opa(row, LV_OPA_COVER, LV_PART_MAIN);
    lv_obj_set_style_bg_color(row, lv_color_hex(SURFACE_1), LV_PART_MAIN);
    lv_obj_set_style_border_width(row, 1, LV_PART_MAIN);
    lv_obj_set_style_border_color(row, lv_color_hex(STROKE_SUBTLE), LV_PART_MAIN);
    // Tap flash state (USER_1) & active radio checked state (CHECKED)
    lv_obj_set_style_bg_color(row, lv_color_hex(SURFACE_2), LV_STATE_USER_1);
    lv_obj_set_style_bg_color(row, lv_color_hex(ACCENT_SOFT), LV_STATE_CHECKED);
    lv_obj_set_style_border_color(row, lv_color_hex(blend_hex(SURFACE_1, ACCENT_PRIMARY, 65)), LV_STATE_CHECKED);

    lv_obj_t *badge = nullptr;
    if (layout.icon_symbol) {
        badge = icon_badge(row, 40, layout.icon_symbol, &lv_font_montserrat_20, layout.icon_color, SURFACE_1);
        lv_obj_align(badge, LV_ALIGN_LEFT_MID, 18, 0);
    }

    auto *text = pane(row);
    lv_obj_remove_flag(text, LV_OBJ_FLAG_CLICKABLE);
    const int right_space = layout.right_width > 0 ? layout.right_width + column_gap : 0;
    lv_obj_set_size(text, SETTINGS_CARD_WIDTH - left_inset - right_inset - right_space, LV_SIZE_CONTENT);
    lv_obj_align(text, layout.wrap_text ? LV_ALIGN_TOP_LEFT : LV_ALIGN_LEFT_MID, left_inset, 0);
    lv_obj_set_flex_flow(text, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_style_pad_row(text, 4, LV_PART_MAIN);

    const auto *title_font = ui_font(layout.title_font ? layout.title_font : FONT_BODY);
    auto *title_label = label(text, title, title_font, FG_PRIMARY);
    lv_obj_set_size(title_label, LV_PCT(100), layout.wrap_text ? LV_SIZE_CONTENT : lv_font_get_line_height(title_font));
    lv_label_set_long_mode(title_label, layout.wrap_text ? LV_LABEL_LONG_WRAP : LV_LABEL_LONG_DOT);
    lv_obj_t *subtitle = nullptr;
    if (layout.subtitle) {
        const auto *subtitle_font = layout.subtitle_font ? ui_font(layout.subtitle_font) :
            ui_font(FONT_BODY);
        subtitle = label(text, "", subtitle_font, FG_MUTED);
        lv_obj_set_size(subtitle, LV_PCT(100), layout.wrap_text ? LV_SIZE_CONTENT : lv_font_get_line_height(subtitle_font));
        lv_label_set_long_mode(subtitle, layout.wrap_text ? LV_LABEL_LONG_WRAP : LV_LABEL_LONG_DOT);
        set_card_subtitle(subtitle, layout.subtitle);
    }

    lv_obj_t *right = nullptr;
    if (layout.right_width > 0) {
        right = pane(row);
        lv_obj_remove_flag(right, LV_OBJ_FLAG_CLICKABLE);
        lv_obj_set_size(right, layout.right_width, height);
        lv_obj_align(right, LV_ALIGN_RIGHT_MID, -right_inset, 0);
    }
    lv_obj_add_event_cb(row, [](lv_event_t *event) {
        lv_anim_t feedback;
        lv_anim_init(&feedback);
        lv_anim_set_var(&feedback, lv_event_get_current_target_obj(event));
        lv_anim_set_values(&feedback, 1, 0);
        lv_anim_set_duration(&feedback, 90);
        lv_anim_set_path_cb(&feedback, lv_anim_path_step);
        lv_anim_set_exec_cb(&feedback, [](void *object, int32_t highlighted) {
            lv_obj_set_state(static_cast<lv_obj_t *>(object), LV_STATE_USER_1, highlighted != 0);
        });
        lv_anim_start(&feedback);
    }, LV_EVENT_SHORT_CLICKED, nullptr);
    // Cached snapshots hide their children. A content-sized row needs them for layout.
    if (!layout.wrap_text && lv_obj_has_flag(list, CARD_LIST_FLAG)) {
        register_card_cache(row);
    }
    return {row, title_label, subtitle, right, badge};
}

lv_obj_t *grid(lv_obj_t *parent, lv_event_cb_t page_changed)
{
    auto *list = pane(parent);
    lv_obj_set_height(list, 396);
    lv_obj_add_flag(list, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_add_flag(list, HORIZ_PAGER_FLAG);
    lv_obj_remove_flag(list, LV_OBJ_FLAG_SCROLL_ELASTIC);
    lv_obj_remove_flag(list, LV_OBJ_FLAG_SCROLL_MOMENTUM);
    lv_obj_remove_flag(list, LV_OBJ_FLAG_SCROLL_ONE);
    lv_obj_remove_flag(list, LV_OBJ_FLAG_SCROLL_CHAIN_HOR);
    lv_obj_set_scroll_dir(list, LV_DIR_HOR);
    lv_obj_set_scroll_snap_x(list, LV_SCROLL_SNAP_NONE);
    lv_obj_set_scrollbar_mode(list, LV_SCROLLBAR_MODE_OFF);
    attach_pager_input(list);
    register_list_cache(list);
    if (page_changed) {
        lv_obj_add_event_cb(list, page_changed, LV_EVENT_SCROLL_END, nullptr);
    }
    return list;
}

lv_obj_t *grid_page(lv_obj_t *list, unsigned index)
{
    auto *page = pane(list);
    lv_obj_set_x(page, LV_PCT(static_cast<int>(index) * 100));
    return page;
}

lv_obj_t *app_icon_badge(lv_obj_t *parent, const char *glyph, uint32_t color,
                         const LauncherArtwork *artwork, const char *image_path)
{
    auto *icon = rounded_strip(parent, SURFACE_1);
    lv_obj_set_size(icon, APP_ICON_SIZE, APP_ICON_SIZE);
    lv_obj_set_style_radius(icon, RADIUS_TILE, LV_PART_MAIN);
    lv_obj_set_style_border_width(icon, 1, LV_PART_MAIN);
    lv_obj_set_style_border_color(icon, lv_color_hex(STROKE_SUBTLE), LV_PART_MAIN);
    lv_obj_set_style_bg_color(icon, lv_color_hex(SURFACE_2), LV_STATE_PRESSED);

    // All launcher marks share the same 64px background.
    auto *halo = rounded_strip(icon, blend_hex(SURFACE_1, color, 15));
    lv_obj_set_size(halo, 64, 64);
    lv_obj_center(halo);

    if (image_path && image_path[0] && mount_launcher_image(icon, image_path)) {
        // The package image is centered over the shared halo.
    } else if (artwork || (glyph && std::string_view(glyph) == "$weather")) {
        auto *mark = pane(icon);
        lv_obj_remove_flag(mark, LV_OBJ_FLAG_CLICKABLE);
        lv_obj_set_size(mark, 64, 64);
        lv_obj_center(mark);
        lv_obj_add_event_cb(mark, [](lv_event_t *event) {
            lv_area_t bounds{};
            lv_obj_get_coords(lv_event_get_target_obj(event), &bounds);
            const auto *art = static_cast<const LauncherArtwork *>(lv_event_get_user_data(event));
            auto *layer = lv_event_get_layer(event);
            if (art) {
                draw_launcher_icon(layer, bounds, *art);
            } else {
                draw_weather_icon(layer, (bounds.x1 + bounds.x2) * 0.5f, (bounds.y1 + bounds.y2) * 0.5f,
                                  58.0f, "101");
            }
        }, LV_EVENT_DRAW_MAIN, const_cast<LauncherArtwork *>(artwork));
    } else if (glyph) {
        lv_obj_center(label(icon, glyph, &lv_font_montserrat_48, color));
    } else {
        auto *dial = pane(icon);
        lv_obj_remove_flag(dial, LV_OBJ_FLAG_CLICKABLE);
        lv_obj_set_size(dial, 44, 44);
        lv_obj_center(dial);
        lv_obj_set_style_radius(dial, LV_RADIUS_CIRCLE, LV_PART_MAIN);
        lv_obj_set_style_border_width(dial, 4, LV_PART_MAIN);
        lv_obj_set_style_border_color(dial, lv_color_hex(color), LV_PART_MAIN);
        auto *hour = rounded_strip(dial, color);
        lv_obj_set_size(hour, 4, 14);
        lv_obj_align(hour, LV_ALIGN_CENTER, 0, -5);
        auto *minute = rounded_strip(dial, color);
        lv_obj_set_size(minute, 11, 4);
        lv_obj_align(minute, LV_ALIGN_CENTER, 4, 0);
    }
    return icon;
}

lv_obj_t *grid_tile(lv_obj_t *parent, unsigned index, const char *name, const char *glyph, uint32_t color,
                    const LauncherArtwork *artwork, const char *image_path)
{
    // Centers at (155, 148), (311, 148), (155, 294), (311, 294) — strictly inside Safe Circle R=209
    auto *tile = pane(parent);
    place(tile, 144, 134, index % 2 ? 78 : -78, index / 2 ? 244 : 98);
    lv_obj_set_style_radius(tile, 26, LV_PART_MAIN);
    lv_obj_set_style_bg_color(tile, lv_color_hex(SURFACE_2), LV_STATE_PRESSED);
    lv_obj_set_style_bg_opa(tile, LV_OPA_40, LV_STATE_PRESSED);

    auto *icon = app_icon_badge(tile, glyph, color, artwork, image_path);
    lv_obj_align(icon, LV_ALIGN_TOP_MID, 0, 0);

    auto *caption = label(tile, name, FONT_BODY, FG_PRIMARY);
    lv_obj_set_width(caption, 144);
    lv_label_set_long_mode(caption, LV_LABEL_LONG_DOT);
    lv_obj_set_style_text_align(caption, LV_TEXT_ALIGN_CENTER, LV_PART_MAIN);
    lv_obj_align(caption, LV_ALIGN_TOP_MID, 0, APP_ICON_SIZE + 8);
    register_card_cache(tile);
    return tile;
}

Toast::~Toast()
{
    if (root_) {
        lv_obj_remove_event_cb_with_user_data(root_, nullptr, this);
        root_ = dot_ = text_ = nullptr;
    }
    if (timer_) {
        lv_timer_delete(timer_);
        timer_ = nullptr;
    }
}

void Toast::create(lv_obj_t *parent)
{
    if (root_) {
        return;
    }
    root_ = pane(parent);
    lv_obj_add_event_cb(root_, [](lv_event_t *event) {
        auto *toast = static_cast<Toast *>(lv_event_get_user_data(event));
        if (toast->timer_) {
            lv_timer_delete(toast->timer_);
            toast->timer_ = nullptr;
        }
        toast->root_ = toast->dot_ = toast->text_ = nullptr;
    }, LV_EVENT_DELETE, this);
    lv_obj_remove_flag(root_, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_set_size(root_, LV_SIZE_CONTENT, 44);
    lv_obj_set_style_min_width(root_, 132, LV_PART_MAIN);
    lv_obj_set_style_max_width(root_, 284, LV_PART_MAIN);
    lv_obj_align(root_, LV_ALIGN_TOP_MID, 0, 40);
    lv_obj_set_style_radius(root_, LV_RADIUS_CIRCLE, LV_PART_MAIN);
    lv_obj_set_style_bg_opa(root_, LV_OPA_COVER, LV_PART_MAIN);
    lv_obj_set_style_bg_color(root_, lv_color_hex(SURFACE_2), LV_PART_MAIN);
    lv_obj_set_style_border_width(root_, 1, LV_PART_MAIN);
    lv_obj_set_style_border_color(root_, lv_color_hex(blend_hex(SURFACE_2, ACCENT_PRIMARY, 55)), LV_PART_MAIN);
    lv_obj_set_style_pad_hor(root_, 18, LV_PART_MAIN);
    lv_obj_set_style_pad_column(root_, 10, LV_PART_MAIN);
    lv_obj_set_flex_flow(root_, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(root_, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);

    dot_ = rounded_strip(root_, ACCENT_PRIMARY);
    lv_obj_set_size(dot_, 10, 10);
    text_ = label(root_, "", FONT_BODY, FG_PRIMARY);
    lv_label_set_long_mode(text_, LV_LABEL_LONG_DOT);
    lv_obj_set_style_max_width(text_, 224, LV_PART_MAIN);
    lv_obj_add_flag(root_, LV_OBJ_FLAG_HIDDEN);
}

void Toast::show(std::string_view message, uint32_t dot_color, uint32_t duration_ms)
{
    if (!root_ || message.empty()) {
        return;
    }
    const std::string copy(message);
    lv_label_set_text(text_, copy.c_str());
    lv_obj_set_style_bg_color(dot_, lv_color_hex(dot_color), LV_PART_MAIN);
    lv_obj_set_style_border_color(root_, lv_color_hex(blend_hex(SURFACE_2, dot_color, 55)), LV_PART_MAIN);
    lv_obj_remove_flag(root_, LV_OBJ_FLAG_HIDDEN);
    lv_obj_move_foreground(root_);
    if (!timer_) {
        timer_ = lv_timer_create([](lv_timer_t *t) {
            static_cast<Toast *>(lv_timer_get_user_data(t))->hide();
        }, duration_ms, this);
        if (!timer_) {
            hide();
            return;
        }
        lv_timer_set_auto_delete(timer_, false);
        lv_timer_set_repeat_count(timer_, 1);
    } else {
        lv_timer_set_period(timer_, duration_ms);
        lv_timer_set_repeat_count(timer_, 1);
        lv_timer_reset(timer_);
        lv_timer_resume(timer_);
    }
}

void Toast::hide()
{
    if (root_) {
        lv_obj_add_flag(root_, LV_OBJ_FLAG_HIDDEN);
    }
    if (timer_) {
        lv_timer_pause(timer_);
    }
}

void attach_hold_confirm(lv_obj_t *btn, uint32_t ring_color, bool circular, uint32_t hold_ms,
                         std::function<void()> on_confirm, std::function<void()> on_short_tap)
{
    struct HoldCtx {
        lv_obj_t *btn = nullptr;
        lv_obj_t *indicator = nullptr;
        bool circular = true;
        uint32_t hold_ms = 780;
        uint32_t pressed_at = 0;
        bool active = false;
        bool fired = false;
        std::function<void()> on_confirm;
        std::function<void()> on_short_tap;
        lv_indev_t *input = nullptr;
    };

    auto *ctx = new HoldCtx{btn, nullptr, circular, hold_ms, 0, false, false,
                            std::move(on_confirm), std::move(on_short_tap)};

    if (circular) {
        auto *arc = lv_arc_create(btn);
        lv_obj_remove_style_all(arc);
        lv_obj_remove_flag(arc, LV_OBJ_FLAG_CLICKABLE);
        lv_obj_set_size(arc, LV_PCT(100), LV_PCT(100));
        lv_obj_center(arc);
        lv_arc_set_rotation(arc, 270);
        lv_arc_set_bg_angles(arc, 0, 360);
        lv_arc_set_range(arc, 0, 100);
        lv_arc_set_value(arc, 0);
        lv_obj_set_style_arc_width(arc, 5, LV_PART_INDICATOR);
        lv_obj_set_style_arc_color(arc, lv_color_hex(ring_color), LV_PART_INDICATOR);
        lv_obj_set_style_arc_rounded(arc, true, LV_PART_INDICATOR);
        lv_obj_add_flag(arc, LV_OBJ_FLAG_HIDDEN);
        ctx->indicator = arc;
    } else {
        lv_obj_set_style_clip_corner(btn, true, LV_PART_MAIN);
        auto *bar = pane(btn);
        lv_obj_remove_flag(bar, LV_OBJ_FLAG_CLICKABLE);
        lv_obj_set_size(bar, 0, LV_PCT(100));
        lv_obj_align(bar, LV_ALIGN_LEFT_MID, 0, 0);
        lv_obj_set_style_bg_color(bar, lv_color_hex(FG_PRIMARY), LV_PART_MAIN);
        lv_obj_set_style_bg_opa(bar, LV_OPA_30, LV_PART_MAIN);
        lv_obj_add_flag(bar, LV_OBJ_FLAG_HIDDEN);
        ctx->indicator = bar;
    }
    if (ctx->indicator) {
        lv_obj_add_event_cb(ctx->indicator, [](lv_event_t *event) {
            auto *c = static_cast<HoldCtx *>(lv_event_get_user_data(event));
            c->indicator = nullptr;
            c->active = false;
            lv_anim_delete(c, nullptr);
        }, LV_EVENT_DELETE, ctx);
    }

    lv_obj_add_event_cb(btn, [](lv_event_t *event) {
        auto *c = static_cast<HoldCtx *>(lv_event_get_user_data(event));
        const auto code = lv_event_get_code(event);
        auto stop_anim = [&] {
            lv_anim_delete(c, nullptr);
            if (c->indicator) {
                lv_obj_add_flag(c->indicator, LV_OBJ_FLAG_HIDDEN);
                if (c->circular) {
                    lv_arc_set_value(c->indicator, 0);
                } else {
                    lv_obj_set_width(c->indicator, 0);
                }
            }
        };
        if (code == LV_EVENT_PRESSED) {
            c->input = lv_indev_active();
            if (!touch_allows_confirmation(c->input, false)) {
                c->active = false;
                return;
            }
            stop_anim();
            c->active = true;
            c->fired = false;
            c->pressed_at = lv_tick_get();
            if (c->indicator) {
                lv_obj_remove_flag(c->indicator, LV_OBJ_FLAG_HIDDEN);
            }
            lv_anim_t anim;
            lv_anim_init(&anim);
            lv_anim_set_var(&anim, c);
            lv_anim_set_exec_cb(&anim, [](void *var, int32_t val) {
                auto *hc = static_cast<HoldCtx *>(var);
                if (!hc->indicator) return;
                if (hc->circular) {
                    lv_arc_set_value(hc->indicator, val);
                } else {
                    const int w = std::max<int>(1, lv_obj_get_width(hc->btn));
                    lv_obj_set_width(hc->indicator, w * val / 100);
                }
            });
            lv_anim_set_values(&anim, 0, 100);
            lv_anim_set_duration(&anim, c->hold_ms);
            lv_anim_set_completed_cb(&anim, [](lv_anim_t *a) {
                auto *hc = static_cast<HoldCtx *>(a->var);
                if (!hc->active || !lv_obj_has_state(hc->btn, LV_STATE_PRESSED) || !lv_obj_is_visible(hc->btn) ||
                        !touch_allows_confirmation(hc->input, false)) {
                    // Aborted hold: never leave the progress ring/bar stuck on screen.
                    hc->active = false;
                    if (hc->indicator) {
                        lv_obj_add_flag(hc->indicator, LV_OBJ_FLAG_HIDDEN);
                        if (hc->circular) {
                            lv_arc_set_value(hc->indicator, 0);
                        } else {
                            lv_obj_set_width(hc->indicator, 0);
                        }
                    }
                    return;
                }
                hc->fired = true;
                hc->active = false;
                if (hc->indicator) {
                    lv_obj_add_flag(hc->indicator, LV_OBJ_FLAG_HIDDEN);
                }
                suppress_taps_for(450);
                if (hc->on_confirm) {
                    auto cb = hc->on_confirm;
                    try { cb(); } catch (...) {}
                }
            });
            lv_anim_start(&anim);
        } else if (code == LV_EVENT_PRESSING && c->active && !touch_allows_confirmation(c->input, false)) {
            c->active = false;
            stop_anim();
        } else if (code == LV_EVENT_RELEASED || code == LV_EVENT_PRESS_LOST) {
            const bool was_active = c->active;
            const bool was_fired = c->fired;
            c->active = false;
            stop_anim();
            if (was_active && !was_fired && code == LV_EVENT_RELEASED && touch_allows_confirmation(c->input, true)) {
                const uint32_t held = lv_tick_get() - c->pressed_at;
                if (held >= 28 && held < c->hold_ms && c->on_short_tap) {
                    auto cb = c->on_short_tap;
                    try { cb(); } catch (...) {}
                }
            }
        } else if (code == LV_EVENT_DELETE) {
            lv_anim_delete(c, nullptr);
            if (c->indicator) {
                lv_obj_remove_event_cb_with_user_data(c->indicator, nullptr, c);
            }
            delete c;
        }
    }, LV_EVENT_ALL, ctx);
}

} // namespace watch::ui
