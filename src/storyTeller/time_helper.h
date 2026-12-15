#ifndef STORYTELLER_TIME_HELPER__
#define STORYTELLER_TIME_HELPER__

#include <stdbool.h>
#include <time.h>


long int get_time(void) {
    return (long int) time(0);
}

static unsigned long time_monotonicMs(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (unsigned long) ts.tv_sec * 1000UL + (unsigned long) (ts.tv_nsec / 1000000L);
}

static unsigned long time_lastTime = 0;

bool time_wait(void) {
    unsigned long currentTime = time_monotonicMs();
    if (time_lastTime == 0 || (currentTime - time_lastTime) > 50) {
        time_lastTime = currentTime;
        return true;
    }
    return false;
}

// Escalates seek step on rapid same-direction taps: +-10s -> +-30s (3+) -> +-60s (6+).
static int time_adaptiveSeekStep(int direction) {
    static unsigned long lastSeekMs = 0;
    static int lastSeekDir = 0;
    static int streak = 0;
    unsigned long nowMs = time_monotonicMs();
    if (direction == lastSeekDir && lastSeekMs != 0 && (nowMs - lastSeekMs) <= 2000UL) {
        streak++;
    } else {
        streak = 1;
        lastSeekDir = direction;
    }
    lastSeekMs = nowMs;
    int step = 10;
    if (streak >= 6) {
        step = 60;
    } else if (streak >= 3) {
        step = 30;
    }
    return direction * step;
}


#endif // STORYTELLER_TIME_HELPER__
