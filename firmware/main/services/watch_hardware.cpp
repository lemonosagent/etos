#include "watch_hardware.hpp"
#include "shell_state.hpp"

#include <algorithm>
#include <array>
#include <atomic>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <memory>
#include <deque>
#include <mutex>
#include <string>
#include <string_view>

#include "axp2101_battery.h"
#include "dev_audio_codec.h"
#include "driver/gpio.h"
#include "driver/i2c_master.h"
#include "esp_board_manager.h"
#include "esp_codec_dev.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "esp_attr.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

namespace watch {
namespace service = esp_brookesia::service;
using ValueType = service::FunctionValueType;

std::mutex &audio_board_mutex()
{
    static std::mutex mutex;
    return mutex;
}

namespace {
constexpr char TAG[] = "WatchHW";
constexpr gpio_num_t BOOT_PIN = GPIO_NUM_0;
constexpr gpio_num_t POWER_PIN = GPIO_NUM_3;
constexpr float PI_F = 3.14159265f;

// ---------------------------------------------------------------------------
// QMI8658 6-Axis IMU Driver (shared I2C_NUM_0 bus)
// ---------------------------------------------------------------------------
struct ImuDriver {
    std::mutex mutex;
    i2c_master_dev_handle_t dev = nullptr;
    int64_t next_retry_us = 0;
    float pitch_filt = 0.0f;
    float roll_filt = 0.0f;
    bool has_sample = false;

    bool init_locked()
    {
        if (dev) {
            return true;
        }
        const int64_t now = esp_timer_get_time();
        if (now < next_retry_us) {
            return false;
        }
        auto bus = watch_i2c_bus_handle();
        if (!bus) {
            next_retry_us = now + 200'000;
            ESP_LOGW(TAG, "I2C bus not ready for QMI8658");
            return false;
        }
        for (uint16_t addr : {uint16_t{0x6B}, uint16_t{0x6A}}) {
            if (i2c_master_probe(bus, addr, 40) != ESP_OK) {
                continue;
            }
            i2c_device_config_t cfg{};
            cfg.dev_addr_length = I2C_ADDR_BIT_LEN_7;
            cfg.device_address = addr;
            cfg.scl_speed_hz = 400000;
            i2c_master_dev_handle_t candidate = nullptr;
            if (i2c_master_bus_add_device(bus, &cfg, &candidate) != ESP_OK) {
                continue;
            }
            const uint8_t reg_who = 0x00;
            uint8_t who = 0;
            if (i2c_master_transmit_receive(candidate, &reg_who, 1, &who, 1, 40) == ESP_OK && who == 0x05) {
                auto write = [&](uint8_t reg, uint8_t val) {
                    const uint8_t buf[2]{reg, val};
                    return i2c_master_transmit(candidate, buf, 2, 40) == ESP_OK;
                };
                if (write(0x02, 0x60) && // CTRL1: address auto-increment
                        write(0x03, 0x25) && // CTRL2: Accel +/-8g, 250Hz
                        write(0x04, 0x55) && // CTRL3: Gyro +/-512dps, 250Hz
                        write(0x08, 0x03)) { // CTRL7: Enable Accel + Gyro
                    dev = candidate;
                    ESP_LOGI(TAG, "QMI8658 IMU initialized at 0x%02X", addr);
                    return true;
                }
            }
            i2c_master_bus_rm_device(candidate);
        }
        next_retry_us = now + 1'000'000;
        ESP_LOGW(TAG, "QMI8658 IMU not detected on 0x6B/0x6A");
        return false;
    }

    bool read(float &ax, float &ay, float &az, float &pitch, float &roll, float &tilt)
    {
        std::lock_guard lock(mutex);
        if (!init_locked()) {
            return false;
        }
        const uint8_t reg = 0x35; // AX_L..AZ_H
        uint8_t raw[6]{};
        if (i2c_master_transmit_receive(dev, &reg, 1, raw, sizeof(raw), 40) != ESP_OK) {
            return false;
        }
        const auto s16 = [&](int idx) {
            return static_cast<int16_t>(static_cast<uint16_t>(raw[idx]) | (static_cast<uint16_t>(raw[idx + 1]) << 8));
        };
        ax = s16(0) / 4096.0f;
        ay = s16(2) / 4096.0f;
        az = s16(4) / 4096.0f;
        const float raw_pitch = std::atan2(ax, std::sqrt(ay * ay + az * az)) * (180.0f / PI_F);
        const float raw_roll = std::atan2(ay, std::sqrt(ax * ax + az * az)) * (180.0f / PI_F);
        if (!has_sample) {
            pitch_filt = raw_pitch;
            roll_filt = raw_roll;
            has_sample = true;
        } else {
            pitch_filt += (raw_pitch - pitch_filt) * 0.30f;
            roll_filt += (raw_roll - roll_filt) * 0.30f;
        }
        pitch = pitch_filt;
        roll = roll_filt;
        tilt = std::atan2(std::sqrt(ax * ax + ay * ay), std::fabs(az)) * (180.0f / PI_F);
        return true;
    }
};

// ---------------------------------------------------------------------------
// ES7210 Dual-Mic Spectrum Analyzer (24-band Goertzel DFT)
// ---------------------------------------------------------------------------
struct MicDriver {
    static constexpr int N = 256;
    std::mutex mutex;
    esp_codec_dev_handle_t adc = nullptr;
    int64_t next_retry_us = 0;
    int16_t pcm[N * 2]{};
    float x1[N]{};
    float x2[N]{};

