#pragma once

#include <array>
#include <atomic>
#include <cstdint>
#include <ctime>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "app_config.hpp"
#include "app_storage.hpp"
#include "app_slots.hpp"
#include "driver/gpio.h"
#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"
#include "lvgl.h"
#include "runtime_ui.hpp"
#include "settings.hpp"
#include "watch_files.hpp"
#include "watch_hardware.hpp"
#include "watch_xiaozhi.hpp"
#include "watch_iphone.hpp"
#include "watch_power.hpp"
#include "watch_ui.hpp"

#include "brookesia/gui_lvgl.hpp"
#include "brookesia/service_display/service_display.hpp"
#include "brookesia/service_helper/media/display.hpp"
#include "brookesia/service_helper/system/device.hpp"
#include "brookesia/system_core.hpp"

namespace watch::app {

namespace core = esp_brookesia::system::core;
namespace gui = esp_brookesia::gui::lvgl;
namespace service = esp_brookesia::service;
using Display = service::helper::Display;
using DisplayService = service::Display;
using Device = service::helper::Device;
namespace words = watch::text;
namespace ui = watch::ui;
using ui::ACCENT;
using ui::BACKGROUND;
using ui::FOREGROUND;
using ui::INACTIVE_INDICATOR;
using ui::KEY_CONTROL;
using ui::MUTED;
using ui::SETTINGS_CARD_WIDTH;
using ui::SURFACE;
using ui::button;
using ui::label;
using ui::pane;
using ui::place;
using ui::rounded_strip;
using ui::ui_font;

constexpr char TAG[] = "Watch";
constexpr char SYSTEM_NAME[] = "ETOS";
constexpr auto SERVICE_TIMEOUT = service::helper::Timeout(2000);
constexpr auto MIN_VALID_TIME = 1704067200;

enum class Action {
    ShowApps, Home, Open, OpenBgApp, OpenTimerAlert, BackgroundOpen, BackgroundStop,
    RuntimeDirty, Remove, ConfirmRemove, Settings, Back, OpenSetting,
    ToggleWifi, SwitchWifiMode, EditHotspotName, EditHotspotPassword, WifiConnectSaved, WifiForget,
    BluetoothScan, BluetoothConnect, BluetoothStop,
    ToggleMute, ToggleKeepAwake, Scan, SelectNetwork, Join,
    ReadPendingInput, Brightness, BrightnessPreview, Volume, VolumePreview, Timeout, SetLanguage,
    SetBottomMode, SetAppBottomMode, SetAppKeepAwake, SetAppStandby, PickButton, SetButtonBinding, ButtonGesture, ToggleDisplay,
    PowerMenu, CancelPower, ShutDown, Restart,
    EdgeDown, EdgeUp, Wake, ClearResidue, ConfirmClearResidue, SetClockFace, FlashNotice,
};

enum class Panel {
    None, Settings, Wifi, Brightness, Volume, Timeout, About, Password, Language, Quick,
    Storage, StorageConfirm, InstalledApps, UninstallApp, WifiDetails, Controls, ButtonBinding, Clock, Bluetooth,
    Background,
};

enum class KeyboardPage { Lowercase, Uppercase, Numbers, Symbols };
enum class WifiInput { NetworkPassword, HotspotName, HotspotPassword };

using watch::BottomMode;
using watch::ButtonBinding;
using watch::ButtonEvent;

constexpr std::array bottom_titles{words::bottom_visible, words::bottom_hidden, words::bottom_disabled};
constexpr std::array bottom_modes{"visible", "hidden", "disabled", "inherit"};
constexpr std::array button_titles{
    words::power_single, words::power_double, words::power_hold, words::boot_single, words::boot_double, words::boot_hold,
};
constexpr std::array binding_titles{words::key_none, words::key_display, words::key_launcher,
                                    words::quick, words::key_back, words::key_app};
constexpr std::array button_names{"PWR", "BOOT"};
constexpr std::array gesture_names{"single", "double", "hold"};
constexpr gpio_num_t POWER_BUTTON_PIN = GPIO_NUM_3;
constexpr gpio_num_t BOOT_BUTTON_PIN = GPIO_NUM_0;

constexpr std::array wifi_address_titles{
    words::ip_address, words::gateway, words::netmask, words::primary_dns, words::backup_dns,
};

struct PasswordKeyboard {
    lv_obj_t *field = nullptr;
    lv_obj_t *hint = nullptr;
    lv_obj_t *visibility = nullptr;
    lv_obj_t *shift = nullptr;
    lv_obj_t *mode = nullptr;
    lv_obj_t *submit = nullptr;
    std::array<lv_obj_t *, 26> key_labels{};
    KeyboardPage page = KeyboardPage::Lowercase;

