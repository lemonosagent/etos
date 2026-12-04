#include "shell_state.hpp"
#include "app_failure.hpp"
#include "services/watch_weather.hpp"
#include "worker_task.hpp"

#include <algorithm>
#include <array>
#include <atomic>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <dirent.h>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <strings.h>
#include <sys/stat.h>
#include <vector>

#include "esp_heap_caps.h"
#include "graphics_psram.hpp"
#include "esp_jpeg_dec.h"
#include "esp_timer.h"
#include "png.h"
#include "src/misc/cache/instance/lv_image_cache.h"

namespace watch::app {
namespace {

constexpr int center = ui::SCREEN_SIZE / 2;
constexpr char kPhotoDir[] = "/littlefs/pictures";
constexpr int64_t kPhotoRotateUs = 30LL * 1000000LL;

lv_point_t offset_at(int degrees, int radius)
{
    return {lv_trigo_sin(degrees) * radius / LV_TRIGO_SIN_MAX,
            -lv_trigo_cos(degrees) * radius / LV_TRIGO_SIN_MAX};
}

uint32_t lerp_hex(uint32_t c0, uint32_t c1, float t)
{
    t = std::clamp(t, 0.0f, 1.0f);
    const int r0 = (c0 >> 16) & 0xFF, g0 = (c0 >> 8) & 0xFF, b0 = c0 & 0xFF;
    const int r1 = (c1 >> 16) & 0xFF, g1 = (c1 >> 8) & 0xFF, b1 = c1 & 0xFF;
    const int r = static_cast<int>(std::lround(r0 + (r1 - r0) * t));
    const int g = static_cast<int>(std::lround(g0 + (g1 - g0) * t));
    const int b = static_cast<int>(std::lround(b0 + (b1 - b0) * t));
    return (static_cast<uint32_t>(r) << 16) | (static_cast<uint32_t>(g) << 8) | static_cast<uint32_t>(b);
}

uint32_t temp_gradient_color(float t)
{
    t = std::clamp(t, 0.0f, 1.0f);
    if (t < 0.35f) return lerp_hex(0x46B8FF, 0x7AE2C8, t / 0.35f);
    if (t < 0.68f) return lerp_hex(0x7AE2C8, 0xF4C860, (t - 0.35f) / 0.33f);
    return lerp_hex(0xF4C860, 0xEA7B34, (t - 0.68f) / 0.32f);
}

void draw_dot(lv_layer_t *layer, float cx, float cy, float r, uint32_t col, lv_opa_t opa = LV_OPA_COVER)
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

void draw_stroke(lv_layer_t *layer, float x1, float y1, float x2, float y2,
                 float w, uint32_t col, lv_opa_t opa = LV_OPA_COVER)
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

std::string temp_digits(const std::string &raw)
{
    size_t i = 0;
    if (i < raw.size() && (raw[i] == '-' || raw[i] == '+')) ++i;
    while (i < raw.size() && ((raw[i] >= '0' && raw[i] <= '9') || raw[i] == '.')) ++i;
    return i > 0 ? raw.substr(0, i) : std::string("--");
}

void draw_minute_track(lv_event_t *event)
{
    lv_area_t area;
    lv_obj_get_coords(lv_event_get_current_target_obj(event), &area);
    lv_draw_line_dsc_t stroke;
    lv_draw_line_dsc_init(&stroke);
    stroke.round_start = stroke.round_end = true;
    for (int i = 0; i < 60; ++i) {
        const bool hour = i % 5 == 0;
        const auto a = offset_at(i * 6, hour ? 202 : 216);
        const auto b = offset_at(i * 6, 224);
        stroke.p1 = lv_point_precise_t{float(area.x1 + center + a.x), float(area.y1 + center + a.y)};
        stroke.p2 = lv_point_precise_t{float(area.x1 + center + b.x), float(area.y1 + center + b.y)};
        stroke.width = hour ? 5 : 2;
        stroke.color = lv_color_hex(i == 0 ? ui::SEMANTIC_WARN : hour ? FOREGROUND : MUTED);
        lv_draw_line(lv_event_get_layer(event), &stroke);
    }
}

struct Hand {
    lv_obj_t *line = nullptr;
    lv_point_precise_t points[2]{};

    void create(lv_obj_t *parent, int width, uint32_t color)
    {
        line = lv_line_create(parent);
        lv_obj_set_style_line_width(line, width, 0);
        lv_obj_set_style_line_rounded(line, true, 0);
        lv_obj_set_style_line_color(line, lv_color_hex(color), 0);
    }

    void move(int degrees, int from, int to)
    {
        const auto a = offset_at(degrees, from);
        const auto b = offset_at(degrees, to);
        const int x = std::min(a.x, b.x);
        const int y = std::min(a.y, b.y);
        lv_obj_set_pos(line, center + x, center + y);
        lv_obj_set_size(line, std::max(a.x, b.x) - x + 1, std::max(a.y, b.y) - y + 1);
        points[0] = {float(a.x - x), float(a.y - y)};
        points[1] = {float(b.x - x), float(b.y - y)};
        lv_line_set_points(line, points, 2);
    }
};

// --- Async Photo Standby Decoder (reads /littlefs/pictures directly, PSRAM buffer freed when inactive) ---

using PsramBuf = std::unique_ptr<uint8_t, decltype(&free)>;

PsramBuf alloc_psram(size_t size)
{
    return {ui::allocate_graphics_psram(size, "standby photo"), free};
}

bool supported_photo(const char *name)
{
    const char *dot = std::strrchr(name, '.');
    return dot && (!strcasecmp(dot, ".jpg") || !strcasecmp(dot, ".jpeg") || !strcasecmp(dot, ".png"));
}

struct StandbyPhotoJob {
    std::atomic<bool> done{false};
    std::atomic<bool> cancelled{false};
    uint32_t revision = 0;
    std::string preferred_name;
    std::string after_name;
    std::string loaded_name;
    bool has_any = false;
    bool preferred_missing = false;
    uint32_t width = 0;
    uint32_t height = 0;
    PsramBuf pixels{nullptr, free};

