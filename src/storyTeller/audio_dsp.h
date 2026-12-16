#ifndef STORYTELLER_AUDIO_DSP_H__
#define STORYTELLER_AUDIO_DSP_H__

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define AUDIO_DSP_FADE_NONE 0
#define AUDIO_DSP_FADE_PAUSE 1
#define AUDIO_DSP_FADE_SLEEP 2

typedef struct {
    float gainCurrent;
    float gainTarget;
    float gainStep;
    int fadeAction;
    bool sleepFadeCompleted;
    bool loudnessBoostEnabled;
} AudioDspState;

typedef struct {
    bool requestPause;
    bool sleepCompleted;
} AudioDspResult;

void audio_dsp_init(AudioDspState *state);
void audio_dsp_resetGain(AudioDspState *state);
AudioDspResult audio_dsp_setRamp(AudioDspState *state, float target, int durationMs, int sampleRate, int action);
int16_t audio_dsp_softLimitSample(int16_t sample, float fadeGain);
AudioDspResult audio_dsp_processPcm(AudioDspState *state, uint8_t *stream, size_t doneBytes, int totalLen, int channels);

#endif // STORYTELLER_AUDIO_DSP_H__
