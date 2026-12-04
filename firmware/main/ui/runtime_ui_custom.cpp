#include "runtime_ui_internal.hpp"
#include "graphics_psram.hpp"

#include <algorithm>
#include <array>
#include <cmath>

#include "esp_heap_caps.h"
#include "src/misc/cache/instance/lv_image_cache.h"

namespace watch {
using namespace runtime_ui_detail;

namespace {

struct DrawCanvasState {
    uint16_t *pixels = nullptr;
    lv_obj_t *img = nullptr;
    lv_image_dsc_t dsc{};
    uint16_t color565 = 0x0000;
    int last_x = -1;
    int last_y = -1;
    std::array<lv_obj_t *, 6> swatches{};

    ~DrawCanvasState()
    {
        if (pixels) {
            heap_caps_free(pixels);
            pixels = nullptr;
        }
    }

    static uint16_t rgb888_to_565(uint32_t hex)
    {
        const uint16_t r = static_cast<uint16_t>((hex >> 19) & 0x1fu);
        const uint16_t g = static_cast<uint16_t>((hex >> 10) & 0x3fu);
        const uint16_t b = static_cast<uint16_t>((hex >> 3) & 0x1fu);
        return static_cast<uint16_t>((r << 11) | (g << 5) | b);
    }

    void clear()
    {
        if (!pixels) return;
        std::fill_n(pixels, ui::SCREEN_SIZE * ui::SCREEN_SIZE, uint16_t{0xFFFF});
    }

    void stamp_disk(int cx, int cy, int radius)
    {
        if (!pixels) return;
        const int r2 = radius * radius;
        const int y0 = std::max(0, cy - radius);
        const int y1 = std::min(ui::SCREEN_SIZE - 1, cy + radius);
        const int x0 = std::max(0, cx - radius);
        const int x1 = std::min(ui::SCREEN_SIZE - 1, cx + radius);
        for (int y = y0; y <= y1; ++y) {
            const int dy = y - cy;
            uint16_t *row = pixels + y * ui::SCREEN_SIZE;
            for (int x = x0; x <= x1; ++x) {
                const int dx = x - cx;
                if (dx * dx + dy * dy <= r2) {
                    row[x] = color565;
                }
            }
        }
    }

