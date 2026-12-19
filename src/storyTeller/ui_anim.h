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
    UI_TRANS_SLIDE_UP,
    UI_TRANS_SLIDE_DOWN,
    UI_TRANS_CROSSFADE,
    UI_TRANS_ZOOM_IN,
    UI_TRANS_ZOOM_OUT,
    UI_TRANS_FADE_TO_BLACK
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
    UiSpring lift; // 0..1 cozy card elevation (~5% pop)
    int w;
    int h;
    bool active;
    bool liftActive;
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
    bool active;
    char text[64];
    uint32_t startMs;
    uint32_t holdMs;
    float slide; // 0..1 eased vertical slide + alpha
} UiToastAnim;

typedef struct {
    bool active;
    int cx;
    int cy;
    int radius;
    float progress; // 0..1
} UiHoldRingAnim;

typedef struct {
    bool active;
    bool added;
    int cx;
    int cy;
    uint32_t startMs;
    uint32_t durationMs;
    float progress; // 0..1
} UiStarPopAnim;

typedef struct {
    bool glowEnabled;
    uint32_t lastActivityMs;
    float glowIntensity; // 0..1 subtle breathing modulation
    bool glowActive;

    // Dynamic cover-sampled aura RGB springs (smooth cross-fade between books)
    UiSpring auraR;
    UiSpring auraG;
    UiSpring auraB;

    bool eqEnabled;
    bool eqUseLive;
    float eqLiveTargets[3];
    float eqBars[3]; // 0.14..1.0 dancing heights
    uint32_t lastAmbientTickMs;
} UiAmbientAnim;

typedef struct {
    int count;          // 0..7 visible dots
    int activeSlot;     // index in [0..count-1]
    float dotScale[7];  // tapered edge dots when totalPages > 7
} UiPageDots;

typedef struct {
    bool enabled;
    uint32_t lastTickMs;
    UiScreenTransition transition;
    UiFocusAnim focus;
    UiBounceAnim screenBounce;
    UiHudAnim hud;
    UiToastAnim toast;
    UiHoldRingAnim holdRing;
    UiStarPopAnim starPop;
    UiAmbientAnim ambient;
} UiAnimState;

// Pure easing, spring & layout math
float ui_anim_easeOutCubic(float t);
void ui_spring_init(UiSpring *s, float initial, float omega);
void ui_spring_setTarget(UiSpring *s, float target, bool immediate);
bool ui_spring_step(UiSpring *s, float dtSec, float epsilonPos, float epsilonVel);
UiRect ui_rect_lerp(UiRect a, UiRect b, float t);
void ui_anim_computePageDots(int currentPage, int totalPages, UiPageDots *out);

// Full animation engine API
void ui_anim_init(UiAnimState *state, bool enabled);
void ui_anim_setEnabled(UiAnimState *state, bool enabled);
bool ui_anim_isEnabled(const UiAnimState *state);

void ui_anim_startTransition(UiAnimState *state, UiTransitionType type, uint32_t nowMs,
                             uint32_t durationMs, UiRect heroRect);
void ui_anim_cancelTransition(UiAnimState *state);

void ui_anim_focusMove(UiAnimState *state, int fromX, int fromY, int toX, int toY,
                       int w, int h, uint32_t nowMs);
void ui_anim_focusTriggerLift(UiAnimState *state, uint32_t nowMs);
void ui_anim_focusCancel(UiAnimState *state);

void ui_anim_triggerScreenBounce(UiAnimState *state, int dirX, uint32_t nowMs);
void ui_anim_triggerLockWiggle(UiAnimState *state, uint32_t nowMs);
void ui_anim_triggerBarNudge(UiAnimState *state, int dirY, uint32_t nowMs);

void ui_anim_showToast(UiAnimState *state, const char *text, uint32_t holdMs, uint32_t nowMs);
void ui_anim_setHoldRing(UiAnimState *state, bool active, int cx, int cy, int radius, float progress);
void ui_anim_triggerStarPop(UiAnimState *state, int cx, int cy, bool added, uint32_t nowMs);

void ui_anim_setAmbientGlow(UiAnimState *state, bool enabled, uint32_t nowMs);
void ui_anim_touchActivity(UiAnimState *state, uint32_t nowMs);
void ui_anim_setAuraColor(UiAnimState *state, uint8_t r, uint8_t g, uint8_t b, uint32_t nowMs);
void ui_anim_extractAccentColor(const uint32_t *pixels, int w, int h, int pitchPixels,
                                uint32_t rShift, uint32_t gShift, uint32_t bShift,
                                uint8_t *outR, uint8_t *outG, uint8_t *outB);
void ui_anim_setAmbientEq(UiAnimState *state, bool enabled, uint32_t nowMs);
void ui_anim_setLiveEqBars(UiAnimState *state, const float bars[3], bool hasLiveAudio);

void ui_anim_hudSyncBar(UiAnimState *state, UiHudBarKind kind, bool visible,
                        int fillHeight, int maxHeight, uint32_t nowMs);
void ui_anim_hudSyncLock(UiAnimState *state, bool visible, bool isLocked, uint32_t nowMs);

// Advance active animations to nowMs. Returns true if anything changed and needs redraw.
bool ui_anim_tick(UiAnimState *state, uint32_t nowMs);
// High-rate (60fps VSync) motion active
bool ui_anim_isActive(const UiAnimState *state);
// Low-rate ambient-only motion active (~15fps idle aura, ~20fps live EQ)
bool ui_anim_isAmbientActive(const UiAnimState *state);
// Remaining ms until next ambient tick (returns 0 if due now or ambient inactive)
uint32_t ui_anim_ambientWaitMs(const UiAnimState *state, uint32_t nowMs);

#endif // STORYTELLER_UI_ANIM_H__
