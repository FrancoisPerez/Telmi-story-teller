#include "ui_anim.h"

#include <math.h>
#include <stdio.h>
#include <string.h>

#ifndef M_PI
#define M_PI 3.14159265358979323846
#endif

// Storybook Warm default tuning (220-260ms, critically damped, zero overshoot)
#define UI_SPRING_OMEGA_FOCUS 26.0f
#define UI_SPRING_OMEGA_LIFT  24.0f
#define UI_SPRING_OMEGA_HUD   28.0f
#define UI_SPRING_OMEGA_FILL  32.0f
#define UI_SPRING_OMEGA_AURA  15.0f

#define UI_AURA_DEFAULT_R 255.0f
#define UI_AURA_DEFAULT_G 210.0f
#define UI_AURA_DEFAULT_B 80.0f

#define UI_BOUNCE_DURATION_MS   220u
#define UI_BOUNCE_AMPLITUDE     18.0f
#define UI_WIGGLE_DURATION_MS   260u
#define UI_WIGGLE_AMPLITUDE     10.0f
#define UI_NUDGE_DURATION_MS    180u
#define UI_NUDGE_AMPLITUDE      8.0f
#define UI_TOAST_SLIDE_MS       190u
#define UI_STAR_POP_MS          340u
#define UI_AMBIENT_IDLE_MS      2200u
#define UI_AMBIENT_FADEOUT_MS   500u
#define UI_AMBIENT_GLOW_STEP_MS 66u // ~15fps low-power idle aura cadence
#define UI_AMBIENT_EQ_STEP_MS   48u // ~20fps live equalizer cadence

static float ui_clampf(float v, float lo, float hi) {
    if (v < lo) return lo;
    if (v > hi) return hi;
    return v;
}

float ui_anim_easeOutCubic(float t) {
    float c = ui_clampf(t, 0.0f, 1.0f);
    float u = 1.0f - c;
    return 1.0f - (u * u * u);
}

void ui_spring_init(UiSpring *s, float initial, float omega) {
    if (s == NULL) return;
    s->value = initial;
    s->velocity = 0.0f;
    s->target = initial;
    s->omega = omega > 1.0f ? omega : 24.0f;
    s->active = false;
}

void ui_spring_setTarget(UiSpring *s, float target, bool immediate) {
    if (s == NULL) return;
    s->target = target;
    if (immediate) {
        s->value = target;
        s->velocity = 0.0f;
        s->active = false;
    } else if (fabsf(s->value - target) > 0.001f || fabsf(s->velocity) > 0.001f) {
        s->active = true;
    }
}

bool ui_spring_step(UiSpring *s, float dtSec, float epsilonPos, float epsilonVel) {
    if (s == NULL || !s->active) return false;
    if (dtSec <= 0.0f) return false;
    if (dtSec > 0.05f) dtSec = 0.05f;

    float d = s->value - s->target;
    float w = s->omega;
    float e = expf(-w * dtSec);
    float c = s->velocity + w * d;

    s->value = s->target + (d + c * dtSec) * e;
    s->velocity = (s->velocity - c * w * dtSec) * e;

    if (fabsf(s->value - s->target) <= epsilonPos && fabsf(s->velocity) <= epsilonVel) {
        s->value = s->target;
        s->velocity = 0.0f;
        s->active = false;
    }
    return true;
}

UiRect ui_rect_lerp(UiRect a, UiRect b, float t) {
    float c = ui_clampf(t, 0.0f, 1.0f);
    UiRect r;
    r.x = (int) lroundf((float) a.x + (float) (b.x - a.x) * c);
    r.y = (int) lroundf((float) a.y + (float) (b.y - a.y) * c);
    r.w = (int) lroundf((float) a.w + (float) (b.w - a.w) * c);
    r.h = (int) lroundf((float) a.h + (float) (b.h - a.h) * c);
    return r;
}

