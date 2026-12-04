#pragma once

#include <atomic>
#include <cstdint>
#include <functional>
#include <string_view>
#include "lvgl.h"

namespace watch::ui {
extern std::atomic_bool touch_down;
// ETOS v1.0 Locked Theme: AMOLED Pure Black Tactical
inline constexpr uint32_t BG_CANVAS = 0x000000;
inline constexpr uint32_t SURFACE_1 = 0x151917;
inline constexpr uint32_t SURFACE_2 = 0x222825;
inline constexpr uint32_t STROKE_SUBTLE = 0x2A322E;
inline constexpr uint32_t FG_PRIMARY = 0xF5F7F5;
inline constexpr uint32_t FG_MUTED = 0x8D9B93;
inline constexpr uint32_t FG_SUBTLE = 0x48544D;
inline constexpr uint32_t ACCENT_PRIMARY = 0xC6FA86;
inline constexpr uint32_t ACCENT_FG = 0x080C09;
inline constexpr uint32_t ACCENT_SOFT = 0x273521;
inline constexpr uint32_t SEMANTIC_DANGER = 0xFF6B5E;
inline constexpr uint32_t SEMANTIC_WARN = 0xFFB75E;
inline constexpr uint32_t SEMANTIC_INFO = 0x69B4FF;
inline constexpr uint32_t SEMANTIC_PURPLE = 0xC8A6FF;

// Compatibility aliases used across shell modules
inline constexpr uint32_t BACKGROUND = BG_CANVAS;
inline constexpr uint32_t SURFACE = SURFACE_1;
inline constexpr uint32_t ACCENT = ACCENT_PRIMARY;
inline constexpr uint32_t FOREGROUND = FG_PRIMARY;
inline constexpr uint32_t MUTED = FG_MUTED;
inline constexpr uint32_t INACTIVE_INDICATOR = FG_SUBTLE;
inline constexpr uint32_t KEY_CONTROL = SURFACE_2;

// 466x466 Round Screen Geometry & 5-Tier Icon Tokens
inline constexpr int SCREEN_SIZE = 466;
inline constexpr int SAFE_RADIUS = 209;
inline constexpr int EDGE_VERTICAL_PX = 38;
inline constexpr int BACK_EDGE_WIDTH = 42;
inline constexpr int RADIUS_CARD = 22;
inline constexpr int RADIUS_TILE = 28;
inline constexpr int ICON_XS = 16;
inline constexpr int ICON_SM = 22;
inline constexpr int ICON_MD = 28;
inline constexpr int ICON_LG = 36;
inline constexpr int ICON_APP = 48;
inline constexpr int APP_ICON_SIZE = 100;
inline constexpr int SETTINGS_CARD_WIDTH = 336;
inline constexpr int SETTINGS_CARD_HEIGHT = 76;
inline constexpr int OPTION_CARD_HEIGHT = 68;
inline constexpr int SETTINGS_CARD_GAP = 10;
inline constexpr int SETTINGS_LIST_TOP = 90;
inline constexpr int SETTINGS_LIST_BOTTOM = 414;

inline constexpr auto *FONT_BODY = &lv_font_montserrat_20;
inline constexpr auto *FONT_TITLE = &lv_font_montserrat_28;
inline constexpr auto *FONT_DISPLAY = &lv_font_montserrat_48;

inline constexpr lv_obj_flag_t CARD_LIST_FLAG = LV_OBJ_FLAG_USER_1;
inline constexpr lv_obj_flag_t HORIZ_PAGER_FLAG = LV_OBJ_FLAG_USER_3;

constexpr uint32_t blend_hex(uint32_t base, uint32_t fg, uint8_t pct)
{
    const uint32_t inv = 100u - pct;
    const uint32_t r = (((base >> 16) & 0xffu) * inv + ((fg >> 16) & 0xffu) * pct) / 100u;
    const uint32_t g = (((base >> 8) & 0xffu) * inv + ((fg >> 8) & 0xffu) * pct) / 100u;
    const uint32_t b = ((base & 0xffu) * inv + (fg & 0xffu) * pct) / 100u;
    return (r << 16) | (g << 8) | b;
}

struct Page {
    lv_obj_t *root;
    lv_obj_t *heading;
};

struct CardLayout {
    const char *subtitle = nullptr;
    const lv_font_t *title_font = nullptr;
    const char *icon_symbol = nullptr;
    uint32_t icon_color = ACCENT_PRIMARY;
    int right_width = 0;
    int left_inset = 20;
    bool compact = false;
    bool wrap_text = false;
    const lv_font_t *subtitle_font = nullptr;
};

struct Card {
    lv_obj_t *root;
    lv_obj_t *title;
    lv_obj_t *subtitle;
    lv_obj_t *right;
    lv_obj_t *badge;
};

lv_obj_t *pane(lv_obj_t *parent);
void place(lv_obj_t *object, int width, int height, int x, int y);
lv_obj_t *rounded_strip(lv_obj_t *parent, uint32_t color);
lv_obj_t *label(lv_obj_t *parent, const char *text, const lv_font_t *font, uint32_t color);
lv_obj_t *button(lv_obj_t *parent, const char *title, uint32_t color);
lv_obj_t *circle_button(lv_obj_t *parent, int diameter, const char *glyph, const lv_font_t *glyph_font,
                        uint32_t bg_color, uint32_t fg_color, uint32_t border_color = STROKE_SUBTLE,
                        int border_width = 1);
lv_obj_t *icon_badge(lv_obj_t *parent, int diameter, const char *glyph, const lv_font_t *glyph_font,
                     uint32_t accent_color, uint32_t base_surface = SURFACE_1);
const lv_font_t *ui_font(const lv_font_t *font);
const lv_font_t *hero_font();
const lv_font_t *split_clock_font();

Page page(lv_obj_t *parent, const char *title, bool show_back, lv_event_cb_t back_event);
bool is_edge_back_swipe(int start_x, int start_y, int dx, int dy);

lv_obj_t *card_list(lv_obj_t *parent, int top = SETTINGS_LIST_TOP);
void update_list_scrollbar(lv_obj_t *list);
Card card(lv_obj_t *list, const char *title, CardLayout layout = {});
void set_card_subtitle(lv_obj_t *subtitle, std::string_view text);
void set_card_subtitle(lv_obj_t *subtitle, const char *text);
void configure_touch(lv_display_t *display);
bool touch_allows_confirmation(lv_indev_t *input, bool released);
void attach_list_input(lv_obj_t *list);
void attach_pager_input(lv_obj_t *pager);
void suppress_taps_for(uint32_t duration_ms);
bool is_tap_suppressed();
void attach_hold_confirm(lv_obj_t *btn, uint32_t ring_color, bool circular, uint32_t hold_ms,
                         std::function<void()> on_confirm, std::function<void()> on_short_tap = {});
bool is_list_scrolling(const lv_obj_t *list);
bool any_list_scrolling();
void register_list_cache(lv_obj_t *list);
void register_card_cache(lv_obj_t *card);
void invalidate_card_cache(lv_obj_t *widget);
void set_scroll_cache_active(bool active);
// Caller holds the LVGL adapter lock.
size_t reclaim_offscreen_scroll_cache();

void set_app_pager_page(int page);
int app_pager_page();
lv_obj_t *grid(lv_obj_t *parent, lv_event_cb_t page_changed);
lv_obj_t *grid_page(lv_obj_t *grid, unsigned index);
struct LauncherArtwork;
lv_obj_t *app_icon_badge(lv_obj_t *parent, const char *glyph, uint32_t color,
                         const LauncherArtwork *artwork = nullptr, const char *image_path = nullptr);
lv_obj_t *grid_tile(lv_obj_t *page, unsigned index, const char *name, const char *glyph, uint32_t color,
                    const LauncherArtwork *artwork = nullptr, const char *image_path = nullptr);
void draw_weather_icon(lv_layer_t *layer, float cx, float cy, float size, std::string_view code,
                       uint32_t background = BG_CANVAS);
void draw_weather_icon_animated(lv_layer_t *layer, float cx, float cy, float size, std::string_view code, float phase);

class Toast {
public:
    Toast() = default;
    ~Toast();
    Toast(const Toast &) = delete;
    Toast &operator=(const Toast &) = delete;

    void create(lv_obj_t *parent);
    void show(std::string_view message, uint32_t dot_color = ACCENT_PRIMARY, uint32_t duration_ms = 2200);
    void hide();

private:
    lv_obj_t *root_ = nullptr;
    lv_obj_t *dot_ = nullptr;
    lv_obj_t *text_ = nullptr;
    lv_timer_t *timer_ = nullptr;
};
} // namespace watch::ui
