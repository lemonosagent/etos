#include "screen.h"
#include "boot_health_store.h"

#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "driver/usb_serial_jtag.h"
#include "esp_app_desc.h"
#include "esp_flash_partitions.h"
#include "esp_image_format.h"
#include "esp_littlefs.h"
#include "esp_log.h"
#include "esp_ota_ops.h"
#include "esp_partition.h"
#include "esp_system.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "nvs.h"
#include "nvs_flash.h"
#include "psa/crypto.h"

#define CHUNK_SIZE 4096
#define TRANSFER_TIMEOUT_MS 5000
#define SLOT_NAME_MAX 24

static const char *const TAG = "WatchBoot";

typedef struct {
    uint8_t image[32];
    char name[SLOT_NAME_MAX + 1];
} slot_name_t;

typedef struct {
    const esp_partition_t *partition;
    const char *state;
    esp_app_desc_t app;
    watch_boot_health_t health;
    char name[SLOT_NAME_MAX + 1];
    bool has_image;
    bool failed_trial;
    bool bootable;
    bool confirmed;
} slot_t;

static uint8_t buffer[CHUNK_SIZE];
static slot_t slots[2];
static const esp_partition_t *running;
static const esp_partition_t *selected;
static const esp_partition_t *storage;
static bool display_ready;
static int touch_selection = -1;
static bool shared_storage_fault;

static bool same_partition(const esp_partition_t *a, const esp_partition_t *b)
{
    return a && b && a->address == b->address;
}

static bool send_bytes(const void *data, size_t length)
{
    const uint8_t *bytes = data;
    while (length > 0) {
        const int sent = usb_serial_jtag_write_bytes(bytes, length, pdMS_TO_TICKS(TRANSFER_TIMEOUT_MS));
        if (sent <= 0) {
            return false;
        }
        bytes += sent;
        length -= sent;
    }
    return true;
}

static bool reply(const char *message)
{
    return send_bytes(message, strlen(message)) && send_bytes("\n", 1);
}

static bool receive_bytes(size_t length)
{
    size_t offset = 0;
    while (offset < length) {
        const int count = usb_serial_jtag_read_bytes(buffer + offset, length - offset,
                                                    pdMS_TO_TICKS(TRANSFER_TIMEOUT_MS));
        if (count <= 0) {
            return false;
        }
        offset += count;
    }
    return true;
}

static const char *failure_name(watch_boot_failure_t cause)
{
    switch (cause) {
    case WATCH_BOOT_FAILURE_TRIAL: return "TRIAL FAILED";
    case WATCH_BOOT_FAILURE_STARTUP: return "STARTUP ERROR";
    case WATCH_BOOT_FAILURE_STORAGE: return "STORAGE ERROR";
    case WATCH_BOOT_FAILURE_PANIC: return "CRASH LOOP";
    case WATCH_BOOT_FAILURE_WATCHDOG: return "WATCHDOG LOOP";
    default: return "BOOT FAILED";
    }
}

static void apply_slot_health(slot_t *slot)
{
    if (slot->health.failures >= WATCH_BOOT_FAILURE_LIMIT) {
        slot->state = failure_name((watch_boot_failure_t)slot->health.cause);
        slot->bootable = false;
        slot->confirmed = false;
    }
}

static const char *slot_name_key(const slot_t *slot)
{
    return slot == &slots[0] ? "name_a" : "name_b";
}

static bool valid_slot_name(const char *name)
{
    const size_t length = strlen(name);
    return length == 0 || (length <= SLOT_NAME_MAX && name[0] != ' ' && name[length - 1] != ' ' &&
           strspn(name, "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789 ._-") == length);
}

static void read_slot_name(slot_t *slot)
{
    nvs_handle_t store;
    if (nvs_open(WATCH_BOOT_NVS_NAMESPACE, NVS_READONLY, &store) != ESP_OK) return;
    slot_name_t saved;
    size_t size = sizeof(saved);
    const esp_err_t result = nvs_get_blob(store, slot_name_key(slot), &saved, &size);
    nvs_close(store);
    if (result == ESP_OK && size == sizeof(saved) &&
        memcmp(saved.image, slot->app.app_elf_sha256, sizeof(saved.image)) == 0 &&
        memchr(saved.name, '\0', sizeof(saved.name)) && valid_slot_name(saved.name)) {
        memcpy(slot->name, saved.name, sizeof(slot->name));
    }
}

