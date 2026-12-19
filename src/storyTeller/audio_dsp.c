#include "audio_dsp.h"

#include <math.h>
#include <string.h>

#if defined(__ARM_NEON) || defined(__ARM_NEON__)
#include <arm_neon.h>
#endif

#define DSP_DEFAULT_SAMPLE_RATE 44100

// AGC parameters (identical cozy speech target & silence gate at -36 dBFS)
#define AGC_TARGET_RMS_I16      5898.24f  // 0.18 * 32768 (~ -15 dBFS)
#define AGC_NOISE_GATE_MSQ      242064u   // (0.015 * 32768)^2 = 492^2 (~ -36 dBFS)
#define AGC_MIN_GAIN            0.65f
#define AGC_MAX_GAIN            2.00f
#define AGC_ALPHA_DOWN          0.25f     // Gentle duck on loud tracks
#define AGC_ALPHA_UP            0.08f     // Invisible slow lift on quiet tracks

// Warm Night Mode 1-pole LP (~5.5 kHz warmth -> alpha = 0.56 at 44.1 kHz => 143/256)
#define WARM_EQ_ALPHA_44K_Q8    143
#define WARM_EQ_TWO_PI_FC       36204.0f  // 2 * pi * 5762 Hz -> 1 - exp(-36204/44100) = 0.5600

// 3-band voice-reactive EQ crossover alphas in Q10 (at ~11 kHz subsampled rate)
#define EQ_LOW_ALPHA_Q10        184       // ~0.18 -> ~350 Hz
#define EQ_MID_ALPHA_Q10        635       // ~0.62 -> ~1.7-2.5 kHz

// Loudness boost multiplier in Q13 (1.55 * 8192 = 12697.6 -> 12698)
#define LOUDNESS_BOOST_MUL      1.55f
#define LOUDNESS_BOOST_Q13      12698

// Branchless monotonic 6-segment power-of-2 PWL soft-limiter breakpoints (Q15: 1.0 = 32768).
// Approximates y = 0.65 + 0.33 * e / (e + 0.33) with:
//   - Bit-exact linear pass-through for |x| <= 0.65 (21299)
//   - Unified >> 4 cut guaranteeing strict integer monotonicity for all ax >= 0
//   - Asymptotic ceiling 30760 (< 32767), zero division, zero clipping.
#define SOFTLIM_T0              22048
#define SOFTLIM_T1              24192
#define SOFTLIM_T2              28288
#define SOFTLIM_T3              35840
#define SOFTLIM_T4              46592
#define SOFTLIM_T5              75776
#define SOFTLIM_CEIL            32112

static inline float dsp_clampf(float v, float lo, float hi) {
    if (v < lo) return lo;
    if (v > hi) return hi;
    return v;
}

static inline int32_t dsp_clampi32(int32_t v, int32_t lo, int32_t hi) {
    if (v < lo) return lo;
    if (v > hi) return hi;
    return v;
}

static uint32_t dsp_isqrt32(uint32_t n) {
    uint32_t res = 0;
    uint32_t bit = 1u << 30;
    while (bit > n) {
        bit >>= 2;
    }
    while (bit != 0u) {
        if (n >= res + bit) {
            n -= res + bit;
            res = (res >> 1) + bit;
        } else {
            res >>= 1;
        }
        bit >>= 2;
    }
    return res;
}

static int32_t dsp_computeWarmAlphaQ8(int sampleRate) {
    if (sampleRate <= 0) {
        return WARM_EQ_ALPHA_44K_Q8;
    }
    if (sampleRate <= 12000) {
        // Nyquist <= 6 kHz is already warm; keep transparent
        return 256;
    }
    float alpha = 1.0f - expf(-WARM_EQ_TWO_PI_FC / (float) sampleRate);
    int32_t q8 = (int32_t) lroundf(alpha * 256.0f);
    return dsp_clampi32(q8, 16, 256);
}

