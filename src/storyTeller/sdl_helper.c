#include "sdl_helper.h"
#include "app_parameters.h"
#include "app_state.h"
#include "battery_guard.h"
#include "crypt_helpers.h"
#include "hal_hw.h"
#include "hal_paths.h"
#include "miyoo_fb.h"
#include "mp3_reader.h"
#include "thumb_cache.h"

#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#if defined(__ARM_NEON) || defined(__ARM_NEON__)
#include <arm_neon.h>
#endif

#include "SDL2/SDL_image.h"
#ifdef PLATFORM_MIYOOMINI
#include "SDL2/SDL_gfx.h"
#else
#include <SDL2/SDL2_rotozoom.h>
#endif

#include "utils/file.h"
#include "utils/str.h"

#ifndef M_PI
#define M_PI 3.14159265358979323846
#endif

#define SURFACE_CACHE_SIZE 64
#define CARD_CORNER_RADIUS 10

typedef struct {
    uint64_t hash;
    SDL_Surface *surface;
} surfaceCacheEntry;

static SDL_Window *window = NULL;
static SDL_Surface *screen = NULL;
static SDL_Surface *appSurface = NULL;
static SDL_Surface *prevFrameSurface = NULL;
static SDL_Surface *focusBackdropSurface = NULL;
static SDL_Surface *focusCardSurface = NULL;
static SDL_Surface *dimOverlaySurface = NULL;
static SDL_Texture *texture = NULL;
static SDL_Renderer *renderer = NULL;
static surfaceCacheEntry surfaceCache[SURFACE_CACHE_SIZE];

static UiAnimState animState;
static UiTransitionType pendingTransType = UI_TRANS_NONE;
static uint32_t pendingTransDurationMs = 0;
static UiRect pendingTransHeroRect = {0, 0, 0, 0};
static uint32_t lastAnimPresentMs = 0;
static bool holdRingDirty = false;
static bool videoRemainingInitialized = false;
#ifdef PLATFORM_MIYOOMINI
static bool fbWasScreenOff = false;
#endif

// Dirty-rect SDL_UpdateTexture tracking (~10x faster HUD / EQ / Aura updates!)
static bool textureFullUploadNeeded = true;
static SDL_Rect prevOverlayDirty = {0, 0, 0, 0};
static int lastDrawnBatteryPct = -999;

// Focus resting/lifted card state
static UiRect focusCardTargetRect = {0, 0, 0, 0};
static bool focusCardValid = false;

// Bedtime gentle fade-to-black completion hook
static bool fadeToBlackActive = false;
static void (*fadeToBlackCallback)(void) = NULL;

// Cached toast text surface (avoids per-frame TTF rasterization during 60fps slide)
static SDL_Surface *toastTextCache = NULL;
static char toastTextCachedStr[64] = "";

// Equalizer anchor position on screen
static int eqPosX = 0;
static int eqPosY = 0;
static int eqMaxH = 16;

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

static Uint8 video_clampAlpha(float v) {
    long a = lroundf(v);
    if (a < 0) return 0;
    if (a > 255) return 255;
    return (Uint8) a;
}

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