    bool init_locked()
    {
        if (adc) {
            return true;
        }
        const int64_t now = esp_timer_get_time();
        if (now < next_retry_us) {
            return false;
        }
        std::lock_guard board_lock(audio_board_mutex());
        void *handle = nullptr;
        auto res = esp_board_manager_get_device_handle("audio_adc", &handle);
        if (res != ESP_OK && esp_board_manager_init_device_by_name("audio_adc") == ESP_OK) {
            res = esp_board_manager_get_device_handle("audio_adc", &handle);
        }
        if (res == ESP_OK && handle) {
            auto *codec = static_cast<dev_audio_codec_handles_t *>(handle);
            esp_codec_dev_sample_info_t fmt{};
            fmt.sample_rate = 16000;
            fmt.channel = 2;
            fmt.bits_per_sample = 16;
            if (esp_codec_dev_open(codec->codec_dev, &fmt) == ESP_CODEC_DEV_OK) {
                esp_codec_dev_set_in_gain(codec->codec_dev, 37.5f);
                adc = codec->codec_dev;
                ESP_LOGI(TAG, "ES7210 dual-mic ADC ready");
                return true;
            }
        }
        next_retry_us = now + 1'000'000;
        ESP_LOGW(TAG, "ES7210 audio_adc unavailable");
        return false;
    }

    bool sample(int &db1, int &db2, std::array<int, 24> &bars1, std::array<int, 24> &bars2,
                int16_t *mono_out = nullptr)
    {
        std::lock_guard lock(mutex);
        if (!init_locked()) {
            return false;
        }
        if (esp_codec_dev_read(adc, pcm, sizeof(pcm)) != ESP_CODEC_DEV_OK) {
            return false;
        }
        if (mono_out) {
            for (int i = 0; i < N; ++i) {
                mono_out[i] = pcm[i * 2];
            }
        }
        // DC removal + RMS dBFS
        float mean1 = 0.0f, mean2 = 0.0f;
        for (int i = 0; i < N; ++i) {
            mean1 += pcm[i * 2];
            mean2 += pcm[i * 2 + 1];
        }
        mean1 /= N;
        mean2 /= N;

        double sum1 = 0.0, sum2 = 0.0;
        for (int i = 0; i < N; ++i) {
            const float w = 0.5f * (1.0f - std::cos(2.0f * PI_F * i / (N - 1)));
            const float s1 = (pcm[i * 2] - mean1) / 32768.0f;
            const float s2 = (pcm[i * 2 + 1] - mean2) / 32768.0f;
            sum1 += static_cast<double>(s1) * s1;
            sum2 += static_cast<double>(s2) * s2;
            x1[i] = s1 * w;
            x2[i] = s2 * w;
        }
        const auto to_db = [](double mean_sq) {
            const double rms = std::sqrt(mean_sq + 1e-12);
            return std::clamp(static_cast<int>(std::lround(20.0 * std::log10(rms))), -64, 0);
        };
        db1 = to_db(sum1 / N);
        db2 = to_db(sum2 / N);

        // 24 log-spaced center frequencies from 160 Hz to 7000 Hz (fs = 16000 Hz)
        constexpr std::array<int, 24> freqs{
            160, 210, 270, 340, 420, 520, 640, 780,
            950, 1150, 1380, 1650, 1960, 2320, 2720, 3180,
            3680, 4200, 4750, 5300, 5850, 6350, 6750, 7100
        };
        auto goertzel_bar = [&](const float *x, int hz) {
            const float omega = 2.0f * PI_F * static_cast<float>(hz) / 16000.0f;
            const float coeff = 2.0f * std::cos(omega);
            float q0 = 0.0f, q1 = 0.0f, q2 = 0.0f;
            for (int i = 0; i < N; ++i) {
                q0 = coeff * q1 - q2 + x[i];
                q2 = q1;
                q1 = q0;
            }
            const float mag2 = std::max(0.0f, q1 * q1 + q2 * q2 - q1 * q2 * coeff);
            const float mag = std::sqrt(mag2) / (N * 0.25f);
            const float db = 20.0f * std::log10(mag + 1e-6f);
            return std::clamp(static_cast<int>((db + 64.0f) * 100.0f / 58.0f), 4, 100);
        };
        for (size_t b = 0; b < freqs.size(); ++b) {
            bars1[b] = goertzel_bar(x1, freqs[b]);
            bars2[b] = goertzel_bar(x2, freqs[b]);
        }
        return true;
    }
};

// ---------------------------------------------------------------------------
// ES8311 Real-Time Synth Music Player (Zero Flash MP3 Bloat)
// ---------------------------------------------------------------------------
struct SynthTrack {
    const char *title;
    const char *artist;
    int duration_s;
    int step_ms;
    std::array<uint8_t, 16> notes; // MIDI note numbers
};

constexpr std::array<SynthTrack, 4> TRACKS{{
    {"Neon Drift", "ETOS Synth", 36, 260, {60, 64, 67, 71, 72, 71, 67, 64, 57, 60, 64, 67, 69, 67, 64, 60}},
    {"Starlight", "ETOS Synth", 40, 320, {62, 66, 69, 74, 73, 69, 66, 62, 59, 62, 66, 71, 69, 66, 62, 59}},
    {"Rainy Lo-Fi", "ETOS Synth", 44, 380, {53, 57, 60, 64, 65, 64, 60, 57, 55, 59, 62, 65, 67, 65, 62, 59}},
    {"8-Bit Pulse", "ETOS Synth", 32, 180, {64, 67, 71, 76, 74, 71, 67, 64, 60, 64, 67, 72, 71, 67, 64, 60}},
}};

struct Speaker {
    std::mutex mutex;
    std::atomic<VoiceOwner> voice_owner{VoiceOwner::None};
    esp_codec_dev_handle_t dac = nullptr;
    int64_t next_init_attempt_us = 0;

