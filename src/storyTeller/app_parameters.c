#include "app_parameters.h"
#include "atomic_file.h"
#include "hal_paths.h"

#include <strings.h>
#include <sys/stat.h>

#include "utils/json.h"

static double app_parameters_audioVolumeStartup = 0.3;
static double app_parameters_audioVolumeMax = 0.6;
static double app_parameters_audioVolumeMaxNightMode = -1.0;
static bool app_parameters_nightModeActive = false;
static double app_parameters_audioVolumeMaxHeadphones = -1.0;
static bool app_parameters_headphoneConnected = false;
static double app_parameters_systemAudioVolumeMax = 25.0;
static double app_parameters_screenBrightnessStartup = 0.3;
static double app_parameters_screenBrightnessMax = 0.6;
static double app_parameters_systemScreenBrightnessMax = 10.0;
static int app_parameters_screenOnInactivityTime = 120;
static int app_parameters_screenOffInactivityTime = 300;
static int app_parameters_musicInactivityTime = 3600;
static bool app_parameters_storyDisplayTiles = false;
static bool app_parameters_storyDisableNightMode = false;
static bool app_parameters_storyDisableTimeline = false;
static bool app_parameters_musicDisableRepeatModes = false;
static int app_parameters_storySleepTimerMinutes = 0;
static int app_parameters_musicSleepTimerMinutes = 0;
static int app_parameters_sleepFadeSeconds = 30;
static bool app_parameters_sleepTimerFinishEpisode = true;
static bool app_parameters_autoOpenStories = false;
static bool app_parameters_autoLockDuringPlayback = false;
static bool app_parameters_storyAutoNextEpisode = false;
static int app_parameters_storyResumeRewindSeconds = 5;
static int app_parameters_lowBatteryShutdownPercent = 3;
static HapticMode app_parameters_hapticMode = HAPTIC_CONFIRM_ONLY;
static int app_parameters_audioAutoPlayLimit = 2;
static bool app_parameters_audioLoudnessBoost = false;
static bool app_parameters_audioAutoLevel = true;
static bool app_parameters_nightModeWarmAudio = true;
static bool app_parameters_nightModeRememberPlaylist = false;
static bool app_parameters_uiAnimations = true;
static UiLanguage app_parameters_language = UI_LANG_FR;
static char app_parameters_loadedPath[512] = "";

void parameters_resetDefaults(void) {
    app_parameters_audioVolumeStartup = 0.3;
    app_parameters_audioVolumeMax = 0.6;
    app_parameters_audioVolumeMaxNightMode = -1.0;
    app_parameters_nightModeActive = false;
    app_parameters_audioVolumeMaxHeadphones = -1.0;
    app_parameters_headphoneConnected = false;
    app_parameters_systemAudioVolumeMax = 25.0;
    app_parameters_screenBrightnessStartup = 0.3;
    app_parameters_screenBrightnessMax = 0.6;
    app_parameters_systemScreenBrightnessMax = 10.0;
    app_parameters_screenOnInactivityTime = 120;
    app_parameters_screenOffInactivityTime = 300;
    app_parameters_musicInactivityTime = 3600;
    app_parameters_storyDisplayTiles = false;
    app_parameters_storyDisableNightMode = false;
    app_parameters_storyDisableTimeline = false;
    app_parameters_musicDisableRepeatModes = false;
    app_parameters_storySleepTimerMinutes = 0;
    app_parameters_musicSleepTimerMinutes = 0;
    app_parameters_sleepFadeSeconds = 30;
    app_parameters_sleepTimerFinishEpisode = true;
    app_parameters_autoOpenStories = false;
    app_parameters_autoLockDuringPlayback = false;
    app_parameters_storyAutoNextEpisode = false;
    app_parameters_storyResumeRewindSeconds = 5;
    app_parameters_lowBatteryShutdownPercent = 3;
    app_parameters_hapticMode = HAPTIC_CONFIRM_ONLY;
    app_parameters_audioAutoPlayLimit = 2;
    app_parameters_audioLoudnessBoost = false;
    app_parameters_audioAutoLevel = true;
    app_parameters_nightModeWarmAudio = true;
    app_parameters_nightModeRememberPlaylist = false;
    app_parameters_uiAnimations = true;
    app_parameters_language = UI_LANG_FR;
    app_parameters_loadedPath[0] = '\0';
}