void ui_anim_computePageDots(int currentPage, int totalPages, UiPageDots *out) {
    if (out == NULL) return;
    memset(out, 0, sizeof(*out));
    if (totalPages <= 1) {
        return;
    }
    if (currentPage < 0) currentPage = 0;
    if (currentPage >= totalPages) currentPage = totalPages - 1;

    const int maxDots = 7;
    if (totalPages <= maxDots) {
        out->count = totalPages;
        out->activeSlot = currentPage;
        for (int i = 0; i < totalPages; ++i) {
            out->dotScale[i] = (i == currentPage) ? 1.15f : 0.85f;
        }
        return;
    }

    // iOS Home Screen windowed dots: max 7 slots with tapered outer dots indicating overflow.
    int winStart = currentPage - 3;
    if (winStart < 0) winStart = 0;
    if (winStart > totalPages - maxDots) winStart = totalPages - maxDots;
    bool hasMoreLeft = (winStart > 0);
    bool hasMoreRight = (winStart + maxDots < totalPages);

    out->count = maxDots;
    out->activeSlot = currentPage - winStart;
    for (int i = 0; i < maxDots; ++i) {
        if (i == out->activeSlot) {
            out->dotScale[i] = 1.15f;
        } else if ((i == 0 && hasMoreLeft) || (i == maxDots - 1 && hasMoreRight)) {
            out->dotScale[i] = 0.55f;
        } else {
            out->dotScale[i] = 0.85f;
        }
    }
}

static bool ui_bounce_step(UiBounceAnim *b, uint32_t nowMs) {
    if (b == NULL || !b->active) return false;
    uint32_t elapsed = (nowMs >= b->startMs) ? (nowMs - b->startMs) : 0u;
    if (elapsed >= b->durationMs || b->durationMs == 0u) {
        b->offset = 0.0f;
        b->active = false;
        return true;
    }
    float t = (float) elapsed / (float) b->durationMs;
    if (b->isWiggle) {
        float env = (1.0f - t) * (1.0f - t);
        b->offset = b->amplitude * sinf(3.0f * 2.0f * (float) M_PI * t) * env;
    } else {
        b->offset = (float) b->dir * b->amplitude * sinf((float) M_PI * t) * (1.0f - t);
    }
    return true;
}

void ui_anim_init(UiAnimState *state, bool enabled) {
    if (state == NULL) return;
    memset(state, 0, sizeof(*state));
    state->enabled = enabled;
    ui_spring_init(&state->focus.x, 0.0f, UI_SPRING_OMEGA_FOCUS);
    ui_spring_init(&state->focus.y, 0.0f, UI_SPRING_OMEGA_FOCUS);
    ui_spring_init(&state->focus.lift, 1.0f, UI_SPRING_OMEGA_LIFT);
    ui_spring_init(&state->hud.barSlide, 0.0f, UI_SPRING_OMEGA_HUD);
    ui_spring_init(&state->hud.barFill, 0.0f, UI_SPRING_OMEGA_FILL);
    ui_spring_init(&state->hud.lockSlide, 0.0f, UI_SPRING_OMEGA_HUD);
    ui_spring_init(&state->ambient.auraR, UI_AURA_DEFAULT_R, UI_SPRING_OMEGA_AURA);
    ui_spring_init(&state->ambient.auraG, UI_AURA_DEFAULT_G, UI_SPRING_OMEGA_AURA);
    ui_spring_init(&state->ambient.auraB, UI_AURA_DEFAULT_B, UI_SPRING_OMEGA_AURA);
    state->ambient.eqBars[0] = 0.20f;
    state->ambient.eqBars[1] = 0.25f;
    state->ambient.eqBars[2] = 0.20f;
    state->ambient.eqLiveTargets[0] = 0.20f;
    state->ambient.eqLiveTargets[1] = 0.25f;
    state->ambient.eqLiveTargets[2] = 0.20f;
}

void ui_anim_setEnabled(UiAnimState *state, bool enabled) {
    if (state == NULL) return;
    state->enabled = enabled;
    if (!enabled) {
        ui_anim_cancelTransition(state);
        ui_anim_focusCancel(state);
        state->screenBounce.active = false;
        state->screenBounce.offset = 0.0f;
        state->hud.barNudge.active = false;
        state->hud.barNudge.offset = 0.0f;
        state->hud.lockWiggle.active = false;
        state->hud.lockWiggle.offset = 0.0f;
        state->toast.active = false;
        state->toast.slide = 0.0f;
        state->starPop.active = false;
        state->ambient.glowActive = false;
        state->ambient.glowIntensity = 0.0f;
        ui_spring_setTarget(&state->focus.lift, 1.0f, true);
        state->focus.liftActive = false;
        ui_spring_setTarget(&state->hud.barSlide, state->hud.barSlide.target, true);
        ui_spring_setTarget(&state->hud.barFill, state->hud.barFill.target, true);
        ui_spring_setTarget(&state->hud.lockSlide, state->hud.lockSlide.target, true);
        ui_spring_setTarget(&state->ambient.auraR, state->ambient.auraR.target, true);
        ui_spring_setTarget(&state->ambient.auraG, state->ambient.auraG.target, true);
        ui_spring_setTarget(&state->ambient.auraB, state->ambient.auraB.target, true);
    }
}

