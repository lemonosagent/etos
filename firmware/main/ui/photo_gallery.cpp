#include "photo_gallery.hpp"
#include "app_failure.hpp"
#include "graphics_psram.hpp"
#include "locale.hpp"
#include "worker_task.hpp"
#include "settings.hpp"
#include "watch_ui.hpp"
#include "esp_heap_caps.h"
#include "esp_jpeg_dec.h"
#include "esp_log.h"
#include "png.h"
#include "src/misc/cache/instance/lv_image_cache.h"

#include <algorithm>
#include <atomic>
#include <cerrno>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <dirent.h>
#include <strings.h>
#include <sys/stat.h>

namespace watch {
namespace {
constexpr char directory[] = "/littlefs/pictures";
constexpr char tag[] = "PhotoGallery";
constexpr uint32_t max_side = 512;
enum class PhotoError { None, Read, Unsupported, Memory };

using Buffer = std::unique_ptr<uint8_t, decltype(&free)>;
Buffer buffer(size_t size)
{
    return {ui::allocate_graphics_psram(size, "photo gallery"), free};
}

bool supported(const char *name)
{
    const char *suffix = strrchr(name, '.');
    return suffix && (!strcasecmp(suffix, ".jpg") || !strcasecmp(suffix, ".jpeg") || !strcasecmp(suffix, ".png"));
}

bool fits(uint32_t w, uint32_t h)
{
    return w && h && w <= max_side && h <= max_side;
}
}

struct PhotoLoad {
    std::atomic<bool> done{false}, cancelled{false};
    std::string current, name;
    int direction = 0;
    size_t count = 0, position = 0;
    PhotoError error = PhotoError::None;
    uint32_t width = 0, height = 0;
    Buffer pixels{nullptr, free};

    void select()
    {
        const std::unique_ptr<DIR, decltype(&closedir)> dir(opendir(directory), closedir);
        if (!dir) {
            if (errno != ENOENT) error = PhotoError::Read;
            return;
        }
        // Keep only the lexical neighbors and endpoints, regardless of album size.
        std::string first, last, neighbor;
        size_t before = 0;
        bool equal = false;
        while (!cancelled.load()) {
            errno = 0;
            auto *entry = readdir(dir.get());
            if (!entry) {
                if (errno != 0) error = PhotoError::Read;
                break;
            }
            if (entry->d_name[0] == '.' || !supported(entry->d_name) || entry->d_type == DT_DIR) continue;
            if (entry->d_type != DT_REG) {
                struct stat st{};
                if (stat((std::string(directory) + "/" + entry->d_name).c_str(), &st) || !S_ISREG(st.st_mode)) continue;
            }
            const std::string_view n(entry->d_name);
            if (first.empty() || n < first) first = n;
            if (last.empty() || n > last) last = n;
            if (n < current) ++before;
            if (n == current) equal = true;
            if (direction > 0 && n > current && (neighbor.empty() || n < neighbor)) neighbor = n;
            if (direction < 0 && n < current && (neighbor.empty() || n > neighbor)) neighbor = n;
            ++count;
        }
        if (!neighbor.empty()) {
            name = std::move(neighbor);
            position = direction < 0 ? before : before + equal + 1;
        } else if (direction == 0 && equal) {
            name = current;
            position = before + 1;
        } else {
            name = direction < 0 ? last : first;
            position = direction < 0 ? count : 1;
        }
    }

    PhotoError decode_jpeg(uint8_t *input, int size, jpeg_resolution_t scale = {})
    {
        jpeg_dec_config_t cfg = DEFAULT_JPEG_DEC_CONFIG();
        cfg.output_type = JPEG_PIXEL_FORMAT_RGB565_LE;
        cfg.scale = scale;
        jpeg_dec_handle_t handle{};
        const auto opened = jpeg_dec_open(&cfg, &handle);
        if (opened != JPEG_ERR_OK) return opened == JPEG_ERR_NO_MEM ? PhotoError::Memory : PhotoError::Unsupported;
        const std::unique_ptr<void, decltype(&jpeg_dec_close)> decoder(handle, jpeg_dec_close);
        jpeg_dec_io_t io{};
        io.inbuf = input;
        io.inbuf_len = size;
        jpeg_dec_header_info_t header{};
        const auto parsed = jpeg_dec_parse_header(handle, &io, &header);
        if (parsed != JPEG_ERR_OK) return parsed == JPEG_ERR_NO_MEM ? PhotoError::Memory : PhotoError::Unsupported;
        width = scale.width ? scale.width : header.width;
        height = scale.height ? scale.height : header.height;
        int bytes = 0;
        if (!fits(width, height) || jpeg_dec_get_outbuf_len(handle, &bytes) != JPEG_ERR_OK ||
                bytes != static_cast<int>(width * height * 2))
            return PhotoError::Unsupported;
        pixels = buffer(bytes);
        if (!pixels) return PhotoError::Memory;
        io.outbuf = pixels.get();
        const auto decoded = jpeg_dec_process(handle, &io);
        if (decoded == JPEG_ERR_OK) return PhotoError::None;
        pixels.reset();
        return decoded == JPEG_ERR_NO_MEM ? PhotoError::Memory : PhotoError::Unsupported;
    }

