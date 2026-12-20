#ifndef STORYTELLER_SDL_HELPER_H__
#define STORYTELLER_SDL_HELPER_H__

#include <stdbool.h>
#include <stdint.h>
#include "SDL2/SDL.h"
#include "SDL2/SDL_ttf.h"
#include "ui_anim.h"

#define SDL_ALIGN_LEFT 0
#define SDL_ALIGN_RIGHT 1
#define SDL_ALIGN_CENTER 2

extern TTF_Font *fontBold24;
extern TTF_Font *fontBold20;
extern TTF_Font *fontBold18;
extern TTF_Font *fontRegular20;
extern TTF_Font *fontRegular18;
extern TTF_Font *fontRegular16;

extern SDL_Color colorWhite;
extern SDL_Color colorWhite60;
extern SDL_Color colorPurple;
extern SDL_Color colorOrange;
extern SDL_Color colorRed;

void video_initCore(void);
void video_initRemaining(void);
void video_audio_init(void);
void video_audio_quit(void);
bool video_isDirectFbActive(void);

const char *video_systemResDir(void);
const char *video_getThumbCacheDir(void);
void video_displayBootSplash(void);
void video_displayGoodnight(bool lowBattery);

void video_screenBlack(void);
void video_drawRectangle(int x, int y, int width, int height, Uint8 r, Uint8 g, Uint8 b);
void video_drawPillBar(int x, int y, int width, int height, Uint8 r, Uint8 g, Uint8 b);
void video_drawFocusBorder(int x, int y, int width, int height);
void video_screenAddImage(const char *dir, const char *name, int x, int y, int width);
void video_screenAddRoundedCard(const char *dir, const char *name, int x, int y, int width, int height, int radius);
void video_screenWriteFont(const char *text, TTF_Font *font, SDL_Color color, int x, int y, int align);
void video_screenWriteFontEllipsis(const char *text, TTF_Font *font, SDL_Color color, int x, int y, int align, int maxWidth);
void video_drawPageDots(int currentPage, int totalPages, int centerX, int centerY);

// Story carousel top visual filter pills (All / Recent / Favorites / In-Progress)
typedef enum {
    VIDEO_SHELF_ALL = 0,
    VIDEO_SHELF_RECENT = 1,
    VIDEO_SHELF_FAVORITES = 2,
    VIDEO_SHELF_IN_PROGRESS = 3,
    VIDEO_SHELF_COUNT = 4
} VideoShelfId;
void video_drawShelfPills(VideoShelfId activeShelf, const bool available[VIDEO_SHELF_COUNT]);

// Modal / overlay drawing primitives (ARGB8888 opaque-alpha safe)
SDL_Surface *video_getAppSurface(void);
void video_clearAppSurface(Uint8 r, Uint8 g, Uint8 b);
void video_drawRoundedRectAlpha(int x, int y, int w, int h, int radius,
                                Uint8 r, Uint8 g, Uint8 b, Uint8 a);
void video_drawRoundedBorderAlpha(int x, int y, int w, int h, int radius, int thickness,
                                  Uint8 r, Uint8 g, Uint8 b, Uint8 a);
void video_drawTextLeft(const char *text, TTF_Font *font, SDL_Color color, int x, int y);
void video_drawTextRight(const char *text, TTF_Font *font, SDL_Color color, int rightX, int y);
void video_drawTextCenter(const char *text, TTF_Font *font, SDL_Color color, int centerX, int y);
void video_presentModal(void);

void video_applyToVideo(void);
void video_refreshHud(void);
void video_displayImage(const char *dir, const char *name);
void video_displayBlackScreen(void);

// Backing-surface snapshot/restore for dirty-region tile & music player caching.
SDL_Surface *video_createAppSnapshot(void);
void video_captureAppSurface(SDL_Surface *dst);
void video_restoreAppSurface(SDL_Surface *src);

// 60fps Storybook animation engine & compositor hooks
void video_anim_setEnabled(bool enabled);
bool video_anim_isEnabled(void);
bool video_anim_isActive(void);
bool video_anim_isAmbientActive(void);
int video_anim_ambientWaitMs(void);
void video_anim_tick(void);

void video_anim_prepareTransition(UiTransitionType type, uint32_t durationMs);
void video_anim_prepareZoom(UiTransitionType type, UiRect heroRect, uint32_t durationMs);
void video_anim_startFadeToBlack(uint32_t durationMs, void (*onComplete)(void));
bool video_anim_isFadingToBlack(void);
void video_anim_cancelFadeToBlack(void);
void video_anim_cancelAll(void);

// Cozy board-book focus glide + active card lift + low-power breathing glow
void video_anim_setFocusBackdropFromApp(void);
void video_anim_captureFocusCard(int x, int y, int w, int h);
void video_anim_drawRestingFocusCard(int x, int y, int w, int h);
void video_anim_focusGlide(int fromX, int fromY, int toX, int toY, int w, int h);
void video_anim_focusLandLift(int x, int y, int w, int h);
void video_anim_focusCancel(void);

// Micro-interactions, pills, hold rings, star pop, and ambient living details
void video_anim_triggerScreenBounce(int dirX);
void video_anim_triggerLockWiggle(void);
void video_anim_showToast(const char *text, uint32_t holdMs);
void video_anim_setHoldRing(bool active, int cx, int cy, int radius, float progress);
void video_anim_triggerStarPop(int cx, int cy, bool added);
void video_anim_setAmbientGlow(bool enabled);
void video_anim_touchActivity(void);
void video_anim_setAmbientEq(bool enabled, int x, int y, int height);

#endif // STORYTELLER_SDL_HELPER_H__