static inline int32_t dsp_softLimitAbsScalar(int32_t ax) {
    int32_t d0 = (ax > SOFTLIM_T0) ? (ax - SOFTLIM_T0) : 0;
    int32_t d1 = (ax > SOFTLIM_T1) ? (ax - SOFTLIM_T1) : 0;
    int32_t d2 = (ax > SOFTLIM_T2) ? (ax - SOFTLIM_T2) : 0;
    int32_t d3 = (ax > SOFTLIM_T3) ? (ax - SOFTLIM_T3) : 0;
    int32_t d4 = (ax > SOFTLIM_T4) ? (ax - SOFTLIM_T4) : 0;
    int32_t d5 = (ax > SOFTLIM_T5) ? (ax - SOFTLIM_T5) : 0;
    int32_t cut16 = ((d0 + d1 + d2) * 4) + (d3 * 2) + d4 + d5;
    int32_t y = ax - (cut16 >> 4);
    return (y > SOFTLIM_CEIL) ? SOFTLIM_CEIL : y;
}

static inline int16_t dsp_processSampleScalar(
    int16_t s,
    int16_t gainQ13,
    bool useLimiter,
    bool applyFade,
    int32_t fadeQ15)
{
    int32_t prod = (int32_t) s * (int32_t) gainQ13;
    bool neg = (prod < 0);
    int32_t ay = (neg ? -prod : prod) >> 13;
    if (useLimiter) {
        ay = dsp_softLimitAbsScalar(ay);
    } else if (ay > 32767) {
        ay = 32767;
    }
    if (applyFade) {
        ay = (ay * fadeQ15) >> 15;
    }
    return (int16_t) (neg ? -ay : ay);
}

#if defined(__ARM_NEON) || defined(__ARM_NEON__)
static inline int32x4_t dsp_softLimitAbsNeon(int32x4_t ax) {
    const int32x4_t vZero = vdupq_n_s32(0);
    int32x4_t d0 = vmaxq_s32(vsubq_s32(ax, vdupq_n_s32(SOFTLIM_T0)), vZero);
    int32x4_t d1 = vmaxq_s32(vsubq_s32(ax, vdupq_n_s32(SOFTLIM_T1)), vZero);
    int32x4_t d2 = vmaxq_s32(vsubq_s32(ax, vdupq_n_s32(SOFTLIM_T2)), vZero);
    int32x4_t d3 = vmaxq_s32(vsubq_s32(ax, vdupq_n_s32(SOFTLIM_T3)), vZero);
    int32x4_t d4 = vmaxq_s32(vsubq_s32(ax, vdupq_n_s32(SOFTLIM_T4)), vZero);
    int32x4_t d5 = vmaxq_s32(vsubq_s32(ax, vdupq_n_s32(SOFTLIM_T5)), vZero);
    int32x4_t sum2 = vaddq_s32(vaddq_s32(d0, d1), d2);
    int32x4_t cut16 = vaddq_s32(vshlq_n_s32(sum2, 2), vshlq_n_s32(d3, 1));
    cut16 = vaddq_s32(cut16, vaddq_s32(d4, d5));
    int32x4_t y = vsubq_s32(ax, vshrq_n_s32(cut16, 4));
    return vminq_s32(y, vdupq_n_s32(SOFTLIM_CEIL));
}

static inline int16x4_t dsp_processVec4Neon(
    int16x4_t s,
    int16x4_t gainQ13,
    bool useLimiter,
    bool applyFade,
    int32x4_t fadeQ15)
{
    const int32x4_t vZero = vdupq_n_s32(0);
    const int32x4_t vMax = vdupq_n_s32(32767);
    int32x4_t prod = vmull_s16(s, gainQ13);
    uint32x4_t neg = vcltq_s32(prod, vZero);
    int32x4_t ay = vshrq_n_s32(vabsq_s32(prod), 13);
    if (useLimiter) {
        ay = dsp_softLimitAbsNeon(ay);
    } else {
        ay = vminq_s32(ay, vMax);
    }
    if (applyFade) {
        ay = vshrq_n_s32(vmulq_s32(ay, fadeQ15), 15);
    }
    int32x4_t y = vbslq_s32(neg, vnegq_s32(ay), ay);
    return vqmovn_s32(y);
}
#endif

