#include "app_state.h"
#include "app_parameters.h"
#include "battery_guard.h"
#include "hal_hw.h"
#include "time_util.h"

// --- Autosleep ---

static int autosleep_screenOnTime = 60;
static int autosleep_screenOffTime = 120;
static long int autosleep_time = 0;
static bool autosleep_locked = false;
static bool autosleep_forced = false;

void autosleep_keepAwake(void) {
    autosleep_time = get_time();
}

void autosleep_init(int screenOnTime, int screenOffTime) {
    autosleep_screenOnTime = screenOnTime;
    autosleep_screenOffTime = screenOffTime;
    autosleep_forced = false;
    autosleep_keepAwake();
}

void autosleep_lock(void) {
    autosleep_locked = true;
}

void autosleep_unlock(int screenOnTime, int screenOffTime) {
    autosleep_screenOnTime = screenOnTime;
    autosleep_screenOffTime = screenOffTime;
    autosleep_locked = false;
    autosleep_keepAwake();
}

void autosleep_forceSleep(void) {
    autosleep_locked = false;
    autosleep_forced = true;
}

bool autosleep_isSleepingTime(void) {
    if (autosleep_forced) {
        return true;
    }
    if (autosleep_locked) {
        return false;
    }
    int limit = hal_display_isEnabled() ? autosleep_screenOnTime : autosleep_screenOffTime;
    return (get_time() - autosleep_time) > limit;
}

// --- Battery ---

static int app_battery_percentage = 0;
static long int app_battery_percentageTime = 0;
static BatteryGuard app_battery_guard = {0, 0, 0};

int app_battery_getPercentage(void) {
    long int now = get_time();
    if (app_battery_percentageTime < now) {
        app_battery_percentageTime = now + 10;
        app_battery_percentage = hal_battery_getPercentage();
    }
    return app_battery_percentage;
}

bool app_battery_isCritical(int threshold) {
    return battery_guard_step(
        &app_battery_guard,
        get_time(),
        hal_battery_sensorReady(),
        app_battery_getPercentage(),
        threshold
    );
}

// --- Brightness ---

static long int app_brightness_showedTime = 0;
static bool app_brightness_showed = false;
static int app_hud_barNudgeDir = 0;

int app_hud_consumeBarNudge(void) {
    int dir = app_hud_barNudgeDir;
    app_hud_barNudgeDir = 0;
    return dir;
}

bool app_brightness_isShowed(void) { return app_brightness_showed; }

bool app_brightness_show(void) {
    app_brightness_showedTime = get_time() + 2;
    app_brightness_showed = true;
    return true;
}

int app_brightness_getCurrent(void) { return hal_settings_getBrightness(); }

bool app_brightness_up(void) {
    int before = app_brightness_getCurrent();
    hal_settings_setBrightness(parameters_getScreenBrightnessValidation(before + 1), true, false);
    if (app_brightness_getCurrent() <= before) {
        app_hud_barNudgeDir = -1;
        hal_haptics_tap();
    }
    return app_brightness_show();
}

bool app_brightness_down(void) {
    int before = app_brightness_getCurrent();
    hal_settings_setBrightness(before - 1, true, false);
    if (app_brightness_getCurrent() >= before) {
        app_hud_barNudgeDir = 1;
        hal_haptics_tap();
    }
    return app_brightness_show();
}

bool app_brightness_checkDisplay(void) {
    if (app_brightness_showed && app_brightness_showedTime <= get_time()) {
        app_brightness_showed = false;
        return true;
    }
    return false;
}

// --- Volume ---

static long int app_volume_showedTime = 0;
static bool app_volume_showed = false;

bool app_volume_isShowed(void) { return app_volume_showed; }

bool app_volume_show(void) {
    app_volume_showedTime = get_time() + 2;
    app_volume_showed = true;
    return true;
}

int app_volume_getCurrent(void) { return hal_settings_getVolume(); }

bool app_volume_up(void) {
    int before = app_volume_getCurrent();
    hal_settings_setVolume(parameters_getAudioVolumeValidation(before + 1), true);
    if (app_volume_getCurrent() <= before) {
        app_hud_barNudgeDir = -1;
        hal_haptics_tap();
    }
    return app_volume_show();
}

