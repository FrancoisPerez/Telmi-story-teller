#ifndef STORYTELLER_APP_PARAMETERS_H__
#define STORYTELLER_APP_PARAMETERS_H__

#include <stdbool.h>

void parameters_resetDefaults(void);
void parameters_initFromPath(const char *path);
void parameters_init(void);

void parameters_setNightModeActive(bool active);
bool parameters_isNightModeActive(void);
void parameters_setHeadphoneConnected(bool connected);
bool parameters_isHeadphoneConnected(void);

int parameters_getAudioVolumeStartup(void);
int parameters_getAudioVolumeMax(void);
int parameters_getSystemAudioVolumeMax(void);
int parameters_getAudioVolumeValidation(int audioVolume);

int parameters_getScreenBrightnessStartup(void);
int parameters_getScreenBrightnessMax(void);
int parameters_getSystemScreenBrightnessMax(void);
int parameters_getScreenBrightnessValidation(int brightness);

int parameters_getScreenOnInactivityTime(void);
int parameters_getScreenOffInactivityTime(void);
int parameters_getMusicInactivityTime(void);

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
bool parameters_getAudioLoudnessBoost(void);
bool parameters_getAudioAutoLevel(void);
bool parameters_getNightModeWarmAudio(void);
bool parameters_getNightModeRememberPlaylist(void);
bool parameters_getUiAnimations(void);

#endif // STORYTELLER_APP_PARAMETERS_H__
