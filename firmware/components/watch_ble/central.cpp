#include "watch_ble.h"
#include "sdkconfig.h"

#if CONFIG_BT_NIMBLE_ENABLED && CONFIG_BT_NIMBLE_ROLE_CENTRAL && CONFIG_BT_NIMBLE_ROLE_OBSERVER
#include <atomic>
#include <cstdio>
#include <cstring>
#include <mutex>
#include <strings.h>

#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "host/ble_hs.h"
#include "host/util/util.h"
#include "services/gap/ble_svc_gap.h"
#include "services/gatt/ble_svc_gatt.h"

extern "C" void ble_store_config_init(void);

namespace {
std::mutex operations;
portMUX_TYPE cache_lock = portMUX_INITIALIZER_UNLOCKED;
std::atomic_bool synced{false};
uint8_t own_address;
watch_ble_snapshot_t snapshot{};
ble_addr_t addresses[WATCH_BLE_MAX_DEVICES]{};
uint16_t connection = BLE_HS_CONN_HANDLE_NONE;
bool worker_running = false;

bool central_role(watch_ble_role_t role)
{
    return role == WATCH_BLE_SETTINGS || role == WATCH_BLE_APP;
}

void format_address(const ble_addr_t &address, char (&text)[18])
{
    const auto *a = address.val;
    std::snprintf(text, sizeof(text), "%02X:%02X:%02X:%02X:%02X:%02X", a[5], a[4], a[3], a[2], a[1], a[0]);
}

void remember(const ble_gap_disc_desc &report)
{
    if (report.event_type != BLE_HCI_ADV_RPT_EVTYPE_ADV_IND &&
        report.event_type != BLE_HCI_ADV_RPT_EVTYPE_DIR_IND &&
        report.event_type != BLE_HCI_ADV_RPT_EVTYPE_SCAN_RSP) return;
    ble_hs_adv_fields fields{};
    if (ble_hs_adv_parse_fields(&fields, report.data, report.length_data)) return;
    char name[33]{};
    if (fields.name && fields.name_len) {
        const auto length = fields.name_len < sizeof(name) ? fields.name_len : sizeof(name) - 1;
        std::memcpy(name, fields.name, length);
    }
    char address[18];
    format_address(report.addr, address);

    portENTER_CRITICAL(&cache_lock);
    if (snapshot.state == WATCH_BLE_SCANNING && !snapshot.closing) {
        size_t index = 0;
        while (index < snapshot.count && ble_addr_cmp(&addresses[index], &report.addr)) ++index;
        if (index == snapshot.count && index < WATCH_BLE_MAX_DEVICES &&
                report.event_type != BLE_HCI_ADV_RPT_EVTYPE_SCAN_RSP) {
            addresses[index] = report.addr;
            ++snapshot.count;
        }
        if (index < snapshot.count) {
            auto &device = snapshot.devices[index];
            std::memcpy(device.address, address, sizeof(address));
            if (name[0]) std::memcpy(device.name, name, sizeof(name));
            device.rssi = report.rssi;
        }
    }
    portEXIT_CRITICAL(&cache_lock);
}

int on_gap(ble_gap_event *event, void *)
{
    if (event->type == BLE_GAP_EVENT_DISC) {
        remember(event->disc);
        return 0;
    }
    portENTER_CRITICAL(&cache_lock);
    switch (event->type) {
    case BLE_GAP_EVENT_DISC_COMPLETE:
        if (snapshot.state == WATCH_BLE_SCANNING) snapshot.state = WATCH_BLE_READY;
        break;
    case BLE_GAP_EVENT_CONNECT:
        if (!event->connect.status) {
            connection = event->connect.conn_handle;
            snapshot.state = WATCH_BLE_CONNECTED;
        } else {
            snapshot.connected[0] = '\0';
            snapshot.state = WATCH_BLE_CONNECT_FAILED;
        }
        break;
    case BLE_GAP_EVENT_DISCONNECT:
        connection = BLE_HS_CONN_HANDLE_NONE;
        snapshot.connected[0] = '\0';
        snapshot.state = WATCH_BLE_READY;
        break;
    default:
        break;
    }
    portEXIT_CRITICAL(&cache_lock);
    return 0;
}

void on_sync()
{
    synced.store(!ble_hs_util_ensure_addr(0) && !ble_hs_id_infer_auto(0, &own_address));
}

bool request_close(watch_ble_role_t role)
{
    if (watch_ble_role() != role) return true;
    portENTER_CRITICAL(&cache_lock);
    snapshot.closing = true;
    portEXIT_CRITICAL(&cache_lock);
    if (worker_running) return true;
    worker_running = true;
    if (xTaskCreate([](void *arg) {
            const auto owner = static_cast<watch_ble_role_t>(reinterpret_cast<uintptr_t>(arg));
            auto result = watch_ble_release(owner);
            if (result == WATCH_BLE_STOP_RETRY) {
                vTaskDelay(pdMS_TO_TICKS(100));
                result = watch_ble_release(owner);
            }
            {
                std::lock_guard lock(operations);
                if (result != WATCH_BLE_STOP_RETRY) {
                    portENTER_CRITICAL(&cache_lock);
                    snapshot = {};
                    connection = BLE_HS_CONN_HANDLE_NONE;
                    portEXIT_CRITICAL(&cache_lock);
                    synced.store(false);
                }
                worker_running = false;
            }
            vTaskDelete(nullptr);
        }, "watch_ble_stop", 6144, reinterpret_cast<void *>(static_cast<uintptr_t>(role)), 4, nullptr) == pdPASS) return true;
    portENTER_CRITICAL(&cache_lock);
    snapshot.closing = false;
    portEXIT_CRITICAL(&cache_lock);
    worker_running = false;
    return false;
}

esp_err_t open_locked(watch_ble_role_t role)
{
    if (!central_role(role) || snapshot.closing || worker_running) return ESP_ERR_INVALID_STATE;
    if (watch_ble_role() == role) return synced.load() ? ESP_OK : ESP_ERR_INVALID_STATE;
    auto result = watch_ble_acquire(role);
    if (result != ESP_OK) return result;
    ble_hs_cfg.sync_cb = on_sync;
    ble_hs_cfg.sm_io_cap = BLE_HS_IO_NO_INPUT_OUTPUT;
    ble_hs_cfg.sm_bonding = 0;
    ble_hs_cfg.sm_sc = 1;
    ble_hs_cfg.sm_our_key_dist = 0;
    ble_hs_cfg.sm_their_key_dist = 0;
    ble_store_config_init();
    ble_svc_gap_init();
    ble_svc_gatt_init();
    result = watch_ble_run(role);
    if (result == ESP_OK) {
        for (int elapsed = 0; elapsed < 1000; elapsed += 10) {
            if (synced.load()) return ESP_OK;
            vTaskDelay(pdMS_TO_TICKS(10));
        }
        result = ESP_ERR_TIMEOUT;
    }
    request_close(role);
    return result;
}
} // namespace

