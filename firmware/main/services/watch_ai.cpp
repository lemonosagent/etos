#include "app_config.hpp"
#include "app_failure.hpp"
#include "watch_hardware.hpp"
#include "settings.hpp"
#include "utf8_text.hpp"
#include "worker_task.hpp"

#include <algorithm>
#include <array>
#include <atomic>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <memory>
#include <mutex>
#include <string>
#include <string_view>
#include <vector>

#include "boost/json.hpp"
#include "brookesia/system_core/system.hpp"
#include "esp_crt_bundle.h"
#include "esp_heap_caps.h"
#include "esp_http_client.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "nvs.h"
#include "nvs_flash.h"

namespace watch {
namespace service = esp_brookesia::service;

namespace {
constexpr char TAG[] = "WatchAI";
constexpr int SAMPLE_RATE_REC = 16000;
constexpr int FRAME_SAMPLES = 256; // 16 ms at 16 kHz
constexpr int MAX_REC_SECONDS = 12;
constexpr size_t WAV_HEADER_BYTES = 44;
constexpr size_t MAX_PCM_SAMPLES = SAMPLE_RATE_REC * MAX_REC_SECONDS;
constexpr size_t MAX_WAV_BYTES = WAV_HEADER_BYTES + MAX_PCM_SAMPLES * sizeof(int16_t);
constexpr char ASR_BOUNDARY[] = "----ETOSWatchBoundary7MA4YWxkTrZu0gW";
const std::string ASR_PREFIX = std::string("--") + ASR_BOUNDARY +
    "\r\nContent-Disposition: form-data; name=\"file\"; filename=\"speech.wav\"\r\n"
    "Content-Type: audio/wav\r\n\r\n";
const std::string ASR_SUFFIX = std::string("\r\n--") + ASR_BOUNDARY + "--\r\n";
constexpr size_t PREROLL_FRAMES = 24; // 384 ms circular pre-roll buffer (24 * 256 samples)
constexpr size_t PREROLL_SAMPLES = PREROLL_FRAMES * FRAME_SAMPLES;

enum class AiCmd : uint8_t { None = 0, Record, ProcessVoice, ProcessText };

struct AiEngine {
    std::mutex mutex;
    bool nvs_loaded = false;
    std::string api_key;
    unsigned key_revision = ~0u;
    bool legacy_checked = false;
    std::string voice = "stella";
    std::string persona = "enfp";

    std::string phase = "idle"; // "idle" | "listening" | "thinking" | "speaking" | "error"
    bool voice_active = false;  // true once user speech onset is detected during listening
    bool continuous_mode = true;
    size_t barge_seed_samples = 0;
    std::string mood = "happy";
    std::string tool;
    std::string user_text;
    std::string reply_text;
    std::string raw_reply;
    uint32_t reply_sequence = 0;
    std::string error;
    int audio_level = 0;
    int mic_db = -64;

    // Live cached spectrum while recording so ReadMicSpectrum never contends for I2S
    std::atomic<bool> recording_active{false};
    int cached_db1 = -64;
    int cached_db2 = -64;
    std::array<int, 24> cached_bars1{};
    std::array<int, 24> cached_bars2{};

    // Recording & playback buffers in 8 MiB OPI PSRAM
    uint8_t *recording_storage = nullptr;
    uint8_t *wav_buf = nullptr;
    size_t pcm_samples_recorded = 0;
    int max_record_seconds = 10;

    int16_t *preroll_buf = nullptr;

    std::atomic<uint32_t> cancel_seq{0};
    std::atomic<bool> stop_listen_flag{false};
    AiCmd pending_cmd = AiCmd::None;
    std::string pending_prompt;
    std::string pending_persona = "enfp";
    bool worker_active = false;

    void load_nvs_locked()
    {
        if (!legacy_checked) legacy_checked = app_config::import_nvs_string("watch.app.nomi", "deepseek_token", "watch_prefs", "ds_api_key");
        const auto revision = app_config::revision.load();
        if (key_revision != revision) {
            auto value = app_config::read("watch.app.nomi", "deepseek_token");
            api_key = value ? std::move(*value) : std::string{};
            if (value) key_revision = revision;
        }
        if (nvs_loaded) {
            return;
        }
        nvs_loaded = true;
        nvs_handle_t h{};
        if (nvs_open("watch_prefs", NVS_READONLY, &h) != ESP_OK) {
            return;
        }
        auto read_str = [&](const char *key, std::string &out) {
            size_t len = 0;
            if (nvs_get_str(h, key, nullptr, &len) == ESP_OK && len > 1 && len <= 192) {
                std::string tmp(len, '\0');
                if (nvs_get_str(h, key, tmp.data(), &len) == ESP_OK) {
                    tmp.resize(std::strlen(tmp.c_str()));
                    if (!tmp.empty()) {
                        out = std::move(tmp);
                    }
                }
            }
        };
        read_str("ds_voice", voice);
        read_str("ds_persona", persona);
        nvs_close(h);
    }

    void save_nvs_locked()
    {
        nvs_handle_t h{};
        if (nvs_open("watch_prefs", NVS_READWRITE, &h) != ESP_OK) {
            return;
        }
        nvs_set_str(h, "ds_voice", voice.c_str());
        nvs_set_str(h, "ds_persona", persona.c_str());
        nvs_commit(h);
        nvs_close(h);
    }

    void release_buffers_locked()
    {
        heap_caps_free(recording_storage);
        recording_storage = nullptr;
        heap_caps_free(preroll_buf);
        wav_buf = nullptr;
        preroll_buf = nullptr;
    }

