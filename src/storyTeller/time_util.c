#include "time_util.h"

#include <time.h>

static bool time_mockEnabled = false;
static unsigned long time_mockMs = 0;

static unsigned long time_lastWaitMs = 0;
static unsigned long time_lastSeekMs = 0;
static int time_lastSeekDir = 0;
static int time_seekStreak = 0;

long int get_time(void) {
    return (long int) time(0);
}

unsigned long time_monotonicMs(void) {
    if (time_mockEnabled) {
        return time_mockMs;
    }
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (unsigned long) ts.tv_sec * 1000UL + (unsigned long) (ts.tv_nsec / 1000000L);
}

bool time_wait(void) {
    unsigned long currentTime = time_monotonicMs();
    if (time_lastWaitMs == 0 || (currentTime - time_lastWaitMs) > 50UL) {
        time_lastWaitMs = currentTime;
        return true;
    }
    return false;
}

int time_adaptiveSeekStep(int direction) {
    unsigned long nowMs = time_monotonicMs();
    if (direction == time_lastSeekDir && time_lastSeekMs != 0 && (nowMs - time_lastSeekMs) <= 2000UL) {
        time_seekStreak++;
    } else {
        time_seekStreak = 1;
        time_lastSeekDir = direction;
    }
    time_lastSeekMs = nowMs;
    int step = 10;
    if (time_seekStreak >= 6) {
        step = 60;
    } else if (time_seekStreak >= 3) {
        step = 30;
    }
    return direction * step;
}

void time_resetForTest(void) {
    time_mockEnabled = false;
    time_mockMs = 0;
    time_lastWaitMs = 0;
    time_lastSeekMs = 0;
    time_lastSeekDir = 0;
    time_seekStreak = 0;
}

void time_setMockMonotonicMs(unsigned long ms, bool enabled) {
    time_mockEnabled = enabled;
    time_mockMs = ms;
}
