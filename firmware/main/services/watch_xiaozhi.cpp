#include "watch_xiaozhi.hpp"
#include "worker_task.hpp"
#include "xiaozhi/voice.hpp"
#include "brookesia/system_core/system.hpp"
#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

namespace watch {
namespace service = esp_brookesia::service;
namespace {
using namespace xiaozhi;
constexpr int64_t second = 1000000;
enum class ConversationMode { Manual, CheckBinding, Automatic };
struct Session {
    std::mutex mutex;
    bool busy = false;
    ConversationMode mode = ConversationMode::Manual;
    std::atomic_bool cancelled{false}, finish_recording{false};
    std::string phase = "idle", detail, transcript, reply, emotion;
    int level = 0;

    void status(const char *next, std::string message = {})
    {
        std::lock_guard lock(mutex);
        if (cancelled) return;
        phase = next;
        if (phase != "speaking") level = 0;
        if (phase == "listening") emotion.clear();
        detail = std::move(message);
    }

    const char *handshake(Channel &channel, const Connection &device, std::string &id)
    {
        if (!channel.open(device, cancelled)) return "transport";
        if (!channel.send({{"type","hello"}, {"version",channel.version()}, {"transport",channel.transport()},
                      {"features", {{"mcp",false}, {"udp_probe",false}, {"aec",false}}},
                      {"audio_params", {{"format","opus"}, {"sample_rate",16000}, {"channels",1}, {"frame_duration",60}}}})) return "transport";
        const auto hello_deadline = esp_timer_get_time() + 10 * second;
        while (!cancelled && id.empty()) {
            if (esp_timer_get_time() > hello_deadline) return "hello";
            auto msg = channel.receive();
            if (channel.failed()) return "transport";
            if (!msg || msg->audio) { vTaskDelay(pdMS_TO_TICKS(10)); continue; }
            boost::system::error_code ec;
            auto doc = json::parse(msg->data, ec);
            if (ec || !doc.is_object() || field(doc.as_object(),"type") != "hello") continue;
            auto &hello = doc.as_object();
            if (!channel.accept_hello(hello)) return "hello";
            id = field(hello, "session_id");
            if (id.empty()) return "hello";
        }
        return nullptr;
    }

    bool begin_listening(Channel &channel, const std::string &id)
    {
        if (!channel.send({{"type","listen"},{"state","start"},
                           {"mode",mode == ConversationMode::Automatic ? "auto" : "manual"},
                           {"session_id",id}})) return false;
        status("listening");
        return true;
    }

    const char *converse()
    {
        auto device = device_identity();
        if (!device) return device.error();
        bool saved = mode != ConversationMode::CheckBinding && load_saved_connection(*device);
        while (!cancelled) {
            if (!saved) {
                ESP_LOGI("WatchXiaozhi", "Fetching official connection configuration");
                status("checking");
                bool binding = false;
                auto result = bootstrap(*device, cancelled, [&](std::string code) {
                    binding = true;
                    const char *next = code.empty() ? "connecting" : "activation";
                    status(next, std::move(code));
                });
                if (!result) return result.error();
                if (cancelled || mode == ConversationMode::CheckBinding ||
                    (binding && mode == ConversationMode::Manual)) return nullptr;
            }
            status("connecting");
            Channel channel;
            std::string id;
            const char *error = handshake(channel, *device, id);
            if (cancelled) return nullptr;
            Voice voice;
            if (!error) {
                if (!voice.open()) return "codec";
                if (cancelled) return nullptr;
                if (begin_listening(channel, id)) {
                    if (!saved && !save_connection(*device))
                        ESP_LOGW("WatchXiaozhi", "Could not persist connection configuration");
                    ESP_LOGI("WatchXiaozhi", "Voice ready using %s configuration", saved ? "saved" : "official");
                    return run_voice(channel, voice, id);
                }
                error = "transport";
            }
            if (!saved) return error;
            if (cancelled) return nullptr;
            ESP_LOGI("WatchXiaozhi", "Saved connection failed, refreshing");
            saved = false;
        }
        return nullptr;
    }