// Fixed-point RMS sum-of-squares (bit-identical between ARM NEON vmlal_s16 and scalar C)
static uint64_t dsp_computeSumSq(const int16_t *samples, size_t frames, int channels) {
    uint64_t sumSq = 0;
    size_t f = 0;

    if (channels == 1) {
#if defined(__ARM_NEON) || defined(__ARM_NEON__)
        uint64x2_t acc64 = vdupq_n_u64(0);
        for (; f + 8 <= frames; f += 8) {
            int16x8_t v = vld1q_s16(samples + f);
            int32x4_t sq = vmull_s16(vget_low_s16(v), vget_low_s16(v));
            sq = vmlal_s16(sq, vget_high_s16(v), vget_high_s16(v));
            acc64 = vpadalq_u32(acc64, vreinterpretq_u32_s32(sq));
        }
        sumSq = vgetq_lane_u64(acc64, 0) + vgetq_lane_u64(acc64, 1);
#endif
        for (; f < frames; ++f) {
            int32_t m = (int32_t) samples[f];
            sumSq += (uint64_t) (m * m);
        }
    } else if (channels == 2) {
#if defined(__ARM_NEON) || defined(__ARM_NEON__)
        uint64x2_t acc64 = vdupq_n_u64(0);
        for (; f + 8 <= frames; f += 8) {
            int16x8x2_t lr = vld2q_s16(samples + (f * 2u));
            int16x8_t mono = vhaddq_s16(lr.val[0], lr.val[1]);
            int32x4_t sq = vmull_s16(vget_low_s16(mono), vget_low_s16(mono));
            sq = vmlal_s16(sq, vget_high_s16(mono), vget_high_s16(mono));
            acc64 = vpadalq_u32(acc64, vreinterpretq_u32_s32(sq));
        }
        sumSq = vgetq_lane_u64(acc64, 0) + vgetq_lane_u64(acc64, 1);
#endif
        for (; f < frames; ++f) {
            int32_t m = ((int32_t) samples[f * 2u] + (int32_t) samples[f * 2u + 1u]) >> 1;
            sumSq += (uint64_t) (m * m);
        }
    } else {
        for (; f < frames; ++f) {
            size_t base = f * (size_t) channels;
            int32_t m = ((int32_t) samples[base] + (int32_t) samples[base + 1u]) >> 1;
            sumSq += (uint64_t) (m * m);
        }
    }

    return sumSq;
}

// Subsampled integer 3-band voice-reactive EQ meter (skipped completely when screen is OFF!)
static void dsp_updateEqMeter(AudioDspState *state, const int16_t *samples, size_t frames, int channels) {
    size_t eqStride = 4;
    if (state->sampleRate > 0 && state->sampleRate <= 12000) {
        eqStride = 1;
    } else if (state->sampleRate > 0 && state->sampleRate <= 24000) {
        eqStride = 2;
    }

    int32_t eqLow = state->eqLowStateQ4;
    int32_t eqMid = state->eqMidStateQ4;
    uint64_t lowSum = 0;
    uint64_t midSum = 0;
    uint64_t highSum = 0;
    size_t meterCount = 0;

    for (size_t f = 0; f < frames; f += eqStride) {
        size_t base = f * (size_t) channels;
        int32_t m = (channels > 1)
                        ? (((int32_t) samples[base] + (int32_t) samples[base + 1u]) >> 1)
                        : (int32_t) samples[base];
        int32_t mQ4 = m * 16;
        eqLow += ((mQ4 - eqLow) * EQ_LOW_ALPHA_Q10) >> 10;
        eqMid += ((mQ4 - eqMid) * EQ_MID_ALPHA_Q10) >> 10;
        int32_t lo = eqLow;
        int32_t mi = eqMid - eqLow;
        int32_t hi = mQ4 - eqMid;
        lowSum += (uint64_t) (lo < 0 ? -lo : lo);
        midSum += (uint64_t) (mi < 0 ? -mi : mi);
        highSum += (uint64_t) (hi < 0 ? -hi : hi);
        meterCount++;
    }

    state->eqLowStateQ4 = eqLow;
    state->eqMidStateQ4 = eqMid;
    state->eqLowState = (float) eqLow / (32768.0f * 16.0f);
    state->eqMidState = (float) eqMid / (32768.0f * 16.0f);

    if (meterCount > 0) {
        float invScale = 1.0f / ((float) meterCount * (32768.0f * 16.0f));
        float targetBars[3];
        targetBars[0] = dsp_clampf(0.14f + ((float) lowSum * invScale) * 4.2f, 0.14f, 1.0f);
        targetBars[1] = dsp_clampf(0.14f + ((float) midSum * invScale) * 6.5f, 0.14f, 1.0f);
        targetBars[2] = dsp_clampf(0.14f + ((float) highSum * invScale) * 8.0f, 0.14f, 1.0f);
        for (int b = 0; b < 3; ++b) {
            float alpha = (targetBars[b] > state->liveEqBars[b]) ? 0.65f : 0.35f;
            state->liveEqBars[b] += alpha * (targetBars[b] - state->liveEqBars[b]);
        }
    }
}