    static void write_wav_header(uint8_t *dst, uint32_t pcm_bytes)
    {
        const uint32_t riff_size = 36 + pcm_bytes;
        const uint32_t sr = SAMPLE_RATE_REC;
        const uint32_t byte_rate = sr * 2;
        const uint16_t block_align = 2;
        const uint16_t bits = 16;
        const uint16_t channels = 1;
        const uint16_t fmt_pcm = 1;
        const uint32_t fmt_chunk_size = 16;

        std::memcpy(dst + 0, "RIFF", 4);
        std::memcpy(dst + 4, &riff_size, 4);
        std::memcpy(dst + 8, "WAVEfmt ", 8);
        std::memcpy(dst + 16, &fmt_chunk_size, 4);
        std::memcpy(dst + 20, &fmt_pcm, 2);
        std::memcpy(dst + 22, &channels, 2);
        std::memcpy(dst + 24, &sr, 4);
        std::memcpy(dst + 28, &byte_rate, 4);
        std::memcpy(dst + 32, &block_align, 2);
        std::memcpy(dst + 34, &bits, 2);
        std::memcpy(dst + 36, "data", 4);
        std::memcpy(dst + 40, &pcm_bytes, 4);
    }

    static void parse_structured_reply(const std::string &raw, std::string &out_mood,
                                       std::string &out_tool, std::string &out_clean)
    {
        out_mood = "happy";
        out_tool.clear();
        std::string work = raw;

        if (const auto mpos = work.find("[mood:"); mpos != std::string::npos) {
            const auto mend = work.find(']', mpos + 6);
            if (mend != std::string::npos) {
                out_mood = work.substr(mpos + 6, mend - (mpos + 6));
                work.erase(mpos, mend - mpos + 1);
            }
        }
        if (const auto tpos = work.find("[tool:"); tpos != std::string::npos) {
            const auto tend = work.find(']', tpos + 6);
            if (tend != std::string::npos) {
                out_tool = work.substr(tpos + 6, tend - (tpos + 6));
                work.erase(tpos, tend - tpos + 1);
            }
        }
        const auto first = work.find_first_not_of(" \t\r\n");
        const auto last = work.find_last_not_of(" \t\r\n");
        out_clean = (first == std::string::npos) ? std::string{} : work.substr(first, last - first + 1);
    }

    bool open_json_request(esp_http_client_handle_t client, const std::string &key,
                           const char *content_type, const uint8_t *body, size_t length, uint32_t seq)
    {
        if (!client || cancel_seq.load() != seq || !wifi_station_online()) return false;
        const std::string auth = "Bearer " + key;
        if (esp_http_client_set_header(client, "Authorization", auth.c_str()) != ESP_OK ||
                esp_http_client_set_header(client, "Content-Type", content_type) != ESP_OK ||
                esp_http_client_open(client, static_cast<int>(length)) != ESP_OK) {
            return false;
        }
        while (length && cancel_seq.load() == seq) {
            const int written = esp_http_client_write(client, reinterpret_cast<const char *>(body),
                                                     static_cast<int>(std::min<size_t>(length, 4096)));
            if (written <= 0) return false;
            length -= static_cast<size_t>(written);
            body += written;
        }
        if (length || cancel_seq.load() != seq || esp_http_client_fetch_headers(client) < 0) return false;
        const int status = esp_http_client_get_status_code(client);
        if (status != 200) ESP_LOGW(TAG, "AI request returned HTTP %d", status);
        return status == 200;
    }

    std::string https_post_buffer(const char *url, const std::string &key, const char *content_type,
                                  const uint8_t *body, size_t length, uint32_t seq, bool &failed)
    {
        esp_http_client_config_t cfg{};
        cfg.url = url;
        cfg.method = HTTP_METHOD_POST;
        cfg.timeout_ms = 8000;
        cfg.disable_auto_redirect = true;
        cfg.crt_bundle_attach = esp_crt_bundle_attach;
        cfg.buffer_size = 2048;
        cfg.buffer_size_tx = 2048;
        std::unique_ptr<esp_http_client, decltype(&esp_http_client_cleanup)> client(
            esp_http_client_init(&cfg), esp_http_client_cleanup);
        failed = true;
        if (!open_json_request(client.get(), key, content_type, body, length, seq)) return {};

        std::string response;
        char chunk[768];
        const int64_t deadline = esp_timer_get_time() + 15'000'000;
        while (cancel_seq.load() == seq && esp_timer_get_time() < deadline) {
            const int count = esp_http_client_read(client.get(), chunk, sizeof(chunk));
            if (count < 0 || response.size() + count > 8192) return {};
            if (count == 0) {
                if (!esp_http_client_is_complete_data_received(client.get())) return {};
                failed = false;
                return response;
            }
            response.append(chunk, count);
        }
        return {};
    }

