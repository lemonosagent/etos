#pragma once

#include <stdbool.h>

bool recovery_screen_init(void);
bool recovery_touch_held(void);
bool recovery_screen_ready(void);
bool recovery_touch_ready(void);
typedef struct {
    const char *state;
    const char *name;
} recovery_slot_display_t;

void recovery_screen_draw(const recovery_slot_display_t slots[2], const char *message,
                          int progress, int selection, int preferred);
int recovery_screen_poll(void);

enum { RECOVERY_TOUCH_CONFIRM = 2 };