void parameters_setNightModeActive(bool active) {
    app_parameters_nightModeActive = active;
}

bool parameters_isNightModeActive(void) {
    return app_parameters_nightModeActive;
}

void parameters_setHeadphoneConnected(bool connected) {
    app_parameters_headphoneConnected = connected;
}

bool parameters_isHeadphoneConnected(void) {
    return app_parameters_headphoneConnected;
}

int parameters_getAudioVolumeStartup(void) {
    return (int) (app_parameters_audioVolumeStartup * app_parameters_systemAudioVolumeMax + 0.5);
}

int parameters_getAudioVolumeMax(void) {
    double cap = app_parameters_audioVolumeMax;
    if (app_parameters_nightModeActive &&
        app_parameters_audioVolumeMaxNightMode >= 0.0 &&
        app_parameters_audioVolumeMaxNightMode < cap) {
        cap = app_parameters_audioVolumeMaxNightMode;
    }
    if (app_parameters_headphoneConnected &&
        app_parameters_audioVolumeMaxHeadphones > 0.0 &&
        app_parameters_audioVolumeMaxHeadphones < cap) {
        cap = app_parameters_audioVolumeMaxHeadphones;
    }
    return (int) (cap * app_parameters_systemAudioVolumeMax + 0.5);
}

int parameters_getSystemAudioVolumeMax(void) {
    return (int) app_parameters_systemAudioVolumeMax;
}

int parameters_getAudioVolumeValidation(int audioVolume) {
    int maxVol = parameters_getAudioVolumeMax();
    return audioVolume > maxVol ? maxVol : audioVolume;
}

static double parameters_clampVolumeRatio(double v) {
    if (v < 0.05) return 0.05;
    if (v > 1.0) return 1.0;
    return v;
}

void parameters_setAudioVolumeStartup(double v) {
    double clamped = parameters_clampVolumeRatio(v);
    if (clamped > app_parameters_audioVolumeMax) {
        clamped = app_parameters_audioVolumeMax;
    }
    app_parameters_audioVolumeStartup = clamped;
}

void parameters_setAudioVolumeMax(double v) {
    app_parameters_audioVolumeMax = parameters_clampVolumeRatio(v);
    if (app_parameters_audioVolumeStartup > app_parameters_audioVolumeMax) {
        app_parameters_audioVolumeStartup = app_parameters_audioVolumeMax;
    }
}

int parameters_getScreenBrightnessStartup(void) {
    return (int) (app_parameters_screenBrightnessStartup * app_parameters_systemScreenBrightnessMax + 0.5);
}

int parameters_getScreenBrightnessMax(void) {
    return (int) (app_parameters_screenBrightnessMax * app_parameters_systemScreenBrightnessMax + 0.5);
}

int parameters_getSystemScreenBrightnessMax(void) {
    return (int) app_parameters_systemScreenBrightnessMax;
}

int parameters_getScreenBrightnessValidation(int brightness) {
    int maxBr = parameters_getScreenBrightnessMax();
    return brightness > maxBr ? maxBr : brightness;
}