    bool decode_jpeg(FILE *f, size_t size)
    {
        auto in = alloc_psram(size);
        if (!in || std::fread(in.get(), 1, size, f) != size) return false;
        jpeg_dec_config_t cfg = DEFAULT_JPEG_DEC_CONFIG();
        cfg.output_type = JPEG_PIXEL_FORMAT_RGB565_LE;
        jpeg_dec_handle_t dec{};
        if (jpeg_dec_open(&cfg, &dec) != JPEG_ERR_OK) return false;
        jpeg_dec_io_t io{};
        io.inbuf = in.get();
        io.inbuf_len = static_cast<int>(size);
        jpeg_dec_header_info_t hdr{};
        int out_bytes = 0;
        bool ok = jpeg_dec_parse_header(dec, &io, &hdr) == JPEG_ERR_OK &&
                  hdr.width > 0 && hdr.height > 0 &&
                  hdr.width <= 2048 && hdr.height <= 2048 &&
                  hdr.width * hdr.height <= 512 * 512 &&
                  jpeg_dec_get_outbuf_len(dec, &out_bytes) == JPEG_ERR_OK &&
                  out_bytes == static_cast<int>(hdr.width * hdr.height * 2);
        if (ok) {
            width = hdr.width;
            height = hdr.height;
            pixels = alloc_psram(static_cast<size_t>(out_bytes));
            io.outbuf = pixels.get();
            ok = pixels && jpeg_dec_process(dec, &io) == JPEG_ERR_OK;
        }
        jpeg_dec_close(dec);
        return ok;
    }

    bool decode_png(FILE *f)
    {
        png_image png{};
        png.version = PNG_IMAGE_VERSION;
        bool ok = png_image_begin_read_from_stdio(&png, f) &&
                  png.width > 0 && png.height > 0 &&
                  png.width <= 2048 && png.height <= 2048 &&
                  png.width * png.height <= 512 * 512;
        if (ok) {
            width = png.width;
            height = png.height;
            png.format = PNG_FORMAT_RGB;
            pixels = alloc_psram(PNG_IMAGE_SIZE(png));
            const png_color bg{};
            ok = pixels && png_image_finish_read(&png, &bg, pixels.get(), 0, nullptr);
        }
        png_image_free(&png);
        if (ok) {
            auto *out = reinterpret_cast<uint16_t *>(pixels.get());
            for (size_t i = 0; i < static_cast<size_t>(width) * height; ++i) {
                const auto *rgb = pixels.get() + 3 * i;
                out[i] = static_cast<uint16_t>((rgb[0] & 0xF8) << 8) |
                         static_cast<uint16_t>((rgb[1] & 0xFC) << 3) |
                         static_cast<uint16_t>(rgb[2] >> 3);
            }
        }
        return ok;
    }

