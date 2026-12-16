#include "sdl_helper.h"
#include "app_parameters.h"
#include "app_state.h"
#include "battery_guard.h"
#include "crypt_helpers.h"
#include "hal_hw.h"
#include "hal_paths.h"
#include "mp3_reader.h"
#include "thumb_cache.h"

#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "SDL2/SDL_image.h"
#ifdef PLATFORM_MIYOOMINI
#include "SDL2/SDL_gfx.h"
#else
#include <SDL2/SDL2_rotozoom.h>
#endif

#include "utils/file.h"
#include "utils/str.h"

#define SURFACE_CACHE_SIZE 64

typedef struct {
    uint64_t hash;
    SDL_Surface *surface;
} surfaceCacheEntry;

static SDL_Window *window = NULL;
static SDL_Surface *screen = NULL;
static SDL_Surface *appSurface = NULL;
static SDL_Surface *prevFrameSurface = NULL;
static SDL_Surface *focusBackdropSurface = NULL;
static SDL_Surface *dimOverlaySurface = NULL;
static SDL_Texture *texture = NULL;
static SDL_Renderer *renderer = NULL;
static surfaceCacheEntry surfaceCache[SURFACE_CACHE_SIZE];

static UiAnimState animState;
static UiTransitionType pendingTransType = UI_TRANS_NONE;
static uint32_t pendingTransDurationMs = 0;
static UiRect pendingTransHeroRect = {0, 0, 0, 0};
static uint32_t lastAnimPresentMs = 0;

static Uint8 video_clampAlpha(float v) {
    long a = lroundf(v);
    if (a < 0) return 0;
    if (a > 255) return 255;
    return (Uint8) a;
}

static char sysResDir[512] = "";
static char thumbCacheDir[512] = "";

TTF_Font *fontBold24 = NULL;
TTF_Font *fontBold20 = NULL;
TTF_Font *fontBold18 = NULL;
TTF_Font *fontRegular20 = NULL;
TTF_Font *fontRegular18 = NULL;
TTF_Font *fontRegular16 = NULL;

SDL_Color colorWhite = {255, 255, 255, 255};
SDL_Color colorWhite60 = {189, 186, 193, 255};
SDL_Color colorPurple = {37, 16, 58, 255};
SDL_Color colorOrange = {255, 181, 0, 255};
SDL_Color colorRed = {238, 45, 0, 255};

const char *video_systemResDir(void) {
    if (sysResDir[0] == '\0') {
        hal_path(sysResDir, sizeof(sysResDir), ".tmp_update/res/");
    }
    return sysResDir;
}

static const char *video_thumbCacheDir(void) {
    if (thumbCacheDir[0] == '\0') {
        hal_path(thumbCacheDir, sizeof(thumbCacheDir), ".cache/thumbs");
    }
    return thumbCacheDir;
}

static uint64_t video_surfaceCacheHash(const char *path, int width) {
    uint64_t hash = string_hash(path);
    uint32_t w = (uint32_t) width;
    for (int i = 0; i < 4; ++i) {
        hash ^= (uint8_t) ((w >> (8 * i)) & 0xff);
        hash *= 0x100000001b3ULL;
    }
    return hash;
}

static SDL_Surface *video_findCacheSurface(uint64_t hash) {
    int i = 0;
    while (i < SURFACE_CACHE_SIZE && surfaceCache[i].hash != hash) {
        ++i;
    }
    SDL_Surface *surface = NULL;
    if (i < SURFACE_CACHE_SIZE && surfaceCache[i].surface != NULL) {
        surfaceCacheEntry entry = surfaceCache[i];
        if (i > 0) {
            memmove(&surfaceCache[1], &surfaceCache[0], (size_t) i * sizeof(surfaceCache[0]));
            surfaceCache[0] = entry;
        }
        surface = entry.surface;
    }
    return surface;
}

static void video_saveCacheSurface(uint64_t hash, SDL_Surface *surface) {
    if (surfaceCache[SURFACE_CACHE_SIZE - 1].surface != NULL) {
        SDL_FreeSurface(surfaceCache[SURFACE_CACHE_SIZE - 1].surface);
    }
    memmove(&surfaceCache[1], &surfaceCache[0], (SURFACE_CACHE_SIZE - 1) * sizeof(surfaceCache[0]));
    surfaceCache[0].hash = hash;
    surfaceCache[0].surface = surface;
}

static SDL_Surface *video_loadAndCacheImage(const char *imagePath) {
    uint64_t hash = string_hash(imagePath);
    SDL_Surface *image = video_findCacheSurface(hash);
    if (image == NULL) {
        image = IMG_Load(imagePath);
        if (image != NULL) {
            video_saveCacheSurface(hash, image);
        }
    }
    return image;
}

static bool video_shouldDiskCacheThumb(const char *imagePath, int width) {
    // Disk-cache downscaled cover thumbnails (Stories & Music), never small UI icons or full 640px screens.
    if (width <= 0 || width >= 640) {
        return false;
    }
    return strstr(imagePath, "/Stories/") != NULL || strstr(imagePath, "/Music/") != NULL;
}