// Pure integer 1-pole Night Mode warm low-pass filter (Q6 state, Q8 sample-rate-adapted alpha)
static void dsp_applyWarmLp(AudioDspState *state, int16_t *samples, size_t frames, int channels) {
    int32_t alphaQ8 = (state->warmLpAlphaQ8 > 0) ? state->warmLpAlphaQ8 : WARM_EQ_ALPHA_44K_Q8;
    if (alphaQ8 >= 256) {
        return;
    }

    if (channels == 1) {
        int32_t lp0 = state->warmLpStateQ6[0];
        for (size_t f = 0; f < frames; ++f) {
            int32_t x0 = (int32_t) samples[f] * 64;
            lp0 += ((x0 - lp0) * alphaQ8) >> 8;
            int32_t o0 = dsp_clampi32((lp0 + 32) >> 6, -32768, 32767);
            samples[f] = (int16_t) o0;
        }
        state->warmLpStateQ6[0] = lp0;
        state->warmLpState[0] = (float) lp0 / (32768.0f * 64.0f);
    } else if (channels == 2) {
        int32_t lp0 = state->warmLpStateQ6[0];
        int32_t lp1 = state->warmLpStateQ6[1];
        for (size_t f = 0; f < frames; ++f) {
            size_t idx = f * 2u;
            int32_t x0 = (int32_t) samples[idx] * 64;
            int32_t x1 = (int32_t) samples[idx + 1u] * 64;
            lp0 += ((x0 - lp0) * alphaQ8) >> 8;
            lp1 += ((x1 - lp1) * alphaQ8) >> 8;
            int32_t o0 = dsp_clampi32((lp0 + 32) >> 6, -32768, 32767);
            int32_t o1 = dsp_clampi32((lp1 + 32) >> 6, -32768, 32767);
            samples[idx] = (int16_t) o0;
            samples[idx + 1u] = (int16_t) o1;
        }
        state->warmLpStateQ6[0] = lp0;
        state->warmLpStateQ6[1] = lp1;
        state->warmLpState[0] = (float) lp0 / (32768.0f * 64.0f);
        state->warmLpState[1] = (float) lp1 / (32768.0f * 64.0f);
    } else {
        for (size_t f = 0; f < frames; ++f) {
            size_t base = f * (size_t) channels;
            for (int c = 0; c < channels; ++c) {
                int chIdx = (c < 2) ? c : 1;
                int32_t x = (int32_t) samples[base + (size_t) c] * 64;
                state->warmLpStateQ6[chIdx] += ((x - state->warmLpStateQ6[chIdx]) * alphaQ8) >> 8;
                int32_t o = dsp_clampi32((state->warmLpStateQ6[chIdx] + 32) >> 6, -32768, 32767);
                samples[base + (size_t) c] = (int16_t) o;
            }
        }
        state->warmLpState[0] = (float) state->warmLpStateQ6[0] / (32768.0f * 64.0f);
        state->warmLpState[1] = (float) state->warmLpStateQ6[1] / (32768.0f * 64.0f);
    }
}

