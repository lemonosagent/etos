#include "badge_player.hpp"
#include "app_failure.hpp"
#include "graphics_psram.hpp"
#include "locale.hpp"
#include "worker_task.hpp"
#include "watch_ui.hpp"

#include <algorithm>
#include <atomic>
#include <cerrno>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <new>
#include <utility>
#include <vector>

#include "esp_heap_caps.h"
#include "esp_jpeg_dec.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "src/misc/cache/instance/lv_image_cache.h"
#include "src/libs/lz4/lz4.h"
#include "zlib.h"

namespace watch {
namespace {
constexpr char tag[] = "BadgePlayer";
constexpr uint32_t side = ui::SCREEN_SIZE;
constexpr uint32_t pixel_bytes = side * side * 2;
constexpr uint32_t preview_side = side / 16 * 8;
constexpr uint32_t band_rows = 32;
constexpr size_t band_count = (side + band_rows - 1) / band_rows;

constexpr uint32_t band_height(size_t index)
{
    return std::min<uint32_t>(band_rows, side - index * band_rows);
}
constexpr uint32_t max_jpeg_bytes = 128 * 1024;
constexpr uint32_t delta_magic = 0x31474442; // BDG1
constexpr uint32_t jpeg_8fps_magic = 0x314a3842; // B8J1
constexpr uint32_t rgb565_8fps_magic = 0x31523842; // B8R1
constexpr uint32_t lz4_8fps_magic = 0x314c3842; // B8L1
constexpr size_t max_rectangles = 16;
constexpr size_t max_delta_bytes = pixel_bytes + 2 + 8 * max_rectangles;
constexpr int64_t frame_period_us = 66'667;
constexpr int64_t fixed_period_us = 125'000;

using Buffer = std::unique_ptr<uint8_t, decltype(&std::free)>;

Buffer allocate(size_t size, ui::PsramUse use = ui::PsramUse::Content)
{
    return {ui::allocate_graphics_psram(size, "badge player", use), std::free};
}

uint32_t read_u32(FILE *file)
{
    uint8_t bytes[4];
    if (fread(bytes, 1, sizeof(bytes), file) != sizeof(bytes)) return 0;
    return uint32_t(bytes[0]) | (uint32_t(bytes[1]) << 8) | (uint32_t(bytes[2]) << 16) | (uint32_t(bytes[3]) << 24);
}

uint16_t read_u16(const uint8_t *data)
{
    return uint16_t(data[0]) | (uint16_t(data[1]) << 8);
}

void set_rgb565_source(lv_obj_t *object, lv_image_dsc_t &image, const uint8_t *pixels,
                       uint32_t height = side, uint32_t width = side)
{
    if (!image.data) {
        image.header.magic = LV_IMAGE_HEADER_MAGIC;
        image.header.cf = LV_COLOR_FORMAT_RGB565;
        image.header.w = width;
        image.header.h = height;
        image.header.stride = width * 2;
        image.data_size = width * height * 2;
        image.data = pixels;
    }
    lv_image_set_src(object, &image);
}

void invalidate_round_image(lv_obj_t *image)
{
    // Each rectangle encloses the glass at every row it covers, including its widest row.
    constexpr std::array<lv_area_t, 7> bands{{
        {114, 0, 351, 31}, {64, 32, 401, 71}, {24, 72, 441, 127}, {0, 128, 465, 337},
        {24, 338, 441, 393}, {64, 394, 401, 433}, {114, 434, 351, 465},
    }};
    lv_area_t origin;
    lv_obj_get_coords(image, &origin);
    for (const auto &band : bands) {
        const lv_area_t area{origin.x1 + band.x1, origin.y1 + band.y1,
                            origin.x1 + band.x2, origin.y1 + band.y2};
        lv_obj_invalidate_area(image, &area);
    }
}
} // namespace

struct BadgeDecode {
    enum class Mode { Waiting, Jpeg, Fixed, Delta };

    struct Frame {
        Buffer pixels{nullptr, std::free};
        uint32_t sequence = 0;
        std::atomic<bool> ready{false};
    };

