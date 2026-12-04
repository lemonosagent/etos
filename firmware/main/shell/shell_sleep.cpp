#include "shell_state.hpp"

#include "driver/gpio.h"
#include "driver/rtc_io.h"
#include "driver/usb_serial_jtag.h"
#include "esp_board_manager.h"
#include "esp_board_manager_includes.h"
#include "esp_lcd_co5300.h"
#include "esp_log.h"
#include "esp_lv_adapter.h"
#include "esp_sleep.h"
#include "esp_timer.h"
#include "watch_ble.h"

namespace watch::app {

bool apply_dim_brightness()
{
    void *device = nullptr;
    if (esp_board_manager_get_device_handle(ESP_BOARD_DEVICE_NAME_DISPLAY_LCD, &device) != ESP_OK || !device ||
            esp_lv_adapter_pause(1000) != ESP_OK) {
        return false;
    }
    auto *lcd = static_cast<dev_display_lcd_handles_t *>(device);
    const auto result = esp_lcd_panel_co5300_set_brightness(lcd->panel_handle, 1);
    esp_lv_adapter_resume();
    return result == ESP_OK;
}

SleepWake sleep_until(int64_t deep_at, int64_t timer_at, bool &wifi_suspended_for_sleep)
{
    constexpr uint64_t power_pin = 1ULL << POWER_BUTTON_PIN;
    constexpr gpio_num_t touch_irq = GPIO_NUM_11; // Active-low CST9217 interrupt on the 1.75C board.
    const auto screen_mode = shell.power_mode.load();
    const auto bluetooth = watch_ble_role();
    if (!shell.power_buttons_ready.load() || usb_serial_jtag_is_connected() || preferences.app_hotspot_active() ||
            bluetooth == WATCH_BLE_SETTINGS || bluetooth == WATCH_BLE_APP) {
        return SleepWake::Retry;
    }
    if (gpio_get_level(POWER_BUTTON_PIN)) {
        return SleepWake::PowerKey;
    }
    if (esp_lv_adapter_pause(200) != ESP_OK) {
        return SleepWake::Retry;
    }
    preferences.release_app_wifi();
    const bool stop_wifi_now = preferences.wifi_enabled.load();
    const bool wifi_stopped = !stop_wifi_now || preferences.enable_wifi(false, false);
    if (stop_wifi_now && wifi_stopped) {
        wifi_suspended_for_sleep = true;
    }
    auto result = SleepWake::Retry;
    if (wifi_stopped && !usb_serial_jtag_is_connected() &&
            esp_sleep_enable_ext1_wakeup_io(power_pin, ESP_EXT1_WAKEUP_ANY_HIGH) == ESP_OK) {
        // Quiesce the CST9217 GPIO interrupt so TouchInterruptBridge does not race with RTC GPIO / light sleep.
        gpio_intr_disable(touch_irq);
        bool touch_wake = accepts_standby_wake(screen_mode, false) &&
                          esp_sleep_enable_ext0_wakeup(touch_irq, 0) == ESP_OK;
        const auto disable_touch_wake = [&] {
            if (touch_wake) {
                esp_sleep_disable_wakeup_source(ESP_SLEEP_WAKEUP_EXT0);
                rtc_gpio_deinit(touch_irq);
                touch_wake = false;
            }
            gpio_intr_enable(touch_irq);
        };
        while (true) {
            const auto now = esp_timer_get_time();
            if (gpio_get_level(POWER_BUTTON_PIN)) {
                result = SleepWake::PowerKey;
                break;
            }
            if (!timer_at && now >= deep_at) {
                disable_touch_wake();
                shell.power_mode.store(PowerMode::DeepSleep);
                ESP_LOGI(TAG, "Entering deep sleep");
                // A key press just before entry can reject sleep and must still wake the screen.
                const auto error = esp_deep_sleep_try_to_start();
                ESP_LOGW(TAG, "Deep sleep rejected: %s", esp_err_to_name(error));
                result = error == ESP_ERR_SLEEP_REJECT ? SleepWake::PowerKey : SleepWake::Retry;
                break;
            }
            if (touch_wake && !gpio_get_level(touch_irq)) {
                result = SleepWake::Touch;
                break;
            }
            const auto until = standby_deadline(deep_at, timer_at) - now;
            if (until <= 0) {
                result = SleepWake::Deadline;
                break;
            }
            if (esp_sleep_enable_timer_wakeup(until) != ESP_OK) {
                break;
            }
            shell.power_mode.store(PowerMode::LightSleep);
            const auto error = esp_light_sleep_start();
            const auto causes = esp_sleep_get_wakeup_causes();
            esp_sleep_disable_wakeup_source(ESP_SLEEP_WAKEUP_TIMER);
            rtc_gpio_deinit(POWER_BUTTON_PIN);
            if (touch_wake) rtc_gpio_deinit(touch_irq);
            if (error == ESP_OK) {
                ++shell.light_sleep_count;
            }
            if ((error == ESP_OK && (causes & BIT(ESP_SLEEP_WAKEUP_EXT1))) ||
                    (error == ESP_ERR_SLEEP_REJECT && gpio_get_level(POWER_BUTTON_PIN))) {
                result = SleepWake::PowerKey;
                break;
            }
            if (touch_wake && ((error == ESP_OK && (causes & BIT(ESP_SLEEP_WAKEUP_EXT0))) ||
                    (error == ESP_ERR_SLEEP_REJECT && !gpio_get_level(touch_irq)))) {
                result = SleepWake::Touch;
                break;
            }
            if (error == ESP_ERR_SLEEP_TOO_SHORT_SLEEP_DURATION) {
                result = SleepWake::Deadline;
                break;
            }
            if (error != ESP_OK || !(causes & BIT(ESP_SLEEP_WAKEUP_TIMER))) {
                ESP_LOGW(TAG, "Light sleep interrupted: %s", esp_err_to_name(error));
                break;
            }
        }
        disable_touch_wake();
        esp_sleep_disable_ext1_wakeup_io(power_pin);
        rtc_gpio_deinit(POWER_BUTTON_PIN);
    }
    shell.power_mode.store(screen_mode);
    esp_lv_adapter_resume();
    return result;
}

} // namespace watch::app
