#include "battery_soc.h"

#include <stddef.h>

typedef struct {
    int32_t mv;
    int32_t soc_centi; // 0..10000 (0.01% units)
} ocv_point_t;

// 4.1V CV-limited LiPo/Li-ion OCV table.
// 100% is anchored at 4050 mV (50 mV below the 4.10V CV ceiling) so aged cells
// with larger post-charge voltage relaxation still reliably reach and hold 100%.
static const ocv_point_t k_ocv_table_4100[] = {
    {3400, 0},
    {3530, 500},
    {3600, 1000},
    {3660, 2000},
    {3695, 3000},
    {3725, 4000},
    {3755, 5000},
    {3795, 6000},
    {3845, 7000},
    {3905, 8000},
    {3970, 9000},
    {4010, 9500},
    {4050, 10000},
};

// Standard 4.2V CV LiPo/Li-ion OCV table (used if CV target is >= 4180 mV).
static const ocv_point_t k_ocv_table_4200[] = {
    {3400, 0},
    {3530, 500},
    {3610, 1000},
    {3680, 2000},
    {3720, 3000},
    {3760, 4000},
    {3800, 5000},
    {3850, 6000},
    {3910, 7000},
    {3980, 8000},
    {4060, 9000},
    {4110, 9500},
    {4150, 10000},
};

enum {
    SOC_MIN_CENTI = 0,
    SOC_MAX_CENTI = 10000,
    SOC_CHARGING_CAP_CENTI = 9900,
    VALID_VBAT_MIN_MV = 2500,
    VALID_VBAT_MAX_MV = 4600,
    DEFAULT_TARGET_MV = 4100,
    HIGH_CV_THRESHOLD_MV = 4180,
    // IR drop compensation estimates for a typical 300-500 mAh watch LiPo (~200-250 mOhm).
    IR_COMP_CHARGING_CC_MV = -55,
    IR_COMP_CHARGING_CV_MV = -25,
    IR_COMP_DISCHARGING_MV = 20,
    // Voltage EMA time constant (ms).
    VOLTAGE_TAU_MS = 8000,
    // Maximum SOC slew rates (ms per 1% = 100 centi-percent).
    FULL_RAMP_MS_PER_PCT = 3000,
    CHARGE_RATE_MS_PER_PCT = 15000,
    DISCHARGE_RATE_MS_PER_PCT = 20000,
    CRITICAL_DISCHARGE_RATE_MS_PER_PCT = 5000,
    IDLE_DRIFT_RATE_MS_PER_PCT = 30000,
    IDLE_DEADBAND_CENTI = 300,
    CRITICAL_VBAT_MV = 3500,
    // If CV stays within 25 mV of CV target for 5 minutes, allow converging to 100%
    // even if an aged cell's leakage current delays hardware ITERM termination.
    CV_NEAR_FULL_MARGIN_MV = 25,
    CV_NEAR_FULL_ALLOW_MS = 300000,
};

static int32_t interpolate_table(const ocv_point_t *table, size_t count, int32_t mv)
{
    if (mv <= table[0].mv) {
        return table[0].soc_centi;
    }
    if (mv >= table[count - 1].mv) {
        return table[count - 1].soc_centi;
    }
    for (size_t i = 1; i < count; ++i) {
        if (mv <= table[i].mv) {
            const int32_t v0 = table[i - 1].mv;
            const int32_t v1 = table[i].mv;
            const int32_t s0 = table[i - 1].soc_centi;
            const int32_t s1 = table[i].soc_centi;
            const int32_t dv = v1 - v0;
            if (dv <= 0) {
                return s1;
            }
            return s0 + ((mv - v0) * (s1 - s0) + dv / 2) / dv;
        }
    }
    return table[count - 1].soc_centi;
}

int32_t watch_battery_soc_ocv_to_centi(int32_t ocv_mv, uint32_t target_voltage_mv)
{
    if (target_voltage_mv >= HIGH_CV_THRESHOLD_MV) {
        return interpolate_table(k_ocv_table_4200,
                                 sizeof(k_ocv_table_4200) / sizeof(k_ocv_table_4200[0]),
                                 ocv_mv);
    }
    return interpolate_table(k_ocv_table_4100,
                             sizeof(k_ocv_table_4100) / sizeof(k_ocv_table_4100[0]),
                             ocv_mv);
}

void watch_battery_soc_reset(watch_battery_soc_t *estimator)
{
    if (!estimator) {
        return;
    }
    *estimator = (watch_battery_soc_t){0};
}

