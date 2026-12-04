#include "power_manager.h"
#include "axp2101_battery.h"
#include "battery_soc.h"
#include "esp_board_manager.h"
#include "esp_log.h"
#include "esp_timer.h"
#include <stdatomic.h>
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"

enum {
    REG_STATUS1 = 0x00,
    REG_STATUS2 = 0x01,
    REG_CHIP_ID = 0x03,
    REG_COMMON_CONFIG = 0x10,
    REG_POWEROFF_ENABLE = 0x22,
    REG_BUTTON_TIMING = 0x27,
    PWRON_OFF_TIME_10S = 3 << 2,
    PWRON_RESTART = 1 << 0,
    PWRON_16S_OFF = 1 << 2,
    PWRON_LONG_OFF = 1 << 1,
    SOFTWARE_POWEROFF = 1 << 0,
    REG_GAUGE_CONTROL = 0x18,
    REG_ADC_CHANNELS = 0x30,
    REG_VBAT = 0x34,
    REG_VBUS = 0x38,
    REG_VSYS = 0x3a,
    REG_IPRECHG_CHG_SET = 0x61,
    REG_ICC_CHG_SET = 0x62,
    REG_ITERM_CHG_SET = 0x63,
    REG_CV_CHG_SET = 0x64,
    ITERM_ENABLE = 1 << 4,
    REG_PERCENTAGE = 0xa4,
    REG_BATTERY_DETECTION = 0x68,
    PMU_ADDRESS = 0x34,
    PMU_BUS_SPEED_HZ = 100000,
    STATUS_VBUS_GOOD = 1 << 5,
    STATUS_BATFET = 1 << 4,
    STATUS_BATTERY_PRESENT = 1 << 3,
    CURRENT_CHARGING = 1,
    CURRENT_DISCHARGING = 2,
    GAUGE_ENABLED = 1 << 3,
    ADC_VOLTAGE_CHANNELS = (1 << 0) | (1 << 2) | (1 << 3),
    I2C_TIMEOUT_MS = 40,
};

static i2c_master_bus_handle_t s_shared_i2c_bus = NULL;
static atomic_bool s_pmu_needs_config = true;
static portMUX_TYPE s_pmu_init_spinlock = portMUX_INITIALIZER_UNLOCKED;
static StaticSemaphore_t s_pmu_mutex_storage;
static SemaphoreHandle_t s_pmu_mutex = NULL;
static watch_battery_soc_t s_soc_estimator = {0};
static uint32_t s_target_cv_mv = 4100;
static int s_last_estimated_pct = -1;

static void pmu_lock(void)
{
    SemaphoreHandle_t mutex = __atomic_load_n(&s_pmu_mutex, __ATOMIC_ACQUIRE);
    if (!mutex) {
        portENTER_CRITICAL(&s_pmu_init_spinlock);
        mutex = s_pmu_mutex;
        if (!mutex) {
            mutex = xSemaphoreCreateMutexStatic(&s_pmu_mutex_storage);
            __atomic_store_n(&s_pmu_mutex, mutex, __ATOMIC_RELEASE);
        }
        portEXIT_CRITICAL(&s_pmu_init_spinlock);
    }
    xSemaphoreTake(mutex, portMAX_DELAY);
}

static void pmu_unlock(void)
{
    SemaphoreHandle_t mutex = __atomic_load_n(&s_pmu_mutex, __ATOMIC_ACQUIRE);
    if (mutex) {
        xSemaphoreGive(mutex);
    }
}

esp_err_t __real_i2c_master_bus_add_device(i2c_master_bus_handle_t bus, const i2c_device_config_t *config,
                                         i2c_master_dev_handle_t *device);

esp_err_t __wrap_i2c_master_bus_add_device(i2c_master_bus_handle_t bus, const i2c_device_config_t *config,
                                         i2c_master_dev_handle_t *device)
{
    if (bus && !s_shared_i2c_bus) {
        s_shared_i2c_bus = bus;
    }
    if (config && config->device_address == PMU_ADDRESS) {
        // Board initialization programs its own PWR and charger defaults on each device attach.
        atomic_store(&s_pmu_needs_config, true);
        if (config->scl_speed_hz > PMU_BUS_SPEED_HZ) {
            i2c_device_config_t pmu = *config;
            pmu.scl_speed_hz = PMU_BUS_SPEED_HZ;
            return __real_i2c_master_bus_add_device(bus, &pmu, device);
        }
    }
    return __real_i2c_master_bus_add_device(bus, config, device);
}

i2c_master_bus_handle_t watch_i2c_bus_handle(void)
{
    return s_shared_i2c_bus;
}