// Specialized fixed-point gain + optional branchless soft-limiter + optional fade segment.
// ARM NEON and scalar C paths produce bit-identical output.
static inline void dsp_applyGainSegmentImpl(
    int16_t *samples,
    size_t frames,
    int channels,
    int32_t gainQ24,
    int32_t gainStepQ24,
    bool useLimiter,
    bool applyFade,
    int32_t fadeQ28,
    int32_t fadeStepQ28)
{
    size_t f = 0;

    if (channels == 1) {
#if defined(__ARM_NEON) || defined(__ARM_NEON__)
        if (frames >= 4u) {
            int32_t gArr[4] = {
                gainQ24,
                gainQ24 + gainStepQ24,
                gainQ24 + 2 * gainStepQ24,
                gainQ24 + 3 * gainStepQ24
            };
            int32x4_t vGainQ24 = vld1q_s32(gArr);
            int32x4_t vGainStep4 = vdupq_n_s32(4 * gainStepQ24);

            int32_t fArr[4] = {
                fadeQ28,
                fadeQ28 + fadeStepQ28,
                fadeQ28 + 2 * fadeStepQ28,
                fadeQ28 + 3 * fadeStepQ28
            };
            int32x4_t vFadeQ28 = vld1q_s32(fArr);
            int32x4_t vFadeStep4 = vdupq_n_s32(4 * fadeStepQ28);
            const int32x4_t vZero = vdupq_n_s32(0);
            const int32x4_t vFadeMax = vdupq_n_s32(32768);

            for (; f + 4u <= frames; f += 4u) {
                int16x4_t s = vld1_s16(samples + f);
                int16x4_t gQ13 = vqmovn_s32(vshrq_n_s32(vGainQ24, 11));
                int32x4_t fQ15 = vZero;
                if (applyFade) {
                    fQ15 = vminq_s32(vmaxq_s32(vshrq_n_s32(vFadeQ28, 13), vZero), vFadeMax);
                }
                int16x4_t out = dsp_processVec4Neon(s, gQ13, useLimiter, applyFade, fQ15);
                vst1_s16(samples + f, out);
                vGainQ24 = vaddq_s32(vGainQ24, vGainStep4);
                if (applyFade) {
                    vFadeQ28 = vaddq_s32(vFadeQ28, vFadeStep4);
                }
            }
            gainQ24 = vgetq_lane_s32(vGainQ24, 0);
            if (applyFade) {
                fadeQ28 = vgetq_lane_s32(vFadeQ28, 0);
            }
        }
#endif
        for (; f < frames; ++f) {
            int16_t gQ13 = (int16_t) dsp_clampi32(gainQ24 >> 11, 0, 32767);
            int32_t fQ15 = applyFade ? dsp_clampi32(fadeQ28 >> 13, 0, 32768) : 32768;
            samples[f] = dsp_processSampleScalar(samples[f], gQ13, useLimiter, applyFade, fQ15);
            gainQ24 += gainStepQ24;
            if (applyFade) fadeQ28 += fadeStepQ28;
        }
    } else if (channels == 2) {
#if defined(__ARM_NEON) || defined(__ARM_NEON__)
        if (frames >= 2u) {
            int32_t gArr[4] = {
                gainQ24,
                gainQ24,
                gainQ24 + gainStepQ24,
                gainQ24 + gainStepQ24
            };
            int32x4_t vGainQ24 = vld1q_s32(gArr);
            int32x4_t vGainStep2 = vdupq_n_s32(2 * gainStepQ24);

            int32_t fArr[4] = {
                fadeQ28,
                fadeQ28,
                fadeQ28 + fadeStepQ28,
                fadeQ28 + fadeStepQ28
            };
            int32x4_t vFadeQ28 = vld1q_s32(fArr);
            int32x4_t vFadeStep2 = vdupq_n_s32(2 * fadeStepQ28);
            const int32x4_t vZero = vdupq_n_s32(0);
            const int32x4_t vFadeMax = vdupq_n_s32(32768);

            for (; f + 2u <= frames; f += 2u) {
                int16x4_t s = vld1_s16(samples + (f * 2u));
                int16x4_t gQ13 = vqmovn_s32(vshrq_n_s32(vGainQ24, 11));
                int32x4_t fQ15 = vZero;
                if (applyFade) {
                    fQ15 = vminq_s32(vmaxq_s32(vshrq_n_s32(vFadeQ28, 13), vZero), vFadeMax);
                }
                int16x4_t out = dsp_processVec4Neon(s, gQ13, useLimiter, applyFade, fQ15);
                vst1_s16(samples + (f * 2u), out);
                vGainQ24 = vaddq_s32(vGainQ24, vGainStep2);
                if (applyFade) {
                    vFadeQ28 = vaddq_s32(vFadeQ28, vFadeStep2);
                }
            }
            gainQ24 = vgetq_lane_s32(vGainQ24, 0);
            if (applyFade) {
                fadeQ28 = vgetq_lane_s32(vFadeQ28, 0);
            }
        }
#endif
        for (; f < frames; ++f) {
            int16_t gQ13 = (int16_t) dsp_clampi32(gainQ24 >> 11, 0, 32767);
            int32_t fQ15 = applyFade ? dsp_clampi32(fadeQ28 >> 13, 0, 32768) : 32768;
            size_t idx = f * 2u;
            samples[idx] = dsp_processSampleScalar(samples[idx], gQ13, useLimiter, applyFade, fQ15);
            samples[idx + 1u] = dsp_processSampleScalar(samples[idx + 1u], gQ13, useLimiter, applyFade, fQ15);
            gainQ24 += gainStepQ24;
            if (applyFade) fadeQ28 += fadeStepQ28;
        }
    } else {
        for (; f < frames; ++f) {
            int16_t gQ13 = (int16_t) dsp_clampi32(gainQ24 >> 11, 0, 32767);
            int32_t fQ15 = applyFade ? dsp_clampi32(fadeQ28 >> 13, 0, 32768) : 32768;
            size_t base = f * (size_t) channels;
            for (int c = 0; c < channels; ++c) {
                samples[base + (size_t) c] = dsp_processSampleScalar(
                    samples[base + (size_t) c], gQ13, useLimiter, applyFade, fQ15);
            }
            gainQ24 += gainStepQ24;
            if (applyFade) fadeQ28 += fadeStepQ28;
        }
    }
}