    void run()
    {
        std::unique_ptr<DIR, decltype(&closedir)> dir(opendir(kPhotoDir), closedir);
        if (!dir) return;
        std::string first, next;
        bool matched_preferred = false;
        while (!cancelled.load()) {
            auto *ent = readdir(dir.get());
            if (!ent) break;
            if (ent->d_name[0] == '.' || !supported_photo(ent->d_name) || ent->d_type == DT_DIR) continue;
            if (ent->d_type != DT_REG) {
                struct stat st{};
                if (stat((std::string(kPhotoDir) + "/" + ent->d_name).c_str(), &st) || !S_ISREG(st.st_mode)) continue;
            }
            const std::string_view name(ent->d_name);
            if (first.empty() || name < first) first = name;
            if (!after_name.empty() && name > after_name && (next.empty() || name < next)) next = name;
            if (name == preferred_name) matched_preferred = true;
        }
        dir.reset();
        if (cancelled.load()) return;
        has_any = !first.empty();
        preferred_missing = !preferred_name.empty() && !matched_preferred;
        if (!has_any || preferred_missing) return;
        loaded_name = matched_preferred ? std::move(preferred_name) : (next.empty() ? std::move(first) : std::move(next));
        const std::string full = std::string(kPhotoDir) + "/" + loaded_name;
        std::unique_ptr<FILE, decltype(&fclose)> f(std::fopen(full.c_str(), "rb"), fclose);
        if (!f || std::fseek(f.get(), 0, SEEK_END) != 0) return;
        const long sz = std::ftell(f.get());
        if (sz <= 0 || sz > 1024 * 1024 || std::fseek(f.get(), 0, SEEK_SET) != 0) return;
        const char *dot = std::strrchr(loaded_name.c_str(), '.');
        const bool is_png = dot && !strcasecmp(dot, ".png");
        const bool ok = is_png ? decode_png(f.get()) : decode_jpeg(f.get(), static_cast<size_t>(sz));
        if (!ok || cancelled.load()) {
            pixels.reset();
            width = 0;
            height = 0;
        }
    }
};

// --- Standby Face Widget Handles ---

lv_obj_t *track, *numbers, *hands, *hub, *minutes, *seconds;
Hand hour_hand, minute_hand, second_hand;

// Photo Standby widgets
lv_obj_t *photo_layer = nullptr;
lv_obj_t *photo_img = nullptr;
lv_obj_t *photo_scrim = nullptr;
lv_obj_t *photo_empty_lbl = nullptr;
lv_image_dsc_t photo_dsc{};
std::mutex photo_state_mutex;
std::shared_ptr<StandbyPhotoJob> photo_displayed;
std::shared_ptr<StandbyPhotoJob> photo_pending;
std::string photo_current_name;
uint32_t photo_loaded_rev = 0;
int64_t photo_last_switch_us = 0;
int64_t photo_last_stat_us = 0;

// Weather-backed Standby widgets (weak dependency via weather::cached_summary)
// Cohesive Minimal AMOLED Animated Weather Set: WeatherSplit, TimeWeather, WeatherStandby
weather::Summary standby_weather{};
bool standby_weather_chinese = false;
std::optional<weather::Summary> standby_weather_pending;
int64_t standby_weather_poll_us = 0;
lv_timer_t *weather_anim_timer = nullptr;
float weather_anim_phase = 0.0f;
bool clock_face_visible_now = false;

// 1. Minimal Split (exact reference photo layout: left stacked HH/MM, right anim icon + MM·DD + temp)
constexpr int split_time_x = -93;
constexpr int split_time_row_y = 58;
lv_obj_t *sp_layer = nullptr;
lv_obj_t *sp_hour_lbl = nullptr;
lv_obj_t *sp_min_lbl = nullptr;
lv_obj_t *sp_icon = nullptr;
lv_obj_t *sp_date_lbl = nullptr;
lv_obj_t *sp_temp_lbl = nullptr;

// 2. Minimal Classic (centered anim icon + hero HH:MM + MM·DD · temp + subtle range bar)
lv_obj_t *tw_layer = nullptr;
lv_obj_t *tw_icon = nullptr;
lv_obj_t *tw_date_temp_lbl = nullptr;
lv_obj_t *tw_meta_lbl = nullptr;

// 3. Minimal Weather Focus (top HH:MM · MM·DD + big hero anim icon + huge temp°C + city/stats)
lv_obj_t *ws_layer = nullptr;
lv_obj_t *ws_time_lbl = nullptr;
lv_obj_t *ws_icon = nullptr;
lv_obj_t *ws_temp_row = nullptr;
lv_obj_t *ws_temp_num = nullptr;
lv_obj_t *ws_temp_unit = nullptr;
lv_obj_t *ws_city_lbl = nullptr;
lv_obj_t *ws_stats_lbl = nullptr;
lv_obj_t *ws_empty_lbl = nullptr;

std::string cached_mmdd = "--·--";

ClockFace rendered_face = ClockFace::Count;
int last_tick = -2;

bool is_weather_face(ClockFace f)
{
    return f == ClockFace::WeatherSplit || f == ClockFace::TimeWeather || f == ClockFace::WeatherStandby;
}

void sync_weather_anim_timer()
{
    if (!weather_anim_timer) return;
    const bool run = clock_face_visible_now && is_weather_face(rendered_face);
    if (run) {
        lv_timer_resume(weather_anim_timer);
    } else {
        lv_timer_pause(weather_anim_timer);
    }
}

ClockFace resolve_active_face()
{
    const auto desired = preferences.clock_face.load();
    const auto &available = shell.available_standby_faces;
    return std::ranges::find(available, desired) != available.end() ? desired : BUILTIN_CLOCK_FACES.front();
}

void set_split_time(lv_obj_t *label, const char *digits)
{
    if (std::string_view(digits) == lv_label_get_text(label)) return;

    lv_font_glyph_dsc_t first{}, second{};
    const auto *font = ui::split_clock_font();
    if (lv_font_get_glyph_dsc(font, &first, digits[0], digits[1]) &&
            lv_font_get_glyph_dsc(font, &second, digits[1], 0)) {
        // Tabular advances align the cells. The visible strokes of a narrow digit
        // such as 1 can still shift the perceived center of the pair.
        const int ink_left = std::min<int>(first.ofs_x, first.adv_w + second.ofs_x);
        const int ink_right = std::max<int>(first.ofs_x + first.box_w,
                                            first.adv_w + second.ofs_x + second.box_w);
        const int correction = (first.adv_w + second.adv_w - ink_left - ink_right) / 2;
        lv_obj_set_x(label, split_time_x + correction);
    }
    text_if_changed(label, digits);
}

bool release_standby_photo()
{
    std::unique_lock lock(photo_state_mutex, std::try_to_lock);
    if (!lock.owns_lock()) return false;
    if (photo_img) {
        lv_image_set_src(photo_img, nullptr);
        lv_obj_add_flag(photo_img, LV_OBJ_FLAG_HIDDEN);
    }
    if (photo_displayed) {
        lv_image_cache_drop(&photo_dsc);
        photo_displayed.reset();
    }
    if (photo_pending && photo_pending->done.load()) photo_pending.reset();
    if (photo_pending) photo_pending->cancelled.store(true);
    photo_current_name.clear();
    photo_loaded_rev = 0;
    photo_last_switch_us = 0;
    photo_last_stat_us = 0;
    return !photo_pending && !worker_task_pending(WorkerTask::Standby);
}

void trigger_photo_load(bool advance)
{
    if (photo_pending) return;
    (void)watch::try_app_task([&] {
        auto loading = std::make_shared<StandbyPhotoJob>();
        loading->revision = watch::standby_photo_revision();
        loading->preferred_name = watch::standby_photo();
        if (advance) loading->after_name = photo_current_name;
        auto arg = std::make_unique<std::shared_ptr<StandbyPhotoJob>>(loading);
        if (!start_worker_task(WorkerTask::Standby, "standby_photo", 8192, 3, [](void *p) {
                const std::unique_ptr<std::shared_ptr<StandbyPhotoJob>> job(
                    static_cast<std::shared_ptr<StandbyPhotoJob> *>(p));
                const auto loaded = watch::try_app_task([&] {
                    (*job)->run();
                    return true;
                });
                if (!loaded) (*job)->pixels.reset();
                (*job)->done.store(true);
            }, arg.get())) return false;
        arg.release();
        photo_pending = std::move(loading);
        return true;
    });
}

void poll_standby_photo()
{
    std::unique_lock lock(photo_state_mutex, std::try_to_lock);
    if (!lock.owns_lock()) return;
    const int64_t now = esp_timer_get_time();
    if (photo_pending && photo_pending->done.load()) {
        auto done_job = std::move(photo_pending);
        if (done_job->cancelled.load() || done_job->revision != watch::standby_photo_revision()) return;
        photo_loaded_rev = done_job->revision;
        if (done_job->pixels && done_job->width > 0 && done_job->height > 0) {
            lv_image_cache_drop(&photo_dsc);
            photo_displayed = std::move(done_job);
            photo_current_name = std::move(photo_displayed->loaded_name);
            photo_dsc.header.magic = LV_IMAGE_HEADER_MAGIC;
            photo_dsc.header.cf = LV_COLOR_FORMAT_RGB565;
            photo_dsc.header.flags = 0;
            photo_dsc.header.w = photo_displayed->width;
            photo_dsc.header.h = photo_displayed->height;
            photo_dsc.header.stride = photo_displayed->width * 2;
            photo_dsc.data_size = static_cast<uint32_t>(photo_displayed->width * photo_displayed->height * 2);
            photo_dsc.data = photo_displayed->pixels.get();
            lv_image_set_src(photo_img, &photo_dsc);
            const uint32_t min_dim = std::min(photo_displayed->width, photo_displayed->height);
            lv_image_set_scale(photo_img, std::max(1, static_cast<int>(std::lround(256.0f * ui::SCREEN_SIZE / min_dim))));
            lv_obj_center(photo_img);
            lv_obj_remove_flag(photo_img, LV_OBJ_FLAG_HIDDEN);
            lv_obj_add_flag(photo_empty_lbl, LV_OBJ_FLAG_HIDDEN);
        } else {
            if (photo_displayed) {
                lv_image_set_src(photo_img, nullptr);
                lv_image_cache_drop(&photo_dsc);
                photo_displayed.reset();
            }
            if (!done_job->loaded_name.empty()) {
                photo_current_name = std::move(done_job->loaded_name);
            } else {
                photo_current_name.clear();
            }
            lv_obj_add_flag(photo_img, LV_OBJ_FLAG_HIDDEN);
            const bool missing = done_job->preferred_missing || done_job->has_any;
            text_if_changed(photo_empty_lbl, tr(missing ? words::photo_missing : words::no_standby_photo));
            lv_obj_remove_flag(photo_empty_lbl, LV_OBJ_FLAG_HIDDEN);
        }
        photo_last_switch_us = now;
        photo_last_stat_us = now;
        return;
    }
}

void draw_standby_anim_icon_cb(lv_event_t *event)
{
    auto *obj = lv_event_get_current_target_obj(event);
    auto *layer = lv_event_get_layer(event);
    if (!obj || !layer) return;
    lv_area_t c{};
    lv_obj_get_coords(obj, &c);
    const float cx = (c.x1 + c.x2) * 0.5f;
    const float cy = (c.y1 + c.y2) * 0.5f;
    const float sz = static_cast<float>(lv_obj_get_width(obj)) * 0.86f;
    const std::string_view code = standby_weather.ready && !standby_weather.icon.empty()
                                      ? std::string_view(standby_weather.icon)
                                      : std::string_view("300");
    ui::draw_weather_icon_animated(layer, cx, cy, sz, code, weather_anim_phase);
}

void draw_time_weather_cb(lv_event_t *event)
{
    const auto cur = parse_first_int(standby_weather.temp);
    const auto lo = parse_first_int(standby_weather.temp_min);
    const auto hi = parse_first_int(standby_weather.temp_max);
    if (!standby_weather.ready || !cur || !lo || !hi) return;
    auto *obj = lv_event_get_current_target_obj(event);
    auto *layer = lv_event_get_layer(event);
    lv_area_t coords{};
    lv_obj_get_coords(obj, &coords);
    const float ox = static_cast<float>(coords.x1);
    const float oy = static_cast<float>(coords.y1);

    // Subtle slim horizontal temperature gradient bar centered below metadata (pure AMOLED minimal)
    const float x0 = ox + 161.0f;
    const float x1 = ox + 305.0f;
    const float y = oy + 368.0f;
    constexpr int kSegs = 12;
    const float seg_w = (x1 - x0) / static_cast<float>(kSegs);
    for (int i = 0; i < kSegs; ++i) {
        const float t = (static_cast<float>(i) + 0.5f) / static_cast<float>(kSegs);
        draw_stroke(layer, x0 + static_cast<float>(i) * seg_w, y,
                    x0 + static_cast<float>(i + 1) * seg_w, y, 5.0f, temp_gradient_color(t));
    }
    const float frac = std::clamp(static_cast<float>(*cur - *lo) / static_cast<float>(std::max(1, *hi - *lo)),
                                  0.04f, 0.96f);
    const float dx = x0 + frac * (x1 - x0);
    draw_dot(layer, dx, y, 6.5f, 0x000000);
    draw_dot(layer, dx, y, 4.5f, 0xFFFFFF);
}

void sync_standby_weather(bool force)
{
    const bool chinese = preferences.language == watch::Language::Chinese;
    bool changed = force || standby_weather_chinese != chinese;
    standby_weather_chinese = chinese;
    if (standby_weather_pending) {
        const auto &summary = *standby_weather_pending;
        changed |= summary.generation != standby_weather.generation || summary.ready != standby_weather.ready ||
                   summary.temp_min != standby_weather.temp_min ||
                   summary.temp_max != standby_weather.temp_max;
        standby_weather = std::move(*standby_weather_pending);
        standby_weather_pending.reset();
    }
    if (!changed) return;

    const std::string t_c = standby_weather.ready ? (temp_digits(standby_weather.temp) + "°C") : std::string();
    const auto lo = parse_first_int(standby_weather.temp_min);
    const auto hi = parse_first_int(standby_weather.temp_max);
    const std::string range = lo && hi ? std::to_string(*lo) + "°/" + std::to_string(*hi) + "°" : "";
    const auto append = [](std::string &line, std::string_view text) {
        if (text.empty()) return;
        if (!line.empty()) line += " · ";
        line += text;
    };

    // 1. Minimal Split Standby (reference photo style)
    if (sp_layer) {
        if (standby_weather.ready) {
            lv_obj_set_style_text_font(sp_temp_lbl, ui::ui_font(&lv_font_montserrat_28), LV_PART_MAIN);
            lv_obj_set_style_text_color(sp_temp_lbl, lv_color_hex(0xC8D0D8), LV_PART_MAIN);
            text_if_changed(sp_temp_lbl, t_c);
        } else {
            lv_obj_set_style_text_font(sp_temp_lbl, ui::ui_font(ui::FONT_BODY), LV_PART_MAIN);
            lv_obj_set_style_text_color(sp_temp_lbl, lv_color_hex(MUTED), LV_PART_MAIN);
            text_if_changed(sp_temp_lbl, tr(words::no_weather_info));
        }
        if (sp_icon) lv_obj_invalidate(sp_icon);
    }

    // 2. Minimal Classic Standby (centered time + weather)
    if (tw_layer) {
        if (standby_weather.ready) {
            text_if_changed(tw_date_temp_lbl, cached_mmdd + "   " + t_c);
            std::string meta = standby_weather.city;
            append(meta, standby_weather.condition);
            append(meta, range);
            text_if_changed(tw_meta_lbl, meta);
        } else {
            text_if_changed(tw_date_temp_lbl, cached_mmdd);
            text_if_changed(tw_meta_lbl, tr(words::no_weather_info));
        }
        lv_obj_invalidate(tw_layer);
        if (tw_icon) lv_obj_invalidate(tw_icon);
    }

    // 3. Minimal Weather Focus Standby
    if (ws_layer) {
        if (standby_weather.ready) {
            text_if_changed(ws_temp_num, temp_digits(standby_weather.temp));
            std::string city_line = standby_weather.city;
            append(city_line, standby_weather.condition);
            text_if_changed(ws_city_lbl, city_line);
            std::string stats = range;
            if (!standby_weather.humidity.empty()) {
                append(stats, (chinese ? "湿度 " : "RH ") + standby_weather.humidity);
            }
            text_if_changed(ws_stats_lbl, stats);
            lv_obj_remove_flag(ws_temp_row, LV_OBJ_FLAG_HIDDEN);
            lv_obj_remove_flag(ws_city_lbl, LV_OBJ_FLAG_HIDDEN);
            lv_obj_remove_flag(ws_stats_lbl, LV_OBJ_FLAG_HIDDEN);
            lv_obj_add_flag(ws_empty_lbl, LV_OBJ_FLAG_HIDDEN);
        } else {
            lv_obj_add_flag(ws_temp_row, LV_OBJ_FLAG_HIDDEN);
            lv_obj_add_flag(ws_city_lbl, LV_OBJ_FLAG_HIDDEN);
            lv_obj_add_flag(ws_stats_lbl, LV_OBJ_FLAG_HIDDEN);
            text_if_changed(ws_empty_lbl, tr(words::no_weather_info));
            lv_obj_remove_flag(ws_empty_lbl, LV_OBJ_FLAG_HIDDEN);
        }
        if (ws_icon) lv_obj_invalidate(ws_icon);
    }
}

void apply_layout(ClockFace face)
{
    const bool analog = face == ClockFace::Analog;
    const bool classic = face == ClockFace::Digital;
    const bool orbit = face == ClockFace::Orbit;
    const bool photo_pure = face == ClockFace::PhotoPure;
    const bool photo_clock = face == ClockFace::PhotoStandby;
    const bool photo_any = photo_pure || photo_clock;
    const bool weather_split = face == ClockFace::WeatherSplit;
    const bool time_weather = face == ClockFace::TimeWeather;
    const bool weather_only = face == ClockFace::WeatherStandby;
    const bool weather_any = weather_split || time_weather || weather_only;

    lv_obj_set_flag(track, LV_OBJ_FLAG_HIDDEN, !(analog || orbit));
    lv_obj_set_flag(numbers, LV_OBJ_FLAG_HIDDEN, !analog);
    lv_obj_set_flag(minutes, LV_OBJ_FLAG_HIDDEN, !orbit);
    lv_obj_set_flag(seconds, LV_OBJ_FLAG_HIDDEN, !orbit);
    lv_obj_set_flag(photo_layer, LV_OBJ_FLAG_HIDDEN, !photo_any);
    lv_obj_set_flag(photo_scrim, LV_OBJ_FLAG_HIDDEN, !photo_clock);
    lv_obj_set_flag(sp_layer, LV_OBJ_FLAG_HIDDEN, !weather_split);
    lv_obj_set_flag(tw_layer, LV_OBJ_FLAG_HIDDEN, !time_weather);
    lv_obj_set_flag(ws_layer, LV_OBJ_FLAG_HIDDEN, !weather_only);

    if (!photo_any) {
        release_standby_photo();
    }

    for (auto *widget : {shell.watch_battery_arc, shell.watch_wifi_btn, shell.watch_apps_btn, shell.watch_cue}) {
        lv_obj_set_flag(widget, LV_OBJ_FLAG_HIDDEN, !classic);
    }
    lv_obj_set_flag(shell.power, LV_OBJ_FLAG_HIDDEN, photo_any || weather_any);
    lv_obj_set_flag(shell.date, LV_OBJ_FLAG_HIDDEN, photo_pure || weather_any);

    if (photo_any) {
        lv_obj_align(shell.clock, LV_ALIGN_TOP_MID, 0, 294);
        lv_obj_align(shell.date, LV_ALIGN_TOP_MID, 0, 382);
        lv_obj_align(shell.watch_bg_pill, LV_ALIGN_TOP_MID, 0, 46);
    } else if (weather_split) {
        lv_obj_align(shell.watch_bg_pill, LV_ALIGN_TOP_MID, 0, 40);
    } else if (time_weather) {
        lv_obj_align(shell.watch_bg_pill, LV_ALIGN_TOP_MID, 0, 32);
        lv_obj_align(shell.clock, LV_ALIGN_TOP_MID, 0, 182);
    } else if (weather_only) {
        lv_obj_align(shell.watch_bg_pill, LV_ALIGN_TOP_MID, 0, 404);
    } else {
        lv_obj_align(shell.clock, LV_ALIGN_TOP_MID, 0, classic ? 158 : orbit ? 126 : 183);
        lv_obj_align(shell.date, LV_ALIGN_TOP_MID, 0, classic ? 240 : orbit ? 318 : 273);
        lv_obj_align(shell.power, LV_ALIGN_TOP_MID, 0, classic ? 44 : orbit ? 73 : 112);
        lv_obj_align(shell.watch_bg_pill, LV_ALIGN_TOP_MID, 0, classic ? 92 : orbit ? 358 : 313);
    }

    rendered_face = face;
    last_tick = -2;
    if (weather_any) {
        sync_standby_weather(true);
    }
    sync_weather_anim_timer();
}

} // namespace

bool release_standby_photo_memory()
{
    return release_standby_photo();
}

void prepare_clock_face()
{
    const auto face = resolve_active_face();
    const int64_t now = esp_timer_get_time();
    const bool photo = face == ClockFace::PhotoPure || face == ClockFace::PhotoStandby;
    if (is_weather_face(face) && (face != rendered_face || now - standby_weather_poll_us >= 2'000'000)) {
        standby_weather_poll_us = now;
        standby_weather_pending = weather::cached_summary(
            preferences.language == watch::Language::Chinese, preferences.wifi_connected);
    }
    std::lock_guard lock(photo_state_mutex);
    if (!photo && photo_pending && photo_pending->done.load()) photo_pending.reset();
    if (!photo || photo_pending) return;

    const uint32_t revision = watch::standby_photo_revision();
    bool vanished = false;
    if (now - photo_last_stat_us >= 2'000'000) {
        photo_last_stat_us = now;
        if (!photo_current_name.empty()) {
            struct stat info{};
            const std::string path = std::string(kPhotoDir) + "/" + photo_current_name;
            vanished = stat(path.c_str(), &info) != 0 || !S_ISREG(info.st_mode);
        }
    }
    if (vanished || photo_loaded_rev != revision || (!photo_displayed && photo_last_switch_us == 0)) {
        trigger_photo_load(false);
    } else if (now - photo_last_switch_us >= kPhotoRotateUs && watch::standby_photo().empty()) {
        trigger_photo_load(true);
        photo_last_switch_us = now;
    }
}

void set_clock_face_visible(bool visible)
{
    // The dimmed face pauses animation but still consumes updated weather data.
    if (standby_weather_pending && is_weather_face(rendered_face)) sync_standby_weather(false);
    if (clock_face_visible_now == visible) return;
    clock_face_visible_now = visible;
    sync_weather_anim_timer();
}

void create_clock_dial()
{
    // 1. Photo Standby Layer (behind shell.clock and shell.date)
    photo_layer = pane(shell.home);
    lv_obj_remove_flag(photo_layer, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_set_size(photo_layer, ui::SCREEN_SIZE, ui::SCREEN_SIZE);
    lv_obj_add_flag(photo_layer, LV_OBJ_FLAG_HIDDEN);

    photo_img = lv_image_create(photo_layer);
    lv_obj_remove_flag(photo_img, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_add_flag(photo_img, LV_OBJ_FLAG_HIDDEN);

    // Subtle dark frosted pill behind overlaid clock & date so any photo stays readable
    photo_scrim = pane(photo_layer);
    lv_obj_remove_flag(photo_scrim, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_set_size(photo_scrim, 276, 126);
    lv_obj_align(photo_scrim, LV_ALIGN_TOP_MID, 0, 290);
    lv_obj_set_style_radius(photo_scrim, 38, LV_PART_MAIN);
    lv_obj_set_style_bg_color(photo_scrim, lv_color_hex(0x06080A), LV_PART_MAIN);
    lv_obj_set_style_bg_opa(photo_scrim, LV_OPA_70, LV_PART_MAIN);

    photo_empty_lbl = label(photo_layer, tr(words::no_standby_photo), &lv_font_montserrat_20, MUTED);
    lv_obj_set_width(photo_empty_lbl, 280);
    lv_obj_set_style_text_align(photo_empty_lbl, LV_TEXT_ALIGN_CENTER, LV_PART_MAIN);
    lv_obj_align(photo_empty_lbl, LV_ALIGN_TOP_MID, 0, 176);
    lv_obj_add_flag(photo_empty_lbl, LV_OBJ_FLAG_HIDDEN);

    // 2A. Minimal Split Weather Standby (1:1 reference photo aesthetic: left stacked HH/MM, right anim icon + MM·DD + temp)
    sp_layer = pane(shell.home);
    lv_obj_remove_flag(sp_layer, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_set_size(sp_layer, ui::SCREEN_SIZE, ui::SCREEN_SIZE);
    lv_obj_add_flag(sp_layer, LV_OBJ_FLAG_HIDDEN);

    sp_hour_lbl = label(sp_layer, "--", ui::split_clock_font(), 0xFFFFFF);
    lv_obj_set_width(sp_hour_lbl, 180);
    lv_obj_set_style_text_align(sp_hour_lbl, LV_TEXT_ALIGN_CENTER, LV_PART_MAIN);
    lv_obj_align(sp_hour_lbl, LV_ALIGN_CENTER, split_time_x, -split_time_row_y);

    sp_min_lbl = label(sp_layer, "--", ui::split_clock_font(), 0xFFFFFF);
    lv_obj_set_width(sp_min_lbl, 180);
    lv_obj_set_style_text_align(sp_min_lbl, LV_TEXT_ALIGN_CENTER, LV_PART_MAIN);
    lv_obj_align(sp_min_lbl, LV_ALIGN_CENTER, split_time_x, split_time_row_y);

    sp_icon = pane(sp_layer);
    lv_obj_remove_flag(sp_icon, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_set_size(sp_icon, 116, 116);
    lv_obj_set_pos(sp_icon, 326 - 58, 176 - 58);
    lv_obj_add_event_cb(sp_icon, draw_standby_anim_icon_cb, LV_EVENT_DRAW_MAIN, nullptr);

    sp_date_lbl = label(sp_layer, "--·--", &lv_font_montserrat_28, 0xFFFFFF);
    lv_obj_set_width(sp_date_lbl, 152);
    lv_obj_set_style_text_align(sp_date_lbl, LV_TEXT_ALIGN_CENTER, LV_PART_MAIN);
    lv_obj_set_pos(sp_date_lbl, 250, 248);

    sp_temp_lbl = label(sp_layer, "--°C", &lv_font_montserrat_28, 0xC8D0D8);
    lv_obj_set_width(sp_temp_lbl, 152);
    lv_obj_set_style_text_align(sp_temp_lbl, LV_TEXT_ALIGN_CENTER, LV_PART_MAIN);
    lv_obj_set_pos(sp_temp_lbl, 250, 294);

    // 2B. Minimal Classic Weather Standby (centered anim icon + crisp HH:MM + MM·DD · temp + slim temp bar)
    tw_layer = pane(shell.home);
    lv_obj_remove_flag(tw_layer, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_set_size(tw_layer, ui::SCREEN_SIZE, ui::SCREEN_SIZE);
    lv_obj_add_event_cb(tw_layer, draw_time_weather_cb, LV_EVENT_DRAW_MAIN, nullptr);
    lv_obj_add_flag(tw_layer, LV_OBJ_FLAG_HIDDEN);

    tw_icon = pane(tw_layer);
    lv_obj_remove_flag(tw_icon, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_set_size(tw_icon, 108, 108);
    lv_obj_set_pos(tw_icon, 233 - 54, 110 - 54);
    lv_obj_add_event_cb(tw_icon, draw_standby_anim_icon_cb, LV_EVENT_DRAW_MAIN, nullptr);

    tw_date_temp_lbl = label(tw_layer, "--·--", &lv_font_montserrat_28, 0xE8EEF2);
    lv_obj_set_width(tw_date_temp_lbl, 300);
    lv_obj_set_style_text_align(tw_date_temp_lbl, LV_TEXT_ALIGN_CENTER, LV_PART_MAIN);
    lv_obj_align(tw_date_temp_lbl, LV_ALIGN_TOP_MID, 0, 276);

    tw_meta_lbl = label(tw_layer, "", &lv_font_montserrat_20, 0x8A96A3);
    lv_obj_set_width(tw_meta_lbl, 300);
    lv_obj_set_style_text_align(tw_meta_lbl, LV_TEXT_ALIGN_CENTER, LV_PART_MAIN);
    lv_obj_align(tw_meta_lbl, LV_ALIGN_TOP_MID, 0, 322);

    // 2C. Minimal Weather Focus Standby (top time/date + big hero anim icon + huge temp°C + city/stats)
    ws_layer = pane(shell.home);
    lv_obj_remove_flag(ws_layer, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_set_size(ws_layer, ui::SCREEN_SIZE, ui::SCREEN_SIZE);
    lv_obj_add_flag(ws_layer, LV_OBJ_FLAG_HIDDEN);

    ws_time_lbl = label(ws_layer, "--:--  ·  --·--", &lv_font_montserrat_20, 0x8A96A3);
    lv_obj_set_width(ws_time_lbl, 220);
    lv_obj_set_style_text_align(ws_time_lbl, LV_TEXT_ALIGN_CENTER, LV_PART_MAIN);
    lv_obj_align(ws_time_lbl, LV_ALIGN_TOP_MID, 0, 48);

    ws_icon = pane(ws_layer);
    lv_obj_remove_flag(ws_icon, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_set_size(ws_icon, 126, 126);
    lv_obj_set_pos(ws_icon, 233 - 63, 146 - 63);
    lv_obj_add_event_cb(ws_icon, draw_standby_anim_icon_cb, LV_EVENT_DRAW_MAIN, nullptr);

    ws_temp_row = pane(ws_layer);
    lv_obj_remove_flag(ws_temp_row, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_set_size(ws_temp_row, LV_SIZE_CONTENT, 104);
    lv_obj_set_flex_flow(ws_temp_row, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(ws_temp_row, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_CENTER);
    ws_temp_num = label(ws_temp_row, "--", ui::split_clock_font(), 0xFFFFFF);
    ws_temp_unit = label(ws_temp_row, "°C", &lv_font_montserrat_28, 0xC8D0D8);
    lv_obj_set_style_pad_top(ws_temp_unit, 10, LV_PART_MAIN);
    lv_obj_set_style_pad_left(ws_temp_unit, 4, LV_PART_MAIN);
    lv_obj_align(ws_temp_row, LV_ALIGN_TOP_MID, 8, 218);

    ws_city_lbl = label(ws_layer, "", &lv_font_montserrat_20, 0xD6DFE8);
    lv_obj_set_width(ws_city_lbl, 280);
    lv_obj_set_style_text_align(ws_city_lbl, LV_TEXT_ALIGN_CENTER, LV_PART_MAIN);
    lv_obj_align(ws_city_lbl, LV_ALIGN_TOP_MID, 0, 330);

    ws_stats_lbl = label(ws_layer, "", &lv_font_montserrat_20, 0x8A96A3);
    lv_obj_set_width(ws_stats_lbl, 300);
    lv_obj_set_style_text_align(ws_stats_lbl, LV_TEXT_ALIGN_CENTER, LV_PART_MAIN);
    lv_obj_align(ws_stats_lbl, LV_ALIGN_TOP_MID, 0, 366);

    ws_empty_lbl = label(ws_layer, tr(words::no_weather_info), &lv_font_montserrat_20, MUTED);
    lv_obj_set_width(ws_empty_lbl, 280);
    lv_obj_set_style_text_align(ws_empty_lbl, LV_TEXT_ALIGN_CENTER, LV_PART_MAIN);
    lv_obj_align(ws_empty_lbl, LV_ALIGN_TOP_MID, 0, 260);
    lv_obj_add_flag(ws_empty_lbl, LV_OBJ_FLAG_HIDDEN);

    // Lightweight 15 FPS animation timer for the dynamic weather standby set (auto-paused when hidden/asleep)
    weather_anim_timer = lv_timer_create([](lv_timer_t *) {
        if (!clock_face_visible_now || !is_weather_face(rendered_face)) return;
        weather_anim_phase += 0.018f;
        if (weather_anim_phase >= 1.0f) weather_anim_phase -= 1.0f;
        if (rendered_face == ClockFace::WeatherSplit && sp_icon) {
            lv_obj_invalidate(sp_icon);
        } else if (rendered_face == ClockFace::TimeWeather && tw_icon) {
            lv_obj_invalidate(tw_icon);
        } else if (rendered_face == ClockFace::WeatherStandby && ws_icon) {
            lv_obj_invalidate(ws_icon);
        }
    }, 66, nullptr);
    lv_timer_pause(weather_anim_timer);

    // 4. Classic Time Dial Layers (Analog / Orbit)
    track = pane(shell.home);
    lv_obj_remove_flag(track, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_add_event_cb(track, draw_minute_track, LV_EVENT_DRAW_MAIN, nullptr);
    numbers = pane(track);
    lv_obj_remove_flag(numbers, LV_OBJ_FLAG_CLICKABLE);
    constexpr std::array markers{"12", "3", "6", "9"};
    for (int i = 0; i < 4; ++i) {
        const auto offset = offset_at(90 * i, 175);
        auto *digit = label(numbers, markers[i], &lv_font_montserrat_28, FOREGROUND);
        lv_obj_align(digit, LV_ALIGN_CENTER, offset.x, offset.y);
    }
    hands = pane(track);
    lv_obj_remove_flag(hands, LV_OBJ_FLAG_CLICKABLE);
    hour_hand.create(hands, 11, FOREGROUND);
    minute_hand.create(hands, 6, FOREGROUND);
    second_hand.create(hands, 3, ui::SEMANTIC_WARN);
    hub = rounded_strip(hands, ui::SEMANTIC_WARN);
    lv_obj_set_size(hub, 12, 12);
    lv_obj_center(hub);
    minutes = label(shell.home, "--", ui::hero_font(), ACCENT);
    lv_obj_align(minutes, LV_ALIGN_TOP_MID, 0, 207);
    seconds = label(shell.home, "--", &lv_font_montserrat_28, MUTED);
    lv_obj_align(seconds, LV_ALIGN_CENTER, 103, 0);
}

void update_clock_face(const std::tm *local, const char *time_text)
{
    const auto face = resolve_active_face();
    if (face != rendered_face) apply_layout(face);

    if (face == ClockFace::PhotoPure || face == ClockFace::PhotoStandby) {
        poll_standby_photo();
    }

    const int tick = local ? (local->tm_hour * 60 + local->tm_min) * 60 + local->tm_sec : -1;
    if (tick == last_tick) return;

    const bool analog = face == ClockFace::Analog;
    const bool orbit = face == ClockFace::Orbit;
    const bool photo_pure = face == ClockFace::PhotoPure;
    const bool weather_split = face == ClockFace::WeatherSplit;
    const bool time_weather = face == ClockFace::TimeWeather;
    const bool weather_only = face == ClockFace::WeatherStandby;

    lv_obj_set_flag(hands, LV_OBJ_FLAG_HIDDEN, !local || !(analog || orbit));
    lv_obj_set_flag(shell.clock, LV_OBJ_FLAG_HIDDEN,
                    photo_pure || weather_split || weather_only || (analog && local));

    char mmdd[16] = "--·--";
    if (local) {
        std::snprintf(mmdd, sizeof(mmdd), "%02d·%02d", local->tm_mon + 1, local->tm_mday);
    }
    const bool date_changed = (cached_mmdd != mmdd);
    cached_mmdd = mmdd;

    if (weather_split) {
        char hh[3] = {time_text[0], time_text[1], 0};
        set_split_time(sp_hour_lbl, hh);
        set_split_time(sp_min_lbl, time_text + 3);
        text_if_changed(sp_date_lbl, cached_mmdd);
    } else if (time_weather) {
        text_if_changed(shell.clock, time_text);
        if (date_changed) {
            const std::string t_c = standby_weather.ready ? (temp_digits(standby_weather.temp) + "°C") : std::string();
            text_if_changed(tw_date_temp_lbl, t_c.empty() ? cached_mmdd : (cached_mmdd + "   " + t_c));
        }
    } else if (weather_only) {
        text_if_changed(ws_time_lbl, std::string(time_text) + "  ·  " + cached_mmdd);
    } else if (orbit) {
        char hh[3] = {time_text[0], time_text[1], 0};
        text_if_changed(shell.clock, hh);
        text_if_changed(minutes, time_text + 3);
        char ss[4] = "--";
        if (local) std::strftime(ss, sizeof(ss), "%S", local);
        text_if_changed(seconds, ss);
    } else if (!analog || !local) {
        text_if_changed(shell.clock, time_text);
    }

    if (local && (analog || orbit)) {
        lv_obj_set_flag(hour_hand.line, LV_OBJ_FLAG_HIDDEN, orbit);
        lv_obj_set_flag(minute_hand.line, LV_OBJ_FLAG_HIDDEN, orbit);
        lv_obj_set_flag(hub, LV_OBJ_FLAG_HIDDEN, orbit);
        if (analog && (last_tick < 0 || tick / 60 != last_tick / 60)) {
            hour_hand.move((local->tm_hour % 12) * 30 + local->tm_min / 2, -11, 99);
        }
        if (analog && (last_tick < 0 || tick / 10 != last_tick / 10)) {
            minute_hand.move(local->tm_min * 6 + local->tm_sec / 10, -13, 153);
        }
        second_hand.move(local->tm_sec * 6, orbit ? 199 : -29, orbit ? 225 : 188);
    }
    last_tick = tick;
}

} // namespace watch::app