static bool read_reg(i2c_master_dev_handle_t pmu, uint8_t reg, uint8_t *value)
{
    return i2c_master_transmit_receive(pmu, &reg, 1, value, 1, I2C_TIMEOUT_MS) == ESP_OK;
}

static bool write_reg(i2c_master_dev_handle_t pmu, uint8_t reg, uint8_t value)
{
    const uint8_t write[] = {reg, value};
    return i2c_master_transmit(pmu, write, sizeof(write), I2C_TIMEOUT_MS) == ESP_OK;
}

static i2c_master_dev_handle_t get_pmu(void)
{
    void *handle = NULL;
    if (esp_board_manager_get_device_handle("axp2101_power_manager", &handle) != ESP_OK || !handle) {
        return NULL;
    }
    return ((power_manager_handle_t *)handle)->pm_handle;
}

static bool set_reg_bits(i2c_master_dev_handle_t pmu, uint8_t reg, uint8_t mask, bool enabled)
{
    uint8_t value;
    if (!read_reg(pmu, reg, &value)) {
        return false;
    }
    const uint8_t desired = enabled ? value | mask : value & ~mask;
    return desired == value || write_reg(pmu, reg, desired);
}

static uint32_t decode_cv_voltage_mv(uint8_t reg_value)
{
    switch (reg_value & 0x07) {
    case 1: return 4000;
    case 2: return 4100;
    case 3: return 4200;
    case 4: return 4350;
    case 5: return 4400;
    default: return 4100;
    }
}

// Called with the PMU mutex held. Program the threshold before enabling restart,
// ensure charge termination detection (ITERM_EN) is enabled while preserving BSP's 4.1V CV,
// and record the active CV target voltage for the SOC estimator.
// Failed transactions are retried at the next battery read.
static bool configure_pmu_defaults(i2c_master_dev_handle_t pmu)
{
    const uint8_t long_restart = PWRON_LONG_OFF | PWRON_RESTART;
    uint8_t timing, poweroff, common, iterm, cv_cfg;
    const bool pwr_ok =
        set_reg_bits(pmu, REG_BUTTON_TIMING, PWRON_OFF_TIME_10S, true) &&
        set_reg_bits(pmu, REG_POWEROFF_ENABLE, long_restart, true) &&
        set_reg_bits(pmu, REG_COMMON_CONFIG, PWRON_16S_OFF, false) &&
        read_reg(pmu, REG_BUTTON_TIMING, &timing) && (timing & PWRON_OFF_TIME_10S) == PWRON_OFF_TIME_10S &&
        read_reg(pmu, REG_POWEROFF_ENABLE, &poweroff) && (poweroff & long_restart) == long_restart &&
        read_reg(pmu, REG_COMMON_CONFIG, &common) && !(common & PWRON_16S_OFF);
    const bool charger_ok =
        set_reg_bits(pmu, REG_ITERM_CHG_SET, ITERM_ENABLE, true) &&
        read_reg(pmu, REG_ITERM_CHG_SET, &iterm) && (iterm & ITERM_ENABLE) != 0 &&
        read_reg(pmu, REG_CV_CHG_SET, &cv_cfg);
    if (charger_ok) {
        s_target_cv_mv = decode_cv_voltage_mv(cv_cfg);
    }
    return pwr_ok && charger_ok;
}

bool watch_axp2101_shutdown(void)
{
    const i2c_master_dev_handle_t pmu = get_pmu();
    if (!pmu) {
        return false;
    }
    pmu_lock();
    const bool ok = set_reg_bits(pmu, REG_COMMON_CONFIG, SOFTWARE_POWEROFF, true);
    pmu_unlock();
    return ok;
}

static bool enable_measurement(i2c_master_dev_handle_t pmu, uint8_t reg, uint8_t mask)
{
    return set_reg_bits(pmu, reg, mask, true);
}

static uint32_t read_voltage(i2c_master_dev_handle_t pmu, uint8_t reg)
{
    uint8_t raw[2] = {0, 0};
    // Read both latched ADC bytes in a single atomic I2C transaction.
    if (i2c_master_transmit_receive(pmu, &reg, 1, raw, sizeof(raw), I2C_TIMEOUT_MS) != ESP_OK) {
        return 0;
    }
    const uint32_t value = ((uint32_t)(raw[0] & 0x3f) << 8) | raw[1];
    return value <= 8191 ? value : 0;
}

static int diagnostic_reg(i2c_master_dev_handle_t pmu, uint8_t reg)
{
    uint8_t value;
    return read_reg(pmu, reg, &value) ? value : -1;
}

