#include "shell_state.hpp"
#include "app_config.hpp"
#include "app_failure.hpp"
#include "worker_task.hpp"
#include "brookesia/lib_utils/function_guard.hpp"

#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_lv_adapter.h"
#include "esp_timer.h"
#include "src/misc/cache/instance/lv_image_cache.h"

namespace watch::app {
namespace {
constexpr auto internal = MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT;
constexpr auto external = MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT;
constexpr int64_t app_reclaim_window_us = 1'000'000;
}

void WatchCore::finish_app_loading(core::AppId app_id)
{
    if (!shell.loading_app.compare_exchange_strong(app_id, core::INVALID_APP_ID)) return;
    if (esp_lv_adapter_lock(30) != ESP_OK) return;
    // Retire the overlay even if the shell is deferring a redraw during touch input.
    if (shell.loading_app.load() == core::INVALID_APP_ID) {
        lv_obj_add_flag(shell.app_loading_page, LV_OBJ_FLAG_HIDDEN);
        if (shell.app_loading_icon) {
            lv_obj_clean(shell.app_loading_icon);
        }
    }
    esp_lv_adapter_unlock();
}

std::expected<void, std::string> WatchCore::prepare_app_loading(core::AppId app_id)
{
    if (shell.in_standby() || shell.loading_app.load() == app_id) return {};
    core::AppManifest manifest{};
    std::string display_name;
    try {
        const auto app = get_app(app_id);
        if (!app || app->manifest.kind != core::AppKind::Runtime ||
                !app_config::requests_high_launch_memory(app->manifest.id)) {
            return {};
        }
        manifest = app->manifest;
        display_name = core::resolve_app_display_name(manifest, shell.language_code.load());
    } catch (const std::bad_alloc &) {
        return std::unexpected(app_memory_error);
    }
    if (esp_lv_adapter_lock(1000) != ESP_OK) return std::unexpected("Display busy");
    const esp_brookesia::lib_utils::FunctionGuard unlock([] { esp_lv_adapter_unlock(); });

    auto loading_app = core::INVALID_APP_ID;
    if (!shell.loading_app.compare_exchange_strong(loading_app, app_id)) {
        if (loading_app == app_id) return {};
        return std::unexpected("Display busy");
    }
    shell.scene.store("app_loading");
    (void)watch::try_app_task([&] {
        populate_app_loading_icon(shell.app_loading_icon, manifest);
        return true;
    });
    if (shell.app_loading_title) {
        lv_label_set_text(shell.app_loading_title, display_name.c_str());
    }
    lv_obj_remove_flag(shell.app_loading_page, LV_OBJ_FLAG_HIDDEN);
    lv_obj_move_foreground(shell.app_loading_page);
    const auto transfers = shell.display_transfers.load();
    lv_refr_now(lv_obj_get_display(shell.app_loading_page));
    const auto loading_transfers = shell.display_transfers.load() - transfers;
    if (loading_transfers == 0) {
        finish_app_loading(app_id);
        return std::unexpected("Loading screen was not displayed");
    }

    const auto free_before = heap_caps_get_free_size(external);
    ui::set_scroll_cache_active(false);
    const auto free_after = heap_caps_get_free_size(external);
    ESP_LOGI(TAG, "High-memory app %lu: loading page transfers %lu, free PSRAM %u -> %u",
             static_cast<unsigned long>(app_id), static_cast<unsigned long>(loading_transfers),
             static_cast<unsigned>(free_before), static_cast<unsigned>(free_after));
    return {};
}

bool WatchCore::app_launch_ready()
{
    reap_worker_tasks();
    if (get_active_app() || esp_lv_adapter_lock(30) != ESP_OK) return false;
    const esp_brookesia::lib_utils::FunctionGuard unlock([] { esp_lv_adapter_unlock(); });
    if (get_active_app()) return false;

    const auto before = heap_caps_get_free_size(external);
    ui::set_scroll_cache_active(false);
    const bool page_released = app_ui->release_for_app_start();
    const bool standby_released = release_standby_photo_memory();
    lv_image_cache_drop(nullptr);
    const auto after = heap_caps_get_free_size(external);

    if (after > before && after - before >= 32 * 1024) {
        ESP_LOGI(TAG, "Reclaimed %u bytes of PSRAM before app start", static_cast<unsigned>(after - before));
    }
    return page_released && standby_released &&
           heap_caps_get_free_size(internal) >= 24 * 1024 &&
           heap_caps_get_largest_free_block(internal) >= 8 * 1024 &&
           after >= app_psram_headroom &&
           heap_caps_get_largest_free_block(external) >= 128 * 1024;
}

std::expected<void, std::string> WatchCore::on_prepare_app_start(core::AppId app_id)
{
    preparing_app_start_.store(true);
    bool prepared_ok = false;
    const esp_brookesia::lib_utils::FunctionGuard reset_preparing([this, &prepared_ok] {
        if (!prepared_ok) preparing_app_start_.store(false);
    });
    auto prepared = System::on_prepare_app_start(app_id);
    if (!prepared) return prepared;
    const auto active = get_active_app();
    if (active && active->app_id != app_id) {
        auto stopped = stop_app(active->app_id);
        if (!stopped) return stopped;
    }
    if (auto loading = prepare_app_loading(app_id); !loading) return loading;
    // A separate StopApp/StartApp pair can also arrive while the previous
    // decoder is unwinding. The launcher normally checks readiness first.
    const auto deadline = esp_timer_get_time() + app_reclaim_window_us;
    do {
        if (app_launch_ready()) {
            vTaskDelay(1);
            prepared_ok = true;
            return {};
        }
        if (esp_timer_get_time() >= deadline) break;
        vTaskDelay(pdMS_TO_TICKS(25));
    } while (true);
    return std::unexpected(wait_for_app_memory);
}

std::expected<void, std::string> WatchCore::on_app_started(const core::AppInfo &app)
{
    const esp_brookesia::lib_utils::FunctionGuard ready([this, &app] {
        finish_app_loading(app.app_id);
        preparing_app_start_.store(false);
    });
    return System::on_app_started(app);
}

void WatchCore::on_app_start_failed(const core::AppInfo &app, std::string_view reason)
{
    preparing_app_start_.store(false);
    if (reason != wait_for_app_memory) {
        finish_app_loading(app.app_id);
        release_app_resources(app);
    }
}
} // namespace watch::app