    PhotoError jpeg(FILE *file, size_t size)
    {
        auto input = buffer(size);
        if (!input) return PhotoError::Memory;
        if (fread(input.get(), 1, size, file) != size || cancelled.load()) return PhotoError::Read;
        const auto result = decode_jpeg(input.get(), size);
        if (result != PhotoError::Memory || std::min(width, height) < 16 || cancelled.load()) return result;

        // The JPEG decoder requires scaled dimensions to be multiples of eight.
        const jpeg_resolution_t half{static_cast<uint16_t>(width / 16 * 8),
                                     static_cast<uint16_t>(height / 16 * 8)};
        const auto preview = decode_jpeg(input.get(), size, half);
        if (preview != PhotoError::None) return PhotoError::Memory;
        ESP_LOGI(tag, "Using %lux%lu JPEG preview", static_cast<unsigned long>(width), static_cast<unsigned long>(height));
        return preview;
    }

    PhotoError png_rows(png_structp decoder, png_infop info, FILE *file)
    {
        png_init_io(decoder, file);
        png_read_info(decoder, info);
        const auto source_width = png_get_image_width(decoder, info);
        const auto source_height = png_get_image_height(decoder, info);
        if (!fits(source_width, source_height)) return PhotoError::Unsupported;

        width = source_width;
        height = source_height;
        uint32_t step = 1;
        pixels = buffer(width * height * 2);
        if (!pixels) {
            step = 2;
            width = (width + 1) / step;
            height = (height + 1) / step;
            pixels = buffer(width * height * 2);
            if (!pixels) return PhotoError::Memory;
            ESP_LOGI(tag, "Using %lux%lu PNG preview", static_cast<unsigned long>(width), static_cast<unsigned long>(height));
        }

        png_set_expand(decoder);
        png_set_gray_to_rgb(decoder);
        png_set_scale_16(decoder);
        // Match libpng's simplified reader for untagged 16-bit images.
        if (png_get_bit_depth(decoder, info) == 16) {
            png_set_alpha_mode(decoder, PNG_ALPHA_PNG, PNG_GAMMA_LINEAR);
        } else {
            png_set_alpha_mode(decoder, PNG_ALPHA_PNG, PNG_DEFAULT_sRGB);
        }
        const png_color_16 black{};
        png_set_background(decoder, &black, PNG_BACKGROUND_GAMMA_SCREEN, 0, 1);
        const int passes = png_set_interlace_handling(decoder);
        png_read_update_info(decoder, info);
        if (png_get_rowbytes(decoder, info) != source_width * 3) return PhotoError::Unsupported;

        uint8_t row[max_side * 3]{};
        auto *output = reinterpret_cast<uint16_t *>(pixels.get());
        for (int pass = 0; pass < passes; ++pass) {
            for (uint32_t y = 0; y < source_height; ++y) {
                if (cancelled.load()) return PhotoError::Read;
                png_read_row(decoder, row, nullptr);
                if (y % step || (passes > 1 && !PNG_ROW_IN_INTERLACE_PASS(y, pass))) continue;
                for (uint32_t x = 0; x < source_width; x += step) {
                    if (passes > 1 && !PNG_COL_IN_INTERLACE_PASS(x, pass)) continue;
                    const auto *rgb = row + 3 * x;
                    output[y / step * width + x / step] =
                        (uint16_t(rgb[0] & 0xf8) << 8) | (uint16_t(rgb[1] & 0xfc) << 3) | (rgb[2] >> 3);
                }
            }
        }
        png_read_end(decoder, nullptr);
        return PhotoError::None;
    }

