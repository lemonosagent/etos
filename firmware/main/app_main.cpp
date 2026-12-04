#include "sdkconfig.h"
#include "app_index.hpp"
#include "app_slots.hpp"
#include "boot_cover.hpp"
#include "boot_health_store.h"
#include "shell_state.hpp"
#include "watch_font_store.hpp"
#include "watch_services.hpp"
#include "watch_weather.hpp"

#include <algorithm>
#include <cstdlib>
#include <ctime>
#include <expected>
#include <memory>

#include "brookesia/service_manager/service/manager.hpp"
#include "esp_flash.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_lv_adapter.h"
#include "esp_ota_ops.h"
#include "esp_psram.h"
#include "esp_timer.h"
#include "freertos/task.h"
#include "hal/wdt_hal.h"
#include "soc/rtc.h"
#include "src/core/lv_obj_event_private.h"

extern "C" const uint32_t watch_boot_health_descriptor
    __attribute__((used, section(".rodata_custom_desc"))) = WATCH_BOOT_HEALTH_DESCRIPTOR;

namespace watch::app {

class StartupGuard {
public:
    StartupGuard()
    {
        const auto *running = esp_ota_get_running_partition();
        const int slot = running->subtype - ESP_PARTITION_SUBTYPE_APP_OTA_0;
        wdt_hal_init(&wdt_, WDT_RWDT, 0, false);
        if (slot < 0 || slot > 1) return;
        slot_ = slot;
        watch_boot_request_write(watch_boot_event_encode(slot_, WATCH_BOOT_EVENT_STARTED));
        wdt_hal_write_protect_disable(&wdt_);
        wdt_hal_config_stage(&wdt_, WDT_STAGE0, 60 * rtc_clk_slow_freq_get_hz(), WDT_STAGE_ACTION_RESET_SYSTEM);
        wdt_hal_enable(&wdt_);
        wdt_hal_write_protect_enable(&wdt_);

        esp_ota_img_states_t state;
        pending_ = esp_ota_get_state_partition(running, &state) == ESP_OK &&
                   state == ESP_OTA_IMG_PENDING_VERIFY;
    }

    ~StartupGuard()
    {
        if (slot_ >= 0 && !complete_.load()) fail(WATCH_BOOT_EVENT_STARTUP_ERROR);
    }

    void shell_ready(bool storage_ready, bool display_ready)
    {
        if (slot_ < 0) return;
        if (!storage_ready) fail(WATCH_BOOT_EVENT_STORAGE_ERROR);
        if (!display_ready) fail(WATCH_BOOT_EVENT_STARTUP_ERROR);

        stable_after_ = esp_timer_get_time() + 3'000'000;
        esp_timer_create_args_t config = {};
        config.callback = [](void *context) { static_cast<StartupGuard *>(context)->check_shell(); };
        config.arg = this;
        config.name = "boot_health";
        if (esp_timer_create(&config, &timer_) != ESP_OK ||
            esp_timer_start_periodic(timer_, 1'000'000) != ESP_OK) {
            fail(WATCH_BOOT_EVENT_STARTUP_ERROR);
        }
    }

private:
    [[noreturn]] void fail(watch_boot_event_t event) const
    {
        watch_boot_request_write(watch_boot_event_encode(slot_, event));
        ESP_LOGE(TAG, "System slot %c failed startup (%s)", 'A' + slot_,
                 event == WATCH_BOOT_EVENT_STORAGE_ERROR ? "LittleFS" : "system initialization");
        esp_restart();
    }

    void check_shell()
    {
        const auto iterations = shell.ui_iterations.load();
        const bool responding = iterations != last_iterations_ || (iterations > 0 && shell.in_standby());
        last_iterations_ = iterations;
        if (!responding || esp_timer_get_time() < stable_after_) return;

        if (pending_ && esp_ota_mark_app_valid_cancel_rollback() != ESP_OK) {
            fail(WATCH_BOOT_EVENT_STARTUP_ERROR);
        }
        watch_boot_request_write(watch_boot_event_encode(slot_, WATCH_BOOT_EVENT_READY));
        auto health = watch_boot_health_read(slot_, esp_app_get_description()->app_elf_sha256);
        if (watch_boot_health_acknowledge(&health)) {
            watch_boot_health_write(slot_, &health);
        }
        wdt_hal_write_protect_disable(&wdt_);
        wdt_hal_disable(&wdt_);
        wdt_hal_write_protect_enable(&wdt_);
        esp_timer_stop(timer_);
        esp_timer_delete(timer_);
        complete_.store(true);
        ESP_LOGI(TAG, "System slot confirmed");
    }