int parameters_getScreenOnInactivityTime(void) { return app_parameters_screenOnInactivityTime; }
int parameters_getScreenOffInactivityTime(void) { return app_parameters_screenOffInactivityTime; }
int parameters_getMusicInactivityTime(void) { return app_parameters_musicInactivityTime; }
void parameters_setScreenOnInactivityTime(int sec) {
    app_parameters_screenOnInactivityTime = (sec < 0) ? 0 : sec;
}
void parameters_setScreenOffInactivityTime(int sec) {
    app_parameters_screenOffInactivityTime = (sec < 0) ? 0 : sec;
}
bool parameters_getStoryDisplayNine(void) { return app_parameters_storyDisplayTiles; }
bool parameters_getStoryDisableNightMode(void) { return app_parameters_storyDisableNightMode; }
bool parameters_getStoryDisableTimeline(void) { return app_parameters_storyDisableTimeline; }
bool parameters_getMusicDisableRepeatModes(void) { return app_parameters_musicDisableRepeatModes; }
int parameters_getStorySleepTimerMinutes(void) { return app_parameters_storySleepTimerMinutes; }
int parameters_getMusicSleepTimerMinutes(void) { return app_parameters_musicSleepTimerMinutes; }
int parameters_getSleepFadeSeconds(void) { return app_parameters_sleepFadeSeconds; }
bool parameters_getSleepTimerFinishEpisode(void) { return app_parameters_sleepTimerFinishEpisode; }
bool parameters_getAutoOpenStories(void) { return app_parameters_autoOpenStories; }
bool parameters_getAutoLockDuringPlayback(void) { return app_parameters_autoLockDuringPlayback; }
bool parameters_getStoryAutoNextEpisode(void) { return app_parameters_storyAutoNextEpisode; }
int parameters_getStoryResumeRewindSeconds(void) { return app_parameters_storyResumeRewindSeconds; }
int parameters_getLowBatteryShutdownPercent(void) { return app_parameters_lowBatteryShutdownPercent; }
bool parameters_getHapticFeedback(void) { return app_parameters_hapticMode != HAPTIC_OFF; }
HapticMode parameters_getHapticMode(void) { return app_parameters_hapticMode; }
void parameters_setHapticMode(HapticMode mode) {
    if ((int) mode <= (int) HAPTIC_OFF) {
        app_parameters_hapticMode = HAPTIC_OFF;
    } else if ((int) mode >= (int) HAPTIC_FULL) {
        app_parameters_hapticMode = HAPTIC_FULL;
    } else {
        app_parameters_hapticMode = HAPTIC_CONFIRM_ONLY;
    }
}
int parameters_getAutoPlayLimit(void) { return app_parameters_audioAutoPlayLimit; }
void parameters_setAutoPlayLimit(int limit) {
    app_parameters_audioAutoPlayLimit = (limit < -1) ? -1 : limit;
}
bool parameters_getAudioLoudnessBoost(void) { return app_parameters_audioLoudnessBoost; }
bool parameters_getAudioAutoLevel(void) { return app_parameters_audioAutoLevel; }
void parameters_setAudioAutoLevel(bool enabled) { app_parameters_audioAutoLevel = enabled; }
bool parameters_getNightModeWarmAudio(void) { return app_parameters_nightModeWarmAudio; }
void parameters_setNightModeWarmAudio(bool enabled) { app_parameters_nightModeWarmAudio = enabled; }
bool parameters_getNightModeRememberPlaylist(void) { return app_parameters_nightModeRememberPlaylist; }
bool parameters_getUiAnimations(void) { return app_parameters_uiAnimations; }
UiLanguage parameters_getLanguage(void) { return app_parameters_language; }
void parameters_setLanguage(UiLanguage lang) {
    app_parameters_language = (lang == UI_LANG_EN) ? UI_LANG_EN : UI_LANG_FR;
}

static void parameters_readBool(cJSON *parameters, const char *key, bool *dest) {
    cJSON *item = cJSON_GetObjectItem(parameters, key);
    if (item != NULL && !cJSON_IsNull(item)) {
        json_getBool(parameters, key, dest);
    }
}

static void parameters_readHapticMode(cJSON *parameters, const char *key, HapticMode *dest) {
    cJSON *item = cJSON_GetObjectItem(parameters, key);
    if (item == NULL || cJSON_IsNull(item)) {
        return;
    }
    if (cJSON_IsBool(item)) {
        *dest = cJSON_IsTrue(item) ? HAPTIC_FULL : HAPTIC_OFF;
    } else if (cJSON_IsString(item)) {
        const char *val = cJSON_GetStringValue(item);
        if (val != NULL) {
            if (strcasecmp(val, "off") == 0) {
                *dest = HAPTIC_OFF;
            } else if (strcasecmp(val, "confirm") == 0 || strcasecmp(val, "confirm_only") == 0) {
                *dest = HAPTIC_CONFIRM_ONLY;
            } else if (strcasecmp(val, "full") == 0) {
                *dest = HAPTIC_FULL;
            }
        }
    } else if (cJSON_IsNumber(item)) {
        int v = (int) cJSON_GetNumberValue(item);
        if (v <= 0) {
            *dest = HAPTIC_OFF;
        } else if (v >= 2) {
            *dest = HAPTIC_FULL;
        } else {
            *dest = HAPTIC_CONFIRM_ONLY;
        }
    }
}

