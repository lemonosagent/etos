#include "boot_health.h"

#include <assert.h>

int main(void)
{
    const uint32_t starting_a = watch_boot_event_encode(0, WATCH_BOOT_EVENT_STARTED);
    const uint32_t ready_b = watch_boot_event_encode(1, WATCH_BOOT_EVENT_READY);
    assert(watch_boot_event_decode(starting_a, 0) == WATCH_BOOT_EVENT_STARTED);
    assert(watch_boot_event_decode(starting_a, 1) == 0);
    assert(watch_boot_event_decode(ready_b, 1) == WATCH_BOOT_EVENT_READY);
    assert(watch_boot_event_decode(0x45544f48, 0) == 0);

    watch_boot_health_t confirmed = {0};
    assert(!watch_boot_health_update(&confirmed, WATCH_BOOT_EVENT_STARTED, WATCH_BOOT_RESET_NORMAL, false));
    assert(watch_boot_health_update(&confirmed, WATCH_BOOT_EVENT_STARTED, WATCH_BOOT_RESET_PANIC, false));
    assert(confirmed.failures == 1 && confirmed.cause == WATCH_BOOT_FAILURE_PANIC);
    assert(watch_boot_health_update(&confirmed, WATCH_BOOT_EVENT_READY, WATCH_BOOT_RESET_NORMAL, false));
    assert(confirmed.failures == 0);
    assert(watch_boot_health_update(&confirmed, WATCH_BOOT_EVENT_STARTED, WATCH_BOOT_RESET_WATCHDOG, false));
    assert(watch_boot_health_update(&confirmed, WATCH_BOOT_EVENT_STARTED, WATCH_BOOT_RESET_WATCHDOG, false));
    assert(confirmed.failures == WATCH_BOOT_FAILURE_LIMIT && confirmed.cause == WATCH_BOOT_FAILURE_WATCHDOG);
    assert(!watch_boot_health_update(&confirmed, WATCH_BOOT_EVENT_READY, WATCH_BOOT_RESET_NORMAL, false));

    watch_boot_health_t trial = {0};
    assert(watch_boot_health_update(&trial, 0, WATCH_BOOT_RESET_NORMAL, true));
    assert(trial.failures == WATCH_BOOT_FAILURE_LIMIT && trial.cause == WATCH_BOOT_FAILURE_TRIAL);
    assert(!watch_boot_health_update(&trial, WATCH_BOOT_EVENT_STORAGE_ERROR, WATCH_BOOT_RESET_NORMAL, true));

    watch_boot_health_t storage = {0};
    assert(watch_boot_health_update(&storage, WATCH_BOOT_EVENT_STORAGE_ERROR, WATCH_BOOT_RESET_NORMAL, true));
    assert(storage.failures == WATCH_BOOT_FAILURE_LIMIT && storage.cause == WATCH_BOOT_FAILURE_STORAGE);
}