static SDL_Surface *video_surfaceFromThumb(const ThumbImage *img) {
    Uint32 sdlFmt = (img->pixfmt == THUMB_FMT_RGB565) ? SDL_PIXELFORMAT_RGB565 : SDL_PIXELFORMAT_ARGB8888;
    int depth = (img->pixfmt == THUMB_FMT_RGB565) ? 16 : 32;
    SDL_Surface *surf = SDL_CreateRGBSurfaceWithFormat(0, img->width, img->height, depth, sdlFmt);
    if (surf == NULL) {
        return NULL;
    }
    size_t rowBytes = (size_t) img->width * (size_t) (depth / 8);
    for (int y = 0; y < img->height; ++y) {
        memcpy((uint8_t *) surf->pixels + (size_t) y * (size_t) surf->pitch,
               img->pixels + (size_t) y * rowBytes,
               rowBytes);
    }
    if (img->pixfmt == THUMB_FMT_ARGB8888) {
        SDL_SetSurfaceBlendMode(surf, SDL_BLENDMODE_BLEND);
    }
    return surf;
}

static SDL_Surface *video_scaleSurfaceFast(SDL_Surface *src, int dstW, const char *srcPath, bool saveToDisk) {
    if (src == NULL || src->w <= 0 || src->h <= 0 || dstW <= 0) {
        return NULL;
    }
    int dstH = (int) (((int64_t) src->h * (int64_t) dstW + src->w / 2) / src->w);
    if (dstH < 1) dstH = 1;

    if (src->w > dstW && src->h > dstH) {
        SDL_Surface *rgba = SDL_ConvertSurfaceFormat(src, SDL_PIXELFORMAT_ARGB8888, 0);
        if (rgba == NULL) {
            double sc = (double) dstW / (double) src->w;
            return zoomSurface(src, sc, sc, SMOOTHING_ON);
        }
        SDL_Surface *dst = SDL_CreateRGBSurfaceWithFormat(0, dstW, dstH, 32, SDL_PIXELFORMAT_ARGB8888);
        if (dst == NULL) {
            SDL_FreeSurface(rgba);
            double sc = (double) dstW / (double) src->w;
            return zoomSurface(src, sc, sc, SMOOTHING_ON);
        }
        int srcW = rgba->w, srcH = rgba->h;
        int srcPitch = rgba->pitch / 4, dstPitch = dst->pitch / 4;
        const Uint32 *sPix = (const Uint32 *) rgba->pixels;
        Uint32 *dPix = (Uint32 *) dst->pixels;
        bool hasAlpha = false;
        for (int dy = 0; dy < dstH; ++dy) {
            int sy0 = (dy * srcH) / dstH;
            int sy1 = ((dy + 1) * srcH) / dstH;
            if (sy1 <= sy0) sy1 = sy0 + 1;
            if (sy1 > srcH) sy1 = srcH;
            for (int dx = 0; dx < dstW; ++dx) {
                int sx0 = (dx * srcW) / dstW;
                int sx1 = ((dx + 1) * srcW) / dstW;
                if (sx1 <= sx0) sx1 = sx0 + 1;
                if (sx1 > srcW) sx1 = srcW;
                Uint32 sa = 0, sr = 0, sg = 0, sb = 0, cnt = 0;
                for (int sy = sy0; sy < sy1; ++sy) {
                    const Uint32 *row = sPix + sy * srcPitch;
                    for (int sx = sx0; sx < sx1; ++sx) {
                        Uint32 p = row[sx];
                        sa += (p >> 24) & 0xff;
                        sr += (p >> 16) & 0xff;
                        sg += (p >> 8) & 0xff;
                        sb += p & 0xff;
                        ++cnt;
                    }
                }
                Uint32 avgA = sa / cnt;
                if (avgA < 255) hasAlpha = true;
                dPix[dy * dstPitch + dx] = (avgA << 24) | ((sr / cnt) << 16) | ((sg / cnt) << 8) | (sb / cnt);
            }
        }
        SDL_FreeSurface(rgba);
        SDL_SetSurfaceBlendMode(dst, hasAlpha ? SDL_BLENDMODE_BLEND : SDL_BLENDMODE_NONE);

        if (saveToDisk && srcPath != NULL && dst->pitch == dstW * 4) {
            thumb_cache_saveArgb(video_thumbCacheDir(), srcPath, dstW,
                                 (const uint32_t *) dst->pixels, dstW, dstH);
        }
        return dst;
    }

    double scale = (double) dstW / (double) src->w;
    return zoomSurface(src, scale, scale, SMOOTHING_ON);
}

