#include "launcher_icons.hpp"
#include "system_apps.hpp"
#include "watch_ui.hpp"
#include "png.h"
#include "src/misc/cache/instance/lv_image_cache.h"

#include <array>
#include <cstdio>
#include <memory>
#include <new>

namespace watch::ui {
namespace {

struct AppArtwork {
    std::string_view id;
    LauncherArtwork artwork;
};

constexpr AppArtwork artwork_catalog[] = {
    {system_apps::settings,   {LauncherIcon::Settings,      0xBDD8E5, 0x7896AD}},
    {"watch.app.config",      {LauncherIcon::AppManagement, 0x8FECDD, 0x51AA9F}},
    {"watch.app.files",       {LauncherIcon::Files,         0xFFD18C, 0xB97F49}},
    {system_apps::clock,      {LauncherIcon::Standby,       0xBBC8FF, 0x7C8DD2}},
    {"watch.app.photos",      {LauncherIcon::Photos,       0xDEBDFF, 0xAA80DA}},
};

struct IconPainter {
    lv_layer_t *layer;
    int x;
    int y;

    void line(lv_point_precise_t from, lv_point_precise_t to, uint32_t color, int width = 4) const
    {
        lv_draw_line_dsc_t draw;
        lv_draw_line_dsc_init(&draw);
        draw.p1 = {x + from.x, y + from.y};
        draw.p2 = {x + to.x, y + to.y};
        draw.width = width;
        draw.color = lv_color_hex(color);
        draw.round_start = draw.round_end = true;
        lv_draw_line(layer, &draw);
    }

    void rect(int left, int top, int w, int h, int radius, uint32_t color, int stroke = 0) const
    {
        lv_draw_rect_dsc_t draw;
        lv_draw_rect_dsc_init(&draw);
        draw.radius = radius;
        draw.bg_color = draw.border_color = lv_color_hex(color);
        draw.bg_opa = stroke ? LV_OPA_TRANSP : LV_OPA_COVER;
        draw.border_width = stroke;
        const lv_area_t area{x + left, y + top, x + left + w - 1, y + top + h - 1};
        lv_draw_rect(layer, &draw, &area);
    }

    void disc(int cx, int cy, int radius, uint32_t color, int stroke = 0) const
    {
        rect(cx - radius, cy - radius, 2 * radius + 1, 2 * radius + 1, LV_RADIUS_CIRCLE, color, stroke);
    }