static void inspect_slot(slot_t *slot)
{
    slot->bootable = false;
    slot->confirmed = false;
    slot->has_image = false;
    slot->failed_trial = false;
    slot->name[0] = '\0';
    memset(&slot->health, 0, sizeof(slot->health));
    slot->state = "MISSING";
    if (!slot->partition) {
        return;
    }
    uint8_t magic = 0;
    if (esp_partition_read(slot->partition, 0, &magic, sizeof(magic)) != ESP_OK) {
        slot->state = "READ ERROR";
        return;
    }
    if (magic == UINT8_MAX) {
        slot->state = "EMPTY";
        return;
    }
    const esp_partition_pos_t position = {
        .offset = slot->partition->address, .size = slot->partition->size,
    };
    esp_image_metadata_t image;
    if (esp_image_verify(ESP_IMAGE_VERIFY_SILENT, &position, &image) != ESP_OK ||
        esp_ota_get_partition_description(slot->partition, &slot->app) != ESP_OK) {
        slot->state = "DAMAGED";
        return;
    }
    if (same_partition(slot->partition, running)) {
        slot->state = "RECOVERY";
        return;
    }
    if (strncmp(slot->app.project_name, "watch", sizeof(slot->app.project_name)) != 0) {
        slot->state = "OTHER IMAGE";
        return;
    }

    slot->has_image = true;
    read_slot_name(slot);
    slot->health = watch_boot_health_read((int)(slot - slots), slot->app.app_elf_sha256);
    slot->bootable = true;
    esp_ota_img_states_t state;
    if (esp_ota_get_state_partition(slot->partition, &state) != ESP_OK || state == ESP_OTA_IMG_UNDEFINED) {
        slot->state = "INSTALLED";
    } else if (state == ESP_OTA_IMG_VALID) {
        slot->state = "CONFIRMED";
        slot->confirmed = true;
    } else if (state == ESP_OTA_IMG_NEW) {
        slot->state = "READY TO TRY";
    } else {
        slot->state = "TRIAL FAILED";
        slot->failed_trial = true;
        slot->bootable = false;
    }
    apply_slot_health(slot);
}

static void refresh_slots(void)
{
    selected = esp_ota_get_boot_partition();
    for (int i = 0; i < 2; i++) {
        inspect_slot(&slots[i]);
    }
}

static watch_boot_reset_t startup_reset_reason(void)
{
    switch (esp_reset_reason()) {
    case ESP_RST_PANIC:
    case ESP_RST_CPU_LOCKUP:
        return WATCH_BOOT_RESET_PANIC;
    case ESP_RST_INT_WDT:
    case ESP_RST_TASK_WDT:
    case ESP_RST_WDT:
        return WATCH_BOOT_RESET_WATCHDOG;
    default:
        return WATCH_BOOT_RESET_NORMAL;
    }
}

static void recover_boot_health(uint32_t marker)
{
    const watch_boot_reset_t reset = startup_reset_reason();
    for (int i = 0; i < 2; ++i) {
        slot_t *slot = &slots[i];
        if (!slot->has_image) continue;
        const bool changed = watch_boot_health_update(&slot->health, watch_boot_event_decode(marker, i),
                                                     reset, slot->failed_trial);
        if (changed && watch_boot_health_write(i, &slot->health) != ESP_OK) {
            ESP_LOGE(TAG, "Could not persist slot %c startup health", 'A' + i);
        }
        apply_slot_health(slot);
    }
}

static bool probe_shared_storage(void)
{
    if (!storage) return true;
    if (slots[0].health.cause != WATCH_BOOT_FAILURE_STORAGE &&
        slots[1].health.cause != WATCH_BOOT_FAILURE_STORAGE &&
        (slots[0].bootable || slots[1].bootable)) {
        return false;
    }
    const esp_vfs_littlefs_conf_t config = {
        .base_path = "/rescuefs", .partition_label = storage->label, .read_only = true,
    };
    const esp_err_t mounted = esp_vfs_littlefs_register(&config);
    if (mounted == ESP_OK) {
        esp_vfs_littlefs_unregister(storage->label);
    }
    return mounted == ESP_FAIL || mounted == ESP_ERR_NOT_FOUND;
}

static void short_image_id(const slot_t *slot, char text[9])
{
    const uint8_t *image = slot->app.app_elf_sha256;
    snprintf(text, 9, "%02X%02X%02X%02X", image[0], image[1], image[2], image[3]);
}