    void create(lv_obj_t *parent);
    void set_page(KeyboardPage next);
    void set_masked(bool masked);
    void reset();
};

struct UiEvent {
    Action action;
    core::AppId app_id = core::INVALID_APP_ID;
    int value = 0;
};

void post_control_input(UiEvent event);
bool read_control_input(UiEvent &event, TickType_t wait);

constexpr UiEvent open_setting(Panel panel)
{
    return {Action::OpenSetting, core::INVALID_APP_ID, static_cast<int>(panel)};
}

struct LevelControl {
    lv_obj_t *slider;
    lv_obj_t *value;
};

struct LevelPage {
    lv_obj_t *page;
    LevelControl control;
};

struct ChoiceRow {
    lv_obj_t *root;
    lv_obj_t *title;
    lv_obj_t *check;
};

struct LocalizedLabel {
    lv_obj_t *object;
    watch::Text text;
    void (*set_text)(lv_obj_t *, const char *);
};

struct PowerStatus {
    std::optional<unsigned> percentage;
    bool present = false;
    bool external = false;
    bool charging = false;
    bool full = false;

    bool operator==(const PowerStatus &) const = default;
};

struct AppItem {
    core::AppId id;
    std::string name;
    std::string version;
    std::string manifest_id;
    std::string icon_id;
    char icon_initial;
    std::string launcher_icon_path;

