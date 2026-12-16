#include "sdl_helper.h"
#include "app_parameters.h"
#include "app_state.h"
#include "battery_guard.h"
#include "crypt_helpers.h"
#include "hal_hw.h"
#include "hal_paths.h"
#include "mp3_reader.h"
#include "thumb_cache.h"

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
static SDL_Texture *texture = NULL;
static SDL_Renderer *renderer = NULL;
static surfaceCacheEntry surfaceCache[SURFACE_CACHE_SIZE];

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
            return NULL;
        }
        SDL_SetSurfaceBlendMode(dst, SDL_BLENDMODE_BLEND);

        thumb_downscaleArgb(
            (const uint32_t *) rgba->pixels, rgba->w, rgba->h, rgba->pitch / 4,
            dstW, dstH, (uint32_t *) dst->pixels
        );
        SDL_FreeSurface(rgba);

        if (saveToDisk && srcPath != NULL) {
            thumb_cache_saveArgb(video_thumbCacheDir(), srcPath, dstW, (const uint32_t *) dst->pixels, dstW, dstH);
        }
        return dst;
    }

    double scale = (double) dstW / (double) src->w;
    return zoomSurface(src, scale, scale, SMOOTHING_ON);
}

void video_screenBlack(void) {
    SDL_FillRect(appSurface, NULL, 0);
}

void video_drawRectangle(int x, int y, int width, int height, Uint8 r, Uint8 g, Uint8 b) {
    SDL_FillRect(appSurface, &(SDL_Rect) {x, y, width, height}, SDL_MapRGB(appSurface->format, r, g, b));
}

void video_screenAddImage(const char *dir, const char *name, int x, int y, int width) {
    char imagePath[640];
    snprintf(imagePath, sizeof(imagePath), "%s%s", dir, name);
    uint64_t hash = video_surfaceCacheHash(imagePath, width);

    SDL_Surface *image = video_findCacheSurface(hash);
    if (image != NULL) {
        SDL_BlitSurface(image, NULL, appSurface, &(SDL_Rect) {x, y, 0, 0});
        return;
    }

    // Fast path: persistent disk thumbnail cache (.cache/thumbs/) — zero PNG decoding!
    bool diskCacheable = video_shouldDiskCacheThumb(imagePath, width);
    if (diskCacheable) {
        ThumbImage thumb;
        if (thumb_cache_load(video_thumbCacheDir(), imagePath, width, &thumb)) {
            image = video_surfaceFromThumb(&thumb);
            thumb_image_free(&thumb);
            if (image != NULL) {
                SDL_BlitSurface(image, NULL, appSurface, &(SDL_Rect) {x, y, 0, 0});
                video_saveCacheSurface(hash, image);
                return;
            }
        }
    }

    image = IMG_Load(imagePath);
    if (image == NULL) {
        return;
    }

    if (width != image->w) {
        SDL_Surface *imageScaled = video_scaleSurfaceFast(image, width, imagePath, diskCacheable);
        if (imageScaled != NULL) {
            SDL_BlitSurface(imageScaled, NULL, appSurface, &(SDL_Rect) {x, y, 0, 0});
            video_saveCacheSurface(hash, imageScaled);
        }
        SDL_FreeSurface(image);
    } else {
        SDL_BlitSurface(image, NULL, appSurface, &(SDL_Rect) {x, y, 0, 0});
        video_saveCacheSurface(hash, image);
    }
}

void video_screenWriteFont(const char *text, TTF_Font *font, SDL_Color color, int x, int y, int align) {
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
        SDL_BlitSurface(sdlText, NULL, appSurface, &(SDL_Rect) {drawX, y, 0, 0});
        SDL_FreeSurface(sdlText);
    }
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
    video_screenAddImage(video_systemResDir(), iconName, 531, 2, 76);
    video_screenWriteFont(strBatteryPercent, fontRegular16, colorBattery, 555, 2, SDL_ALIGN_CENTER);
}