    int slot_ = -1;
    bool pending_ = false;
    std::atomic<bool> complete_{false};
    uint32_t last_iterations_ = 0;
    int64_t stable_after_ = 0;
    wdt_hal_context_t wdt_{};
    esp_timer_handle_t timer_ = nullptr;
};

std::expected<Display::OutputInfo, std::string> start_display(service::ServiceManager &services)
{
    static auto binding = services.bind(Display::get_name().data());
    if (!binding.is_valid()) {
        return std::unexpected("Could not bind Display");
    }
    const auto response = Display::call_function_sync<boost::json::array>(Display::FunctionId::GetOutputs, SERVICE_TIMEOUT);
    std::vector<Display::OutputInfo> outputs;
    if (!response || !BROOKESIA_DESCRIBE_FROM_JSON(boost::json::value(*response), outputs) || outputs.empty()) {
        return std::unexpected("No display output");
    }
    auto output = std::move(outputs.front());
    gui::DisplaySourceConfig source;
    source.output_name = output.name;
    source.buffer_height = 32;
    source.require_double_buffer = true;
    source.task_core_id = 1;
    source.tick_period_ms = 1;
    source.task_min_delay_ms = 1;
    if (!gui::DisplaySource::get_instance().start(source)) {
        return std::unexpected("Could not start LVGL display source");
    }
    auto selected = Display::call_function_sync(Display::FunctionId::SetActiveSourceRole,
        output.name, std::string(gui::DISPLAY_SOURCE_ROLE), SERVICE_TIMEOUT);
    if (!selected) {
        return std::unexpected(selected.error());
    }

    return output;
}

bool setup_gestures(const Display::OutputInfo &output)
{
    auto &display = DisplayService::get_instance();
    Display::TouchGestureConfig config{};
    config.enabled = true;
    config.threshold.vertical_edge = 38;
    config.threshold.horizontal_edge = ui::BACK_EDGE_WIDTH;
    config.threshold.direction_vertical = 30;
    config.threshold.direction_horizon = 30;
    auto configured = display.set_touch_gesture_config(output.id, config);
    if (!configured) {
        ESP_LOGW(TAG, "Touch gestures: %s", configured.error().c_str());
        return false;
    }

    // Yield periodic shell work as soon as the controller reports contact,
    // without waiting for the separate gesture recognition timer.
    static auto touch_subscription = display.connect_touch_updated(output.name,
        [](const std::string &, const DisplayService::TouchSnapshot &sample) {
            if (sample.valid) ui::touch_down.store(!sample.points.empty(), std::memory_order_relaxed);
        });
    static auto gesture_subscription = display.connect_touch_gesture(output.name,
        [](const std::string &, const Display::TouchGestureInfo &event) {
            if (std::string_view(shell.scene.load()) == "startup") {
                return;
            }
            static bool edge_back_enabled = false;
            static bool bottom_enabled = false;
            const bool release = event.event_type == Display::TouchGestureEventType::Release;
            if (!shell.in_standby()) shell.last_touch_us.store(esp_timer_get_time());
            if (event.event_type == Display::TouchGestureEventType::Press) {
                // Unified left-edge Back Swipe across Settings, Quick Panel, Lua Apps, and Launcher Page 1.
                // On Launcher Page 2+, right swipe flips to the previous launcher page instead of exiting.
                const std::string_view scene = shell.scene.load();
                edge_back_enabled = scene != "watch" && scene != "power" && scene != "startup" &&
                                    (scene != "launcher" || shell.launcher_page.load() <= 1) &&
                                    (scene != "clock" || shell.standby_page.load() <= 0) &&
                                    (scene != "app" || ui::app_pager_page() <= 0);
                bottom_enabled = shell.effective_bottom.load() != BottomMode::Disabled;
            }
            if (!release) {
                return;
            }
            ++shell.touch_releases;
            if (shell.loading_app.load() != core::INVALID_APP_ID) {
                return;
            }
            const int dy = event.stop_y - event.start_y;
            const int dx = event.stop_x - event.start_x;
            const bool from_top = event.start_area & static_cast<uint8_t>(Display::TouchGestureArea::TopEdge);
            const bool from_bottom = event.start_area & static_cast<uint8_t>(Display::TouchGestureArea::BottomEdge);
            if (shell.in_standby()) {
                if (accepts_standby_wake(shell.power_mode.load(), false)) {
                    ui::suppress_taps_for(280);
                    post_control_input({Action::Wake});
                }
            } else if (std::abs(dy) > std::abs(dx) && ((from_top && dy >= 60) || (from_bottom && bottom_enabled && dy <= -60))) {
                ui::suppress_taps_for(260);
                const UiEvent edge{dy > 0 ? Action::EdgeDown : Action::EdgeUp};
                xQueueSend(shell.events, &edge, 0);
            } else if (edge_back_enabled && ui::is_edge_back_swipe(event.start_x, event.start_y, dx, dy)) {
                ui::suppress_taps_for(260);
                const UiEvent back{Action::Back};
                post_control_input(back);
            }
        });
    if (!touch_subscription.connected() || !gesture_subscription.connected()) {
        ESP_LOGW(TAG, "Gesture subscription unavailable");
        return false;
    }
    return true;
}
} // namespace watch::app