static void draw(const char *message, int progress)
{
    if (display_ready) {
        const int preferred = same_partition(selected, slots[0].partition) ? 0 :
                              same_partition(selected, slots[1].partition) ? 1 : -1;
        recovery_slot_display_t display[2];
        char identifiers[2][9];
        for (int i = 0; i < 2; ++i) {
            const slot_t *slot = &slots[i];
            short_image_id(slot, identifiers[i]);
            display[i] = (recovery_slot_display_t){
                .state = slot->state,
                .name = slot->has_image ? (slot->name[0] ? slot->name : identifiers[i]) : "",
            };
        }
        recovery_screen_draw(display, message, progress, touch_selection, preferred);
    }
}

static void status(void)
{
    char line[256];
    snprintf(line, sizeof(line),
             "OK RECOVERY/1 running=%s selected=%s display=%s touch=%s littlefs=%lu A=%s B=%s",
             running->label, selected ? selected->label : "none", recovery_screen_ready() ? "ok" : "unavailable",
             recovery_touch_ready() ? "ok" : "unavailable",
             (unsigned long)(storage ? storage->size : 0), slots[0].state, slots[1].state);
    reply(line);
    for (int i = 0; i < 2; i++) {
        if (slots[i].has_image || same_partition(slots[i].partition, running)) {
            snprintf(line, sizeof(line), "SLOT %c %.32s %.32s", 'A' + i,
                     slots[i].app.project_name, slots[i].app.version);
            reply(line);
        }
    }
    reply("END");
}

static void list_names(void)
{
    reply("OK NAMES");
    for (int i = 0; i < 2; ++i) {
        if (slots[i].has_image) {
            char id[9], line[sizeof("SLOT A IMAGE=12345678 NAME=") + SLOT_NAME_MAX];
            short_image_id(&slots[i], id);
            snprintf(line, sizeof(line), "SLOT %c IMAGE=%s NAME=%s", 'A' + i, id, slots[i].name);
            reply(line);
        }
    }
    reply("END");
}

static void rename_slot(int index, const char *name)
{
    slot_t *slot = &slots[index];
    if (!slot->has_image) {
        reply("ERR slot has no valid ETOS image to name");
        return;
    }
    if (!valid_slot_name(name)) {
        reply("ERR invalid name; use at most 24 ASCII letters, digits, spaces, dots, dashes or underscores");
        return;
    }
    if (strcmp(name, slot->name) != 0) {
        nvs_handle_t store;
        esp_err_t result = nvs_open(WATCH_BOOT_NVS_NAMESPACE, NVS_READWRITE, &store);
        if (result == ESP_OK) {
            slot_name_t saved = {0};
            memcpy(saved.image, slot->app.app_elf_sha256, sizeof(saved.image));
            strcpy(saved.name, name);
            result = nvs_set_blob(store, slot_name_key(slot), &saved, sizeof(saved));
            if (result == ESP_OK) result = nvs_commit(store);
            nvs_close(store);
        }
        if (result != ESP_OK) {
            reply("ERR could not save slot name");
            return;
        }
        strcpy(slot->name, name);
        draw(touch_selection == 0 ? "START SYSTEM A" : touch_selection == 1 ? "START SYSTEM B" :
             shared_storage_fault ? "SHARED STORAGE ERROR" : "CONNECT USB", -1);
    }
    reply("OK name saved");
}

static void health_status(void)
{
    reply(shared_storage_fault ? "OK HEALTH shared_storage_fault=yes" : "OK HEALTH shared_storage_fault=no");
    for (int i = 0; i < 2; ++i) {
        char line[96];
        snprintf(line, sizeof(line), "SLOT %c failures=%u last_fault=%s", 'A' + i,
                 (unsigned)slots[i].health.failures,
                 slots[i].health.failures ? failure_name((watch_boot_failure_t)slots[i].health.cause) : "none");
        reply(line);
    }
    reply("END");
}

