#include "ui_anim.h"

#include <math.h>
#include <string.h>

#ifndef M_PI
#define M_PI 3.14159265358979323846
#endif

// Storybook Warm default tuning (220-260ms, critically damped, zero overshoot)
#define UI_SPRING_OMEGA_FOCUS 26.0f
#define UI_SPRING_OMEGA_HUD   28.0f
#define UI_SPRING_OMEGA_FILL  32.0f

#define UI_BOUNCE_DURATION_MS 220u
#define UI_BOUNCE_AMPLITUDE   18.0f
#define UI_WIGGLE_DURATION_MS 260u
#define UI_WIGGLE_AMPLITUDE   10.0f
#define UI_NUDGE_DURATION_MS  180u
#define UI_NUDGE_AMPLITUDE    8.0f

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

    // Closed-form exact critically-damped harmonic oscillator (zeta = 1.0):
    // Unconditionally stable for any dt, zero overshoot, C1 continuous on retarget.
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
        // 3 gentle diminishing horizontal shakes (iOS locked-icon feel)
        float env = (1.0f - t) * (1.0f - t);
        b->offset = b->amplitude * sinf(3.0f * 2.0f * (float) M_PI * t) * env;
    } else {
        // Single-arch soft rubber-band pull & return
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
    ui_spring_init(&state->hud.barSlide, 0.0f, UI_SPRING_OMEGA_HUD);
    ui_spring_init(&state->hud.barFill, 0.0f, UI_SPRING_OMEGA_FILL);
    ui_spring_init(&state->hud.lockSlide, 0.0f, UI_SPRING_OMEGA_HUD);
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
        ui_spring_setTarget(&state->hud.barSlide, state->hud.barSlide.target, true);
        ui_spring_setTarget(&state->hud.barFill, state->hud.barFill.target, true);
        ui_spring_setTarget(&state->hud.lockSlide, state->hud.lockSlide.target, true);
    }
}

bool ui_anim_isEnabled(const UiAnimState *state) {
    return state != NULL && state->enabled;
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
    // Any full-screen transition supersedes an in-flight focus glide or edge bounce.
    state->focus.active = false;
    state->screenBounce.active = false;
    state->screenBounce.offset = 0.0f;

    state->transition.type = type;
    state->transition.startMs = nowMs;
    state->transition.durationMs = durationMs;
    state->transition.progress = 0.0f;
    state->transition.heroRect = heroRect;
    state->transition.active = true;
    state->lastTickMs = nowMs;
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
        return;
    }

    if (!state->focus.active) {
        ui_spring_init(&state->focus.x, (float) fromX, UI_SPRING_OMEGA_FOCUS);
        ui_spring_init(&state->focus.y, (float) fromY, UI_SPRING_OMEGA_FOCUS);
    }
    // Live-retarget preserving current position & velocity!
    ui_spring_setTarget(&state->focus.x, (float) toX, false);
    ui_spring_setTarget(&state->focus.y, (float) toY, false);
    state->focus.active = state->focus.x.active || state->focus.y.active;
    state->lastTickMs = nowMs;
}

void ui_anim_focusCancel(UiAnimState *state) {
    if (state == NULL) return;
    state->focus.active = false;
    state->focus.x.active = false;
    state->focus.y.active = false;
    state->focus.x.velocity = 0.0f;
    state->focus.y.velocity = 0.0f;
}

void ui_anim_triggerScreenBounce(UiAnimState *state, int dirX, uint32_t nowMs) {
    if (state == NULL || !state->enabled || dirX == 0) return;
    state->screenBounce.active = true;
    state->screenBounce.isWiggle = false;
    state->screenBounce.dir = dirX > 0 ? 1 : -1;
    state->screenBounce.amplitude = UI_BOUNCE_AMPLITUDE;
    state->screenBounce.startMs = nowMs;
    state->screenBounce.durationMs = UI_BOUNCE_DURATION_MS;
    state->screenBounce.offset = 0.0f;
    state->lastTickMs = nowMs;
}

void ui_anim_triggerLockWiggle(UiAnimState *state, uint32_t nowMs) {
    if (state == NULL || !state->enabled) return;
    state->hud.lockWiggle.active = true;
    state->hud.lockWiggle.isWiggle = true;
    state->hud.lockWiggle.dir = 1;
    state->hud.lockWiggle.amplitude = UI_WIGGLE_AMPLITUDE;
    state->hud.lockWiggle.startMs = nowMs;
    state->hud.lockWiggle.durationMs = UI_WIGGLE_DURATION_MS;
    state->hud.lockWiggle.offset = 0.0f;
    state->lastTickMs = nowMs;
}

void ui_anim_triggerBarNudge(UiAnimState *state, int dirY, uint32_t nowMs) {
    if (state == NULL || !state->enabled || dirY == 0) return;
    state->hud.barNudge.active = true;
    state->hud.barNudge.isWiggle = false;
    state->hud.barNudge.dir = dirY > 0 ? 1 : -1;
    state->hud.barNudge.amplitude = UI_NUDGE_AMPLITUDE;
    state->hud.barNudge.startMs = nowMs;
    state->hud.barNudge.durationMs = UI_NUDGE_DURATION_MS;
    state->hud.barNudge.offset = 0.0f;
    state->lastTickMs = nowMs;
}

void ui_anim_hudSyncBar(UiAnimState *state, UiHudBarKind kind, bool visible,
                        int fillHeight, int maxHeight, uint32_t nowMs) {
    if (state == NULL) return;
    bool immediate = !state->enabled;
    if (visible && kind != UI_HUD_BAR_NONE) {
        bool kindChanged = (state->hud.barKind != kind) || (state->hud.barSlide.value < 0.05f);
        state->hud.barKind = kind;
        state->hud.barMaxHeight = maxHeight;
        ui_spring_setTarget(&state->hud.barSlide, 1.0f, immediate);
        // When opening fresh or switching between volume/brightness, jump fill to current value
        // so the bar slides in cleanly at the right height; subsequent steps ease smoothly!
        ui_spring_setTarget(&state->hud.barFill, (float) fillHeight, immediate || kindChanged);
    } else {
        ui_spring_setTarget(&state->hud.barSlide, 0.0f, immediate);
        if (immediate) {
            state->hud.barKind = UI_HUD_BAR_NONE;
        }
    }
    if (!immediate && (state->hud.barSlide.active || state->hud.barFill.active)) {
        state->lastTickMs = nowMs;
    }
}

void ui_anim_hudSyncLock(UiAnimState *state, bool visible, bool isLocked, uint32_t nowMs) {
    if (state == NULL) return;
    bool immediate = !state->enabled;
    if (visible) {
        state->hud.lockWasLocked = isLocked;
        ui_spring_setTarget(&state->hud.lockSlide, 1.0f, immediate);
    } else {
        ui_spring_setTarget(&state->hud.lockSlide, 0.0f, immediate);
    }
    if (!immediate && state->hud.lockSlide.active) {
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

    return changed;
}

bool ui_anim_isActive(const UiAnimState *state) {
    if (state == NULL || !state->enabled) return false;
    return state->transition.active ||
           state->focus.active ||
           state->screenBounce.active ||
           state->hud.barSlide.active ||
           state->hud.barFill.active ||
           state->hud.barNudge.active ||
           state->hud.lockSlide.active ||
           state->hud.lockWiggle.active;
}
