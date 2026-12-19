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

    // Loudness & cozy audio DSP controls
    bool loudnessBoostEnabled;
    bool autoLevelEnabled;
    bool warmEqEnabled;
    bool eqMeterEnabled;

    // Active stream sample rate (Hz, default 44100)
    int sampleRate;

    // Gated RMS auto-leveler state (silence-gated so speech pauses never pump hiss)
    float agcGain;

    // Warm ~5.5 kHz 1-pole Night Mode low-pass filter state (L/R)
    float warmLpState[2];
    int32_t warmLpStateQ6[2];
    int32_t warmLpAlphaQ8;

    // Live 3-band voice-reactive equalizer state (Bass / Voice Mid / Treble in 0..1)
    float eqLowState;
    float eqMidState;
    float liveEqBars[3];
    int32_t eqLowStateQ4;
    int32_t eqMidStateQ4;
} AudioDspState;

typedef struct {
    bool requestPause;
    bool sleepCompleted;
} AudioDspResult;

void audio_dsp_init(AudioDspState *state);
void audio_dsp_resetGain(AudioDspState *state);
void audio_dsp_resetWarmLp(AudioDspState *state);
void audio_dsp_setSampleRate(AudioDspState *state, int sampleRate);
void audio_dsp_setEqMeterEnabled(AudioDspState *state, bool enabled);
AudioDspResult audio_dsp_setRamp(AudioDspState *state, float target, int durationMs, int sampleRate, int action);
int16_t audio_dsp_softLimitGain(int16_t sample, float gain);
int16_t audio_dsp_softLimitSample(int16_t sample, float fadeGain);
AudioDspResult audio_dsp_processPcm(AudioDspState *state, uint8_t *stream, size_t doneBytes, int totalLen, int channels);

#endif // STORYTELLER_AUDIO_DSP_H__
