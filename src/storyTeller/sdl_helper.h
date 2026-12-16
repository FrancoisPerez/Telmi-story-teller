#ifndef STORYTELLER_SDL_HELPER_H__
#define STORYTELLER_SDL_HELPER_H__

#include <stdbool.h>
#include "SDL2/SDL.h"
#include "SDL2/SDL_ttf.h"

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
void video_screenAddImage(const char *dir, const char *name, int x, int y, int width);
void video_screenWriteFont(const char *text, TTF_Font *font, SDL_Color color, int x, int y, int align);
void video_applyToVideo(void);
void video_displayImage(const char *dir, const char *name);
void video_displayBlackScreen(void);

// Backing-surface snapshot/restore for dirty-region tile & music player caching.
SDL_Surface *video_createAppSnapshot(void);
void video_captureAppSurface(SDL_Surface *dst);
void video_restoreAppSurface(SDL_Surface *src);

#endif // STORYTELLER_SDL_HELPER_H__
