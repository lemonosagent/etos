#pragma once

#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef enum {
    WATCH_BATTERY_PHASE_DISCHARGING = 0,
    WATCH_BATTERY_PHASE_CHARGING_CC,
    WATCH_BATTERY_PHASE_CHARGING_CV,
    WATCH_BATTERY_PHASE_FULL,
    WATCH_BATTERY_PHASE_IDLE,
} watch_battery_charge_phase_t;

typedef struct {
    uint32_t now_ms;
    bool present;
    bool external_power;
    watch_battery_charge_phase_t phase;
    uint32_t voltage_mv;
    int raw_gauge_pct;          // 0..100, or < 0 if unavailable
    uint32_t target_voltage_mv; // Configured CV target (e.g. 4100 or 4200); 0 defaults to 4100
} watch_battery_sample_t;

typedef struct {
    bool initialized;
    bool has_estimate;
    uint32_t last_ms;
    int32_t filtered_mv;        // EMA-filtered compensated OCV in mV
    int32_t soc_centi;          // Smoothed SOC in 0.01% units (0..10000)
    uint32_t cv_near_full_ms;   // Cumulative time spent near CV target voltage in CV phase
    watch_battery_charge_phase_t last_phase;
} watch_battery_soc_t;

void watch_battery_soc_reset(watch_battery_soc_t *estimator);

// Pure OCV (mV) to SOC (0..10000 centi-percent) lookup for the given CV target voltage.
int32_t watch_battery_soc_ocv_to_centi(int32_t ocv_mv, uint32_t target_voltage_mv);

// Update the estimator with a new sample. Returns true and writes 0..100 to *percentage_out
// when a valid percentage estimate is available.
bool watch_battery_soc_update(watch_battery_soc_t *estimator,
                              const watch_battery_sample_t *sample,
                              uint8_t *percentage_out);

#ifdef __cplusplus
}
#endif