    std::string run_deepseek_asr(const std::string &key, size_t pcm_samples, uint32_t seq, bool &failed)
    {
        if (key.empty() || !wav_buf || pcm_samples == 0 || pcm_samples > MAX_PCM_SAMPLES) {
            return {};
        }
        // Automatic DC removal + Peak Normalization (AGC up to 36x / +31 dB) so wrist-distance speech is loud & clear
        auto *pcm = reinterpret_cast<int16_t *>(wav_buf + WAV_HEADER_BYTES);
        int64_t sum = 0;
        for (size_t i = 0; i < pcm_samples; ++i) {
            sum += pcm[i];
        }
        const int32_t dc = static_cast<int32_t>(sum / static_cast<int64_t>(pcm_samples));
        int32_t max_abs = 1;
        for (size_t i = 0; i < pcm_samples; ++i) {
            const int32_t v = std::abs(static_cast<int32_t>(pcm[i]) - dc);
            if (v > max_abs) {
                max_abs = v;
            }
        }
        const int32_t gain_num = std::clamp<int32_t>(24000 * 16 / std::max<int32_t>(max_abs, 80), 16, 36 * 16);
        for (size_t i = 0; i < pcm_samples; ++i) {
            const int32_t centered = static_cast<int32_t>(pcm[i]) - dc;
            const int32_t amplified = (centered * gain_num) / 16;
            pcm[i] = static_cast<int16_t>(std::clamp<int32_t>(amplified, -32767, 32767));
        }
        ESP_LOGI(TAG, "ASR normalize: samples=%u max_abs=%d gain=%.1fx",
                 static_cast<unsigned>(pcm_samples), static_cast<int>(max_abs), gain_num / 16.0f);

        const uint32_t pcm_bytes = static_cast<uint32_t>(pcm_samples * sizeof(int16_t));
        write_wav_header(wav_buf, pcm_bytes);
        const size_t wav_total = WAV_HEADER_BYTES + pcm_bytes;

        uint8_t *body = wav_buf - ASR_PREFIX.size();
        std::memcpy(body, ASR_PREFIX.data(), ASR_PREFIX.size());
        std::memcpy(wav_buf + wav_total, ASR_SUFFIX.data(), ASR_SUFFIX.size());
        const std::string ct = std::string("multipart/form-data; boundary=") + ASR_BOUNDARY;
        const std::string resp = https_post_buffer("https://api.deepseek.com/v1/tools/asr",
            key, ct.c_str(), body, ASR_PREFIX.size() + wav_total + ASR_SUFFIX.size(), seq, failed);

        boost::system::error_code ec;
        auto val = boost::json::parse(resp, ec);
        if (!ec && val.is_object()) {
            if (const auto *t = val.as_object().if_contains("text"); t && t->is_string()) {
                ESP_LOGI(TAG, "ASR result: '%s'", t->as_string().c_str());
                return std::string(t->as_string());
            }
        }
        ESP_LOGD(TAG, "ASR did not return a transcript");
        return {};
    }

    std::string run_deepseek_llm(const std::string &key, const std::string &prompt, const std::string &per,
                                 uint32_t seq, bool &failed)
    {
        if (key.empty() || prompt.empty()) {
            return {};
        }
        const std::string sys_prompt =
            "你是手表上的情感化 AI 智能体 ET助手（当前人格：" + per + "）。"
            "每次回复必须在开头输出一个情绪标签：[mood:happy|excited|shy|wink|sad|angry|surprised|confused|sleep|music|love|dizzy]。"
            "若用户要求控制手表硬件或计时，紧接着输出一个工具标签：[tool:brightness=25] 或 [tool:brightness=80] 或 "
            "[tool:volume=50] 或 [tool:volume=0] 或 [tool:music=play] 或 [tool:music=stop] 或 "
            "[tool:timer=300] 或 [tool:timer=stop] 或 [tool:sensor=check]。"
            "随后用 1~2 句简短自然的口语回答（不超过 42 个汉字，不要用 Markdown 符号）。";

        boost::json::object req_obj{
            {"model", "deepseek-chat"},
            {"temperature", 0.7},
            {"max_tokens", 96},
            {"messages", boost::json::array{
                boost::json::object{{"role", "system"}, {"content", sys_prompt}},
                boost::json::object{{"role", "user"}, {"content", prompt}},
            }},
        };
        const std::string body = boost::json::serialize(req_obj);
        const std::string resp = https_post_buffer(
            "https://api.deepseek.com/chat/completions",
            key, "application/json",
            reinterpret_cast<const uint8_t *>(body.data()), body.size(), seq, failed);

        boost::system::error_code ec;
        auto val = boost::json::parse(resp, ec);
        if (!ec && val.is_object()) {
            if (const auto *choices = val.as_object().if_contains("choices"); choices && choices->is_array() && !choices->as_array().empty()) {
                const auto &first = choices->as_array().front();
                if (first.is_object()) {
                    if (const auto *msg = first.as_object().if_contains("message"); msg && msg->is_object()) {
                        if (const auto *c = msg->as_object().if_contains("content"); c && c->is_string()) {
                            return std::string(c->as_string());
                        }
                    }
                }
            }
        }
        return {};
    }

