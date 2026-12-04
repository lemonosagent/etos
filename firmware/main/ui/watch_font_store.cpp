#include "watch_font_store.hpp"

#include <algorithm>
#include <array>
#include <cerrno>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <memory>
#include <mutex>
#include <string>
#include <sys/stat.h>

#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_lv_adapter.h"

LV_FONT_DECLARE(watch_zh_fallback_20);

namespace watch::fonts {
namespace {

constexpr char TAG[] = "WatchFonts";
constexpr size_t LRU_SLOTS = 128;

struct __attribute__((packed)) WfntHeader {
    char magic[4];
    uint16_t version;
    uint16_t line_height;
    int16_t base_line;
    uint8_t bpp;
    uint8_t reserved;
    uint32_t count;
};
static_assert(sizeof(WfntHeader) == 16);

struct __attribute__((packed)) WfntGlyph {
    uint32_t unicode;
    uint32_t bitmap_off;
    uint16_t bitmap_len;
    uint8_t adv_w;
    uint8_t box_w;
    uint8_t box_h;
    int8_t ofs_x;
    int8_t ofs_y;
    uint8_t pad;
};
static_assert(sizeof(WfntGlyph) == 16);

struct CacheSlot {
    uint32_t gid = 0; // 1-based glyph index (0 = empty)
    uint32_t stamp = 0;
};

struct ExternalFont {
    const char *path = nullptr;
    uint16_t default_line_height = 20;
    int16_t default_base_line = 3;
    uint16_t max_glyph_bytes = 256;

    ExternalFont(const char *p, uint16_t lh, int16_t bl, uint16_t max_bytes)
        : path(p), default_line_height(lh), default_base_line(bl), max_glyph_bytes(max_bytes) { setup_stub(); }

    std::mutex mutex;
    FILE *fp = nullptr;
    WfntGlyph *index = nullptr;
    uint32_t count = 0;
    uint8_t *pool = nullptr;
    std::array<CacheSlot, LRU_SLOTS> slots{};
    uint32_t lru_clock = 0;
    bool loaded = false;
    lv_font_t lv_font{};

    static bool get_glyph_dsc_cb(const lv_font_t *font, lv_font_glyph_dsc_t *dsc_out,
                                 uint32_t unicode_letter, uint32_t /*unicode_letter_next*/)
    {
        if (unicode_letter < 0x80u) {
            return false;
        }
        auto *self = static_cast<ExternalFont *>(const_cast<void *>(font->dsc));
        if (!self || !self->loaded || !self->index || self->count == 0) {
            return false;
        }
        // Binary search in PSRAM-resident sorted glyph index (zero LittleFS I/O).
        uint32_t lo = 0;
        uint32_t hi = self->count;
        while (lo < hi) {
            const uint32_t mid = lo + ((hi - lo) >> 1);
            const uint32_t cp = self->index[mid].unicode;
            if (cp == unicode_letter) {
                const WfntGlyph &g = self->index[mid];
                dsc_out->adv_w = g.adv_w;
                dsc_out->box_w = g.box_w;
                dsc_out->box_h = g.box_h;
                dsc_out->ofs_x = g.ofs_x;
                dsc_out->ofs_y = g.ofs_y;
                dsc_out->stride = 0;
                dsc_out->format = LV_FONT_GLYPH_FORMAT_A2;
                dsc_out->is_placeholder = false;
                dsc_out->gid.index = mid + 1;
                return true;
            }
            if (cp < unicode_letter) {
                lo = mid + 1;
            } else {
                hi = mid;
            }
        }
        return false;
    }

