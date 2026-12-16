#include "battery_guard.h"

#include <stdio.h>
#include <string.h>

void battery_guard_init(BatteryGuard *guard) {
    if (guard == NULL) {
        return;
    }
    guard->startTime = 0;
    guard->lastCheckTime = 0;
    guard->lowCount = 0;
}

bool battery_guard_step(BatteryGuard *guard, long int nowSec, bool sensorReady, int percentage, int threshold) {
    if (guard == NULL || threshold <= 0) {
        return false;
    }
    if (guard->startTime == 0) {
        guard->startTime = nowSec;
        return false;
    }
    if (nowSec - guard->startTime < 30) {
        return false;
    }
    if (nowSec - guard->lastCheckTime < 10) {
        return false;
    }
    guard->lastCheckTime = nowSec;

    if (!sensorReady) {
        guard->lowCount = 0;
        return false;
    }
    if (percentage >= 500 || percentage > threshold) {
        guard->lowCount = 0;
        return false;
    }
    guard->lowCount++;
    return guard->lowCount >= 3;
}

void battery_formatLabel(int percentage, char *out, size_t outSize, int *outClampedPct, bool *outIsCharging) {
    bool charging = (percentage >= 500);
    if (outIsCharging != NULL) {
        *outIsCharging = charging;
    }
    if (charging) {
        if (outClampedPct != NULL) *outClampedPct = 100;
        if (out != NULL && outSize > 0) snprintf(out, outSize, "CHG");
        return;
    }
    if (percentage < 0) percentage = 0;
    if (percentage > 100) percentage = 100;
    if (outClampedPct != NULL) {
        *outClampedPct = percentage;
    }
    if (out != NULL && outSize > 0) {
        snprintf(out, outSize, "%i%%", percentage);
    }
}
