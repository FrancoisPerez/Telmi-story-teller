#include "audio_dsp.h"

#include <math.h>
#include <string.h>

#define AGC_TARGET_RMS   0.18f  // Cozy podcast speech target (~ -15 dBFS)
#define AGC_NOISE_GATE   0.015f // Below -36 dBFS: freeze gain during pauses (zero hiss pumping!)
#define AGC_MIN_GAIN     0.65f
#define AGC_MAX_GAIN     2.00f
#define AGC_ALPHA_DOWN   0.25f  // Gentle duck on loud tracks
#define AGC_ALPHA_UP     0.08f  // Invisible slow lift on quiet tracks

#define WARM_EQ_ALPHA    0.56f  // ~5.5 kHz gentle bedtime warmth at 44.1 kHz

static float dsp_clampf(float v, float lo, float hi) {
    if (v < lo) return lo;
    if (v > hi) return hi;
    return v;
}

void audio_dsp_init(AudioDspState *state) {
    if (state == NULL) return;
    memset(state, 0, sizeof(*state));
    state->gainCurrent = 1.0f;
    state->gainTarget = 1.0f;
    state->gainStep = 0.0f;
    state->fadeAction = AUDIO_DSP_FADE_NONE;
    state->sleepFadeCompleted = false;
    state->loudnessBoostEnabled = false;
    state->autoLevelEnabled = true;
    state->warmEqEnabled = false;
    state->agcGain = 1.0f;
    state->liveEqBars[0] = 0.15f;
    state->liveEqBars[1] = 0.15f;
    state->liveEqBars[2] = 0.15f;
}

void audio_dsp_resetGain(AudioDspState *state) {
    if (state == NULL) return;
    state->gainCurrent = 1.0f;
    state->gainTarget = 1.0f;
    state->gainStep = 0.0f;
    state->fadeAction = AUDIO_DSP_FADE_NONE;
    state->sleepFadeCompleted = false;
    state->agcGain = 1.0f;
    state->warmLpState[0] = 0.0f;
    state->warmLpState[1] = 0.0f;
    state->eqLowState = 0.0f;
    state->eqMidState = 0.0f;
    state->liveEqBars[0] = 0.15f;
    state->liveEqBars[1] = 0.15f;
    state->liveEqBars[2] = 0.15f;
}

