#include "boot_handoff.h"
#include "boot_health.h"
#include "bootloader_flash_priv.h"
#include "bootloader_utility.h"
#include "esp_app_desc.h"
#include "esp_app_format.h"
#include "esp_flash_partitions.h"

int __real_bootloader_utility_get_selected_boot_partition(const bootloader_state_t *state);

static int record_system_start(const bootloader_state_t *state, int slot)
{
    // The custom descriptor follows esp_app_desc_t in the image's first segment.
    const size_t offset = sizeof(esp_image_header_t) + sizeof(esp_image_segment_header_t) + sizeof(esp_app_desc_t);
    uint32_t descriptor = 0;
    if (slot >= 0 && slot < 2 && state->ota[slot].size >= offset + sizeof(descriptor) &&
        bootloader_flash_read(state->ota[slot].offset + offset, &descriptor, sizeof(descriptor), true) == ESP_OK &&
        descriptor == WATCH_BOOT_HEALTH_DESCRIPTOR) {
        watch_boot_request_write(watch_boot_event_encode(slot, WATCH_BOOT_EVENT_STARTED));
    }
    return slot;
}

int __wrap_bootloader_utility_get_selected_boot_partition(const bootloader_state_t *state)
{
    const uint32_t request = watch_boot_request_read();
    if (request == WATCH_BOOT_ONCE_A || request == WATCH_BOOT_ONCE_B) {
        watch_boot_request_write(0);
        return record_system_start(state, request == WATCH_BOOT_ONCE_A ? 0 : 1);
    }
    if (request == WATCH_BOOT_HANDOFF) {
        watch_boot_request_write(0);
        return record_system_start(state, __real_bootloader_utility_get_selected_boot_partition(state));
    }
    // The factory app owns the rescue UI. A handoff reboot runs the regular IDF
    // selector exactly once, including the SDK's pending-verification transition.
    return FACTORY_INDEX;
}