    bool operator==(const AppItem &) const = default;
};

struct Shell {
    QueueHandle_t events = nullptr;
    lv_obj_t *root = nullptr;
    lv_obj_t *clock = nullptr;
    lv_obj_t *date = nullptr;
    lv_obj_t *power = nullptr;
    lv_obj_t *watch_battery_arc = nullptr;
    lv_obj_t *clock_page = nullptr;
    lv_obj_t *standby_pager = nullptr;
    lv_obj_t *standby_title = nullptr;
    lv_obj_t *standby_category = nullptr;
    lv_obj_t *standby_apply_btn = nullptr;
    lv_obj_t *standby_apply_label = nullptr;
    lv_obj_t *standby_dot_bar = nullptr;
    std::vector<ClockFace> available_standby_faces{BUILTIN_CLOCK_FACES.begin(), BUILTIN_CLOCK_FACES.end()};
    std::atomic_uint standby_catalog_revision{1};
    unsigned standby_catalog_seen = 0;
    std::vector<ClockFace> standby_faces;
    std::vector<lv_obj_t *> standby_dots;
    std::vector<lv_obj_t *> standby_rings;
    int standby_preview_index = 0;
    std::atomic<int> standby_page{0};
    bool standby_page_was_open = false;
    lv_obj_t *watch_apps_btn = nullptr;
    lv_obj_t *watch_cue = nullptr;
    lv_obj_t *watch_wifi_btn = nullptr;
    lv_obj_t *watch_bg_pill = nullptr;
    lv_obj_t *watch_bg_icon = nullptr;
    lv_obj_t *watch_bg_label = nullptr;
    std::string watch_bg_owner;
    lv_obj_t *home = nullptr;
    lv_obj_t *launcher = nullptr;
    lv_obj_t *app_list = nullptr;
    lv_obj_t *launcher_clock = nullptr;
    std::array<lv_obj_t *, 4> launcher_wifi_dots{};
    lv_obj_t *launcher_battery_fill = nullptr;
    lv_obj_t *launcher_battery_placeholder = nullptr;
    lv_obj_t *launcher_battery_bolt = nullptr;
    unsigned rendered_wifi_dots = 0;
    std::optional<PowerStatus> rendered_power;
    lv_obj_t *page_indicator = nullptr;
    lv_obj_t *system_handle = nullptr;
    ui::Toast toast;
    lv_obj_t *timer_alert = nullptr;
    lv_obj_t *background_page = nullptr;
    lv_obj_t *background_name = nullptr;
    lv_obj_t *background_detail = nullptr;
    lv_obj_t *background_open = nullptr;
    lv_obj_t *background_stop = nullptr;
    lv_obj_t *overlay = nullptr;
    lv_obj_t *settings = nullptr;
    lv_obj_t *quick = nullptr;
    lv_obj_t *quick_clock = nullptr;
    lv_obj_t *quick_power = nullptr;
    LevelControl quick_brightness{};
    LevelControl quick_volume{};
    lv_obj_t *quick_wifi_btn = nullptr;
    lv_obj_t *quick_mute_btn = nullptr;
    lv_obj_t *quick_awake_btn = nullptr;
    int saved_volume_before_mute = 55;
    int saved_timeout_before_awake = 30;
    lv_obj_t *language_page = nullptr;
    lv_obj_t *language_summary = nullptr;
    std::array<ChoiceRow, 2> language_checks{};
    lv_obj_t *wifi_summary = nullptr;
    lv_obj_t *brightness_summary = nullptr;
    lv_obj_t *volume_summary = nullptr;
    lv_obj_t *timeout_summary = nullptr;
    lv_obj_t *about_summary = nullptr;
    LevelPage brightness{};
    LevelPage volume{};
    lv_obj_t *timeout_page = nullptr;
    std::array<ChoiceRow, watch::SCREEN_TIMEOUTS.size()> timeout_checks{};
    lv_obj_t *wifi = nullptr;
    lv_obj_t *wifi_status = nullptr;
    lv_obj_t *wifi_toggle = nullptr;
    lv_obj_t *wifi_mode = nullptr;
    lv_obj_t *wifi_scan = nullptr;
    lv_obj_t *wifi_hotspot_list = nullptr;
    ui::Card wifi_hotspot_name{};
    ui::Card wifi_hotspot_password{};
    lv_obj_t *bluetooth = nullptr;
    lv_obj_t *bluetooth_status = nullptr;
    lv_obj_t *bluetooth_scan = nullptr;
    lv_obj_t *bluetooth_stop = nullptr;
    lv_obj_t *bluetooth_list = nullptr;
    std::array<ui::Card, 8> bluetooth_rows{};
    std::array<std::array<char, 18>, 8> bluetooth_addresses{};
    lv_obj_t *wifi_details = nullptr;
    ui::Card wifi_details_connection{};
    ui::Card wifi_details_connect{};
    ui::Card wifi_details_forget{};
    std::array<ui::Card, wifi_address_titles.size()> wifi_address_rows{};
    bool reset_wifi_scroll = true;
    lv_obj_t *network_list = nullptr;
    std::vector<watch::Network> listed_networks;
    bool password_context_open = false;
    lv_obj_t *password_page = nullptr;
    lv_obj_t *password_heading = nullptr;
    lv_obj_t *password_title = nullptr;
    WifiInput wifi_input = WifiInput::NetworkPassword;
    PasswordKeyboard keyboard;
    lv_obj_t *about = nullptr;
    lv_obj_t *about_memory = nullptr;
    size_t used_heap_bytes = 0;
    lv_obj_t *about_power = nullptr;
    lv_obj_t *storage_page = nullptr;
    lv_obj_t *storage_confirm = nullptr;
    lv_obj_t *storage_used = nullptr;
    lv_obj_t *storage_available = nullptr;
    lv_obj_t *storage_result = nullptr;
    std::optional<watch::storage::Capacity> storage_capacity;
    watch::Text storage_message{"", ""};
    lv_obj_t *installed_apps = nullptr;
    lv_obj_t *installed_list = nullptr;
    lv_obj_t *no_installed_apps = nullptr;
    lv_obj_t *uninstall_page = nullptr;
    lv_obj_t *uninstall_name = nullptr;
    lv_obj_t *uninstall_id = nullptr;
    lv_obj_t *app_management_status = nullptr;
    watch::Text app_management_message{"", ""};
    lv_obj_t *controls = nullptr;
    std::array<ChoiceRow, bottom_titles.size()> bottom_choices{};
    std::array<lv_obj_t *, button_titles.size()> button_summaries{};
    lv_obj_t *binding_page = nullptr;
    lv_obj_t *binding_heading = nullptr;
    std::array<ChoiceRow, binding_titles.size()> binding_choices{};
    size_t selected_button = 0;
    lv_obj_t *power_page = nullptr;
    lv_obj_t *power_error = nullptr;
    bool power_menu = false;
    bool power_command_failed = false;
    lv_obj_t *sleep_blocker = nullptr;
    lv_obj_t *flash_page = nullptr;
    std::atomic<bool> flash_notice_active{false};
    lv_obj_t *app_loading_page = nullptr;
    lv_obj_t *app_loading_icon = nullptr;
    lv_obj_t *app_loading_title = nullptr;
    std::atomic<core::AppId> loading_app{core::INVALID_APP_ID};
    core::AppId bottom_owner = core::INVALID_APP_ID;
    BottomMode app_bottom = BottomMode::Inherit;
    core::AppId keep_awake_owner = core::INVALID_APP_ID;
    bool app_keep_awake = false;
    core::AppId standby_owner = core::INVALID_APP_ID;
    std::optional<StandbyMode> app_standby;
    std::atomic<core::AppId> wifi_connect_request{core::INVALID_APP_ID};
    std::atomic<BottomMode> effective_bottom{BottomMode::Hidden};
    std::atomic<unsigned> system_levels{0};
    std::atomic<bool> power_buttons_ready{false};
    std::atomic<bool> power_menu_pending{false};
    std::atomic<bool> wake_pending{false};
    std::atomic<int64_t> power_menu_requested_us{0};
    std::atomic<int> power_menu_dispatch_ms{-1};
    std::atomic<unsigned> button_events{0};
    std::atomic<PowerMode> power_mode{PowerMode::On};
    std::atomic<unsigned> light_sleep_count{0};
    bool in_standby() const { return power_mode.load() != PowerMode::On; }
    bool screen_off() const { return power_mode.load() >= PowerMode::ScreenOff; }
    std::atomic<bool> runtime_dirty_queued{false};
    std::atomic<int64_t> last_touch_us{0};
    std::atomic<uint32_t> touch_releases{0};
    std::atomic<uint32_t> display_transfers{0};
    std::atomic<uint32_t> ui_iterations{0};
    std::atomic<const char *> scene{"startup"};
    std::atomic<const char *> language_code{"en"};
    std::atomic<unsigned> launcher_page{1};
    std::atomic<unsigned> launcher_pages{1};
    Panel panel = Panel::None;
    Panel details_parent = Panel::None;
    Panel quick_parent = Panel::None;
    bool speaker_available = true;
    bool wifi_toggle_failed = false;
    std::optional<watch::Network> selected_network;
    unsigned rendered_network_revision = 0;
    std::optional<AppItem> remove_candidate;
    bool show_apps = false;
    std::vector<AppItem> rendered_apps;
    std::vector<AppItem> rendered_installed_apps;
    std::vector<LocalizedLabel> translations;
};

struct BgTimerSlot {
    std::string label;
    std::string phase;
    std::string done_text;
    std::string color = "accent";
    int64_t deadline_ms = 0;
    int64_t duration_ms = 0;
    bool notified = false;
};

struct BgAudioSlot {
    bool active = false;
    std::string owner;
    std::string label;
    std::string color = "purple";
};

enum class BackgroundKind { Timer, Audio, Receiver, Standby };

struct BackgroundClaim {
    std::string owner;
    BackgroundKind kind;
    unsigned generation = 0;
};

struct BackgroundRequest {
    BackgroundClaim current;
    BackgroundClaim requested;
};

struct BackgroundTasks {
    std::mutex mutex;
    std::map<std::string, BgTimerSlot, std::less<>> timers;
    BgAudioSlot audio;
    std::optional<BackgroundClaim> claim;
    std::optional<BackgroundRequest> request;
    unsigned generation = 0;