static bool select_confirmed_slot(const esp_partition_t *target)
{
    const esp_partition_t *metadata = esp_partition_find_first(ESP_PARTITION_TYPE_DATA,
                                        ESP_PARTITION_SUBTYPE_DATA_OTA, NULL);
    if (!metadata || metadata->size != 2 * metadata->erase_size) {
        return false;
    }
    esp_ota_select_entry_t entries[2];
    for (int i = 0; i < 2; ++i) {
        if (esp_partition_read(metadata, i * metadata->erase_size, &entries[i], sizeof(entries[i])) != ESP_OK) {
            return false;
        }
    }
    const int active = bootloader_common_get_active_otadata(entries);
    if (active < 0 || entries[active].ota_seq >= UINT32_MAX - 2) {
        return false;
    }
    const uint32_t slot = target->subtype - ESP_PARTITION_SUBTYPE_APP_OTA_0;
    int replace = 1 - active;
    if (entries[active].ota_state != ESP_OTA_IMG_VALID &&
        bootloader_common_ota_select_valid(&entries[replace]) &&
        entries[replace].ota_state == ESP_OTA_IMG_VALID &&
        (entries[replace].ota_seq - 1) % 2 == slot) {
        // Retain the confirmed record when the active record belongs to a failed trial.
        replace = active;
    }
    esp_ota_select_entry_t next;
    memset(&next, 0xff, sizeof(next));
    next.ota_seq = entries[active].ota_seq + 1;
    if ((next.ota_seq - 1) % 2 != slot) {
        ++next.ota_seq;
    }
    next.ota_state = ESP_OTA_IMG_VALID;
    next.crc = bootloader_common_ota_select_crc(&next);
    const size_t offset = replace * metadata->erase_size;
    return esp_partition_erase_range(metadata, offset, metadata->erase_size) == ESP_OK &&
           esp_partition_write(metadata, offset, &next, sizeof(next)) == ESP_OK;
}

static bool select_slot(int index)
{
    inspect_slot(&slots[index]);
    if (!slots[index].bootable) {
        return false;
    }
    esp_ota_img_states_t state;
    if (esp_ota_get_state_partition(slots[index].partition, &state) == ESP_OK && state == ESP_OTA_IMG_VALID) {
        return select_confirmed_slot(slots[index].partition);
    }
    return esp_ota_set_boot_partition(slots[index].partition) == ESP_OK;
}

static void clear_recovery_request(void)
{
    nvs_handle_t store;
    if (nvs_open(WATCH_BOOT_NVS_NAMESPACE, NVS_READWRITE, &store) == ESP_OK) {
        if (nvs_erase_key(store, WATCH_BOOT_NVS_RECOVERY) == ESP_OK) {
            nvs_commit(store);
        }
        nvs_close(store);
    }
}

static void restart_into_system(uint32_t request)
{
    clear_recovery_request();
    draw("RESTARTING", -1);
    if (usb_serial_jtag_is_driver_installed()) {
        reply("OK rebooting");
        usb_serial_jtag_wait_tx_done(pdMS_TO_TICKS(150));
    }
    watch_boot_request_write(request);
    esp_restart();
}

static bool can_start_system(void)
{
    if (!shared_storage_fault) return true;
    touch_selection = -1;
    reply("ERR shared LittleFS cannot be mounted; backup is available via USB");
    draw("SHARED STORAGE ERROR", -1);
    return false;
}

static void boot_slot(int index)
{
    if (!can_start_system()) return;
    touch_selection = -1;
    inspect_slot(&slots[index]);
    if (!slots[index].bootable ||
        (!same_partition(slots[index].partition, selected) && !select_slot(index))) {
        reply("ERR slot is unavailable");
        draw("SLOT UNAVAILABLE", -1);
        return;
    }
    restart_into_system(WATCH_BOOT_HANDOFF);
}

static void boot_once(int index)
{
    if (!can_start_system()) return;
    esp_ota_img_states_t state;
    if (!slots[index].bootable || esp_ota_get_state_partition(slots[index].partition, &state) != ESP_OK ||
        state != ESP_OTA_IMG_VALID) {
        reply("ERR one-time boot requires a confirmed system");
        return;
    }
    touch_selection = -1;
    restart_into_system(index == 0 ? WATCH_BOOT_ONCE_A : WATCH_BOOT_ONCE_B);
}

static int slot_number(const char *name)
{
    if (strcmp(name, "A") == 0) {
        return 0;
    }
    return strcmp(name, "B") == 0 ? 1 : -1;
}

static bool parse_size(const char *text, size_t *size)
{
    if (!text[0] || strspn(text, "0123456789") != strlen(text)) {
        return false;
    }
    char *end;
    const unsigned long value = strtoul(text, &end, 10);
    if (*end || value == 0 || value > 32UL * 1024 * 1024) {
        return false;
    }
    *size = value;
    return true;
}

