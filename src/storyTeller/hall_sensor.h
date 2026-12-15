#ifndef STORYTELLER_HALL_SENSOR__
#define STORYTELLER_HALL_SENSOR__

#include <stdbool.h>
#include <stdio.h>
#include <time.h>
#include <unistd.h>

#include "system/device_model.h"
#include "./logs_helper.h"

// Miyoo Mini Flip (MIYOO285) magnetic lid Hall sensor (MH248: 0 = closed, 1 = open).
// Clean no-op on Miyoo Mini (283) and Miyoo Mini Plus (354).
#define HALL_SENSOR_PATH "/sys/devices/soc0/soc/soc:hall-mh248/hallvalue"
#define HALL_CHECK_INTERVAL_MS 250

#define HALL_EVENT_NONE 0
#define HALL_EVENT_CLOSED 1
#define HALL_EVENT_OPENED 2

static bool hall_available = false;
static int hall_last_state = 1; // default open
static long hall_last_check_ms = 0;

static long hall_nowMs(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (long) ts.tv_sec * 1000L + ts.tv_nsec / 1000000L;
}

static int hall_readState(void) {
    FILE *f = fopen(HALL_SENSOR_PATH, "r");
    if (!f) {
        return -1;
    }
    int val = -1;
    if (fscanf(f, "%d", &val) != 1) {
        val = -1;
    }
    fclose(f);
    return val;
}

void hall_init(void) {
    if (DEVICE_ID != MIYOO285) {
        hall_available = false;
        return;
    }
    hall_available = (access(HALL_SENSOR_PATH, R_OK) == 0);
    if (hall_available) {
        int val = hall_readState();
        if (val == 0 || val == 1) {
            hall_last_state = val;
        }
    }
    char msg[64];
    snprintf(msg, sizeof(msg), "hall init: available=%d state=%d", hall_available, hall_last_state);
    writeLog("hall", msg);
}

bool hall_isLidClosed(void) {
    return hall_available && hall_last_state == 0;
}

int hall_check(void) {
    if (!hall_available) {
        return HALL_EVENT_NONE;
    }
    long now_ms = hall_nowMs();
    if (now_ms - hall_last_check_ms < HALL_CHECK_INTERVAL_MS) {
        return HALL_EVENT_NONE;
    }
    hall_last_check_ms = now_ms;

    int current = hall_readState();
    if (current != 0 && current != 1) {
        return HALL_EVENT_NONE;
    }
    if (current != hall_last_state) {
        hall_last_state = current;
        writeLog("hall", current == 0 ? "lid closed" : "lid opened");
        return current == 0 ? HALL_EVENT_CLOSED : HALL_EVENT_OPENED;
    }
    return HALL_EVENT_NONE;
}

#endif // STORYTELLER_HALL_SENSOR__
