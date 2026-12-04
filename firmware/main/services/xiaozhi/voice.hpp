#pragma once
#include "channel.hpp"
#include "esp_opus_dec.h"
#include "esp_opus_enc.h"
#include "watch_hardware.hpp"
#include <stdexcept>
#include <algorithm>

namespace watch::xiaozhi {
class Voice {
public:
    ~Voice()
    {
        release_speaker();
        if (encoder_) esp_opus_enc_close(encoder_);
        if (decoder_) esp_opus_dec_close(decoder_);
    }
    void release_speaker()
    {
        if (playing_) hw_set_voice_playback(false, VoiceOwner::Xiaozhi);
        playing_ = false;
    }
    bool open()
    {
        esp_opus_enc_config_t enc = ESP_OPUS_ENC_CONFIG_DEFAULT();
        enc.sample_rate = 16000;
        enc.channel = 1;
        enc.bitrate = 24000;
        enc.complexity = 1;
        enc.frame_duration = ESP_OPUS_ENC_FRAME_DURATION_60_MS;
        // Opus decoders can synthesize at the DAC's native rate, including for 24 kHz source audio.
        esp_opus_dec_cfg_t dec = ESP_OPUS_DEC_CONFIG_DEFAULT();
        dec.sample_rate = 16000;
        dec.channel = 1;
        dec.frame_duration = ESP_OPUS_DEC_FRAME_DURATION_120_MS;
        if (esp_opus_enc_open(&enc, sizeof(enc), &encoder_) != ESP_AUDIO_ERR_OK ||
            esp_opus_dec_open(&dec, sizeof(dec), &decoder_) != ESP_AUDIO_ERR_OK) return false;
        return true;
    }
    bool discard_playback_echo()
    {
        for (int i = 0; i < 3; ++i) {
            if (!hw_read_mic_pcm_16k(pcm_, 960)) return false;
        }
        return true;
    }
    const char *capture(Channel &channel, uint32_t timestamp, const std::atomic_bool &cancelled)
    {
        if (!hw_read_mic_pcm_16k(pcm_, 960)) return "microphone";
        if (cancelled) return nullptr;
        esp_audio_enc_in_frame_t in{.buffer=reinterpret_cast<uint8_t *>(pcm_), .len=1920};
        esp_audio_enc_out_frame_t out{};
        out.buffer = packet_;
        out.len = sizeof(packet_);
        if (esp_opus_enc_process(encoder_, &in, &out) != ESP_AUDIO_ERR_OK || !out.encoded_bytes)
            return "codec";
        return channel.send_audio(packet_, out.encoded_bytes, timestamp) ? nullptr : "transport";
    }
    std::expected<int, const char *> play(std::string &data)
    {
        esp_audio_dec_in_raw_t in{};
        in.buffer = reinterpret_cast<uint8_t *>(data.data());
        in.len = data.size();
        esp_audio_dec_out_frame_t out{};
        out.buffer = reinterpret_cast<uint8_t *>(pcm_);
        out.len = sizeof(pcm_);
        esp_audio_dec_info_t info{};
        if (esp_opus_dec_decode(decoder_, &in, &out, &info) != ESP_AUDIO_ERR_OK) {
            // Skip a single malformed Opus packet instead of tearing down the whole voice session.
            return 0;
        }
        if (!out.decoded_size) return 0;
        if (!playing_) {
            if (!hw_set_voice_playback(true, VoiceOwner::Xiaozhi)) return std::unexpected("speaker");
            playing_ = true;
        }
        size_t samples = out.decoded_size / 2;
        if (!hw_write_dac_pcm_16k(pcm_, samples, VoiceOwner::Xiaozhi)) return std::unexpected("speaker");
        int peak = 0;
        for (size_t i = 0; i < samples; ++i) peak = std::max(peak, std::abs(static_cast<int>(pcm_[i])));
        return std::min(100, peak / 150);
    }
private:
    void *encoder_ = nullptr, *decoder_ = nullptr;
    bool playing_ = false;
    int16_t pcm_[1920]{};
    uint8_t packet_[1500]{};
};
}
