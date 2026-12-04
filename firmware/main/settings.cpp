#include "settings.hpp"

#include <algorithm>
#include <atomic>
#include <cstdio>
#include <cstring>
#include <mutex>
#include <utility>

#include "esp_log.h"
#include "esp_mac.h"
#include "esp_netif_sntp.h"
#include "esp_random.h"
#include "esp_timer.h"
#include "esp_wifi_default.h"
#include "watch_hardware.hpp"

namespace watch {
namespace {
constexpr char TAG[] = "WatchSettings";
constexpr int64_t SCAN_TIMEOUT_US = 12'000'000;
constexpr int64_t CONNECT_TIMEOUT_US = 8'000'000;
constexpr int64_t CONNECT_RETRY_DELAY_US = 250'000;
constexpr unsigned CONNECT_MAX_ATTEMPTS = 3;
constexpr size_t MAX_SAVED_NETWORKS = 8;
constexpr char SAVED_NETWORKS_KEY[] = "wifi_networks";
constexpr char LEGACY_NETWORK_KEY[] = "wifi_station";
constexpr char WIFI_MODE_KEY[] = "wifi_mode";
constexpr char HOTSPOT_KEY[] = "wifi_hotspot";
constexpr char STORAGE_NAMESPACE[] = "watch_prefs";
constexpr char STANDBY_PHOTO_KEY[] = "standby_photo";
constexpr auto system_hotspot_ip = ESP_IP4TOADDR(192, 168, 4, 1);

std::mutex g_standby_photo_mutex;
std::string g_standby_photo;
bool g_standby_photo_loaded = false;
std::atomic<uint32_t> g_standby_photo_rev{1};

std::string_view ssid(const wifi_sta_config_t &network)
{
    const auto *name = reinterpret_cast<const char *>(network.ssid);
    return {name, strnlen(name, sizeof(network.ssid))};
}

bool matches(const wifi_sta_config_t &saved, const Network &network)
{
    return ssid(saved) == network.ssid &&
           (saved.threshold.authmode == WIFI_AUTH_OPEN) == (network.authentication == WIFI_AUTH_OPEN);
}

bool valid_hotspot(std::string_view name, std::string_view password)
{
    return !name.empty() && name.size() <= sizeof(wifi_ap_config_t::ssid) &&
           name.find('\0') == std::string_view::npos &&
           password.size() >= 8 && password.size() < sizeof(wifi_ap_config_t::password) &&
           std::ranges::all_of(password, [](unsigned char c) { return c >= 32 && c <= 126; });
}

bool rejected_credentials(const wifi_event_sta_disconnected_t &event)
{
    return event.reason == WIFI_REASON_AUTH_FAIL || event.reason == WIFI_REASON_4WAY_HANDSHAKE_TIMEOUT ||
           (event.reason == WIFI_REASON_HANDSHAKE_TIMEOUT && event.rssi >= -70 && event.rssi < 0);
}

bool supported_network(wifi_auth_mode_t mode)
{
    switch (mode) {
    case WIFI_AUTH_OPEN:
    case WIFI_AUTH_WPA_PSK:
    case WIFI_AUTH_WPA2_PSK:
    case WIFI_AUTH_WPA_WPA2_PSK:
    case WIFI_AUTH_WPA3_PSK:
    case WIFI_AUTH_WPA2_WPA3_PSK:
        return true;
    default:
        return false;
    }
}
} // namespace

void Settings::load(bool start_wifi)
{
    storage_ready_ = nvs_open("watch_prefs", NVS_READWRITE, &storage_) == ESP_OK;
    if (!storage_ready_) {
        ESP_LOGW(TAG, "Preferences storage unavailable");
        return;
    }

    uint8_t value = 0;
    if (nvs_get_u8(storage_, "brightness", &value) == ESP_OK) {
        brightness = std::clamp<int>(value, 5, 100);
    }
    if (nvs_get_u8(storage_, "volume", &value) == ESP_OK) {
        volume = std::min<int>(value, 100);
    }
    if (nvs_get_u8(storage_, "timeout_s", &value) == ESP_OK &&
            std::ranges::find(SCREEN_TIMEOUTS, value) != SCREEN_TIMEOUTS.end()) {
        timeout_s = value;
    }
    if (nvs_get_u8(storage_, "language", &value) == ESP_OK && value == static_cast<uint8_t>(Language::Chinese)) {
        language = Language::Chinese;
    }
    if (nvs_get_u8(storage_, "bottom_mode", &value) == ESP_OK && value < static_cast<uint8_t>(BottomMode::Inherit)) {
        bottom_mode = static_cast<BottomMode>(value);
    }
    if (nvs_get_u8(storage_, "clock_face", &value) == ESP_OK && value < static_cast<uint8_t>(ClockFace::Count)) {
        clock_face = static_cast<ClockFace>(value);
    }
    auto bindings = DEFAULT_BUTTONS;
    size_t size = sizeof(bindings);
    if (nvs_get_blob(storage_, "button_bindings", bindings.data(), &size) == ESP_OK && size == sizeof(bindings) &&
            std::ranges::all_of(bindings, [](auto binding) { return binding < ButtonBinding::Count; })) {
        button_bindings = bindings;
    }
    size = 0;
    const auto saved_result = nvs_get_blob(storage_, SAVED_NETWORKS_KEY, nullptr, &size);
    if (saved_result == ESP_OK &&
            size > 0 && size % sizeof(wifi_sta_config_t) == 0 &&
            size / sizeof(wifi_sta_config_t) <= MAX_SAVED_NETWORKS) {
        saved_networks_.resize(size / sizeof(wifi_sta_config_t));
        if (nvs_get_blob(storage_, SAVED_NETWORKS_KEY, saved_networks_.data(), &size) == ESP_OK) {
            std::erase_if(saved_networks_, [](const auto &network) { return ssid(network).empty(); });
        } else {
            saved_networks_.clear();
        }
    }
    if (saved_result == ESP_ERR_NVS_NOT_FOUND) {
        wifi_sta_config_t legacy{};
        size = sizeof(legacy);
        if (nvs_get_blob(storage_, LEGACY_NETWORK_KEY, &legacy, &size) == ESP_OK &&
                size == sizeof(legacy) && !ssid(legacy).empty()) {
            saved_networks_.push_back(legacy);
            wifi_storage_dirty_ = true;
        }
    }
    HotspotConfig hotspot{};
    size = sizeof(hotspot);
    if (nvs_get_blob(storage_, HOTSPOT_KEY, &hotspot, &size) == ESP_OK && size == sizeof(hotspot) &&
            hotspot.name[sizeof(hotspot.name) - 1] == '\0' &&
            hotspot.password[sizeof(hotspot.password) - 1] == '\0' &&
            valid_hotspot(hotspot.name, hotspot.password)) {
        hotspot_config_ = hotspot;
    }
    if (nvs_get_u8(storage_, WIFI_MODE_KEY, &value) == ESP_OK && value == static_cast<uint8_t>(WifiMode::Hotspot)) {
        wifi_mode_ = WifiMode::Hotspot;
        ensure_hotspot_config();
    }
    saved_wifi_on_ = nvs_get_u8(storage_, "wifi_on", &value) == ESP_OK && value != 0;
    if (saved_wifi_on_ && start_wifi) {
        enable_wifi(true);
    }
}

bool wifi_station_online()
{
    wifi_ap_record_t access_point{};
    if (esp_wifi_sta_get_ap_info(&access_point) != ESP_OK) return false;
    auto *station = esp_netif_get_handle_from_ifkey("WIFI_STA_DEF");
    esp_netif_ip_info_t info{};
    return station && esp_netif_get_ip_info(station, &info) == ESP_OK && info.ip.addr != 0;
}

void Settings::start_saved_wifi()
{
    if (saved_wifi_on_ && !wifi_enabled) {
        enable_wifi(true);
    }
}

void Settings::save_preferences()
{
    if (!storage_ready_) {
        return;
    }
    if (nvs_set_u8(storage_, "brightness", brightness) != ESP_OK ||
            nvs_set_u8(storage_, "volume", volume) != ESP_OK ||
            nvs_set_u8(storage_, "timeout_s", timeout_s) != ESP_OK ||
            nvs_set_u8(storage_, "language", static_cast<uint8_t>(language.load())) != ESP_OK ||
            nvs_set_u8(storage_, "wifi_on", saved_wifi_on_) != ESP_OK ||
            nvs_commit(storage_) != ESP_OK) {
        ESP_LOGW(TAG, "Could not save watch preferences");
    }
}

void Settings::set_bottom_mode(BottomMode mode)
{
    bottom_mode = mode;
    if (storage_ready_ && (nvs_set_u8(storage_, "bottom_mode", static_cast<uint8_t>(mode)) != ESP_OK ||
                           nvs_commit(storage_) != ESP_OK)) {
        ESP_LOGW(TAG, "Could not save the bottom gesture setting");
    }
}

void Settings::set_button_binding(size_t gesture, ButtonBinding binding)
{
    if (gesture >= button_bindings.size()) {
        return;
    }
    button_bindings[gesture] = binding;
    if (storage_ready_ &&
            (nvs_set_blob(storage_, "button_bindings", button_bindings.data(), sizeof(button_bindings)) != ESP_OK ||
             nvs_commit(storage_) != ESP_OK)) {
        ESP_LOGW(TAG, "Could not save button bindings");
    }
}

void Settings::set_brightness(int value)
{
    value = std::clamp(value, 5, 100);
    if (value != brightness) {
        brightness = value;
        save_preferences();
    }
}

bool Settings::preview_volume(int value)
{
    if (!hw_set_speaker_volume(std::clamp(value, 0, 100))) {
        ESP_LOGW(TAG, "Could not apply speaker volume");
        return false;
    }
    return true;
}

bool Settings::set_volume(int value)
{
    value = std::clamp(value, 0, 100);
    if (!preview_volume(value)) {
        return false;
    }
    if (volume != value) {
        volume = value;
        save_preferences();
    }
    return true;
}

bool Settings::set_clock_face(ClockFace face)
{
    if (face == clock_face) return true;
    if (face >= ClockFace::Count || !storage_ready_ ||
            nvs_set_u8(storage_, "clock_face", static_cast<uint8_t>(face)) != ESP_OK ||
            nvs_commit(storage_) != ESP_OK) {
        return false;
    }
    clock_face = face;
    return true;
}

std::string standby_photo()
{
    std::lock_guard lock(g_standby_photo_mutex);
    if (!g_standby_photo_loaded) {
        g_standby_photo_loaded = true;
        nvs_handle_t h{};
        if (nvs_open(STORAGE_NAMESPACE, NVS_READONLY, &h) == ESP_OK) {
            size_t len = 0;
            if (nvs_get_str(h, STANDBY_PHOTO_KEY, nullptr, &len) == ESP_OK && len > 1 && len <= 128) {
                std::string buf(len - 1, '\0');
                if (nvs_get_str(h, STANDBY_PHOTO_KEY, buf.data(), &len) == ESP_OK) {
                    g_standby_photo = std::move(buf);
                }
            }
            nvs_close(h);
        }
    }
    return g_standby_photo;
}

bool set_standby_photo(std::string_view name)
{
    if (name.size() > 120 || name.find('/') != std::string_view::npos || name.find("..") != std::string_view::npos) {
        return false;
    }
    std::string val(name);
    std::lock_guard lock(g_standby_photo_mutex);
    nvs_handle_t h{};
    if (nvs_open(STORAGE_NAMESPACE, NVS_READWRITE, &h) != ESP_OK) {
        return false;
    }
    auto err = val.empty() ? nvs_erase_key(h, STANDBY_PHOTO_KEY) : nvs_set_str(h, STANDBY_PHOTO_KEY, val.c_str());
    if (val.empty() && err == ESP_ERR_NVS_NOT_FOUND) err = ESP_OK;
    const bool ok = (err == ESP_OK) && (nvs_commit(h) == ESP_OK);
    nvs_close(h);
    if (ok) {
        g_standby_photo = std::move(val);
        g_standby_photo_loaded = true;
        g_standby_photo_rev.fetch_add(1, std::memory_order_relaxed);
    }
    return ok;
}

uint32_t standby_photo_revision()
{
    return g_standby_photo_rev.load(std::memory_order_relaxed);
}

void bump_standby_photo_revision()
{
    g_standby_photo_rev.fetch_add(1, std::memory_order_relaxed);
}

void Settings::set_timeout(int seconds)
{
    if (seconds != timeout_s && std::ranges::find(SCREEN_TIMEOUTS, seconds) != SCREEN_TIMEOUTS.end()) {
        timeout_s = seconds;
        save_preferences();
    }
}

void Settings::set_language(Language selected)
{
    if (language != selected) {
        language = selected;
        save_preferences();
    }
}

std::string Settings::wifi_status_text() const
{
    std::lock_guard lock(wifi_mutex_);
    if (app_hotspot_active()) return text::wifi_app_hotspot_busy.get(language);
    if (receiver_station_) return text::wifi_receiver_busy.get(language);
    if (wifi_enabled && wifi_status_ != text::turn_off_failed) {
        if (wifi_hotspot_active()) return text::wifi_hotspot_on.get(language);
        if (!scanning_ && (connect_deadline_us_ ||
                (!wifi_connected && !ssid(pending_network_.sta).empty()) ||
                (wifi_connected && wifi_status_ == text::scan_ready))) {
            return connection_status_.get(language);
        }
    }
    return wifi_status_.get(language);
}

std::string Settings::wifi_network_name() const
{
    std::lock_guard lock(wifi_mutex_);
    if (!ssid(pending_network_.sta).empty()) {
        return std::string(ssid(pending_network_.sta));
    }
    return saved_networks_.empty() ? std::string{} : std::string(ssid(saved_networks_.front()));
}

std::optional<Network> Settings::wifi_target() const
{
    std::lock_guard lock(wifi_mutex_);
    if (!ssid(pending_network_.sta).empty()) {
        return Network{std::string(ssid(pending_network_.sta)), pending_network_.sta.threshold.authmode, 0};
    }
    if (!saved_networks_.empty()) {
        const auto &saved = saved_networks_.front();
        return Network{std::string(ssid(saved)), saved.threshold.authmode, 0};
    }
    return std::nullopt;
}

Text Settings::wifi_connection_status() const
{
    std::lock_guard lock(wifi_mutex_);
    if (!wifi_enabled) {
        return wifi_status_ == text::wifi_unavailable ? wifi_status_ : text::wifi_off;
    }
    return connection_status_;
}

const wifi_sta_config_t *Settings::wifi_credentials(const Network &network) const
{
    if (matches(pending_network_.sta, network)) {
        return &pending_network_.sta;
    }
    const auto saved = std::ranges::find_if(saved_networks_, [&](const auto &entry) { return matches(entry, network); });
    return saved == saved_networks_.end() ? nullptr : &*saved;
}

WifiAction Settings::wifi_action(const Network &network) const
{
    std::lock_guard lock(wifi_mutex_);
    if (!wifi_enabled || wifi_mode_ != WifiMode::Station) {
        return WifiAction::None;
    }
    if (wifi_connected && matches(pending_network_.sta, network)) {
        return WifiAction::Details;
    }
    if (scanning_ || connect_deadline_us_) return WifiAction::None;
    auto *credentials = wifi_credentials(network);
    if (network.authentication == WIFI_AUTH_OPEN) {
        return credentials ? WifiAction::Reconnect : WifiAction::Connect;
    }
    if (!credentials) {
        return WifiAction::Password;
    }
    // A newly entered key is retryable after a transient timeout, even if an older saved key was rejected.
    const bool rejected = matches(pending_network_.sta, network) ? connection_status_ == text::wifi_auth_failed :
                          std::ranges::find(rejected_networks_, network.ssid) != rejected_networks_.end();
    return rejected ? WifiAction::ReenterPassword : WifiAction::Reconnect;
}

std::vector<Network> Settings::saved_wifi_networks() const
{
    std::lock_guard lock(wifi_mutex_);
    std::vector<Network> result;
    result.reserve(saved_networks_.size());
    for (const auto &saved : saved_networks_) {
        result.push_back({std::string(ssid(saved)), saved.threshold.authmode, 0});
    }
    return result;
}

std::vector<Network> Settings::wifi_networks_snapshot() const
{
    std::lock_guard lock(wifi_mutex_);
    return networks;
}

bool Settings::wifi_network_saved(const Network &network) const
{
    std::lock_guard lock(wifi_mutex_);
    return std::ranges::any_of(saved_networks_, [&](const auto &entry) { return matches(entry, network); });
}

bool Settings::save_wifi_networks(const std::vector<wifi_sta_config_t> &networks)
{
    // An empty blob records that the last network was forgotten, including on legacy upgrades.
    const wifi_sta_config_t empty{};
    if (!storage_ready_ || nvs_set_blob(storage_, SAVED_NETWORKS_KEY, networks.empty() ? &empty : networks.data(),
                                       networks.size() * sizeof(wifi_sta_config_t)) != ESP_OK ||
            nvs_commit(storage_) != ESP_OK) {
        return false;
    }
    const auto erased = nvs_erase_key(storage_, LEGACY_NETWORK_KEY);
    if (erased != ESP_ERR_NVS_NOT_FOUND && (erased != ESP_OK || nvs_commit(storage_) != ESP_OK)) {
        ESP_LOGW(TAG, "Could not remove legacy Wi-Fi settings");
    }
    return true;
}

bool Settings::forget_wifi_network(const Network &network)
{
    std::lock_guard lock(wifi_mutex_);
    if (!wifi_network_saved(network)) return false;

    auto remaining = saved_networks_;
    std::erase_if(remaining, [&](const auto &entry) { return matches(entry, network); });
    if (!save_wifi_networks(remaining)) return false;
    saved_networks_ = std::move(remaining);
    wifi_storage_dirty_ = false;
    if (network.authentication != WIFI_AUTH_OPEN) std::erase(rejected_networks_, network.ssid);
    if (matches(pending_network_.sta, network)) {
        pending_network_ = {};
        finish_failed_connection(text::disconnected);
        stop_time_sync();
    } else {
        ++network_revision;
    }
    return true;
}

void Settings::remember_network(const wifi_sta_config_t &network)
{
    const auto name = ssid(network);
    std::erase(rejected_networks_, name);
    if (saved_networks_.empty() || std::memcmp(&saved_networks_.front(), &network, sizeof(network)) != 0) {
        std::erase_if(saved_networks_, [&](const auto &saved) {
            return ssid(saved) == name &&
                   (saved.threshold.authmode == WIFI_AUTH_OPEN) == (network.threshold.authmode == WIFI_AUTH_OPEN);
        });
        saved_networks_.insert(saved_networks_.begin(), network);
        if (saved_networks_.size() > MAX_SAVED_NETWORKS) {
            const auto &oldest = saved_networks_.back();
            if (oldest.threshold.authmode != WIFI_AUTH_OPEN) {
                std::erase(rejected_networks_, ssid(oldest));
            }
            saved_networks_.pop_back();
        }
        wifi_storage_dirty_ = true;
        ++network_revision;
    }
    if (storage_ready_ && wifi_storage_dirty_) {
        wifi_storage_dirty_ = !save_wifi_networks(saved_networks_);
        if (wifi_storage_dirty_) {
            ESP_LOGW(TAG, "Could not save Wi-Fi configuration");
        }
    }
}

bool Settings::reconnect(const Network &network)
{
    std::lock_guard lock(wifi_mutex_);
    if (wifi_action(network) != WifiAction::Reconnect) {
        return false;
    }
    wifi_config_t config{};
    config.sta = *wifi_credentials(network);
    return start_connection(config);
}

WifiStationState Settings::wifi_station_state() const
{
    std::lock_guard lock(wifi_mutex_);
    const auto state = [this] {
        if (wifi_connected) return "connected";
        if (wifi_connecting()) return "connecting";
        if (wifi_mode_ == WifiMode::Hotspot) return "hotspot";
        if (!hotspot_owner_.empty() || scanning_) return "busy";
        if (saved_networks_.empty()) return "no_saved_network";
        if (connection_status_ == text::wifi_auth_failed) return "authentication_failed";
        if (connection_status_ == text::connection_timeout) return "timeout";
        if (connection_status_ == text::connect_failed || wifi_status_ == text::wifi_unavailable) return "failed";
        return wifi_enabled ? "disconnected" : "disabled";
    }();
    return {wifi_enabled, wifi_connected, wifi_connecting(), state};
}

void Settings::request_wifi_connection()
{
    std::lock_guard lock(wifi_mutex_);
    if (wifi_mode_ != WifiMode::Station || !hotspot_owner_.empty() || scanning_) return;
    if (wifi_connected || wifi_connecting()) {
        app_wifi_stop_pending_ = false;
        return;
    }
    if (saved_networks_.empty()) return;
    const auto &saved = saved_networks_.front();
    if (std::ranges::find(rejected_networks_, ssid(saved)) != rejected_networks_.end()) {
        connection_status_ = text::wifi_auth_failed;
        return;
    }
    if (!wifi_enabled) {
        if (!start_wifi()) return;
        app_wifi_temporary_ = !saved_wifi_on_;
    }
    wifi_config_t config{};
    config.sta = saved;
    if (!start_connection(config, true)) release_app_wifi();
}

void Settings::release_app_wifi()
{
    std::lock_guard lock(wifi_mutex_);
    if (app_wifi_temporary_) {
        app_wifi_stop_pending_ = true;
        if (!receiver_station_) enable_wifi(false, false);
    }
}

bool Settings::acquire_receiver_station()
{
    std::lock_guard lock(wifi_mutex_);
    if (wifi_mode_ != WifiMode::Station || !wifi_connected) return false;
    receiver_station_ = true;
    return true;
}

void Settings::release_receiver_station()
{
    std::lock_guard lock(wifi_mutex_);
    receiver_station_ = false;
    if (app_wifi_stop_pending_) release_app_wifi();
}

std::optional<int> Settings::wifi_rssi() const
{
    std::lock_guard lock(wifi_mutex_);
    wifi_ap_record_t access_point{};
    if (!wifi_enabled || esp_wifi_sta_get_ap_info(&access_point) != ESP_OK || access_point.rssi >= 0) {
        return std::nullopt;
    }
    return access_point.rssi;
}

std::optional<WifiAddresses> Settings::wifi_addresses() const
{
    std::lock_guard lock(wifi_mutex_);
    esp_netif_ip_info_t addresses{};
    if (!wifi_enabled || !wifi_connected || !station_ ||
            esp_netif_get_ip_info(station_, &addresses) != ESP_OK || addresses.ip.addr == 0) {
        return std::nullopt;
    }

    auto format_address = [](const esp_ip4_addr_t &address) -> std::string {
        char text[IP4ADDR_STRLEN_MAX];
        if (address.addr != 0 && esp_ip4addr_ntoa(&address, text, sizeof(text))) {
            return text;
        }
        return {};
    };
    auto read_dns = [this, &format_address](esp_netif_dns_type_t type) -> std::string {
        esp_netif_dns_info_t entry{};
        if (esp_netif_get_dns_info(station_, type, &entry) == ESP_OK && entry.ip.type == ESP_IPADDR_TYPE_V4) {
            return format_address(entry.ip.u_addr.ip4);
        }
        return {};
    };

    return WifiAddresses{
        format_address(addresses.ip),
        format_address(addresses.gw),
        format_address(addresses.netmask),
        read_dns(ESP_NETIF_DNS_MAIN),
        read_dns(ESP_NETIF_DNS_BACKUP),
    };
}

std::string Settings::wifi_hotspot_ip() const
{
    std::lock_guard lock(wifi_mutex_);
    esp_netif_ip_info_t info{};
    char address[IP4ADDR_STRLEN_MAX]{};
    if (wifi_hotspot_active() && hotspot_ && esp_netif_is_netif_up(hotspot_) &&
            esp_netif_get_ip_info(hotspot_, &info) == ESP_OK && info.ip.addr != 0) {
        esp_ip4addr_ntoa(&info.ip, address, sizeof(address));
    }
    return address;
}

void Settings::wifi_event(void *args, esp_event_base_t base, int32_t id, void *data)
{
    auto &self = *static_cast<Settings *>(args);
    if (base == WIFI_EVENT && id == WIFI_EVENT_SCAN_DONE) {
        const auto *result = static_cast<const wifi_event_sta_scan_done_t *>(data);
        if (result && result->status == 0) {
            self.scan_done_.store(true);
        }
    } else if (base == WIFI_EVENT && id == WIFI_EVENT_STA_CONNECTED) {
        self.associated_.store(true);
    } else if (base == WIFI_EVENT && id == WIFI_EVENT_STA_DISCONNECTED) {
        if (const auto *event = static_cast<const wifi_event_sta_disconnected_t *>(data)) {
            std::lock_guard lock(self.disconnect_mutex_);
            self.disconnected_ = *event;
        }
    } else if (base == IP_EVENT && id == IP_EVENT_STA_GOT_IP) {
        const auto *event = static_cast<const ip_event_got_ip_t *>(data);
        if (event && event->esp_netif == self.station_) {
            self.connected_.store(true);
        }
    }
}

bool Settings::prepare_wifi()
{
    if (driver_initialized_) {
        return true;
    }
    const auto netif_result = esp_netif_init();
    if (netif_result != ESP_OK && netif_result != ESP_ERR_INVALID_STATE) {
        return false;
    }
    const auto loop_result = esp_event_loop_create_default();
    if (loop_result != ESP_OK && loop_result != ESP_ERR_INVALID_STATE) {
        return false;
    }
    const esp_netif_config_t station_config = ESP_NETIF_DEFAULT_WIFI_STA();
    station_ = esp_netif_new(&station_config);
    if (!station_) {
        return false;
    }
    if (esp_netif_attach_wifi_station(station_) != ESP_OK || esp_wifi_set_default_wifi_sta_handlers() != ESP_OK) {
        esp_netif_destroy_default_wifi(station_);
        station_ = nullptr;
        return false;
    }
    wifi_init_config_t config = WIFI_INIT_CONFIG_DEFAULT();
    config.static_rx_buf_num = 6;
    config.dynamic_rx_buf_num = 12;
    if (config.tx_buf_type != 0) config.dynamic_tx_buf_num = 12;
    config.rx_ba_win = std::min(config.rx_ba_win, 2 * config.static_rx_buf_num);
    const bool driver_ok = esp_wifi_init(&config) == ESP_OK;
    if (!driver_ok ||
            esp_event_handler_instance_register(WIFI_EVENT, ESP_EVENT_ANY_ID, wifi_event, this, &wifi_events_) != ESP_OK ||
            esp_event_handler_instance_register(IP_EVENT, IP_EVENT_STA_GOT_IP, wifi_event, this, &ip_events_) != ESP_OK ||
            esp_wifi_set_storage(WIFI_STORAGE_RAM) != ESP_OK) {
        if (wifi_events_) {
            esp_event_handler_instance_unregister(WIFI_EVENT, ESP_EVENT_ANY_ID, wifi_events_);
            wifi_events_ = nullptr;
        }
        if (ip_events_) {
            esp_event_handler_instance_unregister(IP_EVENT, IP_EVENT_STA_GOT_IP, ip_events_);
            ip_events_ = nullptr;
        }
        if (driver_ok) {
            esp_wifi_deinit();
        }
        esp_netif_destroy_default_wifi(station_);
        station_ = nullptr;
        return false;
    }
    driver_initialized_ = true;
    return true;
}

bool Settings::ensure_hotspot_config()
{
    if (hotspot_config_.name[0]) return true;

    uint8_t mac[6]{};
    if (esp_read_mac(mac, ESP_MAC_WIFI_SOFTAP) != ESP_OK) return false;
    char name[16];
    std::snprintf(name, sizeof(name), "ETOS-%02X%02X", unsigned(mac[4]), unsigned(mac[5]));
    constexpr std::string_view alphabet = "ABCDEFGHJKLMNPQRSTUVWXYZ23456789";
    std::array<uint8_t, 12> random{};
    esp_fill_random(random.data(), random.size());
    std::array<char, random.size()> password{};
    std::ranges::transform(random, password.begin(), [&](uint8_t byte) { return alphabet[byte % alphabet.size()]; });
    return set_wifi_hotspot(name, {password.data(), password.size()});
}

bool Settings::ensure_hotspot_netif()
{
    if (hotspot_) return true;
    const esp_netif_config_t netif_config = ESP_NETIF_DEFAULT_WIFI_AP();
    auto *netif = esp_netif_new(&netif_config);
    if (!netif) return false;
    if (esp_netif_attach_wifi_ap(netif) != ESP_OK || esp_wifi_set_default_wifi_ap_handlers() != ESP_OK) {
        esp_netif_destroy_default_wifi(netif);
        return false;
    }
    hotspot_ = netif;
    return true;
}

bool Settings::configure_hotspot_address(uint32_t address)
{
    esp_netif_ip_info_t current{};
    if (esp_netif_get_ip_info(hotspot_, &current) != ESP_OK) return false;
    if (current.ip.addr == address) {
        esp_netif_dhcp_status_t dhcp{};
        return esp_netif_dhcps_get_status(hotspot_, &dhcp) == ESP_OK &&
               (dhcp != ESP_NETIF_DHCP_STOPPED || esp_netif_dhcps_start(hotspot_) == ESP_OK);
    }
    const auto stopped = esp_netif_dhcps_stop(hotspot_);
    if (stopped != ESP_OK && stopped != ESP_ERR_ESP_NETIF_DHCP_ALREADY_STOPPED) return false;
    const esp_netif_ip_info_t config{{address}, {ESP_IP4TOADDR(255, 255, 255, 0)}, {address}};
    const auto configured = esp_netif_set_ip_info(hotspot_, &config);
    const auto restarted = esp_netif_dhcps_start(hotspot_);
    return configured == ESP_OK && restarted == ESP_OK;
}

bool Settings::configure_hotspot(std::string_view name, std::string_view password, wifi_mode_t mode,
                                 uint8_t channel, uint8_t max_clients)
{
    wifi_config_t config{};
    std::memcpy(config.ap.ssid, name.data(), name.size());
    std::memcpy(config.ap.password, password.data(), password.size());
    config.ap.ssid_len = name.size();
    config.ap.channel = channel;
    config.ap.authmode = WIFI_AUTH_WPA2_PSK;
    config.ap.max_connection = max_clients;
    config.ap.beacon_interval = 100;
    config.ap.pmf_cfg.capable = true;
    auto result = esp_wifi_set_mode(mode);
    if (result == ESP_OK) result = esp_wifi_set_config(WIFI_IF_AP, &config);
    if (result != ESP_OK) ESP_LOGW(TAG, "Could not configure hotspot: %s", esp_err_to_name(result));
    return result == ESP_OK;
}

bool Settings::configure_wifi_mode()
{
    if (wifi_mode_ == WifiMode::Station) return esp_wifi_set_mode(WIFI_MODE_STA) == ESP_OK;
    return ensure_hotspot_config() && ensure_hotspot_netif() &&
           configure_hotspot_address(system_hotspot_ip) &&
           configure_hotspot(wifi_hotspot_name(), wifi_hotspot_password(), WIFI_MODE_AP, 1, 4);
}

std::expected<WifiHotspotInfo, const char *> Settings::acquire_hotspot(std::string_view owner, HotspotUse use)
{
    std::lock_guard lock(wifi_mutex_);
    if (owner.empty()) return std::unexpected("App required");
    if (!hotspot_owner_.empty()) {
        if (hotspot_owner_ == owner && hotspot_use_ == use && !hotspot_releasing_) return app_hotspot_;
        return std::unexpected("Wi-Fi hotspot unavailable: in use");
    }
    std::string new_owner(owner);
    WifiHotspotInfo info{};
    info.shared = wifi_hotspot_active();
    if (info.shared) {
        std::memcpy(info.name, hotspot_config_.name, sizeof(info.name));
        std::memcpy(info.password, hotspot_config_.password, sizeof(info.password));
    } else {
        if (!prepare_wifi() || !ensure_hotspot_netif()) return std::unexpected("Wi-Fi hotspot unavailable");
        uint8_t mac[6]{};
        if (esp_read_mac(mac, ESP_MAC_WIFI_SOFTAP) != ESP_OK) return std::unexpected("Wi-Fi hotspot unavailable");
        std::snprintf(info.name, sizeof(info.name), use == HotspotUse::Receiver ? "ETOS iPhone %02X%02X" : "ETOS App %02X%02X",
            unsigned(mac[4]), unsigned(mac[5]));
        constexpr std::string_view hex = "0123456789abcdef";
        std::array<uint8_t, 12> random{};
        esp_fill_random(random.data(), random.size());
        for (size_t i = 0; i < random.size(); ++i) {
            info.password[i * 2] = hex[random[i] >> 4];
            info.password[i * 2 + 1] = hex[random[i] & 0xf];
        }

        esp_netif_ip_info_t station_ip{};
        if (wifi_enabled) esp_netif_get_ip_info(station_, &station_ip);
        constexpr uint32_t ap_mask = ESP_IP4TOADDR(255, 255, 255, 0);
        constexpr uint32_t candidates[]{ESP_IP4TOADDR(172, 30, 42, 1), ESP_IP4TOADDR(192, 168, 240, 1),
                                        ESP_IP4TOADDR(10, 143, 42, 1)};
        const auto mask = station_ip.netmask.addr & ap_mask;
        const auto available = std::ranges::find_if(candidates, [&](uint32_t ip) {
            return station_ip.ip.addr == 0 || (ip & mask) != (station_ip.ip.addr & mask);
        });
        if (available == std::end(candidates) || !configure_hotspot_address(*available)) {
            return std::unexpected("Wi-Fi hotspot unavailable: address conflict");
        }
        uint8_t channel = 1;
        wifi_second_chan_t secondary{};
        if (wifi_enabled && esp_wifi_get_channel(&channel, &secondary) != ESP_OK) channel = 1;
        if (!configure_hotspot(info.name, info.password, wifi_enabled ? WIFI_MODE_APSTA : WIFI_MODE_AP,
                               channel ? channel : 1, 1) ||
                (!wifi_enabled && esp_wifi_start() != ESP_OK)) {
            hotspot_owner_ = std::move(new_owner);
            hotspot_use_ = use;
            stop_app_hotspot();
            return std::unexpected("Wi-Fi hotspot unavailable");
        }
    }
    esp_netif_ip_info_t address{};
    const bool have_ip = esp_netif_get_ip_info(hotspot_, &address) == ESP_OK && address.ip.addr;
    hotspot_owner_ = std::move(new_owner);
    hotspot_use_ = use;
    if (have_ip) esp_ip4addr_ntoa(&address.ip, info.ip, sizeof(info.ip));
    app_hotspot_ = info;
    if (!have_ip) {
        stop_app_hotspot();
        return std::unexpected("Wi-Fi hotspot unavailable: no address");
    }
    ESP_LOGI(TAG, "App hotspot %s for %s (%s)", info.shared ? "shared" : "started", hotspot_owner_.c_str(), info.ip);
    return info;
}

std::optional<WifiHotspotInfo> Settings::app_hotspot(std::string_view owner, HotspotUse use) const
{
    std::lock_guard lock(wifi_mutex_);
    if (owner.empty() || hotspot_owner_ != owner || hotspot_use_ != use || hotspot_releasing_) return std::nullopt;
    return app_hotspot_;
}

bool Settings::app_hotspot_active() const
{
    std::lock_guard lock(wifi_mutex_);
    return !hotspot_owner_.empty();
}

bool Settings::stop_app_hotspot()
{
    if (!app_hotspot_.shared) {
        const auto stopped = wifi_enabled ? esp_wifi_set_mode(WIFI_MODE_STA) : esp_wifi_stop();
        if (stopped != ESP_OK && stopped != ESP_ERR_WIFI_NOT_STARTED) {
            if (!hotspot_releasing_) ESP_LOGW(TAG, "Could not release app hotspot: %s", esp_err_to_name(stopped));
            hotspot_releasing_ = true;
            return false;
        }
    }
    ESP_LOGI(TAG, "App hotspot released for %s", hotspot_owner_.c_str());
    hotspot_owner_.clear();
    app_hotspot_ = {};
    hotspot_releasing_ = false;
    return true;
}

bool Settings::release_hotspot(std::string_view owner, HotspotUse use)
{
    std::lock_guard lock(wifi_mutex_);
    if (owner.empty() || hotspot_owner_ != owner || hotspot_use_ != use) return true;
    return stop_app_hotspot();
}

bool Settings::set_wifi_mode(WifiMode mode)
{
    std::lock_guard lock(wifi_mutex_);
    if (mode == wifi_mode_) return true;
    if (!hotspot_owner_.empty() || receiver_station_) return false;
    if (mode == WifiMode::Hotspot && !ensure_hotspot_config()) return false;

    const bool running = wifi_enabled;
    if (running && !enable_wifi(false, false)) return false;
    const auto previous = std::exchange(wifi_mode_, mode);
    if ((!running || enable_wifi(true, false)) &&
            (!storage_ready_ || (nvs_set_u8(storage_, WIFI_MODE_KEY, static_cast<uint8_t>(mode)) == ESP_OK &&
                                 nvs_commit(storage_) == ESP_OK))) {
        return true;
    }

    if (wifi_enabled && !enable_wifi(false, false)) return false;
    wifi_mode_ = previous;
    if (running) enable_wifi(true, false);
    return false;
}

bool Settings::set_wifi_hotspot(std::string_view name, std::string_view password)
{
    std::lock_guard lock(wifi_mutex_);
    if (!valid_hotspot(name, password)) return false;
    if (name == wifi_hotspot_name() && password == wifi_hotspot_password()) return true;
    if (app_hotspot_.shared) return false;

    HotspotConfig config{};
    std::memcpy(config.name, name.data(), name.size());
    std::memcpy(config.password, password.data(), password.size());
    const bool running = wifi_hotspot_active();
    if (running && !enable_wifi(false, false)) return false;
    const auto previous = std::exchange(hotspot_config_, config);
    if ((!running || enable_wifi(true, false)) &&
            (!storage_ready_ || (nvs_set_blob(storage_, HOTSPOT_KEY, &config, sizeof(config)) == ESP_OK &&
                                 nvs_commit(storage_) == ESP_OK))) {
        return true;
    }

    if (wifi_enabled && running && !enable_wifi(false, false)) return false;
    hotspot_config_ = previous;
    if (running) enable_wifi(true, false);
    return false;
}

bool Settings::start_wifi()
{
    if (!prepare_wifi() || !configure_wifi_mode() || esp_wifi_start() != ESP_OK) {
        wifi_status_ = text::wifi_unavailable;
        return false;
    }
    wifi_enabled = true;
    wifi_status_ = text::scan_ready;
    connection_status_ = text::disconnected;
    return true;
}

bool Settings::enable_wifi(bool enabled, bool persist)
{
    std::lock_guard lock(wifi_mutex_);
    if (enabled == wifi_enabled) {
        if (persist && saved_wifi_on_ != enabled) {
            saved_wifi_on_ = enabled;
            app_wifi_temporary_ = app_wifi_stop_pending_ = false;
            save_preferences();
        }
        return true;
    }
    if (!hotspot_owner_.empty() || (!enabled && receiver_station_)) return false;
    if (enabled) {
        if (!start_wifi()) return false;
        if (auto target = wifi_mode_ == WifiMode::Station ? wifi_target() : std::nullopt) {
            if (wifi_action(*target) == WifiAction::ReenterPassword) {
                connection_status_ = text::wifi_auth_failed;
            } else {
                reconnect(*target);
            }
        }
    } else {
        if (esp_wifi_stop() != ESP_OK) {
            wifi_status_ = text::turn_off_failed;
            return false;
        }
        wifi_enabled = false;
        wifi_connected = false;
        app_wifi_temporary_ = app_wifi_stop_pending_ = false;
        stop_time_sync();
        wifi_status_ = text::wifi_off;
        pending_network_ = {};
        connect_deadline_us_ = 0;
        connect_retry_pending_ = false;
        scanning_ = false;
        scan_requested_ = false;
        connected_.store(false);
        associated_.store(false);
        {
            std::lock_guard lock(disconnect_mutex_);
            disconnected_.reset();
        }
        scan_done_.store(false);
        networks.clear();
        ++network_revision;
    }
    if (persist) {
        saved_wifi_on_ = enabled;
        save_preferences();
    }
    return true;
}

void Settings::start_time_sync()
{
    if (time_sync_started_) {
        const auto result = esp_netif_sntp_start();
        if (result != ESP_OK) {
            ESP_LOGW(TAG, "Could not restart Wi-Fi time sync: %s", esp_err_to_name(result));
        }
        return;
    }
    esp_sntp_config_t config = ESP_NETIF_SNTP_DEFAULT_CONFIG_MULTIPLE(3,
        ESP_SNTP_SERVER_LIST("ntp.aliyun.com", "time.cloudflare.com", "pool.ntp.org"));
    config.wait_for_sync = false;
    config.sync_cb = [](timeval *time) {
        ESP_LOGI(TAG, "Wi-Fi time synchronized by SNTP, Unix seconds %lld", static_cast<long long>(time->tv_sec));
    };
    const auto result = esp_netif_sntp_init(&config);
    time_sync_started_ = result == ESP_OK;
    if (time_sync_started_) {
        ESP_LOGI(TAG, "Wi-Fi time sync started after IPv4");
    } else {
        ESP_LOGW(TAG, "Could not start Wi-Fi time sync: %s", esp_err_to_name(result));
    }
}

void Settings::stop_time_sync()
{
    if (time_sync_started_) {
        esp_netif_sntp_deinit();
        time_sync_started_ = false;
    }
}

bool Settings::scan()
{
    std::lock_guard lock(wifi_mutex_);
    if (wifi_mode_ != WifiMode::Station || (!wifi_enabled && !enable_wifi(true))) {
        return false;
    }
    if (scanning_) {
        return true;
    }
    if (connect_deadline_us_ != 0) {
        scan_requested_ = true;
        return true;
    }
    scan_requested_ = false;
    wifi_scan_config_t config{};
    config.show_hidden = false;
    if (esp_wifi_scan_start(&config, false) != ESP_OK) {
        wifi_status_ = text::scan_failed;
        return false;
    }
    scanning_ = true;
    scan_deadline_us_ = esp_timer_get_time() + SCAN_TIMEOUT_US;
    wifi_status_ = text::scanning;
    if (!networks.empty()) {
        networks.clear();
        ++network_revision;
    }
    return true;
}

bool Settings::start_connection(const wifi_config_t &network, bool single_attempt)
{
    auto config = network;
    if (wifi_connected) {
        esp_wifi_disconnect();
    }
    wifi_connected = false;
    pending_network_ = config;
    connect_attempt_ = 0;
    connect_attempt_limit_ = single_attempt ? 1 : CONNECT_MAX_ATTEMPTS;
    ++network_revision;
    if (esp_wifi_set_config(WIFI_IF_STA, &config) != ESP_OK) {
        finish_failed_connection(text::connect_failed);
        return false;
    }
    return start_connection_attempt();
}

bool Settings::start_connection_attempt()
{
    connected_.store(false);
    associated_.store(false);
    {
        std::lock_guard lock(disconnect_mutex_);
        disconnected_.reset();
    }
    connect_retry_pending_ = false;
    if (esp_wifi_connect() != ESP_OK) {
        finish_failed_connection(text::connect_failed);
        return false;
    }
    ++connect_attempt_;
    connect_deadline_us_ = esp_timer_get_time() + CONNECT_TIMEOUT_US;
    connection_status_ = text::connecting;
    return true;
}

void Settings::finish_failed_connection(Text status)
{
    connect_deadline_us_ = 0;
    connect_retry_pending_ = false;
    connection_status_ = status;
    wifi_connected = false;
    ++network_revision;
    esp_wifi_disconnect();
}

bool Settings::connect(const Network &network, std::string_view password)
{
    std::lock_guard lock(wifi_mutex_);
    if (!wifi_enabled || wifi_mode_ != WifiMode::Station || scanning_ || connect_deadline_us_) {
        return false;
    }
    if (!supported_network(network.authentication) ||
            network.ssid.empty() || network.ssid.size() > sizeof(wifi_sta_config_t::ssid) ||
            password.size() > sizeof(wifi_sta_config_t::password) ||
            (network.authentication != WIFI_AUTH_OPEN && password.size() < 8)) {
        connection_status_ = text::check_password;
        return false;
    }
    wifi_config_t config{};
    std::memcpy(config.sta.ssid, network.ssid.data(), network.ssid.size());
    if (!password.empty()) {
        std::memcpy(config.sta.password, password.data(), password.size());
    }
    config.sta.threshold.authmode = network.authentication == WIFI_AUTH_OPEN ? WIFI_AUTH_OPEN : WIFI_AUTH_WPA_PSK;
    config.sta.pmf_cfg.capable = true;
    return start_connection(config);
}

void Settings::read_networks()
{
    std::array<wifi_ap_record_t, 16> records{};
    uint16_t count = records.size();
    networks.clear();
    if (esp_wifi_scan_get_ap_records(&count, records.data()) != ESP_OK) {
        esp_wifi_clear_ap_list();
        wifi_status_ = text::read_networks_failed;
    } else {
        for (uint16_t i = 0; i < count; ++i) {
            auto &record = records[i];
            const char *name = reinterpret_cast<const char *>(record.ssid);
            if (*name && supported_network(record.authmode) &&
                    std::none_of(networks.begin(), networks.end(), [&](const Network &existing) {
                        return existing.ssid == name && existing.authentication == record.authmode;
                    })) {
                networks.push_back({name, record.authmode, record.rssi});
            }
        }
        wifi_status_ = networks.empty() ? text::no_networks : text::choose_network;
    }
    ++network_revision;
}

void Settings::poll()
{
    std::lock_guard lock(wifi_mutex_);
    if (hotspot_releasing_) stop_app_hotspot();
    if (app_wifi_stop_pending_ && !receiver_station_) release_app_wifi();
    if (!wifi_enabled || wifi_mode_ != WifiMode::Station) {
        return;
    }
    const auto now = esp_timer_get_time();
    const bool got_ip = connected_.exchange(false);
    const bool associated = associated_.exchange(false);
    if ((associated || got_ip) && !ssid(pending_network_.sta).empty() &&
            (got_ip || (connect_deadline_us_ && !connect_retry_pending_))) {
        wifi_ap_record_t access_point{};
        if (esp_wifi_sta_get_ap_info(&access_point) == ESP_OK &&
                ssid(pending_network_.sta) == reinterpret_cast<const char *>(access_point.ssid)) {
            // Association verifies the key even if the network cannot issue an IP address.
            remember_network(pending_network_.sta);
            if (got_ip) {
                wifi_connected = true;
                connection_status_ = text::connected;
                connect_deadline_us_ = 0;
                connect_retry_pending_ = false;
                reconnect_after_scan_ = false;
                ++network_revision;
            }
        }
    }

    std::optional<wifi_event_sta_disconnected_t> disconnected;
    {
        std::lock_guard lock(disconnect_mutex_);
        disconnected.swap(disconnected_);
    }
    if (disconnected) {
        const std::string_view name(reinterpret_cast<const char *>(disconnected->ssid),
            std::min<size_t>(disconnected->ssid_len, sizeof(disconnected->ssid)));
        if (name == ssid(pending_network_.sta) && connect_deadline_us_ && !connect_retry_pending_) {
            if (pending_network_.sta.threshold.authmode != WIFI_AUTH_OPEN && rejected_credentials(*disconnected)) {
                const bool remembered = std::ranges::any_of(saved_networks_, [&](const auto &entry) {
                    return entry.threshold.authmode != WIFI_AUTH_OPEN && ssid(entry) == name;
                });
                if (remembered && std::ranges::find(rejected_networks_, name) == rejected_networks_.end()) {
                    rejected_networks_.emplace_back(name);
                }
                finish_failed_connection(text::wifi_auth_failed);
            } else if (disconnected->reason == WIFI_REASON_NO_AP_FOUND ||
                       disconnected->reason == WIFI_REASON_ASSOC_FAIL ||
                       disconnected->reason == WIFI_REASON_ASSOC_TOOMANY ||
                       disconnected->reason == WIFI_REASON_BEACON_TIMEOUT) {
                if (connect_attempt_ < connect_attempt_limit_) {
                    connect_retry_pending_ = true;
                    connect_deadline_us_ = now + CONNECT_RETRY_DELAY_US;
                } else {
                    finish_failed_connection(text::connection_timeout);
                }
            }
        } else if (name == ssid(pending_network_.sta) && wifi_connected) {
            // Verify link state even if got_ip fired earlier in the same poll interval.
            wifi_ap_record_t current_ap{};
            if (!got_ip || esp_wifi_sta_get_ap_info(&current_ap) != ESP_OK) {
                wifi_connected = false;
                connection_status_ = text::disconnected;
                ++network_revision;
                if (scanning_) {
                    reconnect_after_scan_ = !app_wifi_temporary_ || receiver_station_;
                } else if (!app_wifi_temporary_ || receiver_station_) {
                    start_connection(pending_network_);
                }
            }
        }
    }
    if (connect_deadline_us_ && now >= connect_deadline_us_) {
        if (connect_retry_pending_) {
            start_connection_attempt();
        } else {
            ESP_LOGI(TAG, "Wi-Fi connection attempt %u/%u timed out", connect_attempt_, connect_attempt_limit_);
            if (connect_attempt_ < connect_attempt_limit_) {
                // Keep the attempt pending while the driver tears down the old link.
                esp_wifi_disconnect();
                connect_retry_pending_ = true;
                connect_deadline_us_ = esp_timer_get_time() + CONNECT_RETRY_DELAY_US;
            } else {
                finish_failed_connection(text::connection_timeout);
            }
        }
    }
    if (app_wifi_temporary_ && !wifi_connected && !wifi_connecting()) release_app_wifi();
    if (wifi_connected) {
        if (got_ip) {
            start_time_sync();
        }
    } else {
        stop_time_sync();
    }
    if (scan_done_.exchange(false)) {
        scanning_ = false;
        read_networks();
        if (reconnect_after_scan_) {
            reconnect_after_scan_ = false;
            if (!wifi_connected && !connect_deadline_us_ && !ssid(pending_network_.sta).empty()) {
                start_connection(pending_network_);
            }
        }
    } else if (scanning_ && now >= scan_deadline_us_) {
        scanning_ = false;
        esp_wifi_scan_stop();
        esp_wifi_clear_ap_list();
        wifi_status_ = text::scan_timeout;
        if (reconnect_after_scan_) {
            reconnect_after_scan_ = false;
            if (!wifi_connected && !connect_deadline_us_ && !ssid(pending_network_.sta).empty()) {
                start_connection(pending_network_);
            }
        }
    }
    if (scan_requested_ && connect_deadline_us_ == 0) {
        scan();
    }
}
} // namespace watch