bool ui_anim_isEnabled(const UiAnimState *state) {
    return state != NULL && state->enabled;
}

static void ui_anim_seedTickIfIdle(UiAnimState *state, bool wasActive, uint32_t nowMs) {
    if (!wasActive && state != NULL) {
        state->lastTickMs = nowMs;
    }
}

void ui_anim_startTransition(UiAnimState *state, UiTransitionType type, uint32_t nowMs,
                             uint32_t durationMs, UiRect heroRect) {
    if (state == NULL) return;
    if (!state->enabled || type == UI_TRANS_NONE || durationMs == 0u) {
        state->transition.type = UI_TRANS_NONE;
        state->transition.progress = 1.0f;
        state->transition.active = false;
        return;
    }
    bool wasActive = ui_anim_isActive(state);
    state->focus.active = false;
    state->screenBounce.active = false;
    state->screenBounce.offset = 0.0f;

    state->transition.type = type;
    state->transition.startMs = nowMs;
    state->transition.durationMs = durationMs;
    state->transition.progress = 0.0f;
    state->transition.heroRect = heroRect;
    state->transition.active = true;
    ui_anim_seedTickIfIdle(state, wasActive, nowMs);
}

void ui_anim_cancelTransition(UiAnimState *state) {
    if (state == NULL) return;
    state->transition.type = UI_TRANS_NONE;
    state->transition.progress = 1.0f;
    state->transition.active = false;
}

void ui_anim_focusMove(UiAnimState *state, int fromX, int fromY, int toX, int toY,
                       int w, int h, uint32_t nowMs) {
    if (state == NULL) return;
    state->focus.w = w;
    state->focus.h = h;
    if (!state->enabled || (fromX == toX && fromY == toY)) {
        state->focus.x.value = (float) toX;
        state->focus.x.velocity = 0.0f;
        state->focus.x.target = (float) toX;
        state->focus.x.active = false;
        state->focus.y.value = (float) toY;
        state->focus.y.velocity = 0.0f;
        state->focus.y.target = (float) toY;
        state->focus.y.active = false;
        state->focus.active = false;
        ui_spring_setTarget(&state->focus.lift, 1.0f, true);
        state->focus.liftActive = false;
        return;
    }

    bool wasActive = ui_anim_isActive(state);
    if (!state->focus.active) {
        ui_spring_init(&state->focus.x, (float) fromX, UI_SPRING_OMEGA_FOCUS);
        ui_spring_init(&state->focus.y, (float) fromY, UI_SPRING_OMEGA_FOCUS);
    }
    ui_spring_setTarget(&state->focus.x, (float) toX, false);
    ui_spring_setTarget(&state->focus.y, (float) toY, false);
    state->focus.active = state->focus.x.active || state->focus.y.active;

    // Gentle tactile card pick-up pop as focus arrives on the new book!
    ui_spring_init(&state->focus.lift, 0.25f, UI_SPRING_OMEGA_LIFT);
    ui_spring_setTarget(&state->focus.lift, 1.0f, false);
    state->focus.liftActive = true;
    ui_anim_seedTickIfIdle(state, wasActive, nowMs);
}

void ui_anim_focusTriggerLift(UiAnimState *state, uint32_t nowMs) {
    if (state == NULL) return;
    if (!state->enabled) {
        ui_spring_setTarget(&state->focus.lift, 1.0f, true);
        state->focus.liftActive = false;
        return;
    }
    bool wasActive = ui_anim_isActive(state);
    ui_spring_init(&state->focus.lift, 0.0f, UI_SPRING_OMEGA_LIFT);
    ui_spring_setTarget(&state->focus.lift, 1.0f, false);
    state->focus.liftActive = true;
    ui_anim_seedTickIfIdle(state, wasActive, nowMs);
}

void ui_anim_focusCancel(UiAnimState *state) {
    if (state == NULL) return;
    state->focus.active = false;
    state->focus.x.active = false;
    state->focus.y.active = false;
    state->focus.x.velocity = 0.0f;
    state->focus.y.velocity = 0.0f;
    state->focus.lift.value = 1.0f;
    state->focus.lift.velocity = 0.0f;
    state->focus.lift.target = 1.0f;
    state->focus.lift.active = false;
    state->focus.liftActive = false;
}