esp_err_t watch_ble_central_open(watch_ble_role_t role)
{
    std::lock_guard lock(operations);
    return open_locked(role);
}

watch_ble_snapshot_t watch_ble_snapshot(watch_ble_role_t role)
{
    portENTER_CRITICAL(&cache_lock);
    const auto copy = watch_ble_role() == role && central_role(role) ? snapshot : watch_ble_snapshot_t{};
    portEXIT_CRITICAL(&cache_lock);
    return copy;
}

esp_err_t watch_ble_scan(watch_ble_role_t role)
{
    std::lock_guard lock(operations);
    const auto ready = open_locked(role);
    if (ready != ESP_OK) return ready;
    const auto state = watch_ble_snapshot(role).state;
    if (state == WATCH_BLE_SCANNING) return ESP_OK;
    if (state == WATCH_BLE_CONNECTED || state == WATCH_BLE_CONNECTING) return ESP_ERR_INVALID_STATE;

    portENTER_CRITICAL(&cache_lock);
    snapshot.count = 0;
    std::memset(snapshot.devices, 0, sizeof(snapshot.devices));
    snapshot.state = WATCH_BLE_SCANNING;
    portEXIT_CRITICAL(&cache_lock);
    ble_gap_disc_params params{};
    params.itvl = 80;
    params.window = 40;
    if (!ble_gap_disc(own_address, 8000, &params, on_gap, nullptr)) return ESP_OK;
    portENTER_CRITICAL(&cache_lock);
    snapshot.state = WATCH_BLE_READY;
    portEXIT_CRITICAL(&cache_lock);
    return ESP_FAIL;
}

