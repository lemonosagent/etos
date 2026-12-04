#pragma once

#include "boot_handoff.h"
#include "boot_health.h"
#include "nvs.h"

static inline const char *watch_boot_health_key(int slot)
{
    return slot == 0 ? "health_a" : "health_b";
}

static inline watch_boot_health_t watch_boot_health_read(int slot, const uint8_t image[32])
{
    watch_boot_health_t health;
    nvs_handle_t store;
    if (nvs_open(WATCH_BOOT_NVS_NAMESPACE, NVS_READONLY, &store) == ESP_OK) {
        size_t size = sizeof(health);
        const esp_err_t err = nvs_get_blob(store, watch_boot_health_key(slot), &health, &size);
        nvs_close(store);
        if (err == ESP_OK && size == sizeof(health) && memcmp(health.image, image, sizeof(health.image)) == 0) {
            return health;
        }
    }
    memset(&health, 0, sizeof(health));
    memcpy(health.image, image, sizeof(health.image));
    return health;
}

static inline esp_err_t watch_boot_health_write(int slot, const watch_boot_health_t *health)
{
    nvs_handle_t store;
    esp_err_t err = nvs_open(WATCH_BOOT_NVS_NAMESPACE, NVS_READWRITE, &store);
    if (err == ESP_OK) {
        err = nvs_set_blob(store, watch_boot_health_key(slot), health, sizeof(*health));
        if (err == ESP_OK) {
            err = nvs_commit(store);
        }
        nvs_close(store);
    }
    return err;
}
