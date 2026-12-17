#ifndef STORYTELLER_THUMB_CACHE_H__
#define STORYTELLER_THUMB_CACHE_H__

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define THUMB_FMT_RGB565 1u
#define THUMB_FMT_ARGB8888 2u

typedef struct {
    int width;
    int height;
    uint32_t pixfmt; // THUMB_FMT_RGB565 or THUMB_FMT_ARGB8888
    uint8_t *pixels; // malloc'd pixel buffer (caller frees via thumb_image_free)
    size_t byteSize;
} ThumbImage;

void thumb_image_free(ThumbImage *img);

// Pure-integer area-averaging box downscaler on ARGB8888 buffers (srcPitchPixels = pitch / 4).
bool thumb_downscaleArgb(
    const uint32_t *srcPixels, int srcW, int srcH, int srcPitchPixels,
    int dstW, int dstH,
    uint32_t *dstPixels
);

// Pack ARGB8888 into RGB565 (NEON SIMD accelerated on ARMv7, scalar fallback elsewhere).
bool thumb_isOpaqueArgb(const uint32_t *pixels, int width, int height);
void thumb_argbToRgb565(const uint32_t *src, uint16_t *dst, int count);

// Persistent disk cache in `cacheDir` (e.g. "<root>/.cache/thumbs").
// Invalidated automatically whenever source image file size or mtime changes.
bool thumb_cache_hasValid(const char *cacheDir, const char *srcPath, int reqWidth);
bool thumb_cache_load(const char *cacheDir, const char *srcPath, int reqWidth, ThumbImage *outImg);
bool thumb_cache_saveArgb(const char *cacheDir, const char *srcPath, int reqWidth, const uint32_t *argbPixels, int width, int height);

// Self-cleaning cache: removes orphaned/corrupt .raw files whose source image no longer exists on SD.
// Returns the number of pruned cache files.
int thumb_cache_pruneOrphans(const char *cacheDir);

#endif // STORYTELLER_THUMB_CACHE_H__
