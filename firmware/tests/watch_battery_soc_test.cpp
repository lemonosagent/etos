#include "battery_soc.h"

#include <cassert>
#include <cstdint>

static uint8_t feed(watch_battery_soc_t &est,
                    uint32_t now_ms,
                    watch_battery_charge_phase_t phase,
                    uint32_t voltage_mv,
                    int raw_gauge = 95,
                    uint32_t target_mv = 4100)
{
    const watch_battery_sample_t sample = {
        .now_ms = now_ms,
        .present = true,
        .external_power = phase != WATCH_BATTERY_PHASE_DISCHARGING,
        .phase = phase,
        .voltage_mv = voltage_mv,
        .raw_gauge_pct = raw_gauge,
        .target_voltage_mv = target_mv,
    };
    uint8_t pct = 255;
    const bool ok = watch_battery_soc_update(&est, &sample, &pct);
    assert(ok);
    assert(pct <= 100);
    return pct;
}

int main()
{
    // 1. OCV lookup table monotonicity & key anchor points (4.1V profile)
    assert(watch_battery_soc_ocv_to_centi(3300, 4100) == 0);
    assert(watch_battery_soc_ocv_to_centi(3400, 4100) == 0);
    assert(watch_battery_soc_ocv_to_centi(3755, 4100) == 5000);
    assert(watch_battery_soc_ocv_to_centi(4050, 4100) == 10000);
    assert(watch_battery_soc_ocv_to_centi(4100, 4100) == 10000);
    int32_t prev_soc = -1;
    for (int32_t mv = 3350; mv <= 4250; mv += 5) {
        const int32_t s41 = watch_battery_soc_ocv_to_centi(mv, 4100);
        assert(s41 >= prev_soc);
        prev_soc = s41;
    }
    // 4.2V profile anchors
    assert(watch_battery_soc_ocv_to_centi(4050, 4200) < 9000);
    assert(watch_battery_soc_ocv_to_centi(4150, 4200) == 10000);

    // 2. Full charge at 4.1V reaches 100% even if AXP2101 raw gauge is stuck at 95%
    {
        watch_battery_soc_t est{};
        uint32_t t = 0;
        // Start in CC charging near top: compensated OCV = 4095 - 55 = 4040 mV (~98-99%), capped at 99%
        uint8_t pct = feed(est, t, WATCH_BATTERY_PHASE_CHARGING_CC, 4095, 94);
        assert(pct <= 99);
        // Enter CV phase at 4100 mV
        for (int i = 0; i < 60; ++i) {
            t += 1000;
            pct = feed(est, t, WATCH_BATTERY_PHASE_CHARGING_CV, 4100, 95);
            assert(pct <= 99);
        }
        assert(pct == 99);
        // Hardware reports FULL (charge termination) while raw gauge still says 95%
        for (int i = 0; i < 10; ++i) {
            t += 1000;
            pct = feed(est, t, WATCH_BATTERY_PHASE_FULL, 4085, 95);
        }
        assert(pct == 100);
        // Cold boot directly in FULL state reports 100% immediately
        watch_battery_soc_t boot_full{};
        assert(feed(boot_full, 0, WATCH_BATTERY_PHASE_FULL, 4070, 95) == 100);
    }

    // 3. Aged-cell CV fallback: sustained CV at 4090 mV for > 5 minutes reaches 100%
    {
        watch_battery_soc_t est{};
        uint32_t t = 0;
        uint8_t pct = feed(est, t, WATCH_BATTERY_PHASE_CHARGING_CV, 4090, 95);
        assert(pct == 99);
        for (int i = 0; i < 330; ++i) {
            t += 1000;
            pct = feed(est, t, WATCH_BATTERY_PHASE_CHARGING_CV, 4090, 95);
        }
        assert(pct == 100);
    }

    // 4. Unplugging after full charge: voltage relaxes to 4025 mV -> does NOT snap to 95%
    {
        watch_battery_soc_t est{};
        uint32_t t = 0;
        assert(feed(est, t, WATCH_BATTERY_PHASE_FULL, 4080, 95) == 100);
        // Unplug: aged cell drops to 4025 mV under load (compensated 4045 mV ~99%)
        t += 1000;
        uint8_t after_unplug = feed(est, t, WATCH_BATTERY_PHASE_DISCHARGING, 4025, 94);
        assert(after_unplug >= 99);
        // Even if it drops to 3980 mV right after unplugging, rate limiter prevents sudden jump
        t += 1000;
        after_unplug = feed(est, t, WATCH_BATTERY_PHASE_DISCHARGING, 3980, 92);
        assert(after_unplug >= 99);
    }

    // 5. Plugging USB in mid-discharge does NOT cause an instant percentage jump
    {
        watch_battery_soc_t est{};
        uint32_t t = 0;
        // Discharging at 3735 mV (+20 mV comp = 3755 mV -> 50%)
        uint8_t before = feed(est, t, WATCH_BATTERY_PHASE_DISCHARGING, 3735, 50);
        assert(before == 50);
        // Plug in USB: CC current raises VBAT by +75 mV to 3810 mV
        t += 1000;
        uint8_t right_after = feed(est, t, WATCH_BATTERY_PHASE_CHARGING_CC, 3810, 55);
        assert(right_after == 50);
    }

    // 6. Discharging monotonicity: voltage rebound when load drops does NOT increase percentage
    {
        watch_battery_soc_t est{};
        uint32_t t = 0;
        uint8_t pct = feed(est, t, WATCH_BATTERY_PHASE_DISCHARGING, 3755, 50);
        for (int i = 0; i < 60; ++i) {
            t += 1000;
            uint8_t next = feed(est, t, WATCH_BATTERY_PHASE_DISCHARGING, 3680, 40);
            assert(next <= pct);
            pct = next;
        }
        const uint8_t low_pct = pct;
        // Load removed, voltage rebounds to 3780 mV
        for (int i = 0; i < 60; ++i) {
            t += 1000;
            uint8_t next = feed(est, t, WATCH_BATTERY_PHASE_DISCHARGING, 3780, 52);
            assert(next == low_pct);
        }
    }

    // 7. Long sleep wakeup (30 minutes elapsed): catches up proportionally to dt
    {
        watch_battery_soc_t est{};
        uint8_t start = feed(est, 0, WATCH_BATTERY_PHASE_DISCHARGING, 3900, 80);
        assert(start >= 80);
        // Wake up 30 minutes later at 3705 mV (+20 comp = 3725 mV -> 40%)
        uint8_t woke = feed(est, 30 * 60 * 1000, WATCH_BATTERY_PHASE_DISCHARGING, 3705, 40);
        assert(woke <= 45);
    }

    // 8. Critical low battery converges down quickly
    {
        watch_battery_soc_t est{};
        uint32_t t = 0;
        uint8_t pct = feed(est, t, WATCH_BATTERY_PHASE_DISCHARGING, 3640, 20);
        for (int i = 0; i < 60; ++i) {
            t += 1000;
            pct = feed(est, t, WATCH_BATTERY_PHASE_DISCHARGING, 3450, 5);
        }
        assert(pct <= 10);
    }

    // 9. Missing battery resets state; invalid voltage falls back to raw gauge
    {
        watch_battery_soc_t est{};
        uint8_t pct = 0;
        const watch_battery_sample_t no_batt = {
            .now_ms = 0,
            .present = false,
            .external_power = true,
            .phase = WATCH_BATTERY_PHASE_IDLE,
            .voltage_mv = 0,
            .raw_gauge_pct = 50,
            .target_voltage_mv = 4100,
        };
        assert(!watch_battery_soc_update(&est, &no_batt, &pct));

        const watch_battery_sample_t bad_vbat = {
            .now_ms = 1000,
            .present = true,
            .external_power = false,
            .phase = WATCH_BATTERY_PHASE_DISCHARGING,
            .voltage_mv = 0,
            .raw_gauge_pct = 73,
            .target_voltage_mv = 4100,
        };
        assert(watch_battery_soc_update(&est, &bad_vbat, &pct));
        assert(pct == 73);
    }

    // 10. Long screen-off gap before first CV sample must not immediately allow 100%.
    {
        watch_battery_soc_t est{};
        uint8_t pct = feed(est, 0, WATCH_BATTERY_PHASE_CHARGING_CC, 4050, 90);
        assert(pct <= 99);
        // 10 minutes elapsed with screen off; first CV sample near target voltage must stay <= 99%.
        pct = feed(est, 10 * 60 * 1000, WATCH_BATTERY_PHASE_CHARGING_CV, 4095, 100);
        assert(pct <= 99);
    }

    return 0;
}