    PhotoError png(FILE *file)
    {
        auto *decoder = png_create_read_struct(PNG_LIBPNG_VER_STRING, nullptr, nullptr, nullptr);
        if (!decoder) return PhotoError::Memory;
        auto *info = png_create_info_struct(decoder);
        PhotoError result = PhotoError::Memory;
        if (info) {
            // libpng reports malformed input via longjmp. The row reader has no local RAII objects.
            if (setjmp(png_jmpbuf(decoder)) == 0) result = png_rows(decoder, info, file);
            else result = PhotoError::Unsupported;
        }
        png_destroy_read_struct(&decoder, &info, nullptr);
        return result;
    }

    void run()
    {
        select();
        if (cancelled.load() || name.empty() || error != PhotoError::None) return;
        const auto path = std::string(directory) + "/" + name;
        std::unique_ptr<FILE, decltype(&fclose)> file(fopen(path.c_str(), "rb"), fclose);
        error = PhotoError::Read;
        if (!file || fseek(file.get(), 0, SEEK_END)) return;
        const long size = ftell(file.get());
        if (size < 0 || fseek(file.get(), 0, SEEK_SET)) return;
        if (size == 0 || size > 512 * 1024) {
            error = PhotoError::Unsupported;
            return;
        }
        const bool is_png = !strcasecmp(strrchr(name.c_str(), '.'), ".png");
        error = is_png ? png(file.get()) : jpeg(file.get(), size);
        if (error != PhotoError::None) {
            pixels.reset();
        } else {
            ESP_LOGI(tag, "Decoded %s at %lux%lu", is_png ? "PNG" : "JPEG",
                static_cast<unsigned long>(width), static_cast<unsigned long>(height));
        }
    }
};

PhotoGallery::PhotoGallery(lv_obj_t *parent, bool chinese) : language_(chinese ? Language::Chinese : Language::English)
{
    root_ = ui::pane(parent);
    lv_obj_add_flag(root_, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_add_event_cb(root_, [](lv_event_t *event) {
        auto *self = static_cast<PhotoGallery *>(lv_event_get_user_data(event));
        self->root_ = nullptr;
        if (self->loading_) self->loading_->cancelled.store(true);
    }, LV_EVENT_DELETE, this);
    image_ = lv_image_create(root_);
    lv_obj_center(image_);
    lv_obj_add_event_cb(root_, [](lv_event_t *e) {
        auto *self = static_cast<PhotoGallery *>(lv_event_get_user_data(e));
        if (self->displayed_ && self->displayed_->pixels) self->show_controls(!self->controls_visible_);
    }, LV_EVENT_SHORT_CLICKED, this);

    caption_pill_ = ui::pane(root_);
    lv_obj_remove_flag(caption_pill_, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_set_style_radius(caption_pill_, LV_RADIUS_CIRCLE, LV_PART_MAIN);
    lv_obj_set_style_bg_color(caption_pill_, lv_color_hex(0x080B0E), LV_PART_MAIN);
    lv_obj_set_style_bg_opa(caption_pill_, LV_OPA_70, LV_PART_MAIN);
    lv_obj_set_style_pad_hor(caption_pill_, 14, LV_PART_MAIN);
    lv_obj_set_style_pad_ver(caption_pill_, 4, LV_PART_MAIN);
    lv_obj_align(caption_pill_, LV_ALIGN_TOP_MID, 0, 44);

    caption_ = ui::label(caption_pill_, "", ui::FONT_BODY, ui::FG_PRIMARY);
    lv_label_set_long_mode(caption_, LV_LABEL_LONG_DOT);
    lv_obj_set_style_text_align(caption_, LV_TEXT_ALIGN_CENTER, 0);
    lv_obj_center(caption_);

    message_ = ui::label(root_, "", ui::FONT_BODY, ui::FG_MUTED);
    lv_obj_set_width(message_, 312);
    lv_obj_set_style_text_align(message_, LV_TEXT_ALIGN_CENTER, 0);
    lv_obj_center(message_);

    // Pill button to pin the current photo as the default Standby photo
    set_default_ = lv_button_create(root_);
    lv_obj_remove_style_all(set_default_);
    lv_obj_set_size(set_default_, 188, 40);
    lv_obj_align(set_default_, LV_ALIGN_TOP_MID, 0, 294);
    lv_obj_set_style_radius(set_default_, LV_RADIUS_CIRCLE, LV_PART_MAIN);
    lv_obj_set_style_bg_opa(set_default_, LV_OPA_80, LV_PART_MAIN);
    lv_obj_set_style_opa(set_default_, LV_OPA_70, LV_STATE_PRESSED);
    set_default_label_ = ui::label(set_default_, "", ui::FONT_BODY, ui::ACCENT_PRIMARY);
    lv_obj_center(set_default_label_);
    lv_obj_add_event_cb(set_default_, [](lv_event_t *e) {
        auto *self = static_cast<PhotoGallery *>(lv_event_get_user_data(e));
        if (!self->current_.empty()) {
            watch::set_standby_photo(self->current_);
            self->update_standby_button();
        }
    }, LV_EVENT_SHORT_CLICKED, this);

    auto control = [&](int x, const char *icon) {
        auto *btn = ui::circle_button(root_, 58, icon, &lv_font_montserrat_28, ui::SURFACE_1, ui::FG_PRIMARY, ui::STROKE_SUBTLE, 1);
        lv_obj_set_style_bg_opa(btn, LV_OPA_80, LV_PART_MAIN);
        lv_obj_align(btn, LV_ALIGN_TOP_MID, x, 350);
        return btn;
    };
    previous_ = control(-74, LV_SYMBOL_LEFT);
    upload_ = control(0, LV_SYMBOL_UPLOAD);
    next_ = control(74, LV_SYMBOL_RIGHT);
    for (auto *btn : {previous_, next_}) {
        lv_obj_add_event_cb(btn, [](lv_event_t *e) {
            auto *self = static_cast<PhotoGallery *>(lv_event_get_user_data(e));
            self->request(lv_event_get_current_target_obj(e) == self->previous_ ? -1 : 1);
        }, LV_EVENT_SHORT_CLICKED, this);
    }
    current_ = watch::standby_photo();
    request(0);
}

PhotoGallery::~PhotoGallery()
{
    if (loading_) loading_->cancelled.store(true);
    if (root_) lv_obj_delete(root_);
    lv_image_cache_drop(&descriptor_);
}

bool PhotoGallery::load_work_pending()
{
    return worker_task_pending(WorkerTask::Gallery);
}

void PhotoGallery::update_standby_button()
{
    const bool has_photo = displayed_ && displayed_->pixels && !current_.empty();
    if (!root_) return;
    lv_obj_set_flag(set_default_, LV_OBJ_FLAG_HIDDEN, !controls_visible_ || !has_photo);
    if (!has_photo) return;
    const bool is_default = (watch::standby_photo() == current_);
    if (is_default) {
        lv_obj_set_style_bg_color(set_default_, lv_color_hex(ui::ACCENT_PRIMARY), LV_PART_MAIN);
        lv_obj_set_style_bg_opa(set_default_, LV_OPA_COVER, LV_PART_MAIN);
        lv_obj_set_style_border_width(set_default_, 0, LV_PART_MAIN);
        lv_obj_set_style_text_color(set_default_label_, lv_color_hex(ui::BG_CANVAS), LV_PART_MAIN);
        char txt[64];
        snprintf(txt, sizeof(txt), "%s %s", LV_SYMBOL_OK, text::photos_default.get(language_));
        lv_label_set_text(set_default_label_, txt);
    } else {
        lv_obj_set_style_bg_color(set_default_, lv_color_hex(0x0E1316), LV_PART_MAIN);
        lv_obj_set_style_bg_opa(set_default_, LV_OPA_80, LV_PART_MAIN);
        lv_obj_set_style_border_width(set_default_, 1, LV_PART_MAIN);
        lv_obj_set_style_border_color(set_default_, lv_color_hex(ui::ACCENT_PRIMARY), LV_PART_MAIN);
        lv_obj_set_style_text_color(set_default_label_, lv_color_hex(ui::ACCENT_PRIMARY), LV_PART_MAIN);
        lv_label_set_text(set_default_label_, text::photos_set_default.get(language_));
    }
}

void PhotoGallery::set_caption(const char *text)
{
    const auto *font = ui::ui_font(ui::FONT_BODY);
    lv_point_t size{};
    lv_text_get_size(&size, text, font, 0, 0, 240, LV_TEXT_FLAG_NONE);
    const int32_t line_height = lv_font_get_line_height(font);
    const int32_t width = std::clamp<int32_t>(size.x + 2, 72, 240);
    const int32_t height = std::clamp<int32_t>(size.y, line_height, 2 * line_height);
    lv_obj_set_size(caption_pill_, width + 28, height + 12);
    lv_obj_set_size(caption_, width, height);
    lv_label_set_text(caption_, text);
}

void PhotoGallery::show_controls(bool show)
{
    if (!root_) return;
    controls_visible_ = show;
    lv_obj_set_flag(caption_pill_, LV_OBJ_FLAG_HIDDEN, !show);
    lv_obj_set_flag(upload_, LV_OBJ_FLAG_HIDDEN, !show);
    for (auto *btn : {previous_, next_}) lv_obj_set_flag(btn, LV_OBJ_FLAG_HIDDEN, !show || count_ < 2);
    update_standby_button();
}

void PhotoGallery::request(int direction)
{
    if (!root_ || loading_) return;
    direction_ = direction;
    pending_ = true;
    lv_image_set_src(image_, nullptr);
    lv_image_cache_drop(&descriptor_);
    displayed_.reset();
    count_ = 0;
    show_controls(true);
    set_caption(language_ == Language::Chinese ? "照片" : "Photos");
    lv_label_set_text(message_, text::photos_loading.get(language_));
}

void PhotoGallery::poll()
{
    if (!root_) return;
    // Only the LVGL thread touches widgets. Even a quick exit and reopen permits one decoder at a time.
    if (pending_ && !load_work_pending()) {
        pending_ = false;
        const auto started = watch::try_app_task([&] {
            auto loading = std::make_shared<PhotoLoad>();
            loading->current = current_;
            loading->direction = direction_;
            auto arg = std::make_unique<std::shared_ptr<PhotoLoad>>(loading);
            if (!start_worker_task(WorkerTask::Gallery, "photo_load", 8192, 3, [](void *p) {
                    const std::unique_ptr<std::shared_ptr<PhotoLoad>> job(static_cast<std::shared_ptr<PhotoLoad> *>(p));
                    const auto loaded = watch::try_app_task([&] {
                        (*job)->run();
                        return true;
                    });
                    if (!loaded) {
                        (*job)->pixels.reset();
                        (*job)->error = loaded.error() == AppTaskFailure::Memory ? PhotoError::Memory : PhotoError::Read;
                    }
                    (*job)->done.store(true);
                }, arg.get())) {
                return false;
            }
            arg.release();
            loading_ = std::move(loading);
            return true;
        });
        if (!started || !*started) {
            show_controls(true);
            lv_label_set_text_static(message_, text::photos_low_memory.get(language_));
        }
    }
    if (!loading_ || !loading_->done.load()) return;
    displayed_ = std::move(loading_);
    const auto &job = *displayed_;
    count_ = job.count;
    current_ = job.name;
    show_controls(true);
    if (!current_.empty()) {
        const auto caption = std::to_string(job.position) + "/" + std::to_string(count_) + "   " + current_;
        set_caption(caption.c_str());
    }
    if (job.pixels) {
        descriptor_.header.magic = LV_IMAGE_HEADER_MAGIC;
        descriptor_.header.cf = LV_COLOR_FORMAT_RGB565;
        descriptor_.header.w = job.width;
        descriptor_.header.h = job.height;
        descriptor_.header.stride = job.width * 2;
        descriptor_.data_size = job.width * job.height * 2;
        descriptor_.data = job.pixels.get();
        lv_image_set_src(image_, &descriptor_);
        // Default full-bleed circular cover preview (fills the entire 466x466 round glass).
        const uint32_t min_dim = std::min(job.width, job.height);
        lv_image_set_scale(image_, std::max(1, static_cast<int>(std::lround(256.0f * ui::SCREEN_SIZE / min_dim))));
        lv_obj_center(image_);
        lv_label_set_text(message_, "");
        update_standby_button();
    } else {
        const Text *message = &text::photos_empty;
        switch (job.error) {
        case PhotoError::Read: message = &text::photos_read_failed; break;
        case PhotoError::Unsupported: message = &text::photos_unsupported; break;
        case PhotoError::Memory: message = &text::photos_low_memory; break;
        case PhotoError::None: break;
        }
        lv_label_set_text(message_, message->get(language_));
    }
}
} // namespace watch