static const char *parameters_hapticModeToString(HapticMode mode) {
    switch (mode) {
        case HAPTIC_OFF: return "off";
        case HAPTIC_FULL: return "full";
        case HAPTIC_CONFIRM_ONLY:
        default: return "confirm";
    }
}

static void parameters_readLanguage(cJSON *parameters, const char *key, UiLanguage *dest) {
    cJSON *item = cJSON_GetObjectItem(parameters, key);
    if (item == NULL || !cJSON_IsString(item)) {
        return;
    }
    const char *val = cJSON_GetStringValue(item);
    if (val != NULL) {
        if (strcasecmp(val, "en") == 0) {
            *dest = UI_LANG_EN;
        } else if (strcasecmp(val, "fr") == 0) {
            *dest = UI_LANG_FR;
        }
    }
}

static const char *parameters_languageToString(UiLanguage lang) {
    return (lang == UI_LANG_EN) ? "en" : "fr";
}

static void parameters_jsonSetItem(cJSON *root, const char *key, cJSON *item) {
    if (root == NULL || key == NULL || item == NULL) {
        if (item != NULL) cJSON_Delete(item);
        return;
    }
    if (cJSON_GetObjectItemCaseSensitive(root, key) != NULL) {
        cJSON_ReplaceItemInObjectCaseSensitive(root, key, item);
    } else {
        cJSON_AddItemToObject(root, key, item);
    }
}

void parameters_initFromPath(const char *path) {
    if (path != NULL && path[0] != '\0') {
        snprintf(app_parameters_loadedPath, sizeof(app_parameters_loadedPath), "%s", path);
    }
    cJSON *parameters = json_load(path);
    if (parameters != NULL) {
        json_getDouble(parameters, "audioVolumeStartup", &app_parameters_audioVolumeStartup);
        json_getDouble(parameters, "audioVolumeMax", &app_parameters_audioVolumeMax);
        json_getDouble(parameters, "audioVolumeMaxNightMode", &app_parameters_audioVolumeMaxNightMode);
        json_getDouble(parameters, "audioVolumeMaxHeadphones", &app_parameters_audioVolumeMaxHeadphones);
        json_getDouble(parameters, "screenBrightnessStartup", &app_parameters_screenBrightnessStartup);
        json_getDouble(parameters, "screenBrightnessMax", &app_parameters_screenBrightnessMax);
        json_getInt(parameters, "screenOnInactivityTime", &app_parameters_screenOnInactivityTime);
        json_getInt(parameters, "screenOffInactivityTime", &app_parameters_screenOffInactivityTime);
        json_getInt(parameters, "musicInactivityTime", &app_parameters_musicInactivityTime);
        parameters_readBool(parameters, "storyDisplayTiles", &app_parameters_storyDisplayTiles);
        parameters_readBool(parameters, "storyDisableNightMode", &app_parameters_storyDisableNightMode);
        parameters_readBool(parameters, "storyDisableTimeline", &app_parameters_storyDisableTimeline);
        parameters_readBool(parameters, "musicDisableRepeatModes", &app_parameters_musicDisableRepeatModes);

        json_getInt(parameters, "storySleepTimerMinutes", &app_parameters_storySleepTimerMinutes);
        if (app_parameters_storySleepTimerMinutes < 0) app_parameters_storySleepTimerMinutes = 0;

        json_getInt(parameters, "musicSleepTimerMinutes", &app_parameters_musicSleepTimerMinutes);
        if (app_parameters_musicSleepTimerMinutes < 0) app_parameters_musicSleepTimerMinutes = 0;

        json_getInt(parameters, "sleepFadeSeconds", &app_parameters_sleepFadeSeconds);
        if (app_parameters_sleepFadeSeconds < 0) app_parameters_sleepFadeSeconds = 0;

        parameters_readBool(parameters, "sleepTimerFinishEpisode", &app_parameters_sleepTimerFinishEpisode);
        parameters_readBool(parameters, "autoOpenStories", &app_parameters_autoOpenStories);
        parameters_readBool(parameters, "autoLockDuringPlayback", &app_parameters_autoLockDuringPlayback);
        parameters_readBool(parameters, "storyAutoNextEpisode", &app_parameters_storyAutoNextEpisode);

        json_getInt(parameters, "storyResumeRewindSeconds", &app_parameters_storyResumeRewindSeconds);
        if (app_parameters_storyResumeRewindSeconds < 0) app_parameters_storyResumeRewindSeconds = 0;
        else if (app_parameters_storyResumeRewindSeconds > 60) app_parameters_storyResumeRewindSeconds = 60;

        json_getInt(parameters, "lowBatteryShutdownPercent", &app_parameters_lowBatteryShutdownPercent);
        if (app_parameters_lowBatteryShutdownPercent < 0) app_parameters_lowBatteryShutdownPercent = 0;
        else if (app_parameters_lowBatteryShutdownPercent > 20) app_parameters_lowBatteryShutdownPercent = 20;

        parameters_readHapticMode(parameters, "hapticFeedback", &app_parameters_hapticMode);

        int autoPlayLimit = app_parameters_audioAutoPlayLimit;
        if (json_getInt(parameters, "audioAutoPlayLimit", &autoPlayLimit)) {
            parameters_setAutoPlayLimit(autoPlayLimit);
        }

        parameters_readBool(parameters, "audioLoudnessBoost", &app_parameters_audioLoudnessBoost);
        parameters_readBool(parameters, "audioAutoLevel", &app_parameters_audioAutoLevel);
        parameters_readBool(parameters, "nightModeWarmAudio", &app_parameters_nightModeWarmAudio);
        parameters_readBool(parameters, "nightModeRememberPlaylist", &app_parameters_nightModeRememberPlaylist);
        parameters_readBool(parameters, "uiAnimations", &app_parameters_uiAnimations);
        parameters_readLanguage(parameters, "language", &app_parameters_language);
        cJSON_Delete(parameters);
    }
}