    static const void *get_glyph_bitmap_cb(lv_font_glyph_dsc_t *g_dsc, lv_draw_buf_t *draw_buf)
    {
        const lv_font_t *font = g_dsc->resolved_font;
        auto *self = static_cast<ExternalFont *>(const_cast<void *>(font->dsc));
        const uint32_t gid = g_dsc->gid.index;
        if (!self || !self->loaded || gid == 0 || gid > self->count) {
            return nullptr;
        }
        const WfntGlyph &g = self->index[gid - 1];
        if (g.box_w == 0 || g.box_h == 0 || g_dsc->req_raw_bitmap ||
                !draw_buf || !draw_buf->data) {
            return nullptr;
        }
        const size_t pixel_count = static_cast<size_t>(g.box_w) * g.box_h;
        const uint32_t stride_out = lv_draw_buf_width_to_stride(g.box_w, LV_COLOR_FORMAT_A8);
        if (g.bitmap_len != (pixel_count + 3) / 4 || g.bitmap_len > self->max_glyph_bytes ||
                stride_out < g.box_w || stride_out * g.box_h > draw_buf->data_size) {
            return nullptr;
        }

        std::lock_guard lock(self->mutex);
        const uint32_t now = ++self->lru_clock;
        size_t victim = 0;
        uint32_t oldest = UINT32_MAX;
        const uint8_t *cached = nullptr;
        for (size_t i = 0; i < LRU_SLOTS; ++i) {
            if (self->slots[i].gid == gid) {
                self->slots[i].stamp = now;
                cached = self->pool + i * self->max_glyph_bytes;
                break;
            }
            if (self->slots[i].gid == 0) {
                victim = i;
                oldest = 0;
            } else if (self->slots[i].stamp < oldest) {
                oldest = self->slots[i].stamp;
                victim = i;
            }
        }
        if (!cached) {
            auto *dst = self->pool + victim * self->max_glyph_bytes;
            self->slots[victim] = {};
            if (fseek(self->fp, static_cast<long>(g.bitmap_off), SEEK_SET) != 0 ||
                    fread(dst, 1, g.bitmap_len, self->fp) != g.bitmap_len) {
                return nullptr;
            }
            self->slots[victim] = {gid, now};
            cached = dst;
        }

        static constexpr uint8_t opa2_table[4] = {0x00, 0x55, 0xAA, 0xFF};
        uint8_t *out_row = draw_buf->data;
        uint32_t bit_idx = 0;
        for (uint32_t y = 0; y < g.box_h; ++y) {
            for (uint32_t x = 0; x < g.box_w; ++x) {
                const uint32_t slot = bit_idx & 3u;
                const uint8_t byte = cached[bit_idx >> 2];
                out_row[x] = opa2_table[(byte >> (6u - slot * 2u)) & 0x3u];
                ++bit_idx;
            }
            out_row += stride_out;
        }
        lv_draw_buf_flush_cache(draw_buf, nullptr);
        return draw_buf;
    }

    void setup_stub()
    {
        lv_font.get_glyph_dsc = get_glyph_dsc_cb;
        lv_font.get_glyph_bitmap = get_glyph_bitmap_cb;
        lv_font.line_height = default_line_height;
        lv_font.base_line = default_base_line;
        lv_font.subpx = LV_FONT_SUBPX_NONE;
        lv_font.dsc = this;
        lv_font.fallback = &watch_zh_fallback_20;
    }