    esp_codec_dev_handle_t ensure_locked()
    {
        if (dac) {
            return dac;
        }
        const int64_t now = esp_timer_get_time();
        if (now < next_init_attempt_us) {
            return nullptr;
        }
        std::lock_guard board_lock(audio_board_mutex());
        void *handle = nullptr;
        auto res = esp_board_manager_get_device_handle("audio_dac", &handle);
        if (res != ESP_OK && esp_board_manager_init_device_by_name("audio_dac") == ESP_OK) {
            res = esp_board_manager_get_device_handle("audio_dac", &handle);
        }
        if (res == ESP_OK && handle) {
            auto *codec = static_cast<dev_audio_codec_handles_t *>(handle);
            esp_codec_dev_sample_info_t fmt{};
            fmt.sample_rate = 16000;
            fmt.channel = 1;
            fmt.bits_per_sample = 16;
            if (esp_codec_dev_open(codec->codec_dev, &fmt) == ESP_CODEC_DEV_OK) {
                dac = codec->codec_dev;
                esp_codec_dev_set_out_vol(dac, std::clamp(app::preferences.volume, 0, 100));
            }
        }
        if (!dac) {
            next_init_attempt_us = now + 1'000'000;
        }
        return dac;
    }

    bool write_locked(int16_t *samples, size_t bytes)
    {
        auto *codec = ensure_locked();
        return codec && esp_codec_dev_write(codec, samples, static_cast<int>(bytes)) == ESP_CODEC_DEV_OK;
    }
} speaker;

struct MusicPlayer {
    std::mutex task_mutex;
    std::mutex state_mutex;
    std::atomic<bool> playing{false};
    std::atomic<bool> timer_chime_playing{false};
    std::atomic<bool> wav_mode{false};
    std::atomic<int> track{0};
    std::atomic<int> elapsed_ms{0};
    std::atomic<int> wav_duration_s{1};
    std::atomic<uint32_t> rev{0};
    std::string wav_path;
    std::string wav_title;
    uint32_t wav_data_offset = 44;
    uint32_t wav_data_bytes = 0;
    uint32_t wav_sample_rate = 16000;
    uint16_t wav_channels = 1;
    TaskHandle_t task = nullptr;

    struct ParsedWav {
        std::string path;
        std::string title;
        uint32_t data_offset = 44;
        uint32_t data_bytes = 0;
        uint32_t sample_rate = 16000;
        uint16_t channels = 1;
        int duration_s = 1;
    };

