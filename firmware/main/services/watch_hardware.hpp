#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <mutex>

#include "brookesia/service_manager/service/base.hpp"

namespace esp_brookesia::system::core { class System; }

namespace watch {

std::mutex &audio_board_mutex();

// Shared low-level audio hooks for WatchHardware 1.0.1 & NOMI AI pipeline (watch_ai.cpp)
bool hw_sample_mic_frame(int16_t *mono_out_256, int &db1, int &db2,
                         std::array<int, 24> &bars1, std::array<int, 24> &bars2);
bool hw_read_mic_pcm_16k(int16_t *mono, size_t samples);
bool hw_music_playing();
void hw_stop_music();
bool hw_set_speaker_volume(int volume);
enum class VoiceOwner { None, Nomi, Xiaozhi };
bool hw_set_voice_playback(bool active, VoiceOwner owner = VoiceOwner::Nomi);
bool hw_write_dac_pcm_16k(int16_t *samples, size_t sample_count, VoiceOwner owner = VoiceOwner::Nomi);
bool ai_get_cached_mic_spectrum(int &db1, int &db2,
                                std::array<int, 24> &bars1, std::array<int, 24> &bars2);

class WatchHardwareService final : public esp_brookesia::service::ServiceBase {
public:
    explicit WatchHardwareService(esp_brookesia::system::core::System &system);

    void stop_music();
    void cancel_voice_session();
    void load_ai_settings();
    bool is_music_playing() const;
    bool start_timer_chime();
    void stop_timer_chime();

private:
    using Params = esp_brookesia::service::FunctionParameterMap;
    using Result = esp_brookesia::service::FunctionResult;
    esp_brookesia::system::core::System &system_;

    std::vector<esp_brookesia::service::FunctionSchema> get_function_schemas() override;
    FunctionHandlerMap get_function_handlers() override;

    Result read_buttons();
    Result read_imu();
    Result read_mic_spectrum();
    Result music_control(const Params &params);
    Result music_status();

    // WatchHardware 1.0.1 NOMI AI Agent methods (implemented in services/watch_ai.cpp)
    Result ai_get_state();
    Result ai_start_listening(const Params &params);
    Result ai_stop_listening();
    Result ai_send_prompt(const Params &params);
    Result ai_cancel();
    Result ai_set_config(const Params &params);
};

} // namespace watch
