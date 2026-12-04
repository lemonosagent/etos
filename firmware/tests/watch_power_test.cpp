#include "watch_power.hpp"

using watch::PowerMode;
using watch::accepts_standby_wake;
using watch::standby_deadline;

int main()
{
    static_assert(watch::DEEP_SLEEP_DELAY_US == 1'800'000'000);
    static_assert(!accepts_standby_wake(PowerMode::On, true));
    static_assert(accepts_standby_wake(PowerMode::Dimmed, false));
    static_assert(accepts_standby_wake(PowerMode::Dimmed, true));
    static_assert(accepts_standby_wake(PowerMode::ScreenOff, false));
    static_assert(accepts_standby_wake(PowerMode::ScreenOff, true));
    static_assert(!accepts_standby_wake(PowerMode::ManualScreenOff, false));
    static_assert(accepts_standby_wake(PowerMode::ManualScreenOff, true));
    static_assert(!accepts_standby_wake(PowerMode::LightSleep, false));
    static_assert(!accepts_standby_wake(PowerMode::DeepSleep, false));
    static_assert(standby_deadline(1'800'000'000, 0) == 1'800'000'000);
    static_assert(standby_deadline(1'800'000'000, 60'000'000) == 60'000'000);
    static_assert(standby_deadline(1'800'000'000, 3'600'000'000) == 3'600'000'000);
}
