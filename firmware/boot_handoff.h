#pragma once

#include "bootloader_common.h"

#include <stdint.h>
#include <string.h>

#define WATCH_BOOT_HANDOFF UINT32_C(0x45544f48)
#define WATCH_BOOT_RECOVERY UINT32_C(0x45544f52)
#define WATCH_BOOT_ONCE_A UINT32_C(0x45544f41)
#define WATCH_BOOT_ONCE_B UINT32_C(0x45544f42)
#define WATCH_BOOT_NVS_NAMESPACE "bootmgr"
#define WATCH_BOOT_NVS_RECOVERY "recovery"

static inline uint32_t watch_boot_request_read(void)
{
    uint32_t request;
    memcpy(&request, bootloader_common_get_rtc_retain_mem()->custom, sizeof(request));
    return request;
}

static inline void watch_boot_request_write(uint32_t request)
{
    memcpy(bootloader_common_get_rtc_retain_mem()->custom, &request, sizeof(request));
}