static SDL_Surface *video_loadAndScaleImage(const char *imagePath, int width) {
    uint64_t scaledHash = video_surfaceCacheHash(imagePath, width);
    SDL_Surface *cached = video_findCacheSurface(scaledHash);
    if (cached != NULL) {
        return cached;
    }

    bool useDiskCache = video_shouldDiskCacheThumb(imagePath, width);
    if (useDiskCache) {
        ThumbImage diskImg;
        if (thumb_cache_load(video_thumbCacheDir(), imagePath, width, &diskImg)) {
            SDL_Surface *surf = video_surfaceFromThumb(&diskImg);
            thumb_image_free(&diskImg);
            if (surf != NULL) {
                video_saveCacheSurface(scaledHash, surf);
                return surf;
            }
        }
    }

    SDL_Surface *image = video_loadAndCacheImage(imagePath);
    if (image == NULL) {
        return NULL;
    }
    if (width <= 0 || image->w == width) {
        return image;
    }
    SDL_Surface *scaled = video_scaleSurfaceFast(image, width, imagePath, useDiskCache);
    if (scaled != NULL) {
        video_saveCacheSurface(scaledHash, scaled);
        return scaled;
    }
    return image;
}

void video_screenBlack(void) {
    SDL_FillRect(appSurface, NULL, 0);
}

void video_drawRectangle(int x, int y, int width, int height, Uint8 r, Uint8 g, Uint8 b) {
    SDL_Rect rect = {x, y, width, height};
    SDL_FillRect(appSurface, &rect, SDL_MapRGB(appSurface->format, r, g, b));
}

static void video_drawFocusBorderTo(SDL_Surface *dst, int x, int y, int width, int height) {
    if (dst == NULL || width <= 0 || height <= 0) return;
    Uint32 gold = SDL_MapRGB(dst->format, 255, 186, 0);
    Uint32 glow = SDL_MapRGB(dst->format, 255, 224, 120);
    int b = 5;

    // Hollow 5px golden border around (x, y, width, height) so cover art is never occluded during glide.
    SDL_Rect top = {x - b, y - b, width + 2 * b, b};
    SDL_Rect bottom = {x - b, y + height, width + 2 * b, b};
    SDL_Rect left = {x - b, y, b, height};
    SDL_Rect right = {x + width, y, b, height};
    SDL_FillRect(dst, &top, gold);
    SDL_FillRect(dst, &bottom, gold);
    SDL_FillRect(dst, &left, gold);
    SDL_FillRect(dst, &right, gold);

    // Subtle 1px warm luminous rim on the outer edge for a soft storybook polish.
    SDL_Rect rimTop = {x - b, y - b, width + 2 * b, 1};
    SDL_Rect rimBot = {x - b, y + height + b - 1, width + 2 * b, 1};
    SDL_Rect rimLeft = {x - b, y - b, 1, height + 2 * b};
    SDL_Rect rimRight = {x + width + b - 1, y - b, 1, height + 2 * b};
    SDL_FillRect(dst, &rimTop, glow);
    SDL_FillRect(dst, &rimBot, glow);
    SDL_FillRect(dst, &rimLeft, glow);
    SDL_FillRect(dst, &rimRight, glow);
}

void video_drawFocusBorder(int x, int y, int width, int height) {
    video_drawFocusBorderTo(appSurface, x, y, width, height);
}

static void video_addImageTo(SDL_Surface *dst, const char *dir, const char *name, int x, int y, int width) {
    char imagePath[640];
    snprintf(imagePath, sizeof(imagePath), "%s%s", dir, name);

    SDL_Surface *image = video_loadAndScaleImage(imagePath, width);
    if (image != NULL) {
        SDL_Rect dstRect = {x, y, 0, 0};
        SDL_BlitSurface(image, NULL, dst, &dstRect);
    }
}

static void video_writeFontTo(SDL_Surface *dst, const char *text, TTF_Font *font, SDL_Color color, int x, int y, int align) {
    if (text == NULL || text[0] == '\0' || font == NULL) {
        return;
    }
    SDL_Surface *sdlText = TTF_RenderUTF8_Blended(font, text, color);
    if (sdlText != NULL) {
        int drawX = x;
        if (align == SDL_ALIGN_RIGHT) {
            drawX = x - sdlText->w;
        } else if (align == SDL_ALIGN_CENTER) {
            drawX = x - (sdlText->w / 2);
        }
        SDL_Rect dstRect = {drawX, y, 0, 0};
        SDL_BlitSurface(sdlText, NULL, dst, &dstRect);
        SDL_FreeSurface(sdlText);
    }
}

void video_screenAddImage(const char *dir, const char *name, int x, int y, int width) {
    video_addImageTo(appSurface, dir, name, x, y, width);
}

void video_screenWriteFont(const char *text, TTF_Font *font, SDL_Color color, int x, int y, int align) {
    video_writeFontTo(appSurface, text, font, color, x, y, align);
}

