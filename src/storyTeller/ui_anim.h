#ifndef STORYTELLER_UI_ANIM_H__
#define STORYTELLER_UI_ANIM_H__

#include <stdbool.h>
#include <stdint.h>

typedef enum {
    UI_TRANS_NONE = 0,
    UI_TRANS_PUSH,
    UI_TRANS_POP,
    UI_TRANS_SLIDE_LEFT,
    UI_TRANS_SLIDE_RIGHT,
    UI_TRANS_CROSSFADE,
    UI_TRANS_ZOOM_IN,
    UI_TRANS_ZOOM_OUT
} UiTransitionType;

typedef enum {
    UI_HUD_BAR_NONE = 0,
    UI_HUD_BAR_VOLUME,
    UI_HUD_BAR_BRIGHTNESS
} UiHudBarKind;

typedef struct {
    int x;
    int y;
    int w;
    int h;
} UiRect;

typedef struct {
    float value;
    float velocity;
    float target;
    float omega;
    bool active;
} UiSpring;

typedef struct {
    UiTransitionType type;
    uint32_t startMs;
    uint32_t durationMs;
    float progress; // 0..1 eased
    UiRect heroRect;
    bool active;
} UiScreenTransition;

typedef struct {
    UiSpring x;
    UiSpring y;
    int w;
    int h;
    bool active;
} UiFocusAnim;

typedef struct {
    bool active;
    bool isWiggle;
    int dir;
    float amplitude;
    uint32_t startMs;
    uint32_t durationMs;
    float offset;
} UiBounceAnim;

typedef struct {
    UiSpring barSlide;   // 0 (hidden) -> 1 (visible)
    UiSpring barFill;    // 0..350 px
    UiHudBarKind barKind;
    int barMaxHeight;    // 0..350 px
    UiBounceAnim barNudge;

    UiSpring lockSlide;  // 0 (hidden) -> 1 (visible)
    bool lockWasLocked;
    UiBounceAnim lockWiggle;
} UiHudAnim;

typedef struct {
    bool enabled;
    uint32_t lastTickMs;
    UiScreenTransition transition;
    UiFocusAnim focus;
    UiBounceAnim screenBounce;
    UiHudAnim hud;
} UiAnimState;

// Pure easing & spring math
float ui_anim_easeOutCubic(float t);
void ui_spring_init(UiSpring *s, float initial, float omega);
void ui_spring_setTarget(UiSpring *s, float target, bool immediate);
bool ui_spring_step(UiSpring *s, float dtSec, float epsilonPos, float epsilonVel);

// Rect interpolation for iPadOS Book-Zoom
UiRect ui_rect_lerp(UiRect a, UiRect b, float t);

// Full animation engine API
void ui_anim_init(UiAnimState *state, bool enabled);
void ui_anim_setEnabled(UiAnimState *state, bool enabled);
bool ui_anim_isEnabled(const UiAnimState *state);

void ui_anim_startTransition(UiAnimState *state, UiTransitionType type, uint32_t nowMs,
                             uint32_t durationMs, UiRect heroRect);
void ui_anim_cancelTransition(UiAnimState *state);

void ui_anim_focusMove(UiAnimState *state, int fromX, int fromY, int toX, int toY,
                       int w, int h, uint32_t nowMs);
void ui_anim_focusCancel(UiAnimState *state);

void ui_anim_triggerScreenBounce(UiAnimState *state, int dirX, uint32_t nowMs);
void ui_anim_triggerLockWiggle(UiAnimState *state, uint32_t nowMs);
void ui_anim_triggerBarNudge(UiAnimState *state, int dirY, uint32_t nowMs);

void ui_anim_hudSyncBar(UiAnimState *state, UiHudBarKind kind, bool visible,
                        int fillHeight, int maxHeight, uint32_t nowMs);
void ui_anim_hudSyncLock(UiAnimState *state, bool visible, bool isLocked, uint32_t nowMs);

// Advance all active animations to nowMs. Returns true if anything changed and needs redraw.
bool ui_anim_tick(UiAnimState *state, uint32_t nowMs);
bool ui_anim_isActive(const UiAnimState *state);

#endif // STORYTELLER_UI_ANIM_H__
