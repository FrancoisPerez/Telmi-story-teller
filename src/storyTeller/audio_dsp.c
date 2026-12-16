#include "audio_dsp.h"

#include <string.h>

void audio_dsp_init(AudioDspState *state) {
    if (state == NULL) {
        return;
    }
    state->gainCurrent = 1.0f;
    state->gainTarget = 1.0f;
    state->gainStep = 0.0f;
    state->fadeAction = AUDIO_DSP_FADE_NONE;
    state->sleepFadeCompleted = false;
    state->loudnessBoostEnabled = false;
}

void audio_dsp_resetGain(AudioDspState *state) {
    if (state == NULL) {
        return;
    }
    state->gainCurrent = 1.0f;
    state->gainTarget = 1.0f;
    state->gainStep = 0.0f;
    state->fadeAction = AUDIO_DSP_FADE_NONE;
    state->sleepFadeCompleted = false;
}

AudioDspResult audio_dsp_setRamp(AudioDspState *state, float target, int durationMs, int sampleRate, int action) {
    AudioDspResult res = {false, false};
    if (state == NULL) {
        return res;
    }
    if (target < 0.0f) target = 0.0f;
    if (target > 1.0f) target = 1.0f;
    state->gainTarget = target;
    state->fadeAction = action;
    if (durationMs <= 0) {
        state->gainCurrent = target;
        state->gainStep = 0.0f;
        if (action == AUDIO_DSP_FADE_PAUSE) {
            state->fadeAction = AUDIO_DSP_FADE_NONE;
            res.requestPause = true;
        } else if (action == AUDIO_DSP_FADE_SLEEP) {
            state->fadeAction = AUDIO_DSP_FADE_NONE;
            state->sleepFadeCompleted = true;
            res.requestPause = true;
            res.sleepCompleted = true;
        }
        return res;
    }
    long frames = ((long) sampleRate * (long) durationMs) / 1000L;
    if (frames < 1) frames = 1;
    state->gainStep = (target - state->gainCurrent) / (float) frames;
    if (state->gainStep == 0.0f) {
        if (action == AUDIO_DSP_FADE_PAUSE) {
            state->fadeAction = AUDIO_DSP_FADE_NONE;
            res.requestPause = true;
        } else if (action == AUDIO_DSP_FADE_SLEEP) {
            state->fadeAction = AUDIO_DSP_FADE_NONE;
            state->sleepFadeCompleted = true;
            res.requestPause = true;
            res.sleepCompleted = true;
        }
    }
    return res;
}

int16_t audio_dsp_softLimitSample(int16_t sample, float fadeGain) {
    float x = (float) sample * (1.55f / 32768.0f);
    float ax = (x < 0.0f) ? -x : x;
    float y;
    if (ax <= 0.65f) {
        y = x;
    } else {
        float excess = ax - 0.65f;
        float compressed = 0.65f + 0.33f * (excess / (excess + 0.33f));
        y = (x < 0.0f) ? -compressed : compressed;
    }
    float out = y * fadeGain * 32767.0f;
    if (out > 32767.0f) out = 32767.0f;
    if (out < -32767.0f) out = -32767.0f;
    return (int16_t) out;
}

AudioDspResult audio_dsp_processPcm(AudioDspState *state, uint8_t *stream, size_t doneBytes, int totalLen, int channels) {
    AudioDspResult res = {false, false};
    if (state == NULL || stream == NULL || channels <= 0) {
        return res;
    }
    if (!state->loudnessBoostEnabled &&
        state->gainStep == 0.0f &&
        state->gainCurrent >= 0.9999f &&
        state->fadeAction == AUDIO_DSP_FADE_NONE) {
        return res;
    }

    int16_t *samples = (int16_t *) stream;
    size_t frameBytes = sizeof(int16_t) * (size_t) channels;
    size_t frames = doneBytes / frameBytes;

    for (size_t f = 0; f < frames; ++f) {
        float g = state->gainCurrent;
        if (g < 0.0f) g = 0.0f;
        if (g > 1.0f) g = 1.0f;

        size_t base = f * (size_t) channels;
        if (state->loudnessBoostEnabled) {
            for (int c = 0; c < channels; ++c) {
                samples[base + (size_t) c] = audio_dsp_softLimitSample(samples[base + (size_t) c], g);
            }
        } else {
            for (int c = 0; c < channels; ++c) {
                samples[base + (size_t) c] = (int16_t) ((float) samples[base + (size_t) c] * g);
            }
        }

        if (state->gainStep != 0.0f) {
            state->gainCurrent += state->gainStep;
            bool reached = (state->gainStep > 0.0f && state->gainCurrent >= state->gainTarget) ||
                           (state->gainStep < 0.0f && state->gainCurrent <= state->gainTarget);
            if (reached) {
                state->gainCurrent = state->gainTarget;
                state->gainStep = 0.0f;
                if (state->fadeAction == AUDIO_DSP_FADE_PAUSE || state->fadeAction == AUDIO_DSP_FADE_SLEEP) {
                    res.requestPause = true;
                    if (state->fadeAction == AUDIO_DSP_FADE_SLEEP) {
                        state->sleepFadeCompleted = true;
                        res.sleepCompleted = true;
                    }
                    state->fadeAction = AUDIO_DSP_FADE_NONE;
                    size_t usedBytes = (f + 1) * frameBytes;
                    if (usedBytes < (size_t) totalLen) {
                        memset(stream + usedBytes, 0, (size_t) totalLen - usedBytes);
                    }
                    return res;
                }
            }
        }
    }
    return res;
}