static void video_showBattery(void) {
    int rawPct = app_battery_getPercentage();
    int clampedPct = 0;
    bool isCharging = false;
    char strBatteryPercent[8];
    battery_formatLabel(rawPct, strBatteryPercent, sizeof(strBatteryPercent), &clampedPct, &isCharging);

    SDL_Color colorBattery;
    const char *iconName;
    if (isCharging) {
        colorBattery = colorWhite60;
        iconName = "storytellerBatteryFull.png";
    } else if (clampedPct < 6) {
        colorBattery = colorRed;
        iconName = "storytellerBatteryEmpty.png";
    } else if (clampedPct < 20) {
        colorBattery = colorOrange;
        iconName = "storytellerBatteryLow.png";
    } else if (clampedPct < 60) {
        colorBattery = colorWhite60;
        iconName = "storytellerBatteryMedium.png";
    } else {
        colorBattery = colorWhite60;
        iconName = "storytellerBatteryFull.png";
    }
    // Draw battery pinned directly onto `screen` (stays calm & steady like an iOS status bar during slides).
    video_addImageTo(screen, video_systemResDir(), iconName, 531, 2, 76);
    video_writeFontTo(screen, strBatteryPercent, fontRegular16, colorBattery, 555, 2, SDL_ALIGN_CENTER);
}

static void video_syncHudState(uint32_t nowMs) {
    int nudge = app_hud_consumeBarNudge();
    if (nudge != 0) {
        ui_anim_triggerBarNudge(&animState, nudge, nowMs);
    }

    if (app_brightness_isShowed()) {
        int sysMax = parameters_getSystemScreenBrightnessMax();
        if (sysMax < 1) sysMax = 1;
        int height = app_brightness_getCurrent() * 350 / sysMax;
        int heightMax = parameters_getScreenBrightnessMax() * 350 / sysMax;
        ui_anim_hudSyncBar(&animState, UI_HUD_BAR_BRIGHTNESS, true, height, heightMax, nowMs);
    } else if (app_volume_isShowed()) {
        int sysMax = parameters_getSystemAudioVolumeMax();
        if (sysMax < 1) sysMax = 1;
        int height = app_volume_getCurrent() * 350 / sysMax;
        int heightMax = parameters_getAudioVolumeMax() * 350 / sysMax;
        ui_anim_hudSyncBar(&animState, UI_HUD_BAR_VOLUME, true, height, heightMax, nowMs);
    } else {
        ui_anim_hudSyncBar(&animState, UI_HUD_BAR_NONE, false, 0, 350, nowMs);
    }

    bool lockVisible = applock_isLocked() || applock_isRecentlyUnlocked();
    ui_anim_hudSyncLock(&animState, lockVisible, applock_isLocked(), nowMs);
}

static void video_showBar(void) {
    if (animState.hud.barKind == UI_HUD_BAR_NONE || animState.hud.barSlide.value <= 0.01f) {
        return;
    }

    const char *imageName = (animState.hud.barKind == UI_HUD_BAR_BRIGHTNESS)
        ? "storytellerBrightnessBar.png"
        : "storyTellerVolumeBar.png";

    int xOff = (int) lroundf((animState.hud.barSlide.value - 1.0f) * 72.0f);
    int yOff = (int) lroundf(animState.hud.barNudge.offset);
    int height = (int) lroundf(animState.hud.barFill.value);
    if (height < 0) height = 0;
    if (height > 350) height = 350;
    int heightMax = animState.hud.barMaxHeight;
    if (heightMax < 0) heightMax = 0;
    if (heightMax > 350) heightMax = 350;

    SDL_Rect bgRect = {19 + xOff, 47 + yOff, 26, 350};
    SDL_Rect fillRect = {19 + xOff, 397 - height + yOff, 26, height};
    SDL_FillRect(screen, &bgRect, SDL_MapRGB(screen->format, 0, 0, 0));
    if (height > 0) {
        SDL_FillRect(screen, &fillRect, SDL_MapRGB(screen->format, 255, 186, 0));
    }
    if (heightMax < 350) {
        SDL_Rect capRect = {19 + xOff, 397 - heightMax + yOff, 26, 2};
        SDL_FillRect(screen, &capRect, SDL_MapRGB(screen->format, 238, 45, 0));
    }

    char imagePath[640];
    snprintf(imagePath, sizeof(imagePath), "%s%s", video_systemResDir(), imageName);
    SDL_Surface *image = video_loadAndCacheImage(imagePath);
    if (image != NULL) {
        SDL_Rect dstRect = {xOff, yOff, 0, 0};
        SDL_BlitSurface(image, NULL, screen, &dstRect);
    }
}