void ui_anim_triggerScreenBounce(UiAnimState *state, int dirX, uint32_t nowMs) {
    if (state == NULL || !state->enabled || dirX == 0) return;
    bool wasActive = ui_anim_isActive(state);
    state->screenBounce.active = true;
    state->screenBounce.isWiggle = false;
    state->screenBounce.dir = dirX > 0 ? 1 : -1;
    state->screenBounce.amplitude = UI_BOUNCE_AMPLITUDE;
    state->screenBounce.startMs = nowMs;
    state->screenBounce.durationMs = UI_BOUNCE_DURATION_MS;
    state->screenBounce.offset = 0.0f;
    ui_anim_seedTickIfIdle(state, wasActive, nowMs);
}

void ui_anim_triggerLockWiggle(UiAnimState *state, uint32_t nowMs) {
    if (state == NULL || !state->enabled) return;
    bool wasActive = ui_anim_isActive(state);
    state->hud.lockWiggle.active = true;
    state->hud.lockWiggle.isWiggle = true;
    state->hud.lockWiggle.dir = 1;
    state->hud.lockWiggle.amplitude = UI_WIGGLE_AMPLITUDE;
    state->hud.lockWiggle.startMs = nowMs;
    state->hud.lockWiggle.durationMs = UI_WIGGLE_DURATION_MS;
    state->hud.lockWiggle.offset = 0.0f;
    ui_anim_seedTickIfIdle(state, wasActive, nowMs);
}

void ui_anim_triggerBarNudge(UiAnimState *state, int dirY, uint32_t nowMs) {
    if (state == NULL || !state->enabled || dirY == 0) return;
    bool wasActive = ui_anim_isActive(state);
    state->hud.barNudge.active = true;
    state->hud.barNudge.isWiggle = false;
    state->hud.barNudge.dir = dirY > 0 ? 1 : -1;
    state->hud.barNudge.amplitude = UI_NUDGE_AMPLITUDE;
    state->hud.barNudge.startMs = nowMs;
    state->hud.barNudge.durationMs = UI_NUDGE_DURATION_MS;
    state->hud.barNudge.offset = 0.0f;
    ui_anim_seedTickIfIdle(state, wasActive, nowMs);
}

void ui_anim_showToast(UiAnimState *state, const char *text, uint32_t holdMs, uint32_t nowMs) {
    if (state == NULL || text == NULL || text[0] == '\0') return;
    snprintf(state->toast.text, sizeof(state->toast.text), "%s", text);
    state->toast.holdMs = holdMs > 0 ? holdMs : 1000u;
    if (!state->enabled) {
        state->toast.active = false;
        state->toast.slide = 0.0f;
        return;
    }
    bool wasActive = ui_anim_isActive(state);
    // If pill is already visible, refresh hold time cleanly without bouncing back up!
    if (state->toast.active && state->toast.slide >= 0.85f) {
        state->toast.startMs = (nowMs >= UI_TOAST_SLIDE_MS) ? (nowMs - UI_TOAST_SLIDE_MS) : 0u;
        state->toast.slide = 1.0f;
    } else {
        state->toast.startMs = nowMs;
        state->toast.slide = 0.0f;
    }
    state->toast.active = true;
    ui_anim_seedTickIfIdle(state, wasActive, nowMs);
}

void ui_anim_setHoldRing(UiAnimState *state, bool active, int cx, int cy, int radius, float progress) {
    if (state == NULL) return;
    state->holdRing.active = active;
    state->holdRing.cx = cx;
    state->holdRing.cy = cy;
    state->holdRing.radius = radius > 4 ? radius : 24;
    state->holdRing.progress = ui_clampf(progress, 0.0f, 1.0f);
}

void ui_anim_triggerStarPop(UiAnimState *state, int cx, int cy, bool added, uint32_t nowMs) {
    if (state == NULL || !state->enabled) return;
    bool wasActive = ui_anim_isActive(state);
    state->starPop.active = true;
    state->starPop.added = added;
    state->starPop.cx = cx;
    state->starPop.cy = cy;
    state->starPop.startMs = nowMs;
    state->starPop.durationMs = UI_STAR_POP_MS;
    state->starPop.progress = 0.0f;
    ui_anim_seedTickIfIdle(state, wasActive, nowMs);
}

void ui_anim_setAmbientGlow(UiAnimState *state, bool enabled, uint32_t nowMs) {
    if (state == NULL) return;
    state->ambient.glowEnabled = enabled && state->enabled;
    if (state->ambient.glowEnabled) {
        state->ambient.lastActivityMs = nowMs;
        state->ambient.glowActive = true;
    } else {
        state->ambient.glowActive = false;
        state->ambient.glowIntensity = 0.0f;
    }
}