static bool correct_image_header(void)
{
    esp_image_header_t header;
    esp_app_desc_t description;
    memcpy(&header, buffer, sizeof(header));
    memcpy(&description, buffer + sizeof(header) + sizeof(esp_image_segment_header_t), sizeof(description));
    return header.magic == ESP_IMAGE_HEADER_MAGIC && header.chip_id == ESP_CHIP_ID_ESP32S3 &&
           description.magic_word == ESP_APP_DESC_MAGIC_WORD &&
           strncmp(description.project_name, "watch", sizeof(description.project_name)) == 0;
}

static bool verify_hash(psa_hash_operation_t *hash, const char *expected)
{
    unsigned char digest[32];
    size_t length;
    if (psa_hash_finish(hash, digest, sizeof(digest), &length) != PSA_SUCCESS || length != sizeof(digest)) {
        return false;
    }
    static const char hex[] = "0123456789abcdef";
    for (size_t i = 0; i < length; i++) {
        if (expected[i * 2] != hex[digest[i] >> 4] || expected[i * 2 + 1] != hex[digest[i] & 15]) {
            return false;
        }
    }
    return true;
}

static bool reset_updated_slot_health(const esp_partition_t *target)
{
    esp_app_desc_t app;
    if (esp_ota_get_partition_description(target, &app) != ESP_OK) return false;
    const int index = target->subtype - ESP_PARTITION_SUBTYPE_APP_OTA_0;
    watch_boot_health_t health = watch_boot_health_read(index, app.app_elf_sha256);
    if (!health.failures) return true;
    health.failures = 0;
    health.cause = WATCH_BOOT_FAILURE_NONE;
    return watch_boot_health_write(index, &health) == ESP_OK;
}

static const char *receive_image(const esp_partition_t *target, size_t size, const char *expected)
{
    esp_ota_handle_t update = 0;
    bool started = false;
    bool verified = false;
    psa_hash_operation_t hash = PSA_HASH_OPERATION_INIT;
    const char *error = "ERR integrity check failed";
    if (psa_hash_setup(&hash, PSA_ALG_SHA_256) != PSA_SUCCESS || !reply("READY 4096")) {
        goto finish;
    }
    int displayed_progress = -10;
    for (size_t offset = 0; offset < size;) {
        const size_t length = size - offset > sizeof(buffer) ? sizeof(buffer) : size - offset;
        if (!receive_bytes(length)) {
            error = "ERR USB transfer timed out";
            goto finish;
        }
        if (offset == 0) {
            if (!correct_image_header()) {
                error = "ERR expected a standalone ESP32-S3 ETOS app";
                goto finish;
            }
            if (esp_ota_begin(target, OTA_WITH_SEQUENTIAL_WRITES, &update) != ESP_OK) {
                error = "ERR could not prepare target slot";
                goto finish;
            }
            started = true;
        }
        if (psa_hash_update(&hash, buffer, length) != PSA_SUCCESS || esp_ota_write(update, buffer, length) != ESP_OK) {
            error = "ERR writing target slot failed";
            goto finish;
        }
        offset += length;
        const int progress = (int)(100 * offset / size);
        if (progress >= displayed_progress + 10) {
            draw("WRITING", progress);
            displayed_progress = progress;
        }
        if (offset < size && !reply("ACK")) {
            error = "ERR USB transfer stopped";
            goto finish;
        }
    }
    if (!verify_hash(&hash, expected)) {
        goto finish;
    }
    const esp_err_t result = esp_ota_end(update);
    update = 0;
    verified = result == ESP_OK;
    if (result != ESP_OK) {
        error = "ERR ESP-IDF rejected written image";
    } else if (!reset_updated_slot_health(target)) {
        error = "ERR could not clear the repaired slot's startup record";
    } else if (esp_ota_set_boot_partition(target) != ESP_OK) {
        error = "ERR could not set next boot";
    } else {
        error = NULL;
    }

finish:
    if (update) {
        esp_ota_abort(update);
    }
    if (started && !verified && esp_partition_erase_range(target, 0, target->erase_size) != ESP_OK) {
        error = "ERR could not invalidate incomplete image";
    }
    if (error != NULL) {
        // Drain any remaining buffered payload bytes so aborted binary data does not desync the text parser.
        uint8_t discard[256];
        while (usb_serial_jtag_read_bytes(discard, sizeof(discard), pdMS_TO_TICKS(50)) > 0) {}
    }
    psa_hash_abort(&hash);
    return error;
}