    void triangle(lv_point_precise_t a, lv_point_precise_t b, lv_point_precise_t c, uint32_t color) const
    {
        lv_draw_triangle_dsc_t draw;
        lv_draw_triangle_dsc_init(&draw);
        draw.p[0] = {x + a.x, y + a.y};
        draw.p[1] = {x + b.x, y + b.y};
        draw.p[2] = {x + c.x, y + c.y};
        draw.color = lv_color_hex(color);
        lv_draw_triangle(layer, &draw);
    }
};

constexpr int launcher_image_size = 64;
constexpr long launcher_png_limit = 32 * 1024;

struct LauncherImage {
    lv_image_dsc_t descriptor{};
    alignas(16) std::array<uint8_t, launcher_image_size * launcher_image_size * 4> pixels;
};


} // namespace

const LauncherArtwork *launcher_artwork(std::string_view manifest_id)
{
    for (const auto &entry : artwork_catalog) {
        if (entry.id == manifest_id) return &entry.artwork;
    }
    return nullptr;
}

void draw_launcher_icon(lv_layer_t *layer, const lv_area_t &bounds, const LauncherArtwork &artwork)
{
    const auto a = artwork.color;
    const auto b = artwork.highlight;
    const auto cutout = blend_hex(SURFACE_1, a, 15);
    const IconPainter p{layer, bounds.x1, bounds.y1};
    switch (artwork.icon) {
    case LauncherIcon::Settings:
        p.line({32, 12}, {32, 51}, a, 7);
        p.line({12, 32}, {51, 32}, a, 7);
        p.line({18, 18}, {46, 46}, a, 7);
        p.line({46, 18}, {18, 46}, a, 7);
        p.disc(32, 32, 16, a);
        p.disc(32, 32, 9, b);
        p.disc(32, 32, 6, cutout);
        break;
    case LauncherIcon::AppManagement:
        p.rect(12, 12, 18, 18, 5, a);
        p.rect(34, 12, 18, 18, 5, b);
        p.rect(12, 34, 18, 18, 5, b);
        p.rect(34, 34, 18, 18, 5, a, 2);
        p.line({39, 43}, {47, 43}, a, 3);
        p.line({43, 39}, {43, 47}, a, 3);
        break;
    case LauncherIcon::Files:
        p.rect(10, 15, 19, 14, 4, b);
        p.rect(10, 20, 44, 30, 6, b);
        p.rect(11, 26, 43, 24, 6, a);
        p.line({17, 32}, {47, 32}, 0xFFE8BF, 2);
        break;
    case LauncherIcon::Standby: {
        p.disc(32, 32, 24, b, 3);
        lv_draw_label_dsc_t clock;
        lv_draw_label_dsc_init(&clock);
        clock.text = "10:09";
        clock.text_static = true;
        clock.font = &lv_font_montserrat_14;
        clock.color = lv_color_hex(a);
        clock.align = LV_TEXT_ALIGN_CENTER;
        const lv_area_t time{bounds.x1 + 10, bounds.y1 + 21, bounds.x1 + 53, bounds.y1 + 40};
        lv_draw_label(layer, &clock, &time);
        p.line({22, 42}, {42, 42}, b, 2);
        break;
    }
    case LauncherIcon::Photos:
        p.rect(10, 14, 44, 36, 7, a, 3);
        p.disc(41, 25, 4, 0xFFD2AC);
        p.triangle({15, 45}, {29, 30}, {42, 45}, a);
        p.triangle({32, 45}, {42, 35}, {49, 45}, b);
        break;
    }
}

bool mount_launcher_image(lv_obj_t *parent, const char *path)
{
    std::unique_ptr<FILE, decltype(&std::fclose)> file(std::fopen(path, "rb"), std::fclose);
    if (!file || std::fseek(file.get(), 0, SEEK_END) != 0) return false;
    const long size = std::ftell(file.get());
    if (size <= 0 || size > launcher_png_limit || std::fseek(file.get(), 0, SEEK_SET) != 0) return false;

    png_image png{};
    png.version = PNG_IMAGE_VERSION;
    std::unique_ptr<LauncherImage> asset;
    if (png_image_begin_read_from_stdio(&png, file.get()) &&
            png.width == launcher_image_size && png.height == launcher_image_size) {
        asset.reset(new (std::nothrow) LauncherImage);
        png.format = PNG_FORMAT_BGRA;
        if (asset && !png_image_finish_read(&png, nullptr, asset->pixels.data(), 0, nullptr)) asset.reset();
    }
    png_image_free(&png);
    if (!asset) return false;

    auto &descriptor = asset->descriptor;
    descriptor.header.magic = LV_IMAGE_HEADER_MAGIC;
    descriptor.header.cf = LV_COLOR_FORMAT_ARGB8888;
    descriptor.header.w = launcher_image_size;
    descriptor.header.h = launcher_image_size;
    descriptor.header.stride = launcher_image_size * 4;
    descriptor.data_size = asset->pixels.size();
    descriptor.data = asset->pixels.data();

    auto *image = lv_image_create(parent);
    lv_obj_remove_flag(image, LV_OBJ_FLAG_CLICKABLE);
    lv_image_set_src(image, &descriptor);
    lv_obj_center(image);
    if (!lv_obj_add_event_cb(image, [](lv_event_t *event) {
            std::unique_ptr<LauncherImage> asset(static_cast<LauncherImage *>(lv_event_get_user_data(event)));
            lv_image_set_src(lv_event_get_current_target_obj(event), nullptr);
            lv_image_cache_drop(&asset->descriptor);
        }, LV_EVENT_DELETE, asset.get())) {
        lv_obj_delete(image);
        return false;
    }
    asset.release();
    return true;
}


} // namespace watch::ui