    static bool parse_wav_file(const std::string &fs_path, std::string_view owner, ParsedWav &out)
    {
        if (!fs_path.starts_with("/littlefs/") ||
                fs_path.find("/../") != std::string::npos || fs_path.ends_with("/..") ||
                fs_path.starts_with("/littlefs/system/") || fs_path.starts_with("/littlefs/usb/")) {
            return false;
        }
        if (fs_path.starts_with("/littlefs/apps/")) {
            const std::string own_res = "/littlefs/apps/" + std::string(owner) + "/res/";
            if (owner.empty() || !fs_path.starts_with(own_res)) {
                return false;
            }
        }
        std::unique_ptr<FILE, decltype(&fclose)> file(fopen(fs_path.c_str(), "rb"), fclose);
        if (!file) return false;
        auto *f = file.get();
        if (fseek(f, 0, SEEK_END) != 0) return false;
        const long file_size = ftell(f);
        uint8_t hdr[12]{};
        if (file_size < static_cast<long>(sizeof(hdr)) || fseek(f, 0, SEEK_SET) != 0 ||
                fread(hdr, 1, sizeof(hdr), f) != sizeof(hdr) ||
                std::memcmp(hdr, "RIFF", 4) != 0 || std::memcmp(hdr + 8, "WAVE", 4) != 0) {
            return false;
        }
        uint32_t riff_size = 0;
        std::memcpy(&riff_size, hdr + 4, sizeof(riff_size));
        const uint64_t riff_end = 8ull + riff_size;
        if (riff_end < sizeof(hdr) || riff_end > static_cast<uint64_t>(file_size)) return false;

        uint16_t audio_fmt = 0, channels = 0, bits = 0;
        uint32_t sr = 0, data_off = 0, data_len = 0;
        bool have_format = false;
        uint64_t offset = sizeof(hdr);
        for (unsigned i = 0; i < 1024 && offset + 8 <= riff_end; ++i) {
            uint8_t chdr[8]{};
            if (fseek(f, static_cast<long>(offset), SEEK_SET) != 0 ||
                    fread(chdr, 1, sizeof(chdr), f) != sizeof(chdr)) return false;
            uint32_t chunk_size = 0;
            std::memcpy(&chunk_size, chdr + 4, sizeof(chunk_size));
            const uint64_t payload = offset + sizeof(chdr);
            offset = payload + chunk_size + (chunk_size & 1u);
            if (offset > riff_end) return false;
            if (!have_format && std::memcmp(chdr, "fmt ", 4) == 0) {
                uint8_t fmtbuf[16]{};
                if (chunk_size < sizeof(fmtbuf) || fread(fmtbuf, 1, sizeof(fmtbuf), f) != sizeof(fmtbuf)) {
                    return false;
                }
                std::memcpy(&audio_fmt, fmtbuf, 2);
                std::memcpy(&channels, fmtbuf + 2, 2);
                std::memcpy(&sr, fmtbuf + 4, 4);
                std::memcpy(&bits, fmtbuf + 14, 2);
                have_format = true;
            } else if (!data_off && std::memcmp(chdr, "data", 4) == 0) {
                data_off = static_cast<uint32_t>(payload);
                data_len = chunk_size;
            }
            if (have_format && data_off) break;
        }
        if (audio_fmt != 1 || (channels != 1 && channels != 2) || bits != 16 ||
                sr < 8000 || sr > 48000 || !data_off || !data_len ||
                data_len % (channels * sizeof(int16_t)) != 0) {
            return false;
        }
        const uint32_t bytes_per_sec = sr * channels * 2u;
        const int dur_s = std::max<int>(1, static_cast<int>((data_len + bytes_per_sec / 2) / bytes_per_sec));
        const auto slash = fs_path.find_last_of('/');
        out.path = fs_path;
        out.title = (slash == std::string::npos) ? fs_path : fs_path.substr(slash + 1);
        out.data_offset = data_off;
        out.data_bytes = data_len;
        out.sample_rate = sr;
        out.channels = channels;
        out.duration_s = dur_s;
        return true;
    }

    void apply_wav_locked(ParsedWav parsed)
    {
        wav_path = std::move(parsed.path);
        wav_title = std::move(parsed.title);
        wav_data_offset = parsed.data_offset;
        wav_data_bytes = parsed.data_bytes;
        wav_sample_rate = parsed.sample_rate;
        wav_channels = parsed.channels;
        wav_duration_s.store(parsed.duration_s, std::memory_order_relaxed);
        wav_mode.store(true, std::memory_order_relaxed);
    }

    std::optional<bool> write_music(uint32_t expected_revision, int16_t *samples, size_t bytes)
    {
        std::lock_guard lock(speaker.mutex);
        if (speaker.voice_owner.load() != VoiceOwner::None || !playing.load() || rev.load() != expected_revision) {
            return std::nullopt;
        }
        return speaker.write_locked(samples, bytes);
    }

    void finish_frame(uint32_t expected_revision, int next_elapsed, bool stop, int next_track = -1)
    {
        std::lock_guard lock(state_mutex);
        if (rev.load() != expected_revision || !playing.load()) return;
        elapsed_ms.store(next_elapsed);
        if (next_track >= 0) track.store(next_track);
        if (stop) playing.store(false);
    }

