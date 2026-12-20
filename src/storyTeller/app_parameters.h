#ifndef STORYTELLER_APP_PARAMETERS_H__
#define STORYTELLER_APP_PARAMETERS_H__

#include <stdbool.h>

typedef enum {
    HAPTIC_OFF = 0,
    HAPTIC_CONFIRM_ONLY = 1,
    HAPTIC_FULL = 2
} HapticMode;

typedef enum {
    UI_LANG_FR = 0,
    UI_LANG_EN = 1
} UiLanguage;

void parameters_resetDefaults(void);
void parameters_initFromPath(const char *path);
void parameters_init(void);
bool parameters_saveToPath(const char *path);
bool parameters_save(void);

void parameters_setNightModeActive(bool active);
bool parameters_isNightModeActive(void);
void parameters_setHeadphoneConnected(bool connected);
bool parameters_isHeadphoneConnected(void);

int parameters_getAudioVolumeStartup(void);
int parameters_getAudioVolumeMax(void);
int parameters_getSystemAudioVolumeMax(void);
int parameters_getAudioVolumeValidation(int audioVolume);
void parameters_setAudioVolumeStartup(double v);
void parameters_setAudioVolumeMax(double v);

int parameters_getScreenBrightnessStartup(void);
int parameters_getScreenBrightnessMax(void);
int parameters_getSystemScreenBrightnessMax(void);
int parameters_getScreenBrightnessValidation(int brightness);

int parameters_getScreenOnInactivityTime(void);
int parameters_getScreenOffInactivityTime(void);
int parameters_getMusicInactivityTime(void);
void parameters_setScreenOnInactivityTime(int sec);
void parameters_setScreenOffInactivityTime(int sec);

bool parameters_getStoryDisplayNine(void);
bool parameters_getStoryDisableNightMode(void);
bool parameters_getStoryDisableTimeline(void);
bool parameters_getMusicDisableRepeatModes(void);

int parameters_getStorySleepTimerMinutes(void);
int parameters_getMusicSleepTimerMinutes(void);
int parameters_getSleepFadeSeconds(void);
bool parameters_getSleepTimerFinishEpisode(void);

bool parameters_getAutoOpenStories(void);
bool parameters_getAutoLockDuringPlayback(void);
bool parameters_getStoryAutoNextEpisode(void);
int parameters_getStoryResumeRewindSeconds(void);
int parameters_getLowBatteryShutdownPercent(void);
bool parameters_getHapticFeedback(void);
HapticMode parameters_getHapticMode(void);
void parameters_setHapticMode(HapticMode mode);
int parameters_getAutoPlayLimit(void);
void parameters_setAutoPlayLimit(int limit);
bool parameters_getAudioLoudnessBoost(void);
bool parameters_getAudioAutoLevel(void);
void parameters_setAudioAutoLevel(bool enabled);
bool parameters_getNightModeWarmAudio(void);
void parameters_setNightModeWarmAudio(bool enabled);
bool parameters_getNightModeRememberPlaylist(void);
bool parameters_getUiAnimations(void);
UiLanguage parameters_getLanguage(void);
void parameters_setLanguage(UiLanguage lang);

#endif // STORYTELLER_APP_PARAMETERS_H__