bool watch_axp2101_read_diagnostics(watch_axp2101_diagnostics_t *diagnostics)
{
    if (!diagnostics) {
        return false;
    }
    const i2c_master_dev_handle_t pmu = get_pmu();
    if (!pmu) {
        return false;
    }
    pmu_lock();
    const uint8_t chip_id_reg = REG_CHIP_ID;
    uint8_t chip_id_after_stop;
    const bool read_after_stop = i2c_master_transmit(pmu, &chip_id_reg, 1, I2C_TIMEOUT_MS) == ESP_OK &&
                                 i2c_master_receive(pmu, &chip_id_after_stop, 1, I2C_TIMEOUT_MS) == ESP_OK;
    const int raw_gauge_pct = diagnostic_reg(pmu, REG_PERCENTAGE);
    *diagnostics = (watch_axp2101_diagnostics_t) {
        .chip_id = diagnostic_reg(pmu, REG_CHIP_ID),
        .chip_id_after_stop = read_after_stop ? chip_id_after_stop : -1,
        .status1 = diagnostic_reg(pmu, REG_STATUS1),
        .status2 = diagnostic_reg(pmu, REG_STATUS2),
        .common_config = diagnostic_reg(pmu, REG_COMMON_CONFIG),
        .poweroff_enable = diagnostic_reg(pmu, REG_POWEROFF_ENABLE),
        .button_timing = diagnostic_reg(pmu, REG_BUTTON_TIMING),
        .adc_channels = diagnostic_reg(pmu, REG_ADC_CHANNELS),
        .gauge_control = diagnostic_reg(pmu, REG_GAUGE_CONTROL),
        .battery_detection = diagnostic_reg(pmu, REG_BATTERY_DETECTION),
        .iprechg_cfg = diagnostic_reg(pmu, REG_IPRECHG_CHG_SET),
        .icc_cfg = diagnostic_reg(pmu, REG_ICC_CHG_SET),
        .iterm_cfg = diagnostic_reg(pmu, REG_ITERM_CHG_SET),
        .cv_cfg = diagnostic_reg(pmu, REG_CV_CHG_SET),
        .percentage = s_last_estimated_pct >= 0 ? s_last_estimated_pct : raw_gauge_pct,
        .raw_gauge_percentage = raw_gauge_pct,
        .battery_mv = (int)read_voltage(pmu, REG_VBAT),
        .vbus_mv = (int)read_voltage(pmu, REG_VBUS),
        .system_mv = (int)read_voltage(pmu, REG_VSYS),
    };
    pmu_unlock();
    return true;
}

static power_manager_battery_charge_state_t charge_state(bool present, bool external, unsigned direction, uint8_t status)
{
    if (!present || !external || direction == CURRENT_DISCHARGING) {
        return POWER_MANAGER_BATTERY_CHARGE_STATE_NOT_CHARGING;
    }
    const uint8_t phase = status & 7;
    if (phase == 4) {
        return POWER_MANAGER_BATTERY_CHARGE_STATE_FULL;
    }
    if (direction != CURRENT_CHARGING) {
        return POWER_MANAGER_BATTERY_CHARGE_STATE_NOT_CHARGING;
    }
    switch (phase) {
    case 0: return POWER_MANAGER_BATTERY_CHARGE_STATE_TRICKLE;
    case 1: return POWER_MANAGER_BATTERY_CHARGE_STATE_PRE_CHARGE;
    case 2: return POWER_MANAGER_BATTERY_CHARGE_STATE_CONSTANT_CURRENT;
    case 3: return POWER_MANAGER_BATTERY_CHARGE_STATE_CONSTANT_VOLTAGE;
    default: return POWER_MANAGER_BATTERY_CHARGE_STATE_CHARGING;
    }
}

static watch_battery_charge_phase_t soc_charge_phase(power_manager_battery_charge_state_t cs,
                                                     bool external,
                                                     unsigned direction)
{
    switch (cs) {
    case POWER_MANAGER_BATTERY_CHARGE_STATE_FULL:
        return WATCH_BATTERY_PHASE_FULL;
    case POWER_MANAGER_BATTERY_CHARGE_STATE_CONSTANT_VOLTAGE:
        return WATCH_BATTERY_PHASE_CHARGING_CV;
    case POWER_MANAGER_BATTERY_CHARGE_STATE_TRICKLE:
    case POWER_MANAGER_BATTERY_CHARGE_STATE_PRE_CHARGE:
    case POWER_MANAGER_BATTERY_CHARGE_STATE_CONSTANT_CURRENT:
    case POWER_MANAGER_BATTERY_CHARGE_STATE_CHARGING:
        return WATCH_BATTERY_PHASE_CHARGING_CC;
    default:
        if (external && direction != CURRENT_DISCHARGING) {
            return WATCH_BATTERY_PHASE_IDLE;
        }
        return WATCH_BATTERY_PHASE_DISCHARGING;
    }
}

