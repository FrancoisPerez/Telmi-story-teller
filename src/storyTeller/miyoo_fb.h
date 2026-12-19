#ifndef STORYTELLER_MIYOO_FB_H__
#define STORYTELLER_MIYOO_FB_H__

#include <stdbool.h>
#include <stdint.h>

// Pure testable 32bpp ARGB8888/XRGB8888 180-degree rotation & scaling blitters
// (compiled on both PLATFORM_MIYOOMINI and host/PLATFORM_LINUX for unit testing).
void miyoo_fb_blitRotate180_32(const uint32_t *src, int srcPitchPixels,
                               uint32_t *dst, int dstPitchPixels,
                               int width, int height);

void miyoo_fb_buildScaleRotate180Luts(int srcW, int srcH, int dstW, int dstH,
                                      int *xLut, int *yLut);

void miyoo_fb_blitScaleRotate180_32(const uint32_t *src, int srcW, int srcH, int srcPitchPixels,
                                    uint32_t *dst, int dstW, int dstH, int dstPitchPixels,
                                    const int *xLut, const int *yLut);

// Direct /dev/fb0 double-buffered zero-thread video presenter (PLATFORM_MIYOOMINI).
// Returns false on non-Miyoo platforms or if /dev/fb0 validation fails so callers
// can gracefully fall back to stock SDL video.
bool miyoo_fb_init(void);
void miyoo_fb_quit(void);
bool miyoo_fb_isActive(void);
bool miyoo_fb_isDoubleBuffered(void);
int miyoo_fb_width(void);
int miyoo_fb_height(void);

// Re-synchronizes back_yoffset against current FBIOGET_VSCREENINFO vinfo.yoffset
// (call after display_setScreen(true) / display_restore() transitions).
void miyoo_fb_syncBuffer(void);

// Presents a 32bpp ARGB8888/XRGB8888 software surface to /dev/fb0 with 180-degree
// hardware panel rotation (1:1 NEON fast path or precomputed LUT scaled path).
bool miyoo_fb_present(const void *pixels, int srcW, int srcH, int srcPitchBytes);

#endif // STORYTELLER_MIYOO_FB_H__