    // Called with mutex held, including the native resource state change.
    bool acquire(std::string_view owner, BackgroundKind kind);
    void release(std::string_view owner, BackgroundKind kind);
};

extern Shell shell;
extern watch::Settings preferences;
extern BackgroundTasks bg_tasks;

uint32_t bg_color_hex(std::string_view name);
std::string runtime_manifest(core::System &system);
void release_app_bluetooth(core::AppId owner);
void retry_app_bluetooth_stop();
inline constexpr char background_busy[] = "Background slot occupied";
void publish_system_levels();

class WatchCore final : public core::System {
public:
    std::expected<void, std::string> prepare_app_loading(core::AppId app_id);
    static void finish_app_loading(core::AppId app_id);
    bool app_launch_ready();
    bool preparing_app_start() const { return preparing_app_start_.load(); }
    const std::shared_ptr<watch::RuntimeUi> app_ui = std::make_shared<watch::RuntimeUi>(*this);
    const std::shared_ptr<watch::WatchHardwareService> hardware = std::make_shared<watch::WatchHardwareService>(*this);
    const std::shared_ptr<watch::WatchIPhoneService> iphone = std::make_shared<watch::WatchIPhoneService>(*this);
    const std::shared_ptr<watch::WatchXiaozhiService> xiaozhi = std::make_shared<watch::WatchXiaozhiService>(*this);
    const std::shared_ptr<watch::WatchFilesService> files = std::make_shared<watch::WatchFilesService>(*this);

private:
    std::atomic_bool preparing_app_start_{false};
    std::expected<void, std::string> on_prepare_app_start(core::AppId app_id) override;
    std::expected<void, std::string> on_app_started(const core::AppInfo &app) override;

