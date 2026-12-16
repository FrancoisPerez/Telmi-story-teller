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

void video_audio_init(void);
void video_audio_quit(void);

const char *video_systemResDir(void);
void video_displayBootSplash(void);

void video_screenBlack(void);
void video_drawRectangle(int x, int y, int width, int height, Uint8 r, Uint8 g, Uint8 b);
void video_drawFocusBorder(int x, int y, int width, int height);
void video_screenAddImage(const char *dir, const char *name, int x, int y, int width);
void video_screenWriteFont(const char *text, TTF_Font *font, SDL_Color color, int x, int y, int align);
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
void video_anim_tick(void);

void video_anim_prepareTransition(UiTransitionType type, uint32_t durationMs);
void video_anim_prepareZoom(UiTransitionType type, UiRect heroRect, uint32_t durationMs);
void video_anim_cancelAll(void);

void video_anim_setFocusBackdropFromApp(void);
void video_anim_focusGlide(int fromX, int fromY, int toX, int toY, int w, int h);
void video_anim_focusCancel(void);

void video_anim_triggerScreenBounce(int dirX);
void video_anim_triggerLockWiggle(void);

#endif // STORYTELLER_SDL_HELPER_H__