esp_err_t watch_ble_connect(watch_ble_role_t role, const char *address)
{
    std::lock_guard lock(operations);
    if (!address || !central_role(role) || watch_ble_role() != role || snapshot.closing) return ESP_ERR_INVALID_STATE;
    auto found = false;
    ble_addr_t target{};
    portENTER_CRITICAL(&cache_lock);
    if (snapshot.state != WATCH_BLE_CONNECTING && snapshot.state != WATCH_BLE_CONNECTED) {
        for (size_t i = 0; i < snapshot.count; ++i) {
            if (strcasecmp(snapshot.devices[i].address, address) == 0) {
                target = addresses[i];
                std::memcpy(snapshot.connected, snapshot.devices[i].address, sizeof(snapshot.connected));
                snapshot.state = WATCH_BLE_CONNECTING;
                found = true;
                break;
            }
        }
    }
    portEXIT_CRITICAL(&cache_lock);
    if (!found) return ESP_ERR_NOT_FOUND;
    if (ble_gap_disc_active()) ble_gap_disc_cancel();
    if (!ble_gap_connect(own_address, &target, 10000, nullptr, on_gap, nullptr)) return ESP_OK;
    portENTER_CRITICAL(&cache_lock);
    snapshot.connected[0] = '\0';
    snapshot.state = WATCH_BLE_CONNECT_FAILED;
    portEXIT_CRITICAL(&cache_lock);
    return ESP_FAIL;
}

esp_err_t watch_ble_disconnect(watch_ble_role_t role)
{
    std::lock_guard lock(operations);
    if (!central_role(role) || watch_ble_role() != role || snapshot.closing) return ESP_ERR_INVALID_STATE;
    portENTER_CRITICAL(&cache_lock);
    const auto handle = connection;
    const bool connecting = snapshot.state == WATCH_BLE_CONNECTING;
    portEXIT_CRITICAL(&cache_lock);
    int result = 0;
    if (handle != BLE_HS_CONN_HANDLE_NONE) {
        result = ble_gap_terminate(handle, BLE_ERR_REM_USER_CONN_TERM);
    } else if (connecting) {
        result = ble_gap_conn_cancel();
        if (result == 0) {
            // ble_gap_conn_cancel() completes synchronously without emitting BLE_GAP_EVENT_CONNECT.
            portENTER_CRITICAL(&cache_lock);
            if (connection == BLE_HS_CONN_HANDLE_NONE && snapshot.state == WATCH_BLE_CONNECTING) {
                snapshot.state = WATCH_BLE_READY;
                snapshot.connected[0] = '\0';
            }
            portEXIT_CRITICAL(&cache_lock);
        } else {
            // Handle connect-vs-cancel race if on_gap completed right before ble_gap_conn_cancel().
            portENTER_CRITICAL(&cache_lock);
            const auto raced_handle = connection;
            portEXIT_CRITICAL(&cache_lock);
            if (raced_handle != BLE_HS_CONN_HANDLE_NONE) {
                result = ble_gap_terminate(raced_handle, BLE_ERR_REM_USER_CONN_TERM);
            }
        }
    }
    return result == 0 ? ESP_OK : ESP_FAIL;
}

bool watch_ble_central_close(watch_ble_role_t role)
{
    std::lock_guard lock(operations);
    return !central_role(role) || watch_ble_role() != role || request_close(role);
}
#else
esp_err_t watch_ble_central_open(watch_ble_role_t) { return ESP_ERR_NOT_SUPPORTED; }
esp_err_t watch_ble_scan(watch_ble_role_t) { return ESP_ERR_NOT_SUPPORTED; }
esp_err_t watch_ble_connect(watch_ble_role_t, const char *) { return ESP_ERR_NOT_SUPPORTED; }
esp_err_t watch_ble_disconnect(watch_ble_role_t) { return ESP_ERR_NOT_SUPPORTED; }
bool watch_ble_central_close(watch_ble_role_t) { return true; }
watch_ble_snapshot_t watch_ble_snapshot(watch_ble_role_t) { return {}; }
#endif
