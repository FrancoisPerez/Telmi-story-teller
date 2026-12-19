#ifndef STORYTELLER_MP3_READER_H__
#define STORYTELLER_MP3_READER_H__

#include <stdbool.h>

void mp3_reader_init(void);
void mp3_reader_quit(void);

bool audio_isFinished(void);
bool audio_isPlaying(void);
bool audio_isPaused(void);

void audio_pause(void);
void audio_pauseImmediate(void);
void audio_resume(void);

void audio_startSleepFade(int fadeSeconds);
bool audio_isSleepFadeActive(void);
bool audio_isSleepFadeCompleted(void);
void audio_cancelSleepFade(void);

void audio_setLoudnessBoost(bool enabled);
void audio_setAutoLevel(bool enabled);
void audio_setWarmEq(bool enabled);
void audio_setEqMeterEnabled(bool enabled);
bool audio_getLiveEqBars(float out[3]);
void audio_startShutdownFade(int durationMs);
void audio_syncPowerState(void);

void audio_free_music(void);
double audio_getDuration(void);
double audio_getPosition(void);
void audio_setPosition(double position);

void audio_play_path(const char *soundPath, double position, bool askDuration);
void audio_play(const char *dir, const char *name, double position, bool askDuration);

#endif // STORYTELLER_MP3_READER_H__
