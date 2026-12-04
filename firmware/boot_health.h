#pragma once

#include <stdbool.h>
#include <stdint.h>

#define WATCH_BOOT_HEALTH_DESCRIPTOR UINT32_C(0x57424801)
#define WATCH_BOOT_HEALTH_EVENT_BASE UINT32_C(0x45545000)
#define WATCH_BOOT_FAILURE_LIMIT 2

typedef enum {
    WATCH_BOOT_EVENT_STARTED = 1,
    WATCH_BOOT_EVENT_READY,
    WATCH_BOOT_EVENT_STARTUP_ERROR,
    WATCH_BOOT_EVENT_STORAGE_ERROR,
} watch_boot_event_t;

typedef enum {
    WATCH_BOOT_FAILURE_NONE,
    WATCH_BOOT_FAILURE_TRIAL,
    WATCH_BOOT_FAILURE_STARTUP,
    WATCH_BOOT_FAILURE_STORAGE,
    WATCH_BOOT_FAILURE_PANIC,
    WATCH_BOOT_FAILURE_WATCHDOG,
} watch_boot_failure_t;

typedef enum {
    WATCH_BOOT_RESET_NORMAL,
    WATCH_BOOT_RESET_PANIC,
    WATCH_BOOT_RESET_WATCHDOG,
} watch_boot_reset_t;

typedef struct {
    uint8_t image[32];
    uint8_t failures;
    uint8_t cause;
} watch_boot_health_t;

static inline uint32_t watch_boot_event_encode(int slot, watch_boot_event_t event)
{
    return WATCH_BOOT_HEALTH_EVENT_BASE | ((uint32_t)slot << 4) | (uint32_t)event;
}

static inline watch_boot_event_t watch_boot_event_decode(uint32_t value, int slot)
{
    const uint32_t prefix = WATCH_BOOT_HEALTH_EVENT_BASE | ((uint32_t)slot << 4);
    const uint32_t event = value & 0xf;
    if ((value & ~UINT32_C(0xf)) != prefix ||
        event < WATCH_BOOT_EVENT_STARTED || event > WATCH_BOOT_EVENT_STORAGE_ERROR) {
        return (watch_boot_event_t)0;
    }
    return (watch_boot_event_t)event;
}

static inline bool watch_boot_health_note(watch_boot_health_t *health, watch_boot_failure_t cause, bool trial)
{
    if (health->failures >= WATCH_BOOT_FAILURE_LIMIT || cause == WATCH_BOOT_FAILURE_NONE) {
        return false;
    }
    health->failures = trial ? WATCH_BOOT_FAILURE_LIMIT : health->failures + 1;
    health->cause = cause;
    return true;
}

static inline bool watch_boot_health_acknowledge(watch_boot_health_t *health)
{
    if (!health->failures || health->failures >= WATCH_BOOT_FAILURE_LIMIT) {
        return false;
    }
    health->failures = 0;
    health->cause = WATCH_BOOT_FAILURE_NONE;
    return true;
}

static inline bool watch_boot_health_update(watch_boot_health_t *health, watch_boot_event_t event,
                                            watch_boot_reset_t reset, bool failed_trial)
{
    watch_boot_failure_t cause = WATCH_BOOT_FAILURE_NONE;
    if (event == WATCH_BOOT_EVENT_STORAGE_ERROR) {
        cause = WATCH_BOOT_FAILURE_STORAGE;
    } else if (event == WATCH_BOOT_EVENT_STARTUP_ERROR) {
        cause = WATCH_BOOT_FAILURE_STARTUP;
    } else if (event == WATCH_BOOT_EVENT_STARTED) {
        if (reset == WATCH_BOOT_RESET_PANIC) cause = WATCH_BOOT_FAILURE_PANIC;
        if (reset == WATCH_BOOT_RESET_WATCHDOG) cause = WATCH_BOOT_FAILURE_WATCHDOG;
    }
    if (failed_trial) {
        // Retain the verdict even if selecting the fallback reuses the OTA record.
        return watch_boot_health_note(health, cause == WATCH_BOOT_FAILURE_NONE ? WATCH_BOOT_FAILURE_TRIAL : cause, true);
    }
    return event == WATCH_BOOT_EVENT_READY ? watch_boot_health_acknowledge(health) :
           watch_boot_health_note(health, cause, false);
}
