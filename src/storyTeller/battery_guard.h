#ifndef STORYTELLER_BATTERY_GUARD_H__
#define STORYTELLER_BATTERY_GUARD_H__

#include <stdbool.h>
#include <stddef.h>

typedef struct {
    long int startTime;
    long int lastCheckTime;
    int lowCount;
} BatteryGuard;

void battery_guard_init(BatteryGuard *guard);
bool battery_guard_step(BatteryGuard *guard, long int nowSec, bool sensorReady, int percentage, int threshold);
void battery_formatLabel(int percentage, char *out, size_t outSize, int *outClampedPct, bool *outIsCharging);

#endif // STORYTELLER_BATTERY_GUARD_H__