// The linker routes Brookesia's battery reads here. The BSP owns the PMU and configures charging.
esp_err_t __wrap_power_manager_get_battery_state(void *device_handle, power_manager_battery_state_t *state)
{
    if (!device_handle || !state) {
        return ESP_ERR_INVALID_ARG;
    }
    const i2c_master_dev_handle_t pmu = ((power_manager_handle_t *)device_handle)->pm_handle;
    if (!pmu) {
        return ESP_ERR_INVALID_STATE;
    }
    pmu_lock();
    if (atomic_exchange(&s_pmu_needs_config, false) && !configure_pmu_defaults(pmu)) {
        atomic_store(&s_pmu_needs_config, true);
        ESP_LOGW("WatchPower", "Could not verify PMU restart and charge termination config");
    }
    uint8_t status1;
    uint8_t status2;
    if (!read_reg(pmu, REG_STATUS1, &status1) || !read_reg(pmu, REG_STATUS2, &status2)) {
        pmu_unlock();
        return ESP_ERR_INVALID_RESPONSE;
    }
    // Only set telemetry enable bits if needed. Rewriting the ADC configuration can restart sampling.
    const bool adc_enabled = enable_measurement(pmu, REG_ADC_CHANNELS, ADC_VOLTAGE_CHANNELS);
    const uint32_t battery_mv = adc_enabled ? read_voltage(pmu, REG_VBAT) : 0;
    const uint32_t vbus_mv = adc_enabled ? read_voltage(pmu, REG_VBUS) : 0;
    const uint32_t system_mv = adc_enabled ? read_voltage(pmu, REG_VSYS) : 0;
    const unsigned direction = (status2 >> 5) & 3;
    const bool external = direction != CURRENT_DISCHARGING &&
                          ((status1 & STATUS_VBUS_GOOD) || (vbus_mv >= 3900 && vbus_mv <= 5500));
    const bool cell_voltage = battery_mv >= 2500 && battery_mv <= 4600;
    const bool present = (status1 & STATUS_BATTERY_PRESENT) ||
                         (cell_voltage && (direction == CURRENT_DISCHARGING ||
                                           (direction == CURRENT_CHARGING && (status1 & STATUS_BATFET))));
    const power_manager_battery_charge_state_t cs = charge_state(present, external, direction, status2);
    *state = (power_manager_battery_state_t) {
        .is_present = present,
        .power_source = external ? POWER_MANAGER_BATTERY_POWER_SOURCE_EXTERNAL :
                        present ? POWER_MANAGER_BATTERY_POWER_SOURCE_BATTERY : POWER_MANAGER_BATTERY_POWER_SOURCE_UNKNOWN,
        .charge_state = cs,
        .has_voltage_mv = present && cell_voltage,
        .voltage_mv = battery_mv,
        .has_vbus_voltage_mv = vbus_mv != 0,
        .vbus_voltage_mv = vbus_mv,
        .has_system_voltage_mv = system_mv != 0,
        .system_voltage_mv = system_mv,
    };
    int raw_gauge_pct = -1;
    uint8_t raw_pct_byte = 0;
    if (present && enable_measurement(pmu, REG_GAUGE_CONTROL, GAUGE_ENABLED) &&
            read_reg(pmu, REG_PERCENTAGE, &raw_pct_byte) && raw_pct_byte <= 100) {
        raw_gauge_pct = raw_pct_byte;
    }
    const watch_battery_sample_t sample = {
        .now_ms = (uint32_t)(esp_timer_get_time() / 1000),
        .present = present,
        .external_power = external,
        .phase = soc_charge_phase(cs, external, direction),
        .voltage_mv = cell_voltage ? battery_mv : 0,
        .raw_gauge_pct = raw_gauge_pct,
        .target_voltage_mv = s_target_cv_mv,
    };
    uint8_t estimated_pct = 0;
    if (watch_battery_soc_update(&s_soc_estimator, &sample, &estimated_pct)) {
        state->has_percentage = true;
        state->percentage = estimated_pct;
        s_last_estimated_pct = estimated_pct;
    } else if (!present) {
        s_last_estimated_pct = -1;
    }
    pmu_unlock();
    return ESP_OK;
}
