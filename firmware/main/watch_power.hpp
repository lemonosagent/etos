#pragma once

#include <cstdint>
#include <string_view>

namespace watch {

enum class PowerMode { On, Dimmed, ScreenOff, ManualScreenOff, LightSleep, DeepSleep };
enum class StandbyMode { Default, Dimmed, Background };

inline constexpr int64_t DEEP_SLEEP_DELAY_US = 30 * 60 * 1'000'000LL;

constexpr std::string_view power_mode_name(PowerMode mode)
{
    switch (mode) {
    case PowerMode::On: return "on";
    case PowerMode::Dimmed: return "dimmed";
    case PowerMode::ScreenOff:
    case PowerMode::ManualScreenOff: return "screen_off";
    case PowerMode::LightSleep: return "light_sleep";
    case PowerMode::DeepSleep: return "deep_sleep";
    }
    return {};
}

constexpr bool accepts_standby_wake(PowerMode mode, bool power_key)
{
    return mode != PowerMode::On && (power_key || mode == PowerMode::Dimmed || mode == PowerMode::ScreenOff);
}

constexpr int64_t standby_deadline(int64_t deep_at, int64_t timer_at)
{
    // A native timer must get a chance to notify before we drop RAM in deep sleep.
    return timer_at ? timer_at : deep_at;
}

} // namespace watch