const char *video_getThumbCacheDir(void) {
    return video_thumbCacheDir();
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

// --- Low-level fast software vector primitives (32-bit RGB888 surfaces) ---

static inline void video_blendPixel(SDL_Surface *dst, int x, int y, Uint8 r, Uint8 g, Uint8 b, Uint8 a) {
    if (dst == NULL || a == 0 || x < 0 || y < 0 || x >= dst->w || y >= dst->h) return;
    Uint32 *p = (Uint32 *) ((Uint8 *) dst->pixels + y * dst->pitch) + x;
    if (a == 255) {
        *p = SDL_MapRGB(dst->format, r, g, b);
        return;
    }
    Uint8 dr, dg, db;
    SDL_GetRGB(*p, dst->format, &dr, &dg, &db);
    Uint32 inv = 255u - (Uint32) a;
    Uint8 or_ = (Uint8) (((Uint32) r * a + (Uint32) dr * inv) / 255u);
    Uint8 og_ = (Uint8) (((Uint32) g * a + (Uint32) dg * inv) / 255u);
    Uint8 ob_ = (Uint8) (((Uint32) b * a + (Uint32) db * inv) / 255u);
    *p = SDL_MapRGB(dst->format, or_, og_, ob_);
}

static void video_fillHLineAlpha(SDL_Surface *dst, int x0, int x1, int y, Uint8 r, Uint8 g, Uint8 b, Uint8 a) {
    if (dst == NULL || a == 0 || y < 0 || y >= dst->h) return;
    if (x0 < 0) x0 = 0;
    if (x1 > dst->w) x1 = dst->w;
    if (x0 >= x1) return;
    if (a == 255) {
        SDL_Rect rect = {x0, y, x1 - x0, 1};
        SDL_FillRect(dst, &rect, SDL_MapRGB(dst->format, r, g, b));
        return;
    }
    // Fast direct 32-bit shift blend (no per-pixel SDL_GetRGB/SDL_MapRGB or divides: ~8x faster on Cortex-A7!)
    Uint32 *row = (Uint32 *) ((Uint8 *) dst->pixels + y * dst->pitch);
    const Uint32 rShift = dst->format->Rshift;
    const Uint32 gShift = dst->format->Gshift;
    const Uint32 bShift = dst->format->Bshift;
    const Uint32 a256 = (Uint32) a;
    const Uint32 inv = 255u - a256;
    const Uint32 sr = (Uint32) r * a256;
    const Uint32 sg = (Uint32) g * a256;
    const Uint32 sb = (Uint32) b * a256;
    const Uint32 aMask = dst->format->Amask;
    int x = x0;
#if defined(__ARM_NEON) || defined(__ARM_NEON__)
    if ((rShift & 7u) == 0 && (gShift & 7u) == 0 && (bShift & 7u) == 0 &&
        rShift < 32u && gShift < 32u && bShift < 32u && (x1 - x) >= 8) {
        const int rIdx = (int) (rShift >> 3);
        const int gIdx = (int) (gShift >> 3);
        const int bIdx = (int) (bShift >> 3);
        const int aIdx = (aMask != 0u && (dst->format->Ashift & 7u) == 0 && dst->format->Ashift < 32u)
                             ? (int) (dst->format->Ashift >> 3)
                             : -1;
        const uint16x8_t vSr = vdupq_n_u16((uint16_t) sr);
        const uint16x8_t vSg = vdupq_n_u16((uint16_t) sg);
        const uint16x8_t vSb = vdupq_n_u16((uint16_t) sb);
        const uint8x8_t vInv = vdup_n_u8((uint8_t) inv);
        const uint8x8_t vAlpha255 = vdup_n_u8(255u);
        for (; x + 8 <= x1; x += 8) {
            uint8x8x4_t dstPx = vld4_u8((const uint8_t *) (row + x));
            dstPx.val[rIdx] = vshrn_n_u16(vmlal_u8(vSr, dstPx.val[rIdx], vInv), 8);
            dstPx.val[gIdx] = vshrn_n_u16(vmlal_u8(vSg, dstPx.val[gIdx], vInv), 8);
            dstPx.val[bIdx] = vshrn_n_u16(vmlal_u8(vSb, dstPx.val[bIdx], vInv), 8);
            if (aIdx >= 0) {
                dstPx.val[aIdx] = vAlpha255;
            }
            vst4_u8((uint8_t *) (row + x), dstPx);
        }
    }
#endif
    for (; x < x1; ++x) {
        Uint32 px = row[x];
        Uint32 dr = (px >> rShift) & 0xFFu;
        Uint32 dg = (px >> gShift) & 0xFFu;
        Uint32 db = (px >> bShift) & 0xFFu;
        Uint32 or_ = (sr + dr * inv) >> 8;
        Uint32 og_ = (sg + dg * inv) >> 8;
        Uint32 ob_ = (sb + db * inv) >> 8;
        row[x] = aMask | (or_ << rShift) | (og_ << gShift) | (ob_ << bShift);
    }
}

static void video_drawRoundedRectAlphaTo(SDL_Surface *dst, int x, int y, int w, int h, int radius,
                                         Uint8 r, Uint8 g, Uint8 b, Uint8 a) {
    if (dst == NULL || w <= 0 || h <= 0 || a == 0) return;
    if (radius < 0) radius = 0;
    if (radius > w / 2) radius = w / 2;
    if (radius > h / 2) radius = h / 2;

    if (radius == 0) {
        if (a == 255) {
            SDL_Rect rect = {x, y, w, h};
            SDL_FillRect(dst, &rect, SDL_MapRGB(dst->format, r, g, b));
        } else {
            for (int row = 0; row < h; ++row) {
                video_fillHLineAlpha(dst, x, x + w, y + row, r, g, b, a);
            }
        }
        return;
    }

    // Middle solid band
    int midH = h - 2 * radius;
    if (midH > 0) {
        if (a == 255) {
            SDL_Rect mid = {x, y + radius, w, midH};
            SDL_FillRect(dst, &mid, SDL_MapRGB(dst->format, r, g, b));
        } else {
            for (int row = 0; row < midH; ++row) {
                video_fillHLineAlpha(dst, x, x + w, y + radius + row, r, g, b, a);
            }
        }
    }

    // Rounded top & bottom caps
    float rf = (float) radius;
    for (int row = 0; row < radius; ++row) {
        float dy = rf - ((float) row + 0.5f);
        float dx = sqrtf(rf * rf - dy * dy);
        int inset = (int) floorf(rf - dx);
        if (inset < 0) inset = 0;
        video_fillHLineAlpha(dst, x + inset, x + w - inset, y + row, r, g, b, a);
        video_fillHLineAlpha(dst, x + inset, x + w - inset, y + h - 1 - row, r, g, b, a);
    }
}

static void video_drawCircleAlpha(SDL_Surface *dst, int cx, int cy, float radius,
                                  Uint8 r, Uint8 g, Uint8 b, Uint8 a) {
    if (dst == NULL || radius <= 0.2f || a == 0) return;
    int ri = (int) ceilf(radius);
    float r2 = radius * radius;
    for (int dy = -ri; dy <= ri; ++dy) {
        float fdy = (float) dy;
        float rem = r2 - fdy * fdy;
        if (rem < 0.0f) continue;
        int halfW = (int) lroundf(sqrtf(rem));
        video_fillHLineAlpha(dst, cx - halfW, cx + halfW + 1, cy + dy, r, g, b, a);
    }
}

static void video_blitSurfaceRounded(SDL_Surface *src, SDL_Surface *dst, int dstX, int dstY,
                                     int w, int h, int radius) {
    if (src == NULL || dst == NULL || w <= 0 || h <= 0) return;
    if (radius < 0) radius = 0;
    if (radius > w / 2) radius = w / 2;
    if (radius > h / 2) radius = h / 2;

    if (radius == 0) {
        SDL_Rect dstRect = {dstX, dstY, w, h};
        if (src->w == w && src->h == h) {
            SDL_BlitSurface(src, NULL, dst, &dstRect);
        } else {
            SDL_BlitScaled(src, NULL, dst, &dstRect);
        }
        return;
    }

    // Fast path when src matches target size (100% of cached 9-tile covers!)
    if (src->w == w && src->h == h) {
        int midH = h - 2 * radius;
        if (midH > 0) {
            SDL_Rect sMid = {0, radius, w, midH};
            SDL_Rect dMid = {dstX, dstY + radius, w, midH};
            SDL_BlitSurface(src, &sMid, dst, &dMid);
        }
        float rf = (float) radius;
        for (int row = 0; row < radius; ++row) {
            float dy = rf - ((float) row + 0.5f);
            float dx = sqrtf(rf * rf - dy * dy);
            int inset = (int) floorf(rf - dx);
            if (inset < 0) inset = 0;
            int spanW = w - 2 * inset;
            if (spanW > 0) {
                SDL_Rect sTop = {inset, row, spanW, 1};
                SDL_Rect dTop = {dstX + inset, dstY + row, spanW, 1};
                SDL_BlitSurface(src, &sTop, dst, &dTop);

                int botRow = h - 1 - row;
                SDL_Rect sBot = {inset, botRow, spanW, 1};
                SDL_Rect dBot = {dstX + inset, dstY + botRow, spanW, 1};
                SDL_BlitSurface(src, &sBot, dst, &dBot);
            }
        }
        return;
    }

    // Scaled rounded blit (used for the lifted active card: ~180x135)
    int midH = h - 2 * radius;
    if (midH > 0) {
        int srcY0 = (radius * src->h) / h;
        int srcY1 = ((h - radius) * src->h) / h;
        SDL_Rect sMid = {0, srcY0, src->w, (srcY1 > srcY0) ? (srcY1 - srcY0) : 1};
        SDL_Rect dMid = {dstX, dstY + radius, w, midH};
        SDL_BlitScaled(src, &sMid, dst, &dMid);
    }
    float rf = (float) radius;
    for (int row = 0; row < radius; ++row) {
        float dy = rf - ((float) row + 0.5f);
        float dx = sqrtf(rf * rf - dy * dy);
        int inset = (int) floorf(rf - dx);
        if (inset < 0) inset = 0;
        int spanW = w - 2 * inset;
        if (spanW > 0) {
            int sInset = (inset * src->w) / w;
            int sSpanW = src->w - 2 * sInset;
            if (sSpanW < 1) sSpanW = 1;

            int sTopY = (row * src->h) / h;
            SDL_Rect sTop = {sInset, sTopY, sSpanW, 1};
            SDL_Rect dTop = {dstX + inset, dstY + row, spanW, 1};
            SDL_BlitScaled(src, &sTop, dst, &dTop);

            int botRow = h - 1 - row;
            int sBotY = (botRow * src->h) / h;
            if (sBotY >= src->h) sBotY = src->h - 1;
            SDL_Rect sBot = {sInset, sBotY, sSpanW, 1};
            SDL_Rect dBot = {dstX + inset, dstY + botRow, spanW, 1};
            SDL_BlitScaled(src, &sBot, dst, &dBot);
        }
    }
}

static void video_drawRoundedBorderHollow(SDL_Surface *dst, int x, int y, int w, int h,
                                          int radius, int thickness, Uint8 r, Uint8 g, Uint8 b, Uint8 a) {
    if (dst == NULL || w <= 0 || h <= 0 || thickness <= 0 || a == 0) return;
    int ox = x - thickness;
    int oy = y - thickness;
    int ow = w + 2 * thickness;
    int oh = h + 2 * thickness;
    int outR = radius + thickness;
    int inR = radius;
    float outRf = (float) outR;
    float inRf = (float) inR;

    for (int row = 0; row < oh; ++row) {
        int py = oy + row;
        if (py < 0 || py >= dst->h) continue;

        int outInset = 0;
        if (row < outR) {
            float dy = outRf - ((float) row + 0.5f);
            outInset = (int) floorf(outRf - sqrtf(fmaxf(0.0f, outRf * outRf - dy * dy)));
        } else if (row >= oh - outR) {
            float dy = outRf - ((float) (oh - 1 - row) + 0.5f);
            outInset = (int) floorf(outRf - sqrtf(fmaxf(0.0f, outRf * outRf - dy * dy)));
        }
        int outL = ox + outInset;
        int outRgt = ox + ow - outInset;

        int inRow = row - thickness;
        if (inRow < 0 || inRow >= h) {
            video_fillHLineAlpha(dst, outL, outRgt, py, r, g, b, a);
        } else {
            int inInset = 0;
            if (inRow < inR) {
                float dy = inRf - ((float) inRow + 0.5f);
                inInset = (int) floorf(inRf - sqrtf(fmaxf(0.0f, inRf * inRf - dy * dy)));
            } else if (inRow >= h - inR) {
                float dy = inRf - ((float) (h - 1 - inRow) + 0.5f);
                inInset = (int) floorf(inRf - sqrtf(fmaxf(0.0f, inRf * inRf - dy * dy)));
            }
            int inL = x + inInset;
            int inRgt = x + w - inInset;
            video_fillHLineAlpha(dst, outL, inL, py, r, g, b, a);
            video_fillHLineAlpha(dst, inRgt, outRgt, py, r, g, b, a);
        }
    }
}

// --- Public drawing primitives ---

void video_screenBlack(void) {
    if (appSurface == NULL) return;
    SDL_FillRect(appSurface, NULL, SDL_MapRGB(appSurface->format, 0, 0, 0));
}

void video_drawRectangle(int x, int y, int width, int height, Uint8 r, Uint8 g, Uint8 b) {
    SDL_Rect rect = {x, y, width, height};
    SDL_FillRect(appSurface, &rect, SDL_MapRGB(appSurface->format, r, g, b));
}

void video_drawPillBar(int x, int y, int width, int height, Uint8 r, Uint8 g, Uint8 b) {
    if (width <= 0 || height <= 0) return;
    int rad = height / 2;
    if (rad > width / 2) rad = width / 2;
    video_drawRoundedRectAlphaTo(appSurface, x, y, width, height, rad, r, g, b, 255);
}

static void video_getAuraRgb(Uint8 *r, Uint8 *g, Uint8 *b) {
    *r = video_clampAlpha(animState.ambient.auraR.value);
    *g = video_clampAlpha(animState.ambient.auraG.value);
    *b = video_clampAlpha(animState.ambient.auraB.value);
}

static void video_drawFocusBorderTo(SDL_Surface *dst, int x, int y, int width, int height, float glowIntensity) {
    if (dst == NULL || width <= 0 || height <= 0) return;
    // Dynamic cover-sampled breathing outer aura (high-contrast Telmi Gold inner border stays crisp!)
    if (glowIntensity > 0.02f) {
        Uint8 ar, ag, ab;
        video_getAuraRgb(&ar, &ag, &ab);
        Uint8 haloA = video_clampAlpha(42.0f + 88.0f * glowIntensity);
        video_drawRoundedBorderHollow(dst, x - 4, y - 4, width + 8, height + 8,
                                      CARD_CORNER_RADIUS + 4, 4, ar, ag, ab, haloA);
    }
    // Crisp 5px rounded golden border
    video_drawRoundedBorderHollow(dst, x, y, width, height, CARD_CORNER_RADIUS, 5, 255, 186, 0, 255);
    // Subtle luminous 1px outer rim
    video_drawRoundedBorderHollow(dst, x - 4, y - 4, width + 8, height + 8,
                                  CARD_CORNER_RADIUS + 4, 1, 255, 230, 130, 180);
}

void video_drawFocusBorder(int x, int y, int width, int height) {
    video_drawFocusBorderTo(appSurface, x, y, width, height, 0.0f);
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

void video_screenAddRoundedCard(const char *dir, const char *name, int x, int y, int width, int height, int radius) {
    if (appSurface == NULL || width <= 0 || height <= 0) return;
    // Soft drop shadow baked into the page cache (0ms cost during gliding!)
    video_drawRoundedRectAlphaTo(appSurface, x - 2, y + 4, width + 4, height + 2, radius + 2, 10, 4, 22, 95);
    // Dark rounded card backing
    video_drawRoundedRectAlphaTo(appSurface, x, y, width, height, radius, 14, 8, 24, 255);

    char imagePath[640];
    snprintf(imagePath, sizeof(imagePath), "%s%s", dir, name);
    SDL_Surface *image = video_loadAndScaleImage(imagePath, width);
    if (image != NULL) {
        int drawH = (image->h < height) ? image->h : height;
        int drawY = y + (height - drawH) / 2;
        video_blitSurfaceRounded(image, appSurface, x, drawY, width, drawH, radius);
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

void video_screenWriteFontEllipsis(const char *text, TTF_Font *font, SDL_Color color,
                                   int x, int y, int align, int maxWidth) {
    if (text == NULL || text[0] == '\0' || font == NULL) return;
    if (maxWidth <= 0) {
        video_writeFontTo(appSurface, text, font, color, x, y, align);
        return;
    }
    int tw = 0, th = 0;
    if (TTF_SizeUTF8(font, text, &tw, &th) == 0 && tw <= maxWidth) {
        video_writeFontTo(appSurface, text, font, color, x, y, align);
        return;
    }
    // Trim cleanly on UTF-8 codepoint boundaries and append "..."
    char buf[256];
    snprintf(buf, sizeof(buf) - 4, "%s", text);
    size_t len = strlen(buf);
    while (len > 1) {
        len--;
        // Skip UTF-8 continuation bytes (10xxxxxx)
        while (len > 0 && ((unsigned char) buf[len] & 0xC0u) == 0x80u) {
            len--;
        }
        buf[len] = '\0';
        // Trim trailing space before ellipsis
        size_t trim = len;
        while (trim > 0 && buf[trim - 1] == ' ') trim--;
        char cand[260];
        snprintf(cand, sizeof(cand), "%.*s...", (int) trim, buf);
        if (TTF_SizeUTF8(font, cand, &tw, &th) == 0 && tw <= maxWidth) {
            video_writeFontTo(appSurface, cand, font, color, x, y, align);
            return;
        }
    }
    video_writeFontTo(appSurface, "...", font, color, x, y, align);
}

void video_drawPageDots(int currentPage, int totalPages, int centerX, int centerY) {
    if (appSurface == NULL || totalPages <= 1) return;
    UiPageDots dots;
    ui_anim_computePageDots(currentPage, totalPages, &dots);
    if (dots.count <= 1) return;

    int spacing = 14;
    int totalW = (dots.count - 1) * spacing;
    // Soft matching purple capsule covering the original small chevron so dots look crisp & clean
    video_drawRoundedRectAlphaTo(appSurface, centerX - totalW / 2 - 14, centerY - 9,
                                 totalW + 28, 18, 9, 37, 16, 58, 245);

    int startX = centerX - totalW / 2;
    for (int i = 0; i < dots.count; ++i) {
        int dx = startX + i * spacing;
        float scale = dots.dotScale[i];
        if (i == dots.activeSlot) {
            video_drawCircleAlpha(appSurface, dx, centerY, 4.2f, 255, 186, 0, 255);
        } else if (scale < 0.7f) {
            video_drawCircleAlpha(appSurface, dx, centerY, 2.0f, 175, 165, 200, 140);
        } else {
            video_drawCircleAlpha(appSurface, dx, centerY, 3.0f, 195, 188, 215, 195);
        }
    }
}

// --- Story carousel top visual filter pills (All / Recent / Favorites / In-Progress) ---

static void video_drawChevron(SDL_Surface *dst, int cx, int cy, int dir,
                              Uint8 r, Uint8 g, Uint8 b, Uint8 a) {
    if (dst == NULL || a == 0) return;
    for (int i = 0; i <= 4; ++i) {
        int px = cx + dir * (2 - i);
        int px2 = px - dir;
        if (i == 0) {
            video_blendPixel(dst, px, cy, r, g, b, a);
            video_blendPixel(dst, px2, cy, r, g, b, (Uint8) ((a * 3) / 4));
        } else {
            video_blendPixel(dst, px, cy - i, r, g, b, a);
            video_blendPixel(dst, px2, cy - i, r, g, b, (Uint8) ((a * 3) / 4));
            video_blendPixel(dst, px, cy + i, r, g, b, a);
            video_blendPixel(dst, px2, cy + i, r, g, b, (Uint8) ((a * 3) / 4));
        }
    }
}

static void video_drawIconGrid(SDL_Surface *dst, int cx, int cy, Uint8 r, Uint8 g, Uint8 b, Uint8 a) {
    // 2x2 mini rounded squares (12x12 total)
    video_drawRoundedRectAlphaTo(dst, cx - 6, cy - 6, 5, 5, 1, r, g, b, a);
    video_drawRoundedRectAlphaTo(dst, cx + 1, cy - 6, 5, 5, 1, r, g, b, a);
    video_drawRoundedRectAlphaTo(dst, cx - 6, cy + 1, 5, 5, 1, r, g, b, a);
    video_drawRoundedRectAlphaTo(dst, cx + 1, cy + 1, 5, 5, 1, r, g, b, a);
}

static void video_drawIconClock(SDL_Surface *dst, int cx, int cy, Uint8 r, Uint8 g, Uint8 b, Uint8 a) {
    // Anti-aliased circular clock face ring (outer R=6.4, inner R=4.6)
    const float rOut = 6.4f;
    const float rIn = 4.6f;
    for (int dy = -7; dy <= 7; ++dy) {
        for (int dx = -7; dx <= 7; ++dx) {
            float d = sqrtf((float) (dx * dx + dy * dy));
            if (d > rOut + 0.6f || d < rIn - 0.6f) continue;
            float covOut = (d <= rOut - 0.5f) ? 1.0f : (rOut + 0.5f - d);
            float covIn = (d >= rIn + 0.5f) ? 1.0f : (d - (rIn - 0.5f));
            float cov = covOut < covIn ? covOut : covIn;
            if (cov <= 0.0f) continue;
            if (cov > 1.0f) cov = 1.0f;
            video_blendPixel(dst, cx + dx, cy + dy, r, g, b, video_clampAlpha((float) a * cov));
        }
    }
    // Minute hand pointing up (12 o'clock) + hour hand pointing right (3 o'clock)
    for (int dy = -3; dy <= 0; ++dy) {
        video_blendPixel(dst, cx, cy + dy, r, g, b, a);
        video_blendPixel(dst, cx - 1, cy + dy, r, g, b, (Uint8) ((a * 2) / 3));
    }
    for (int dx = 0; dx <= 3; ++dx) {
        video_blendPixel(dst, cx + dx, cy, r, g, b, a);
        video_blendPixel(dst, cx + dx, cy + 1, r, g, b, (Uint8) ((a * 2) / 3));
    }
}

static void video_drawIconHeart(SDL_Surface *dst, int cx, int cy, Uint8 r, Uint8 g, Uint8 b, Uint8 a) {
    // Symmetrical 13x12 crisp heart: two upper lobes + tapered lower triangle
    video_drawCircleAlpha(dst, cx - 3, cy - 2, 3.1f, r, g, b, a);
    video_drawCircleAlpha(dst, cx + 3, cy - 2, 3.1f, r, g, b, a);
    for (int dy = -1; dy <= 6; ++dy) {
        float t = (float) (dy + 1) / 7.0f;
        int halfW = (int) lroundf(6.0f * (1.0f - t));
        if (halfW < 0) halfW = 0;
        video_fillHLineAlpha(dst, cx - halfW, cx + halfW + 1, cy + dy, r, g, b, a);
    }
}

static void video_drawIconPlay(SDL_Surface *dst, int cx, int cy, Uint8 r, Uint8 g, Uint8 b, Uint8 a) {
    // Bold right-pointing play triangle (optically centered)
    for (int dy = -5; dy <= 5; ++dy) {
        int span = (int) lroundf(9.0f * (1.0f - fabsf((float) dy) / 5.5f));
        if (span < 1) span = 1;
        video_fillHLineAlpha(dst, cx - 4, cx - 4 + span, cy + dy, r, g, b, a);
    }
}

void video_drawShelfPills(VideoShelfId activeShelf, const bool available[VIDEO_SHELF_COUNT]) {
    if (appSurface == NULL || available == NULL) return;

    VideoShelfId visible[VIDEO_SHELF_COUNT];
    int visibleCount = 0;
    for (int i = 0; i < VIDEO_SHELF_COUNT; ++i) {
        if (available[i]) {
            visible[visibleCount++] = (VideoShelfId) i;
        }
    }
    if (visibleCount <= 1) {
        return;
    }

    const int pillW = 38;
    const int pillH = 26;
    const int pillR = 13;
    const int gap = 8;
    const int chevronPad = 20;
    const int pillY = 10;
    const int centerX = appSurface->w / 2;

    int pillsW = visibleCount * pillW + (visibleCount - 1) * gap;
    int trayW = pillsW + chevronPad * 2;
    int trayH = pillH + 6;
    int trayX = centerX - trayW / 2;
    int trayY = pillY - 3;
    int trayR = trayH / 2;

    // Soft drop shadow + frosted dark-purple pill tray + subtle hairline rim
    video_drawRoundedRectAlphaTo(appSurface, trayX - 1, trayY + 2, trayW + 2, trayH + 1, trayR + 1, 8, 2, 18, 95);
    video_drawRoundedRectAlphaTo(appSurface, trayX, trayY, trayW, trayH, trayR, 26, 11, 44, 212);
    video_drawRoundedBorderHollow(appSurface, trayX + 1, trayY + 1, trayW - 2, trayH - 2, trayR - 1, 1,
                                  145, 125, 175, 90);

    // Subtle L1 / R1 edge chevron hints
    int cy = pillY + pillH / 2;
    video_drawChevron(appSurface, trayX + 10, cy, -1, 220, 210, 238, 175);
    video_drawChevron(appSurface, trayX + trayW - 11, cy, 1, 220, 210, 238, 175);

    int startX = centerX - pillsW / 2;
    for (int slot = 0; slot < visibleCount; ++slot) {
        VideoShelfId id = visible[slot];
        int px = startX + slot * (pillW + gap);
        int icx = px + pillW / 2;
        bool isActive = (id == activeShelf);

        Uint8 ir, ig, ib, ia;
        if (isActive) {
            video_drawRoundedRectAlphaTo(appSurface, px, pillY, pillW, pillH, pillR, 255, 186, 0, 255);
            video_drawRoundedBorderHollow(appSurface, px + 1, pillY + 1, pillW - 2, pillH - 2, pillR - 1, 1,
                                          255, 232, 140, 170);
            ir = 37;
            ig = 16;
            ib = 58;
            ia = 255;
        } else {
            video_drawRoundedRectAlphaTo(appSurface, px, pillY, pillW, pillH, pillR, 52, 26, 82, 175);
            ir = 235;
            ig = 228;
            ib = 245;
            ia = 235;
        }

        switch (id) {
            case VIDEO_SHELF_ALL:
                video_drawIconGrid(appSurface, icx, cy, ir, ig, ib, ia);
                break;
            case VIDEO_SHELF_RECENT:
                video_drawIconClock(appSurface, icx, cy, ir, ig, ib, ia);
                break;
            case VIDEO_SHELF_FAVORITES:
                video_drawIconHeart(appSurface, icx, cy, ir, ig, ib, ia);
                break;
            case VIDEO_SHELF_IN_PROGRESS:
                video_drawIconPlay(appSurface, icx, cy, ir, ig, ib, ia);
                break;
            default:
                break;
        }
    }
}

// --- Modal / overlay drawing primitives ---

SDL_Surface *video_getAppSurface(void) {
    return appSurface;
}

void video_clearAppSurface(Uint8 r, Uint8 g, Uint8 b) {
    if (appSurface == NULL) return;
    SDL_FillRect(appSurface, NULL, SDL_MapRGB(appSurface->format, r, g, b));
}

void video_drawRoundedRectAlpha(int x, int y, int w, int h, int radius,
                                Uint8 r, Uint8 g, Uint8 b, Uint8 a) {
    video_drawRoundedRectAlphaTo(appSurface, x, y, w, h, radius, r, g, b, a);
}

void video_drawRoundedBorderAlpha(int x, int y, int w, int h, int radius, int thickness,
                                  Uint8 r, Uint8 g, Uint8 b, Uint8 a) {
    video_drawRoundedBorderHollow(appSurface, x, y, w, h, radius, thickness, r, g, b, a);
}

void video_drawTextLeft(const char *text, TTF_Font *font, SDL_Color color, int x, int y) {
    video_writeFontTo(appSurface, text, font, color, x, y, SDL_ALIGN_LEFT);
}

void video_drawTextRight(const char *text, TTF_Font *font, SDL_Color color, int rightX, int y) {
    video_writeFontTo(appSurface, text, font, color, rightX, y, SDL_ALIGN_RIGHT);
}

void video_drawTextCenter(const char *text, TTF_Font *font, SDL_Color color, int centerX, int y) {
    video_writeFontTo(appSurface, text, font, color, centerX, y, SDL_ALIGN_CENTER);
}

// --- Lifted active card rendering (Apple TV / Switch ~5% cozy pop) ---

static void video_drawLiftedFocusCardTo(SDL_Surface *dst, int x, int y, int w, int h,
                                        float lift, float glowIntensity) {
    if (dst == NULL || w <= 0 || h <= 0) return;
    int padX = (int) lroundf(4.5f * lift);
    int padY = (int) lroundf(3.5f * lift);
    int lx = x - padX;
    int ly = y - padY;
    int lw = w + 2 * padX;
    int lh = h + 2 * padY;

    // Deeper elevation shadow underneath the lifted card
    if (lift > 0.05f) {
        Uint8 shA = video_clampAlpha(125.0f * lift);
        video_drawRoundedRectAlphaTo(dst, lx - 4, ly + 7, lw + 8, lh + 4,
                                     CARD_CORNER_RADIUS + 4, 8, 2, 18, shA);
    }
    // Rounded golden border (+ breathing halo if active) + solid golden corner backing so lifted corners never show dark slivers
    video_drawFocusBorderTo(dst, lx, ly, lw, lh, glowIntensity);
    video_drawRoundedRectAlphaTo(dst, lx, ly, lw, lh, CARD_CORNER_RADIUS, 255, 186, 0, 255);
    // Scaled lifted card cover with crisp rounded corners
    if (focusCardSurface != NULL && focusCardValid) {
        video_blitSurfaceRounded(focusCardSurface, dst, lx, ly, lw, lh, CARD_CORNER_RADIUS + 2);
    }
}

// --- Status bar & HUD overlays ---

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
        // Slide smoothly up from bottom without expensive 307K-pixel double-alpha multiply on Cortex-A7!
        int yOff = (int) lroundf((1.0f - animState.hud.lockSlide.value) * 90.0f);
        int xOff = (int) lroundf(animState.hud.lockWiggle.offset);
        SDL_Rect dstRect = {xOff, yOff, 0, 0};
        SDL_BlitSurface(image, NULL, screen, &dstRect);
    }
}

static void video_showToast(void) {
    if (!animState.toast.active || animState.toast.slide <= 0.01f || animState.toast.text[0] == '\0') {
        return;
    }
    if (strcmp(toastTextCachedStr, animState.toast.text) != 0 || toastTextCache == NULL) {
        if (toastTextCache != NULL) {
            SDL_FreeSurface(toastTextCache);
            toastTextCache = NULL;
        }
        snprintf(toastTextCachedStr, sizeof(toastTextCachedStr), "%s", animState.toast.text);
        if (fontBold18 != NULL) {
            toastTextCache = TTF_RenderUTF8_Blended(fontBold18, toastTextCachedStr, colorWhite);
        }
    }
    if (toastTextCache == NULL) return;

    float s = animState.toast.slide;
    int pillW = toastTextCache->w + 34;
    if (pillW < 84) pillW = 84;
    if (pillW > 520) pillW = 520;
    int pillH = 34;
    int pillX = (screen->w - pillW) / 2;
    int pillY = (int) lroundf(-38.0f + 44.0f * s); // glides smoothly to y = 6 (cleanly covers top chevron)

    // Soft drop shadow + translucent dark purple pill + warm golden hairline
    video_drawRoundedRectAlphaTo(screen, pillX - 2, pillY + 3, pillW + 4, pillH + 2, 17,
                                 8, 2, 18, video_clampAlpha(105.0f * s));
    video_drawRoundedRectAlphaTo(screen, pillX, pillY, pillW, pillH, 17,
                                 32, 14, 52, video_clampAlpha(232.0f * s));
    video_drawRoundedBorderHollow(screen, pillX + 1, pillY + 1, pillW - 2, pillH - 2, 16, 2,
                                  255, 186, 0, video_clampAlpha(220.0f * s));

    SDL_SetSurfaceAlphaMod(toastTextCache, video_clampAlpha(255.0f * s));
    SDL_Rect txtDst = {pillX + (pillW - toastTextCache->w) / 2, pillY + (pillH - toastTextCache->h) / 2 - 1, 0, 0};
    SDL_BlitSurface(toastTextCache, NULL, screen, &txtDst);
    SDL_SetSurfaceAlphaMod(toastTextCache, 255);
}

static void video_showHoldRing(void) {
    if (!animState.holdRing.active || animState.holdRing.progress <= 0.01f) {
        return;
    }
    int cx = animState.holdRing.cx;
    int cy = animState.holdRing.cy;
    float r = (float) animState.holdRing.radius;
    float prog = animState.holdRing.progress;

    // Soft circular dark-purple scrim behind the ring for high contrast on any cover
    video_drawCircleAlpha(screen, cx, cy, r + 8.0f, 26, 12, 44, 165);

    // Background track ring
    const int trackSteps = 72;
    for (int i = 0; i < trackSteps; ++i) {
        float ang = (float) i * (2.0f * (float) M_PI / (float) trackSteps);
        int px = cx + (int) lroundf(r * cosf(ang));
        int py = cy + (int) lroundf(r * sinf(ang));
        video_drawCircleAlpha(screen, px, py, 2.6f, 120, 105, 145, 145);
    }

    // Golden progress arc sweeping clockwise from 12 o'clock (-PI/2)
    int arcSteps = (int) lroundf(110.0f * prog);
    if (arcSteps < 1) arcSteps = 1;
    for (int i = 0; i <= arcSteps; ++i) {
        float ang = -(float) M_PI * 0.5f + ((float) i / 110.0f) * 2.0f * (float) M_PI;
        int px = cx + (int) lroundf(r * cosf(ang));
        int py = cy + (int) lroundf(r * sinf(ang));
        video_drawCircleAlpha(screen, px, py, 3.3f, 255, 186, 0, 255);
    }
}

static void video_showStarPop(void) {
    if (!animState.starPop.active) return;
    float p = animState.starPop.progress;
    int cx = animState.starPop.cx;
    int cy = animState.starPop.cy;

    // Expanding warm golden halo ring
    float ringR = 8.0f + 28.0f * p;
    Uint8 ringA = video_clampAlpha(210.0f * (1.0f - p));
    if (ringA > 5) {
        const int steps = 40;
        for (int i = 0; i < steps; ++i) {
            float ang = (float) i * (2.0f * (float) M_PI / (float) steps);
            int px = cx + (int) lroundf(ringR * cosf(ang));
            int py = cy + (int) lroundf(ringR * sinf(ang));
            video_drawCircleAlpha(screen, px, py, 1.8f, 255, 210, 60, ringA);
        }
    }
    // Brief bright core sparkle when starring
    if (animState.starPop.added && p < 0.7f) {
        float pulse = sinf((p / 0.7f) * (float) M_PI);
        video_drawCircleAlpha(screen, cx, cy, 4.0f + 9.0f * pulse, 255, 232, 130, video_clampAlpha(180.0f * pulse));
    }
}

static void video_showEqualizer(void) {
    if (!animState.ambient.eqEnabled || eqMaxH <= 0) return;
    for (int i = 0; i < 3; ++i) {
        int barH = (int) lroundf((float) eqMaxH * animState.ambient.eqBars[i]);
        if (barH < 4) barH = 4;
        if (barH > eqMaxH) barH = eqMaxH;
        int bx = eqPosX + i * 7;
        int by = eqPosY + (eqMaxH - barH);
        video_drawRoundedRectAlphaTo(screen, bx, by, 4, barH, 2, 255, 186, 0, 235);
    }
}

// --- Compositor ---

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
            case UI_TRANS_SLIDE_UP: {
                int offset = (int) lroundf((float) h * p);
                SDL_Rect prevDst = {0, -offset, 0, 0};
                SDL_Rect nextDst = {0, h - offset, 0, 0};
                SDL_BlitSurface(prevFrameSurface, NULL, dst, &prevDst);
                SDL_BlitSurface(appSurface, NULL, dst, &nextDst);
                return;
            }
            case UI_TRANS_SLIDE_DOWN: {
                int offset = (int) lroundf((float) h * p);
                SDL_Rect prevDst = {0, offset, 0, 0};
                SDL_Rect nextDst = {0, offset - h, 0, 0};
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
            case UI_TRANS_FADE_TO_BLACK: {
                SDL_BlitSurface(prevFrameSurface, NULL, dst, NULL);
                video_blendDimRect(dst, 0, 0, w, h, video_clampAlpha(255.0f * p));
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
                    video_drawFocusBorderTo(dst, cur.x, cur.y, cur.w, cur.h, 0.0f);
                }
                int rad = (int) lroundf((float) CARD_CORNER_RADIUS * (1.0f - p));
                video_blitSurfaceRounded(appSurface, dst, cur.x, cur.y, cur.w, cur.h, rad);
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
                    video_drawFocusBorderTo(dst, cur.x, cur.y, cur.w, cur.h, 0.0f);
                }
                int rad = (int) lroundf((float) CARD_CORNER_RADIUS * p);
                video_blitSurfaceRounded(prevFrameSurface, dst, cur.x, cur.y, cur.w, cur.h, rad);
                return;
            }
            default:
                break;
        }
    }

    // Active focus glide or arrival lift pop (only while actually moving/lifting!)
    if (focusBackdropSurface != NULL && (animState.focus.active || animState.focus.liftActive)) {
        SDL_BlitSurface(focusBackdropSurface, NULL, dst, NULL);
        if (animState.focus.active) {
            int fx = (int) lroundf(animState.focus.x.value);
            int fy = (int) lroundf(animState.focus.y.value);
            video_drawFocusBorderTo(dst, fx, fy, animState.focus.w, animState.focus.h, animState.ambient.glowIntensity);
        } else if (focusCardValid) {
            video_drawLiftedFocusCardTo(dst, focusCardTargetRect.x, focusCardTargetRect.y,
                                        focusCardTargetRect.w, focusCardTargetRect.h,
                                        animState.focus.lift.value, animState.ambient.glowIntensity);
        }
        return;
    }

    if (animState.screenBounce.active) {
        int offX = (int) lroundf(animState.screenBounce.offset);
        SDL_FillRect(dst, NULL, SDL_MapRGB(dst->format, 0, 0, 0));
        SDL_Rect dstRect = {offX, 0, 0, 0};
        SDL_BlitSurface(appSurface, NULL, dst, &dstRect);
        return;
    }

    // Fast resting path: appSurface already contains the baked lifted card + shadow!
    // When ambient breathing glow is active, add ONLY the lightweight 4px dynamic outer aura (~0.15ms vs 25ms!).
    SDL_BlitSurface(appSurface, NULL, dst, NULL);
    if (animState.ambient.glowActive && animState.ambient.glowIntensity > 0.02f && focusCardValid) {
        int padX = 5;
        int padY = 4;
        int lx = focusCardTargetRect.x - padX;
        int ly = focusCardTargetRect.y - padY;
        int lw = focusCardTargetRect.w + 2 * padX;
        int lh = focusCardTargetRect.h + 2 * padY;
        Uint8 ar, ag, ab;
        video_getAuraRgb(&ar, &ag, &ab);
        Uint8 haloA = video_clampAlpha(42.0f + 88.0f * animState.ambient.glowIntensity);
        video_drawRoundedBorderHollow(dst, lx - 5, ly - 5, lw + 10, lh + 10,
                                      CARD_CORNER_RADIUS + 5, 4, ar, ag, ab, haloA);
    }
}