static void video_showAppLock(void) {
    if (animState.hud.lockSlide.value <= 0.01f) {
        return;
    }
    char imagePath[640];
    snprintf(imagePath, sizeof(imagePath), "%s%s", video_systemResDir(),
             animState.hud.lockWasLocked ? "storytellerLock.png" : "storytellerUnlock.png");
    SDL_Surface *image = video_loadAndCacheImage(imagePath);
    if (image != NULL) {
        int yOff = (int) lroundf((animState.hud.lockSlide.value - 1.0f) * 44.0f);
        int xOff = (int) lroundf(animState.hud.lockWiggle.offset);
        Uint8 alpha = video_clampAlpha(animState.hud.lockSlide.value * 255.0f);
        SDL_SetSurfaceAlphaMod(image, alpha);
        SDL_Rect dstRect = {xOff, yOff, 0, 0};
        SDL_BlitSurface(image, NULL, screen, &dstRect);
        SDL_SetSurfaceAlphaMod(image, 255);
    }
}

static void video_blendDimRect(SDL_Surface *dst, int x, int y, int w, int h, Uint8 alpha) {
    if (dimOverlaySurface == NULL || alpha == 0 || w <= 0 || h <= 0) return;
    SDL_SetSurfaceAlphaMod(dimOverlaySurface, alpha);
    SDL_Rect srcRect = {0, 0, w, h};
    SDL_Rect dstRect = {x, y, w, h};
    SDL_BlitSurface(dimOverlaySurface, &srcRect, dst, &dstRect);
}

static void video_composeBaseTo(SDL_Surface *dst) {
    if (dst == NULL || appSurface == NULL) return;

    if (animState.transition.active && prevFrameSurface != NULL) {
        float p = animState.transition.progress;
        int w = dst->w;
        int h = dst->h;

        switch (animState.transition.type) {
            case UI_TRANS_PUSH: {
                int prevX = (int) lroundf(-160.0f * p);
                int nextX = (int) lroundf((float) w * (1.0f - p));
                if (nextX > 0) {
                    SDL_Rect prevDst = {prevX, 0, 0, 0};
                    SDL_BlitSurface(prevFrameSurface, NULL, dst, &prevDst);
                    video_blendDimRect(dst, 0, 0, nextX, h, video_clampAlpha(90.0f * p));
                    if (nextX >= 2) {
                        video_blendDimRect(dst, nextX - 2, 0, 2, h, 70);
                    }
                }
                SDL_Rect nextDst = {nextX, 0, 0, 0};
                SDL_BlitSurface(appSurface, NULL, dst, &nextDst);
                return;
            }
            case UI_TRANS_POP: {
                int nextX = (int) lroundf(-160.0f * (1.0f - p));
                int prevX = (int) lroundf((float) w * p);
                if (prevX > 0) {
                    SDL_Rect nextDst = {nextX, 0, 0, 0};
                    SDL_BlitSurface(appSurface, NULL, dst, &nextDst);
                    video_blendDimRect(dst, 0, 0, prevX, h, video_clampAlpha(90.0f * (1.0f - p)));
                    if (prevX >= 2) {
                        video_blendDimRect(dst, prevX - 2, 0, 2, h, 70);
                    }
                }
                SDL_Rect prevDst = {prevX, 0, 0, 0};
                SDL_BlitSurface(prevFrameSurface, NULL, dst, &prevDst);
                return;
            }
            case UI_TRANS_SLIDE_LEFT: {
                int offset = (int) lroundf((float) w * p);
                SDL_Rect prevDst = {-offset, 0, 0, 0};
                SDL_Rect nextDst = {w - offset, 0, 0, 0};
                SDL_BlitSurface(prevFrameSurface, NULL, dst, &prevDst);
                SDL_BlitSurface(appSurface, NULL, dst, &nextDst);
                return;
            }
            case UI_TRANS_SLIDE_RIGHT: {
                int offset = (int) lroundf((float) w * p);
                SDL_Rect prevDst = {offset, 0, 0, 0};
                SDL_Rect nextDst = {offset - w, 0, 0, 0};
                SDL_BlitSurface(prevFrameSurface, NULL, dst, &prevDst);
                SDL_BlitSurface(appSurface, NULL, dst, &nextDst);
                return;
            }
            case UI_TRANS_CROSSFADE: {
                SDL_BlitSurface(prevFrameSurface, NULL, dst, NULL);
                Uint8 alpha = video_clampAlpha(255.0f * p);
                SDL_SetSurfaceBlendMode(appSurface, SDL_BLENDMODE_BLEND);
                SDL_SetSurfaceAlphaMod(appSurface, alpha);
                SDL_BlitSurface(appSurface, NULL, dst, NULL);
                SDL_SetSurfaceAlphaMod(appSurface, 255);
                SDL_SetSurfaceBlendMode(appSurface, SDL_BLENDMODE_NONE);
                return;
            }
            case UI_TRANS_ZOOM_IN: {
                UiRect full = {0, 0, w, h};
                UiRect cur = ui_rect_lerp(animState.transition.heroRect, full, p);
                if (cur.w < 1) cur.w = 1;
                if (cur.h < 1) cur.h = 1;
                SDL_BlitSurface(prevFrameSurface, NULL, dst, NULL);
                video_blendDimRect(dst, 0, 0, w, h, video_clampAlpha(140.0f * p));
                if (p < 0.85f) {
                    video_drawFocusBorderTo(dst, cur.x, cur.y, cur.w, cur.h);
                }
                SDL_Rect dstRect = {cur.x, cur.y, cur.w, cur.h};
                SDL_BlitScaled(appSurface, NULL, dst, &dstRect);
                return;
            }
            case UI_TRANS_ZOOM_OUT: {
                UiRect full = {0, 0, w, h};
                UiRect cur = ui_rect_lerp(full, animState.transition.heroRect, p);
                if (cur.w < 1) cur.w = 1;
                if (cur.h < 1) cur.h = 1;
                SDL_BlitSurface(appSurface, NULL, dst, NULL);
                video_blendDimRect(dst, 0, 0, w, h, video_clampAlpha(140.0f * (1.0f - p)));
                if (p > 0.15f) {
                    video_drawFocusBorderTo(dst, cur.x, cur.y, cur.w, cur.h);
                }
                SDL_Rect dstRect = {cur.x, cur.y, cur.w, cur.h};
                SDL_BlitScaled(prevFrameSurface, NULL, dst, &dstRect);
                return;
            }
            default:
                break;
        }
    }

    if (animState.focus.active && focusBackdropSurface != NULL) {
        SDL_BlitSurface(focusBackdropSurface, NULL, dst, NULL);
        int fx = (int) lroundf(animState.focus.x.value);
        int fy = (int) lroundf(animState.focus.y.value);
        video_drawFocusBorderTo(dst, fx, fy, animState.focus.w, animState.focus.h);
        return;
    }

    if (animState.screenBounce.active) {
        int offX = (int) lroundf(animState.screenBounce.offset);
        SDL_FillRect(dst, NULL, 0);
        SDL_Rect dstRect = {offX, 0, 0, 0};
        SDL_BlitSurface(appSurface, NULL, dst, &dstRect);
        return;
    }

    SDL_BlitSurface(appSurface, NULL, dst, NULL);
}

