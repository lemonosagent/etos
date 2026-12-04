#include "watch_ble.h"
#include "sdkconfig.h"
#include <stdatomic.h>

#if CONFIG_BT_NIMBLE_ENABLED
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "nimble/nimble_port.h"

static _Atomic watch_ble_role_t owner;
static TaskHandle_t host_task;
static SemaphoreHandle_t host_done;
static bool stop_requested;

watch_ble_role_t watch_ble_role(void) {
    return atomic_load(&owner);
}

esp_err_t watch_ble_acquire(watch_ble_role_t role) {
    if (role == WATCH_BLE_IDLE || role == WATCH_BLE_FAULT) return ESP_ERR_INVALID_ARG;
    watch_ble_role_t expected = WATCH_BLE_IDLE;
    if (!atomic_compare_exchange_strong(&owner, &expected, role)) return ESP_ERR_INVALID_STATE;

    const unsigned caps = MALLOC_CAP_INTERNAL | MALLOC_CAP_DMA;
    esp_err_t result = ESP_ERR_NO_MEM;
    if (heap_caps_get_free_size(caps) >= 43008 && heap_caps_get_largest_free_block(caps) >= 16384) {
        host_done = xSemaphoreCreateBinary();
        if (host_done) result = nimble_port_init();
    }
    if (result != ESP_OK) {
        if (host_done) vSemaphoreDelete(host_done);
        host_done = NULL;
        atomic_store(&owner, WATCH_BLE_IDLE);
    }
    return result;
}

static void run_host(void *unused) {
    nimble_port_run();
    xSemaphoreGive(host_done);
    vTaskSuspend(NULL);
}

esp_err_t watch_ble_run(watch_ble_role_t role) {
    if (watch_ble_role() != role || !host_done || host_task) return ESP_ERR_INVALID_STATE;
    return xTaskCreatePinnedToCoreWithCaps(run_host, "watch_ble", 6144, NULL, configMAX_PRIORITIES - 4,
        &host_task, 0, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT) == pdPASS ? ESP_OK : ESP_ERR_NO_MEM;
}

watch_ble_stop_t watch_ble_release(watch_ble_role_t role) {
    if (role == WATCH_BLE_IDLE || role == WATCH_BLE_FAULT || watch_ble_role() != role) return WATCH_BLE_STOPPED;
    if (host_task) {
        if (!stop_requested) {
            int error = nimble_port_stop();
            if (error) {
                ESP_LOGW("WatchBLE", "NimBLE stop failed: %d", error);
                return WATCH_BLE_STOP_RETRY;
            }
            stop_requested = true;
        }
        if (xSemaphoreTake(host_done, pdMS_TO_TICKS(1000)) != pdTRUE) return WATCH_BLE_STOP_RETRY;
        vTaskDeleteWithCaps(host_task);
        host_task = NULL;
        stop_requested = false;
    }
    const esp_err_t result = nimble_port_deinit();
    vSemaphoreDelete(host_done);
    host_done = NULL;
    if (result != ESP_OK) ESP_LOGE("WatchBLE", "NimBLE deinit failed: %s", esp_err_to_name(result));
    atomic_store(&owner, result == ESP_OK ? WATCH_BLE_IDLE : WATCH_BLE_FAULT);
    return result == ESP_OK ? WATCH_BLE_STOPPED : WATCH_BLE_STOP_FAILED;
}
#else
watch_ble_role_t watch_ble_role(void) { return WATCH_BLE_IDLE; }
esp_err_t watch_ble_acquire(watch_ble_role_t role) { return ESP_ERR_NOT_SUPPORTED; }
esp_err_t watch_ble_run(watch_ble_role_t role) { return ESP_ERR_NOT_SUPPORTED; }
watch_ble_stop_t watch_ble_release(watch_ble_role_t role) { return WATCH_BLE_STOPPED; }
#endif