static SDL_Rect video_rectUnion(SDL_Rect a, SDL_Rect b) {
    if (a.w <= 0 || a.h <= 0) return b;
    if (b.w <= 0 || b.h <= 0) return a;
    int x0 = (a.x < b.x) ? a.x : b.x;
    int y0 = (a.y < b.y) ? a.y : b.y;
    int x1 = ((a.x + a.w) > (b.x + b.w)) ? (a.x + a.w) : (b.x + b.w);
    int y1 = ((a.y + a.h) > (b.y + b.h)) ? (a.y + a.h) : (b.y + b.h);
    SDL_Rect r = {x0, y0, x1 - x0, y1 - y0};
    return r;
}

static SDL_Rect video_rectClamp(SDL_Rect r, int maxW, int maxH) {
    if (r.w <= 0 || r.h <= 0) {
        SDL_Rect empty = {0, 0, 0, 0};
        return empty;
    }
    int x0 = r.x < 0 ? 0 : r.x;
    int y0 = r.y < 0 ? 0 : r.y;
    int x1 = (r.x + r.w) > maxW ? maxW : (r.x + r.w);
    int y1 = (r.y + r.h) > maxH ? maxH : (r.y + r.h);
    if (x1 <= x0 || y1 <= y0) {
        SDL_Rect empty = {0, 0, 0, 0};
        return empty;
    }
    SDL_Rect out = {x0, y0, x1 - x0, y1 - y0};
    return out;
}