    bool run_deepseek_tts_and_play(const std::string &key, const std::string &text,
                                   const std::string &voice_id, uint32_t seq, bool &failed)
    {
        if (key.empty() || text.empty() || cancel_seq.load() != seq) {
            return false;
        }
        boost::json::object req_obj{
            {"text", text},
            {"voice_id", voice_id.empty() ? "stella" : voice_id},
            {"format", "pcm"},
            {"filter_markdown", true},
        };
        const std::string body = boost::json::serialize(req_obj);

        struct StreamCtx {
            AiEngine *self = nullptr;
            uint32_t seq = 0;
            int16_t in_24k[480]{};
            int16_t out_16k[320]{};
            int16_t mic_frame[FRAME_SAMPLES]{};
            size_t carry_bytes = 0;
            size_t total_pcm_bytes = 0;
            int chunk_count = 0;
            int barge_hits = 0;
            bool barge_in = false;
            bool speaker_claimed = false;
        };
        auto *ctx = static_cast<StreamCtx *>(heap_caps_calloc(1, sizeof(StreamCtx), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT));
        if (!ctx) {
            return false;
        }
        struct StreamGuard {
            StreamCtx *c;
            ~StreamGuard() {
                if (c) {
                    if (c->speaker_claimed) hw_set_voice_playback(false, VoiceOwner::Nomi);
                    heap_caps_free(c);
                }
            }
        } ctx_guard{ctx};
        ctx->self = this;
        ctx->seq = seq;

        esp_http_client_config_t cfg{};
        cfg.url = "https://api.deepseek.com/v1/tools/tts";
        cfg.method = HTTP_METHOD_POST;
        cfg.disable_auto_redirect = true;
        cfg.timeout_ms = 8000;
        cfg.crt_bundle_attach = esp_crt_bundle_attach;
        cfg.buffer_size = 2048;
        cfg.buffer_size_tx = 1024;
        auto consume_pcm = [](StreamCtx *c, const uint8_t *src, size_t rem, bool flush = false) -> bool {
            c->total_pcm_bytes += rem;
            auto *raw_in = reinterpret_cast<uint8_t *>(c->in_24k);

            while ((rem > 0 || (flush && c->carry_bytes >= 6)) && c->self->cancel_seq.load() == c->seq) {
                const size_t space = sizeof(c->in_24k) - c->carry_bytes;
                const size_t copy_n = std::min(space, rem);
                if (copy_n > 0) {
                    std::memcpy(raw_in + c->carry_bytes, src, copy_n);
                    src += copy_n;
                    rem -= copy_n;
                }

                const size_t total_bytes = c->carry_bytes + copy_n;
                if (!flush && total_bytes < sizeof(c->in_24k)) {
                    c->carry_bytes = total_bytes;
                    break;
                }
                const size_t samples_24k = total_bytes / sizeof(int16_t);
                const size_t triplets = samples_24k / 3;
                if (triplets == 0) {
                    c->carry_bytes = total_bytes;
                    break;
                }
                const size_t out_count = triplets * 2;
                double energy = 0.0;
                for (size_t t = 0; t < triplets; ++t) {
                    const int16_t s0 = c->in_24k[t * 3 + 0];
                    const int16_t s1 = c->in_24k[t * 3 + 1];
                    const int16_t s2 = c->in_24k[t * 3 + 2];
                    c->out_16k[t * 2 + 0] = s0;
                    c->out_16k[t * 2 + 1] = static_cast<int16_t>((static_cast<int>(s1) + static_cast<int>(s2)) / 2);
                    energy += static_cast<double>(s0) * s0 + static_cast<double>(s2) * s2;
                }
                const double rms = std::sqrt(energy / std::max<size_t>(1, out_count)) / 32768.0;
                const int lvl = std::clamp(static_cast<int>(rms * 380.0), 8, 100);
                {
                    std::lock_guard lock(c->self->mutex);
                    if (c->self->cancel_seq.load() != c->seq) return false;
                    c->self->audio_level = lvl;
                }
                if (!c->speaker_claimed) {
                    if (!hw_set_voice_playback(true, VoiceOwner::Nomi)) return false;
                    c->speaker_claimed = true;
                }
                if (!hw_write_dac_pcm_16k(c->out_16k, out_count, VoiceOwner::Nomi)) return false;

                const size_t consumed_bytes = triplets * 3 * sizeof(int16_t);
                c->carry_bytes = total_bytes - consumed_bytes;
                if (c->carry_bytes > 0) {
                    std::memmove(raw_in, raw_in + consumed_bytes, c->carry_bytes);
                }

                // Voice Barge-In check: only trigger on loud close-talk speech clearly above speaker output
                ++c->chunk_count;
                if (c->chunk_count >= 12 && (c->chunk_count % 3 == 0)) {
                    int m_db1 = -64, m_db2 = -64;
                    std::array<int, 24> mb1{}, mb2{};
                    if (hw_sample_mic_frame(c->mic_frame, m_db1, m_db2, mb1, mb2)) {
                        const int tts_db = std::clamp(static_cast<int>(std::lround(20.0 * std::log10(rms + 1e-6))), -64, 0);
                        // Require clearly louder close-talk voice so speaker echo never self-triggers
                        const int thresh = (tts_db < -36) ? -22 : std::clamp(tts_db + 4, -14, -6);
                        {
                            std::lock_guard lock(c->self->mutex);
                            if (c->self->cancel_seq.load() != c->seq) return false;
                            c->self->mic_db = m_db1;
                            c->self->cached_db1 = m_db1;
                            c->self->cached_db2 = m_db2;
                            c->self->cached_bars1 = mb1;
                            c->self->cached_bars2 = mb2;
                        }
                        if (m_db1 > thresh) {
                            if (c->self->wav_buf && c->barge_hits < 12) {
                                std::memcpy(c->self->wav_buf + WAV_HEADER_BYTES + static_cast<size_t>(c->barge_hits) * FRAME_SAMPLES * sizeof(int16_t),
                                            c->mic_frame, FRAME_SAMPLES * sizeof(int16_t));
                            }
                            ++c->barge_hits;
                            if (c->barge_hits >= 3) {
                                ESP_LOGI(TAG, "Voice barge-in confirmed (mic=%d > thresh=%d)", m_db1, thresh);
                                c->barge_in = true;
                                return false;
                            }
                        } else {
                            c->barge_hits = 0;
                        }
                    }
                }
                if (flush && rem == 0) break;
            }
            return true;
        };

        std::unique_ptr<esp_http_client, decltype(&esp_http_client_cleanup)> client(
            esp_http_client_init(&cfg), esp_http_client_cleanup);
        failed = true;
        if (open_json_request(client.get(), key, "application/json",
                              reinterpret_cast<const uint8_t *>(body.data()), body.size(), seq)) {
            // Read 960-byte (20 ms @ 24 kHz) chunks to match in_24k[480] without 1.25 ms remnants.
            std::array<uint8_t, 960> chunk{};
            const int64_t deadline = esp_timer_get_time() + 60'000'000;
            while (cancel_seq.load() == seq && esp_timer_get_time() < deadline) {
                const int count = esp_http_client_read(client.get(), reinterpret_cast<char *>(chunk.data()), chunk.size());
                if (count <= 0) {
                    failed = count < 0 || !esp_http_client_is_complete_data_received(client.get());
                    break;
                }
                if (!consume_pcm(ctx, chunk.data(), count)) break;
            }
            if (!failed && cancel_seq.load() == seq) {
                (void)consume_pcm(ctx, nullptr, 0, true);
            }
        }
        client.reset();
        if (ctx->speaker_claimed) {
            hw_set_voice_playback(false, VoiceOwner::Nomi);
            ctx->speaker_claimed = false;
        }

        const bool barge_in = ctx->barge_in;
        const int barge_hits = ctx->barge_hits;
        ESP_LOGI(TAG, "TTS stream finished: bytes=%u barge_in=%d", static_cast<unsigned>(ctx->total_pcm_bytes), barge_in);

        if (barge_in) {
            std::lock_guard lock(mutex);
            if (cancel_seq.load() != seq) {
                return false;
            }
            barge_seed_samples = static_cast<size_t>(barge_hits) * FRAME_SAMPLES;
            stop_listen_flag.store(false);
            voice_active = true;
            phase = "listening";
            pending_cmd = AiCmd::Record;
        }
        return barge_in;
    }

