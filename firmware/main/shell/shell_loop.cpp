#include "app_index.hpp"
#include "app_config.hpp"
#include "app_failure.hpp"
#include "config_portal.hpp"
#include "system_apps.hpp"
#include "shell_state.hpp"
#include "worker_task.hpp"
#include "watch_services.hpp"
#include "watch_ble.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdio>
#include <ctime>
#include <deque>
#include <new>
#include <utility>

#include "axp2101_battery.h"
#include "driver/rtc_io.h"
#include "driver/usb_serial_jtag.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_lv_adapter.h"
#include "esp_sleep.h"
#include "esp_system.h"
#include "esp_timer.h"
#include "freertos/task.h"

namespace watch::app {
namespace {

constexpr int64_t launch_retry_us = 125'000;
constexpr int64_t launch_wait_us = 3'000'000;

} // namespace

std::optional<PowerStatus> read_power()
{
    auto result = Device::call_function_sync<boost::json::object>(
        Device::FunctionId::GetPowerBatteryState, SERVICE_TIMEOUT);
    if (!result) {
        return std::nullopt;
    }
    const auto *present = result->if_contains("is_present");
    const auto *percent = result->if_contains("percentage");
    const auto *source = result->if_contains("power_source");
    const auto *charge = result->if_contains("charge_state");
    if (!present || !present->is_bool()) {
        return std::nullopt;
    }
    PowerStatus power;
    power.present = present->as_bool();
    power.external = source && source->is_string() && source->as_string() == "External";
    if (power.present && power.external && charge && charge->is_string()) {
        const auto phase = charge->as_string();
        power.charging = phase == "Charging" || phase == "Trickle" || phase == "PreCharge" ||
                         phase == "ConstantCurrent" || phase == "ConstantVoltage";
        power.full = phase == "Full";
    }
    if (power.present && percent && percent->is_number()) {
        const auto value = boost::json::value_to<double>(*percent);
        if (std::isfinite(value) && value >= 0 && value <= 100) {
            power.percentage = static_cast<unsigned>(std::lround(value));
        }
    }
    return power;
}

std::string power_text(const std::optional<PowerStatus> &power)
{
    if (!power) {
        return tr(words::battery_unavailable);
    }
    if (power->percentage) {
        auto text = std::to_string(*power->percentage) + "%";
        if (power->charging) {
            text += std::string("  ") + tr(words::charging);
        } else if (power->full) {
            text += std::string("  ") + tr(words::charged);
        } else if (power->external) {
            text += "  USB";
        }
        return text;
    }
    if (power->charging) {
        return tr(words::charging);
    }
    if (power->external) {
        return tr(words::usb_power);
    }
    return tr(power->present ? words::battery_unavailable : words::no_battery);
}

bool apply_brightness(uint32_t output_id, int brightness)
{
    // CO5300 backlight command (0x51) shares the non-thread-safe SPI panel IO handle with LVGL's
    // draw_bitmap_sync. Pausing the LVGL adapter stops display flushes without holding lvgl_mutex
    // across Display's serialized RPC queue, avoiding AB-BA deadlocks with Display callbacks.
    if (esp_lv_adapter_pause(1000) != ESP_OK) {
        ESP_LOGW(TAG, "Brightness: could not pause LVGL adapter");
        return false;
    }
    struct ResumeGuard {
        ~ResumeGuard() { esp_lv_adapter_resume(); }
    } resume_guard;

    if (brightness <= 0) {
        auto off = Display::call_function_sync(Display::FunctionId::SetBacklightOnOff,
            output_id, false, SERVICE_TIMEOUT);
        if (!off) {
            ESP_LOGW(TAG, "Brightness off: %s", off.error().c_str());
        }
        return off.has_value();
    }
    auto level = Display::call_function_sync(Display::FunctionId::SetBacklightBrightness,
        output_id, brightness, SERVICE_TIMEOUT);
    if (!level) {
        ESP_LOGW(TAG, "Brightness: %s", level.error().c_str());
        return false;
    }
    auto on = Display::call_function_sync(Display::FunctionId::SetBacklightOnOff,
        output_id, true, SERVICE_TIMEOUT);
    if (!on) {
        ESP_LOGW(TAG, "Brightness on: %s", on.error().c_str());
        return false;
    }
    return true;
}

void poll_buttons()
{
    watch::ButtonGestures gestures;
    bool last_power = false;
    bool was_in_standby = false;
    while (true) {
        // SYS_OUT is the inverted output of the PWR key MOSFET. BOOT is active low.
        const bool power = gpio_get_level(POWER_BUTTON_PIN) != 0;
        const bool in_standby = shell.in_standby();
        if (in_standby) {
            if (power && !last_power) {
                const UiEvent wake{Action::Wake, core::INVALID_APP_ID, 1};
                if (xQueueSendToFront(shell.events, &wake, 0) != pdTRUE) {
                    shell.wake_pending.store(true);
                }
            }
        } else if (was_in_standby) {
            gestures = {};
        }
        last_power = power;
        was_in_standby = in_standby;
        if (!in_standby) gestures.sample(static_cast<uint32_t>(esp_timer_get_time() / 1000),
                        power, gpio_get_level(BOOT_BUTTON_PIN) == 0,
                        [](ButtonEvent gesture) {
            ++shell.button_events;
            if (gesture == ButtonEvent::PowerMenu) {
                shell.power_menu_requested_us.store(esp_timer_get_time());
                const UiEvent event{Action::PowerMenu};
                if (xQueueSendToFront(shell.events, &event, 0) != pdTRUE) {
                    shell.power_menu_pending.store(true);
                }
                return;
            }
            const UiEvent event{Action::ButtonGesture, core::INVALID_APP_ID, static_cast<int>(gesture)};
            post_control_input(event);
        });
        vTaskDelay(pdMS_TO_TICKS(10));
    }
}

bool start_buttons()
{
    if (esp_sleep_get_wakeup_causes() & BIT(ESP_SLEEP_WAKEUP_EXT1)) {
        rtc_gpio_deinit(POWER_BUTTON_PIN);
    }
    if (!esp_sleep_is_valid_wakeup_gpio(POWER_BUTTON_PIN)) {
        ESP_LOGE(TAG, "PWR GPIO does not support sleep wakeup");
        return false;
    }
    const gpio_config_t config{
        .pin_bit_mask = (1ULL << POWER_BUTTON_PIN) | (1ULL << BOOT_BUTTON_PIN),
        .mode = GPIO_MODE_INPUT,
        .pull_up_en = GPIO_PULLUP_DISABLE,
        .pull_down_en = GPIO_PULLDOWN_DISABLE,
        .intr_type = GPIO_INTR_DISABLE,
    };
    if (gpio_config(&config) != ESP_OK) {
        ESP_LOGE(TAG, "Could not configure the side buttons");
        return false;
    }
    if (xTaskCreateWithCaps([](void *) { poll_buttons(); }, "watch_buttons", 3072, nullptr, 5, nullptr,
                            MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT) != pdPASS) {
        ESP_LOGE(TAG, "Could not start the side button task");
        return false;
    }
    return true;
}

void update_power_layers(BottomMode bottom)
{
    lv_obj_set_flag(shell.sleep_blocker, LV_OBJ_FLAG_HIDDEN, !shell.in_standby());
    const auto opacity = shell.screen_off() ? LV_OPA_COVER : LV_OPA_TRANSP;
    if (lv_obj_get_style_bg_opa(shell.sleep_blocker, LV_PART_MAIN) != opacity) {
        lv_obj_set_style_bg_opa(shell.sleep_blocker, opacity, LV_PART_MAIN);
    }
    lv_obj_set_flag(shell.system_handle, LV_OBJ_FLAG_HIDDEN, bottom != BottomMode::Visible || shell.power_menu);
    lv_obj_set_flag(shell.power_page, LV_OBJ_FLAG_HIDDEN, !shell.power_menu);
    lv_obj_set_flag(shell.power_error, LV_OBJ_FLAG_HIDDEN, !shell.power_command_failed);
}

void refresh_shell(WatchCore &system, uint32_t output_id, WatchSystemService &controls)
{
    std::string power;
    std::optional<PowerStatus> power_status;
    unsigned wifi_strength = 0;
    std::optional<watch::WifiAddresses> wifi_addresses;
    std::string hotspot_ip;
    int64_t next_power_read = 0;
    int64_t next_wifi_read = 0;
    int64_t next_wifi_addresses_read = 0;
    int64_t next_storage_read = 0;
    int64_t next_memory_read = 0;
    bool redraw_apps = true;
    bool power_menu_needs_refresh = false;
    std::optional<watch::Language> rendered_language;
    int rendered_battery_pct = -1;
    uint32_t rendered_battery_col = 0;
    int rendered_wifi_state = -1;
    uint32_t rendered_bg_pill_col = 0;
    int64_t next_index_retry = esp_timer_get_time() + 5'000'000;
    int64_t next_catalog_refresh = 0;
    struct TimerAlert {
        std::string owner;
        std::string text;
        uint32_t color;
    };
    std::deque<TimerAlert> timer_alerts;
    constexpr int64_t timer_alert_duration_us = 8'000'000;
    constexpr int64_t timer_chime_max_duration_us = 60'000'000;
    int64_t timer_alert_until = 0;
    bool timer_alert_visible = false;
    std::optional<uint32_t> timer_chime_start_touch;
    int64_t timer_chime_until = 0;
    core::AppId configured_owner = core::INVALID_APP_ID;
    unsigned config_revision = 0;
    std::optional<StandbyMode> configured_standby;
    core::AppId wifi_requested_by = core::INVALID_APP_ID;
    int64_t wifi_request_retry_at = 0;
    bool wifi_suspended_for_sleep = false;
    int64_t deep_sleep_at = 0;
    int64_t next_sleep_attempt = 0;
    Panel background_parent = Panel::None;
    std::optional<BackgroundRequest> replacing_background;
    std::optional<BackgroundClaim> displayed_background;
    std::optional<BackgroundClaim> closing_background;
    int64_t background_stop_by = 0;
    std::string background_notice;
    struct PendingLaunch {
        core::AppId id;
        int64_t retry_at;
        int64_t expires_at;
        bool notice_shown = false;
    };
    std::optional<PendingLaunch> pending_launch;
    const auto show_launch_notice = [&](watch::Text message, uint32_t color, uint32_t duration_ms = 2200) {
        if (heap_caps_get_largest_free_block(MALLOC_CAP_8BIT) < 4 * 1024 ||
                esp_lv_adapter_lock(30) != ESP_OK) return false;
        shell.toast.show(tr(message), color, duration_ms);
        esp_lv_adapter_unlock();
        return true;
    };
    const auto cancel_launch = [&] {
        if (!pending_launch) return;
        WatchCore::finish_app_loading(pending_launch->id);
        if (pending_launch->notice_shown && esp_lv_adapter_lock(30) == ESP_OK) {
            shell.toast.hide();
            esp_lv_adapter_unlock();
        }
        pending_launch.reset();
    };
    const auto request_launch = [&](core::AppId app_id) {
        if (pending_launch && pending_launch->id == app_id) return;
        cancel_launch();
        if (const auto active = system.get_active_app()) {
            if (active->app_id == app_id) {
                shell.panel = Panel::None;
                return;
            }
            auto stopped = system.stop_app(active->app_id);
            if (!stopped) {
                ESP_LOGW(TAG, "Close failed: %s", stopped.error().c_str());
                show_launch_notice(words::open_failed, ui::SEMANTIC_DANGER);
                return;
            }
        }
        shell.panel = Panel::None;
        shell.bottom_owner = core::INVALID_APP_ID;
        shell.app_bottom = BottomMode::Inherit;
        if (auto loading = system.prepare_app_loading(app_id); !loading) {
            ESP_LOGE(TAG, "Launch failed: %s", loading.error().c_str());
            show_launch_notice(is_app_memory_error(loading.error()) ? words::app_memory_unavailable :
                               words::open_failed, ui::SEMANTIC_DANGER);
            return;
        }
        const auto now = esp_timer_get_time();
        pending_launch = PendingLaunch{app_id, now, now + launch_wait_us};
    };
    const auto app_name = [&](const std::string &manifest) {
        for (const auto &app : system.list_apps()) {
            if (app.manifest.id == manifest)
                return core::resolve_app_display_name(app.manifest, shell.language_code.load());
        }
        return manifest;
    };
    const auto stop_background = [&](const BackgroundClaim &target) {
        {
            std::lock_guard lock(bg_tasks.mutex);
            if (!bg_tasks.claim || bg_tasks.claim->generation != target.generation) return true;
            if (target.kind == BackgroundKind::Timer) {
                const auto timer = bg_tasks.timers.find(target.owner);
                if (timer != bg_tasks.timers.end() && timer->second.deadline_ms <= esp_timer_get_time() / 1000)
                    return true; // Let the normal expiration path play the alarm and release the slot.
                bg_tasks.timers.erase(target.owner);
                bg_tasks.release(target.owner, target.kind);
                return true;
            }
            if (target.kind == BackgroundKind::Audio) {
                system.hardware->stop_music();
                bg_tasks.audio = {};
                bg_tasks.release(target.owner, target.kind);
                return true;
            }
        }
        if (target.kind == BackgroundKind::Receiver) return system.iphone->close(target.owner);
        if (const auto active = system.get_active_app(); active && active->manifest.id == target.owner) {
            if (!system.stop_app(active->app_id)) return false;
        }
        std::lock_guard lock(bg_tasks.mutex);
        bg_tasks.release(target.owner, target.kind);
        return true;
    };
    const auto begin_background_stop = [&](const BackgroundClaim &target) {
        if (!stop_background(target)) {
            background_notice = tr(words::background_stop_failed);
            return false;
        }
        closing_background = target;
        background_stop_by = esp_timer_get_time() + 10'000'000;
        return true;
    };
    const auto open_app = [&](std::string_view manifest) {
        for (const auto &app : system.list_apps()) {
            if (app.manifest.id == manifest) {
                request_launch(app.app_id);
                return;
            }
        }
    };
    const auto enter_standby = [&](PowerMode mode) {
        if (mode == PowerMode::Dimmed ? apply_dim_brightness() : apply_brightness(output_id, 0)) {
            shell.power_mode.store(mode);
            deep_sleep_at = esp_timer_get_time() + DEEP_SLEEP_DELAY_US;
            next_sleep_attempt = 0;
        }
    };
    const auto wake_display = [&] {
        if (!shell.in_standby()) return true;
        if (shell.power_mode.load() == PowerMode::Dimmed) {
            // Bring the display service's cached on/off state back in sync with the dimmed panel.
            if (!apply_brightness(output_id, 0)) return false;
            shell.power_mode.store(PowerMode::ScreenOff);
        }
        if (!apply_brightness(output_id, preferences.brightness)) return false;
        shell.power_mode.store(PowerMode::On);
        shell.last_touch_us.store(esp_timer_get_time());
        ui::suppress_taps_for(250);
        if (wifi_suspended_for_sleep) {
            wifi_suspended_for_sleep = false;
            if (!preferences.enable_wifi(true, false)) {
                ESP_LOGW(TAG, "Could not restore Wi-Fi after wake");
            }
        }
        return true;
    };
    const auto stop_chime = [&] {
        if (timer_chime_start_touch) {
            system.hardware->stop_timer_chime();
            timer_chime_start_touch.reset();
            timer_chime_until = 0;
        }
    };
    while (true) {
        reap_worker_tasks();
        UiEvent event{};
        const bool pending_power_menu = shell.power_menu_pending.exchange(false);
        const bool pending_wake = !pending_power_menu && shell.wake_pending.exchange(false);
        if (pending_power_menu) {
            event.action = Action::PowerMenu;
        } else if (pending_wake) {
            event.action = Action::Wake;
            event.value = 1;
        }
        const bool had_event = pending_power_menu || pending_wake ||
                               read_control_input(event, pdMS_TO_TICKS(shell.in_standby() ? 250 : 125));
        if (timer_chime_start_touch &&
                (shell.touch_releases.load() != *timer_chime_start_touch ||
                 (timer_chime_until != 0 && esp_timer_get_time() >= timer_chime_until))) {
            stop_chime();
        }
        if (had_event) {
            if (event.action == Action::RuntimeDirty) {
                shell.runtime_dirty_queued.store(false, std::memory_order_relaxed);
            }
            if (event.action == Action::ButtonGesture) {
                const auto index = static_cast<size_t>(event.value);
                if (shell.power_menu || index >= preferences.button_bindings.size()) {
                    continue;
                }
                if (shell.in_standby()) {
                    continue;
                } else {
                    switch (preferences.button_bindings[index]) {
                    case ButtonBinding::Display: event.action = Action::ToggleDisplay; break;
                    case ButtonBinding::Launcher: event.action = Action::Home; break;
                    case ButtonBinding::Quick: event.action = Action::EdgeDown; break;
                    case ButtonBinding::Back: event.action = Action::Back; break;
                    case ButtonBinding::App:
                        if (shell.panel == Panel::None && system.get_active_app()) {
                            controls.send_button(index);
                            shell.last_touch_us.store(esp_timer_get_time());
                        }
                        continue;
                    case ButtonBinding::None:
                    case ButtonBinding::Count:
                        continue;
                    }
                }
            }
            const bool app_exit = event.action == Action::Home && event.app_id != core::INVALID_APP_ID;
            if (shell.in_standby() && !app_exit && event.action != Action::Wake && event.action != Action::PowerMenu &&
                    event.action != Action::Brightness && event.action != Action::Volume &&
                    event.action != Action::SetAppBottomMode && event.action != Action::SetAppKeepAwake &&
                    event.action != Action::SetAppStandby && event.action != Action::RuntimeDirty &&
                    event.action != Action::FlashNotice) {
                continue;
            }
            if (shell.power_menu && event.action != Action::CancelPower && event.action != Action::ShutDown &&
                    event.action != Action::Restart && event.action != Action::PowerMenu &&
                    event.action != Action::Brightness && event.action != Action::Volume &&
                    event.action != Action::SetAppBottomMode && event.action != Action::SetAppKeepAwake &&
                    event.action != Action::SetAppStandby &&
                    event.action != Action::FlashNotice) {
                continue;
            }
            if (!shell.in_standby() && event.action != Action::RuntimeDirty && event.action != Action::Wake) {
                shell.last_touch_us.store(esp_timer_get_time());
            }
            if (shell.panel == Panel::Background) {
                if (event.action == Action::EdgeDown) continue;
                if (event.action == Action::EdgeUp || event.action == Action::Home) event.action = Action::Back;
            }
            switch (event.action) {
            case Action::ShowApps:
                shell.show_apps = true;
                break;
            case Action::Home:
            case Action::EdgeUp: {
                if (event.action == Action::EdgeUp && shell.effective_bottom.load() == BottomMode::Disabled) {
                    break;
                }
                cancel_launch();
                // Symmetric close: bottom swipe-up on Quick Panel returns to quick_parent
                if (event.action == Action::EdgeUp && shell.panel == Panel::Quick) {
                    shell.panel = shell.quick_parent;
                    break;
                }
                const bool explicit_launcher = event.action == Action::Home && event.app_id != core::INVALID_APP_ID;
                const auto active = system.get_active_app();
                const bool on_watch_face = !active && shell.panel == Panel::None && !shell.show_apps;
                if (active) {
                    if (event.app_id != core::INVALID_APP_ID && event.app_id != active->app_id) {
                        break;
                    }
                    auto closed = system.stop_app(active->app_id);
                    if (!closed) {
                        ESP_LOGW(TAG, "Close failed: %s", closed.error().c_str());
                        break;
                    }
                    shell.bottom_owner = core::INVALID_APP_ID;
                    shell.app_bottom = BottomMode::Inherit;
                } else if (event.app_id != core::INVALID_APP_ID) {
                    break;
                }
                shell.panel = Panel::None;
                // Watch Face swipe-up / BOOT press -> Launcher; everywhere else -> Watch Face (or Launcher if app called OpenLauncher)
                shell.show_apps = explicit_launcher || on_watch_face;
                shell.remove_candidate.reset();
                break;
            }
            case Action::Open:
                request_launch(event.app_id);
                break;
            case Action::OpenBgApp: {
                if (!shell.watch_bg_owner.empty()) {
                    background_parent = Panel::None;
                    shell.panel = Panel::Background;
                }
                break;
            }
            case Action::BackgroundOpen:
                if (shell.panel == Panel::Background && !closing_background && displayed_background)
                    open_app(displayed_background->owner);
                break;
            case Action::BackgroundStop:
                if (shell.panel == Panel::Background && !closing_background && displayed_background)
                    begin_background_stop(*displayed_background);
                break;
            case Action::OpenTimerAlert: {
                if (timer_alerts.empty() || !timer_alert_visible) break;
                const auto owner = std::move(timer_alerts.front().owner);
                timer_alerts.pop_front();
                timer_alert_until = 0;
                open_app(owner);
                break;
            }
            case Action::Remove: {
                if (shell.panel == Panel::InstalledApps) {
                    const auto &apps = shell.rendered_installed_apps;
                    const auto selected = std::find_if(apps.begin(), apps.end(), [&](const AppItem &app) {
                        return app.id == event.app_id;
                    });
                    if (selected != apps.end() && !watch::system_apps::reserved(selected->manifest_id)) {
                        shell.remove_candidate = *selected;
                        shell.app_management_message = {"", ""};
                        shell.panel = Panel::UninstallApp;
                    }
                }
                break;
            }
            case Action::ConfirmRemove:
                if (shell.panel == Panel::UninstallApp && shell.remove_candidate) {
                    const auto &selected = *shell.remove_candidate;
                    const auto current = system.get_app(selected.id);
                    if (current && !watch::system_apps::reserved(current->manifest.id) && current->manifest.kind == core::AppKind::Runtime &&
                            current->manifest.id == selected.manifest_id && current->manifest.version == selected.version) {
                        auto removed = system.uninstall_app(selected.id);
                        if (!removed) {
                            ESP_LOGE(TAG, "Remove failed: %s", removed.error().c_str());
                        }
                        shell.app_management_message = removed ? words::removed : words::remove_failed;
                    } else {
                        shell.app_management_message = words::app_changed;
                    }
                    shell.remove_candidate.reset();
                    shell.panel = Panel::InstalledApps;
                }
                break;
            case Action::SetClockFace: {
                ClockFace chosen = ClockFace::Count;
                if (event.value >= 0 && event.value < static_cast<int>(ClockFace::Count)) {
                    chosen = static_cast<ClockFace>(event.value);
                }
                if (shell.panel == Panel::Clock &&
                        std::ranges::find(shell.available_standby_faces, chosen) != shell.available_standby_faces.end()) {
                    if (preferences.set_clock_face(chosen)) {
                        shell.panel = Panel::None;
                        shell.show_apps = false;
                        if (esp_lv_adapter_lock(100) == ESP_OK) {
                            shell.toast.show(tr(words::standby_saved), ui::ACCENT_PRIMARY);
                            esp_lv_adapter_unlock();
                        }
                    } else if (esp_lv_adapter_lock(100) == ESP_OK) {
                        shell.toast.show(tr(words::face_save_failed), ui::SEMANTIC_DANGER);
                        esp_lv_adapter_unlock();
                    }
                }
                break;
            }
            case Action::Settings:
                shell.panel = Panel::Settings;
                break;
            case Action::EdgeDown:
                if (shell.panel != Panel::Quick) {
                    shell.quick_parent = shell.panel;
                    shell.panel = Panel::Quick;
                    shell.wifi_toggle_failed = false;
                }
                break;
            case Action::Back:
                cancel_launch();
                switch (shell.panel) {
                case Panel::Background:
                    shell.panel = background_parent;
                    break;
                case Panel::None:
                    if (auto active = system.get_active_app()) {
                        // Dual-track navigation: propagate Back to foreground Lua subpages first!
                        if (system.app_ui->trigger_back(active->app_id)) {
                            break;
                        }
                        auto closed = system.stop_app(active->app_id);
                        if (!closed) {
                            ESP_LOGW(TAG, "Close failed: %s", closed.error().c_str());
                            break;
                        }
                        shell.show_apps = true;
                    } else {
                        shell.show_apps = false;
                    }
                    shell.remove_candidate.reset();
                    break;
                case Panel::Clock:
                case Panel::Settings:
                    shell.panel = Panel::None;
                    break;
                case Panel::Quick:
                    shell.panel = shell.quick_parent;
                    break;
                case Panel::Wifi:
                case Panel::Bluetooth:
                case Panel::Brightness:
                case Panel::Volume:
                case Panel::Timeout:
                case Panel::Language:
                case Panel::About:
                case Panel::Storage:
                case Panel::InstalledApps:
                case Panel::Controls:
                    shell.panel = shell.details_parent;
                    break;
                case Panel::ButtonBinding:
                    shell.panel = Panel::Controls;
                    break;
                case Panel::StorageConfirm:
                    shell.panel = Panel::Storage;
                    break;
                case Panel::UninstallApp:
                    shell.remove_candidate.reset();
                    shell.panel = Panel::InstalledApps;
                    break;
                case Panel::Password:
                case Panel::WifiDetails:
                    shell.panel = Panel::Wifi;
                    shell.selected_network.reset();
                    break;
                }
                break;
            case Action::OpenSetting:
                background_parent = shell.panel;
                shell.details_parent = shell.panel == Panel::Settings ? Panel::Settings : Panel::None;
                shell.panel = static_cast<Panel>(event.value);
                shell.selected_network.reset();
                if (shell.panel == Panel::Storage) {
                    shell.storage_message = {"", ""};
                } else if (shell.panel == Panel::InstalledApps) {
                    shell.app_management_message = {"", ""};
                } else if (shell.panel == Panel::Wifi) {
                    open_wifi_page();
                    next_wifi_read = 0;
                    next_wifi_addresses_read = 0;
                }
                break;
            case Action::ClearResidue:
                if (shell.panel == Panel::Storage) {
                    shell.panel = Panel::StorageConfirm;
                }
                break;
            case Action::ConfirmClearResidue:
                if (shell.panel == Panel::StorageConfirm) {
                    std::vector<std::string> installed_ids;
                    for (const auto &app : system.list_apps()) {
                        installed_ids.push_back(app.manifest.id);
                    }
                    const auto volume = system.get_storage_layout().internal;
                    auto removed = watch::storage::clear_uninstalled(volume.root_path, installed_ids);
                    if (!removed) {
                        ESP_LOGW(TAG, "App storage cleanup: %s", removed.error().c_str());
                    }
                    shell.storage_message = removed ? (*removed ? words::clean_done : words::no_residue) : words::clean_failed;
                    shell.panel = Panel::Storage;
                    next_storage_read = 0;
                }
                break;
            case Action::ToggleWifi:
                shell.wifi_toggle_failed = !preferences.enable_wifi(!preferences.wifi_enabled);
                if (!shell.wifi_toggle_failed &&
                        (shell.panel == Panel::Wifi || (shell.panel == Panel::Quick && shell.quick_parent == Panel::Wifi))) {
                    open_wifi_page();
                    next_wifi_read = 0;
                    next_wifi_addresses_read = 0;
                }
                if (shell.panel == Panel::Quick && esp_lv_adapter_lock(100) == ESP_OK) {
                    shell.toast.show(shell.wifi_toggle_failed ? preferences.wifi_status_text() :
                                     tr(preferences.wifi_enabled ? words::on : words::off),
                                     shell.wifi_toggle_failed ? ui::SEMANTIC_DANGER : ui::ACCENT_PRIMARY);
                    esp_lv_adapter_unlock();
                }
                break;
            case Action::BluetoothScan:
            case Action::BluetoothConnect:
            case Action::BluetoothStop:
                if (shell.panel == Panel::Bluetooth) {
                    esp_err_t result = ESP_OK;
                    if (event.action == Action::BluetoothScan) {
                        result = watch_ble_scan(WATCH_BLE_SETTINGS);
                    } else if (event.action == Action::BluetoothStop) {
                        result = watch_ble_central_close(WATCH_BLE_SETTINGS) ? ESP_OK : ESP_FAIL;
                    } else if (event.value >= 0 && static_cast<size_t>(event.value) < shell.bluetooth_addresses.size()) {
                        result = watch_ble_connect(WATCH_BLE_SETTINGS, shell.bluetooth_addresses[event.value].data());
                    }
                    if (result != ESP_OK && esp_lv_adapter_lock(100) == ESP_OK) {
                        const auto error = result == ESP_ERR_INVALID_STATE ? words::bluetooth_busy :
                            event.action == Action::BluetoothScan ? words::bluetooth_scan_failed :
                            event.action == Action::BluetoothConnect ? words::bluetooth_connect_failed : words::bluetooth_stopping;
                        shell.toast.show(tr(error), ui::SEMANTIC_DANGER);
                        esp_lv_adapter_unlock();
                    }
                }
                break;
            case Action::SwitchWifiMode:
                if (shell.panel == Panel::Wifi) {
                    const auto mode = preferences.wifi_mode() == WifiMode::Station ? WifiMode::Hotspot : WifiMode::Station;
                    if (!preferences.set_wifi_mode(mode) && esp_lv_adapter_lock(100) == ESP_OK) {
                        shell.toast.show(tr(preferences.app_hotspot_active() ? words::wifi_app_hotspot_busy :
                                            words::wifi_mode_failed), ui::SEMANTIC_DANGER);
                        esp_lv_adapter_unlock();
                    }
                    open_wifi_page();
                    next_wifi_read = 0;
                    next_wifi_addresses_read = 0;
                }
                break;
            case Action::EditHotspotName:
            case Action::EditHotspotPassword:
                if (shell.panel == Panel::Wifi && preferences.wifi_mode() == WifiMode::Hotspot) {
                    const bool name = event.action == Action::EditHotspotName;
                    open_wifi_editor(name ? WifiInput::HotspotName : WifiInput::HotspotPassword,
                                     name ? preferences.wifi_hotspot_name() : preferences.wifi_hotspot_password());
                }
                break;
            case Action::ToggleMute: {
                int target = 0;
                if (preferences.volume > 0) {
                    shell.saved_volume_before_mute = preferences.volume;
                    target = 0;
                } else {
                    target = shell.saved_volume_before_mute > 0 ? shell.saved_volume_before_mute : 55;
                }
                shell.speaker_available = preferences.set_volume(target);
                publish_system_levels();
                break;
            }
            case Action::ToggleKeepAwake: {
                if (preferences.timeout_s > 0) {
                    shell.saved_timeout_before_awake = preferences.timeout_s;
                    preferences.set_timeout(0);
                } else {
                    preferences.set_timeout(shell.saved_timeout_before_awake > 0 ? shell.saved_timeout_before_awake : 30);
                }
                break;
            }
            case Action::Scan:
                if (shell.panel == Panel::Wifi) {
                    preferences.scan();
                }
                break;
            case Action::SelectNetwork:
                if (shell.panel == Panel::Wifi && preferences.wifi_mode() == WifiMode::Station &&
                        shell.rendered_network_revision == preferences.network_revision &&
                        event.value >= 0 && static_cast<size_t>(event.value) < shell.listed_networks.size()) {
                    const auto &network = shell.listed_networks[event.value];
                    if (preferences.wifi_network_saved(network)) {
                        shell.selected_network = network;
                        shell.panel = Panel::WifiDetails;
                    } else {
                        select_wifi_network(network);
                    }
                    next_wifi_read = 0;
                    next_wifi_addresses_read = 0;
                }
                break;
            case Action::WifiConnectSaved:
                if (shell.panel == Panel::WifiDetails && shell.selected_network) {
                    select_wifi_network(*shell.selected_network);
                }
                break;
            case Action::WifiForget:
                if (shell.panel == Panel::WifiDetails && shell.selected_network) {
                    if (preferences.forget_wifi_network(*shell.selected_network)) {
                        shell.selected_network.reset();
                        shell.panel = Panel::Wifi;
                        next_wifi_read = 0;
                        next_wifi_addresses_read = 0;
                    } else if (esp_lv_adapter_lock(100) == ESP_OK) {
                        shell.toast.show(tr(words::wifi_forget_failed), ui::SEMANTIC_DANGER);
                        esp_lv_adapter_unlock();
                    }
                }
                break;
            case Action::Join: {
                const auto input = shell.wifi_input;
                const bool station = input == WifiInput::NetworkPassword;
                if (shell.panel != Panel::Password || (station && !shell.selected_network) ||
                        esp_lv_adapter_lock(100) != ESP_OK) break;

                std::string value = lv_textarea_get_text(shell.keyboard.field);
                const bool name = input == WifiInput::HotspotName;
                const bool valid = station ? value.size() >= 8 : name ? !value.empty() && value.size() <= 32 :
                    value.size() >= 8 && value.size() <= 63 &&
                    std::ranges::all_of(value, [](unsigned char c) { return c >= 32 && c <= 126; });
                if (!valid) {
                    text_if_changed(shell.keyboard.hint, tr(station ? words::short_password :
                        name ? words::wifi_hotspot_name_hint : words::wifi_hotspot_password_hint));
                    esp_lv_adapter_unlock();
                    std::fill(value.begin(), value.end(), '\0');
                    break;
                }
                esp_lv_adapter_unlock();
                const bool saved = station ? preferences.connect(*shell.selected_network, value) :
                    preferences.set_wifi_hotspot(name ? value : preferences.wifi_hotspot_name(),
                                                 name ? preferences.wifi_hotspot_password() : value);
                std::fill(value.begin(), value.end(), '\0');
                if (saved) {
                    shell.panel = Panel::Wifi;
                    shell.selected_network.reset();
                    next_wifi_addresses_read = 0;
                } else if (esp_lv_adapter_lock(100) == ESP_OK) {
                    text_if_changed(shell.keyboard.hint, tr(station ? preferences.wifi_connection_status() :
                                                            words::wifi_hotspot_save_failed));
                    esp_lv_adapter_unlock();
                }
                break;
            }
            case Action::SetBottomMode:
                if (shell.panel == Panel::Controls) {
                    preferences.set_bottom_mode(static_cast<BottomMode>(event.value));
                }
                break;
            case Action::SetAppBottomMode: {
                const auto active = system.get_active_app();
                const auto owner = active && active->app_id == event.app_id ? active : system.get_app(event.app_id);
                if (owner && (owner->app_id == (active ? active->app_id : core::INVALID_APP_ID) ||
                        owner->state == core::AppState::Starting)) {
                    shell.bottom_owner = event.app_id;
                    shell.app_bottom = static_cast<BottomMode>(event.value);
                }
                break;
            }
            case Action::SetAppKeepAwake: {
                const auto active = system.get_active_app();
                const auto owner = active && active->app_id == event.app_id ? active : system.get_app(event.app_id);
                if (owner && (owner->app_id == (active ? active->app_id : core::INVALID_APP_ID) ||
                        owner->state == core::AppState::Starting)) {
                    shell.keep_awake_owner = event.app_id;
                    shell.app_keep_awake = event.value != 0;
                    shell.last_touch_us.store(esp_timer_get_time());
                }
                break;
            }
            case Action::PickButton:
                if (shell.panel == Panel::Controls && event.value >= 0 &&
                        static_cast<size_t>(event.value) < button_titles.size()) {
                    shell.selected_button = static_cast<size_t>(event.value);
                    shell.panel = Panel::ButtonBinding;
                }
                break;
            case Action::SetButtonBinding:
                if (shell.panel == Panel::ButtonBinding) {
                    preferences.set_button_binding(shell.selected_button, static_cast<ButtonBinding>(event.value));
                    shell.panel = Panel::Controls;
                }
                break;
            case Action::ToggleDisplay:
                if (timer_chime_start_touch) {
                    stop_chime();
                } else if (shell.power_buttons_ready.load()) {
                    enter_standby(PowerMode::ManualScreenOff);
                }
                break;
            case Action::SetAppStandby: {
                const auto active = system.get_active_app();
                const auto owner = active && active->app_id == event.app_id ? active : system.get_app(event.app_id);
                if (owner && (owner->app_id == (active ? active->app_id : core::INVALID_APP_ID) ||
                        owner->state == core::AppState::Starting)) {
                    shell.standby_owner = event.app_id;
                    shell.app_standby = static_cast<StandbyMode>(event.value);
                }
                break;
            }
            case Action::PowerMenu:
                shell.last_touch_us.store(esp_timer_get_time());
                shell.power_menu = true;
                shell.power_command_failed = false;
                power_menu_needs_refresh = true;
                break;
            case Action::CancelPower:
                shell.power_menu = false;
                power_menu_needs_refresh = false;
                break;
            case Action::ShutDown:
            case Action::Restart:
                if (shell.power_menu && gpio_get_level(BOOT_BUTTON_PIN) != 0 &&
                        gpio_get_level(POWER_BUTTON_PIN) == 0) {
                    if (auto active = system.get_active_app()) {
                        auto closed = system.stop_app(active->app_id);
                        if (!closed) {
                            ESP_LOGW(TAG, "Close before power off: %s", closed.error().c_str());
                        }
                    }
                    if (event.action == Action::Restart) {
                        esp_restart();
                    }
                    if (!watch_axp2101_shutdown()) {
                        ESP_LOGE(TAG, "Could not shut down through the PMU");
                        shell.power_command_failed = true;
                    }
                }
                break;
            case Action::BrightnessPreview:
                if (!shell.in_standby()) {
                    apply_brightness(output_id, event.value);
                }
                break;
            case Action::Brightness:
                if (shell.in_standby() || apply_brightness(output_id, event.value)) {
                    preferences.set_brightness(event.value);
                    publish_system_levels();
                }
                break;
            case Action::VolumePreview:
                shell.speaker_available = preferences.preview_volume(event.value);
                break;
            case Action::Volume:
                shell.speaker_available = preferences.set_volume(event.value);
                publish_system_levels();
                break;
            case Action::ReadPendingInput:
            case Action::RuntimeDirty:
                break;
            case Action::ButtonGesture:
                break;
            case Action::Timeout:
                preferences.set_timeout(event.value);
                break;
            case Action::SetLanguage:
                if (event.value == static_cast<int>(watch::Language::Chinese) ||
                        event.value == static_cast<int>(watch::Language::English)) {
                    preferences.set_language(static_cast<watch::Language>(event.value));
                }
                next_power_read = 0;
                break;
            case Action::Wake:
                if (accepts_standby_wake(shell.power_mode.load(), event.value != 0)) {
                    wake_display();
                }
                break;
            case Action::FlashNotice: {
                const bool show = event.value != 0;
                if (show && shell.in_standby() && wake_display()) {
                    apply_brightness(output_id, std::max(preferences.brightness, 55));
                }
                shell.last_touch_us.store(esp_timer_get_time());
                shell.flash_notice_active.store(show);
                if (esp_lv_adapter_lock(200) == ESP_OK) {
                    if (show) {
                        lv_obj_add_flag(shell.sleep_blocker, LV_OBJ_FLAG_HIDDEN);
                        lv_obj_remove_flag(shell.flash_page, LV_OBJ_FLAG_HIDDEN);
                        lv_obj_move_foreground(shell.flash_page);
                    } else {
                        lv_obj_add_flag(shell.flash_page, LV_OBJ_FLAG_HIDDEN);
                    }
                    lv_refr_now(nullptr);
                    esp_lv_adapter_unlock();
                }
                break;
            }
            }
        }
        ++shell.ui_iterations;
        if (pending_launch) {
            const auto now = esp_timer_get_time();
            if (shell.in_standby() || shell.panel != Panel::None || shell.power_menu ||
                    shell.flash_notice_active.load() || system.get_active_app()) {
                cancel_launch();
            } else if (now >= pending_launch->expires_at) {
                ESP_LOGW(TAG, "Launch cancelled after waiting for memory: id=%u, RAM=%u, PSRAM=%u",
                    static_cast<unsigned>(pending_launch->id),
                    static_cast<unsigned>(heap_caps_get_free_size(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT)),
                    static_cast<unsigned>(heap_caps_get_free_size(MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT)));
                cancel_launch();
                show_launch_notice(words::app_memory_unavailable, ui::SEMANTIC_DANGER);
            } else if (now >= pending_launch->retry_at) {
                const auto app_id = pending_launch->id;
                if (system.app_launch_ready()) {
                    auto started = system.start_app(app_id);
                    if (started) {
                        ESP_LOGI(TAG, "Runtime app started: %u", static_cast<unsigned>(app_id));
                        cancel_launch();
                    } else if (!is_app_memory_error(started.error())) {
                        ESP_LOGE(TAG, "Launch failed: %s", started.error().c_str());
                        cancel_launch();
                        show_launch_notice(words::open_failed, ui::SEMANTIC_DANGER);
                    }
                }
                if (pending_launch) {
                    pending_launch->retry_at = esp_timer_get_time() + launch_retry_us;
                    if (!pending_launch->notice_shown && shell.loading_app.load() != app_id) {
                        pending_launch->notice_shown = show_launch_notice(words::app_waiting_memory, ui::SEMANTIC_INFO, 3000);
                        if (pending_launch->notice_shown) {
                            ESP_LOGI(TAG, "Waiting for app launch memory: id=%u", static_cast<unsigned>(app_id));
                        }
                    }
                }
            }
        }
        if (power_menu_needs_refresh && wake_display()) {
            // Present the system prompt before the loop polls other device services.
            if (esp_lv_adapter_lock(100) == ESP_OK) {
                update_power_layers(shell.effective_bottom.load());
                shell.scene.store("power");
                const auto requested = shell.power_menu_requested_us.exchange(0);
                if (requested) {
                    shell.power_menu_dispatch_ms.store(static_cast<int>((esp_timer_get_time() - requested) / 1000));
                }
                esp_lv_adapter_unlock();
                power_menu_needs_refresh = false;
            }
        }
        const auto now_ms = esp_timer_get_time() / 1000;
        int64_t bg_timer_at = 0;
        const auto old_alert_count = timer_alerts.size();
        bool bg_audio = false;
        {
            std::lock_guard lock(bg_tasks.mutex);
            if (bg_tasks.claim && bg_tasks.claim->kind == BackgroundKind::Audio &&
                    !system.hardware->is_music_playing()) {
                bg_tasks.audio = {};
                bg_tasks.claim.reset();
            }
            bg_audio = bg_tasks.audio.active;
            for (auto &[owner, timer] : bg_tasks.timers) {
                if (timer.deadline_ms > now_ms) {
                    const int64_t at = timer.deadline_ms * 1000;
                    if (!bg_timer_at || at < bg_timer_at) bg_timer_at = at;
                } else if (!timer.notified) {
                    timer.notified = true;
                    bg_tasks.release(owner, BackgroundKind::Timer);
                    const auto &message = timer.done_text.empty() ? timer.label : timer.done_text;
                    timer_alerts.push_back({owner, LV_SYMBOL_BELL "  " +
                        (message.empty() ? (preferences.language == watch::Language::Chinese ?
                            "计时完成" : "Timer done") : message), bg_color_hex(timer.color)});
                }
            }
        }
        if (timer_alerts.size() > old_alert_count) {
            if (preferences.volume > 0 && !timer_chime_start_touch) {
                if (system.hardware->start_timer_chime()) {
                    timer_chime_start_touch = shell.touch_releases.load();
                    timer_chime_until = esp_timer_get_time() + timer_chime_max_duration_us;
                }
            }
            wake_display();
        }
        if (timer_alert_until && esp_timer_get_time() >= timer_alert_until) {
            timer_alerts.pop_front();
            timer_alert_until = 0;
        }
        if (!timer_alerts.empty() && timer_alert_until == 0 && wake_display()) {
            const auto shown_at = esp_timer_get_time();
            shell.last_touch_us.store(shown_at);
            timer_alert_until = shown_at + timer_alert_duration_us;
        }
        if (timer_alerts.empty() && !timer_alert_visible && !shell.screen_off() && !had_event &&
                (ui::touch_down.load() || ui::any_list_scrolling())) {
            continue;
        }
        preferences.poll();
        auto bluetooth = watch_ble_role();
        if (bluetooth == WATCH_BLE_SETTINGS) {
            const auto state = watch_ble_snapshot(WATCH_BLE_SETTINGS);
            if (state.closing || ((shell.panel != Panel::Bluetooth || shell.screen_off()) &&
                    state.state != WATCH_BLE_CONNECTED && state.state != WATCH_BLE_CONNECTING)) {
                watch_ble_central_close(WATCH_BLE_SETTINGS);
            }
        } else if (bluetooth == WATCH_BLE_APP) {
            retry_app_bluetooth_stop();
        }

        const auto active = system.get_active_app();
        const bool app_active = active.has_value();
        const auto active_id = active ? active->app_id : core::INVALID_APP_ID;
        if (wifi_requested_by != core::INVALID_APP_ID && wifi_requested_by != active_id) {
            preferences.release_app_wifi();
            wifi_requested_by = core::INVALID_APP_ID;
            wifi_request_retry_at = 0;
        }
        const auto wifi_request = shell.wifi_connect_request.exchange(core::INVALID_APP_ID);
        if (wifi_request != core::INVALID_APP_ID) {
            const auto req_now = esp_timer_get_time();
            const bool can_retry = wifi_requested_by != active_id ||
                                   (!preferences.wifi_connected && !preferences.wifi_connecting() &&
                                    req_now >= wifi_request_retry_at);
            if (wifi_request == active_id && can_retry && !shell.in_standby()) {
                wifi_requested_by = active_id;
                wifi_request_retry_at = req_now + 3'000'000;
                preferences.request_wifi_connection();
            } else if (wifi_request != active_id) {
                // on_start can run before System Core marks the app as foreground.
                const auto owner = system.get_app(wifi_request);
                const auto current = system.get_active_app();
                if (owner && (owner->state == core::AppState::Starting ||
                        (current && current->app_id == wifi_request))) {
                    auto empty = core::INVALID_APP_ID;
                    shell.wifi_connect_request.compare_exchange_strong(empty, wifi_request);
                }
            }
        }
        const auto settings_revision = app_config::revision.load();
        if (active_id != configured_owner || settings_revision != config_revision) {
            configured_owner = active_id;
            config_revision = settings_revision;
            configured_standby = active ? app_config::configured_standby(active->manifest.id) : std::nullopt;
        }
        if (shell.standby_owner != active_id) {
            shell.standby_owner = core::INVALID_APP_ID;
            shell.app_standby.reset();
        }
        auto standby = configured_standby.value_or(
            shell.app_standby == StandbyMode::Dimmed ? StandbyMode::Dimmed : StandbyMode::Default);
        const auto receiver = system.iphone->background_owner();
        std::optional<BackgroundClaim> background;
        std::optional<BackgroundRequest> request;
        {
            std::lock_guard lock(bg_tasks.mutex);
            if (bg_tasks.claim && bg_tasks.claim->kind == BackgroundKind::Standby &&
                    (!shell.screen_off() || !app_active || active->manifest.id != bg_tasks.claim->owner ||
                        standby != StandbyMode::Background)) {
                bg_tasks.claim.reset();
            }
            if (app_active && standby == StandbyMode::Background) {
                if (bg_tasks.claim && bg_tasks.claim->owner != active->manifest.id) {
                    standby = StandbyMode::Default;
                } else if (shell.screen_off() && !bg_tasks.claim) {
                    bg_tasks.acquire(active->manifest.id, BackgroundKind::Standby);
                }
            }
            background = bg_tasks.claim;
            if (!shell.power_menu && !shell.flash_notice_active.load() && !closing_background) {
                request = std::exchange(bg_tasks.request, std::nullopt);
            }
        }
        if (closing_background) {
            if (!background || background->generation != closing_background->generation) {
                const auto name = app_name(closing_background->owner);
                background_notice = preferences.language == watch::Language::Chinese ?
                    "已结束 " + name + " 后台" : "Ended " + name + " in the background";
                closing_background.reset();
                if (auto replacing = std::exchange(replacing_background, std::nullopt)) {
                    controls.send_background_decision(replacing->requested.owner, !background &&
                        app_active && active->manifest.id == replacing->requested.owner);
                }
            } else if (esp_timer_get_time() >= background_stop_by) {
                closing_background.reset();
                background_notice = tr(words::background_stop_failed);
                if (auto replacing = std::exchange(replacing_background, std::nullopt))
                    controls.send_background_decision(replacing->requested.owner, false);
            }
        }
        if (request) {
            const auto &owner = request->requested.owner;
            if (!app_active || active->manifest.id != owner) {
                controls.send_background_decision(owner, false);
            } else if (!background) {
                controls.send_background_decision(owner, true);
            } else if (background->generation == request->current.generation && begin_background_stop(*background)) {
                replacing_background = std::move(request);
            } else {
                if (background_notice.empty()) background_notice = tr(words::background_stop_failed);
                controls.send_background_decision(owner, false);
            }
        }
        const auto background_name = shell.panel == Panel::Background && background ? app_name(background->owner) : "";
        if (!app_active || active->app_id != shell.bottom_owner) {
            shell.bottom_owner = core::INVALID_APP_ID;
            shell.app_bottom = BottomMode::Inherit;
        }
        if (!app_active || active->app_id != shell.keep_awake_owner) {
            if (shell.app_keep_awake) {
                shell.last_touch_us.store(esp_timer_get_time());
            }
            shell.keep_awake_owner = core::INVALID_APP_ID;
            shell.app_keep_awake = false;
        }
        const bool use_app_bottom = app_active && shell.panel == Panel::None &&
                                    preferences.bottom_mode != BottomMode::Disabled &&
                                    shell.app_bottom != BottomMode::Inherit;
        const auto bottom = use_app_bottom ? shell.app_bottom : preferences.bottom_mode;
        shell.effective_bottom.store(bottom);
        const bool screen_off = shell.screen_off();
        const bool managing_apps = !screen_off && shell.panel == Panel::InstalledApps;
        const bool launcher_visible = !screen_off && shell.show_apps && !app_active && shell.panel == Panel::None;
        std::vector<AppItem> apps;
        if (launcher_visible || managing_apps) {
            apps.push_back({core::INVALID_APP_ID, tr(words::clock), "", std::string(watch::system_apps::clock), "clock", 'C', {}});
            apps.push_back({core::INVALID_APP_ID, tr(words::settings), "", std::string(watch::system_apps::settings), "settings", 'S', {}});
            for (const auto &app : system.list_apps()) {
                // An existing ESPAgent install stays available for uninstall in Settings.
                if (launcher_visible && app.manifest.id == "watch.app.iphone") continue;
                if (app.manifest.kind == core::AppKind::Runtime && (managing_apps || app.manifest.visible)) {
                    std::string icon_path;
                    if (launcher_visible && !watch::system_apps::reserved(app.manifest.id) && !app.manifest.app_path.empty()) {
                        icon_path = app.manifest.app_path + "/";
                        if (app.manifest.icon_path.ends_with(".png")) {
                            icon_path += app.manifest.icon_path;
                        } else {
                            if (!app.manifest.resource_dir.empty()) icon_path += app.manifest.resource_dir + "/";
                            icon_path += "launcher.png";
                        }
                    }
                    apps.push_back({app.app_id, core::resolve_app_display_name(app.manifest,
                                        preferences.language == watch::Language::Chinese ? "zh-CN" : "en"),
                                    app.manifest.version, app.manifest.id, app.manifest.icon_id,
                                    app.manifest.name.empty() ? '\0' : app.manifest.name.front(), std::move(icon_path)});
                }
            }
        }
        if (launcher_visible) {
            std::ranges::stable_sort(apps, {}, [](const AppItem &app) {
                return watch::system_apps::launcher_priority(app.manifest_id);
            });
        }
        const auto retry_now = esp_timer_get_time();
        if (!app_slots::indexed.load() && retry_now >= next_index_retry && !ui::touch_down.load()) {
            app_index::register_installed(system);
            next_index_retry = esp_timer_get_time() + 5'000'000;
            redraw_apps = true;
        }
        if (retry_now >= next_catalog_refresh && !ui::touch_down.load() &&
                shell.standby_catalog_seen != shell.standby_catalog_revision.load()) {
            refresh_standby_catalog(system);
            next_catalog_refresh = retry_now + 2'000'000;
        }
        const bool face_visible = !app_active && !shell.show_apps && shell.panel == Panel::None && !shell.power_menu;
        if (!screen_off && face_visible && !pending_launch && !system.preparing_app_start()) prepare_clock_face();
        const auto now_us = esp_timer_get_time();
        if (screen_off) {
            next_wifi_read = 0;
            next_power_read = 0;
        }
        if (!screen_off && now_us >= next_power_read) {
            power_status = read_power();
            power = power_text(power_status);
            next_power_read = now_us + 1'000'000;
        }
        if (!screen_off && now_us >= next_wifi_read) {
            wifi_strength = wifi_dot_count(preferences.wifi_rssi());
            next_wifi_read = now_us + 5'000'000;
        }
        const bool show_station_addresses = shell.panel == Panel::WifiDetails && preferences.wifi_connected;
        const bool show_hotspot_address = shell.panel == Panel::Wifi && preferences.wifi_hotspot_active();
        if (screen_off || (!show_station_addresses && !show_hotspot_address)) {
            wifi_addresses.reset();
            hotspot_ip.clear();
            next_wifi_addresses_read = 0;
        } else if (now_us >= next_wifi_addresses_read) {
            wifi_addresses = show_station_addresses ? preferences.wifi_addresses() : std::nullopt;
            hotspot_ip = show_hotspot_address ? preferences.wifi_hotspot_ip() : std::string{};
            next_wifi_addresses_read = now_us + 1'000'000;
        }
        const bool keep_awake = app_active && shell.panel == Panel::None &&
                                ((shell.app_keep_awake && !system.app_ui->badge_inactive()) ||
                                 active->manifest.id == "watch.app.nomi");
        if (keep_awake) {
            shell.last_touch_us.store(now_us);
        }
        if (preferences.timeout_s > 0 && !keep_awake && timer_alerts.empty() && !timer_chime_start_touch && !closing_background &&
                !shell.power_menu && !shell.flash_notice_active.load() &&
                shell.loading_app.load() == core::INVALID_APP_ID &&
                !shell.in_standby() && shell.power_buttons_ready.load() &&
                !ui::touch_down.load() &&
                now_us - shell.last_touch_us.load() >= preferences.timeout_s * 1'000'000LL) {
            enter_standby(app_active && shell.panel == Panel::None && standby == StandbyMode::Dimmed
                              ? PowerMode::Dimmed : PowerMode::ScreenOff);
        } else if (shell.power_mode.load() == PowerMode::Dimmed && standby != StandbyMode::Dimmed) {
            enter_standby(PowerMode::ScreenOff);
        }
        if (shell.panel != Panel::About || shell.in_standby() || shell.power_menu) {
            next_memory_read = 0;
        } else if (now_us >= next_memory_read) {
            multi_heap_info_t heap{};
            heap_caps_get_info(&heap, MALLOC_CAP_8BIT);
            shell.used_heap_bytes = heap.total_allocated_bytes;
            next_memory_read = now_us + 1'000'000;
        }
        if (screen_off || shell.panel != Panel::Storage) {
            next_storage_read = 0;
        } else if (now_us >= next_storage_read) {
            const auto volume = system.get_storage_layout().internal;
            auto capacity = watch::storage::capacity(volume.mount_point);
            shell.storage_capacity = capacity ? std::optional(*capacity) : std::nullopt;
            next_storage_read = now_us + 2'000'000;
        }
        if (esp_lv_adapter_lock(100) != ESP_OK) {
            continue;
        }
        timer_alert_visible = timer_alert_until && !shell.in_standby() && shell.panel != Panel::Background &&
            !shell.power_menu && !shell.flash_notice_active.load();
        lv_obj_set_flag(shell.timer_alert, LV_OBJ_FLAG_HIDDEN, !timer_alert_visible);
        if (timer_alert_visible) {
            const auto &alert = timer_alerts.front();
            shell.toast.hide();
            text_if_changed(lv_obj_get_child(shell.timer_alert, 0), alert.text);
            lv_obj_set_style_border_color(shell.timer_alert, lv_color_hex(alert.color), LV_PART_MAIN);
        }
        if (!shell.screen_off() && !had_event && (ui::touch_down.load() || ui::any_list_scrolling())) {
            esp_lv_adapter_unlock();
            continue;
        }
        if (rendered_language != preferences.language) {
            for (const auto &entry : shell.translations) {
                ui::invalidate_card_cache(entry.object);
                entry.set_text(entry.object, tr(entry.text));
            }
            rendered_language = preferences.language;
            shell.language_code.store(preferences.language == watch::Language::Chinese ? "zh-CN" : "en");
            redraw_apps = true;
        }
        auto *overlay_parent = app_active ? lv_obj_get_parent(shell.sleep_blocker) : lv_obj_get_parent(shell.root);
        if (lv_obj_get_parent(shell.overlay) != overlay_parent) {
            lv_obj_set_parent(shell.overlay, overlay_parent);
            if (app_active) {
                lv_obj_move_to_index(shell.overlay, lv_obj_get_index(shell.system_handle));
            }
        }
        update_panel(power, wifi_addresses, hotspot_ip);
        if (shell.panel == Panel::Background) {
            displayed_background = background;
            std::string name = tr(words::background_empty);
            const char *detail = "";
            if (background) {
                name = background_name;
                switch (background->kind) {
                case BackgroundKind::Timer: detail = tr(words::background_timer_stop); break;
                case BackgroundKind::Audio: detail = tr(words::background_audio_stop); break;
                case BackgroundKind::Receiver: detail = tr(words::background_receiver_stop); break;
                case BackgroundKind::Standby: detail = tr(words::background_running); break;
                }
            }
            text_if_changed(shell.background_name, name);
            text_if_changed(shell.background_detail, closing_background ? tr(words::background_stopping) : detail);
            const bool can_act = !closing_background && background.has_value();
            lv_obj_set_flag(shell.background_stop, LV_OBJ_FLAG_HIDDEN, !can_act);
            lv_obj_set_flag(shell.background_open, LV_OBJ_FLAG_HIDDEN, !can_act);
        }
        const auto page = watch::try_app_task([&] {
            return system.app_ui->render(active ? active->app_id : core::INVALID_APP_ID, shell.overlay,
                shell.panel == Panel::None && !shell.power_menu && !shell.screen_off());
        });
        if (!page) {
            system.app_ui->release_for_app_start();
            esp_lv_adapter_unlock();
            if (active) {
                ESP_LOGW(TAG, "Closing app %u after rendering failed (%s)", static_cast<unsigned>(active->app_id),
                    page.error() == watch::AppTaskFailure::Memory ? "out of memory" : "exception");
                (void)system.stop_app(active->app_id);
                show_launch_notice(words::open_failed, ui::SEMANTIC_DANGER);
            }
            continue;
        }
        const bool runtime_page_visible = *page;
        if (!timer_alert_visible) {
            if (auto toast = system.app_ui->take_toast()) shell.toast.show(toast->text, toast->color);
            if (!background_notice.empty() && !shell.in_standby() && !shell.power_menu &&
                    !shell.flash_notice_active.load()) {
                shell.toast.show(std::exchange(background_notice, {}), ui::SEMANTIC_INFO, 3200);
            }
        }
        const bool app_loading = shell.loading_app.load() != core::INVALID_APP_ID;
        ui::set_scroll_cache_active(!app_loading && !pending_launch && !system.preparing_app_start() &&
            !shell.in_standby() && (shell.panel != Panel::None || runtime_page_visible || launcher_visible));
        update_power_layers(bottom);
        lv_obj_set_flag(shell.app_loading_page, LV_OBJ_FLAG_HIDDEN, !app_loading);
        if (!app_loading && shell.app_loading_icon && lv_obj_get_child_count(shell.app_loading_icon) > 0) {
            lv_obj_clean(shell.app_loading_icon);
        }
        lv_obj_set_flag(shell.root, LV_OBJ_FLAG_HIDDEN, app_active || shell.panel != Panel::None);
        lv_obj_set_flag(shell.home, LV_OBJ_FLAG_HIDDEN, shell.show_apps);
        lv_obj_set_flag(shell.launcher, LV_OBJ_FLAG_HIDDEN, !shell.show_apps);
        if (managing_apps && apps != shell.rendered_installed_apps && !ui::is_list_scrolling(shell.installed_list)) {
            draw_installed_apps(apps);
            shell.rendered_installed_apps = std::move(apps);
        }
        if (launcher_visible) {
            if ((redraw_apps || apps != shell.rendered_apps) && !ui::touch_down.load() && !ui::any_list_scrolling()) {
                draw_apps(apps);
                shell.rendered_apps = std::move(apps);
                redraw_apps = false;
            }
            update_launcher_status(preferences.wifi_enabled && preferences.wifi_connected ? wifi_strength : 0, power_status);
        }
        if (!app_active && !shell.in_standby()) {
            text_if_changed(shell.power, power);
            if (shell.watch_battery_arc) {
                const int pct = power_status && power_status->percentage ? static_cast<int>(*power_status->percentage) : 0;
                const uint32_t arc_col = (power_status && power_status->charging) ? ACCENT :
                                         (pct > 0 && pct <= 15) ? ui::SEMANTIC_DANGER : ACCENT;
                if (pct != rendered_battery_pct) {
                    lv_arc_set_value(shell.watch_battery_arc, pct);
                    rendered_battery_pct = pct;
                }
                if (arc_col != rendered_battery_col) {
                    lv_obj_set_style_arc_color(shell.watch_battery_arc, lv_color_hex(arc_col), LV_PART_INDICATOR);
                    rendered_battery_col = arc_col;
                }
            }
            if (shell.watch_bg_pill) {
                std::string pill_text;
                std::string pill_owner;
                const char *pill_icon = LV_SYMBOL_BELL;
                uint32_t pill_color = ACCENT;
                {
                    const int64_t now_ms = now_us / 1000;
                    std::lock_guard lock(bg_tasks.mutex);
                    const BgTimerSlot *next_timer = nullptr;
                    for (const auto &[owner, timer] : bg_tasks.timers) {
                        if (timer.deadline_ms > now_ms && (!next_timer || timer.deadline_ms < next_timer->deadline_ms)) {
                            next_timer = &timer;
                            pill_owner = owner;
                        }
                    }
                    if (next_timer) {
                        const int64_t rem_s = (next_timer->deadline_ms - now_ms + 999) / 1000;
                        char buf[48];
                        if (!next_timer->label.empty()) {
                            std::snprintf(buf, sizeof(buf), "%s %02d:%02d", next_timer->label.c_str(),
                                          static_cast<int>(rem_s / 60), static_cast<int>(rem_s % 60));
                        } else {
                            std::snprintf(buf, sizeof(buf), "%02d:%02d",
                                          static_cast<int>(rem_s / 60), static_cast<int>(rem_s % 60));
                        }
                        pill_text = buf;
                        pill_color = bg_color_hex(next_timer->color);
                    } else if (bg_tasks.audio.active) {
                        pill_text = bg_tasks.audio.label.empty() ? "Music" : bg_tasks.audio.label;
                        pill_owner = bg_tasks.audio.owner;
                        pill_icon = LV_SYMBOL_AUDIO;
                        pill_color = bg_color_hex(bg_tasks.audio.color);
                    } else if (!receiver.empty()) {
                        pill_text = "ESPMirror";
                        pill_owner = receiver;
                        pill_icon = LV_SYMBOL_WIFI;
                        pill_color = ui::SEMANTIC_INFO;
                    }
                }
                shell.watch_bg_owner = std::move(pill_owner);
                const bool show_pill = !pill_text.empty() && !shell.show_apps;
                lv_obj_set_flag(shell.watch_bg_pill, LV_OBJ_FLAG_HIDDEN, !show_pill);
                if (show_pill) {
                    if (pill_color != rendered_bg_pill_col) {
                        lv_obj_set_style_bg_color(shell.watch_bg_pill, lv_color_hex(ui::blend_hex(ui::SURFACE_1, pill_color, 16)), LV_PART_MAIN);
                        lv_obj_set_style_border_color(shell.watch_bg_pill, lv_color_hex(ui::blend_hex(ui::SURFACE_1, pill_color, 55)), LV_PART_MAIN);
                        lv_obj_set_style_text_color(shell.watch_bg_icon, lv_color_hex(pill_color), LV_PART_MAIN);
                        rendered_bg_pill_col = pill_color;
                    }
                    text_if_changed(shell.watch_bg_icon, pill_icon);
                    text_if_changed(shell.watch_bg_label, pill_text);
                }
            }
            if (shell.watch_wifi_btn) {
                const int wifi_state = preferences.wifi_connected ? 2 : preferences.wifi_enabled ? 1 : 0;
                if (wifi_state != rendered_wifi_state) {
                    const uint32_t bg = wifi_state == 2 ? ui::blend_hex(ui::SURFACE_1, ui::SEMANTIC_INFO, 18) : ui::SURFACE_1;
                    const uint32_t border = wifi_state == 2 ? ui::blend_hex(ui::SURFACE_1, ui::SEMANTIC_INFO, 50) : ui::STROKE_SUBTLE;
                    const uint32_t ic_col = wifi_state == 2 ? ui::SEMANTIC_INFO :
                                            wifi_state == 1 ? FOREGROUND : MUTED;
                    lv_obj_set_style_bg_color(shell.watch_wifi_btn, lv_color_hex(bg), LV_PART_MAIN);
                    lv_obj_set_style_border_color(shell.watch_wifi_btn, lv_color_hex(border), LV_PART_MAIN);
                    if (auto *ic = lv_obj_get_child(shell.watch_wifi_btn, 0)) {
                        lv_obj_set_style_text_color(ic, lv_color_hex(ic_col), LV_PART_MAIN);
                    }
                    rendered_wifi_state = wifi_state;
                }
            }
        }
        const bool quick_visible = shell.panel == Panel::Quick;
        if (quick_visible) {
            std::string battery = power_status && power_status->percentage
                ? std::to_string(*power_status->percentage) + "%" : "--%";
            if (power_status && power_status->charging) {
                battery += " " LV_SYMBOL_CHARGE;
            } else if (power_status && power_status->external) {
                battery += " USB";
            }
            text_if_changed(shell.quick_power, battery);
        }
        set_clock_face_visible(!shell.in_standby() && face_visible);
        if (!shell.in_standby() && (face_visible || launcher_visible || quick_visible)) {
            const auto seconds = std::time(nullptr);
            if (seconds >= MIN_VALID_TIME) {
                std::tm local{};
                localtime_r(&seconds, &local);
                char clock[8];
                char date[40];
                std::strftime(clock, sizeof(clock), "%H:%M", &local);
                if (preferences.language == watch::Language::Chinese) {
                    constexpr std::array weekdays{"日", "一", "二", "三", "四", "五", "六"};
                    std::snprintf(date, sizeof(date), "%d月%d日  周%s", local.tm_mon + 1, local.tm_mday, weekdays[local.tm_wday]);
                } else {
                    std::strftime(date, sizeof(date), "%a, %d %b", &local);
                }
                if (face_visible) update_clock_face(&local, clock);
                text_if_changed(shell.launcher_clock, clock);
                text_if_changed(shell.quick_clock, clock);
                text_if_changed(shell.date, date);
            } else {
                if (face_visible) update_clock_face(nullptr, "--:--");
                const auto time_status = preferences.wifi_connected ? words::time_syncing :
                    preferences.wifi_enabled ? words::time_wait_for_wifi : words::time_connect_wifi;
                text_if_changed(shell.date, tr(time_status));
            }
        }
        constexpr std::array panel_names{"", "settings", "wifi", "brightness", "volume", "timeout", "about", "password",
                                         "language", "quick", "storage", "storage_confirm", "installed_apps", "uninstall_app",
                                         "wifi_details", "controls", "button_binding", "clock", "bluetooth", "background"};
        const char *next_scene = shell.power_menu ? "power" : app_loading ? "app_loading" : shell.panel == Panel::None ?
                                 (app_active ? "app" : shell.show_apps ? "launcher" : "watch") :
                                 panel_names[static_cast<size_t>(shell.panel)];
        const char *prev_scene = shell.scene.exchange(next_scene);
        if (prev_scene && std::string_view(prev_scene) != next_scene) {
            // Global page-transition anti-bleed-through protection (300 ms).
            ui::suppress_taps_for(300);
        }
        esp_lv_adapter_unlock();
        if (shell.screen_off() && timer_alerts.empty() && !timer_chime_start_touch &&
                !shell.power_menu && !shell.flash_notice_active.load() &&
                standby != StandbyMode::Background && receiver.empty() && !bg_audio &&
                !preferences.wifi_connecting() && !preferences.wifi_hotspot_active() && !preferences.app_hotspot_active() &&
                watch_ble_role() != WATCH_BLE_SETTINGS && watch_ble_role() != WATCH_BLE_APP &&
                !worker_task_pending(WorkerTask::Weather) && !config_portal::install_running() &&
                !system.files->server_running() && !usb_serial_jtag_is_connected() &&
                now_us >= next_sleep_attempt) {
            if (gpio_get_level(POWER_BUTTON_PIN)) {
                wake_display();
                continue;
            }
            if (!system.iphone->stop_for_sleep()) {
                next_sleep_attempt = esp_timer_get_time() + 1'000'000;
                continue;
            }
            const auto wake = sleep_until(deep_sleep_at, bg_timer_at, wifi_suspended_for_sleep);
            if (wake == SleepWake::PowerKey || wake == SleepWake::Touch) {
                wake_display();
            } else if (wake == SleepWake::Retry) {
                next_sleep_attempt = esp_timer_get_time() + 1'000'000;
            }
        }
    }
}

} // namespace watch::app