static void video_presentFrame(void) {
    if (screen == NULL || renderer == NULL || texture == NULL) return;
    uint32_t nowMs = SDL_GetTicks();
    video_syncHudState(nowMs);
    video_composeBaseTo(screen);
    video_showBattery();
    video_showAppLock();
    video_showBar();

    SDL_RenderClear(renderer);
    SDL_UpdateTexture(texture, NULL, screen->pixels, screen->pitch);
    SDL_RenderCopy(renderer, texture, NULL, NULL);
    SDL_RenderPresent(renderer);
    lastAnimPresentMs = SDL_GetTicks();
}

void video_applyToVideo(void) {
    if (pendingTransType != UI_TRANS_NONE) {
        UiTransitionType t = pendingTransType;
        uint32_t dur = pendingTransDurationMs;
        UiRect hero = pendingTransHeroRect;
        pendingTransType = UI_TRANS_NONE;
        pendingTransDurationMs = 0;
        if (animState.enabled && hal_display_isEnabled()) {
            ui_anim_startTransition(&animState, t, SDL_GetTicks(), dur, hero);
        }
    }
    video_presentFrame();
}

void video_refreshHud(void) {
    if (!hal_display_isEnabled()) return;
    video_presentFrame();
}

void video_anim_setEnabled(bool enabled) {
    ui_anim_setEnabled(&animState, enabled);
    if (!enabled) {
        pendingTransType = UI_TRANS_NONE;
    }
}

bool video_anim_isEnabled(void) {
    return ui_anim_isEnabled(&animState);
}

bool video_anim_isActive(void) {
    return hal_display_isEnabled() && ui_anim_isActive(&animState);
}

void video_anim_cancelAll(void) {
    pendingTransType = UI_TRANS_NONE;
    ui_anim_cancelTransition(&animState);
    ui_anim_focusCancel(&animState);
    animState.screenBounce.active = false;
    animState.screenBounce.offset = 0.0f;
    animState.hud.barNudge.active = false;
    animState.hud.barNudge.offset = 0.0f;
    animState.hud.lockWiggle.active = false;
    animState.hud.lockWiggle.offset = 0.0f;
    ui_spring_setTarget(&animState.hud.barSlide, animState.hud.barSlide.target, true);
    ui_spring_setTarget(&animState.hud.barFill, animState.hud.barFill.target, true);
    ui_spring_setTarget(&animState.hud.lockSlide, animState.hud.lockSlide.target, true);
    if (animState.hud.barSlide.value <= 0.01f) {
        animState.hud.barKind = UI_HUD_BAR_NONE;
    }
}

void video_anim_prepareZoom(UiTransitionType type, UiRect heroRect, uint32_t durationMs) {
    if (!animState.enabled || !hal_display_isEnabled() || prevFrameSurface == NULL || type == UI_TRANS_NONE) {
        pendingTransType = UI_TRANS_NONE;
        return;
    }
    // Capture the exact currently displayed composition so even interrupted transitions
    // continue seamlessly from their on-screen pixels!
    video_composeBaseTo(prevFrameSurface);
    pendingTransType = type;
    pendingTransDurationMs = durationMs;
    pendingTransHeroRect = heroRect;
}