static SDL_Rect video_computeLightweightOverlayRect(void) {
    SDL_Rect r = {0, 0, 0, 0};
    if (animState.hud.barKind != UI_HUD_BAR_NONE && animState.hud.barSlide.value > 0.01f) {
        SDL_Rect barR = {0, 0, 72, screen->h};
        r = video_rectUnion(r, barR);
    }
    if (animState.ambient.eqEnabled && eqMaxH > 0) {
        SDL_Rect eqR = {eqPosX - 2, eqPosY - 2, 24, eqMaxH + 4};
        r = video_rectUnion(r, eqR);
    }
    if (animState.ambient.glowActive && animState.ambient.glowIntensity > 0.02f && focusCardValid) {
        int lx = focusCardTargetRect.x - 5;
        int ly = focusCardTargetRect.y - 4;
        int lw = focusCardTargetRect.w + 10;
        int lh = focusCardTargetRect.h + 8;
        SDL_Rect auraR = {lx - 12, ly - 12, lw + 24, lh + 24};
        r = video_rectUnion(r, auraR);
    }
    return video_rectClamp(r, screen->w, screen->h);
}

bool video_isDirectFbActive(void) {
    return miyoo_fb_isActive();
}

static bool video_hasOutput(void) {
    if (screen == NULL) return false;
#ifdef PLATFORM_MIYOOMINI
    if (miyoo_fb_isActive()) return true;
#endif
    return renderer != NULL && texture != NULL;
}