static void flash_slot(int index, size_t size, const char *expected)
{
    const slot_t *target = &slots[index];
    const slot_t *other = &slots[1 - index];
    if (!target->partition || same_partition(target->partition, running)) {
        reply("ERR cannot overwrite the running recovery slot");
        return;
    }
    if (size < CHUNK_SIZE || size > target->partition->size ||
        strlen(expected) != 64 || strspn(expected, "0123456789abcdef") != 64) {
        reply("ERR unsupported image size or SHA-256");
        return;
    }
    // Never overwrite the sole confirmed working system while the alternate slot is unconfirmed or unbootable.
    if (target->confirmed && !other->confirmed) {
        reply("ERR target is the only confirmed system");
        return;
    }
    // Protect the selected/only bootable slot unless it is an unconfirmed trial with a confirmed fallback.
    if (target->bootable && (!other->bootable || (same_partition(target->partition, selected) && !other->confirmed))) {
        reply("ERR target is the selected or only bootable system");
        return;
    }
    touch_selection = -1;
    draw("USB UPDATE", 0);
    const char *error = receive_image(target->partition, size, expected);
    refresh_slots();
    draw(error ? "UPDATE FAILED" : "UPDATE VERIFIED", error ? -1 : 100);
    reply(error ? error : "OK written and selected for trial boot");
}

static void backup_littlefs(size_t size)
{
    if (!storage || size > storage->size) {
        reply("ERR invalid LittleFS read size");
        return;
    }
    char line[40];
    snprintf(line, sizeof(line), "DATA %lu", (unsigned long)size);
    if (!reply(line)) {
        return;
    }
    for (size_t offset = 0; offset < size;) {
        const size_t length = size - offset > sizeof(buffer) ? sizeof(buffer) : size - offset;
        if (esp_partition_read(storage, offset, buffer, length) != ESP_OK || !send_bytes(buffer, length)) {
            return;
        }
        offset += length;
    }
    reply("OK backup complete");
}

static void dispatch(char *line)
{
    char *save;
    const char *verb = strtok_r(line, " ", &save);
    if (!verb) {
        return;
    }
    const char *arg = strtok_r(NULL, " ", &save);
    if (!arg && strcmp(verb, "status") == 0) {
        status();
    } else if (!arg && strcmp(verb, "names") == 0) {
        list_names();
    } else if (arg && strcmp(verb, "rename") == 0 && slot_number(arg) >= 0) {
        rename_slot(slot_number(arg), save ? save : "");
    } else if (!arg && strcmp(verb, "health") == 0) {
        health_status();
    } else if (arg && strcmp(verb, "once") == 0 && slot_number(arg) >= 0 && !strtok_r(NULL, " ", &save)) {
        boot_once(slot_number(arg));
    } else if (arg && strcmp(verb, "boot") == 0 && !strtok_r(NULL, " ", &save)) {
        if (strcmp(arg, "default") == 0) {
            boot_slot(same_partition(slots[1].partition, selected) ? 1 : 0);
        } else if (slot_number(arg) >= 0) {
            boot_slot(slot_number(arg));
        } else {
            reply("ERR usage: boot A|B|default");
        }
    } else if (arg && strcmp(verb, "flash") == 0) {
        int target = slot_number(arg);
        if (strcmp(arg, "auto") == 0) {
            if (slots[0].confirmed != slots[1].confirmed) {
                target = slots[0].confirmed ? 1 : 0;
            } else if (slots[0].bootable && slots[1].bootable) {
                target = same_partition(slots[1].partition, selected) ? 0 : 1;
            } else {
                target = slots[0].bootable ? 1 : 0;
            }
        }
        const char *length = strtok_r(NULL, " ", &save);
        const char *hash = strtok_r(NULL, " ", &save);
        size_t size;
        if (target >= 0 && length && hash && parse_size(length, &size) && !strtok_r(NULL, " ", &save)) {
            flash_slot(target, size, hash);
        } else {
            reply("ERR usage: flash A|B|auto SIZE SHA256");
        }
    } else if (arg && strcmp(verb, "backup") == 0) {
        size_t size;
        if (parse_size(arg, &size) && !strtok_r(NULL, " ", &save)) {
            backup_littlefs(size);
        } else {
            reply("ERR usage: backup SIZE");
        }
    } else {
        reply("ERR expected status, names, rename, health, boot, once, flash or backup");
    }
}