static void video_showBar(void) {
    int height, heightMax;
    const char *imageName;
    if (app_brightness_isShowed()) {
        height = app_brightness_getCurrent() * 350 / parameters_getSystemScreenBrightnessMax();
        heightMax = parameters_getScreenBrightnessMax() * 350 / parameters_getSystemScreenBrightnessMax();
        imageName = "storytellerBrightnessBar.png";
    } else if (app_volume_isShowed()) {
        height = app_volume_getCurrent() * 350 / parameters_getSystemAudioVolumeMax();
        heightMax = parameters_getAudioVolumeMax() * 350 / parameters_getSystemAudioVolumeMax();
        imageName = "storytellerVolumeBar.png";
    } else {
        return;
    }

    SDL_FillRect(screen, &(SDL_Rect) {19, 47, 26, 350}, SDL_MapRGB(screen->format, 0, 0, 0));
    SDL_FillRect(screen, &(SDL_Rect) {19, 397 - height, 26, height}, SDL_MapRGB(screen->format, 255, 186, 0));
    if (heightMax < 350) {
        SDL_FillRect(screen, &(SDL_Rect) {19, 397 - heightMax, 26, 2}, SDL_MapRGB(screen->format, 238, 45, 0));
    }

    char imagePath[640];
    snprintf(imagePath, sizeof(imagePath), "%s%s", video_systemResDir(), imageName);
    SDL_Surface *image = video_loadAndCacheImage(imagePath);
    if (image != NULL) {
        SDL_BlitSurface(image, NULL, screen, NULL);
    }
}

static void video_showAppLock(void) {
    if (!applock_isLocked() && !applock_isRecentlyUnlocked()) {
        return;
    }
    char imagePath[640];
    snprintf(imagePath, sizeof(imagePath), "%s%s", video_systemResDir(),
             applock_isLocked() ? "storytellerLock.png" : "storytellerUnlock.png");
    SDL_Surface *image = video_loadAndCacheImage(imagePath);
    if (image != NULL) {
        SDL_BlitSurface(image, NULL, screen, NULL);
    }
}

void video_applyToVideo(void) {
    video_showBattery();
    SDL_BlitSurface(appSurface, NULL, screen, NULL);
    video_showAppLock();
    video_showBar();

    SDL_RenderClear(renderer);
    SDL_UpdateTexture(texture, NULL, screen->pixels, screen->pitch);
    SDL_RenderCopy(renderer, texture, NULL, NULL);
    SDL_RenderPresent(renderer);
}

void video_displayImage(const char *dir, const char *name) {
    char imagePath[640];
    snprintf(imagePath, sizeof(imagePath), "%s%s", dir, name);

    SDL_Surface *image = video_loadAndCacheImage(imagePath);
    SDL_FillRect(appSurface, NULL, 0);
    if (image != NULL) {
        SDL_BlitSurface(
            image, NULL, appSurface,
            &(SDL_Rect) {(appSurface->w - image->w) / 2, (appSurface->h - image->h) / 2, 0, 0}
        );
    }
    video_applyToVideo();
}

void video_displayBlackScreen(void) {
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
                SDL_BlitSurface(verSurf, NULL, screen, &(SDL_Rect) {20, 450 - verSurf->h / 2, 0, 0});
                SDL_FreeSurface(verSurf);
            }
        }
        free(verStr);
    }
    SDL_RenderClear(renderer);
    SDL_UpdateTexture(texture, NULL, screen->pixels, screen->pitch);
    SDL_RenderCopy(renderer, texture, NULL, NULL);
    SDL_RenderPresent(renderer);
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

    if (appSurface) SDL_FreeSurface(appSurface);
    if (screen) SDL_FreeSurface(screen);
    if (texture) SDL_DestroyTexture(texture);
    if (renderer) SDL_DestroyRenderer(renderer);
    if (window) SDL_DestroyWindow(window);
    SDL_Quit();
}