void video_anim_prepareTransition(UiTransitionType type, uint32_t durationMs) {
    UiRect empty = {0, 0, 0, 0};
    video_anim_prepareZoom(type, empty, durationMs);
}

void video_anim_setFocusBackdropFromApp(void) {
    if (focusBackdropSurface != NULL && appSurface != NULL) {
        SDL_BlitSurface(appSurface, NULL, focusBackdropSurface, NULL);
    }
}

void video_anim_focusGlide(int fromX, int fromY, int toX, int toY, int w, int h) {
    if (!animState.enabled || !hal_display_isEnabled()) {
        ui_anim_focusCancel(&animState);
        return;
    }
    ui_anim_focusMove(&animState, fromX, fromY, toX, toY, w, h, SDL_GetTicks());
}

void video_anim_focusCancel(void) {
    ui_anim_focusCancel(&animState);
}

void video_anim_triggerScreenBounce(int dirX) {
    if (!animState.enabled || !hal_display_isEnabled()) return;
    ui_anim_triggerScreenBounce(&animState, dirX, SDL_GetTicks());
    video_presentFrame();
}

void video_anim_triggerLockWiggle(void) {
    if (!animState.enabled || !hal_display_isEnabled()) return;
    ui_anim_triggerLockWiggle(&animState, SDL_GetTicks());
    video_presentFrame();
}

void video_anim_tick(void) {
    if (!hal_display_isEnabled()) {
        if (ui_anim_isActive(&animState)) {
            video_anim_cancelAll();
        }
        return;
    }
    uint32_t nowMs = SDL_GetTicks();
    video_syncHudState(nowMs);
    if (!ui_anim_isActive(&animState)) {
        return;
    }
    // On non-VSync/software renderers, cap animation cadence near 60Hz so we don't busy-spin.
    if (lastAnimPresentMs != 0 && (nowMs - lastAnimPresentMs) < 12u) {
        SDL_Delay(12u - (nowMs - lastAnimPresentMs));
        nowMs = SDL_GetTicks();
    }
    if (ui_anim_tick(&animState, nowMs)) {
        video_presentFrame();
    }
}

void video_displayImage(const char *dir, const char *name) {
    char imagePath[640];
    snprintf(imagePath, sizeof(imagePath), "%s%s", dir, name);

    SDL_Surface *image = video_loadAndCacheImage(imagePath);
    SDL_FillRect(appSurface, NULL, 0);
    if (image != NULL) {
        SDL_Rect dstRect = {(appSurface->w - image->w) / 2, (appSurface->h - image->h) / 2, 0, 0};
        SDL_BlitSurface(image, NULL, appSurface, &dstRect);
    }
    video_applyToVideo();
}

void video_displayBlackScreen(void) {
    video_anim_cancelAll();
    video_screenBlack();
    video_applyToVideo();
}

void video_displayBootSplash(void) {
    char imagePath[640];
    snprintf(imagePath, sizeof(imagePath), "%sbootScreen.png", video_systemResDir());
    SDL_Surface *bg = IMG_Load(imagePath);
    SDL_FillRect(screen, NULL, 0);
    if (bg != NULL) {
        SDL_BlitSurface(bg, NULL, screen, NULL);
        SDL_FreeSurface(bg);
    }
    char verPath[512];
    hal_path(verPath, sizeof(verPath), ".tmp_update/telmiVersion/version.txt");
    char *verStr = (char *) file_read(verPath);
    if (verStr != NULL) {
        if (verStr[0] != '\0' && fontBold18 != NULL) {
            SDL_Surface *verSurf = TTF_RenderUTF8_Blended(fontBold18, verStr, colorWhite);
            if (verSurf != NULL) {
                SDL_Rect dstRect = {20, 450 - verSurf->h / 2, 0, 0};
                SDL_BlitSurface(verSurf, NULL, screen, &dstRect);
                SDL_FreeSurface(verSurf);
            }
        }
        free(verStr);
    }
    // Mirror boot splash into appSurface so boot -> first screen cross-fades cleanly!
    if (appSurface != NULL) {
        SDL_BlitSurface(screen, NULL, appSurface, NULL);
    }
    SDL_RenderClear(renderer);
    SDL_UpdateTexture(texture, NULL, screen->pixels, screen->pitch);
    SDL_RenderCopy(renderer, texture, NULL, NULL);
    SDL_RenderPresent(renderer);
    lastAnimPresentMs = SDL_GetTicks();
}

SDL_Surface *video_createAppSnapshot(void) {
    if (appSurface == NULL) {
        return NULL;
    }
    return SDL_CreateRGBSurface(0, appSurface->w, appSurface->h, 32, 0, 0, 0, 0);
}