    struct Rectangle {
        uint16_t x, y, width, height;
        const uint8_t *bytes;
    };

    struct Delta {
        Buffer image{nullptr, std::free};
        Buffer patch{nullptr, std::free};
        std::array<Rectangle, max_rectangles> rectangles{};
        uint16_t rectangle_count = 0;
        uint32_t number = 0;
        std::atomic<bool> ready{false};

        bool read_rectangles(size_t size)
        {
            if (size < 2) return false;
            const uint8_t *data = patch.get();
            rectangle_count = read_u16(data);
            if (rectangle_count > rectangles.size()) return false;
            size_t offset = 2;
            for (uint16_t i = 0; i < rectangle_count; ++i) {
                if (size - offset < 8) return false;
                const auto *header = data + offset;
                Rectangle rect{read_u16(header), read_u16(header + 2), read_u16(header + 4),
                    read_u16(header + 6), header + 8};
                offset += 8;
                const size_t bytes = size_t(rect.width) * rect.height * 2;
                if (!rect.width || !rect.height || rect.x + rect.width > side || rect.y + rect.height > side ||
                        bytes > size - offset) return false;
                rectangles[i] = rect;
                offset += bytes;
            }
            return offset == size;
        }
    };

    explicit BadgeDecode(std::string file_path) : path(std::move(file_path)) {}

    bool fail(const char *step, int detail = 0) const
    {
        ESP_LOGW(tag, "%s: %s (%d), PSRAM free %u, largest block %u", path.c_str(), step, detail,
            static_cast<unsigned>(heap_caps_get_free_size(MALLOC_CAP_SPIRAM)),
            static_cast<unsigned>(heap_caps_get_largest_free_block(MALLOC_CAP_SPIRAM)));
        return false;
    }

    bool run()
    {
        const std::unique_ptr<FILE, decltype(&fclose)> file(fopen(path.c_str(), "rb"), fclose);
        if (!file) return fail("open video", errno);

        const uint32_t header = read_u32(file.get());
        if (header == delta_magic) return run_delta(file.get());
        if (header == rgb565_8fps_magic || header == lz4_8fps_magic)
            return run_rgb565(file.get(), header == lz4_8fps_magic);
        const bool fixed = header == jpeg_8fps_magic;
        count = fixed ? read_u32(file.get()) : header;
        return run_jpeg(file.get(), fixed);
    }

    bool run_delta(FILE *file)
    {
        // BDG1 stores a full RGB565 keyframe followed by compressed rectangle updates,
        // including a final update that returns the image to the keyframe for a seamless loop.
        count = read_u32(file);
        const size_t capacity = read_u32(file);
        if (count < 2 || count > 900 || capacity < 2 || capacity > max_delta_bytes)
            return fail("read delta header");
        delta.image = allocate(pixel_bytes);
        delta.patch = allocate(capacity);
        if (!delta.image || !delta.patch) return fail("allocate delta buffers");

        size_t input_capacity = 0;
        Buffer input{nullptr, std::free};
        auto inflate_record = [&](uint8_t *output, uLongf &length) {
            const size_t compressed = read_u32(file);
            if (!compressed || compressed > compressBound(length)) return false;
            if (compressed > input_capacity) {
                input.reset();
                input = allocate(compressed);
                if (!input) return false;
                input_capacity = compressed;
            }
            return fread(input.get(), 1, compressed, file) == compressed &&
                   uncompress(output, &length, input.get(), compressed) == Z_OK;
        };

        uLongf length = pixel_bytes;
        if (!inflate_record(delta.image.get(), length) || length != pixel_bytes)
            return fail("inflate keyframe");
        const long first_patch = ftell(file);
        if (first_patch < 0) return fail("locate delta records", errno);
        mode.store(Mode::Delta);
        uint32_t number = 1;
        while (!cancelled.load()) {
            if (delta.ready.load()) {
                vTaskDelay(1);
                continue;
            }
            length = capacity;
            if (!inflate_record(delta.patch.get(), length) || !delta.read_rectangles(length))
                return fail("read delta frame", static_cast<int>(number));
            delta.number = number;
            delta.ready.store(true);
            if (number == 0) {
                if (fseek(file, first_patch, SEEK_SET) != 0) return fail("rewind delta video", errno);
                number = 1;
            } else if (++number == count) {
                number = 0;
            }
        }
        return true;
    }