    static void worker_loop(void *arg)
    {
        auto *self = static_cast<AiEngine *>(arg);
        int16_t frame_mono[FRAME_SAMPLES];

        while (true) {
            AiCmd cmd = AiCmd::None;
            std::string prompt;
            std::string per;
            std::string key;
            std::string voice_id;
            int max_sec = 10;
            uint32_t seq;

            {
                std::lock_guard lock(self->mutex);
                if (self->pending_cmd == AiCmd::None) {
                    // The worker alone uses these buffers. Retire under the same lock
                    // that accepts a new session, after all recording and HTTP calls return.
                    self->release_buffers_locked();
                    self->worker_active = false;
                    break;
                }
                seq = self->cancel_seq.load();
                cmd = self->pending_cmd;
                self->pending_cmd = AiCmd::None;
                prompt = std::move(self->pending_prompt);
                per = self->pending_persona;
                self->load_nvs_locked();
                key = self->api_key;
                voice_id = self->voice;
                max_sec = std::clamp(self->max_record_seconds, 2, MAX_REC_SECONDS);
            }

            if (cmd == AiCmd::Record) {
                const size_t max_samples = static_cast<size_t>(max_sec) * SAMPLE_RATE_REC;
                size_t recorded = 0;
                bool voice_detected = false;
                int onset_hits = 0;
                int voiced_frames = 0;
                int silence_frames = 0;
                float noise_floor = -58.0f;
                size_t preroll_head = 0;
                size_t preroll_count = 0;
                int16_t *preroll_ring = self->preroll_buf;

                {
                    std::lock_guard lock(self->mutex);
                    if (self->cancel_seq.load() != seq) {
                        continue;
                    }
                    self->recording_active.store(true, std::memory_order_relaxed);
                    if (self->barge_seed_samples > 0) {
                        recorded = self->barge_seed_samples;
                        self->barge_seed_samples = 0;
                        voice_detected = true;
                        voiced_frames = 8;
                        self->voice_active = true;
                    } else {
                        self->voice_active = false;
                    }
                }

                while (self->cancel_seq.load() == seq && !self->stop_listen_flag.load()) {
                    int db1 = -64, db2 = -64;
                    std::array<int, 24> b1{}, b2{};
                    if (!hw_sample_mic_frame(frame_mono, db1, db2, b1, b2)) {
                        vTaskDelay(pdMS_TO_TICKS(16));
                        continue;
                    }

                    if (!voice_detected) {
                        // Stage A: Continuous standby with 384 ms circular pre-roll in PSRAM
                        if (preroll_ring) {
                            std::memcpy(preroll_ring + preroll_head * FRAME_SAMPLES,
                                        frame_mono, FRAME_SAMPLES * sizeof(int16_t));
                            preroll_head = (preroll_head + 1) % PREROLL_FRAMES;
                            if (preroll_count < PREROLL_FRAMES) {
                                ++preroll_count;
                            }
                        }
                        // Adaptive onset threshold: +7 dB above noise floor, clamped to [-50, -40] dBFS
                        const int onset_thresh = std::clamp(static_cast<int>(std::lround(noise_floor)) + 7, -50, -40);
                        if (db1 >= onset_thresh) {
                            ++onset_hits;
                            if (onset_hits >= 2) { // 32 ms confirmed voice onset
                                voice_detected = true;
                                voiced_frames = onset_hits;
                                silence_frames = 0;
                                recorded = 0;
                                if (self->wav_buf && preroll_ring && preroll_count > 0) {
                                    const size_t start_idx = (preroll_head + PREROLL_FRAMES - preroll_count) % PREROLL_FRAMES;
                                    for (size_t i = 0; i < preroll_count; ++i) {
                                        const size_t slot = (start_idx + i) % PREROLL_FRAMES;
                                        std::memcpy(self->wav_buf + WAV_HEADER_BYTES + recorded * sizeof(int16_t),
                                                    preroll_ring + slot * FRAME_SAMPLES,
                                                    FRAME_SAMPLES * sizeof(int16_t));
                                        recorded += FRAME_SAMPLES;
                                    }
                                }
                            }
                        } else {
                            onset_hits = 0;
                            noise_floor = noise_floor * 0.92f + static_cast<float>(db1) * 0.08f;
                        }
                        {
                            std::lock_guard lock(self->mutex);
                            if (self->cancel_seq.load() != seq) break;
                            self->voice_active = voice_detected;
                            self->mic_db = db1;
                            self->cached_db1 = db1;
                            self->cached_db2 = db2;
                            self->cached_bars1 = b1;
                            self->cached_bars2 = b2;
                            self->audio_level = std::clamp((db1 + 58) * 100 / 42, 0, 100);
                        }
                        continue;
                    }

                    // Stage B: Active speech recording
                    {
                        std::lock_guard lock(self->mutex);
                        if (self->cancel_seq.load() != seq) break;
                        if (recorded + FRAME_SAMPLES <= max_samples) {
                            std::memcpy(self->wav_buf + WAV_HEADER_BYTES + recorded * sizeof(int16_t),
                                        frame_mono, FRAME_SAMPLES * sizeof(int16_t));
                            recorded += FRAME_SAMPLES;
                        }
                        self->mic_db = db1;
                        self->cached_db1 = db1;
                        self->cached_db2 = db2;
                        self->cached_bars1 = b1;
                        self->cached_bars2 = b2;
                        self->audio_level = std::clamp((db1 + 58) * 100 / 42, 0, 100);
                    }
                    if (recorded + FRAME_SAMPLES > max_samples) {
                        break;
                    }
                    const int hold_thresh = std::clamp(static_cast<int>(std::lround(noise_floor)) + 5, -52, -42);
                    if (db1 >= hold_thresh) {
                        ++voiced_frames;
                        silence_frames = 0;
                    } else {
                        ++silence_frames;
                        if (silence_frames >= 50) { // ~800 ms energy VAD endpoint
                            if (voiced_frames < 8 && !self->stop_listen_flag.load()) {
                                // Brief transient tap/noise (< 130 ms): reset back to Stage A standby
                                voice_detected = false;
                                onset_hits = 0;
                                voiced_frames = 0;
                                silence_frames = 0;
                                recorded = 0;
                                preroll_count = 0;
                                preroll_head = 0;
                                std::lock_guard lock(self->mutex);
                                if (self->cancel_seq.load() != seq) break;
                                self->voice_active = false;
                                continue;
                            }
                            break;
                        }
                    }
                }
                // If manually stopped before voice_detected triggered, flush preroll so ASR still has audio
                if (!voice_detected && self->stop_listen_flag.load() && self->wav_buf && preroll_ring && preroll_count > 0) {
                    const size_t start_idx = (preroll_head + PREROLL_FRAMES - preroll_count) % PREROLL_FRAMES;
                    for (size_t i = 0; i < preroll_count; ++i) {
                        const size_t slot = (start_idx + i) % PREROLL_FRAMES;
                        std::memcpy(self->wav_buf + WAV_HEADER_BYTES + recorded * sizeof(int16_t),
                                    preroll_ring + slot * FRAME_SAMPLES,
                                    FRAME_SAMPLES * sizeof(int16_t));
                        recorded += FRAME_SAMPLES;
                    }
                }
                {
                    std::lock_guard lock(self->mutex);
                    self->recording_active.store(false, std::memory_order_relaxed);
                    if (self->cancel_seq.load() != seq) {
                        continue;
                    }
                    self->pcm_samples_recorded = recorded;
                    self->voice_active = false;
                    self->phase = "thinking";
                    self->raw_reply.clear();
                    self->reply_text.clear();
                    self->tool.clear();
                    self->error.clear();
                    self->pending_cmd = AiCmd::ProcessVoice;
                }
                continue;
            }

            if (cmd == AiCmd::ProcessVoice || cmd == AiCmd::ProcessText) {
                size_t rec_samples = 0;
                {
                    std::lock_guard lock(self->mutex);
                    rec_samples = self->pcm_samples_recorded;
                }
                bool request_failed = false;
                if (cmd == AiCmd::ProcessVoice && !key.empty() && rec_samples > 0) {
                    prompt = self->run_deepseek_asr(key, rec_samples, seq, request_failed);
                }
                if (self->cancel_seq.load() != seq) {
                    continue;
                }
                bool interrupted = false;
                if (!key.empty() && !prompt.empty()) {
                    const std::string llm_out = self->run_deepseek_llm(key, prompt, per, seq, request_failed);
                    if (self->cancel_seq.load() != seq) {
                        continue;
                    }
                    if (!llm_out.empty()) {
                        std::string m, t, clean;
                        parse_structured_reply(llm_out, m, t, clean);
                        {
                            std::lock_guard lock(self->mutex);
                            if (self->cancel_seq.load() != seq) {
                                continue;
                            }
                            self->user_text = prompt;
                            self->raw_reply = llm_out;
                            ++self->reply_sequence;
                            self->reply_text = clean;
                            self->mood = m;
                            self->tool = t;
                            self->phase = "speaking";
                            self->audio_level = 65;
                            self->error.clear();
                        }
                        interrupted = self->run_deepseek_tts_and_play(key, clean, voice_id, seq, request_failed);
                    }
                }
                if (!interrupted && self->cancel_seq.load() == seq) {
                    // Brief 200 ms pause for room echo decay, then auto-resume hands-free listening
                    vTaskDelay(pdMS_TO_TICKS(200));
                    {
                        std::lock_guard lock(self->mutex);
                        if (self->cancel_seq.load() != seq) {
                            continue;
                        }
                        if (request_failed) {
                            self->phase = "error";
                            self->error = "AI request failed";
                            self->audio_level = 0;
                        } else if (self->continuous_mode && !hw_music_playing()) {
                            self->phase = "listening";
                            self->voice_active = false;
                            self->audio_level = 0;
                            self->pcm_samples_recorded = 0;
                            self->stop_listen_flag.store(false, std::memory_order_relaxed);
                            self->pending_cmd = AiCmd::Record;
                        } else {
                            self->phase = "idle";
                            self->audio_level = 0;
                        }
                    }
                }
            }
        }
    }