AudioDspResult audio_dsp_setRamp(AudioDspState *state, float target, int durationMs, int sampleRate, int action) {
    AudioDspResult res = {false, false};
    if (state == NULL) return res;

    target = dsp_clampf(target, 0.0f, 1.0f);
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

static inline float audio_dsp_softLimitFloat(float x) {
    float ax = (x < 0.0f) ? -x : x;
    if (ax <= 0.65f) {
        return x;
    }
    float excess = ax - 0.65f;
    float compressed = 0.65f + 0.33f * (excess / (excess + 0.33f));
    return (x < 0.0f) ? -compressed : compressed;
}

int16_t audio_dsp_softLimitGain(int16_t sample, float gain) {
    float x = ((float) sample / 32768.0f) * gain;
    float y = audio_dsp_softLimitFloat(x);
    float out = y * 32767.0f;
    if (out > 32767.0f) out = 32767.0f;
    if (out < -32767.0f) out = -32767.0f;
    return (int16_t) out;
}

int16_t audio_dsp_softLimitSample(int16_t sample, float fadeGain) {
    float x = (float) sample * (1.55f / 32768.0f);
    float y = audio_dsp_softLimitFloat(x);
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

    int16_t *samples = (int16_t *) stream;
    size_t frameBytes = sizeof(int16_t) * (size_t) channels;
    size_t frames = doneBytes / frameBytes;
    if (frames == 0) {
        return res;
    }

    // 1. Subsampled RMS & 3-band voice-reactive equalizer pass (every 4th frame = ~0.05% CPU!)
    float sumSq = 0.0f;
    float lowSum = 0.0f, midSum = 0.0f, highSum = 0.0f;
    size_t meterCount = 0;
    float eqLow = state->eqLowState;
    float eqMid = state->eqMidState;
    for (size_t f = 0; f < frames; f += 4) {
        size_t base = f * (size_t) channels;
        float m = (float) samples[base] / 32768.0f;
        if (channels > 1) {
            m = 0.5f * (m + (float) samples[base + 1] / 32768.0f);
        }
        sumSq += m * m;
        // Simple 1-pole crossover at ~350 Hz and ~2.5 kHz (at 11.025 kHz subsampled rate)
        eqLow += 0.18f * (m - eqLow);
        eqMid += 0.62f * (m - eqMid);
        float lo = eqLow;
        float mi = eqMid - eqLow;
        float hi = m - eqMid;
        lowSum += (lo < 0.0f) ? -lo : lo;
        midSum += (mi < 0.0f) ? -mi : mi;
        highSum += (hi < 0.0f) ? -hi : hi;
        meterCount++;
    }
    state->eqLowState = eqLow;
    state->eqMidState = eqMid;

    float agcPrev = state->agcGain;
    float agcNext = 1.0f;
    if (meterCount > 0) {
        float invM = 1.0f / (float) meterCount;
        float rms = sqrtf(sumSq * invM);

        // Smooth live voice-reactive equalizer bars (scaled to visually pop on narration!)
        float targetBars[3];
        targetBars[0] = dsp_clampf(0.14f + (lowSum * invM) * 4.2f, 0.14f, 1.0f);
        targetBars[1] = dsp_clampf(0.14f + (midSum * invM) * 6.5f, 0.14f, 1.0f);
        targetBars[2] = dsp_clampf(0.14f + (highSum * invM) * 8.0f, 0.14f, 1.0f);
        for (int b = 0; b < 3; ++b) {
            float alpha = (targetBars[b] > state->liveEqBars[b]) ? 0.65f : 0.35f;
            state->liveEqBars[b] += alpha * (targetBars[b] - state->liveEqBars[b]);
        }

        // Gated RMS auto-leveler (silence-gated so speech pauses never pump hiss!)
        if (state->autoLevelEnabled) {
            if (rms >= AGC_NOISE_GATE) {
                float desired = dsp_clampf(AGC_TARGET_RMS / rms, AGC_MIN_GAIN, AGC_MAX_GAIN);
                float alpha = (desired < state->agcGain) ? AGC_ALPHA_DOWN : AGC_ALPHA_UP;
                state->agcGain += alpha * (desired - state->agcGain);
            }
            agcNext = state->agcGain;
        } else {
            state->agcGain = 1.0f;
            agcPrev = 1.0f;
            agcNext = 1.0f;
        }
    }

    bool needGainOrLimit = state->loudnessBoostEnabled ||
                           state->autoLevelEnabled ||
                           state->warmEqEnabled ||
                           state->gainStep != 0.0f ||
                           state->gainCurrent < 0.9999f ||
                           state->fadeAction != AUDIO_DSP_FADE_NONE;
    if (!needGainOrLimit) {
        return res;
    }

    float boostMul = state->loudnessBoostEnabled ? 1.55f : 1.0f;
    float agcStep = (agcNext - agcPrev) / (float) frames;
    float curAgc = agcPrev;
    bool warmEq = state->warmEqEnabled;

    for (size_t f = 0; f < frames; ++f) {
        float fadeG = dsp_clampf(state->gainCurrent, 0.0f, 1.0f);
        float totalGain = curAgc * boostMul;
        bool useLimiter = (totalGain > 1.01f);

        size_t base = f * (size_t) channels;
        for (int c = 0; c < channels; ++c) {
            float x = (float) samples[base + (size_t) c] / 32768.0f;
            if (warmEq) {
                int chIdx = (c < 2) ? c : 1;
                state->warmLpState[chIdx] += WARM_EQ_ALPHA * (x - state->warmLpState[chIdx]);
                x = state->warmLpState[chIdx];
            }
            x *= totalGain;
            if (useLimiter) {
                x = audio_dsp_softLimitFloat(x);
            }
            float out = x * fadeG * 32767.0f;
            if (out > 32767.0f) out = 32767.0f;
            else if (out < -32767.0f) out = -32767.0f;
            samples[base + (size_t) c] = (int16_t) out;
        }

        curAgc += agcStep;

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
