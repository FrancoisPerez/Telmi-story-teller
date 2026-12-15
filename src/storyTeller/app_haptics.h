#ifndef STORYTELLER_APP_HAPTICS__
#define STORYTELLER_APP_HAPTICS__

#include <stdbool.h>
#include <unistd.h>

#include "system/rumble.h"
#include "utils/msleep.h"
#include "./app_parameters.h"

// Subtle tactile haptics via GPIO 48 (supported on Miyoo Mini 283, Plus 354, Flip 285).
static bool app_haptics_available = false;

void haptics_init(void) {
#ifdef PLATFORM_MIYOOMINI
    app_haptics_available = (access("/sys/class/gpio/export", W_OK) == 0);
#else
    app_haptics_available = false;
#endif
}

static void haptics_pulseMs(int durationMs) {
    if (!app_haptics_available || !parameters_getHapticFeedback() || durationMs <= 0) {
        return;
    }
    rumble(true);
    msleep(durationMs);
    rumble(false);
}

void haptics_tap(void) {
    haptics_pulseMs(25);
}

void haptics_confirm(void) {
    haptics_pulseMs(50);
}

#endif // STORYTELLER_APP_HAPTICS__