    const char *run_voice(Channel &channel, Voice &voice, const std::string &id)
    {
        const bool automatic = mode == ConversationMode::Automatic;
        bool listening = true, stopping = false;
        uint32_t timestamp = 0;
        auto now = esp_timer_get_time();
        const auto recording_deadline = now + 20 * second;
        auto response_deadline = now + 45 * second;
        int64_t drain_until = 0;
        while (!cancelled) {
            now = esp_timer_get_time();
            if (listening && (finish_recording || (!automatic && now >= recording_deadline))) {
                if (!channel.send({{"type","listen"},{"state","stop"},{"session_id",id}})) return "transport";
                listening = false;
                status("thinking");
                response_deadline = now + 45 * second;
            }
            if (!listening && now > response_deadline) return "timeout";
            auto msg = channel.receive();
            if (channel.failed()) return "transport";
            if (msg) {
                response_deadline = now + 45 * second;
                if (msg->audio) {
                    if (listening) continue;
                    auto volume = voice.play(msg->data);
                    if (!volume) return volume.error();
                    std::lock_guard lock(mutex);
                    if (!cancelled) { phase = "speaking"; level = *volume; }
                    if (stopping) drain_until = esp_timer_get_time() + 250000;
                    continue;
                }
                boost::system::error_code ec;
                auto doc = json::parse(msg->data, ec);
                if (ec || !doc.is_object()) continue;
                const auto &obj = doc.as_object();
                auto session = field(obj, "session_id");
                if (!session.empty() && session != id) continue;
                auto type = field(obj, "type"), state = field(obj, "state");
                if (type == "goodbye") break;
                if (type == "tts" && state == "stop") {
                    stopping = true;
                    drain_until = now + 250000;
                } else if (type == "tts" && (state == "start" || state == "sentence_start")) {
                    listening = false;
                    stopping = false;
                    status("speaking");
                    if (state == "sentence_start") {
                        std::lock_guard lock(mutex);
                        reply = field(obj, "text");
                    }
                } else if (type == "stt" || type == "llm") {
                    std::lock_guard lock(mutex);
                    if (type == "stt") {
                        transcript = field(obj, "text");
                        if (automatic && listening && !transcript.empty()) {
                            listening = false;
                            if (!cancelled) phase = "thinking";
                        }
                    } else if (emotion.empty() && !stopping) {
                        // Keep the first emotion of the reply across TTS sentence boundaries.
                        emotion = field(obj, "emotion");
                    }
                }
            } else if (stopping && now >= drain_until) {
                if (!automatic) break;
                voice.release_speaker();
                // The shared ADC can still have buffered samples from speaker playback.
                if (!voice.discard_playback_echo()) return "microphone";
                if (cancelled) break;
                if (!begin_listening(channel, id)) return "transport";
                listening = true;
                stopping = false;
            } else if (listening) {
                if (auto err = voice.capture(channel, timestamp, cancelled)) return err;
                timestamp += 60;
            } else {
                vTaskDelay(pdMS_TO_TICKS(10));
            }
        }
        voice.release_speaker();
        if (cancelled) channel.send({{"type","abort"},{"session_id",id}});
        if (channel.transport() == "udp") channel.send({{"type","goodbye"},{"session_id",id}});
        return nullptr;
    }

    static void worker(void *arg)
    {
        auto &s = *static_cast<Session *>(arg);
        {
            std::string error;
            try { if (auto reason = s.converse()) error = reason; }
            catch (const std::bad_alloc &) { error = "memory"; }
            catch (const std::exception &e) { error = e.what(); }
            std::lock_guard lock(s.mutex);
            s.busy = false;
            s.phase = error.empty() || s.cancelled ? "idle" : "error";
            s.detail = s.cancelled ? "" : std::move(error);
            s.level = 0;
        }
    }