static void video_presentSurface(const SDL_Rect *dirtyRect) {
    if (screen == NULL) return;
#ifdef PLATFORM_MIYOOMINI
    if (miyoo_fb_isActive()) {
        (void) dirtyRect;
        if (!hal_display_isEnabled()) {
            fbWasScreenOff = true;
            return;
        }
        if (fbWasScreenOff) {
            fbWasScreenOff = false;
            miyoo_fb_syncBuffer();
        }
        miyoo_fb_present(screen->pixels, screen->w, screen->h, screen->pitch);
        return;
    }
#endif
    if (renderer == NULL || texture == NULL) return;
#ifdef PLATFORM_MIYOOMINI
    // Fallback SDL2 path on Miyoo Mini: MMIYOO_UpdateTexture ignores the rect parameter
    // and always reads a full 640x480 frame starting from `pixels`.
    (void) dirtyRect;
    SDL_UpdateTexture(texture, NULL, screen->pixels, screen->pitch);
#else
    if (dirtyRect != NULL && dirtyRect->w > 0 && dirtyRect->h > 0) {
        const Uint8 *srcPtr = (const Uint8 *) screen->pixels +
                              dirtyRect->y * screen->pitch +
                              dirtyRect->x * screen->format->BytesPerPixel;
        SDL_UpdateTexture(texture, dirtyRect, srcPtr, screen->pitch);
    } else {
        SDL_UpdateTexture(texture, NULL, screen->pixels, screen->pitch);
    }
#endif
    SDL_RenderCopy(renderer, texture, NULL, NULL);
    SDL_RenderPresent(renderer);
}

static void video_presentFrame(void) {
    if (!video_hasOutput()) return;
#ifdef PLATFORM_MIYOOMINI
    if (miyoo_fb_isActive() && !hal_display_isEnabled()) {
        fbWasScreenOff = true;
        textureFullUploadNeeded = true;
        return;
    }
#endif
    uint32_t nowMs = SDL_GetTicks();
    video_syncHudState(nowMs);

    bool complexOverlay = animState.transition.active ||
                          animState.focus.active ||
                          animState.focus.liftActive ||
                          animState.screenBounce.active ||
                          animState.toast.active ||
                          animState.holdRing.active ||
                          holdRingDirty ||
                          animState.starPop.active ||
                          animState.hud.lockSlide.value > 0.01f ||
                          animState.hud.lockSlide.active;

    SDL_Rect curOverlayDirty = video_computeLightweightOverlayRect();

    // Fast dirty-rect path: when ONLY lightweight overlays (Volume/Brightness bar, Equalizer,
    // resting Dynamic Aura, or Battery) changed, blit & upload ONLY the dirty sub-rectangle (~10x faster!).
    if (!textureFullUploadNeeded && !complexOverlay) {
        SDL_Rect batRect = {525, 0, 96, 28};
        int curBat = app_battery_getPercentage();
        SDL_Rect uploadRect = video_rectUnion(curOverlayDirty, prevOverlayDirty);
        if (curBat != lastDrawnBatteryPct) {
            uploadRect = video_rectUnion(uploadRect, batRect);
        }
        uploadRect = video_rectClamp(uploadRect, screen->w, screen->h);

        if (uploadRect.w > 0 && uploadRect.h > 0) {
            SDL_BlitSurface(appSurface, &uploadRect, screen, &uploadRect);
            SDL_SetClipRect(screen, &uploadRect);
            if (animState.ambient.glowActive && animState.ambient.glowIntensity > 0.02f && focusCardValid) {
                int lx = focusCardTargetRect.x - 5;
                int ly = focusCardTargetRect.y - 4;
                int lw = focusCardTargetRect.w + 10;
                int lh = focusCardTargetRect.h + 8;
                Uint8 ar, ag, ab;
                video_getAuraRgb(&ar, &ag, &ab);
                Uint8 haloA = video_clampAlpha(42.0f + 88.0f * animState.ambient.glowIntensity);
                video_drawRoundedBorderHollow(screen, lx - 5, ly - 5, lw + 10, lh + 10,
                                              CARD_CORNER_RADIUS + 5, 4, ar, ag, ab, haloA);
            }
            if (SDL_HasIntersection(&uploadRect, &batRect)) {
                video_showBattery();
                lastDrawnBatteryPct = curBat;
            }
            video_showEqualizer();
            video_showBar();
            SDL_SetClipRect(screen, NULL);

            video_presentSurface(&uploadRect);
            lastAnimPresentMs = nowMs;
        }
        prevOverlayDirty = curOverlayDirty;
        holdRingDirty = false;
        return;
    }

    video_composeBaseTo(screen);

    bool fadingDark = animState.transition.active && animState.transition.type == UI_TRANS_FADE_TO_BLACK;
    if (!fadingDark) {
        video_showBattery();
        lastDrawnBatteryPct = app_battery_getPercentage();
        video_showEqualizer();
        video_showStarPop();
        video_showAppLock();
        video_showHoldRing();
        video_showToast();
        video_showBar();
    }

    // Full-screen opaque 640x480 canvas covers 100% of the viewport — skip redundant clear.
    video_presentSurface(NULL);
    lastAnimPresentMs = nowMs;
    holdRingDirty = false;
    prevOverlayDirty = curOverlayDirty;
    // If a complex overlay/transition was active on this frame, ensure the next frame does a clean full upload
    // so finishing edges (toast/lock/holdRing/focus) can never leave pixels behind.
    textureFullUploadNeeded = complexOverlay;
}