void parameters_init(void) {
    char path[512];
    hal_path(path, sizeof(path), "Saves/.parameters");
    parameters_initFromPath(path);
}

bool parameters_saveToPath(const char *path) {
    if (path == NULL || path[0] == '\0') {
        return false;
    }

    cJSON *root = json_load(path);
    if (root == NULL || !cJSON_IsObject(root)) {
        if (root != NULL) {
            cJSON_Delete(root);
        }
        root = cJSON_CreateObject();
        if (root == NULL) {
            return false;
        }
    }

    parameters_jsonSetItem(root, "audioVolumeStartup", cJSON_CreateNumber(app_parameters_audioVolumeStartup));
    parameters_jsonSetItem(root, "audioVolumeMax", cJSON_CreateNumber(app_parameters_audioVolumeMax));
    parameters_jsonSetItem(root, "screenOnInactivityTime", cJSON_CreateNumber(app_parameters_screenOnInactivityTime));
    parameters_jsonSetItem(root, "screenOffInactivityTime", cJSON_CreateNumber(app_parameters_screenOffInactivityTime));
    parameters_jsonSetItem(root, "audioAutoLevel", cJSON_CreateBool(app_parameters_audioAutoLevel));
    parameters_jsonSetItem(root, "nightModeWarmAudio", cJSON_CreateBool(app_parameters_nightModeWarmAudio));
    parameters_jsonSetItem(root, "hapticFeedback", cJSON_CreateString(parameters_hapticModeToString(app_parameters_hapticMode)));
    parameters_jsonSetItem(root, "audioAutoPlayLimit", cJSON_CreateNumber(app_parameters_audioAutoPlayLimit));
    parameters_jsonSetItem(root, "language", cJSON_CreateString(parameters_languageToString(app_parameters_language)));

    char *output = cJSON_Print(root);
    cJSON_Delete(root);
    if (output == NULL) {
        return false;
    }

    bool ok = atomic_write_text(path, output);
    cJSON_free(output);
    return ok;
}

bool parameters_save(void) {
    char defaultPath[512];
    hal_path(defaultPath, sizeof(defaultPath), "Saves/.parameters");
    const char *target = (app_parameters_loadedPath[0] != '\0') ? app_parameters_loadedPath : defaultPath;
    if (strcmp(target, defaultPath) == 0) {
        char savesDir[512];
        hal_path(savesDir, sizeof(savesDir), "Saves");
        (void) mkdir(savesDir, 0777);
    }
    return parameters_saveToPath(target);
}