void ui_anim_touchActivity(UiAnimState *state, uint32_t nowMs) {
    if (state == NULL) return;
    state->ambient.lastActivityMs = nowMs;
    if (state->ambient.glowEnabled && state->enabled) {
        state->ambient.glowActive = true;
    }
}

void ui_anim_setAuraColor(UiAnimState *state, uint8_t r, uint8_t g, uint8_t b, uint32_t nowMs) {
    if (state == NULL) return;
    bool wasActive = ui_anim_isActive(state);
    bool immediate = !state->enabled;
    ui_spring_setTarget(&state->ambient.auraR, (float) r, immediate);
    ui_spring_setTarget(&state->ambient.auraG, (float) g, immediate);
    ui_spring_setTarget(&state->ambient.auraB, (float) b, immediate);
    if (!wasActive && !immediate &&
        (state->ambient.auraR.active || state->ambient.auraG.active || state->ambient.auraB.active)) {
        state->lastTickMs = nowMs;
    }
}

void ui_anim_extractAccentColor(const uint32_t *pixels, int w, int h, int pitchPixels,
                                uint32_t rShift, uint32_t gShift, uint32_t bShift,
                                uint8_t *outR, uint8_t *outG, uint8_t *outB) {
    if (outR) *outR = (uint8_t) UI_AURA_DEFAULT_R;
    if (outG) *outG = (uint8_t) UI_AURA_DEFAULT_G;
    if (outB) *outB = (uint8_t) UI_AURA_DEFAULT_B;
    if (pixels == NULL || w <= 0 || h <= 0 || pitchPixels < w) {
        return;
    }

    // 12-bucket hue histogram (30 deg each) picks the single dominant vibrant jewel tone
    // without averaging opposing colors into muddy brown.
    float bucketWeight[12] = {0};
    float bucketR[12] = {0};
    float bucketG[12] = {0};
    float bucketB[12] = {0};

    int marginX = w / 8;
    int marginY = h / 8;
    int xStart = marginX;
    int xEnd = w - marginX;
    int yStart = marginY;
    int yEnd = h - marginY;
    if (xEnd <= xStart) { xStart = 0; xEnd = w; }
    if (yEnd <= yStart) { yStart = 0; yEnd = h; }

    int stepX = (xEnd - xStart) > 48 ? 4 : 1;
    int stepY = (yEnd - yStart) > 48 ? 4 : 1;

    for (int y = yStart; y < yEnd; y += stepY) {
        const uint32_t *row = pixels + (size_t) y * (size_t) pitchPixels;
        for (int x = xStart; x < xEnd; x += stepX) {
            uint32_t px = row[x];
            float rf = (float) ((px >> rShift) & 0xFFu) / 255.0f;
            float gf = (float) ((px >> gShift) & 0xFFu) / 255.0f;
            float bf = (float) ((px >> bShift) & 0xFFu) / 255.0f;

            float maxC = rf;
            if (gf > maxC) maxC = gf;
            if (bf > maxC) maxC = bf;
            float minC = rf;
            if (gf < minC) minC = gf;
            if (bf < minC) minC = bf;

            float delta = maxC - minC;
            // Skip near-black, pure white, or low-saturation greys/backgrounds
            if (maxC < 0.18f || minC > 0.88f || delta < 0.08f) {
                continue;
            }
            float sat = delta / maxC;
            if (sat < 0.22f) {
                continue;
            }

            float hue = 0.0f;
            if (maxC == rf) {
                hue = (gf - bf) / delta;
                if (hue < 0.0f) hue += 6.0f;
            } else if (maxC == gf) {
                hue = 2.0f + (bf - rf) / delta;
            } else {
                hue = 4.0f + (rf - gf) / delta;
            }
            int bucket = (int) (hue * 2.0f);
            if (bucket < 0) bucket = 0;
            if (bucket >= 12) bucket = 11;

            float weight = sat * sat * (0.4f + 0.6f * maxC);
            bucketWeight[bucket] += weight;
            bucketR[bucket] += rf * weight;
            bucketG[bucket] += gf * weight;
            bucketB[bucket] += bf * weight;
        }
    }

    int best = -1;
    float bestWeight = 1.2f; // Minimum threshold so B&W / monochrome covers keep cozy Telmi Gold
    for (int i = 0; i < 12; ++i) {
        if (bucketWeight[i] > bestWeight) {
            bestWeight = bucketWeight[i];
            best = i;
        }
    }
    if (best < 0) {
        return;
    }

    float r = bucketR[best] / bestWeight;
    float g = bucketG[best] / bestWeight;
    float b = bucketB[best] / bestWeight;

    // Convert winning RGB to HSV and gently lift into a luminous storybook jewel glow
    // that reads warmly against TelmiOS's deep dark-purple (#25103A) background.
    float maxC = r;
    if (g > maxC) maxC = g;
    if (b > maxC) maxC = b;
    float minC = r;
    if (g < minC) minC = g;
    if (b < minC) minC = b;
    float delta = maxC - minC;
    if (delta < 0.001f || maxC < 0.001f) {
        return;
    }

    float h6 = 0.0f;
    if (maxC == r) {
        h6 = (g - b) / delta;
        if (h6 < 0.0f) h6 += 6.0f;
    } else if (maxC == g) {
        h6 = 2.0f + (b - r) / delta;
    } else {
        h6 = 4.0f + (r - g) / delta;
    }
    float s = ui_clampf(delta / maxC, 0.58f, 0.90f);
    float v = ui_clampf(maxC, 0.84f, 1.00f);

    int sector = (int) floorf(h6) % 6;
    if (sector < 0) sector += 6;
    float f = h6 - floorf(h6);
    float p = v * (1.0f - s);
    float q = v * (1.0f - s * f);
    float t = v * (1.0f - s * (1.0f - f));

    float or_ = v, og_ = t, ob_ = p;
    switch (sector) {
        case 0: or_ = v; og_ = t; ob_ = p; break;
        case 1: or_ = q; og_ = v; ob_ = p; break;
        case 2: or_ = p; og_ = v; ob_ = t; break;
        case 3: or_ = p; og_ = q; ob_ = v; break;
        case 4: or_ = t; og_ = p; ob_ = v; break;
        default: or_ = v; og_ = p; ob_ = q; break;
    }

    if (outR) *outR = (uint8_t) ui_clampf(or_ * 255.0f, 0.0f, 255.0f);
    if (outG) *outG = (uint8_t) ui_clampf(og_ * 255.0f, 0.0f, 255.0f);
    if (outB) *outB = (uint8_t) ui_clampf(ob_ * 255.0f, 0.0f, 255.0f);
}