    core::SystemInfo on_get_system_info() const override
    {
        auto info = System::on_get_system_info();
        info.name = SYSTEM_NAME;
        return info;
    }

    void release_app_resources(const core::AppInfo &app, bool allow_background = false)
    {
        auto wifi_request = app.app_id;
        shell.wifi_connect_request.compare_exchange_strong(wifi_request, core::INVALID_APP_ID);
        app_ui->discard(app.app_id);
        {
            std::lock_guard lock(bg_tasks.mutex);
            if (bg_tasks.claim && bg_tasks.claim->owner == app.manifest.id) {
                if (bg_tasks.claim->kind == BackgroundKind::Audio && !bg_tasks.audio.active) {
                    hardware->stop_music();
                    bg_tasks.release(app.manifest.id, BackgroundKind::Audio);
                }
                bg_tasks.release(app.manifest.id, BackgroundKind::Standby);
            }
        }
        files->on_app_stopped(app.manifest.id);
        if (system_apps::is_espagent(app.manifest.id))
            iphone->release_foreground(app.manifest.id, allow_background);
        preferences.release_hotspot(app.manifest.id, HotspotUse::Foreground);
        release_app_bluetooth(app.app_id);
        if (app.manifest.id == "watch.app.xiaozhi") xiaozhi->cancel();
        if (app.manifest.id == "watch.app.nomi") {
            hardware->cancel_voice_session();
        }
    }

    void on_app_start_failed(const core::AppInfo &app, std::string_view reason) override;

    void on_app_stop_failed(const core::AppInfo &app, std::string_view reason) override
    {
        release_app_resources(app);
        System::on_app_stop_failed(app, reason);
    }

    std::expected<void, std::string> on_app_installed(const core::AppInfo &app) override
    {
        auto result = System::on_app_installed(app);
        if (result) ++shell.standby_catalog_revision;
        return result;
    }