static void dsp_applyGainSegment(
    int16_t *samples,
    size_t frames,
    int channels,
    int32_t gainQ24,
    int32_t gainStepQ24,
    bool useLimiter,
    bool applyFade,
    int32_t fadeQ28,
    int32_t fadeStepQ28)
{
    if (frames == 0) return;
    if (useLimiter) {
        if (applyFade) {
            dsp_applyGainSegmentImpl(samples, frames, channels, gainQ24, gainStepQ24, true, true, fadeQ28, fadeStepQ28);
        } else {
            dsp_applyGainSegmentImpl(samples, frames, channels, gainQ24, gainStepQ24, true, false, fadeQ28, fadeStepQ28);
        }
    } else {
        if (applyFade) {
            dsp_applyGainSegmentImpl(samples, frames, channels, gainQ24, gainStepQ24, false, true, fadeQ28, fadeStepQ28);
        } else {
            dsp_applyGainSegmentImpl(samples, frames, channels, gainQ24, gainStepQ24, false, false, fadeQ28, fadeStepQ28);
        }
    }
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
    state->eqMeterEnabled = true;
    state->sampleRate = DSP_DEFAULT_SAMPLE_RATE;
    state->agcGain = 1.0f;
    state->warmLpAlphaQ8 = WARM_EQ_ALPHA_44K_Q8;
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
    state->warmLpStateQ6[0] = 0;
    state->warmLpStateQ6[1] = 0;
    state->eqLowState = 0.0f;
    state->eqMidState = 0.0f;
    state->eqLowStateQ4 = 0;
    state->eqMidStateQ4 = 0;
    state->liveEqBars[0] = 0.15f;
    state->liveEqBars[1] = 0.15f;
    state->liveEqBars[2] = 0.15f;
}

void audio_dsp_resetWarmLp(AudioDspState *state) {
    if (state == NULL) return;
    state->warmLpState[0] = 0.0f;
    state->warmLpState[1] = 0.0f;
    state->warmLpStateQ6[0] = 0;
    state->warmLpStateQ6[1] = 0;
}

void audio_dsp_setSampleRate(AudioDspState *state, int sampleRate) {
    if (state == NULL) return;
    if (sampleRate <= 0) {
        sampleRate = DSP_DEFAULT_SAMPLE_RATE;
    }
    state->sampleRate = sampleRate;
    state->warmLpAlphaQ8 = dsp_computeWarmAlphaQ8(sampleRate);
}