void ui_anim_setAmbientEq(UiAnimState *state, bool enabled, uint32_t nowMs) {
    if (state == NULL) return;
    state->ambient.eqEnabled = enabled && state->enabled;
    if (state->ambient.eqEnabled) {
        state->ambient.lastAmbientTickMs = nowMs;
    } else {
        state->ambient.eqUseLive = false;
    }
}

void ui_anim_setLiveEqBars(UiAnimState *state, const float bars[3], bool hasLiveAudio) {
    if (state == NULL) return;
    state->ambient.eqUseLive = hasLiveAudio && (bars != NULL);
    if (state->ambient.eqUseLive) {
        for (int i = 0; i < 3; ++i) {
            state->ambient.eqLiveTargets[i] = ui_clampf(bars[i], 0.14f, 1.0f);
        }
    }
}

void ui_anim_hudSyncBar(UiAnimState *state, UiHudBarKind kind, bool visible,
                        int fillHeight, int maxHeight, uint32_t nowMs) {
    if (state == NULL) return;
    bool wasActive = ui_anim_isActive(state);
    bool immediate = !state->enabled;
    if (visible && kind != UI_HUD_BAR_NONE) {
        bool kindChanged = (state->hud.barKind != kind) || (state->hud.barSlide.value < 0.05f);
        state->hud.barKind = kind;
        state->hud.barMaxHeight = maxHeight;
        ui_spring_setTarget(&state->hud.barSlide, 1.0f, immediate);
        ui_spring_setTarget(&state->hud.barFill, (float) fillHeight, immediate || kindChanged);
    } else {
        ui_spring_setTarget(&state->hud.barSlide, 0.0f, immediate);
        if (immediate) {
            state->hud.barKind = UI_HUD_BAR_NONE;
        }
    }
    // Only seed lastTickMs when transitioning from idle -> active so we never clobber dt!
    if (!wasActive && !immediate && (state->hud.barSlide.active || state->hud.barFill.active)) {
        state->lastTickMs = nowMs;
    }
}

