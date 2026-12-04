#include "watch_services.hpp"
#include "app_config.hpp"
#include "graphics_psram.hpp"

#include <algorithm>
#include <cmath>
#include <ctime>
#include <sys/time.h>

#include "axp2101_battery.h"
#include "boot_handoff.h"
#include "esp_system.h"
#include "esp_heap_caps.h"
#include "esp_timer.h"
#include "nvs.h"
#include "watch_ble.h"
#include "utf8_text.hpp"

namespace watch::app {
namespace {
std::mutex bluetooth_access;
core::AppId bluetooth_owner = core::INVALID_APP_ID;

bool close_app_bluetooth()
{
    bluetooth_owner = core::INVALID_APP_ID;
    return watch_ble_central_close(WATCH_BLE_APP);
}
}

void release_app_bluetooth(core::AppId owner)
{
    std::lock_guard lock(bluetooth_access);
    if (bluetooth_owner == owner) close_app_bluetooth();
}

void retry_app_bluetooth_stop()
{
    std::lock_guard lock(bluetooth_access);
    if (watch_ble_role() == WATCH_BLE_APP && bluetooth_owner == core::INVALID_APP_ID) {
        watch_ble_central_close(WATCH_BLE_APP);
    }
}

uint32_t bg_color_hex(std::string_view name)
{
    if (name == "danger") return ui::SEMANTIC_DANGER;
    if (name == "warn") return ui::SEMANTIC_WARN;
    if (name == "info") return ui::SEMANTIC_INFO;
    if (name == "purple") return ui::SEMANTIC_PURPLE;
    return ui::ACCENT_PRIMARY;
}

bool BackgroundTasks::acquire(std::string_view owner, BackgroundKind kind)
{
    if (!claim) {
        claim = BackgroundClaim{std::string(owner), kind, ++generation};
        return true;
    }
    return claim->owner == owner && claim->kind == kind;
}

void BackgroundTasks::release(std::string_view owner, BackgroundKind kind)
{
    if (claim && claim->owner == owner && claim->kind == kind) claim.reset();
}

std::string runtime_manifest(core::System &system)
{
    if (auto owner = system.get_current_runtime_app_owner()) {
        if (auto app = system.get_app(*owner)) return app->manifest.id;
    }
    return {};
}

void publish_system_levels()
{
    shell.system_levels.store(static_cast<unsigned>(preferences.brightness) |
        (static_cast<unsigned>(preferences.volume) << 8) | (shell.speaker_available ? 1u << 16 : 0));
}

ClockService::ClockService(core::System &system)
    : ServiceBase({
        .name = "WatchClock", .description = "Clock for the watch and its apps", .version = "1.0.0",
    }), system_(system) {}

std::vector<service::FunctionSchema> ClockService::get_function_schemas()
{
    using Type = service::FunctionValueType;
    return {
        {
            .name = "UptimeMs",
            .description = "Read the monotonic clock in milliseconds",
            .require_scheduler = false,
            .return_value = service::FunctionReturnSchema{.type = Type::Number, .description = "Milliseconds"},
        },
        {
            .name = "SetUnixTime",
            .description = "Set the watch clock from the development host",
            .parameters = {{.name = "Seconds", .description = "Unix seconds", .type = Type::Number}},
        },
    };
}

ClockService::FunctionHandlerMap ClockService::get_function_handlers()
{
    return {
        [](service::FunctionParameterMap &&) -> service::FunctionResult {
            return {.success = true, .data = static_cast<double>(esp_timer_get_time() / 1000)};
        },
        [this](service::FunctionParameterMap &&params) -> service::FunctionResult {
            if (system_.get_current_runtime_app_owner()) {
                return {.error_message = "Host USB context required"};
            }
            const auto it = params.find("Seconds");
            const auto *seconds = it == params.end() ? nullptr : std::get_if<double>(&it->second);
            if (!seconds || !std::isfinite(*seconds) || *seconds < MIN_VALID_TIME || *seconds > 4102444800.0) {
                return {.error_message = "Expected Unix seconds between 2024 and 2100"};
            }
            const timeval time{.tv_sec = static_cast<time_t>(*seconds), .tv_usec = 0};
            if (settimeofday(&time, nullptr) != 0) {
                return {.error_message = "Could not set the watch clock"};
            }
            return {.success = true};
        },
    };
}

WatchSystemService::WatchSystemService(core::System &system)
    : ServiceBase({
        .name = "WatchSystem", .description = "Watch controls, navigation, Bluetooth, Wi-Fi and background tasks",
        .version = "1.0.8",
    }), system_(system) {}

std::vector<service::FunctionSchema> WatchSystemService::get_function_schemas()
{
    using Type = service::FunctionValueType;
    return {
        {.name = "GetControls", .description = "Read system levels and the active bottom gesture mode",
         .require_scheduler = false, .return_value = service::FunctionReturnSchema{.type = Type::Object}},
        {.name = "SetBrightness", .description = "Set system brightness, 5 to 100 percent",
         .parameters = {{.name = "Percent", .type = Type::Number}}, .require_scheduler = false},
        {.name = "SetVolume", .description = "Set system volume, 0 to 100 percent",
         .parameters = {{.name = "Percent", .type = Type::Number}}, .require_scheduler = false},
        {.name = "SetBottomMode", .description = "Override the bottom gesture while this app is foreground",
         .parameters = {{.name = "Mode", .type = Type::String}}, .require_scheduler = false},
        {.name = "SetKeepAwake", .description = "Prevent screen auto-sleep while this app is in the foreground",
         .parameters = {{.name = "Enabled", .type = Type::Boolean, .default_value = true}}, .require_scheduler = false},
        {.name = "OpenLauncher", .description = "Return to the application menu",
         .require_scheduler = false},
        {.name = "SetBackgroundTask",
         .description = "Opt-in to native background hosting (audio or timer) after app exit",
         .parameters = {
             {.name = "Kind", .type = Type::String},
             {.name = "Label", .type = Type::String, .default_value = std::string{""}},
             {.name = "Phase", .type = Type::String, .default_value = std::string{""}},
             {.name = "RemainingMs", .type = Type::Number, .default_value = 0.0},
             {.name = "DurationMs", .type = Type::Number, .default_value = 0.0},
             {.name = "DoneText", .type = Type::String, .default_value = std::string{""}},
             {.name = "Color", .type = Type::String, .default_value = std::string{"accent"}},
         }, .require_scheduler = false},
        {.name = "ClearBackgroundTask",
         .description = "Release a background hosting claim so exiting frees all resources",
         .parameters = {{.name = "Kind", .type = Type::String}}, .require_scheduler = false},
        {.name = "GetBackgroundTask",
         .description = "Query native background hosting state, including this app's timer completion",
         .parameters = {{.name = "Kind", .type = Type::String}},
         .require_scheduler = false, .return_value = service::FunctionReturnSchema{.type = Type::Object}},
        {.name = "EnterFlashMode",
         .description = "Show or hide the full-screen firmware update notice before USB flashing",
         .parameters = {{.name = "Active", .type = Type::Boolean, .default_value = true}},
         .require_scheduler = false},
        {.name = "RestartToRecovery", .description = "Restart into the local USB recovery system",
         .require_scheduler = false},
        {.name = "SetStandbyMode", .description = "Request the standby mode while this app remains open",
         .parameters = {{.name = "Mode", .type = Type::String}}, .require_scheduler = false},
        {.name = "RequestBackground",
         .description = "Request the background slot before starting a timer, playback or receiver",
         .parameters = {{.name = "Kind", .type = Type::String}}, .require_scheduler = false,
         .return_value = service::FunctionReturnSchema{.type = Type::Object}},
        {.name = "RequestWiFiHotspot", .description = "Request a temporary hotspot for the foreground app",
         .require_scheduler = false, .return_value = service::FunctionReturnSchema{.type = Type::Object}},
        {.name = "GetWiFiHotspot", .description = "Read the calling app's hotspot status",
         .require_scheduler = false, .return_value = service::FunctionReturnSchema{.type = Type::Object}},
        {.name = "ReleaseWiFiHotspot", .description = "Release the calling app's hotspot",
         .require_scheduler = false},
        {.name = "RequestBluetooth", .description = "Request BLE central access for the foreground app",
         .require_scheduler = false},
        {.name = "GetBluetoothState", .description = "Read the app's Bluetooth state and discovery results",
         .require_scheduler = false, .return_value = service::FunctionReturnSchema{.type = Type::Object}},
        {.name = "ScanBluetooth", .description = "Discover nearby connectable BLE devices",
         .require_scheduler = false},
        {.name = "ConnectBluetooth", .description = "Connect to a BLE device discovered by the calling app",
         .parameters = {{.name = "Address", .type = Type::String}}, .require_scheduler = false},
        {.name = "DisconnectBluetooth", .description = "Disconnect the app's BLE device",
         .require_scheduler = false},
        {.name = "ReleaseBluetooth", .description = "Release the app's Bluetooth access",
         .require_scheduler = false},
        {.name = "GetWiFiState", .description = "Read system Wi-Fi station connection status",
         .require_scheduler = false, .return_value = service::FunctionReturnSchema{.type = Type::Object}},
        {.name = "RequestWiFiConnection", .description = "Ask ETOS to connect once to its most recent saved Wi-Fi network",
         .require_scheduler = false},
    };
}

WatchSystemService::FunctionHandlerMap WatchSystemService::get_function_handlers()
{
    const auto hotspot_info = [](const WifiHotspotInfo &info) {
        return boost::json::object{{"active", true}, {"ssid", info.name}, {"ip", info.ip},
                                   {"shared", info.shared}, {"password", info.shared ? "" : info.password}};
    };
    return {
        [](service::FunctionParameterMap &&) -> service::FunctionResult {
            const auto levels = shell.system_levels.load();
            return {.success = true, .data = boost::json::object{
                {"brightness", levels & 0xff}, {"volume", (levels >> 8) & 0xff},
                {"speaker_available", (levels & (1u << 16)) != 0}, {"language", shell.language_code.load()},
                {"bottom_mode", bottom_modes[static_cast<size_t>(shell.effective_bottom.load())]},
                {"power_mode", power_mode_name(shell.power_mode.load())},
            }};
        },
        [](service::FunctionParameterMap &&params) { return set_level(params, Action::Brightness, 5); },
        [](service::FunctionParameterMap &&params) { return set_level(params, Action::Volume, 0); },
        [this](service::FunctionParameterMap &&params) -> service::FunctionResult {
            auto owner = system_.get_current_runtime_app_owner();
            if (!owner) {
                return {.error_message = "A runtime app context is required"};
            }
            const auto it = params.find("Mode");
            const auto *mode = it == params.end() ? nullptr : std::get_if<std::string>(&it->second);
            const auto match = mode ? std::ranges::find(bottom_modes, *mode) : bottom_modes.end();
            if (match == bottom_modes.end()) {
                return {.error_message = "Expected visible, hidden, disabled or inherit"};
            }
            return enqueue({Action::SetAppBottomMode, *owner, static_cast<int>(match - bottom_modes.begin())});
        },
        [this](service::FunctionParameterMap &&params) -> service::FunctionResult {
            auto owner = system_.get_current_runtime_app_owner();
            if (!owner) {
                return {.error_message = "A runtime app context is required"};
            }
            bool enabled = true;
            if (const auto it = params.find("Enabled"); it != params.end()) {
                if (const auto *b = std::get_if<bool>(&it->second)) {
                    enabled = *b;
                }
            }
            return enqueue({Action::SetAppKeepAwake, *owner, enabled ? 1 : 0});
        },
        [this](service::FunctionParameterMap &&) -> service::FunctionResult {
            auto owner = system_.get_current_runtime_app_owner();
            if (!owner) {
                return {.error_message = "A runtime app context is required"};
            }
            return enqueue({Action::Home, *owner});
        },
        [this](service::FunctionParameterMap &&params) -> service::FunctionResult {
            return set_background_task(params);
        },
        [this](service::FunctionParameterMap &&params) -> service::FunctionResult {
            return clear_background_task(params);
        },
        [this](service::FunctionParameterMap &&params) -> service::FunctionResult {
            return get_background_task(params);
        },
        [this](service::FunctionParameterMap &&params) -> service::FunctionResult {
            if (system_.get_current_runtime_app_owner()) {
                return {.error_message = "Flash mode is only available over USB"};
            }
            bool active = true;
            if (const auto it = params.find("Active"); it != params.end()) {
                if (const auto *b = std::get_if<bool>(&it->second)) {
                    active = *b;
                }
            }
            const auto res = enqueue({Action::FlashNotice, core::INVALID_APP_ID, active ? 1 : 0});
            if (res.success) {
                vTaskDelay(pdMS_TO_TICKS(120));
            }
            return res;
        },
        [this](service::FunctionParameterMap &&) -> service::FunctionResult {
            if (system_.get_current_runtime_app_owner()) {
                return {.error_message = "Recovery restart is only available over USB"};
            }
            nvs_handle_t store;
            if (nvs_open(WATCH_BOOT_NVS_NAMESPACE, NVS_READWRITE, &store) != ESP_OK) {
                return {.error_message = "Could not open the recovery request store"};
            }
            const bool saved = nvs_set_u8(store, WATCH_BOOT_NVS_RECOVERY, 1) == ESP_OK &&
                               nvs_commit(store) == ESP_OK;
            nvs_close(store);
            if (!saved) {
                return {.error_message = "Could not save the recovery request"};
            }
            auto rollback_recovery_flag = [] {
                nvs_handle_t s;
                if (nvs_open(WATCH_BOOT_NVS_NAMESPACE, NVS_READWRITE, &s) == ESP_OK) {
                    if (nvs_erase_key(s, WATCH_BOOT_NVS_RECOVERY) == ESP_OK) nvs_commit(s);
                    nvs_close(s);
                }
            };
            esp_timer_create_args_t config = {};
            config.callback = [](void *) {
                // The persistent request leaves the current startup health marker available.
                esp_restart();
            };
            config.name = "usb_recovery";
            esp_timer_handle_t timer = nullptr;
            if (esp_timer_create(&config, &timer) != ESP_OK) {
                rollback_recovery_flag();
                return {.error_message = "Could not schedule recovery restart"};
            }
            if (esp_timer_start_once(timer, 500'000) != ESP_OK) {
                esp_timer_delete(timer);
                rollback_recovery_flag();
                return {.error_message = "Could not schedule recovery restart"};
            }
            return {.success = true};
        },
        [this](service::FunctionParameterMap &&params) -> service::FunctionResult {
            const auto owner = system_.get_current_runtime_app_owner();
            if (!owner) return {.error_message = "A runtime app context is required"};
            const auto mode = str_arg(params, "Mode");
            if (mode == "default") {
                return enqueue({Action::SetAppStandby, *owner, static_cast<int>(StandbyMode::Default)});
            }
            if (mode != "dimmed" && mode != "background") {
                return {.error_message = "Expected default, dimmed or background"};
            }
            for (const auto &app : system_.list_apps()) {
                if (app.app_id != *owner) continue;
                const auto id = app.manifest.id;
                const auto requested = mode == "dimmed" ? StandbyMode::Dimmed : StandbyMode::Background;
                const auto configured = app_config::configured_standby(id);
                if (app_config::declared(id, "standby_mode") &&
                        (configured == requested || (!configured && requested == StandbyMode::Dimmed))) {
                    return enqueue({Action::SetAppStandby, *owner, static_cast<int>(requested)});
                }
                break;
            }
            return {.error_message = "Standby mode is not allowed in App Management"};
        },
        [this](service::FunctionParameterMap &&params) -> service::FunctionResult {
            const auto owner = current_owner_manifest();
            const auto foreground = system_.get_active_app();
            if (owner.empty() || !foreground || foreground->manifest.id != owner)
                return {.error_message = "Only the foreground app can request background access"};
            const auto kind = str_arg(params, "Kind");
            BackgroundKind requested;
            if (kind == "timer") requested = BackgroundKind::Timer;
            else if (kind == "audio") requested = BackgroundKind::Audio;
            else if (kind == "receiver") requested = BackgroundKind::Receiver;
            else return {.error_message = "Expected Kind to be timer, audio or receiver"};
            if (requested == BackgroundKind::Receiver && !system_apps::is_espagent(owner))
                return {.error_message = "ESPAgent required"};
            std::lock_guard lock(bg_tasks.mutex);
            const bool granted = !bg_tasks.claim ||
                (bg_tasks.claim->owner == owner && bg_tasks.claim->kind == requested);
            if (!granted) bg_tasks.request = BackgroundRequest{*bg_tasks.claim, {owner, requested}};
            return {.success = true, .data = boost::json::object{{"granted", granted}}};
        },
        [this, hotspot_info](service::FunctionParameterMap &&) -> service::FunctionResult {
            const auto owner = current_owner_manifest();
            const auto foreground = system_.get_active_app();
            if (owner.empty() || !foreground || owner != foreground->manifest.id || shell.in_standby())
                return {.error_message = "Only the awake foreground app can request a hotspot"};
            auto info = preferences.acquire_hotspot(owner, HotspotUse::Foreground);
            if (!info) return {.error_message = info.error()};
            return {.success = true, .data = hotspot_info(*info)};
        },
        [this, hotspot_info](service::FunctionParameterMap &&) -> service::FunctionResult {
            const auto owner = current_owner_manifest();
            if (owner.empty()) return {.error_message = "A runtime app context is required"};
            const auto info = preferences.app_hotspot(owner, HotspotUse::Foreground);
            return {.success = true, .data = info ? hotspot_info(*info) : boost::json::object{{"active", false}}};
        },
        [this](service::FunctionParameterMap &&) -> service::FunctionResult {
            const auto owner = current_owner_manifest();
            if (owner.empty()) return {.error_message = "A runtime app context is required"};
            if (!preferences.release_hotspot(owner, HotspotUse::Foreground))
                return {.error_message = "Wi-Fi hotspot shutdown pending"};
            return {.success = true};
        },
        [this](service::FunctionParameterMap &&p) { return bluetooth_control(BluetoothAction::Request, p); },
        [this](service::FunctionParameterMap &&p) { return bluetooth_control(BluetoothAction::State, p); },
        [this](service::FunctionParameterMap &&p) { return bluetooth_control(BluetoothAction::Scan, p); },
        [this](service::FunctionParameterMap &&p) { return bluetooth_control(BluetoothAction::Connect, p); },
        [this](service::FunctionParameterMap &&p) { return bluetooth_control(BluetoothAction::Disconnect, p); },
        [this](service::FunctionParameterMap &&p) { return bluetooth_control(BluetoothAction::Release, p); },
        [](service::FunctionParameterMap &&) -> service::FunctionResult {
            const auto wifi = preferences.wifi_station_state();
            return {.success = true, .data = boost::json::object{
                {"enabled", wifi.enabled}, {"connected", wifi.connected}, {"connecting", wifi.connecting},
                {"state", wifi.state}}};
        },
        [this](service::FunctionParameterMap &&) -> service::FunctionResult {
            const auto owner = system_.get_current_runtime_app_owner();
            const auto app = owner ? system_.get_app(*owner) : std::nullopt;
            if (!app || (app->state != core::AppState::Starting && app->state != core::AppState::Running) ||
                    shell.in_standby()) {
                return {.error_message = "An awake runtime app must request Wi-Fi"};
            }
            shell.wifi_connect_request.store(*owner);
            return {.success = true};
        },
    };
}

service::FunctionResult WatchSystemService::bluetooth_control(
    BluetoothAction action, const service::FunctionParameterMap &params)
{
    const auto owner = system_.get_current_runtime_app_owner();
    if (!owner) return {.error_message = "A runtime app context is required"};
    const auto foreground = action == BluetoothAction::Request ? system_.get_active_app() : std::nullopt;
    std::lock_guard lock(bluetooth_access);
    if (action == BluetoothAction::Release) {
        if (bluetooth_owner == *owner && !close_app_bluetooth()) return {.error_message = "Bluetooth stop pending"};
        return {.success = true};
    }
    if (action == BluetoothAction::Request) {
        if (!foreground || foreground->app_id != *owner || shell.in_standby())
            return {.error_message = "Only the awake foreground app can request Bluetooth"};
        if (bluetooth_owner != core::INVALID_APP_ID && bluetooth_owner != *owner)
            return {.error_message = "Bluetooth busy"};
        const auto result = watch_ble_central_open(WATCH_BLE_APP);
        if (result != ESP_OK)
            return {.error_message = result == ESP_ERR_INVALID_STATE ? "Bluetooth busy" : esp_err_to_name(result)};
        bluetooth_owner = *owner;
        return {.success = true};
    }
    if (action == BluetoothAction::State) {
        if (bluetooth_owner != *owner) return {.success = true, .data = boost::json::object{{"active", false}}};
        const auto state = watch_ble_snapshot(WATCH_BLE_APP);
        constexpr const char *states[]{"ready", "scanning", "connecting", "connected", "connect_failed"};
        boost::json::array devices;
        for (size_t i = 0; i < state.count; ++i) {
            const auto &device = state.devices[i];
            devices.emplace_back(boost::json::object{
                {"name", utf8_text(device.name, 32)}, {"address", device.address}, {"rssi", device.rssi}});
        }
        return {.success = true, .data = boost::json::object{
            {"active", true}, {"state", states[state.state]}, {"connected", state.connected}, {"devices", std::move(devices)}}};
    }
    if (bluetooth_owner != *owner) return {.error_message = "Request Bluetooth first"};
    const auto result = action == BluetoothAction::Scan ? watch_ble_scan(WATCH_BLE_APP) :
        action == BluetoothAction::Connect ? watch_ble_connect(WATCH_BLE_APP, str_arg(params, "Address").c_str()) :
        watch_ble_disconnect(WATCH_BLE_APP);
    if (result != ESP_OK) return {.error_message = esp_err_to_name(result)};
    return {.success = true};
}

std::vector<service::EventSchema> WatchSystemService::get_event_schemas()
{
    return {{.name = "Button", .description = "A button gesture assigned to the active app",
             .items = {{.name = "button", .type = service::EventItemType::String},
                       {.name = "gesture", .type = service::EventItemType::String}},
             .require_scheduler = false},
            {.name = "BackgroundDecision", .description = "Result of a background replacement request",
             .items = {{.name = "owner", .type = service::EventItemType::String},
                       {.name = "proceed", .type = service::EventItemType::Boolean}},
             .require_scheduler = false}};
}

void WatchSystemService::send_background_decision(const std::string &owner, bool proceed)
{
    publish_event("BackgroundDecision", service::EventItemMap{{"owner", owner}, {"proceed", proceed}});
}

void WatchSystemService::send_button(size_t index)
{
    if (index >= button_names.size() * gesture_names.size()) {
        return;
    }
    publish_event("Button", service::EventItemMap{
        {"button", std::string(button_names[index / 3])}, {"gesture", std::string(gesture_names[index % 3])},
    });
}

std::string WatchSystemService::str_arg(const service::FunctionParameterMap &params, const char *key, std::string_view def)
{
    if (const auto it = params.find(key); it != params.end()) {
        if (const auto *s = std::get_if<std::string>(&it->second)) {
            return *s;
        }
    }
    return std::string(def);
}

int64_t WatchSystemService::num_arg(const service::FunctionParameterMap &params, const char *key, int64_t def)
{
    if (const auto it = params.find(key); it != params.end()) {
        if (const auto *d = std::get_if<double>(&it->second); d && std::isfinite(*d) && *d >= -1e15 && *d <= 1e15) {
            return static_cast<int64_t>(std::llround(*d));
        }
    }
    return def;
}

std::string WatchSystemService::current_owner_manifest() const
{
    return runtime_manifest(system_);
}

service::FunctionResult WatchSystemService::set_background_task(const service::FunctionParameterMap &params)
{
    const std::string kind = str_arg(params, "Kind");
    const std::string owner = current_owner_manifest();
    if (owner.empty()) {
        return {.error_message = "A runtime app context is required"};
    }
    const auto clip_text = [](std::string s, size_t max_bytes) {
        if (s.size() > max_bytes) s.resize(max_bytes);
        return s;
    };
    const std::string label = clip_text(str_arg(params, "Label"), 64);
    const std::string color = clip_text(str_arg(params, "Color", kind == "audio" ? "purple" : "accent"), 24);
    std::lock_guard lock(bg_tasks.mutex);
    if (kind == "audio") {
        if (!hw_music_playing() || !bg_tasks.claim || bg_tasks.claim->kind != BackgroundKind::Audio ||
                bg_tasks.claim->owner != owner) return {.error_message = "No playback owned by this app"};
        bg_tasks.audio = {true, owner, label, color};
        return {.success = true};
    }
    if (kind == "timer") {
        constexpr int64_t MAX_TIMER_MS = 30LL * 24 * 3600 * 1000;
        const int64_t rem = std::min(num_arg(params, "RemainingMs", 0), MAX_TIMER_MS);
        if (rem <= 0) {
            return {.error_message = "Expected RemainingMs > 0"};
        }
        const int64_t dur = std::clamp(num_arg(params, "DurationMs", rem), rem, MAX_TIMER_MS);
        const int64_t now_ms = esp_timer_get_time() / 1000;
        if (!bg_tasks.acquire(owner, BackgroundKind::Timer)) return {.error_message = background_busy};
        bg_tasks.timers[owner] = {
            label, clip_text(str_arg(params, "Phase"), 48),
            clip_text(str_arg(params, "DoneText"), 96), color, now_ms + rem, dur,
        };
        return {.success = true};
    }
    return {.error_message = "Expected Kind to be audio or timer"};
}

service::FunctionResult WatchSystemService::clear_background_task(const service::FunctionParameterMap &params)
{
    const std::string kind = str_arg(params, "Kind");
    const std::string owner = current_owner_manifest();
    if (owner.empty()) return {.error_message = "A runtime app context is required"};
    std::lock_guard lock(bg_tasks.mutex);
    if ((kind == "audio" || kind == "all") && bg_tasks.audio.owner == owner) {
        bg_tasks.audio = {};
        if (!hw_music_playing()) bg_tasks.release(owner, BackgroundKind::Audio);
    }
    if (kind == "timer" || kind == "all") {
        bg_tasks.timers.erase(owner);
        bg_tasks.release(owner, BackgroundKind::Timer);
    }
    return {.success = true};
}

service::FunctionResult WatchSystemService::get_background_task(const service::FunctionParameterMap &params)
{
    const std::string kind = str_arg(params, "Kind");
    const std::string owner = kind == "timer" ? current_owner_manifest() : std::string{};
    std::lock_guard lock(bg_tasks.mutex);
    if (kind == "audio") {
        return {.success = true, .data = boost::json::object{
            {"active", bg_tasks.audio.active},
            {"owner", bg_tasks.audio.owner},
            {"label", bg_tasks.audio.label},
            {"color", bg_tasks.audio.color},
        }};
    }
    if (kind == "timer") {
        const auto it = bg_tasks.timers.find(owner);
        const bool exists = it != bg_tasks.timers.end();
        const BgTimerSlot empty{};
        const auto &timer = exists ? it->second : empty;
        const int64_t now_ms = esp_timer_get_time() / 1000;
        const int64_t rem = std::max<int64_t>(0, timer.deadline_ms - now_ms);
        return {.success = true, .data = boost::json::object{
            {"active", rem > 0},
            {"completed", exists && rem == 0},
            {"owner", exists ? owner : std::string{}},
            {"label", timer.label},
            {"phase", timer.phase},
            {"remaining_ms", rem},
            {"duration_ms", timer.duration_ms},
            {"deadline_ms", timer.deadline_ms},
            {"color", timer.color},
        }};
    }
    return {.error_message = "Expected Kind to be audio or timer"};
}

service::FunctionResult WatchSystemService::enqueue(const UiEvent &event)
{
    if (!shell.events || xQueueSend(shell.events, &event, 0) != pdTRUE) {
        return {.error_message = "Watch UI is not ready or busy"};
    }
    return {.success = true};
}

service::FunctionResult WatchSystemService::set_level(const service::FunctionParameterMap &params, Action action, int min)
{
    const auto it = params.find("Percent");
    const auto *value = it == params.end() ? nullptr : std::get_if<double>(&it->second);
    if (!value || !std::isfinite(*value) || *value < min || *value > 100 || std::floor(*value) != *value) {
        return {.error_message = "Expected an integer percentage in range"};
    }
    return enqueue({action, core::INVALID_APP_ID, static_cast<int>(*value)});
}

DiagnosticsService::DiagnosticsService()
    : ServiceBase({
        .name = "WatchDiagnostics", .description = "Read watch display and touch status", .version = "1.0.0",
    }) {}

std::vector<service::FunctionSchema> DiagnosticsService::get_function_schemas()
{
    return {{
        .name = "GetState",
        .description = "Read UI heartbeat, display transfers, touch releases, screen and launcher page",
        .require_scheduler = false,
        .return_value = service::FunctionReturnSchema{
            .type = service::FunctionValueType::Object, .description = "Watch UI state",
        },
    }, {
        .name = "GetMemoryStats",
        .description = "Read heap availability by memory capability",
        .require_scheduler = true,
        .return_value = service::FunctionReturnSchema{
            .type = service::FunctionValueType::Object, .description = "Heap sizes in bytes",
        },
    }, {
        .name = "GetPowerTelemetry",
        .description = "Read AXP2101 identity and battery telemetry registers",
        .require_scheduler = true,
        .return_value = service::FunctionReturnSchema{
            .type = service::FunctionValueType::Object, .description = "Power manager telemetry",
        },
    }};
}

DiagnosticsService::FunctionHandlerMap DiagnosticsService::get_function_handlers()
{
    return {[](service::FunctionParameterMap &&) -> service::FunctionResult {
        return {.success = true, .data = boost::json::object{
            {"screen_off", shell.screen_off()},
            {"power_mode", power_mode_name(shell.power_mode.load())},
            {"light_sleep_count", shell.light_sleep_count.load()},
            {"touch_releases", shell.touch_releases.load()},
            {"display_transfers", shell.display_transfers.load()},
            {"ui_iterations", shell.ui_iterations.load()},
            {"unix_time", static_cast<int64_t>(std::time(nullptr))},
            {"reset_reason", static_cast<int>(esp_reset_reason())},
            {"screen", shell.scene.load()},
            {"launcher_page", shell.launcher_page.load()},
            {"launcher_pages", shell.launcher_pages.load()},
            {"bottom_mode", bottom_modes[static_cast<size_t>(shell.effective_bottom.load())]},
            {"power_buttons_ready", shell.power_buttons_ready.load()},
            {"power_menu_dispatch_ms", shell.power_menu_dispatch_ms.load()},
            {"button_events", shell.button_events.load()},
            {"power_button_down", gpio_get_level(POWER_BUTTON_PIN) != 0},
            {"boot_button_down", gpio_get_level(BOOT_BUTTON_PIN) == 0},
            {"language", shell.language_code.load()},
        }};
    }, [](service::FunctionParameterMap &&) -> service::FunctionResult {
        auto memory = [](uint32_t caps) {
            multi_heap_info_t info{};
            heap_caps_get_info(&info, caps);
            return boost::json::object{
                {"free_bytes", info.total_free_bytes}, {"min_free_bytes", info.minimum_free_bytes},
                {"largest_free_block", info.largest_free_block},
            };
        };
        const auto graphics = ui::graphics_psram_stats();
        return {.success = true, .data = boost::json::object{
            {"internal_heap", memory(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT)},
            {"psram_heap", memory(MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT)},
            {"internal_dma_heap", memory(MALLOC_CAP_INTERNAL | MALLOC_CAP_DMA)},
            {"graphics_psram", boost::json::object{
                {"allocation_failures", graphics.allocation_failures},
                {"recovered_allocations", graphics.recovered_allocations},
                {"reclaimed_bytes", graphics.reclaimed_bytes},
            }},
        }};
    }, [](service::FunctionParameterMap &&) -> service::FunctionResult {
        watch_axp2101_diagnostics_t state;
        if (!watch_axp2101_read_diagnostics(&state)) {
            return {.error_message = "AXP2101 power manager is unavailable"};
        }
        return {.success = true, .data = boost::json::object{
            {"chip_id", state.chip_id},
            {"chip_id_after_stop", state.chip_id_after_stop},
            {"status1", state.status1},
            {"status2", state.status2},
            {"common_config", state.common_config},
            {"poweroff_enable", state.poweroff_enable},
            {"button_timing", state.button_timing},
            {"adc_channels", state.adc_channels},
            {"gauge_control", state.gauge_control},
            {"battery_detection", state.battery_detection},
            {"iprechg_cfg", state.iprechg_cfg},
            {"icc_cfg", state.icc_cfg},
            {"iterm_cfg", state.iterm_cfg},
            {"cv_cfg", state.cv_cfg},
            {"percentage", state.percentage},
            {"raw_gauge_percentage", state.raw_gauge_percentage},
            {"battery_mv", state.battery_mv},
            {"vbus_mv", state.vbus_mv},
            {"system_mv", state.system_mv},
        }};
    }};
}

} // namespace watch::app