void audio_dsp_setEqMeterEnabled(AudioDspState *state, bool enabled) {
    if (state == NULL) return;
    state->eqMeterEnabled = enabled;
    if (!enabled) {
        state->eqLowState = 0.0f;
        state->eqMidState = 0.0f;
        state->eqLowStateQ4 = 0;
        state->eqMidStateQ4 = 0;
    }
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

int16_t audio_dsp_softLimitGain(int16_t sample, float gain) {
    int32_t gainQ13 = (int32_t) lroundf(gain * 8192.0f);
    int64_t prod = (int64_t) sample * (int64_t) gainQ13;
    bool neg = (prod < 0);
    int64_t absProd = neg ? -prod : prod;
    int64_t ax64 = absProd >> 13;
    int32_t ax = (ax64 > 200000) ? 200000 : (int32_t) ax64;
    int32_t ay = dsp_softLimitAbsScalar(ax);
    return (int16_t) (neg ? -ay : ay);
}

int16_t audio_dsp_softLimitSample(int16_t sample, float fadeGain) {
    float fg = dsp_clampf(fadeGain, 0.0f, 1.0f);
    int32_t fadeQ15 = (int32_t) lroundf(fg * 32768.0f);
    return dsp_processSampleScalar(sample, LOUDNESS_BOOST_Q13, true, true, fadeQ15);
}

AudioDspResult audio_dsp_processPcm(AudioDspState *state, uint8_t *stream, size_t doneBytes, int totalLen, int channels) {
    AudioDspResult res = {false, false};
    if (state == NULL || stream == NULL || channels <= 0) {
        return res;
    }

    int16_t *samples = (int16_t *) (void *) stream;
    size_t frameBytes = sizeof(int16_t) * (size_t) channels;
    size_t frames = doneBytes / frameBytes;
    if (frames == 0) {
        return res;
    }

    // 1. Optional live 3-band EQ meter (100% skipped when display is OFF!)
    if (state->eqMeterEnabled) {
        dsp_updateEqMeter(state, samples, frames, channels);
    }

    // 2. Fixed-point RMS Auto-Leveler (NEON vmlal_s16 / bit-identical scalar C)
    float agcPrev = state->agcGain;
    float agcNext = 1.0f;
    if (state->autoLevelEnabled) {
        uint64_t sumSq = dsp_computeSumSq(samples, frames, channels);
        uint32_t meanSq = (uint32_t) (sumSq / (uint64_t) frames);
        if (meanSq >= AGC_NOISE_GATE_MSQ) {
            uint32_t rmsInt = dsp_isqrt32(meanSq);
            if (rmsInt > 0u) {
                float desired = dsp_clampf(AGC_TARGET_RMS_I16 / (float) rmsInt, AGC_MIN_GAIN, AGC_MAX_GAIN);
                float alpha = (desired < state->agcGain) ? AGC_ALPHA_DOWN : AGC_ALPHA_UP;
                state->agcGain += alpha * (desired - state->agcGain);
            }
        }
        agcNext = state->agcGain;
    } else {
        state->agcGain = 1.0f;
        agcPrev = 1.0f;
        agcNext = 1.0f;
    }

    if (!state->warmEqEnabled) {
        state->warmLpStateQ6[0] = 0;
        state->warmLpStateQ6[1] = 0;
        state->warmLpState[0] = 0.0f;
        state->warmLpState[1] = 0.0f;
    }

    bool hasFadeRamp = (state->gainStep != 0.0f);
    bool hasStaticFade = (state->gainCurrent < 0.9999f);
    bool needGainOrLimit = state->loudnessBoostEnabled ||
                           state->autoLevelEnabled ||
                           state->warmEqEnabled ||
                           hasFadeRamp ||
                           hasStaticFade ||
                           state->fadeAction != AUDIO_DSP_FADE_NONE;
    if (!needGainOrLimit) {
        return res;
    }

    // 3. Determine fade segment geometry once per block (handles even multi-hour sleep fades accurately!)
    size_t seg1Frames = frames;
    size_t seg2Frames = 0;
    bool fadeCompletesInBlock = false;
    bool stopAtCompletion = false;
    double fadeStart = (double) dsp_clampf(state->gainCurrent, 0.0f, 1.0f);
    double fadeStepD = (double) state->gainStep;
    double fadeTargetD = (double) dsp_clampf(state->gainTarget, 0.0f, 1.0f);

    if (hasFadeRamp) {
        double remaining = fadeTargetD - (double) state->gainCurrent;
        bool alreadyDone = (fadeStepD > 0.0 && remaining <= 0.0) ||
                           (fadeStepD < 0.0 && remaining >= 0.0);
        size_t rampFrames = 1;
        if (!alreadyDone) {
            double ratio = remaining / fadeStepD;
            if (ratio > (double) frames + 1.0) {
                rampFrames = frames + 1;
            } else {
                double adj = ratio - 1e-6;
                rampFrames = (adj <= 0.0) ? 1u : (size_t) ceil(adj);
                if (rampFrames < 1u) rampFrames = 1u;
            }
        }

        if (rampFrames <= frames) {
            fadeCompletesInBlock = true;
            seg1Frames = rampFrames;
            if (state->fadeAction == AUDIO_DSP_FADE_PAUSE || state->fadeAction == AUDIO_DSP_FADE_SLEEP) {
                stopAtCompletion = true;
                seg2Frames = 0;
            } else {
                seg2Frames = frames - rampFrames;
            }
        }
    }

    size_t activeFrames = stopAtCompletion ? seg1Frames : frames;

    // 4. Night Mode warm low-pass filter (integer 1-pole, skipped completely when off!)
    if (state->warmEqEnabled) {
        dsp_applyWarmLp(state, samples, activeFrames, channels);
    }

    // 5. Fixed-point Q13 gain + branchless integer soft-limiter + smooth fade ramp
    float boostMul = state->loudnessBoostEnabled ? LOUDNESS_BOOST_MUL : 1.0f;
    float totalStart = agcPrev * boostMul;
    float totalEnd = agcNext * boostMul;
    bool useLimiter = (totalStart > 1.01f) || (totalEnd > 1.01f);

    int32_t gainStartQ24 = (int32_t) lroundf(totalStart * 16777216.0f);
    int32_t gainEndQ24 = (int32_t) lroundf(totalEnd * 16777216.0f);
    int32_t gainStepQ24 = (frames > 0) ? (int32_t) ((int64_t) (gainEndQ24 - gainStartQ24) / (int64_t) frames) : 0;

    bool gainIsUnity = !useLimiter && (gainStartQ24 == (1 << 24)) && (gainStepQ24 == 0);

    if (hasFadeRamp) {
        int32_t fadeStartQ28 = (int32_t) llround(fadeStart * 268435456.0);
        int32_t fadeStepQ28 = (int32_t) llround(fadeStepD * 268435456.0);
        dsp_applyGainSegment(
            samples, seg1Frames, channels,
            gainStartQ24, gainStepQ24,
            useLimiter, true, fadeStartQ28, fadeStepQ28);

        if (seg2Frames > 0) {
            int32_t seg2GainQ24 = gainStartQ24 + (int32_t) ((int64_t) gainStepQ24 * (int64_t) seg1Frames);
            bool seg2ApplyFade = (fadeTargetD < 0.9999);
            int32_t seg2FadeQ28 = (int32_t) llround(fadeTargetD * 268435456.0);
            if (!gainIsUnity || seg2ApplyFade) {
                dsp_applyGainSegment(
                    samples + seg1Frames * (size_t) channels, seg2Frames, channels,
                    seg2GainQ24, gainStepQ24,
                    useLimiter, seg2ApplyFade, seg2FadeQ28, 0);
            }
        }

        if (fadeCompletesInBlock) {
            state->gainCurrent = state->gainTarget;
            state->gainStep = 0.0f;
            if (stopAtCompletion) {
                res.requestPause = true;
                if (state->fadeAction == AUDIO_DSP_FADE_SLEEP) {
                    state->sleepFadeCompleted = true;
                    res.sleepCompleted = true;
                }
                state->fadeAction = AUDIO_DSP_FADE_NONE;
                size_t usedBytes = seg1Frames * frameBytes;
                if (totalLen > 0 && usedBytes < (size_t) totalLen) {
                    memset(stream + usedBytes, 0, (size_t) totalLen - usedBytes);
                }
                return res;
            }
        } else {
            double nextGain = (double) state->gainCurrent + fadeStepD * (double) frames;
            state->gainCurrent = dsp_clampf((float) nextGain, 0.0f, 1.0f);
        }
    } else if (!gainIsUnity || hasStaticFade) {
        int32_t fadeQ28 = (int32_t) llround(fadeStart * 268435456.0);
        dsp_applyGainSegment(
            samples, frames, channels,
            gainStartQ24, gainStepQ24,
            useLimiter, hasStaticFade, fadeQ28, 0);
    }

    return res;
}