    static void audio_task(void *arg)
    {
        auto *self = static_cast<MusicPlayer *>(arg);
        constexpr int sr = 16000;
        constexpr int chunk = 320; // 20 ms
        int16_t buf[chunk];
        float phase1 = 0.0f;
        float phase2 = 0.0f;

        std::unique_ptr<FILE, decltype(&fclose)> wav(nullptr, fclose);
        uint32_t wav_revision = 0;
        while (true) {
            if (speaker.voice_owner.load() != VoiceOwner::None) {
                wav.reset();
                vTaskDelay(pdMS_TO_TICKS(20));
                continue;
            }
            if (self->timer_chime_playing.load()) {
                wav.reset();
                constexpr std::array chime_hz{880.0f, 1174.66f, 1318.51f, 0.0f, 880.0f, 1174.66f, 1318.51f};
                bool chime_ok = true;
                for (float hz : chime_hz) {
                    if (!chime_ok) break;
                    float ph = 0.0f;
                    const float dp = 2.0f * PI_F * hz / sr;
                    for (int frame = 0; frame < 6; ++frame) {
                        for (int i = 0; i < chunk; ++i) {
                            const float t = static_cast<float>(frame * chunk + i) / static_cast<float>(6 * chunk);
                            const float env = t < 0.08f ? (t / 0.08f) : std::exp(-3.8f * (t - 0.08f));
                            buf[i] = static_cast<int16_t>(std::sin(ph) * env * 14000.0f);
                            ph += dp;
                            if (ph > 2.0f * PI_F) ph -= 2.0f * PI_F;
                        }
                        std::lock_guard lock(speaker.mutex);
                        chime_ok = self->timer_chime_playing.load() &&
                            speaker.voice_owner.load() == VoiceOwner::None &&
                            speaker.write_locked(buf, sizeof(buf));
                        if (!chime_ok) break;
                    }
                }
                if (!chime_ok) vTaskDelay(pdMS_TO_TICKS(20));
                continue;
            }

            uint32_t cur_rev;
            bool active, use_wav;
            int elapsed, idx;
            std::string path;
            uint32_t data_off = 0, data_len = 0, src_sr = 0;
            uint16_t ch = 0;
            {
                std::lock_guard lock(self->state_mutex);
                active = self->playing.load();
                cur_rev = self->rev.load();
                use_wav = self->wav_mode.load();
                elapsed = self->elapsed_ms.load();
                idx = std::clamp(self->track.load(), 0, static_cast<int>(TRACKS.size()) - 1);
                if (active && use_wav) {
                    if (!wav || cur_rev != wav_revision) path = self->wav_path;
                    data_off = self->wav_data_offset;
                    data_len = self->wav_data_bytes;
                    src_sr = self->wav_sample_rate;
                    ch = self->wav_channels;
                }
            }
            if (!active || !use_wav || cur_rev != wav_revision) wav.reset();
            if (!active) {
                vTaskDelay(pdMS_TO_TICKS(30));
                continue;
            }
            if (use_wav) {
                const uint32_t frame_bytes = static_cast<uint32_t>(ch) * sizeof(int16_t);
                const uint32_t total_frames = data_len / frame_bytes;
                const uint32_t start_frame = static_cast<uint32_t>(
                    (static_cast<uint64_t>(elapsed) * src_sr) / 1000ULL);
                if (start_frame >= total_frames) {
                    self->finish_frame(cur_rev, 0, true);
                    continue;
                }
                if (!wav) {
                    wav.reset(fopen(path.c_str(), "rb"));
                    wav_revision = cur_rev;
                }
                if (!wav || fseek(wav.get(), static_cast<long>(data_off + start_frame * frame_bytes), SEEK_SET) != 0) {
                    self->finish_frame(cur_rev, 0, true);
                    continue;
                }
                const uint32_t need_frames = std::min<uint32_t>(
                    960, std::max<uint32_t>(1, (chunk * src_sr + sr - 1) / sr));
                const uint32_t avail_frames = std::min<uint32_t>(need_frames, total_frames - start_frame);
                static EXT_RAM_BSS_ATTR int16_t raw[960 * 2];
                if (fread(raw, frame_bytes, avail_frames, wav.get()) != avail_frames) {
                    self->finish_frame(cur_rev, 0, true);
                    continue;
                }
                for (int i = 0; i < chunk; ++i) {
                    const size_t src_idx = std::min<size_t>(
                        avail_frames - 1, (static_cast<size_t>(i) * src_sr) / sr);
                    if (ch == 2) {
                        const int32_t l = raw[src_idx * 2];
                        const int32_t r = raw[src_idx * 2 + 1];
                        buf[i] = static_cast<int16_t>((l + r) / 2);
                    } else {
                        buf[i] = raw[src_idx];
                    }
                }
                if (auto result = self->write_music(cur_rev, buf, sizeof(buf))) {
                    self->finish_frame(cur_rev, *result ? elapsed + 20 : elapsed, !*result);
                }
                continue;
            }
            const auto &tr = TRACKS[idx];
            const int step = (elapsed / tr.step_ms) % static_cast<int>(tr.notes.size());
            const int step_pos = elapsed % tr.step_ms;
            const int midi = tr.notes[step];
            const float freq = 440.0f * std::pow(2.0f, (midi - 69) / 12.0f);
            const float bass_freq = freq * 0.5f;
            const float dp1 = 2.0f * PI_F * freq / sr;
            const float dp2 = 2.0f * PI_F * bass_freq / sr;

            for (int i = 0; i < chunk; ++i) {
                const float t = static_cast<float>(step_pos + (i * 20) / chunk) / static_cast<float>(tr.step_ms);
                const float env = t < 0.08f ? (t / 0.08f) : std::exp(-2.6f * (t - 0.08f));
                const float s = (0.65f * std::sin(phase1) + 0.18f * std::sin(phase1 * 2.0f) + 0.25f * std::sin(phase2)) * env;
                buf[i] = static_cast<int16_t>(std::clamp(s * 9500.0f, -28000.0f, 28000.0f));
                phase1 += dp1;
                phase2 += dp2;
                if (phase1 > 2.0f * PI_F) phase1 -= 2.0f * PI_F;
                if (phase2 > 2.0f * PI_F) phase2 -= 2.0f * PI_F;
            }
            if (auto result = self->write_music(cur_rev, buf, sizeof(buf))) {
                if (!*result) {
                    self->finish_frame(cur_rev, elapsed, true);
                } else if (const int next = elapsed + 20; next >= tr.duration_s * 1000) {
                    self->finish_frame(cur_rev, 0, false, (idx + 1) % static_cast<int>(TRACKS.size()));
                } else {
                    self->finish_frame(cur_rev, next, false);
                }
            }
        }
    }

