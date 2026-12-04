#pragma once
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include "esp_err.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef enum { WATCH_BLE_IDLE, WATCH_BLE_SETTINGS, WATCH_BLE_APP, WATCH_BLE_RECEIVER, WATCH_BLE_FAULT } watch_ble_role_t;
typedef enum { WATCH_BLE_STOPPED, WATCH_BLE_STOP_RETRY, WATCH_BLE_STOP_FAILED } watch_ble_stop_t;

watch_ble_role_t watch_ble_role(void);
esp_err_t watch_ble_acquire(watch_ble_role_t role);
esp_err_t watch_ble_run(watch_ble_role_t role);
// Stop from a worker. A retry keeps the controller reserved for the same role.
watch_ble_stop_t watch_ble_release(watch_ble_role_t role);

#define WATCH_BLE_MAX_DEVICES 8

typedef enum {
    WATCH_BLE_READY, WATCH_BLE_SCANNING, WATCH_BLE_CONNECTING, WATCH_BLE_CONNECTED, WATCH_BLE_CONNECT_FAILED,
} watch_ble_state_t;

typedef struct {
    char name[33];
    char address[18];
    int8_t rssi;
} watch_ble_device_t;

typedef struct {
    watch_ble_state_t state;
    bool closing;
    size_t count;
    char connected[18];
    watch_ble_device_t devices[WATCH_BLE_MAX_DEVICES];
} watch_ble_snapshot_t;

esp_err_t watch_ble_central_open(watch_ble_role_t role);
esp_err_t watch_ble_scan(watch_ble_role_t role);
esp_err_t watch_ble_connect(watch_ble_role_t role, const char *address);
esp_err_t watch_ble_disconnect(watch_ble_role_t role);
bool watch_ble_central_close(watch_ble_role_t role);
watch_ble_snapshot_t watch_ble_snapshot(watch_ble_role_t role);

#ifdef __cplusplus
}
#endif