    std::expected<void, std::string> on_app_uninstalled(const core::AppInfo &app) override
    {
        if (system_apps::is_espagent(app.manifest.id))
            iphone->close(app.manifest.id);
        auto result = System::on_app_uninstalled(app);
        if (result) {
            ++shell.standby_catalog_revision;
            std::lock_guard lock(bg_tasks.mutex);
            bg_tasks.timers.erase(app.manifest.id);
            bg_tasks.release(app.manifest.id, BackgroundKind::Timer);
            if (bg_tasks.audio.owner == app.manifest.id) {
                hardware->stop_music();
                bg_tasks.audio = {};
                bg_tasks.release(app.manifest.id, BackgroundKind::Audio);
            }
        }
        // A replacement unregisters the old version temporarily. The package
        // installer records the final set once its transaction commits (or on
        // failure if another uninstall ran concurrently).
        std::unique_lock lock(app_slots::transaction_mutex, std::try_to_lock);
        if (lock.owns_lock()) {
            if (result) app_config::erase_app(app.manifest.id);
            if (app_slots::indexed.load()) app_slots::sync_roster(*this);
        } else {
            app_slots::roster_dirty.store(true);
        }
        return result;
    }

    void on_app_stopped(const core::AppInfo &app) override
    {
        release_app_resources(app, true);
    }
};

class WatchSystemService;

// shell_home.cpp
const char *tr(watch::Text text);
void bind_locale(lv_obj_t *object, watch::Text text, void (*set_text)(lv_obj_t *, const char *) = lv_label_set_text);
lv_obj_t *label(lv_obj_t *parent, watch::Text text, const lv_font_t *font, uint32_t color);
void button_event(lv_event_t *notification);
void bind_action(lv_obj_t *object, lv_event_code_t code, UiEvent event);
lv_obj_t *button(lv_obj_t *parent, const char *title, uint32_t color, UiEvent event);
lv_obj_t *button(lv_obj_t *parent, watch::Text title, uint32_t color, UiEvent event);
lv_obj_t *home_handle(lv_obj_t *parent);
unsigned wifi_dot_count(std::optional<int> rssi);
std::array<lv_obj_t *, 4> create_wifi_bars(lv_obj_t *parent, unsigned signal);
void update_launcher_status(unsigned signal, const std::optional<PowerStatus> &power);
void create_clock_dial();
void prepare_clock_face();
bool release_standby_photo_memory();
void update_clock_face(const std::tm *local, const char *time_text);
void set_clock_face_visible(bool visible);
void initialize_shell(lv_display_t *display);
void draw_apps(const std::vector<AppItem> &apps);
void populate_app_loading_icon(lv_obj_t *parent, const core::AppManifest &manifest);
void text_if_changed(lv_obj_t *object, std::string_view value);
void draw_installed_apps(const std::vector<AppItem> &apps);
lv_obj_t *panel_page(lv_obj_t *parent, watch::Text title, bool show_back = true);

// shell_panels.cpp
void refresh_standby_catalog(const WatchCore &system);
void initialize_panel(lv_obj_t *top);
void draw_networks();
void update_panel(std::string_view power, const std::optional<watch::WifiAddresses> &wifi_addresses,
                  std::string_view hotspot_ip);
void open_wifi_page();
void select_wifi_network(const watch::Network &network);
void open_wifi_editor(WifiInput input, std::string_view initial = {}, watch::Text hint = {"", ""});

// shell_loop.cpp
std::optional<PowerStatus> read_power();
std::string power_text(const std::optional<PowerStatus> &power);
bool apply_brightness(uint32_t output_id, int brightness);
bool start_buttons();
bool apply_dim_brightness();
enum class SleepWake { Retry, PowerKey, Touch, Deadline };
SleepWake sleep_until(int64_t deep_at, int64_t timer_at, bool &wifi_suspended_for_sleep);
void refresh_shell(WatchCore &system, uint32_t output_id, WatchSystemService &controls);

} // namespace watch::app