    bool run_rgb565(FILE *file, bool fast)
    {
        // The primary file holds the total frame count. Each LZ4 part has its own packet count.
        count = read_u32(file);
        uint32_t packets_in_part = read_u32(file);
        if (!count || count > 900 || !packets_in_part || packets_in_part > count) return fail("read RGB565 header");
        std::vector<std::unique_ptr<FILE, decltype(&fclose)>> extra;
        FILE *part = file;

        struct Packet { FILE *file; long offset; uint32_t length; };
        std::vector<Packet> packets;
        packets.reserve(count);
        size_t max_length = 0;
        const auto max_packet = fast ? LZ4_compressBound(pixel_bytes) : compressBound(pixel_bytes);
        for (uint32_t i = 0; i < count; ++i) {
            if (!packets_in_part) {
                if (extra.size() >= (fast ? 3u : 1u)) return fail("too many RGB565 parts");
                const std::string next_path = path + "." + std::to_string(extra.size() + 1);
                extra.emplace_back(fopen(next_path.c_str(), "rb"), fclose);
                part = extra.back().get();
                if (!part) return fail("open RGB565 part", errno);
                packets_in_part = fast ? read_u32(part) : count - i;
                if (!packets_in_part || packets_in_part > count - i) return fail("read RGB565 part header");
            }
            const uint32_t length = read_u32(part);
            const long offset = ftell(part);
            if (!length || length > max_packet || offset < 0 || fseek(part, length, SEEK_CUR) != 0)
                return fail("index RGB565 frame", static_cast<int>(i));
            packets.push_back({part, offset, length});
            max_length = std::max<size_t>(max_length, length);
            --packets_in_part;
        }
        if (!allocate_frames()) return fail("allocate RGB565 frames");
        auto input = allocate(max_length);
        if (!input) return fail("allocate RGB565 input");
        allocate_optional_frame();
        ESP_LOGI(tag, "8 fps using %u frame buffers, predecoded RGB565 (%s)", frame_buffers, fast ? "LZ4" : "zlib");
        return queue_frames(Mode::Fixed, [&](uint32_t number, uint8_t *pixels) {
            const auto [stream, offset, length] = packets[number];
            if (fseek(stream, offset, SEEK_SET) != 0 || fread(input.get(), 1, length, stream) != length)
                return fail("read RGB565 frame", static_cast<int>(number));
            if (fast) {
                const int size = LZ4_decompress_safe(reinterpret_cast<const char *>(input.get()),
                    reinterpret_cast<char *>(pixels), length, pixel_bytes);
                if (size != pixel_bytes) return fail("decompress RGB565 frame", static_cast<int>(number));
                return true;
            }
            uLongf size = pixel_bytes;
            if (uncompress(pixels, &size, input.get(), length) != Z_OK || size != pixel_bytes)
                return fail("inflate RGB565 frame", static_cast<int>(number));
            return true;
        });
    }

    bool allocate_frames()
    {
        const size_t bytes = frame_side * frame_side * 2;
        frames[0].pixels = allocate(bytes);
        if (!frames[0].pixels) return false;
        frames[1].pixels = allocate(bytes);
        if (!frames[1].pixels) {
            if (frame_side != side) return false;
            // The codec needs one contiguous frame. LVGL can display the other in bands.
            for (size_t i = 0; i < band_count; ++i) {
                bands.emplace_back(allocate(side * band_height(i) * 2));
                if (!bands.back()) return false;
            }
            frame_buffers = 1;
            ESP_LOGI(tag, "Using banded display buffer");
        }
        return true;
    }