    bool ensure_task()
    {
        std::lock_guard lock(task_mutex);
        if (!task) {
            if (xTaskCreateWithCaps(audio_task, "watch_synth", 6144, this, 4, &task,
                                    MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT) != pdPASS) {
                task = nullptr;
            }
        }
        return task != nullptr;
    }
};


ImuDriver g_imu;
MicDriver g_mic;
MusicPlayer g_music;

std::string str_param(const service::FunctionParameterMap &params, const char *name, std::string_view fallback = {})
{
    if (const auto it = params.find(name); it != params.end()) {
        if (const auto *s = std::get_if<std::string>(&it->second)) {
            return *s;
        }
    }
    return std::string(fallback);
}

int int_param(const service::FunctionParameterMap &params, const char *name, int fallback)
{
    if (const auto it = params.find(name); it != params.end()) {
        if (const auto *d = std::get_if<double>(&it->second); d && std::isfinite(*d) && *d >= -1e9 && *d <= 1e9) {
            return static_cast<int>(std::lround(*d));
        }
    }
    return fallback;
}

} // namespace

bool hw_sample_mic_frame(int16_t *mono_out_256, int &db1, int &db2,
                         std::array<int, 24> &bars1, std::array<int, 24> &bars2)
{
    return g_mic.sample(db1, db2, bars1, bars2, mono_out_256);
}

bool hw_read_mic_pcm_16k(int16_t *mono, size_t samples)
{
    std::lock_guard lock(g_mic.mutex);
    if (!g_mic.init_locked()) return false;
    while (samples > 0) {
        const size_t count = std::min(samples, static_cast<size_t>(MicDriver::N));
        if (esp_codec_dev_read(g_mic.adc, g_mic.pcm, count * 2 * sizeof(int16_t)) != ESP_CODEC_DEV_OK) return false;
        for (size_t i = 0; i < count; ++i) mono[i] = g_mic.pcm[2 * i];
        mono += count;
        samples -= count;
    }
    return true;
}

bool hw_music_playing()
{
    return g_music.playing.load();
}

bool hw_set_speaker_volume(int volume)
{
    std::lock_guard lock(speaker.mutex);
    auto *codec = speaker.ensure_locked();
    return codec && esp_codec_dev_set_out_vol(codec, volume) == ESP_CODEC_DEV_OK;
}

bool hw_set_voice_playback(bool active, VoiceOwner owner)
{
    std::lock_guard lock(speaker.mutex);
    const auto current = speaker.voice_owner.load();
    if (active) {
        if (current != VoiceOwner::None && current != owner) {
            return false;
        }
        speaker.voice_owner.store(owner);
        return true;
    }
    if (current == owner) {
        speaker.voice_owner.store(VoiceOwner::None);
    }
    return true;
}

bool hw_write_dac_pcm_16k(int16_t *samples, size_t sample_count, VoiceOwner owner)
{
    std::lock_guard lock(speaker.mutex);
    return speaker.voice_owner.load() == owner && speaker.write_locked(samples, sample_count * sizeof(int16_t));
}

// ---------------------------------------------------------------------------
// WatchHardwareService
// ---------------------------------------------------------------------------
WatchHardwareService::WatchHardwareService(app::core::System &system)
    : ServiceBase({
        .name = "WatchHardware",
        .description = "Buttons, QMI8658 IMU, ES7210 mic spectrum, ES8311 music synth and NOMI DeepSeek AI pipeline",
        .version = "1.0.1",
    }), system_(system) {}

void hw_stop_music()
{
    {
        std::lock_guard lock(g_music.state_mutex);
        ++g_music.rev;
        g_music.playing.store(false);
    }
    // Drain any DAC write that had already passed the playback revision check.
    std::lock_guard lock(speaker.mutex);
}

void WatchHardwareService::stop_music()
{
    hw_stop_music();
}

bool WatchHardwareService::is_music_playing() const
{
    return hw_music_playing();
}

bool WatchHardwareService::start_timer_chime()
{
    if (g_music.ensure_task()) {
        g_music.timer_chime_playing.store(true);
        return true;
    }
    return false;
}

void WatchHardwareService::stop_timer_chime()
{
    g_music.timer_chime_playing.store(false);
}

std::vector<service::FunctionSchema> WatchHardwareService::get_function_schemas()
{
    return {
        {.name = "ReadButtons", .description = "Read live BOOT and PWR GPIO states",
         .require_scheduler = false, .return_value = service::FunctionReturnSchema{.type = ValueType::Object}},
        {.name = "ReadImu", .description = "Read QMI8658 6-axis accelerometer tilt angles",
         .require_scheduler = true, .return_value = service::FunctionReturnSchema{.type = ValueType::Object}},
        {.name = "ReadMicSpectrum", .description = "Sample ES7210 dual microphones and compute 24-band spectrum",
         .require_scheduler = true, .return_value = service::FunctionReturnSchema{.type = ValueType::Object}},
        {.name = "MusicControl", .description = "Control built-in ES8311 synth or local WAV file music playback",
         .parameters = {{.name = "Action", .type = ValueType::String},
                        {.name = "Track", .type = ValueType::Number, .default_value = -1.0},
                        {.name = "Path", .type = ValueType::String, .default_value = std::string{""}}},
         .require_scheduler = false, .return_value = service::FunctionReturnSchema{.type = ValueType::Object}},
        {.name = "MusicStatus", .description = "Read current track, playback state and progress",
         .require_scheduler = false, .return_value = service::FunctionReturnSchema{.type = ValueType::Object}},
        {.name = "AiGetState", .description = "Read live NOMI AI agent phase, transcript, reply, mood, tool and audio level",
         .require_scheduler = false, .return_value = service::FunctionReturnSchema{.type = ValueType::Object}},
        {.name = "AiStartListening", .description = "Start PSRAM voice recording with energy VAD",
         .parameters = {{.name = "MaxSeconds", .type = ValueType::Number, .default_value = 10.0},
                        {.name = "Automatic", .type = ValueType::Boolean, .default_value = false}},
         .require_scheduler = false, .return_value = service::FunctionReturnSchema{.type = ValueType::Object}},
        {.name = "AiStopListening", .description = "Stop voice recording and trigger DeepSeek ASR -> LLM -> TTS",
         .require_scheduler = false, .return_value = service::FunctionReturnSchema{.type = ValueType::Object}},
        {.name = "AiSendPrompt", .description = "Send a text prompt directly to DeepSeek LLM -> TTS",
         .parameters = {{.name = "Text", .type = ValueType::String, .default_value = std::string{""}},
                        {.name = "Persona", .type = ValueType::String, .default_value = std::string{"enfp"}}},
         .require_scheduler = false, .return_value = service::FunctionReturnSchema{.type = ValueType::Object}},
        {.name = "AiCancel", .description = "Cancel active recording, DeepSeek request and TTS playback",
         .require_scheduler = false, .return_value = service::FunctionReturnSchema{.type = ValueType::Object}},
        {.name = "AiSetConfig", .description = "Configure TTS voice and persona in NVS",
         .parameters = {{.name = "ApiKey", .type = ValueType::String, .default_value = std::string{""}},
                        {.name = "Voice", .type = ValueType::String, .default_value = std::string{""}},
                        {.name = "Persona", .type = ValueType::String, .default_value = std::string{""}}},
         .require_scheduler = false, .return_value = service::FunctionReturnSchema{.type = ValueType::Object}},
    };
}

WatchHardwareService::FunctionHandlerMap WatchHardwareService::get_function_handlers()
{
    return {
        [this](Params &&) { return read_buttons(); },
        [this](Params &&) { return read_imu(); },
        [this](Params &&) { return read_mic_spectrum(); },
        [this](Params &&p) { return music_control(p); },
        [this](Params &&) { return music_status(); },
        [this](Params &&) { return ai_get_state(); },
        [this](Params &&p) { return ai_start_listening(p); },
        [this](Params &&) { return ai_stop_listening(); },
        [this](Params &&p) { return ai_send_prompt(p); },
        [this](Params &&) { return ai_cancel(); },
        [this](Params &&p) { return ai_set_config(p); },
    };
}

WatchHardwareService::Result WatchHardwareService::read_buttons()
{
    const int boot_raw = gpio_get_level(BOOT_PIN);
    const int pwr_raw = gpio_get_level(POWER_PIN);
    return {.success = true, .data = boost::json::object{
        {"boot_raw", boot_raw},
        {"power_raw", pwr_raw},
        {"boot_pressed", boot_raw == 0},
        {"power_pressed", pwr_raw != 0},
    }};
}

WatchHardwareService::Result WatchHardwareService::read_imu()
{
    float ax = 0, ay = 0, az = 1, pitch = 0, roll = 0, tilt = 0;
    const bool ok = g_imu.read(ax, ay, az, pitch, roll, tilt);
    return {.success = true, .data = boost::json::object{
        {"ok", ok},
        {"ax", static_cast<double>(ax)},
        {"ay", static_cast<double>(ay)},
        {"az", static_cast<double>(az)},
        {"pitch", static_cast<double>(pitch)},
        {"roll", static_cast<double>(roll)},
        {"tilt", static_cast<double>(tilt)},
    }};
}

WatchHardwareService::Result WatchHardwareService::read_mic_spectrum()
{
    int db1 = -64, db2 = -64;
    std::array<int, 24> b1{}, b2{};
    bool ok = ai_get_cached_mic_spectrum(db1, db2, b1, b2);
    if (!ok && speaker.voice_owner.load() == VoiceOwner::None) {
        ok = g_mic.sample(db1, db2, b1, b2);
    }
    boost::json::array arr1, arr2;
    for (size_t i = 0; i < b1.size(); ++i) {
        arr1.push_back(b1[i]);
        arr2.push_back(b2[i]);
    }
    return {.success = true, .data = boost::json::object{
        {"ok", ok},
        {"mic1_db", db1},
        {"mic2_db", db2},
        {"bars1", std::move(arr1)},
        {"bars2", std::move(arr2)},
    }};
}

WatchHardwareService::Result WatchHardwareService::music_control(const Params &params)
{
    const auto action = str_param(params, "Action");
    const auto owner = app::runtime_manifest(system_);
    if (owner.empty()) return {.error_message = "A runtime app context is required"};
    const int count = static_cast<int>(TRACKS.size());
    std::optional<MusicPlayer::ParsedWav> parsed_wav;
    if (action == "play_file") {
        const auto path = str_param(params, "Path");
        MusicPlayer::ParsedWav wav{};
        if (!MusicPlayer::parse_wav_file(path, owner, wav)) {
            return {.error_message = "Cannot play WAV file"};
        }
        parsed_wav = std::move(wav);
    }
    {
        std::lock_guard background_lock(app::bg_tasks.mutex);
        std::lock_guard lock(g_music.state_mutex);
        const bool owns_audio = app::bg_tasks.claim && app::bg_tasks.claim->kind == app::BackgroundKind::Audio &&
                                app::bg_tasks.claim->owner == owner;
        const bool toggle_off = action == "toggle" && owns_audio && g_music.playing.load();
        const bool starts_audio = action == "play" || (action == "toggle" && !toggle_off) ||
                                  action == "select" || action == "play_file";
        if (starts_audio && !app::bg_tasks.acquire(owner, app::BackgroundKind::Audio)) {
            return {.error_message = app::background_busy};
        }
        if (!starts_audio && !owns_audio && g_music.playing.load()) {
            return {.error_message = "Audio is owned by another app"};
        }
        const int idx = std::clamp(g_music.track.load(), 0, count - 1);
        if (action == "play") {
            if (!g_music.ensure_task()) {
                if (!g_music.playing.load()) app::bg_tasks.release(owner, app::BackgroundKind::Audio);
                return {.error_message = "Audio playback unavailable"};
            }
            g_music.playing.store(true);
        } else if (action == "pause") {
            ++g_music.rev;
            g_music.playing.store(false);
        } else if (action == "toggle") {
            if (g_music.playing.load()) {
                ++g_music.rev;
                g_music.playing.store(false);
            } else {
                if (!g_music.ensure_task()) {
                    app::bg_tasks.release(owner, app::BackgroundKind::Audio);
                    return {.error_message = "Audio playback unavailable"};
                }
                g_music.playing.store(true);
            }
        } else if (action == "stop") {
            g_music.rev.fetch_add(1, std::memory_order_relaxed);
            g_music.playing.store(false);
            g_music.elapsed_ms.store(0);
        } else if (action == "next") {
            g_music.rev.fetch_add(1, std::memory_order_relaxed);
            g_music.wav_mode.store(false, std::memory_order_relaxed);
            g_music.track.store((idx + 1) % count);
            g_music.elapsed_ms.store(0);
        } else if (action == "prev") {
            g_music.rev.fetch_add(1, std::memory_order_relaxed);
            g_music.wav_mode.store(false, std::memory_order_relaxed);
            g_music.track.store((idx + count - 1) % count);
            g_music.elapsed_ms.store(0);
        } else if (action == "select") {
            const int target = int_param(params, "Track", 0);
            if (target >= 0 && target < count) {
                if (!g_music.ensure_task()) {
                    if (!g_music.playing.load()) app::bg_tasks.release(owner, app::BackgroundKind::Audio);
                    return {.error_message = "Audio playback unavailable"};
                }
                g_music.rev.fetch_add(1, std::memory_order_relaxed);
                g_music.wav_mode.store(false, std::memory_order_relaxed);
                g_music.track.store(target);
                g_music.elapsed_ms.store(0);
                g_music.playing.store(true);
            }
        } else if (action == "play_file") {
            if (!parsed_wav || !g_music.ensure_task()) {
                if (!g_music.playing.load()) app::bg_tasks.release(owner, app::BackgroundKind::Audio);
                return {.error_message = "Cannot play WAV file"};
            }
            g_music.apply_wav_locked(std::move(*parsed_wav));
            ++g_music.rev;
            g_music.elapsed_ms.store(0);
            g_music.playing.store(true);
        }
        if (!g_music.playing.load() && app::bg_tasks.claim &&
                app::bg_tasks.claim->kind == app::BackgroundKind::Audio && app::bg_tasks.claim->owner == owner) {
            app::bg_tasks.audio = {};
            app::bg_tasks.release(owner, app::BackgroundKind::Audio);
        }
    }
    return music_status();
}

WatchHardwareService::Result WatchHardwareService::music_status()
{
    const auto owner = app::runtime_manifest(system_);
    std::lock_guard background_lock(app::bg_tasks.mutex);
    std::lock_guard lock(g_music.state_mutex);
    const int idx = std::clamp(g_music.track.load(), 0, static_cast<int>(TRACKS.size()) - 1);
    const auto &tr = TRACKS[idx];
    const bool is_wav = g_music.wav_mode.load(std::memory_order_relaxed);
    std::string cur_title = tr.title;
    std::string cur_artist = tr.artist;
    std::string cur_path;
    int dur_s = tr.duration_s;
    if (is_wav) {
        cur_title = g_music.wav_title.empty() ? "Audio" : g_music.wav_title;
        cur_artist = "Local WAV";
        cur_path = g_music.wav_path;
        dur_s = g_music.wav_duration_s.load(std::memory_order_relaxed);
    }
    const int elapsed_s = g_music.elapsed_ms.load() / 1000;
    const int pct = dur_s > 0 ? std::clamp(elapsed_s * 100 / dur_s, 0, 100) : 0;
    boost::json::array list;
    for (const auto &t : TRACKS) {
        list.push_back(boost::json::object{
            {"title", t.title}, {"artist", t.artist}, {"duration", t.duration_s},
        });
    }
    return {.success = true, .data = boost::json::object{
        {"playing", g_music.playing.load() &&
            (!app::bg_tasks.claim || owner.empty() || app::bg_tasks.claim->owner == owner)},
        {"wav_mode", is_wav},
        {"file_path", cur_path},
        {"track", idx},
        {"title", cur_title},
        {"artist", cur_artist},
        {"elapsed", elapsed_s},
        {"duration", dur_s},
        {"percent", pct},
        {"tracks", std::move(list)},
    }};
}


} // namespace watch