bool app_volume_down(void) {
    int before = app_volume_getCurrent();
    hal_settings_setVolume(before - 1, true);
    if (app_volume_getCurrent() >= before) {
        app_hud_barNudgeDir = 1;
        hal_haptics_tap();
    }
    return app_volume_show();
}

bool app_volume_checkDisplay(void) {
    if (app_volume_showed && app_volume_showedTime <= get_time()) {
        app_volume_showed = false;
        return true;
    }
    return false;
}

bool app_volume_enforceCap(void) {
    int cap = parameters_getAudioVolumeMax();
    if (app_volume_getCurrent() > cap) {
        hal_settings_setVolume(cap, true);
        return true;
    }
    return false;
}

// --- Child Lock ---

static bool app_lock_IsLocked = false;
static bool app_lock_IsRecentlyUnlocked = false;
static bool app_lock_autoEngaged = false;
static unsigned long app_lock_TimerMs = 0;
static long app_lock_ChangedTimer = 0;

#define APPLOCK_HOLD_DEADZONE_MS 220UL
#define APPLOCK_HOLD_DURATION_MS 2500UL

bool applock_isLocked(void) { return app_lock_IsLocked; }
bool applock_isRecentlyUnlocked(void) { return app_lock_IsRecentlyUnlocked; }
bool applock_isLockRecentlyChanged(void) { return app_lock_ChangedTimer != 0; }
bool applock_isUnlocking(void) { return app_lock_IsLocked && app_lock_TimerMs != 0; }

float applock_getHoldProgress(void) {
    if (app_lock_TimerMs == 0) return 0.0f;
    unsigned long elapsed = time_monotonicMs() - app_lock_TimerMs;
    if (elapsed < APPLOCK_HOLD_DEADZONE_MS) return 0.0f;
    float prog = (float) (elapsed - APPLOCK_HOLD_DEADZONE_MS) / (float) (APPLOCK_HOLD_DURATION_MS - APPLOCK_HOLD_DEADZONE_MS);
    if (prog < 0.0f) prog = 0.0f;
    if (prog > 1.0f) prog = 1.0f;
    return prog;
}

bool applock_startTimer(void) {
    app_lock_TimerMs = time_monotonicMs();
    if (app_lock_TimerMs == 0) app_lock_TimerMs = 1;
    return app_lock_IsLocked;
}

bool applock_stopTimer(void) {
    app_lock_TimerMs = 0;
    return app_lock_IsLocked;
}

bool applock_lock(void) {
    applock_stopTimer();
    app_lock_IsLocked = true;
    app_lock_autoEngaged = false;
    app_lock_ChangedTimer = get_time();
    hal_haptics_confirm();
    return true;
}

bool applock_unlock(void) {
    app_lock_IsLocked = false;
    app_lock_autoEngaged = false;
    applock_stopTimer();
    app_lock_IsRecentlyUnlocked = true;
    app_lock_ChangedTimer = get_time();
    hal_haptics_confirm();
    return true;
}

void applock_autoLockSilent(void) {
    if (!app_lock_IsLocked) {
        app_lock_IsLocked = true;
        app_lock_autoEngaged = true;
        app_lock_TimerMs = 0;
        app_lock_ChangedTimer = 0;
        app_lock_IsRecentlyUnlocked = false;
    }
}

void applock_autoUnlockIfAuto(void) {
    if (app_lock_IsLocked && app_lock_autoEngaged) {
        app_lock_IsLocked = false;
        app_lock_autoEngaged = false;
        app_lock_TimerMs = 0;
        app_lock_ChangedTimer = 0;
        app_lock_IsRecentlyUnlocked = false;
    }
}

bool applock_checkLock(void) {
    if (app_lock_TimerMs != 0 && (time_monotonicMs() - app_lock_TimerMs) >= APPLOCK_HOLD_DURATION_MS) {
        return app_lock_IsLocked ? applock_unlock() : applock_lock();
    }
    long now = get_time();
    if (app_lock_ChangedTimer != 0 && (now - app_lock_ChangedTimer) > 2) {
        app_lock_ChangedTimer = 0;
        app_lock_IsRecentlyUnlocked = false;
        return true;
    }
    return false;
}