    bool load_from(const char *source, bool promote)
    {
        std::unique_ptr<FILE, decltype(&fclose)> file(fopen(source, "rb"), fclose);
        if (!file) return false;
        struct stat info{};
        if (fstat(fileno(file.get()), &info) != 0 || !S_ISREG(info.st_mode) || info.st_size < 0) {
            return false;
        }
        WfntHeader hdr{};
        if (fread(&hdr, 1, sizeof(hdr), file.get()) != sizeof(hdr) ||
                std::memcmp(hdr.magic, "WFNT", 4) != 0 || hdr.version != 1 ||
                hdr.bpp != 2 || hdr.count == 0 || hdr.count > 16384 ||
                hdr.line_height == 0 || hdr.line_height > 255 ||
                hdr.base_line < 0 || hdr.base_line >= hdr.line_height) {
            return false;
        }
        const size_t idx_bytes = static_cast<size_t>(hdr.count) * sizeof(WfntGlyph);
        const size_t bitmap_start = sizeof(hdr) + idx_bytes;
        const auto file_size = static_cast<uint64_t>(info.st_size);
        if (bitmap_start > file_size) return false;

        std::unique_ptr<WfntGlyph, decltype(&heap_caps_free)> idx(static_cast<WfntGlyph *>(
            heap_caps_malloc(idx_bytes, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT)), heap_caps_free);
        if (!idx || fread(idx.get(), 1, idx_bytes, file.get()) != idx_bytes) return false;
        uint32_t previous = 0;
        for (uint32_t i = 0; i < hdr.count; ++i) {
            const auto &glyph = idx.get()[i];
            const size_t bytes = (static_cast<size_t>(glyph.box_w) * glyph.box_h + 3) / 4;
            if (glyph.unicode <= previous || glyph.unicode > 0x10ffff ||
                    glyph.bitmap_len != bytes || bytes > max_glyph_bytes ||
                    glyph.bitmap_off < bitmap_start || glyph.bitmap_off > file_size ||
                    bytes > file_size - glyph.bitmap_off) {
                return false;
            }
            previous = glyph.unicode;
        }

        const size_t pool_bytes = LRU_SLOTS * static_cast<size_t>(max_glyph_bytes);
        std::unique_ptr<uint8_t, decltype(&heap_caps_free)> mem(static_cast<uint8_t *>(
            heap_caps_malloc(pool_bytes, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT)), heap_caps_free);
        if (!mem) return false;

        if (promote) {
            // LittleFS forbids renaming an open file (EBUSY). Close before renaming, then reopen.
            file.reset();
            mkdir("/littlefs/system", 0755);
            mkdir("/littlefs/system/fonts", 0755);
            if (std::rename(source, path) != 0) {
                ESP_LOGW(TAG, "Cannot promote USB font %s -> %s: errno %d", source, path, errno);
                return false;
            }
            file.reset(fopen(path, "rb"));
            if (!file) {
                ESP_LOGW(TAG, "Cannot reopen promoted font %s: errno %d", path, errno);
                return false;
            }
            ESP_LOGI(TAG, "Promoted USB font %s -> %s", source, path);
        }
        if (esp_lv_adapter_lock(1000) != ESP_OK) return false;
        fp = file.release();
        index = idx.release();
        count = hdr.count;
        pool = mem.release();
        slots.fill(CacheSlot{});
        lru_clock = 0;
        lv_font.line_height = hdr.line_height;
        lv_font.base_line = hdr.base_line;
        loaded = true;
        esp_lv_adapter_unlock();
        ESP_LOGI(TAG, "Loaded %s: %lu glyphs (index %u KB, LRU cache %u KB in PSRAM)",
                 path, static_cast<unsigned long>(count),
                 static_cast<unsigned>((idx_bytes + 1023) / 1024),
                 static_cast<unsigned>((pool_bytes + 1023) / 1024));
        return true;
    }

    void load()
    {
        if (loaded) return;
        const std::string usb_path = std::string("/littlefs/usb") + (path + std::strlen("/littlefs"));
        if (load_from(usb_path.c_str(), true) || load_from(path, false)) return;
        ESP_LOGW(TAG, "External font unavailable (using fallback): %s", path);
    }
};

ExternalFont g_zh_20{"/littlefs/system/fonts/watch_zh_20.wfnt", 29, 4, 160};
ExternalFont g_zh_28{"/littlefs/system/fonts/watch_zh_28.wfnt", 41, 6, 288};

} // namespace

void init()
{
    g_zh_20.load();
    g_zh_28.load();
}

const lv_font_t *zh_20()
{
    return &g_zh_20.lv_font;
}

const lv_font_t *zh_28()
{
    return &g_zh_28.lv_font;
}

} // namespace watch::fonts