void ui_anim_hudSyncLock(UiAnimState *state, bool visible, bool isLocked, uint32_t nowMs) {
    if (state == NULL) return;
    bool wasActive = ui_anim_isActive(state);
    bool immediate = !state->enabled;
    if (visible) {
        state->hud.lockWasLocked = isLocked;
        ui_spring_setTarget(&state->hud.lockSlide, 1.0f, immediate);
    } else {
        ui_spring_setTarget(&state->hud.lockSlide, 0.0f, immediate);
    }
    if (!wasActive && !immediate && state->hud.lockSlide.active) {
        state->lastTickMs = nowMs;
    }
}

bool ui_anim_tick(UiAnimState *state, uint32_t nowMs) {
    if (state == NULL) return false;
    uint32_t dtMs = (nowMs >= state->lastTickMs) ? (nowMs - state->lastTickMs) : 0u;
    if (dtMs == 0u) dtMs = 16u;
    if (dtMs > 50u) dtMs = 50u;
    float dtSec = (float) dtMs / 1000.0f;
    state->lastTickMs = nowMs;

    bool changed = false;

    if (state->transition.active) {
        uint32_t elapsed = (nowMs >= state->transition.startMs) ? (nowMs - state->transition.startMs) : 0u;
        if (elapsed >= state->transition.durationMs || state->transition.durationMs == 0u) {
            state->transition.progress = 1.0f;
            state->transition.active = false;
        } else {
            float raw = (float) elapsed / (float) state->transition.durationMs;
            state->transition.progress = ui_anim_easeOutCubic(raw);
        }
        changed = true;
    }

    if (state->focus.active) {
        bool mx = ui_spring_step(&state->focus.x, dtSec, 0.35f, 1.0f);
        bool my = ui_spring_step(&state->focus.y, dtSec, 0.35f, 1.0f);
        state->focus.active = state->focus.x.active || state->focus.y.active;
        if (mx || my) changed = true;
    }

    if (state->focus.liftActive) {
        bool ml = ui_spring_step(&state->focus.lift, dtSec, 0.005f, 0.02f);
        state->focus.liftActive = state->focus.lift.active;
        if (ml) changed = true;
    }

    if (ui_bounce_step(&state->screenBounce, nowMs)) {
        changed = true;
    }

    if (ui_spring_step(&state->hud.barSlide, dtSec, 0.005f, 0.02f)) {
        changed = true;
        if (!state->hud.barSlide.active && state->hud.barSlide.value <= 0.01f) {
            state->hud.barKind = UI_HUD_BAR_NONE;
        }
    }
    if (ui_spring_step(&state->hud.barFill, dtSec, 0.4f, 1.0f)) {
        changed = true;
    }
    if (ui_bounce_step(&state->hud.barNudge, nowMs)) {
        changed = true;
    }
    if (ui_spring_step(&state->hud.lockSlide, dtSec, 0.005f, 0.02f)) {
        changed = true;
    }
    if (ui_bounce_step(&state->hud.lockWiggle, nowMs)) {
        changed = true;
    }

    if (ui_spring_step(&state->ambient.auraR, dtSec, 0.8f, 1.5f)) changed = true;
    if (ui_spring_step(&state->ambient.auraG, dtSec, 0.8f, 1.5f)) changed = true;
    if (ui_spring_step(&state->ambient.auraB, dtSec, 0.8f, 1.5f)) changed = true;

    if (state->toast.active) {
        uint32_t elapsed = (nowMs >= state->toast.startMs) ? (nowMs - state->toast.startMs) : 0u;
        uint32_t total = UI_TOAST_SLIDE_MS + state->toast.holdMs + UI_TOAST_SLIDE_MS;
        if (elapsed >= total) {
            state->toast.slide = 0.0f;
            state->toast.active = false;
        } else if (elapsed < UI_TOAST_SLIDE_MS) {
            state->toast.slide = ui_anim_easeOutCubic((float) elapsed / (float) UI_TOAST_SLIDE_MS);
        } else if (elapsed < UI_TOAST_SLIDE_MS + state->toast.holdMs) {
            state->toast.slide = 1.0f;
        } else {
            float outT = (float) (elapsed - UI_TOAST_SLIDE_MS - state->toast.holdMs) / (float) UI_TOAST_SLIDE_MS;
            state->toast.slide = 1.0f - ui_anim_easeOutCubic(outT);
        }
        changed = true;
    }

    if (state->starPop.active) {
        uint32_t elapsed = (nowMs >= state->starPop.startMs) ? (nowMs - state->starPop.startMs) : 0u;
        if (elapsed >= state->starPop.durationMs || state->starPop.durationMs == 0u) {
            state->starPop.progress = 1.0f;
            state->starPop.active = false;
        } else {
            state->starPop.progress = ui_anim_easeOutCubic((float) elapsed / (float) state->starPop.durationMs);
        }
        changed = true;
    }

    // Smart Low-Power Ambient (~15fps idle aura for 2.2s, ~20fps live EQ when no 60fps interactive motion runs)
    if (state->enabled && (state->ambient.glowActive || state->ambient.eqEnabled)) {
        bool highRate = ui_anim_isActive(state);
        uint32_t ambDt = (nowMs >= state->ambient.lastAmbientTickMs) ? (nowMs - state->ambient.lastAmbientTickMs) : 0u;
        uint32_t stepMs = state->ambient.eqEnabled ? UI_AMBIENT_EQ_STEP_MS : UI_AMBIENT_GLOW_STEP_MS;
        if (highRate || ambDt >= stepMs) {
            state->ambient.lastAmbientTickMs = nowMs;
            if (state->ambient.glowActive) {
                uint32_t idleMs = (nowMs >= state->ambient.lastActivityMs) ? (nowMs - state->ambient.lastActivityMs) : 0u;
                if (idleMs >= UI_AMBIENT_IDLE_MS + UI_AMBIENT_FADEOUT_MS) {
                    state->ambient.glowIntensity = 0.0f;
                    state->ambient.glowActive = false;
                } else {
                    float fade = 1.0f;
                    if (idleMs > UI_AMBIENT_IDLE_MS) {
                        fade = 1.0f - (float) (idleMs - UI_AMBIENT_IDLE_MS) / (float) UI_AMBIENT_FADEOUT_MS;
                    }
                    // Gentle 2.2s warm breathing wave in [0..1]
                    float wave = 0.5f + 0.5f * sinf((float) nowMs * (2.0f * (float) M_PI / 2200.0f));
                    state->ambient.glowIntensity = wave * fade;
                }
                changed = true;
            }
            if (state->ambient.eqEnabled) {
                if (state->ambient.eqUseLive) {
                    for (int i = 0; i < 3; ++i) {
                        float tgt = state->ambient.eqLiveTargets[i];
                        float alpha = (tgt > state->ambient.eqBars[i]) ? 0.58f : 0.30f;
                        state->ambient.eqBars[i] += alpha * (tgt - state->ambient.eqBars[i]);
                    }
                } else {
                    float t = (float) nowMs / 1000.0f;
                    state->ambient.eqBars[0] = 0.25f + 0.70f * (0.5f + 0.5f * sinf(t * 7.2f));
                    state->ambient.eqBars[1] = 0.30f + 0.68f * (0.5f + 0.5f * sinf(t * 9.6f + 1.4f));
                    state->ambient.eqBars[2] = 0.22f + 0.72f * (0.5f + 0.5f * sinf(t * 6.1f + 2.8f));
                }
                changed = true;
            }
        }
    }

    return changed;
}