static bool has_recovery_request(void)
{
    const bool retained = watch_boot_request_read() == WATCH_BOOT_RECOVERY;
    esp_err_t nvs_err = nvs_flash_init();
    if (nvs_err == ESP_ERR_NVS_NO_FREE_PAGES || nvs_err == ESP_ERR_NVS_NEW_VERSION_FOUND) {
        ESP_LOGW(TAG, "Reinitializing NVS in recovery (%s)", esp_err_to_name(nvs_err));
        if (nvs_flash_erase() == ESP_OK) {
            nvs_err = nvs_flash_init();
        }
    }
    nvs_handle_t store;
    if (nvs_err != ESP_OK || nvs_open(WATCH_BOOT_NVS_NAMESPACE, NVS_READONLY, &store) != ESP_OK) {
        return retained;
    }
    uint8_t requested = 0;
    nvs_get_u8(store, WATCH_BOOT_NVS_RECOVERY, &requested);
    nvs_close(store);
    return retained || requested;
}

void app_main(void)
{
    const uint32_t marker = watch_boot_request_read();
    const bool stay_in_recovery = has_recovery_request();
    watch_boot_request_write(0);
    if (stay_in_recovery) {
        // One-shot request: clear NVS flag immediately so a power cycle returns to normal boot.
        clear_recovery_request();
    }
    running = esp_ota_get_running_partition();
    storage = esp_partition_find_first(ESP_PARTITION_TYPE_DATA, ESP_PARTITION_SUBTYPE_ANY, "littlefs_data");
    for (int i = 0; i < 2; i++) {
        slots[i].partition = esp_partition_find_first(ESP_PARTITION_TYPE_APP,
                            ESP_PARTITION_SUBTYPE_APP_OTA_0 + i, NULL);
    }
    refresh_slots();
    recover_boot_health(marker);
    shared_storage_fault = probe_shared_storage();

    if (running->subtype == ESP_PARTITION_SUBTYPE_APP_FACTORY && !stay_in_recovery &&
        !shared_storage_fault && !recovery_touch_held()) {
        const int preferred = same_partition(slots[1].partition, selected) ? 1 : 0;
        int next = slots[preferred].bootable ? preferred : 1 - preferred;
        if (slots[next].bootable &&
            (same_partition(slots[next].partition, selected) || select_slot(next))) {
            watch_boot_request_write(WATCH_BOOT_HANDOFF);
            esp_restart();
        }
    }

    psa_crypto_init();
    usb_serial_jtag_driver_config_t usb = {.tx_buffer_size = 8192, .rx_buffer_size = 8192};
    const bool usb_ready = usb_serial_jtag_driver_install(&usb) == ESP_OK;
    display_ready = recovery_screen_init();
    draw(shared_storage_fault ? "SHARED STORAGE ERROR" :
         usb_ready ? "CONNECT USB" : "USB UNAVAILABLE", -1);
    char line[128];
    size_t cursor = 0;
    bool overflow = false;
    for (;;) {
        uint8_t byte;
        if (usb_ready && usb_serial_jtag_read_bytes(&byte, 1, pdMS_TO_TICKS(30)) == 1) {
            if (byte == '\n') {
                line[cursor] = '\0';
                if (overflow) {
                    reply("ERR command too long");
                } else {
                    dispatch(line);
                }
                overflow = false;
                cursor = 0;
            } else if (byte != '\r') {
                if (cursor + 1 < sizeof(line)) {
                    line[cursor++] = byte;
                } else {
                    overflow = true;
                }
            }
        }
        if (!usb_ready) {
            vTaskDelay(pdMS_TO_TICKS(30));
        }
        if (display_ready) {
            const int tapped = recovery_screen_poll();
            if (tapped == RECOVERY_TOUCH_CONFIRM && touch_selection >= 0) {
                boot_slot(touch_selection);
            } else if (tapped == 0 || tapped == 1) {
                touch_selection = slots[tapped].bootable ? tapped : -1;
                draw(touch_selection < 0 ? "SLOT UNAVAILABLE" :
                     touch_selection == 0 ? "START SYSTEM A" : "START SYSTEM B", -1);
            }
        }
    }
}
