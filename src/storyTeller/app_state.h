#ifndef STORYTELLER_APP_STATE_H__
#define STORYTELLER_APP_STATE_H__

#include <stdbool.h>

// Autosleep
void autosleep_init(int screenOnTime, int screenOffTime);
void autosleep_keepAwake(void);
void autosleep_lock(void);
void autosleep_unlock(int screenOnTime, int screenOffTime);
void autosleep_forceSleep(void);
bool autosleep_isSleepingTime(void);

// Battery
int app_battery_getPercentage(void);
bool app_battery_isCritical(int threshold);

// Brightness HUD
bool app_brightness_isShowed(void);
bool app_brightness_show(void);
int app_brightness_getCurrent(void);
bool app_brightness_up(void);
bool app_brightness_down(void);
bool app_brightness_checkDisplay(void);

// Volume HUD & cap
bool app_volume_isShowed(void);
bool app_volume_show(void);
int app_volume_getCurrent(void);
bool app_volume_up(void);
bool app_volume_down(void);
bool app_volume_checkDisplay(void);
bool app_volume_enforceCap(void);
int app_hud_consumeBarNudge(void);

// Child lock
bool applock_isLocked(void);
bool applock_isRecentlyUnlocked(void);
bool applock_isLockRecentlyChanged(void);
bool applock_isUnlocking(void);
float applock_getHoldProgress(void);
bool applock_startTimer(void);
bool applock_stopTimer(void);
bool applock_lock(void);
bool applock_unlock(void);
void applock_autoLockSilent(void);
void applock_autoUnlockIfAuto(void);
bool applock_checkLock(void);

#endif // STORYTELLER_APP_STATE_H__