bool ui_anim_isActive(const UiAnimState *state) {
    if (state == NULL || !state->enabled) return false;
    return state->transition.active ||
           state->focus.active ||
           state->focus.liftActive ||
           state->screenBounce.active ||
           state->hud.barSlide.active ||
           state->hud.barFill.active ||
           state->hud.barNudge.active ||
           state->hud.lockSlide.active ||
           state->hud.lockWiggle.active ||
           state->toast.active ||
           state->starPop.active ||
           (state->ambient.glowEnabled &&
            (state->ambient.auraR.active || state->ambient.auraG.active || state->ambient.auraB.active));
}

bool ui_anim_isAmbientActive(const UiAnimState *state) {
    if (state == NULL || !state->enabled) return false;
    return state->ambient.glowActive || state->ambient.eqEnabled;
}

uint32_t ui_anim_ambientWaitMs(const UiAnimState *state, uint32_t nowMs) {
    if (!ui_anim_isAmbientActive(state)) return 0u;
    uint32_t stepMs = state->ambient.eqEnabled ? UI_AMBIENT_EQ_STEP_MS : UI_AMBIENT_GLOW_STEP_MS;
    uint32_t elapsed = (nowMs >= state->ambient.lastAmbientTickMs)
                           ? (nowMs - state->ambient.lastAmbientTickMs)
                           : 0u;
    if (elapsed >= stepMs) return 0u;
    return (stepMs - elapsed) + 1u;
}