static int32_t compensate_voltage_mv(int32_t raw_mv, watch_battery_charge_phase_t phase)
{
    switch (phase) {
    case WATCH_BATTERY_PHASE_CHARGING_CC:
        return raw_mv + IR_COMP_CHARGING_CC_MV;
    case WATCH_BATTERY_PHASE_CHARGING_CV:
        return raw_mv + IR_COMP_CHARGING_CV_MV;
    case WATCH_BATTERY_PHASE_DISCHARGING:
        return raw_mv + IR_COMP_DISCHARGING_MV;
    case WATCH_BATTERY_PHASE_FULL:
    case WATCH_BATTERY_PHASE_IDLE:
    default:
        return raw_mv;
    }
}

static bool is_charging_family(watch_battery_charge_phase_t phase)
{
    return phase == WATCH_BATTERY_PHASE_CHARGING_CC ||
           phase == WATCH_BATTERY_PHASE_CHARGING_CV ||
           phase == WATCH_BATTERY_PHASE_FULL;
}

static int32_t max_step_centi(uint32_t dt_ms, uint32_t ms_per_pct)
{
    if (dt_ms == 0 || ms_per_pct == 0) {
        return 0;
    }
    const uint64_t step = ((uint64_t)dt_ms * 100ULL) / (uint64_t)ms_per_pct;
    if (step == 0) {
        return 1;
    }
    return step > SOC_MAX_CENTI ? SOC_MAX_CENTI : (int32_t)step;
}

static uint8_t round_centi_to_pct(int32_t soc_centi)
{
    if (soc_centi <= SOC_MIN_CENTI) {
        return 0;
    }
    if (soc_centi >= SOC_MAX_CENTI) {
        return 100;
    }
    return (uint8_t)((soc_centi + 50) / 100);
}

