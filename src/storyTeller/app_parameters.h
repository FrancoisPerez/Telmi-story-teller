#ifndef STORYTELLER_APP_PARAMETERS__
#define STORYTELLER_APP_PARAMETERS__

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
static bool app_parameters_hapticFeedback = true;
static bool app_parameters_audioLoudnessBoost = false;
static bool app_parameters_nightModeRememberPlaylist = false;

#define APP_PARAMETERS_PATH "/mnt/SDCARD/Saves/.parameters"

void parameters_setNightModeActive(bool active) {
    app_parameters_nightModeActive = active;
}

bool parameters_isNightModeActive(void) {
    return app_parameters_nightModeActive;
}

int parameters_getAudioVolumeStartup() {
    return (int) (app_parameters_audioVolumeStartup * app_parameters_systemAudioVolumeMax + 0.5);
}

void parameters_setHeadphoneConnected(bool connected) {
    app_parameters_headphoneConnected = connected;
}

bool parameters_isHeadphoneConnected(void) {
    return app_parameters_headphoneConnected;
}

int parameters_getAudioVolumeMax() {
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
    return app_parameters_systemAudioVolumeMax;
}

int parameters_getAudioVolumeValidation(int audioVolume) {
    return audioVolume > parameters_getAudioVolumeMax() ? parameters_getAudioVolumeMax() : audioVolume;
}

int parameters_getScreenBrightnessStartup() {
    return (int) (app_parameters_screenBrightnessStartup * app_parameters_systemScreenBrightnessMax + 0.5);
}

int parameters_getScreenBrightnessMax() {
    return (int) (app_parameters_screenBrightnessMax * app_parameters_systemScreenBrightnessMax + 0.5);
}

int parameters_getSystemScreenBrightnessMax(void) {
    return app_parameters_systemScreenBrightnessMax;
}

int parameters_getScreenBrightnessValidation(int brightness) {
    return brightness > parameters_getScreenBrightnessMax() ? parameters_getScreenBrightnessMax() : brightness;
}

int parameters_getScreenOnInactivityTime() {
    return app_parameters_screenOnInactivityTime;
}

int parameters_getScreenOffInactivityTime() {
    return app_parameters_screenOffInactivityTime;
}

int parameters_getMusicInactivityTime() {
    return app_parameters_musicInactivityTime;
}

bool parameters_getStoryDisplayNine() {
    return app_parameters_storyDisplayTiles;
}

bool parameters_getStoryDisableNightMode() {
    return app_parameters_storyDisableNightMode;
}

bool parameters_getStoryDisableTimeline() {
    return app_parameters_storyDisableTimeline;
}

bool parameters_getMusicDisableRepeatModes() {
    return app_parameters_musicDisableRepeatModes;
}

int parameters_getStorySleepTimerMinutes(void) {
    return app_parameters_storySleepTimerMinutes;
}

int parameters_getMusicSleepTimerMinutes(void) {
    return app_parameters_musicSleepTimerMinutes;
}

int parameters_getSleepFadeSeconds(void) {
    return app_parameters_sleepFadeSeconds;
}

bool parameters_getSleepTimerFinishEpisode(void) {
    return app_parameters_sleepTimerFinishEpisode;
}

bool parameters_getAutoOpenStories(void) {
    return app_parameters_autoOpenStories;
}

bool parameters_getAutoLockDuringPlayback(void) {
    return app_parameters_autoLockDuringPlayback;
}

bool parameters_getStoryAutoNextEpisode(void) {
    return app_parameters_storyAutoNextEpisode;
}

int parameters_getStoryResumeRewindSeconds(void) {
    return app_parameters_storyResumeRewindSeconds;
}

int parameters_getLowBatteryShutdownPercent(void) {
    return app_parameters_lowBatteryShutdownPercent;
}

bool parameters_getHapticFeedback(void) {
    return app_parameters_hapticFeedback;
}

bool parameters_getAudioLoudnessBoost(void) {
    return app_parameters_audioLoudnessBoost;
}

bool parameters_getNightModeRememberPlaylist(void) {
    return app_parameters_nightModeRememberPlaylist;
}

static void parameters_readBool(cJSON *parameters, const char *key, bool *dest) {
    cJSON *item = cJSON_GetObjectItem(parameters, key);
    if (item != NULL && !cJSON_IsNull(item)) {
        json_getBool(parameters, key, dest);
    }
}

void parameters_init(void) {
    cJSON *parameters = json_load(APP_PARAMETERS_PATH);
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
        if (app_parameters_storySleepTimerMinutes < 0) {
            app_parameters_storySleepTimerMinutes = 0;
        }
        json_getInt(parameters, "musicSleepTimerMinutes", &app_parameters_musicSleepTimerMinutes);
        if (app_parameters_musicSleepTimerMinutes < 0) {
            app_parameters_musicSleepTimerMinutes = 0;
        }
        json_getInt(parameters, "sleepFadeSeconds", &app_parameters_sleepFadeSeconds);
        if (app_parameters_sleepFadeSeconds < 0) {
            app_parameters_sleepFadeSeconds = 0;
        }
        parameters_readBool(parameters, "sleepTimerFinishEpisode", &app_parameters_sleepTimerFinishEpisode);
        parameters_readBool(parameters, "autoOpenStories", &app_parameters_autoOpenStories);
        parameters_readBool(parameters, "autoLockDuringPlayback", &app_parameters_autoLockDuringPlayback);
        parameters_readBool(parameters, "storyAutoNextEpisode", &app_parameters_storyAutoNextEpisode);
        json_getInt(parameters, "storyResumeRewindSeconds", &app_parameters_storyResumeRewindSeconds);
        if (app_parameters_storyResumeRewindSeconds < 0) {
            app_parameters_storyResumeRewindSeconds = 0;
        } else if (app_parameters_storyResumeRewindSeconds > 60) {
            app_parameters_storyResumeRewindSeconds = 60;
        }
        json_getInt(parameters, "lowBatteryShutdownPercent", &app_parameters_lowBatteryShutdownPercent);
        if (app_parameters_lowBatteryShutdownPercent < 0) {
            app_parameters_lowBatteryShutdownPercent = 0;
        } else if (app_parameters_lowBatteryShutdownPercent > 20) {
            app_parameters_lowBatteryShutdownPercent = 20;
        }
        parameters_readBool(parameters, "hapticFeedback", &app_parameters_hapticFeedback);
        parameters_readBool(parameters, "audioLoudnessBoost", &app_parameters_audioLoudnessBoost);
        parameters_readBool(parameters, "nightModeRememberPlaylist", &app_parameters_nightModeRememberPlaylist);
        cJSON_Delete(parameters);
    }
}

#endif // STORYTELLER_APP_PARAMETERS__