    bool ensure_worker_locked()
    {
        if (worker_active) {
            return true;
        }
        if (worker_task_pending(WorkerTask::Voice)) {
            error = "Voice stopping";
            return false;
        }

        constexpr uint32_t caps = MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT;
        const size_t wav_offset = (ASR_PREFIX.size() + 1) & ~size_t{1}; // Align the 16-bit PCM.
        recording_storage = static_cast<uint8_t *>(heap_caps_malloc(wav_offset + MAX_WAV_BYTES + ASR_SUFFIX.size(), caps));
        wav_buf = recording_storage ? recording_storage + wav_offset : nullptr;
        preroll_buf = static_cast<int16_t *>(heap_caps_malloc(PREROLL_SAMPLES * sizeof(int16_t), caps));
        if (wav_buf && preroll_buf) {
            worker_active = start_worker_task(WorkerTask::Voice, "watch_ai", 16384, 3, [](void *arg) {
                const auto result = try_app_task([&] { worker_loop(arg); return true; });
                if (result) return;
                auto &self = *static_cast<AiEngine *>(arg);
                std::lock_guard lock(self.mutex);
                self.release_buffers_locked();
                self.worker_active = false;
                self.pending_cmd = AiCmd::None;
                self.recording_active.store(false, std::memory_order_relaxed);
                self.voice_active = false;
                self.audio_level = 0;
                self.phase = "error";
                self.error = result.error() == AppTaskFailure::Memory ? "Out of memory" : "AI task failed";
            }, this);
            if (worker_active) {
                return true;
            }
        }
        release_buffers_locked();
        phase = "error";
        error = "Insufficient memory for voice session";
        return false;
    }

};

AiEngine g_ai;

std::string str_arg(const service::FunctionParameterMap &params, const char *name, std::string_view fallback = {})
{
    if (const auto it = params.find(name); it != params.end()) {
        if (const auto *s = std::get_if<std::string>(&it->second)) {
            return utf8_text(*s, 192);
        }
    }
    return std::string(fallback);
}

int int_arg(const service::FunctionParameterMap &params, const char *name, int fallback)
{
    if (const auto it = params.find(name); it != params.end()) {
        if (const auto *d = std::get_if<double>(&it->second); d && std::isfinite(*d) && *d >= -1e6 && *d <= 1e6) {
            return static_cast<int>(std::lround(*d));
        }
    }
    return fallback;
}

} // namespace

bool ai_get_cached_mic_spectrum(int &db1, int &db2,
                                std::array<int, 24> &bars1, std::array<int, 24> &bars2)
{
    if (!g_ai.recording_active.load(std::memory_order_relaxed)) {
        return false;
    }
    std::lock_guard lock(g_ai.mutex);
    db1 = g_ai.cached_db1;
    db2 = g_ai.cached_db2;
    bars1 = g_ai.cached_bars1;
    bars2 = g_ai.cached_bars2;
    return true;
}

void WatchHardwareService::load_ai_settings()
{
    std::lock_guard lock(g_ai.mutex);
    g_ai.load_nvs_locked();
}

namespace {
bool owns_nomi_app(esp_brookesia::system::core::System &system)
{
    auto owner = system.get_current_runtime_app_owner();
    if (!owner) return false;
    for (const auto &app : system.list_apps()) {
        if (app.app_id == *owner) return app.manifest.id == "watch.app.nomi";
    }
    return false;
}
} // namespace

WatchHardwareService::Result WatchHardwareService::ai_get_state()
{
    if (!owns_nomi_app(system_)) return {.error_message = "NOMI app required"};
    std::lock_guard lock(g_ai.mutex);
    g_ai.load_nvs_locked();
    return {.success = true, .data = boost::json::object{
        {"ready", true},
        {"has_key", !g_ai.api_key.empty()},
        {"phase", g_ai.phase},
        {"voice_active", g_ai.voice_active},
        {"mood", g_ai.mood},
        {"tool", g_ai.tool},
        {"user_text", g_ai.user_text},
        {"reply_text", g_ai.reply_text},
        {"raw_reply", g_ai.raw_reply},
        {"reply_sequence", g_ai.reply_sequence},
        {"audio_level", g_ai.audio_level},
        {"mic_db", g_ai.mic_db},
        {"voice", g_ai.voice},
        {"persona", g_ai.persona},
        {"error", g_ai.error},
    }};
}

WatchHardwareService::Result WatchHardwareService::ai_start_listening(const Params &params)
{
    if (!owns_nomi_app(system_)) return {.error_message = "NOMI app required"};
    if (worker_task_pending(WorkerTask::Xiaozhi)) return {.error_message = "Voice channel busy"};
    std::lock_guard lock(g_ai.mutex);
    g_ai.load_nvs_locked();
    if (g_ai.api_key.empty()) return {.error_message = "Set the DeepSeek token in App Management"};
    const auto parameter = params.find("Automatic");
    const auto *automatic = parameter == params.end() ? nullptr : std::get_if<bool>(&parameter->second);
    if (automatic && *automatic && (g_ai.phase != "idle" || is_music_playing() || !wifi_station_online())) {
        return {.success = true, .data = boost::json::object{{"started", false}}};
    }
    if (!g_ai.ensure_worker_locked()) {
        return {.error_message = g_ai.error};
    }
    if (!automatic || !*automatic) stop_music();
    g_ai.barge_seed_samples = 0;
    g_ai.cancel_seq.fetch_add(1, std::memory_order_relaxed);
    g_ai.stop_listen_flag.store(false, std::memory_order_relaxed);
    g_ai.max_record_seconds = std::clamp(int_arg(params, "MaxSeconds", 10), 2, MAX_REC_SECONDS);
    g_ai.pcm_samples_recorded = 0;
    g_ai.phase = "listening";
    g_ai.raw_reply.clear();
    g_ai.reply_text.clear();
    g_ai.tool.clear();
    g_ai.error.clear();
    g_ai.pending_cmd = AiCmd::Record;
    return {.success = true, .data = boost::json::object{{"started", true}}};
}

WatchHardwareService::Result WatchHardwareService::ai_stop_listening()
{
    if (!owns_nomi_app(system_)) return {.error_message = "NOMI app required"};
    std::lock_guard lock(g_ai.mutex);
    g_ai.load_nvs_locked();
    if (g_ai.phase == "listening") {
        g_ai.stop_listen_flag.store(true, std::memory_order_relaxed);
        g_ai.phase = "thinking";
    }
    return {.success = true, .data = boost::json::object{{"phase", g_ai.phase}}};
}

WatchHardwareService::Result WatchHardwareService::ai_send_prompt(const Params &params)
{
    if (!owns_nomi_app(system_)) return {.error_message = "NOMI app required"};
    if (worker_task_pending(WorkerTask::Xiaozhi)) return {.error_message = "Voice channel busy"};
    std::lock_guard lock(g_ai.mutex);
    g_ai.load_nvs_locked();
    if (g_ai.api_key.empty()) return {.error_message = "Set the DeepSeek token in App Management"};
    if (!wifi_station_online()) return {.error_message = "Connect Wi-Fi first"};
    if (!g_ai.ensure_worker_locked()) {
        return {.error_message = g_ai.error};
    }
    stop_music();
    g_ai.barge_seed_samples = 0;
    g_ai.cancel_seq.fetch_add(1, std::memory_order_relaxed);
    g_ai.stop_listen_flag.store(true, std::memory_order_relaxed);
    g_ai.pending_prompt = str_arg(params, "Text");
    const auto per = str_arg(params, "Persona");
    if (!per.empty()) {
        g_ai.persona = per;
    }
    g_ai.pending_persona = g_ai.persona;
    g_ai.raw_reply.clear();
    g_ai.reply_text.clear();
    g_ai.tool.clear();
    g_ai.error.clear();
    g_ai.phase = "thinking";
    g_ai.pending_cmd = AiCmd::ProcessText;
    return {.success = true, .data = boost::json::object{{"queued", true}, {"phase", g_ai.phase}}};
}

void WatchHardwareService::cancel_voice_session()
{
    std::lock_guard lock(g_ai.mutex);
    g_ai.cancel_seq.fetch_add(1, std::memory_order_relaxed);
    g_ai.stop_listen_flag.store(true, std::memory_order_relaxed);
    g_ai.recording_active.store(false, std::memory_order_relaxed);
    g_ai.pending_cmd = AiCmd::None;
    g_ai.voice_active = false;
    g_ai.barge_seed_samples = 0;
    g_ai.phase = "idle";
    g_ai.audio_level = 0;
}

WatchHardwareService::Result WatchHardwareService::ai_cancel()
{
    if (!owns_nomi_app(system_)) return {.error_message = "NOMI app required"};
    cancel_voice_session();
    return {.success = true, .data = boost::json::object{{"phase", "idle"}}};
}

WatchHardwareService::Result WatchHardwareService::ai_set_config(const Params &params)
{
    if (!owns_nomi_app(system_)) return {.error_message = "NOMI app required"};
    std::lock_guard lock(g_ai.mutex);
    g_ai.load_nvs_locked();
    if (const auto k = str_arg(params, "ApiKey"); !k.empty()) {
        return {.error_message = "Use App Management to change the token"};
    }
    if (const auto v = str_arg(params, "Voice"); v == "stella" || v == "tide") {
        g_ai.voice = v;
    }
    if (const auto p = str_arg(params, "Persona"); !p.empty()) {
        g_ai.persona = p;
    }
    g_ai.save_nvs_locked();
    return {.success = true, .data = boost::json::object{
        {"has_key", !g_ai.api_key.empty()},
        {"voice", g_ai.voice},
        {"persona", g_ai.persona},
    }};
}

} // namespace watch
