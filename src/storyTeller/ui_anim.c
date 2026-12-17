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

#define UI_BOUNCE_DURATION_MS   220u
#define UI_BOUNCE_AMPLITUDE     18.0f
#define UI_WIGGLE_DURATION_MS   260u
#define UI_WIGGLE_AMPLITUDE     10.0f
#define UI_NUDGE_DURATION_MS    180u
#define UI_NUDGE_AMPLITUDE      8.0f
#define UI_TOAST_SLIDE_MS       190u
#define UI_STAR_POP_MS          340u
#define UI_AMBIENT_IDLE_MS      6000u
#define UI_AMBIENT_FADEOUT_MS   500u
#define UI_AMBIENT_STEP_MS      48u // ~20fps low-power ambient cadence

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
    state->ambient.eqBars[0] = 0.35f;
    state->ambient.eqBars[1] = 0.70f;
    state->ambient.eqBars[2] = 0.45f;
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

void ui_anim_setAmbientEq(UiAnimState *state, bool enabled, uint32_t nowMs) {
    if (state == NULL) return;
    state->ambient.eqEnabled = enabled && state->enabled;
    if (state->ambient.eqEnabled) {
        state->ambient.lastAmbientTickMs = nowMs;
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

    // Smart Low-Power Ambient (~20fps cadence when no 60fps interactive motion is running)
    if (state->enabled && (state->ambient.glowActive || state->ambient.eqEnabled)) {
        bool highRate = ui_anim_isActive(state);
        uint32_t ambDt = (nowMs >= state->ambient.lastAmbientTickMs) ? (nowMs - state->ambient.lastAmbientTickMs) : 0u;
        if (highRate || ambDt >= UI_AMBIENT_STEP_MS) {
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
                float t = (float) nowMs / 1000.0f;
                state->ambient.eqBars[0] = 0.25f + 0.70f * (0.5f + 0.5f * sinf(t * 7.2f));
                state->ambient.eqBars[1] = 0.30f + 0.68f * (0.5f + 0.5f * sinf(t * 9.6f + 1.4f));
                state->ambient.eqBars[2] = 0.22f + 0.72f * (0.5f + 0.5f * sinf(t * 6.1f + 2.8f));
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
           state->starPop.active;
}

bool ui_anim_isAmbientActive(const UiAnimState *state) {
    if (state == NULL || !state->enabled) return false;
    return state->ambient.glowActive || state->ambient.eqEnabled;
}
