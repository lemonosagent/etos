#include "watch_buttons.hpp"

#include <cassert>
#include <initializer_list>
#include <vector>

using watch::ButtonEvent;

struct Buttons {
    watch::ButtonGestures gestures;
    std::vector<ButtonEvent> events;

    void sample(uint32_t at, bool power, bool boot)
    {
        gestures.sample(at, power, boot, [&](ButtonEvent event) { events.push_back(event); });
    }

    void edge(uint32_t at, bool power, bool boot)
    {
        sample(at, power, boot);
        sample(at + 24, power, boot);
    }

    void expect(std::initializer_list<ButtonEvent> expected) const
    {
        assert(events == std::vector<ButtonEvent>(expected));
    }
};

int main()
{
    Buttons single;
    single.edge(0, false, false);
    single.sample(100, true, false);
    single.edge(110, false, false);
    single.sample(400, false, false);
    single.expect({});
    single.edge(600, true, false);
    single.edge(660, false, false);
    single.sample(939, false, false);
    single.expect({});
    single.sample(940, false, false);
    single.expect({ButtonEvent::PowerSingle});
    single.edge(1000, false, true);
    single.edge(1060, false, false);
    single.sample(1340, false, false);
    single.expect({ButtonEvent::PowerSingle, ButtonEvent::BootSingle});

    Buttons press;
    press.edge(0, false, false);
    press.edge(100, false, true);
    press.edge(180, false, false);
    press.edge(459, false, true);
    press.edge(520, false, false);
    press.expect({ButtonEvent::BootDouble});
    press.edge(600, true, false);
    press.sample(1400, true, false);
    press.expect({ButtonEvent::BootDouble});
    press.edge(1500, false, false);
    press.expect({ButtonEvent::BootDouble, ButtonEvent::PowerHold});
    press.edge(2000, true, false);
    press.edge(2080, false, false);
    press.edge(2100, true, false);
    press.edge(2180, false, false);
    press.edge(2300, false, true);
    press.edge(3000, false, false);
    press.expect({ButtonEvent::BootDouble, ButtonEvent::PowerHold, ButtonEvent::PowerDouble, ButtonEvent::BootHold});

    Buttons chord;
    chord.edge(0, false, false);
    chord.edge(100, true, false);
    chord.edge(2000, true, true);
    chord.sample(6999, true, true);
    chord.expect({});
    chord.sample(7000, true, true);
    chord.sample(9000, true, true);
    chord.sample(16999, true, true);
    chord.expect({ButtonEvent::PowerMenu});
    chord.sample(17000, true, true);
    chord.sample(18000, true, true);
    chord.edge(18100, false, true);
    chord.edge(19000, false, false);
    chord.sample(19500, false, false);
    chord.expect({ButtonEvent::PowerMenu});

    Buttons interrupted;
    interrupted.edge(0, false, false);
    interrupted.edge(100, true, false);
    interrupted.edge(200, false, false);
    interrupted.edge(300, true, true);
    interrupted.edge(400, false, true);
    interrupted.edge(600, true, true);
    interrupted.sample(5324, true, true);
    interrupted.expect({});
    interrupted.sample(5600, true, true);
    interrupted.edge(15000, false, true);
    interrupted.sample(20000, false, true);
    interrupted.edge(20100, false, false);
    interrupted.expect({ButtonEvent::PowerMenu});

    Buttons bounce;
    bounce.edge(0, false, false);
    bounce.edge(100, true, true);
    bounce.sample(5050, false, true);
    bounce.sample(5060, true, true);
    bounce.sample(5099, true, true);
    bounce.expect({});
    bounce.sample(5100, true, true);
    bounce.expect({ButtonEvent::PowerMenu});

    Buttons boot_held;
    boot_held.sample(0, true, true);
    boot_held.sample(17000, true, true);
    boot_held.edge(18000, false, false);
    boot_held.sample(20000, false, false);
    boot_held.expect({});

    Buttons wrap;
    wrap.edge(0, false, false);
    wrap.edge(UINT32_MAX - 50, true, false);
    wrap.edge(90, false, false);
    wrap.sample(370, false, false);
    wrap.expect({ButtonEvent::PowerSingle});

    // Wake reset at non-zero uptime must still wait full DEBOUNCE_MS at rest before arming.
    Buttons wake_bounce;
    wake_bounce.sample(50000, false, false);
    wake_bounce.sample(50010, true, false);
    wake_bounce.sample(50020, false, false);
    wake_bounce.sample(50500, false, false);
    wake_bounce.expect({});
}