void video_captureAppSurface(SDL_Surface *dst) {
    if (dst != NULL && appSurface != NULL) {
        SDL_BlitSurface(appSurface, NULL, dst, NULL);
    }
}

void video_restoreAppSurface(SDL_Surface *src) {
    if (src != NULL && appSurface != NULL) {
        SDL_BlitSurface(src, NULL, appSurface, NULL);
    }
}

void video_audio_init(void) {
    SDL_Init(SDL_INIT_VIDEO | SDL_INIT_AUDIO);
#ifdef PLATFORM_MIYOOMINI
    SDL_GL_SetAttribute(SDL_GL_CONTEXT_PROFILE_MASK, SDL_GL_CONTEXT_PROFILE_ES);
    SDL_GL_SetAttribute(SDL_GL_CONTEXT_MAJOR_VERSION, 2);
    SDL_GL_SetAttribute(SDL_GL_CONTEXT_MINOR_VERSION, 0);
#endif
    IMG_Init(IMG_INIT_PNG);
    TTF_Init();
    mp3_reader_init();

    window = SDL_CreateWindow("TelmiOS Unleashed", SDL_WINDOWPOS_CENTERED, SDL_WINDOWPOS_CENTERED,
                              hal_display_width(), hal_display_height(), SDL_WINDOW_SHOWN);
    renderer = SDL_CreateRenderer(window, -1, SDL_RENDERER_ACCELERATED | SDL_RENDERER_PRESENTVSYNC);
    if (renderer == NULL) {
        renderer = SDL_CreateRenderer(window, -1, SDL_RENDERER_SOFTWARE);
    }
    screen = SDL_CreateRGBSurface(0, 640, 480, 32, 0, 0, 0, 0);
    appSurface = SDL_CreateRGBSurface(0, screen->w, screen->h, 32, 0, 0, 0, 0);
    prevFrameSurface = SDL_CreateRGBSurface(0, screen->w, screen->h, 32, 0, 0, 0, 0);
    focusBackdropSurface = SDL_CreateRGBSurface(0, screen->w, screen->h, 32, 0, 0, 0, 0);
    dimOverlaySurface = SDL_CreateRGBSurface(0, screen->w, screen->h, 32, 0, 0, 0, 0);
    if (dimOverlaySurface != NULL) {
        SDL_FillRect(dimOverlaySurface, NULL, SDL_MapRGB(dimOverlaySurface->format, 0, 0, 0));
        SDL_SetSurfaceBlendMode(dimOverlaySurface, SDL_BLENDMODE_BLEND);
    }
    ui_anim_init(&animState, true);

#ifdef PLATFORM_MIYOOMINI
    texture = SDL_CreateTexture(renderer, SDL_PIXELFORMAT_RGB565, SDL_TEXTUREACCESS_STREAMING, screen->w, screen->h);
#else
    texture = SDL_CreateTexture(renderer, screen->format->format, SDL_TEXTUREACCESS_STREAMING, screen->w, screen->h);
#endif

    char boldFont[640], regFont[640];
    snprintf(boldFont, sizeof(boldFont), "%sExo2-Bold.ttf", video_systemResDir());
    snprintf(regFont, sizeof(regFont), "%sExo2-Regular.ttf", video_systemResDir());

    fontBold24 = TTF_OpenFont(boldFont, 24);
    fontBold20 = TTF_OpenFont(boldFont, 20);
    fontBold18 = TTF_OpenFont(boldFont, 18);
    fontRegular20 = TTF_OpenFont(regFont, 20);
    fontRegular18 = TTF_OpenFont(regFont, 18);
    fontRegular16 = TTF_OpenFont(regFont, 16);
}

void video_audio_quit(void) {
    for (int i = 0; i < SURFACE_CACHE_SIZE; ++i) {
        if (surfaceCache[i].surface != NULL) {
            SDL_FreeSurface(surfaceCache[i].surface);
            surfaceCache[i].surface = NULL;
        }
    }
    if (fontBold24) TTF_CloseFont(fontBold24);
    if (fontBold20) TTF_CloseFont(fontBold20);
    if (fontBold18) TTF_CloseFont(fontBold18);
    if (fontRegular20) TTF_CloseFont(fontRegular20);
    if (fontRegular18) TTF_CloseFont(fontRegular18);
    if (fontRegular16) TTF_CloseFont(fontRegular16);
    TTF_Quit();

    mp3_reader_quit();

    if (dimOverlaySurface) SDL_FreeSurface(dimOverlaySurface);
    if (focusBackdropSurface) SDL_FreeSurface(focusBackdropSurface);
    if (prevFrameSurface) SDL_FreeSurface(prevFrameSurface);
    if (appSurface) SDL_FreeSurface(appSurface);
    if (screen) SDL_FreeSurface(screen);
    if (texture) SDL_DestroyTexture(texture);
    if (renderer) SDL_DestroyRenderer(renderer);
    if (window) SDL_DestroyWindow(window);
    SDL_Quit();
}
