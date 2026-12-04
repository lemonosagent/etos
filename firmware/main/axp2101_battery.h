#pragma once

#include <stdbool.h>
#include <stdint.h>
#include "driver/i2c_types.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct {
    int chip_id;
    int chip_id_after_stop;
    int status1;
    int status2;
    int common_config;
    int poweroff_enable;
    int button_timing;
    int adc_channels;
    int gauge_control;
    int battery_detection;
    int iprechg_cfg;
    int icc_cfg;
    int iterm_cfg;
    int cv_cfg;
    int percentage;
    int raw_gauge_percentage;
    int battery_mv;
    int vbus_mv;
    int system_mv;
} watch_axp2101_diagnostics_t;

bool watch_axp2101_shutdown(void);

bool watch_axp2101_read_diagnostics(watch_axp2101_diagnostics_t *diagnostics);
i2c_master_bus_handle_t watch_i2c_bus_handle(void);

#ifdef __cplusplus
}
#endif
