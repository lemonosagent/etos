#pragma once

#include <array>
#include <atomic>
#include <cstdint>
#include <expected>
#include <mutex>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "esp_event.h"
#include "esp_netif.h"
#include "esp_wifi.h"
#include "nvs.h"
#include "locale.hpp"
#include "watch_buttons.hpp"

namespace watch {
inline constexpr std::array SCREEN_TIMEOUTS{15, 30, 60, 120, 0};

enum class ClockFace : uint8_t {
    Analog,
    Digital,
    Orbit,
    PhotoStandby,
    TimeWeather,
    WeatherStandby,
    PhotoPure,
    WeatherSplit,
    Count,
};

inline constexpr std::array BUILTIN_CLOCK_FACES{ClockFace::Digital, ClockFace::Analog, ClockFace::Orbit};

bool wifi_station_online();
std::string standby_photo();
bool set_standby_photo(std::string_view name);
uint32_t standby_photo_revision();
void bump_standby_photo_revision();

struct Network {
    std::string ssid;
    wifi_auth_mode_t authentication;
    int8_t rssi;
};

enum class WifiAction { None, Details, Connect, Reconnect, Password, ReenterPassword };
enum class WifiMode { Station, Hotspot };
enum class HotspotUse { Foreground, Receiver };

struct WifiHotspotInfo {
    char name[33]{};
    char password[64]{};
    char ip[16]{};
    bool shared = false;
};

struct WifiAddresses {
    std::string ip;
    std::string gateway;
    std::string netmask;
    std::string dns;
    std::string backup_dns;
};

struct WifiStationState {
    bool enabled;
    bool connected;
    bool connecting;
    const char *state;
};

class Settings {
public:
    void load(bool start_wifi = true);
    void start_saved_wifi();
    void poll();
    bool enable_wifi(bool enabled, bool persist = true);
    WifiStationState wifi_station_state() const;
    void request_wifi_connection();
    void release_app_wifi();
    bool acquire_receiver_station();
    void release_receiver_station();
    WifiMode wifi_mode() const { std::lock_guard lock(wifi_mutex_); return wifi_mode_; }
    bool set_wifi_mode(WifiMode mode);
    bool wifi_hotspot_active() const { std::lock_guard lock(wifi_mutex_); return wifi_enabled.load() && wifi_mode_ == WifiMode::Hotspot; }
    std::string wifi_hotspot_name() const { std::lock_guard lock(wifi_mutex_); return hotspot_config_.name; }
    std::string wifi_hotspot_password() const { std::lock_guard lock(wifi_mutex_); return hotspot_config_.password; }
    std::string wifi_hotspot_ip() const;
    bool set_wifi_hotspot(std::string_view name, std::string_view password);
    std::expected<WifiHotspotInfo, const char *> acquire_hotspot(std::string_view owner, HotspotUse use);
    std::optional<WifiHotspotInfo> app_hotspot(std::string_view owner, HotspotUse use) const;
    bool release_hotspot(std::string_view owner, HotspotUse use);
    bool app_hotspot_active() const;
    bool scan();
    bool connect(const Network &network, std::string_view password);
    bool reconnect(const Network &network);
    bool wifi_connecting() const { std::lock_guard lock(wifi_mutex_); return connect_deadline_us_ != 0; }
    std::optional<Network> wifi_target() const;
    WifiAction wifi_action(const Network &network) const;
    std::vector<Network> saved_wifi_networks() const;
    std::vector<Network> wifi_networks_snapshot() const;
    bool wifi_network_saved(const Network &network) const;
    bool forget_wifi_network(const Network &network);
    bool preview_volume(int value);
    bool set_volume(int value);
    void set_brightness(int value);
    bool set_clock_face(ClockFace face);
    std::atomic<ClockFace> clock_face{BUILTIN_CLOCK_FACES.front()};
    void set_timeout(int seconds);
    void set_language(Language selected);
    void set_bottom_mode(BottomMode mode);
    void set_button_binding(size_t gesture, ButtonBinding binding);
    std::string wifi_status_text() const;
    std::string wifi_network_name() const;
    Text wifi_connection_status() const;
    std::optional<int> wifi_rssi() const;
    std::optional<WifiAddresses> wifi_addresses() const;

    int brightness = 65;
    int volume = 55;
    int timeout_s = 30;
    BottomMode bottom_mode = BottomMode::Hidden;
    std::array<ButtonBinding, BUTTON_GESTURES> button_bindings = DEFAULT_BUTTONS;
    std::atomic<Language> language{Language::English};
    std::atomic<bool> wifi_enabled{false};
    std::atomic<bool> wifi_connected{false};
    std::vector<Network> networks;
    std::atomic<unsigned> network_revision{0};

private:
    struct HotspotConfig {
        char name[33];
        char password[64];
    };

    static void wifi_event(void *args, esp_event_base_t base, int32_t id, void *data);
    bool prepare_wifi();
    bool start_wifi();
    bool ensure_hotspot_config();
    bool ensure_hotspot_netif();
    bool configure_hotspot(std::string_view name, std::string_view password, wifi_mode_t mode,
                           uint8_t channel, uint8_t max_clients);
    bool configure_hotspot_address(uint32_t address);
    bool stop_app_hotspot();
    bool configure_wifi_mode();
    bool start_connection(const wifi_config_t &config, bool single_attempt = false);
    bool start_connection_attempt();
    void read_networks();
    void start_time_sync();
    void stop_time_sync();
    const wifi_sta_config_t *wifi_credentials(const Network &network) const;
    void remember_network(const wifi_sta_config_t &network);
    bool save_wifi_networks(const std::vector<wifi_sta_config_t> &networks);
    void finish_failed_connection(Text status);
    void save_preferences();

    nvs_handle_t storage_ = 0;
    bool storage_ready_ = false;
    bool saved_wifi_on_ = false;
    bool app_wifi_temporary_ = false;
    bool app_wifi_stop_pending_ = false;
    bool receiver_station_ = false;
    bool wifi_storage_dirty_ = false;
    WifiMode wifi_mode_ = WifiMode::Station;
    HotspotConfig hotspot_config_{};
    esp_netif_t *station_ = nullptr;
    esp_netif_t *hotspot_ = nullptr;
    mutable std::recursive_mutex wifi_mutex_;
    std::string hotspot_owner_;
    HotspotUse hotspot_use_ = HotspotUse::Foreground;
    WifiHotspotInfo app_hotspot_{};
    bool hotspot_releasing_ = false;
    bool reconnect_after_scan_ = false;
    bool driver_initialized_ = false;
    bool time_sync_started_ = false;
    esp_event_handler_instance_t wifi_events_ = nullptr;
    esp_event_handler_instance_t ip_events_ = nullptr;
    std::vector<wifi_sta_config_t> saved_networks_;
    std::vector<std::string> rejected_networks_;
    wifi_config_t pending_network_{};
    Text wifi_status_ = text::wifi_off;
    Text connection_status_ = text::disconnected;
    std::atomic<bool> scan_done_{false};
    std::atomic<bool> connected_{false};
    std::atomic<bool> associated_{false};
    std::mutex disconnect_mutex_;
    std::optional<wifi_event_sta_disconnected_t> disconnected_;
    bool scanning_ = false;
    bool scan_requested_ = false;
    bool connect_retry_pending_ = false;
    unsigned connect_attempt_ = 0;
    unsigned connect_attempt_limit_ = 0;
    int64_t connect_deadline_us_ = 0;
    int64_t scan_deadline_us_ = 0;
};
} // namespace watch