using namespace watch::app;

extern "C" void app_main()
{
    StartupGuard startup;
    // Preserve internal SRAM for DMA, FreeRTOS synchronization and Wi-Fi buffers.
    heap_caps_malloc_extmem_enable(0);
    setenv("TZ", "CST-8", 1);
    tzset();

    uint32_t flash_bytes = 0;
    ESP_ERROR_CHECK(esp_flash_get_size(nullptr, &flash_bytes));
    ESP_LOGI(TAG, "Flash %lu bytes, PSRAM %u bytes", static_cast<unsigned long>(flash_bytes),
             static_cast<unsigned>(esp_psram_get_size()));

    auto &services = service::ServiceManager::get_instance();
    auto scheduler = service::ServiceManager::make_default_task_scheduler_start_config();
    // USB handlers call the package installer while their transport stack is live.
    for (auto &worker : scheduler.worker_configs) {
        worker.stack_size = 48 * 1024;
    }
    static WatchCore system;
    const auto controls = std::make_shared<WatchSystemService>(system);
    if (!services.init() || !services.add_service(std::make_shared<ClockService>(system)) ||
            !services.add_service(controls) || !services.add_service(system.app_ui) ||
            !services.add_service(system.hardware) ||
            !services.add_service(system.files) ||
#if CONFIG_WATCH_FEATURE_XIAOZHI
            !services.add_service(system.xiaozhi) ||
#endif
#if CONFIG_WATCH_FEATURE_IPHONE
            !services.add_service(system.iphone) ||
#endif
#if CONFIG_WATCH_FEATURE_WEATHER
            !services.add_service(std::make_shared<watch::WatchWeatherService>(system)) ||
#endif
            !services.add_service(std::make_shared<DiagnosticsService>()) || !services.start(scheduler)) {
        ESP_LOGE(TAG, "Could not start services");
        return;
    }
    auto display = start_display(services);
    if (!display) {
        ESP_LOGE(TAG, "%s", display.error().c_str());
        return;
    }
    preferences.load(false);
    system.hardware->load_ai_settings();
    shell.language_code.store(preferences.language == watch::Language::Chinese ? "zh-CN" : "en");
    shell.effective_bottom.store(preferences.bottom_mode);
    apply_brightness(display->id, preferences.brightness);

    static auto display_trace = DisplayService::get_instance().connect_frame_presented(
        display->name, [](const std::string &, const DisplayService::FrameInfo &) {
            ++shell.display_transfers;
        });
    const auto boot_cover_frames = shell.display_transfers.load();
    auto *lv_display = gui::DisplaySource::get_instance().display();
    std::unique_ptr<lv_obj_t, decltype(&hide_boot_cover)> boot_cover(show_boot_cover(lv_display), hide_boot_cover);
    const auto boot_cover_shown_at = esp_timer_get_time();

    static auto battery = services.bind(Device::get_name().data());

    core::System::Config config;
    auto backend = std::make_unique<gui::Backend>();
    if (!backend->register_font_resource(esp_brookesia::gui::RuntimeFontResource{
            .id = "default",
            .kind = "native",
            .languages = {"en", "zh-CN"},
            .native_fonts = {
                {reinterpret_cast<uintptr_t>(ui_font(ui::FONT_BODY)), 20},
                {reinterpret_cast<uintptr_t>(ui_font(ui::FONT_TITLE)), 28},
                {reinterpret_cast<uintptr_t>(ui_font(ui::FONT_DISPLAY)), 48},
            },
        })) {
        ESP_LOGW(TAG, "Could not register shared fonts for SystemGui");
    }
    config.gui_backend = std::move(backend);
    config.environment.width_px = display->width;
    config.environment.height_px = display->height;
    config.start_service_manager = false;
    config.install_package_apps = false; // ETOS restores its app index before choosing the saved face.
    auto initialized = system.init(std::move(config));
    if (!initialized) {
        ESP_LOGE(TAG, "System init: %s", initialized.error().c_str());
        return;
    }
    auto started = system.start();
    if (!started) {
        ESP_LOGE(TAG, "System start: %s", started.error().c_str());
        return;
    }
    set_boot_progress(24);

    watch::fonts::init();
    set_boot_progress(36);
    watch::app_index::register_bundled(system);
    set_boot_progress(42);
    watch::app_index::register_installed(system, [](std::size_t completed, std::size_t total) {
        set_boot_progress(42 + static_cast<int>(44 * completed / total));
    });
    refresh_standby_catalog(system);
    set_boot_progress(86);
    shell.events = xQueueCreate(16, sizeof(UiEvent));
    if (!shell.events) {
        ESP_LOGE(TAG, "Could not create the watch event queue");
        return;
    }
    system.app_ui->set_dirty_notifier([] {
        if (shell.events && !shell.runtime_dirty_queued.exchange(true, std::memory_order_relaxed)) {
            const UiEvent dirty{Action::RuntimeDirty};
            if (xQueueSend(shell.events, &dirty, 0) != pdTRUE) {
                shell.runtime_dirty_queued.store(false, std::memory_order_relaxed);
            }
        }
    });
    setup_gestures(*display);
    if (esp_lv_adapter_lock(1000) != ESP_OK) {
        ESP_LOGE(TAG, "Could not initialize the watch face");
        return;
    }
    if (auto *refresh = lv_display_get_refr_timer(lv_display)) {
        lv_timer_set_period(refresh, 16);
    }
    ui::configure_touch(lv_display);
    initialize_shell(lv_display);
    esp_lv_adapter_unlock();
    set_boot_progress(94);
    shell.speaker_available = preferences.set_volume(preferences.volume);
    publish_system_levels();
    // The first battery read initializes the BSP power manager and arms PWR recovery.
    read_power();
    shell.power_buttons_ready.store(start_buttons());
    set_boot_progress(100);
    if (boot_cover) {
        constexpr int64_t minimum_cover_us = 450'000;
        const auto remaining_us = minimum_cover_us - (esp_timer_get_time() - boot_cover_shown_at);
        const int64_t settle_ms = std::max<int64_t>(260, (remaining_us + 999) / 1000);
        vTaskDelay(pdMS_TO_TICKS(settle_ms));
        ESP_LOGI(TAG, "ETOS boot cover served %lu display transfers",
                 static_cast<unsigned long>(shell.display_transfers.load() - boot_cover_frames));
        boot_cover.reset();
    }
    shell.last_touch_us.store(esp_timer_get_time());
    shell.scene.store("watch");
    preferences.start_saved_wifi();
    watch::app_slots::launch_ready.store(true);
    const auto volume = system.get_storage_layout().internal;
    startup.shell_ready(volume.available, shell.display_transfers.load() > boot_cover_frames);
    ESP_LOGI(TAG, "Ready: %ux%u, display buffers %u, internal storage %s (%s), RAM %u, PSRAM %u",
        static_cast<unsigned>(display->width), static_cast<unsigned>(display->height),
        lv_display_is_double_buffered(lv_display) ? 2u : 1u,
        volume.root_path.c_str(),
        volume.available ? "mounted" : "unavailable",
        static_cast<unsigned>(heap_caps_get_free_size(MALLOC_CAP_INTERNAL)),
        static_cast<unsigned>(heap_caps_get_free_size(MALLOC_CAP_SPIRAM)));
    refresh_shell(system, display->id, *controls);
}