void video_applyToVideo(void) {
    textureFullUploadNeeded = true;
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

void video_presentModal(void) {
    if (!video_hasOutput() || appSurface == NULL) return;
    if (!hal_display_isEnabled()) {
#ifdef PLATFORM_MIYOOMINI
        fbWasScreenOff = true;
#endif
        textureFullUploadNeeded = true;
        return;
    }
    SDL_BlitSurface(appSurface, NULL, screen, NULL);
    video_presentSurface(NULL);
    textureFullUploadNeeded = true;
}

void video_refreshHud(void) {
    if (!hal_display_isEnabled()) {
#ifdef PLATFORM_MIYOOMINI
        fbWasScreenOff = true;
#endif
        textureFullUploadNeeded = true;
        return;
    }
    uint32_t nowMs = SDL_GetTicks();
    video_syncHudState(nowMs);
    // If HUD animations are active, let the VSync-paced video_anim_tick() present cleanly on the next tick
    // instead of presenting twice back-to-back (which causes flicker on double-buffered LCDs)!
    if (!ui_anim_isActive(&animState)) {
        video_presentFrame();
    }
}

void video_anim_setEnabled(bool enabled) {
    ui_anim_setEnabled(&animState, enabled);
    if (!enabled) {
        pendingTransType = UI_TRANS_NONE;
        fadeToBlackActive = false;
        fadeToBlackCallback = NULL;
    }
}

bool video_anim_isEnabled(void) {
    return ui_anim_isEnabled(&animState);
}

bool video_anim_isActive(void) {
    return hal_display_isEnabled() && ui_anim_isActive(&animState);
}

bool video_anim_isAmbientActive(void) {
    return hal_display_isEnabled() && ui_anim_isAmbientActive(&animState);
}

int video_anim_ambientWaitMs(void) {
    if (!hal_display_isEnabled() || !ui_anim_isAmbientActive(&animState)) {
        return 0;
    }
    return (int) ui_anim_ambientWaitMs(&animState, SDL_GetTicks());
}

void video_anim_cancelFadeToBlack(void) {
    if (fadeToBlackActive) {
        fadeToBlackActive = false;
        fadeToBlackCallback = NULL;
        if (animState.transition.active && animState.transition.type == UI_TRANS_FADE_TO_BLACK) {
            ui_anim_cancelTransition(&animState);
        }
    }
}

bool video_anim_isFadingToBlack(void) {
    return fadeToBlackActive;
}

void video_anim_startFadeToBlack(uint32_t durationMs, void (*onComplete)(void)) {
    if (!animState.enabled || !hal_display_isEnabled() || prevFrameSurface == NULL || durationMs == 0u) {
        fadeToBlackActive = false;
        fadeToBlackCallback = NULL;
        video_displayBlackScreen();
        hal_display_setScreen(false);
        if (onComplete != NULL) onComplete();
        return;
    }
    video_composeBaseTo(prevFrameSurface);
    pendingTransType = UI_TRANS_NONE;
    fadeToBlackActive = true;
    fadeToBlackCallback = onComplete;
    ui_anim_setAmbientGlow(&animState, false, SDL_GetTicks());
    ui_anim_setAmbientEq(&animState, false, SDL_GetTicks());
    UiRect empty = {0, 0, 0, 0};
    ui_anim_startTransition(&animState, UI_TRANS_FADE_TO_BLACK, SDL_GetTicks(), durationMs, empty);
    video_presentFrame();
}

void video_anim_cancelAll(void) {
    pendingTransType = UI_TRANS_NONE;
    fadeToBlackActive = false;
    fadeToBlackCallback = NULL;
    ui_anim_cancelTransition(&animState);
    ui_anim_focusCancel(&animState);
    focusCardValid = false;
    animState.screenBounce.active = false;
    animState.screenBounce.offset = 0.0f;
    animState.hud.barNudge.active = false;
    animState.hud.barNudge.offset = 0.0f;
    animState.hud.lockWiggle.active = false;
    animState.hud.lockWiggle.offset = 0.0f;
    animState.toast.active = false;
    animState.toast.slide = 0.0f;
    animState.starPop.active = false;
    animState.holdRing.active = false;
    animState.ambient.glowActive = false;
    animState.ambient.glowEnabled = false;
    animState.ambient.glowIntensity = 0.0f;
    animState.ambient.eqEnabled = false;
    ui_spring_setTarget(&animState.hud.barSlide, animState.hud.barSlide.target, true);
    ui_spring_setTarget(&animState.hud.barFill, animState.hud.barFill.target, true);
    ui_spring_setTarget(&animState.hud.lockSlide, animState.hud.lockSlide.target, true);
    ui_spring_setTarget(&animState.ambient.auraR, animState.ambient.auraR.target, true);
    ui_spring_setTarget(&animState.ambient.auraG, animState.ambient.auraG.target, true);
    ui_spring_setTarget(&animState.ambient.auraB, animState.ambient.auraB.target, true);
    if (animState.hud.barSlide.value <= 0.01f) {
        animState.hud.barKind = UI_HUD_BAR_NONE;
    }
    textureFullUploadNeeded = true;
}

void video_anim_prepareZoom(UiTransitionType type, UiRect heroRect, uint32_t durationMs) {
    video_anim_cancelFadeToBlack();
    if (!animState.enabled || !hal_display_isEnabled() || prevFrameSurface == NULL || type == UI_TRANS_NONE) {
        pendingTransType = UI_TRANS_NONE;
        return;
    }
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

void video_anim_captureFocusCard(int x, int y, int w, int h) {
    if (appSurface == NULL || w <= 0 || h <= 0) {
        focusCardValid = false;
        return;
    }
    if (focusCardSurface == NULL || focusCardSurface->w != w || focusCardSurface->h != h) {
        if (focusCardSurface != NULL) {
            SDL_FreeSurface(focusCardSurface);
        }
#ifdef PLATFORM_MIYOOMINI
        focusCardSurface = SDL_CreateRGBSurfaceWithFormat(0, w, h, 32, SDL_PIXELFORMAT_ARGB8888);
        if (focusCardSurface != NULL) {
            SDL_SetSurfaceBlendMode(focusCardSurface, SDL_BLENDMODE_NONE);
        }
#else
        focusCardSurface = SDL_CreateRGBSurface(0, w, h, 32, 0, 0, 0, 0);
#endif
    }
    if (focusCardSurface == NULL) {
        focusCardValid = false;
        return;
    }
    SDL_Rect srcRect = {x, y, w, h};
    SDL_BlitSurface(appSurface, &srcRect, focusCardSurface, NULL);
    focusCardTargetRect.x = x;
    focusCardTargetRect.y = y;
    focusCardTargetRect.w = w;
    focusCardTargetRect.h = h;
    focusCardValid = true;

    // Sample vibrant dominant accent color from the cover for the dynamic breathing aura (~0.03ms)
    uint8_t ar = 255, ag = 210, ab = 80;
    ui_anim_extractAccentColor((const uint32_t *) focusCardSurface->pixels,
                               focusCardSurface->w, focusCardSurface->h,
                               focusCardSurface->pitch / 4,
                               focusCardSurface->format->Rshift,
                               focusCardSurface->format->Gshift,
                               focusCardSurface->format->Bshift,
                               &ar, &ag, &ab);
    ui_anim_setAuraColor(&animState, ar, ag, ab, SDL_GetTicks());
}

void video_anim_drawRestingFocusCard(int x, int y, int w, int h) {
    video_drawLiftedFocusCardTo(appSurface, x, y, w, h, 1.0f, 0.0f);
}

void video_anim_focusGlide(int fromX, int fromY, int toX, int toY, int w, int h) {
    if (!animState.enabled || !hal_display_isEnabled()) {
        ui_anim_focusCancel(&animState);
        return;
    }
    uint32_t nowMs = SDL_GetTicks();
    ui_anim_touchActivity(&animState, nowMs);
    ui_anim_focusMove(&animState, fromX, fromY, toX, toY, w, h, nowMs);
}

void video_anim_focusLandLift(int x, int y, int w, int h) {
    focusCardTargetRect.x = x;
    focusCardTargetRect.y = y;
    focusCardTargetRect.w = w;
    focusCardTargetRect.h = h;
    if (!animState.enabled || !hal_display_isEnabled()) {
        ui_anim_focusCancel(&animState);
        return;
    }
    uint32_t nowMs = SDL_GetTicks();
    ui_anim_touchActivity(&animState, nowMs);
    ui_anim_focusTriggerLift(&animState, nowMs);
}

void video_anim_focusCancel(void) {
    ui_anim_focusCancel(&animState);
    focusCardValid = false;
}

void video_anim_triggerScreenBounce(int dirX) {
    if (!animState.enabled || !hal_display_isEnabled()) return;
    uint32_t nowMs = SDL_GetTicks();
    ui_anim_touchActivity(&animState, nowMs);
    ui_anim_triggerScreenBounce(&animState, dirX, nowMs);
}

void video_anim_triggerLockWiggle(void) {
    if (!animState.enabled || !hal_display_isEnabled()) return;
    ui_anim_triggerLockWiggle(&animState, SDL_GetTicks());
}

void video_anim_showToast(const char *text, uint32_t holdMs) {
    if (!animState.enabled || !hal_display_isEnabled()) return;
    ui_anim_showToast(&animState, text, holdMs, SDL_GetTicks());
}

void video_anim_setHoldRing(bool active, int cx, int cy, int radius, float progress) {
    bool wasActive = animState.holdRing.active;
    float prevProg = animState.holdRing.progress;
    ui_anim_setHoldRing(&animState, active, cx, cy, radius, progress);
    if (hal_display_isEnabled() && (active || wasActive) &&
        (active != wasActive || fabsf(progress - prevProg) >= 0.015f)) {
        holdRingDirty = true;
    }
}

void video_anim_triggerStarPop(int cx, int cy, bool added) {
    if (!animState.enabled || !hal_display_isEnabled()) return;
    ui_anim_triggerStarPop(&animState, cx, cy, added, SDL_GetTicks());
}

void video_anim_setAmbientGlow(bool enabled) {
    ui_anim_setAmbientGlow(&animState, enabled, SDL_GetTicks());
}

void video_anim_touchActivity(void) {
    ui_anim_touchActivity(&animState, SDL_GetTicks());
}

void video_anim_setAmbientEq(bool enabled, int x, int y, int height) {
    eqPosX = x;
    eqPosY = y;
    eqMaxH = height;
    ui_anim_setAmbientEq(&animState, enabled, SDL_GetTicks());
}

void video_anim_tick(void) {
    if (!hal_display_isEnabled()) {
#ifdef PLATFORM_MIYOOMINI
        fbWasScreenOff = true;
#endif
        textureFullUploadNeeded = true;
        if (ui_anim_isActive(&animState) || ui_anim_isAmbientActive(&animState)) {
            video_anim_cancelAll();
        }
        return;
    }
    uint32_t nowMs = SDL_GetTicks();
    video_syncHudState(nowMs);
    if (animState.ambient.eqEnabled) {
        float liveBars[3] = {0.14f, 0.14f, 0.14f};
        bool hasLive = audio_getLiveEqBars(liveBars);
        ui_anim_setLiveEqBars(&animState, liveBars, hasLive);
    }
    bool highRate = ui_anim_isActive(&animState) || holdRingDirty;
    bool ambientOnly = !highRate && ui_anim_isAmbientActive(&animState);
    if (!highRate && !ambientOnly) {
        return;
    }
    if (highRate && lastAnimPresentMs != 0 && (nowMs - lastAnimPresentMs) < 12u) {
        SDL_Delay(12u - (nowMs - lastAnimPresentMs));
        nowMs = SDL_GetTicks();
    }
    bool ticked = ui_anim_tick(&animState, nowMs);
    if (ticked || holdRingDirty) {
        video_presentFrame();
        if (fadeToBlackActive && !animState.transition.active) {
            void (*cb)(void) = fadeToBlackCallback;
            fadeToBlackActive = false;
            fadeToBlackCallback = NULL;
            video_screenBlack();
            hal_display_setScreen(false);
            if (cb != NULL) cb();
        }
    }
}

void video_displayImage(const char *dir, const char *name) {
    video_anim_setAmbientGlow(false);
    video_anim_setAmbientEq(false, 0, 0, 0);
    video_anim_focusCancel();

    char imagePath[640];
    snprintf(imagePath, sizeof(imagePath), "%s%s", dir, name);

    SDL_Surface *image = video_loadAndCacheImage(imagePath);
    SDL_FillRect(appSurface, NULL, SDL_MapRGB(appSurface->format, 0, 0, 0));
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

static void video_drawVersionOverlay(SDL_Surface *dst) {
    if (dst == NULL || fontBold18 == NULL) return;
    char verPath[512];
    hal_path(verPath, sizeof(verPath), ".tmp_update/telmiVersion/version.txt");
    char *verStr = (char *) file_read(verPath);
    if (verStr != NULL) {
        if (verStr[0] != '\0') {
            SDL_Surface *verSurf = TTF_RenderUTF8_Blended(fontBold18, verStr, colorWhite);
            if (verSurf != NULL) {
                SDL_Rect dstRect = {20, 450 - verSurf->h / 2, 0, 0};
                SDL_BlitSurface(verSurf, NULL, dst, &dstRect);
                SDL_FreeSurface(verSurf);
            }
        }
        free(verStr);
    }
}

void video_displayBootSplash(void) {
    if (!video_hasOutput()) return;
    char imagePath[640];
    snprintf(imagePath, sizeof(imagePath), "%sbootScreen.png", video_systemResDir());
    SDL_Surface *bg = IMG_Load(imagePath);
    SDL_FillRect(screen, NULL, SDL_MapRGB(screen->format, 0, 0, 0));
    if (bg != NULL) {
        SDL_BlitSurface(bg, NULL, screen, NULL);
        SDL_FreeSurface(bg);
    }
    video_drawVersionOverlay(screen);
    if (appSurface != NULL) {
        SDL_BlitSurface(screen, NULL, appSurface, NULL);
    }
    textureFullUploadNeeded = true;
    if (!miyoo_fb_isActive() && renderer != NULL) {
        SDL_RenderClear(renderer);
    }
    video_presentSurface(NULL);
}

static void video_touchOffOrderDone(void) {
#ifdef PLATFORM_MIYOOMINI
    FILE *fp = fopen("/tmp/.offOrder_done", "wb");
    if (fp != NULL) {
        fclose(fp);
    }
#endif
}

static void video_presentFullDirect(void) {
    if (!video_hasOutput()) return;
    video_presentSurface(NULL);
}

void video_displayGoodnight(bool lowBattery) {
    // Dark bedtime auto-sleep / sleep timer: keep LCD 100% dark & silent in a sleeping kid's room!
    if (!hal_display_isEnabled() && !lowBattery) {
        video_touchOffOrderDone();
        return;
    }
    if (!video_hasOutput() || appSurface == NULL) {
        video_touchOffOrderDone();
        return;
    }
    if (lowBattery && !hal_display_isEnabled()) {
#ifdef PLATFORM_MIYOOMINI
        fbWasScreenOff = true;
#endif
        hal_display_setScreen(true);
    }

    // Snapshot whatever is currently visible on LCD as the starting frame
    if (prevFrameSurface != NULL) {
        SDL_BlitSurface(screen, NULL, prevFrameSurface, NULL);
    }

    // Compose the target goodbye / low-battery screen into appSurface
    char imagePath[640];
    snprintf(imagePath, sizeof(imagePath), "%s%s", video_systemResDir(),
             lowBattery ? "lowBat.png" : "Screen_Off.png");
    SDL_Surface *endImg = IMG_Load(imagePath);
    SDL_FillRect(appSurface, NULL, SDL_MapRGB(appSurface->format, 0, 0, 0));
    if (endImg != NULL) {
        SDL_Rect dstRect = {(appSurface->w - endImg->w) / 2, (appSurface->h - endImg->h) / 2, 0, 0};
        SDL_BlitSurface(endImg, NULL, appSurface, &dstRect);
        SDL_FreeSurface(endImg);
    }
    if (!lowBattery) {
        video_drawVersionOverlay(appSurface);
    }

    if (animState.enabled && prevFrameSurface != NULL) {
        // 1. Silky 300ms cross-fade from current screen into Screen_Off.png (or 200ms into lowBat.png)
        uint32_t crossMs = lowBattery ? 200u : 300u;
        uint32_t t0 = SDL_GetTicks();
        while (true) {
            uint32_t fStart = SDL_GetTicks();
            uint32_t elapsed = fStart - t0;
            float p = (elapsed >= crossMs) ? 1.0f : ui_anim_easeOutCubic((float) elapsed / (float) crossMs);
            SDL_BlitSurface(prevFrameSurface, NULL, screen, NULL);
            SDL_SetSurfaceBlendMode(appSurface, SDL_BLENDMODE_BLEND);
            SDL_SetSurfaceAlphaMod(appSurface, video_clampAlpha(255.0f * p));
            SDL_BlitSurface(appSurface, NULL, screen, NULL);
            SDL_SetSurfaceAlphaMod(appSurface, 255);
            SDL_SetSurfaceBlendMode(appSurface, SDL_BLENDMODE_NONE);
            video_presentFullDirect();
            if (elapsed >= crossMs) break;
            uint32_t fSpent = SDL_GetTicks() - fStart;
            if (fSpent < 14u) SDL_Delay(14u - fSpent);
        }

        // 2. Cozy brief hold (lets kid see goodbye screen while audio finishes 250ms smooth fade-out)
        SDL_Delay(lowBattery ? 800u : 280u);

        // 3. Gentle 240ms fade to black before power-off
        uint32_t fadeMs = 240u;
        t0 = SDL_GetTicks();
        while (true) {
            uint32_t fStart = SDL_GetTicks();
            uint32_t elapsed = fStart - t0;
            float p = (elapsed >= fadeMs) ? 1.0f : ui_anim_easeOutCubic((float) elapsed / (float) fadeMs);
            SDL_BlitSurface(appSurface, NULL, screen, NULL);
            video_blendDimRect(screen, 0, 0, screen->w, screen->h, video_clampAlpha(255.0f * p));
            video_presentFullDirect();
            if (elapsed >= fadeMs) break;
            uint32_t fSpent = SDL_GetTicks() - fStart;
            if (fSpent < 14u) SDL_Delay(14u - fSpent);
        }
    } else {
        SDL_BlitSurface(appSurface, NULL, screen, NULL);
        video_presentFullDirect();
        SDL_Delay(lowBattery ? 900u : 350u);
    }

    SDL_FillRect(screen, NULL, SDL_MapRGB(screen->format, 0, 0, 0));
    video_presentFullDirect();
    textureFullUploadNeeded = true;
    video_touchOffOrderDone();
}

SDL_Surface *video_createAppSnapshot(void) {
    if (appSurface == NULL) {
        return NULL;
    }
#ifdef PLATFORM_MIYOOMINI
    SDL_Surface *snap = SDL_CreateRGBSurfaceWithFormat(0, appSurface->w, appSurface->h, 32,
                                                       appSurface->format->format);
    if (snap != NULL) {
        SDL_SetSurfaceBlendMode(snap, SDL_BLENDMODE_NONE);
    }
    return snap;
#else
    return SDL_CreateRGBSurface(0, appSurface->w, appSurface->h, 32, 0, 0, 0, 0);
#endif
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

void video_initCore(void) {
    bool useDirectFb = false;
#ifdef PLATFORM_MIYOOMINI
    // Direct /dev/fb0 NEON double-buffered presenter bypasses SDL_INIT_VIDEO completely,
    // eliminating libSDL2.so's usleep(1) video_handler thread and redundant input poller (0 Hz idle video wakeups!).
    useDirectFb = miyoo_fb_init();
#endif

    if (useDirectFb) {
        SDL_Init(0);
        IMG_Init(IMG_INIT_PNG);
        TTF_Init();
        window = NULL;
        renderer = NULL;
        texture = NULL;
    } else {
        SDL_Init(SDL_INIT_VIDEO);
#ifdef PLATFORM_MIYOOMINI
        SDL_GL_SetAttribute(SDL_GL_CONTEXT_PROFILE_MASK, SDL_GL_CONTEXT_PROFILE_ES);
        SDL_GL_SetAttribute(SDL_GL_CONTEXT_MAJOR_VERSION, 2);
        SDL_GL_SetAttribute(SDL_GL_CONTEXT_MINOR_VERSION, 0);
#endif
        IMG_Init(IMG_INIT_PNG);
        TTF_Init();

        window = SDL_CreateWindow("TelmiOS Unleashed", SDL_WINDOWPOS_CENTERED, SDL_WINDOWPOS_CENTERED,
                                  hal_display_width(), hal_display_height(), SDL_WINDOW_SHOWN);
        renderer = SDL_CreateRenderer(window, -1, SDL_RENDERER_ACCELERATED | SDL_RENDERER_PRESENTVSYNC);
        if (renderer == NULL) {
            renderer = SDL_CreateRenderer(window, -1, SDL_RENDERER_SOFTWARE);
        }
    }

#ifdef PLATFORM_MIYOOMINI
    // Explicit ARGB8888 (little-endian 0xAARRGGBB = [B,G,R,A]) matching /dev/fb0 & E_MI_GFX_FMT_ARGB8888.
    // All offscreen canvases share ARGB8888 + SDL_BLENDMODE_NONE for fast memcpy blits.
    screen = SDL_CreateRGBSurfaceWithFormat(0, 640, 480, 32, SDL_PIXELFORMAT_ARGB8888);
    appSurface = SDL_CreateRGBSurfaceWithFormat(0, 640, 480, 32, SDL_PIXELFORMAT_ARGB8888);
    prevFrameSurface = SDL_CreateRGBSurfaceWithFormat(0, 640, 480, 32, SDL_PIXELFORMAT_ARGB8888);
    focusBackdropSurface = SDL_CreateRGBSurfaceWithFormat(0, 640, 480, 32, SDL_PIXELFORMAT_ARGB8888);
    dimOverlaySurface = SDL_CreateRGBSurfaceWithFormat(0, 640, 480, 32, SDL_PIXELFORMAT_RGB888);
    if (screen != NULL) SDL_SetSurfaceBlendMode(screen, SDL_BLENDMODE_NONE);
    if (appSurface != NULL) SDL_SetSurfaceBlendMode(appSurface, SDL_BLENDMODE_NONE);
    if (prevFrameSurface != NULL) SDL_SetSurfaceBlendMode(prevFrameSurface, SDL_BLENDMODE_NONE);
    if (focusBackdropSurface != NULL) SDL_SetSurfaceBlendMode(focusBackdropSurface, SDL_BLENDMODE_NONE);
    fbWasScreenOff = false;
#else
    screen = SDL_CreateRGBSurface(0, 640, 480, 32, 0, 0, 0, 0);
    appSurface = SDL_CreateRGBSurface(0, screen->w, screen->h, 32, 0, 0, 0, 0);
    prevFrameSurface = SDL_CreateRGBSurface(0, screen->w, screen->h, 32, 0, 0, 0, 0);
    focusBackdropSurface = SDL_CreateRGBSurface(0, screen->w, screen->h, 32, 0, 0, 0, 0);
    dimOverlaySurface = SDL_CreateRGBSurface(0, screen->w, screen->h, 32, 0, 0, 0, 0);
#endif
    if (screen != NULL) {
        SDL_FillRect(screen, NULL, SDL_MapRGB(screen->format, 0, 0, 0));
    }
    if (appSurface != NULL) {
        SDL_FillRect(appSurface, NULL, SDL_MapRGB(appSurface->format, 0, 0, 0));
    }
    if (prevFrameSurface != NULL) {
        SDL_FillRect(prevFrameSurface, NULL, SDL_MapRGB(prevFrameSurface->format, 0, 0, 0));
    }
    if (focusBackdropSurface != NULL) {
        SDL_FillRect(focusBackdropSurface, NULL, SDL_MapRGB(focusBackdropSurface->format, 0, 0, 0));
    }
    if (dimOverlaySurface != NULL) {
        SDL_FillRect(dimOverlaySurface, NULL, SDL_MapRGB(dimOverlaySurface->format, 0, 0, 0));
        SDL_SetSurfaceBlendMode(dimOverlaySurface, SDL_BLENDMODE_BLEND);
    }
    ui_anim_init(&animState, true);
    textureFullUploadNeeded = true;
    prevOverlayDirty.x = prevOverlayDirty.y = prevOverlayDirty.w = prevOverlayDirty.h = 0;
    lastDrawnBatteryPct = -999;

    if (!useDirectFb && renderer != NULL && screen != NULL) {
#ifdef PLATFORM_MIYOOMINI
        texture = SDL_CreateTexture(renderer, SDL_PIXELFORMAT_RGB565, SDL_TEXTUREACCESS_STREAMING, screen->w, screen->h);
#else
        texture = SDL_CreateTexture(renderer, screen->format->format, SDL_TEXTUREACCESS_STREAMING, screen->w, screen->h);
#endif
    }

    // Open ONLY fontBold18 before presenting Frame 0 bootScreen.png (~150ms faster first frame!)
    char boldFont[640];
    snprintf(boldFont, sizeof(boldFont), "%sExo2-Bold.ttf", video_systemResDir());
    fontBold18 = TTF_OpenFont(boldFont, 18);
    videoRemainingInitialized = false;
}

void video_initRemaining(void) {
    if (videoRemainingInitialized) return;
    videoRemainingInitialized = true;

    char boldFont[640], regFont[640];
    snprintf(boldFont, sizeof(boldFont), "%sExo2-Bold.ttf", video_systemResDir());
    snprintf(regFont, sizeof(regFont), "%sExo2-Regular.ttf", video_systemResDir());

    fontBold24 = TTF_OpenFont(boldFont, 24);
    fontBold20 = TTF_OpenFont(boldFont, 20);
    if (fontBold18 == NULL) {
        fontBold18 = TTF_OpenFont(boldFont, 18);
    }
    fontRegular20 = TTF_OpenFont(regFont, 20);
    fontRegular18 = TTF_OpenFont(regFont, 18);
    fontRegular16 = TTF_OpenFont(regFont, 16);

    mp3_reader_init();
}

void video_audio_init(void) {
    video_initCore();
    video_initRemaining();
}

void video_audio_quit(void) {
    for (int i = 0; i < SURFACE_CACHE_SIZE; ++i) {
        if (surfaceCache[i].surface != NULL) {
            SDL_FreeSurface(surfaceCache[i].surface);
            surfaceCache[i].surface = NULL;
        }
    }
    if (toastTextCache) {
        SDL_FreeSurface(toastTextCache);
        toastTextCache = NULL;
    }
    if (fontBold24) { TTF_CloseFont(fontBold24); fontBold24 = NULL; }
    if (fontBold20) { TTF_CloseFont(fontBold20); fontBold20 = NULL; }
    if (fontBold18) { TTF_CloseFont(fontBold18); fontBold18 = NULL; }
    if (fontRegular20) { TTF_CloseFont(fontRegular20); fontRegular20 = NULL; }
    if (fontRegular18) { TTF_CloseFont(fontRegular18); fontRegular18 = NULL; }
    if (fontRegular16) { TTF_CloseFont(fontRegular16); fontRegular16 = NULL; }
    TTF_Quit();

    if (videoRemainingInitialized) {
        mp3_reader_quit();
        videoRemainingInitialized = false;
    }

    if (dimOverlaySurface) { SDL_FreeSurface(dimOverlaySurface); dimOverlaySurface = NULL; }
    if (focusCardSurface) { SDL_FreeSurface(focusCardSurface); focusCardSurface = NULL; }
    if (focusBackdropSurface) { SDL_FreeSurface(focusBackdropSurface); focusBackdropSurface = NULL; }
    if (prevFrameSurface) { SDL_FreeSurface(prevFrameSurface); prevFrameSurface = NULL; }
    if (appSurface) { SDL_FreeSurface(appSurface); appSurface = NULL; }
    if (screen) { SDL_FreeSurface(screen); screen = NULL; }
    if (texture) { SDL_DestroyTexture(texture); texture = NULL; }
    if (renderer) { SDL_DestroyRenderer(renderer); renderer = NULL; }
    if (window) { SDL_DestroyWindow(window); window = NULL; }
#ifdef PLATFORM_MIYOOMINI
    miyoo_fb_quit();
#endif
    IMG_Quit();
    SDL_Quit();
}