    void stroke_to(lv_obj_t *img, int x, int y)
    {
        constexpr int radius = 4;
        int x0 = last_x < 0 ? x : last_x;
        int y0 = last_y < 0 ? y : last_y;
        const int steps = std::max(1, std::max(std::abs(x - x0), std::abs(y - y0)) / 2);
        for (int i = 0; i <= steps; ++i) {
            const int px = x0 + (x - x0) * i / steps;
            const int py = y0 + (y - y0) * i / steps;
            stamp_disk(px, py, radius);
        }
        lv_area_t dirty{
            std::max(0, std::min(x0, x) - radius - 2),
            std::max(0, std::min(y0, y) - radius - 2),
            std::min(ui::SCREEN_SIZE - 1, std::max(x0, x) + radius + 2),
            std::min(ui::SCREEN_SIZE - 1, std::max(y0, y) + radius + 2),
        };
        lv_obj_invalidate_area(img, &dirty);
        last_x = x;
        last_y = y;
    }
};

struct CrosshairState {
    bool light = false;
    std::array<lv_obj_t *, 4> marks{};
};

struct LevelState {
    int bx = 0; // -100..100
    int by = 0; // -100..100
    bool level_ok = false;
};

struct SpectrumState {
    std::array<uint8_t, 24> bars1{};
    std::array<uint8_t, 24> bars2{};
};

void draw_crosshair_cb(lv_event_t *event)
{
    auto *st = static_cast<const CrosshairState *>(lv_event_get_user_data(event));
    auto *layer = lv_event_get_layer(event);
    const bool light = st && st->light;
    const uint32_t bg = light ? 0xF5F7F5 : ui::BG_CANVAS;
    const uint32_t ring_col = light ? 0x0B1110 : ui::SEMANTIC_INFO;
    const uint32_t tick_col = light ? 0x64748B : ui::FG_SUBTLE;
    const uint32_t axis_col = light ? 0x334155 : ui::FG_MUTED;
    const uint32_t card_col = ui::SEMANTIC_WARN;
    const uint32_t bull_col = ui::SEMANTIC_DANGER;

    // Background fill
    lv_draw_rect_dsc_t rect;
    lv_draw_rect_dsc_init(&rect);
    rect.bg_color = lv_color_hex(bg);
    rect.bg_opa = LV_OPA_COVER;
    lv_area_t full{0, 0, ui::SCREEN_SIZE - 1, ui::SCREEN_SIZE - 1};
    lv_draw_rect(layer, &rect, &full);

    // Outer bezel ring + 3 concentric bullseye rings
    auto draw_ring = [&](int r, int w, uint32_t col) {
        lv_draw_arc_dsc_t arc;
        lv_draw_arc_dsc_init(&arc);
        arc.center = {233, 233};
        arc.radius = r;
        arc.width = w;
        arc.start_angle = 0;
        arc.end_angle = 360;
        arc.color = lv_color_hex(col);
        arc.opa = LV_OPA_COVER;
        lv_draw_arc(layer, &arc);
    };
    draw_ring(229, 4, ring_col);
    draw_ring(56, 3, bull_col);
    draw_ring(32, 2, bull_col);
    draw_ring(16, 2, bull_col);

    // Main crosshairs + 24 radial ticks
    lv_draw_line_dsc_t line;
    lv_draw_line_dsc_init(&line);
    line.opa = LV_OPA_COVER;
    line.width = 2;
    line.color = lv_color_hex(axis_col);
    line.p1 = {233, 36}; line.p2 = {233, 430}; lv_draw_line(layer, &line);
    line.p1 = {36, 233}; line.p2 = {430, 233}; lv_draw_line(layer, &line);

    for (int i = 0; i < 24; ++i) {
        const float rad = static_cast<float>(i) * 15.0f * 3.14159265f / 180.0f;
        const bool cardinal = (i % 6) == 0;
        const float r1 = cardinal ? 196.0f : 210.0f;
        const float r2 = 226.0f;
        line.width = cardinal ? 4 : 2;
        line.color = lv_color_hex(cardinal ? card_col : tick_col);
        line.p1 = {233.0f + r1 * std::cos(rad), 233.0f + r1 * std::sin(rad)};
        line.p2 = {233.0f + r2 * std::cos(rad), 233.0f + r2 * std::sin(rad)};
        lv_draw_line(layer, &line);
    }

    // Center red dot
    rect.bg_color = lv_color_hex(bull_col);
    rect.radius = LV_RADIUS_CIRCLE;
    lv_area_t dot{229, 229, 237, 237};
    lv_draw_rect(layer, &rect, &dot);
}

void draw_level_cb(lv_event_t *event)
{
    auto *st = static_cast<const LevelState *>(lv_event_get_user_data(event));
    auto *layer = lv_event_get_layer(event);

    auto draw_ring = [&](int r, int w, uint32_t col) {
        lv_draw_arc_dsc_t arc;
        lv_draw_arc_dsc_init(&arc);
        arc.center = {233, 233};
        arc.radius = r;
        arc.width = w;
        arc.start_angle = 0;
        arc.end_angle = 360;
        arc.color = lv_color_hex(col);
        arc.opa = LV_OPA_COVER;
        lv_draw_arc(layer, &arc);
    };
    draw_ring(222, 2, ui::STROKE_SUBTLE);
    draw_ring(168, 1, ui::STROKE_SUBTLE);
    draw_ring(116, 1, ui::STROKE_SUBTLE);
    draw_ring(66, 1, ui::STROKE_SUBTLE);
    draw_ring(34, 2, st && st->level_ok ? ui::ACCENT_PRIMARY : ui::FG_SUBTLE);

    lv_draw_line_dsc_t line;
    lv_draw_line_dsc_init(&line);
    line.width = 1;
    line.color = lv_color_hex(ui::STROKE_SUBTLE);
    line.opa = LV_OPA_COVER;
    line.p1 = {233, 30}; line.p2 = {233, 436}; lv_draw_line(layer, &line);
    line.p1 = {30, 233}; line.p2 = {436, 233}; lv_draw_line(layer, &line);
}

void draw_spectrum_cb(lv_event_t *event)
{
    auto *st = static_cast<const SpectrumState *>(lv_event_get_user_data(event));
    if (!st) return;
    auto *layer = lv_event_get_layer(event);

    auto draw_bank = [&](const std::array<uint8_t, 24> &bars, int bottom_y, bool warm) {
        constexpr int count = 24;
        constexpr int bar_w = 9;
        constexpr int pitch = 12;
        constexpr int max_h = 74;
        const int start_x = 233 - (count * pitch - (pitch - bar_w)) / 2;

        lv_draw_rect_dsc_t r;
        lv_draw_rect_dsc_init(&r);
        r.bg_opa = LV_OPA_COVER;
        r.radius = 2;

        for (int i = 0; i < count; ++i) {
            const int h = std::max(4, static_cast<int>(bars[i]) * max_h / 100);
            const int x = start_x + i * pitch;
            uint32_t col = ui::ACCENT_PRIMARY;
            if (!warm) {
                col = i < 8 ? ui::SEMANTIC_INFO : i < 16 ? ui::SEMANTIC_PURPLE : 0xF472B6;
            } else {
                col = i < 8 ? ui::SEMANTIC_DANGER : i < 16 ? ui::SEMANTIC_WARN : ui::ACCENT_PRIMARY;
            }
            r.bg_color = lv_color_hex(col);
            lv_area_t a{x, bottom_y - h, x + bar_w - 1, bottom_y};
            lv_draw_rect(layer, &r, &a);

            // Peak cap line
            r.bg_color = lv_color_hex(ui::FG_PRIMARY);
            lv_area_t cap{x, bottom_y - h - 5, x + bar_w - 1, bottom_y - h - 3};
            lv_draw_rect(layer, &r, &cap);
        }
    };
    draw_bank(st->bars1, 224, false);
    draw_bank(st->bars2, 360, true);
}

} // namespace

bool RuntimeUi::create_custom_page(const RuntimePage &page, AppId owner)
{
    if (page.tmpl == PageTemplate::Photos) {
        gallery_ = std::make_unique<PhotoGallery>(root_, page.title == "照片" || page.title == "图片");
        bind_action(gallery_->import_button(), owner, page.layout, "import");
        return true;
    }
    if (page.tmpl == PageTemplate::Badge) {
        std::string path;
        if (const auto app = system_.get_app(owner); app && !app->manifest.app_path.empty()) {
            path = app->manifest.app_path + "/" + app->manifest.resource_dir + "/orbital.frames";
        }
        badge_ = std::make_unique<BadgePlayer>(root_, std::move(path), page.title == "徽章");
        return true;
    }
    // --- Custom Visual Templates: Canvas (DrawPanel), Crosshair, Level, Spectrum ---
    if (page.tmpl == PageTemplate::Canvas) {
        auto state_owner = std::make_unique<DrawCanvasState>();
        auto *state = state_owner.get();
        const size_t bytes = static_cast<size_t>(ui::SCREEN_SIZE) * ui::SCREEN_SIZE * sizeof(uint16_t);
        state->pixels = reinterpret_cast<uint16_t *>(ui::allocate_graphics_psram(bytes, "drawing canvas"));
        state->clear();
        state->dsc.header.magic = LV_IMAGE_HEADER_MAGIC;
        state->dsc.header.cf = LV_COLOR_FORMAT_RGB565;
        state->dsc.header.w = ui::SCREEN_SIZE;
        state->dsc.header.h = ui::SCREEN_SIZE;
        state->dsc.header.stride = ui::SCREEN_SIZE * 2;
        state->dsc.data_size = static_cast<uint32_t>(bytes);
        state->dsc.data = reinterpret_cast<const uint8_t *>(state->pixels);

        auto *img = lv_image_create(root_);
        state->img = img;
        lv_obj_set_size(img, ui::SCREEN_SIZE, ui::SCREEN_SIZE);
        lv_obj_set_pos(img, 0, 0);
        lv_obj_add_flag(img, LV_OBJ_FLAG_CLICKABLE);
        if (state->pixels) {
            lv_image_set_src(img, &state->dsc);
        }
        if (!lv_obj_add_event_cb(root_, [](lv_event_t *event) {
            auto *st = static_cast<DrawCanvasState *>(lv_event_get_user_data(event));
            // LVGL sends the parent's DELETE event before it deletes the children.
            // Let the image and palette detach from their shared state first.
            lv_obj_clean(lv_event_get_current_target_obj(event));
            delete st;
        }, LV_EVENT_DELETE, state)) {
            throw std::bad_alloc();
        }
        state_owner.release();
        lv_obj_add_event_cb(img, [](lv_event_t *event) {
            auto *st = static_cast<DrawCanvasState *>(lv_event_get_user_data(event));
            auto *indev = lv_indev_active();
            if (!indev || !st->pixels || !st->img) return;
            lv_point_t pt{};
            lv_indev_get_point(indev, &pt);
            if (lv_event_get_code(event) == LV_EVENT_PRESSED) {
                st->last_x = pt.x;
                st->last_y = pt.y;
            }
            st->stroke_to(lv_event_get_current_target_obj(event), pt.x, pt.y);
        }, LV_EVENT_PRESSED, state);
        lv_obj_add_event_cb(img, [](lv_event_t *event) {
            auto *st = static_cast<DrawCanvasState *>(lv_event_get_user_data(event));
            auto *indev = lv_indev_active();
            if (!indev || !st->pixels || !st->img) return;
            lv_point_t pt{};
            lv_indev_get_point(indev, &pt);
            st->stroke_to(lv_event_get_current_target_obj(event), pt.x, pt.y);
        }, LV_EVENT_PRESSING, state);
        lv_obj_add_event_cb(img, [](lv_event_t *event) {
            auto *st = static_cast<DrawCanvasState *>(lv_event_get_user_data(event));
            st->last_x = st->last_y = -1;
        }, LV_EVENT_RELEASED, state);
        lv_obj_add_event_cb(img, [](lv_event_t *event) {
            auto *st = static_cast<DrawCanvasState *>(lv_event_get_user_data(event));
            st->img = nullptr;
            lv_image_set_src(lv_event_get_current_target_obj(event), nullptr);
            lv_image_cache_drop(&st->dsc);
            if (st->pixels) {
                heap_caps_free(st->pixels);
                st->pixels = nullptr;
            }
        }, LV_EVENT_DELETE, state);

        // Bottom floating palette pill (matching 06-draw-panel.png)
        auto *dock = ui::pane(root_);
        ui::place(dock, 314, 54, 0, 374);
        lv_obj_set_style_radius(dock, LV_RADIUS_CIRCLE, LV_PART_MAIN);
        lv_obj_set_style_bg_color(dock, lv_color_hex(0xEAECEF), LV_PART_MAIN);
        lv_obj_set_style_bg_opa(dock, LV_OPA_COVER, LV_PART_MAIN);
        lv_obj_set_style_border_width(dock, 1, LV_PART_MAIN);
        lv_obj_set_style_border_color(dock, lv_color_hex(0xCBD5E1), LV_PART_MAIN);

        constexpr std::array<uint32_t, 6> colors{0x111111, 0xE53935, 0xFB8C00, 0x43A047, 0x1E88E5, 0x8E24AA};
        for (size_t i = 0; i < colors.size(); ++i) {
            auto *sw = lv_button_create(dock);
            lv_obj_remove_style_all(sw);
            lv_obj_set_size(sw, 36, 36);
            lv_obj_align(sw, LV_ALIGN_LEFT_MID, 12 + static_cast<int>(i) * 42, 0);
            lv_obj_set_style_radius(sw, LV_RADIUS_CIRCLE, LV_PART_MAIN);
            lv_obj_set_style_bg_color(sw, lv_color_hex(colors[i]), LV_PART_MAIN);
            lv_obj_set_style_bg_opa(sw, LV_OPA_COVER, LV_PART_MAIN);
            lv_obj_set_style_border_width(sw, i == 0 ? 3 : 0, LV_PART_MAIN);
            lv_obj_set_style_border_color(sw, lv_color_hex(0x64748B), LV_PART_MAIN);
            state->swatches[i] = sw;

            struct Pick { DrawCanvasState *st; size_t idx; uint32_t hex; };
            auto *pick = new Pick{state, i, colors[i]};
            lv_obj_add_event_cb(sw, [](lv_event_t *event) {
                auto *p = static_cast<Pick *>(lv_event_get_user_data(event));
                if (!p || !p->st) return;
                p->st->color565 = DrawCanvasState::rgb888_to_565(p->hex);
                for (size_t k = 0; k < p->st->swatches.size(); ++k) {
                    if (p->st->swatches[k]) {
                        lv_obj_set_style_border_width(p->st->swatches[k], k == p->idx ? 3 : 0, LV_PART_MAIN);
                    }
                }
            }, LV_EVENT_SHORT_CLICKED, pick);
            lv_obj_add_event_cb(sw, [](lv_event_t *event) {
                auto *p = static_cast<Pick *>(lv_event_get_user_data(event));
                if (p && p->st && p->idx < p->st->swatches.size()) {
                    p->st->swatches[p->idx] = nullptr;
                }
                delete p;
            }, LV_EVENT_DELETE, pick);
        }

        auto *clear_btn = lv_button_create(dock);
        lv_obj_remove_style_all(clear_btn);
        lv_obj_set_size(clear_btn, 36, 36);
        lv_obj_align(clear_btn, LV_ALIGN_RIGHT_MID, -12, 0);
        lv_obj_set_style_radius(clear_btn, LV_RADIUS_CIRCLE, LV_PART_MAIN);
        lv_obj_set_style_bg_color(clear_btn, lv_color_hex(0xFFFFFF), LV_PART_MAIN);
        lv_obj_set_style_bg_opa(clear_btn, LV_OPA_COVER, LV_PART_MAIN);
        lv_obj_center(ui::label(clear_btn, LV_SYMBOL_TRASH, &lv_font_montserrat_14, 0x334155));
        lv_obj_add_event_cb(clear_btn, [](lv_event_t *event) {
            auto *st = static_cast<DrawCanvasState *>(lv_event_get_user_data(event));
            if (!st || !st->pixels || !st->img) return;
            st->clear();
            lv_obj_invalidate(st->img);
        }, LV_EVENT_SHORT_CLICKED, state);
        return true;
    }

    if (page.tmpl == PageTemplate::Crosshair) {
        auto st_owner = std::make_unique<CrosshairState>(CrosshairState{page.crosshair_light});
        auto *st = st_owner.get();
        custom_view_ = ui::pane(root_);
        lv_obj_add_flag(custom_view_, LV_OBJ_FLAG_CLICKABLE);
        if (!lv_obj_add_event_cb(custom_view_, [](lv_event_t *event) {
            delete static_cast<CrosshairState *>(lv_event_get_user_data(event));
        }, LV_EVENT_DELETE, st)) {
            throw std::bad_alloc();
        }
        st_owner.release();
        lv_obj_set_user_data(custom_view_, st);
        lv_obj_add_event_cb(custom_view_, draw_crosshair_cb, LV_EVENT_DRAW_MAIN, st);
        lv_obj_add_event_cb(custom_view_, [](lv_event_t *event) {
            auto *s = static_cast<CrosshairState *>(lv_event_get_user_data(event));
            s->light = !s->light;
            for (auto *mark : s->marks) {
                lv_obj_set_style_text_color(mark, lv_color_hex(s->light ? 0x39423D : ui::FG_MUTED), LV_PART_MAIN);
            }
            lv_obj_invalidate(lv_event_get_current_target_obj(event));
        }, LV_EVENT_SHORT_CLICKED, st);

        auto add_deg = [&](const char *txt, int x, int y) {
            auto *l = ui::label(custom_view_, txt, ui::FONT_BODY, st->light ? 0x39423D : ui::FG_MUTED);
            lv_obj_set_pos(l, x, y);
            return l;
        };
        st->marks = {add_deg("0°", 244, 72), add_deg("90°", 348, 244),
                     add_deg("180°", 174, 363), add_deg("270°", 74, 201)};

        auto *pill = ui::rounded_strip(custom_view_, ui::SURFACE_1);
        ui::place(pill, 224, 42, 0, 306);
        lv_obj_set_style_border_width(pill, 1, LV_PART_MAIN);
        lv_obj_set_style_border_color(pill, lv_color_hex(ui::SEMANTIC_INFO), LV_PART_MAIN);
        auto *lbl = ui::label(pill, page.value ? page.value->c_str() : "Tap to switch", ui::FONT_BODY, ui::FG_PRIMARY);
        fit_label(lbl, 206, LV_TEXT_ALIGN_CENTER);
        lv_obj_center(lbl);
        labels_.emplace("value", lbl);
        return true;
    }

    if (page.tmpl == PageTemplate::Level) {
        auto st_owner = std::make_unique<LevelState>(LevelState{page.bubble_x, page.bubble_y, page.level_ok});
        auto *st = st_owner.get();
        custom_view_ = ui::pane(root_);
        lv_obj_remove_flag(custom_view_, LV_OBJ_FLAG_CLICKABLE);
        if (!lv_obj_add_event_cb(custom_view_, [](lv_event_t *event) {
            delete static_cast<LevelState *>(lv_event_get_user_data(event));
        }, LV_EVENT_DELETE, st)) {
            throw std::bad_alloc();
        }
        st_owner.release();
        lv_obj_set_user_data(custom_view_, st);
        lv_obj_add_event_cb(custom_view_, draw_level_cb, LV_EVENT_DRAW_MAIN, st);

        auto *title_pill = ui::rounded_strip(root_, ui::SURFACE_1);
        ui::place(title_pill, 164, 42, 0, 40);
        lv_obj_set_style_border_width(title_pill, 1, LV_PART_MAIN);
        lv_obj_set_style_border_color(title_pill, lv_color_hex(ui::STROKE_SUBTLE), LV_PART_MAIN);
        auto *title = ui::label(title_pill, page.title.empty() ? "Level" : page.title.c_str(), ui::FONT_TITLE, ui::FG_PRIMARY);
        fit_label(title, 144, LV_TEXT_ALIGN_CENTER);
        lv_obj_center(title);

        auto *val = ui::label(root_, page.value ? page.value->c_str() : "0.0°",
                              ui::FONT_DISPLAY, ui::FG_PRIMARY);
        fit_label(val, 244, LV_TEXT_ALIGN_CENTER);
        lv_obj_align(val, LV_ALIGN_TOP_MID, 0, 326);
        labels_.emplace("value", val);

        auto *sub = ui::label(root_, page.status ? page.status->c_str() : "X 0.0°  Y 0.0°",
                              ui::FONT_BODY, ui::FG_MUTED);
        fit_label(sub, 244, LV_TEXT_ALIGN_CENTER);
        lv_obj_align(sub, LV_ALIGN_TOP_MID, 0, 386);
        labels_.emplace("status", sub);

        // Lightweight 52x52 bubble widget so LVGL only redraws the tiny bubble dirty rect (~10 KB instead of 434 KB!)
        const uint32_t bcol = page.level_ok ? ui::ACCENT_PRIMARY : ui::SEMANTIC_INFO;
        const int bx = 233 + std::clamp(page.bubble_x, -100, 100) * 148 / 100;
        const int by = 233 + std::clamp(page.bubble_y, -100, 100) * 148 / 100;
        level_bubble_ = ui::pane(root_);
        lv_obj_remove_flag(level_bubble_, LV_OBJ_FLAG_CLICKABLE);
        lv_obj_set_size(level_bubble_, 52, 52);
        lv_obj_set_pos(level_bubble_, bx - 26, by - 26);
        lv_obj_set_style_radius(level_bubble_, LV_RADIUS_CIRCLE, LV_PART_MAIN);
        lv_obj_set_style_bg_opa(level_bubble_, LV_OPA_COVER, LV_PART_MAIN);
        lv_obj_set_style_bg_color(level_bubble_, lv_color_hex(ui::blend_hex(ui::BG_CANVAS, bcol, 28)), LV_PART_MAIN);
        lv_obj_set_style_border_width(level_bubble_, 3, LV_PART_MAIN);
        lv_obj_set_style_border_color(level_bubble_, lv_color_hex(bcol), LV_PART_MAIN);
        auto *hl = ui::rounded_strip(level_bubble_, ui::FG_PRIMARY);
        lv_obj_set_size(hl, 8, 8);
        lv_obj_set_pos(hl, 13, 11);
        return true;
    }

    if (page.tmpl == PageTemplate::Spectrum) {
        auto st_owner = std::make_unique<SpectrumState>(SpectrumState{page.bars1, page.bars2});
        auto *st = st_owner.get();
        custom_view_ = ui::pane(root_);
        lv_obj_remove_flag(custom_view_, LV_OBJ_FLAG_CLICKABLE);
        if (!lv_obj_add_event_cb(custom_view_, [](lv_event_t *event) {
            delete static_cast<SpectrumState *>(lv_event_get_user_data(event));
        }, LV_EVENT_DELETE, st)) {
            throw std::bad_alloc();
        }
        st_owner.release();
        lv_obj_set_user_data(custom_view_, st);
        lv_obj_add_event_cb(custom_view_, draw_spectrum_cb, LV_EVENT_DRAW_MAIN, st);

        auto *title_pill = ui::rounded_strip(root_, ui::SURFACE_1);
        ui::place(title_pill, 216, 42, 0, 40);
        lv_obj_set_style_border_width(title_pill, 1, LV_PART_MAIN);
        lv_obj_set_style_border_color(title_pill, lv_color_hex(ui::STROKE_SUBTLE), LV_PART_MAIN);
        auto *title = ui::label(title_pill, page.title.empty() ? "Mic Test" : page.title.c_str(), ui::FONT_TITLE, ui::FG_PRIMARY);
        fit_label(title, 196, LV_TEXT_ALIGN_CENTER);
        lv_obj_center(title);

        auto *m1 = ui::label(root_, page.value ? page.value->c_str() : "MIC1 -64 dBFS",
                             ui::FONT_BODY, ui::ACCENT_PRIMARY);
        fit_label(m1, 300, LV_TEXT_ALIGN_CENTER);
        lv_obj_align(m1, LV_ALIGN_TOP_MID, 0, 102);
        labels_.emplace("value", m1);

        auto *m2 = ui::label(root_, page.status ? page.status->c_str() : "MIC2 -64 dBFS",
                             ui::FONT_BODY, ui::SEMANTIC_WARN);
        fit_label(m2, 300, LV_TEXT_ALIGN_CENTER);
        lv_obj_align(m2, LV_ALIGN_TOP_MID, 0, 240);
        labels_.emplace("status", m2);
        return true;
    }

    if (page.tmpl == PageTemplate::Avatar) {
        avatar_face_ = std::make_unique<expr::FaceWidget>(root_);
        avatar_face_->set_expression(page.avatar_expr);
        avatar_face_->set_gaze(page.gaze_x, page.gaze_y);
        avatar_face_->set_audio_level(page.audio_level);
        avatar_face_->set_auto_blink(page.auto_blink);
        if (page.has_bars1) {
            avatar_face_->set_bars(page.bars1.data(), page.bars1.size());
        }
        last_blink_seq_ = page.blink_seq;
        custom_view_ = avatar_face_->obj();
        lv_obj_add_flag(custom_view_, LV_OBJ_FLAG_CLICKABLE);
        bind_action(custom_view_, owner, page.layout, "tap");

        // Optional top caption (only created when non-empty)
        if (page.value && !page.value->empty()) {
            auto *top_lbl = ui::label(root_, page.value->c_str(), ui::FONT_BODY, ui::FG_MUTED);
            fit_label(top_lbl, 260, LV_TEXT_ALIGN_CENTER);
            lv_obj_align(top_lbl, LV_ALIGN_TOP_MID, 0, 56);
            lv_obj_remove_flag(top_lbl, LV_OBJ_FLAG_CLICKABLE);
            labels_.emplace("value", top_lbl);
        }

        // Optional bottom status cue (only created when non-empty)
        if (page.status && !page.status->empty()) {
            auto *bot_lbl = ui::label(root_, page.status->c_str(), ui::FONT_BODY, ui::FG_MUTED);
            fit_label(bot_lbl, 240, LV_TEXT_ALIGN_CENTER);
            lv_obj_align(bot_lbl, LV_ALIGN_TOP_MID, 0, 396);
            lv_obj_remove_flag(bot_lbl, LV_OBJ_FLAG_CLICKABLE);
            labels_.emplace("status", bot_lbl);
        }
        return true;
    }
    return false;
}

void RuntimeUi::sync_custom_page(const RuntimePage &page)
{
    if (page.tmpl == PageTemplate::Avatar && avatar_face_) {
        avatar_face_->set_expression(page.avatar_expr);
        avatar_face_->set_gaze(page.gaze_x, page.gaze_y);
        avatar_face_->set_audio_level(page.audio_level);
        avatar_face_->set_auto_blink(page.auto_blink);
        if (page.has_bars1) {
            avatar_face_->set_bars(page.bars1.data(), page.bars1.size());
        }
        if (page.blink_seq != last_blink_seq_) {
            last_blink_seq_ = page.blink_seq;
            avatar_face_->trigger_blink();
        }
        return;
    }
    if (custom_view_) {
        if (page.tmpl == PageTemplate::Level) {
            if (auto *st = static_cast<LevelState *>(lv_obj_get_user_data(custom_view_))) {
                const bool moved = st->bx != page.bubble_x || st->by != page.bubble_y;
                const bool ok_changed = st->level_ok != page.level_ok;
                st->bx = page.bubble_x;
                st->by = page.bubble_y;
                st->level_ok = page.level_ok;
                if (level_bubble_ && moved) {
                    const int bx = 233 + std::clamp(st->bx, -100, 100) * 148 / 100;
                    const int by = 233 + std::clamp(st->by, -100, 100) * 148 / 100;
                    lv_obj_set_pos(level_bubble_, bx - 26, by - 26);
                }
                if (ok_changed) {
                    const uint32_t bcol = st->level_ok ? ui::ACCENT_PRIMARY : ui::SEMANTIC_INFO;
                    if (level_bubble_) {
                        lv_obj_set_style_bg_color(level_bubble_, lv_color_hex(ui::blend_hex(ui::BG_CANVAS, bcol, 28)), LV_PART_MAIN);
                        lv_obj_set_style_border_color(level_bubble_, lv_color_hex(bcol), LV_PART_MAIN);
                    }
                    lv_area_t center_ring{195, 195, 271, 271};
                    lv_obj_invalidate_area(custom_view_, &center_ring);
                }
            }
        } else if (page.tmpl == PageTemplate::Crosshair) {
            if (auto *st = static_cast<CrosshairState *>(lv_obj_get_user_data(custom_view_))) {
                if (st->light != page.crosshair_light) {
                    st->light = page.crosshair_light;
                    for (auto *mark : st->marks) {
                        if (mark) {
                            lv_obj_set_style_text_color(mark, lv_color_hex(st->light ? 0x39423D : ui::FG_MUTED), LV_PART_MAIN);
                        }
                    }
                    lv_obj_invalidate(custom_view_);
                }
            }
        } else if (page.tmpl == PageTemplate::Spectrum) {
            if (auto *st = static_cast<SpectrumState *>(lv_obj_get_user_data(custom_view_))) {
                st->bars1 = page.bars1;
                st->bars2 = page.bars2;
                lv_area_t bars_area{86, 134, 380, 360};
                lv_obj_invalidate_area(custom_view_, &bars_area);
            }
        }
    }
}

} // namespace watch