bool watch_battery_soc_update(watch_battery_soc_t *estimator,
                              const watch_battery_sample_t *sample,
                              uint8_t *percentage_out)
{
    if (!estimator || !sample || !percentage_out) {
        return false;
    }
    if (!sample->present) {
        watch_battery_soc_reset(estimator);
        return false;
    }

    const bool voltage_valid =
        sample->voltage_mv >= VALID_VBAT_MIN_MV && sample->voltage_mv <= VALID_VBAT_MAX_MV;
    if (!voltage_valid) {
        if (estimator->has_estimate) {
            *percentage_out = round_centi_to_pct(estimator->soc_centi);
            return true;
        }
        if (sample->raw_gauge_pct >= 0 && sample->raw_gauge_pct <= 100) {
            *percentage_out = (uint8_t)sample->raw_gauge_pct;
            return true;
        }
        return false;
    }

    const uint32_t target_mv = sample->target_voltage_mv > 0 ? sample->target_voltage_mv : DEFAULT_TARGET_MV;
    const int32_t comp_mv = compensate_voltage_mv((int32_t)sample->voltage_mv, sample->phase);

    if (!estimator->initialized) {
        estimator->initialized = true;
        estimator->has_estimate = true;
        estimator->last_ms = sample->now_ms;
        estimator->filtered_mv = comp_mv;
        estimator->last_phase = sample->phase;
        estimator->cv_near_full_ms = 0;

        if (sample->phase == WATCH_BATTERY_PHASE_FULL) {
            estimator->soc_centi = SOC_MAX_CENTI;
        } else {
            int32_t init_soc = watch_battery_soc_ocv_to_centi(comp_mv, target_mv);
            if ((sample->phase == WATCH_BATTERY_PHASE_CHARGING_CC ||
                 sample->phase == WATCH_BATTERY_PHASE_CHARGING_CV) &&
                init_soc > SOC_CHARGING_CAP_CENTI) {
                init_soc = SOC_CHARGING_CAP_CENTI;
            }
            estimator->soc_centi = init_soc;
        }
        *percentage_out = round_centi_to_pct(estimator->soc_centi);
        return true;
    }

    const uint32_t dt_ms = sample->now_ms >= estimator->last_ms ? (sample->now_ms - estimator->last_ms) : 0;
    estimator->last_ms = sample->now_ms;

    // On charge <-> discharge transition, snap the voltage filter to the new compensated
    // OCV so the old bias does not linger, while keeping soc_centi anchored to prevent jumps.
    if (is_charging_family(estimator->last_phase) != is_charging_family(sample->phase)) {
        estimator->filtered_mv = comp_mv;
        estimator->cv_near_full_ms = 0;
    } else if (dt_ms > 0) {
        // Exponential-like EMA: alpha = dt / (dt + tau).
        const int64_t delta_mv = (int64_t)comp_mv - (int64_t)estimator->filtered_mv;
        const int64_t denom = (int64_t)dt_ms + VOLTAGE_TAU_MS;
        int64_t step_mv = (delta_mv * (int64_t)dt_ms) / denom;
        if (step_mv == 0 && delta_mv != 0 && dt_ms >= 500) {
            step_mv = delta_mv > 0 ? 1 : -1;
        }
        estimator->filtered_mv += (int32_t)step_mv;
    }

    // Track sustained CV near target voltage for aged-cell fallback to 100%.
    // Cap per-sample CV accumulation so a screen-off gap cannot instantly satisfy the 5-min hold.
    if (sample->phase == WATCH_BATTERY_PHASE_CHARGING_CV &&
        (int32_t)sample->voltage_mv >= (int32_t)target_mv - CV_NEAR_FULL_MARGIN_MV) {
        if (estimator->cv_near_full_ms < CV_NEAR_FULL_ALLOW_MS) {
            const uint32_t cv_dt = dt_ms > 5000 ? 5000 : dt_ms;
            const uint32_t remaining = CV_NEAR_FULL_ALLOW_MS - estimator->cv_near_full_ms;
            estimator->cv_near_full_ms += cv_dt < remaining ? cv_dt : remaining;
        }
    } else if (sample->phase != WATCH_BATTERY_PHASE_FULL) {
        estimator->cv_near_full_ms = 0;
    }

    int32_t target_soc = watch_battery_soc_ocv_to_centi(estimator->filtered_mv, target_mv);

    switch (sample->phase) {
    case WATCH_BATTERY_PHASE_FULL: {
        // Hardware confirmed charge termination: smoothly ramp up to 100% and hold.
        const int32_t step = max_step_centi(dt_ms, FULL_RAMP_MS_PER_PCT);
        if (estimator->soc_centi < SOC_MAX_CENTI) {
            const int32_t gap = SOC_MAX_CENTI - estimator->soc_centi;
            estimator->soc_centi += step < gap ? step : gap;
        }
        break;
    }

    case WATCH_BATTERY_PHASE_CHARGING_CC:
    case WATCH_BATTERY_PHASE_CHARGING_CV: {
        const bool allow_full = sample->phase == WATCH_BATTERY_PHASE_CHARGING_CV &&
                                estimator->cv_near_full_ms >= CV_NEAR_FULL_ALLOW_MS;
        if (!allow_full && target_soc > SOC_CHARGING_CAP_CENTI) {
            target_soc = SOC_CHARGING_CAP_CENTI;
        }
        // Monotonic non-decreasing while actively charging.
        if (target_soc > estimator->soc_centi) {
            const int32_t step = max_step_centi(dt_ms, CHARGE_RATE_MS_PER_PCT);
            const int32_t gap = target_soc - estimator->soc_centi;
            estimator->soc_centi += step < gap ? step : gap;
        }
        break;
    }

    case WATCH_BATTERY_PHASE_DISCHARGING: {
        // Monotonic non-increasing while discharging to prevent voltage-rebound jumps.
        if (target_soc < estimator->soc_centi) {
            const uint32_t rate = sample->voltage_mv <= CRITICAL_VBAT_MV
                                      ? CRITICAL_DISCHARGE_RATE_MS_PER_PCT
                                      : DISCHARGE_RATE_MS_PER_PCT;
            const int32_t step = max_step_centi(dt_ms, rate);
            const int32_t gap = estimator->soc_centi - target_soc;
            estimator->soc_centi -= step < gap ? step : gap;
        }
        break;
    }

    case WATCH_BATTERY_PHASE_IDLE:
    default: {
        // External power attached but neither charging nor discharging:
        // ignore small fluctuations, only drift slowly if far off.
        const int32_t diff = target_soc - estimator->soc_centi;
        if (diff > IDLE_DEADBAND_CENTI || diff < -IDLE_DEADBAND_CENTI) {
            const int32_t step = max_step_centi(dt_ms, IDLE_DRIFT_RATE_MS_PER_PCT);
            if (diff > 0) {
                estimator->soc_centi += step < diff ? step : diff;
            } else {
                const int32_t abs_diff = -diff;
                estimator->soc_centi -= step < abs_diff ? step : abs_diff;
            }
        }
        break;
    }
    }

    if (estimator->soc_centi < SOC_MIN_CENTI) {
        estimator->soc_centi = SOC_MIN_CENTI;
    } else if (estimator->soc_centi > SOC_MAX_CENTI) {
        estimator->soc_centi = SOC_MAX_CENTI;
    }

    estimator->last_phase = sample->phase;
    estimator->has_estimate = true;
    *percentage_out = round_centi_to_pct(estimator->soc_centi);
    return true;
}