    void allocate_optional_frame()
    {
        const size_t bytes = frame_side * frame_side * 2;
        if (frame_buffers == 2 && heap_caps_get_free_size(MALLOC_CAP_SPIRAM) >= bytes + memory_reserve) {
            frames[2].pixels = allocate(bytes, ui::PsramUse::Cache);
            if (frames[2].pixels) ++frame_buffers;
        }
    }

    bool queue_frames(Mode playback_mode, auto decode_frame)
    {
        mode.store(playback_mode);
        uint32_t sequence = 0;
        while (!cancelled.load()) {
            const auto free_frame = std::ranges::find_if(frames, [](const auto &frame) {
                return frame.pixels && !frame.ready.load();
            });
            if (free_frame == frames.end()) {
                vTaskDelay(1);
                continue;
            }
            sequence = std::max(sequence, first_wanted.load());
            if (!decode_frame(sequence % count, free_frame->pixels.get())) return false;
            free_frame->sequence = sequence++;
            free_frame->ready.store(true);
        }
        return true;
    }

    bool run_jpeg(FILE *file, bool fixed)
    {
        // A little-endian count and length-prefixed baseline JPEG frames follow the optional B8J1 marker.
        if (!count || count > 900) return fail("read frame count", static_cast<int>(count));
        struct Packet { long offset; uint32_t length; };
        std::vector<Packet> packets;
        packets.reserve(count);
        size_t max_length = 0;
        const long start = ftell(file);
        if (start < 0) return fail("locate JPEG records", errno);
        for (uint32_t i = 0; i < count; ++i) {
            const uint32_t length = read_u32(file);
            const long offset = ftell(file);
            if (!length || length > max_jpeg_bytes || offset < 0 || fseek(file, length, SEEK_CUR) != 0)
                return fail("index JPEG frame", static_cast<int>(i));
            packets.push_back({offset, length});
            max_length = std::max<size_t>(max_length, length);
        }
        const long end = ftell(file);
        if (end < start) return fail("locate end of JPEG records", errno);
        if (!allocate_frames()) {
            for (auto &frame : frames) frame.pixels.reset();
            bands.clear();
            frame_side = preview_side;
            if (!allocate_frames()) return fail("allocate JPEG frames");
            ESP_LOGI(tag, "Using %ux%u JPEG playback", static_cast<unsigned>(frame_side), static_cast<unsigned>(frame_side));
        }
        auto input = allocate(max_length);
        if (!input) return fail("allocate JPEG input");
        if (fixed) allocate_optional_frame();

        Buffer staged{nullptr, std::free};
        // Keep small clips in PSRAM so reads from flash do not compete with frame deadlines.
        const auto compressed_size = static_cast<size_t>(end - start);
        if (fixed && compressed_size <= 512 * 1024 &&
                heap_caps_get_free_size(MALLOC_CAP_SPIRAM) >= compressed_size + memory_reserve) {
            staged = allocate(compressed_size, ui::PsramUse::Cache);
            if (staged && (fseek(file, start, SEEK_SET) != 0 ||
                    fread(staged.get(), 1, compressed_size, file) != compressed_size))
                return fail("cache video");
        }

        jpeg_dec_config_t config = DEFAULT_JPEG_DEC_CONFIG();
        config.output_type = JPEG_PIXEL_FORMAT_RGB565_LE;
        if (frame_side != side) config.scale = {preview_side, preview_side};
        jpeg_dec_handle_t handle{};
        if (const auto error = jpeg_dec_open(&config, &handle); error != JPEG_ERR_OK)
            return fail("open JPEG decoder", error);
        const std::unique_ptr<void, decltype(&jpeg_dec_close)> decoder(handle, jpeg_dec_close);
        if (fixed) ESP_LOGI(tag, "8 fps using %u frame buffers, JPEG cache %s", frame_buffers, staged ? "on" : "off");
        return queue_frames(fixed ? Mode::Fixed : Mode::Jpeg, [&](uint32_t number, uint8_t *pixels) {
            const auto [offset, length] = packets[number];
            if (staged) {
                std::memcpy(input.get(), staged.get() + offset - start, length);
            } else if (fseek(file, offset, SEEK_SET) != 0 || fread(input.get(), 1, length, file) != length) {
                return fail("read frame data", static_cast<int>(number));
            }

            jpeg_dec_io_t io{};
            io.inbuf = input.get();
            io.inbuf_len = static_cast<int>(length);
            jpeg_dec_header_info_t header{};
            int bytes = 0;
            if (const auto error = jpeg_dec_parse_header(handle, &io, &header); error != JPEG_ERR_OK)
                return fail("read JPEG header", error);
            if ((frame_side == side && (header.width != side || header.height != side)) ||
                    jpeg_dec_get_outbuf_len(handle, &bytes) != JPEG_ERR_OK ||
                    bytes != static_cast<int>(frame_side * frame_side * 2))
                return fail("check JPEG dimensions", static_cast<int>(number));
            io.outbuf = pixels;
            if (const auto error = jpeg_dec_process(handle, &io); error != JPEG_ERR_OK)
                return fail("decode JPEG frame", error);

            return true;
        });
    }