    void start(ConversationMode requested)
    {
        std::lock_guard lock(mutex);
        if (busy) {
            if (requested != ConversationMode::Manual) return;
            if (mode == ConversationMode::Automatic) {
                cancelled = true;
                phase = "closing";
                return;
            }
            if (phase == "listening") finish_recording = true;
            else if (phase == "speaking" || phase == "thinking") { cancelled = true; phase = "closing"; }
            return;
        }
        reap_worker_tasks();
        if (worker_task_pending(WorkerTask::Xiaozhi)) {
            phase = "closing";
            return;
        }
        if (worker_task_pending(WorkerTask::Voice)) {
            phase = "error";
            detail = "busy";
            return;
        }
        hw_stop_music();
        cancelled = false;
        finish_recording = false;
        busy = true;
        mode = requested;
        phase = mode == ConversationMode::CheckBinding ? "checking" : "connecting";
        detail.clear(); reply.clear(); transcript.clear(); emotion.clear();
        if (!start_worker_task(WorkerTask::Xiaozhi, "xiaozhi", 32768, 4, worker, this)) {
            busy = false;
            phase = "error";
            detail = "memory";
        }
    }
} session;
}

WatchXiaozhiService::WatchXiaozhiService(esp_brookesia::system::core::System &system)
    : ServiceBase({.name="WatchXiaozhi", .description="Xiaozhi voice chat", .version="1.0.4"}), system_(system) {}

bool WatchXiaozhiService::owns_app()
{
    auto owner = system_.get_current_runtime_app_owner();
    if (owner) for (auto &app : system_.list_apps()) {
        if (app.app_id == *owner) return app.manifest.id == "watch.app.xiaozhi";
    }
    return false;
}
void WatchXiaozhiService::cancel()
{
    std::lock_guard lock(session.mutex);
    session.cancelled = true;
    session.phase = session.busy ? "closing" : "idle";
    session.detail.clear(); session.transcript.clear(); session.reply.clear(); session.emotion.clear();
}
std::vector<service::FunctionSchema> WatchXiaozhiService::get_function_schemas()
{
    return {
        {.name="Tap", .description="Start, finish recording, or interrupt a turn", .require_scheduler=false},
        {.name="GetState", .description="Read the active turn", .require_scheduler=false,
         .return_value=service::FunctionReturnSchema{.type=service::FunctionValueType::Object}},
        {.name="CheckBinding", .description="Check device binding without opening a voice channel", .require_scheduler=false},
        {.name="StartAuto", .description="Open foreground voice chat with automatic endpoint detection", .require_scheduler=false},
    };
}
WatchXiaozhiService::FunctionHandlerMap WatchXiaozhiService::get_function_handlers()
{
    using Params = service::FunctionParameterMap;
    using Result = service::FunctionResult;
    return {
        [this](Params &&) -> Result {
            if (!owns_app()) return {.error_message="Xiaozhi app required"};
            session.start(ConversationMode::Manual);
            return {.success=true};
        },
        [this](Params &&) -> Result {
            if (!owns_app()) return {.error_message="Xiaozhi app required"};
            reap_worker_tasks();
            std::lock_guard lock(session.mutex);
            const std::string effective_phase =
                (!session.busy && worker_task_pending(WorkerTask::Xiaozhi)) ? "closing" : session.phase;
            return {.success=true, .data=xiaozhi::json::object{
                {"phase",effective_phase},{"detail",session.detail},{"reply",session.reply},
                {"transcript",session.transcript},{"emotion",session.emotion},{"level",session.level}}};
        },
        [this](Params &&) -> Result {
            if (!owns_app()) return {.error_message="Xiaozhi app required"};
            session.start(ConversationMode::CheckBinding);
            return {.success=true};
        },
        [this](Params &&) -> Result {
            if (!owns_app()) return {.error_message="Xiaozhi app required"};
            session.start(ConversationMode::Automatic);
            return {.success=true};
        },
    };
}
}
