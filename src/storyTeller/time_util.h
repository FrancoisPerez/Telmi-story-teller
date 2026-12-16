#ifndef STORYTELLER_TIME_UTIL_H__
#define STORYTELLER_TIME_UTIL_H__

#include <stdbool.h>

long int get_time(void);
unsigned long time_monotonicMs(void);
bool time_wait(void);
int time_adaptiveSeekStep(int direction);

// Test helpers for deterministic unit testing.
void time_resetForTest(void);
void time_setMockMonotonicMs(unsigned long ms, bool enabled);

#endif // STORYTELLER_TIME_UTIL_H__