    const std::string path;
    static constexpr size_t memory_reserve = 80 * 1024;
    std::array<Frame, 3> frames;
    std::vector<Buffer> bands;
    Delta delta;
    uint32_t count = 0;
    uint32_t frame_side = side;
    unsigned frame_buffers = 2;
    std::atomic<uint32_t> first_wanted{0};
    std::atomic<Mode> mode{Mode::Waiting};
    std::atomic<bool> cancelled{false};
    std::atomic<bool> failed{false};
};

BadgePlayer::BadgePlayer(lv_obj_t *parent, std::string path, bool chinese)
    : decode_(std::make_shared<BadgeDecode>(std::move(path))), chinese_(chinese)
{
    parent_ = parent;
    lv_obj_set_style_bg_color(parent, lv_color_black(), 0);
    image_ = lv_image_create(parent);
    lv_obj_center(image_);

    message_ = ui::label(parent, text::badge_loading.get(chinese ? Language::Chinese : Language::English),
        ui::FONT_BODY, ui::FG_MUTED);
    lv_obj_center(message_);
    resume_ = ui::circle_button(parent, 60, LV_SYMBOL_PLAY, &lv_font_montserrat_28,
        ui::SURFACE_1, ui::FG_PRIMARY, ui::STROKE_SUBTLE, 1);
    lv_obj_align(resume_, LV_ALIGN_BOTTOM_MID, 0, -60);
    lv_obj_add_flag(resume_, LV_OBJ_FLAG_HIDDEN);

    const auto tap = [](lv_event_t *event) {
        static_cast<BadgePlayer *>(lv_event_get_user_data(event))->toggle_pause();
    };
    lv_obj_add_event_cb(parent, tap, LV_EVENT_SHORT_CLICKED, this);
    lv_obj_add_event_cb(resume_, tap, LV_EVENT_SHORT_CLICKED, this);
    lv_obj_add_event_cb(parent, [](lv_event_t *event) {
        auto *self = static_cast<BadgePlayer *>(lv_event_get_user_data(event));
        self->parent_ = nullptr;
        self->image_ = nullptr;
        self->message_ = nullptr;
        self->resume_ = nullptr;
        self->display_bands_.clear();
    }, LV_EVENT_DELETE, this);

    timer_ = lv_timer_create([](lv_timer_t *timer) {
        static_cast<BadgePlayer *>(lv_timer_get_user_data(timer))->poll();
    }, 5, this);
    if (!timer_) {
        lv_label_set_text_static(message_, chinese_ ? "内存不足" : "Not enough memory");
        return;
    }
    lv_timer_pause(timer_);
    display_ = lv_obj_get_display(parent);
    lv_display_add_event_cb(display_, count_flush, LV_EVENT_FLUSH_FINISH, this);
}

bool BadgePlayer::decoder_work_pending()
{
    return worker_task_pending(WorkerTask::Badge);
}

BadgePlayer::~BadgePlayer()
{
    decode_->cancelled.store(true);
    if (timer_) lv_timer_delete(timer_);
    if (display_) lv_display_remove_event_cb_with_user_data(display_, count_flush, this);
    if (parent_) {
        lv_obj_remove_event_cb_with_user_data(parent_, nullptr, this);
    }
    if (resume_) {
        lv_obj_remove_event_cb_with_user_data(resume_, nullptr, this);
    }
    for (auto &band : display_bands_) {
        if (band.object) {
            lv_image_set_src(band.object, nullptr);
            lv_image_cache_drop(&band.image);
            lv_obj_delete(band.object);
        }
    }
    if (image_) lv_image_set_src(image_, nullptr);
    for (auto &image : images_) lv_image_cache_drop(&image);
}

bool BadgePlayer::actively_playing() const
{
    return !paused_.load(std::memory_order_relaxed) &&
           (!decode_ || !decode_->failed.load(std::memory_order_relaxed));
}

void BadgePlayer::set_visible(bool visible)
{
    if (visible == visible_) return;
    visible_ = visible;
    deadline_ = loop_started_ = 0;
    if (!timer_) return;
    if (visible && !paused_.load()) lv_timer_resume(timer_);
    else lv_timer_pause(timer_);
}

void BadgePlayer::toggle_pause()
{
    if (!parent_ || !resume_ || !displayed_ || decode_->failed.load()) return;
    const bool now_paused = !paused_.load();
    paused_.store(now_paused);
    deadline_ = loop_started_ = 0;
    lv_obj_set_flag(resume_, LV_OBJ_FLAG_HIDDEN, !now_paused);
    if (visible_ && !now_paused) lv_timer_resume(timer_);
    else lv_timer_pause(timer_);
}

void BadgePlayer::present_bands(const uint8_t *pixels)
{
    if (!image_) return;
    if (display_bands_.empty()) {
        const auto resized = watch::try_app_task([&] {
            display_bands_.resize(band_count); // LVGL retains pointers to these descriptors.
            return true;
        });
        if (!resized) {
            decode_->fail("allocate display bands");
            decode_->failed.store(true);
            return;
        }
        lv_obj_set_size(image_, side, side);
        for (size_t i = 0; i < band_count; ++i) {
            auto &band = display_bands_[i];
            band.object = lv_image_create(image_);
            set_rgb565_source(band.object, band.image, decode_->bands[i].get(), band_height(i));
            lv_obj_set_pos(band.object, 0, i * band_rows);
        }
    }
    for (size_t i = 0; i < display_bands_.size(); ++i) {
        const auto &image = display_bands_[i].image;
        lv_image_cache_drop(&image);
        std::memcpy(decode_->bands[i].get(), pixels, image.data_size);
        pixels += image.data_size;
    }
    invalidate_round_image(image_);
}

bool BadgePlayer::show_frame(uint32_t &number, uint32_t target)
{
    const auto mode = decode_->mode.load();
    if (mode == BadgeDecode::Mode::Waiting) return false;
    if (mode != BadgeDecode::Mode::Delta) {
        const bool fixed = mode == BadgeDecode::Mode::Fixed;
        if (fixed && !displayed_ && std::ranges::count_if(decode_->frames, [](const auto &frame) {
                return frame.ready.load();
            }) < decode_->frame_buffers) return false;
        int next = -1;
        for (int slot = 0; slot < static_cast<int>(decode_->frames.size()); ++slot) {
            auto &frame = decode_->frames[slot];
            if (slot == displayed_slot_ || !frame.ready.load()) continue;
            if (fixed && frame.sequence > target) continue;
            if (next < 0 || (fixed ? frame.sequence > decode_->frames[next].sequence :
                                     frame.sequence < decode_->frames[next].sequence)) next = slot;
        }
        if (next < 0) return false;
        const auto &frame = decode_->frames[next];
        if (fixed) {
            // Keep presenting the newest available image if decoding misses a deadline.
            // Requiring the exact sequence would starve the display when a source is slow.
            decode_->first_wanted.store(target + 1);
            for (int slot = 0; slot < static_cast<int>(decode_->frames.size()); ++slot) {
                auto &older = decode_->frames[slot];
                if (slot != displayed_slot_ && slot != next && older.ready.load() && older.sequence < frame.sequence)
                    older.ready.store(false);
            }
        }
        if (!decode_->bands.empty()) {
            present_bands(frame.pixels.get());
            number = fixed ? frame.sequence : frame.sequence % decode_->count;
            decode_->frames[next].ready.store(false);
            return true;
        }
        if (fixed && displayed_) {
            // Keep the original image data and redraw the round screen, excluding its hidden corners.
            lv_image_cache_drop(&images_[0]);
            images_[0].data = frame.pixels.get();
            if (decode_->frame_side == side) invalidate_round_image(image_);
            else lv_obj_invalidate(image_);
        } else {
            const auto frame_side = decode_->frame_side;
            set_rgb565_source(image_, images_[fixed ? 0 : next], frame.pixels.get(), frame_side, frame_side);
            if (frame_side != side) lv_image_set_scale(image_, (side * 256 + frame_side - 1) / frame_side);
        }
        number = fixed ? frame.sequence : frame.sequence % decode_->count;
        if (displayed_slot_ >= 0) {
            // LVGL copies to its own DMA buffers, so the previous source is free after the swap.
            if (!fixed) lv_image_cache_drop(&images_[displayed_slot_]);
            decode_->frames[displayed_slot_].ready.store(false);
        }
        displayed_slot_ = next;
        return true;
    }

    auto &delta = decode_->delta;
    if (!displayed_) {
        set_rgb565_source(image_, images_[0], delta.image.get());
        number = 0;
        return true;
    }
    if (!delta.ready.load()) return false;

    // Apply updates on the LVGL thread, which also reads the image during rendering.
    auto *pixels = reinterpret_cast<uint16_t *>(delta.image.get());
    lv_area_t image_area;
    lv_obj_get_coords(image_, &image_area);
    for (uint16_t i = 0; i < delta.rectangle_count; ++i) {
        const auto &rect = delta.rectangles[i];
        const uint8_t *low = rect.bytes;
        const uint8_t *high = low + rect.width * rect.height;
        for (uint16_t y = 0; y < rect.height; ++y) {
            auto *row = pixels + (rect.y + y) * side + rect.x;
            for (uint16_t x = 0; x < rect.width; ++x) {
                row[x] ^= uint16_t(*low++) | (uint16_t(*high++) << 8);
            }
        }
        const int32_t x = image_area.x1 + rect.x;
        const int32_t y = image_area.y1 + rect.y;
        const lv_area_t dirty{x, y, x + rect.width - 1, y + rect.height - 1};
        lv_obj_invalidate_area(image_, &dirty);
    }
    number = delta.number;
    delta.ready.store(false);
    return true;
}

void BadgePlayer::count_flush(lv_event_t *event)
{
    auto *player = static_cast<BadgePlayer *>(lv_event_get_user_data(event));
    if (!player->loop_started_) return;
    const auto *area = static_cast<const lv_area_t *>(lv_event_get_param(event));
    player->flushed_pixels_ += lv_area_get_size(area);
    if (lv_display_flush_is_last(player->display_)) ++player->refreshes_;
}

void BadgePlayer::record_loop(uint32_t number, int64_t now)
{
    if (number != 0) return;
    if (loop_started_) {
        const auto coverage = flushed_pixels_ * uint64_t{100} / (decode_->count * side * side);
        ESP_LOGI(tag, "Queued %lu frames to LVGL in %lld ms, %lu refreshes, %u%% of full-screen pixels",
            static_cast<unsigned long>(decode_->count), static_cast<long long>((now - loop_started_) / 1000),
            static_cast<unsigned long>(refreshes_), static_cast<unsigned>(coverage));
    }
    flushed_pixels_ = 0;
    refreshes_ = 0;
    loop_started_ = now;
}

void BadgePlayer::record_fixed_frame(uint32_t sequence, uint32_t source_sequence, int64_t now)
{
    if (loop_started_) {
        const auto gap = static_cast<uint32_t>(now - last_presented_at_);
        smallest_gap_us_ = std::min(smallest_gap_us_, gap);
        largest_gap_us_ = std::max(largest_gap_us_, gap);
        const uint32_t scheduled = sequence - first_sequence_;
        if (scheduled >= decode_->count) {
            ESP_LOGI(tag, "8 fps: %lu/%lu frames in %lld ms, %lu refreshes, gap %lu-%lu ms, draw max %lu ms, %lu missed",
                static_cast<unsigned long>(shown_), static_cast<unsigned long>(scheduled),
                static_cast<long long>((now - loop_started_) / 1000), static_cast<unsigned long>(refreshes_),
                static_cast<unsigned long>(smallest_gap_us_ / 1000), static_cast<unsigned long>(largest_gap_us_ / 1000),
                static_cast<unsigned long>(max_render_us_ / 1000), static_cast<unsigned long>(scheduled - shown_ + stale_));
            loop_started_ = 0;
        }
    }
    if (!loop_started_) {
        loop_started_ = now;
        first_sequence_ = sequence;
        shown_ = stale_ = refreshes_ = flushed_pixels_ = largest_gap_us_ = max_render_us_ = 0;
        smallest_gap_us_ = UINT32_MAX;
    }
    ++shown_;
    if (sequence != source_sequence) ++stale_;
    last_presented_at_ = now;
}

void BadgePlayer::poll()
{
    if (!parent_ || !image_ || !message_) {
        if (timer_) lv_timer_pause(timer_);
        return;
    }
    if (!decode_started_) {
        if (decoder_work_pending()) return;
        decode_started_ = true;
        auto *job = new (std::nothrow) std::shared_ptr<BadgeDecode>(decode_);
        if (!job) {
            decode_->fail("allocate decoder task context");
            decode_->failed.store(true);
        } else if (!start_worker_task(WorkerTask::Badge, "badge_decode", 8192, 3, [](void *arg) {
                const std::unique_ptr<std::shared_ptr<BadgeDecode>> owner(
                    static_cast<std::shared_ptr<BadgeDecode> *>(arg));
                auto decoded = watch::try_app_task([&] { return (*owner)->run(); });
                if (!decoded) (*owner)->fail("decode video");
                if (!decoded || !*decoded) (*owner)->failed.store(true);
            }, job, 0)) {
            delete job;
            decode_->fail("start decoder task");
            decode_->failed.store(true);
        }
    }
    if (decode_->failed.load()) {
        ESP_LOGW(tag, "Could not play %s", decode_->path.c_str());
        lv_label_set_text(message_, text::badge_unavailable.get(chinese_ ? Language::Chinese : Language::English));
        lv_obj_remove_flag(message_, LV_OBJ_FLAG_HIDDEN);
        lv_timer_pause(timer_);
        return;
    }
    const auto now = esp_timer_get_time();
    if (now < deadline_) return;
    const auto mode = decode_->mode.load();
    if (mode == BadgeDecode::Mode::Waiting) return;
    const bool fixed = mode == BadgeDecode::Mode::Fixed;
    const auto skipped = fixed && deadline_ ? static_cast<uint32_t>((now - deadline_) / fixed_period_us) : 0;
    const uint32_t target = next_sequence_ + skipped;
    uint32_t number = 0;
    if (!show_frame(number, target)) return;
    if (!displayed_) {
        displayed_ = true;
        lv_obj_add_flag(message_, LV_OBJ_FLAG_HIDDEN);
    }
    if (fixed) {
        record_fixed_frame(target, number, now);
        next_sequence_ = target + 1;
        deadline_ = deadline_ ? deadline_ + (skipped + int64_t{1}) * fixed_period_us : now + fixed_period_us;
        lv_refr_now(display_);
        max_render_us_ = std::max(max_render_us_, static_cast<uint32_t>(esp_timer_get_time() - now));
        return;
    }
    record_loop(number, now);
    deadline_ = !deadline_ || now >= deadline_ + frame_period_us
        ? now + frame_period_us : deadline_ + frame_period_us;
}

} // namespace watch
