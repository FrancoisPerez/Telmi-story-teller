#include "miyoo_fb.h"

#include <stddef.h>
#include <stdlib.h>
#include <string.h>

#if (defined(__ARM_NEON) || defined(__ARM_NEON__)) && !defined(MIYOO_FB_SCALAR_ONLY)
#define MIYOO_FB_USE_NEON 1
#include <arm_neon.h>
#else
#define MIYOO_FB_USE_NEON 0
#endif

#ifdef PLATFORM_MIYOOMINI
#include "hal_hw.h"

#include <errno.h>
#include <fcntl.h>
#include <linux/fb.h>
#include <stdio.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <unistd.h>
#endif

#if MIYOO_FB_USE_NEON
static inline uint32x4_t miyoo_fb_rev4_u32(uint32x4_t v) {
    uint32x4_t r = vrev64q_u32(v);
    return vextq_u32(r, r, 2);
}
#endif

void miyoo_fb_blitRotate180_32(const uint32_t *src, int srcPitchPixels,
                               uint32_t *dst, int dstPitchPixels,
                               int width, int height) {
    if (src == NULL || dst == NULL || width <= 0 || height <= 0 ||
        srcPitchPixels < width || dstPitchPixels < width) {
        return;
    }

    // Iterate destination in strictly ascending address order (dy = 0..H-1, dx = 0..W-1)
    // so Write-Combining buffers on /dev/fb0 coalesce full 64-byte bursts at peak bandwidth.
    for (int dy = 0; dy < height; ++dy) {
        const uint32_t *sRow = src + (size_t) (height - 1 - dy) * (size_t) srcPitchPixels;
        uint32_t *dRow = dst + (size_t) dy * (size_t) dstPitchPixels;
        int dx = 0;

#if MIYOO_FB_USE_NEON
        for (; dx + 16 <= width; dx += 16) {
            const uint32_t *sBase = sRow + (width - dx);
            uint32x4_t v0 = miyoo_fb_rev4_u32(vld1q_u32(sBase - 4));
            uint32x4_t v1 = miyoo_fb_rev4_u32(vld1q_u32(sBase - 8));
            uint32x4_t v2 = miyoo_fb_rev4_u32(vld1q_u32(sBase - 12));
            uint32x4_t v3 = miyoo_fb_rev4_u32(vld1q_u32(sBase - 16));
            vst1q_u32(dRow + dx, v0);
            vst1q_u32(dRow + dx + 4, v1);
            vst1q_u32(dRow + dx + 8, v2);
            vst1q_u32(dRow + dx + 12, v3);
        }
        for (; dx + 4 <= width; dx += 4) {
            uint32x4_t v = miyoo_fb_rev4_u32(vld1q_u32(sRow + (width - 4 - dx)));
            vst1q_u32(dRow + dx, v);
        }
#endif
        for (; dx < width; ++dx) {
            dRow[dx] = sRow[width - 1 - dx];
        }
    }
}

static inline int miyoo_fb_mapCoordRotate180(int dstIdx, int srcLen, int dstLen) {
    // Pixel-center integer nearest mapping with 180-degree reversal:
    // symmetric across the screen, exact 1:1 when srcLen == dstLen, zero float math.
    int64_t num = ((int64_t) dstIdx * 2 + 1) * (int64_t) srcLen;
    int64_t den = (int64_t) dstLen * 2;
    int u = (int) (num / den);
    if (u < 0) u = 0;
    if (u >= srcLen) u = srcLen - 1;
    return (srcLen - 1) - u;
}

void miyoo_fb_buildScaleRotate180Luts(int srcW, int srcH, int dstW, int dstH,
                                      int *xLut, int *yLut) {
    if (srcW <= 0 || srcH <= 0 || dstW <= 0 || dstH <= 0) {
        return;
    }
    if (xLut != NULL) {
        for (int dx = 0; dx < dstW; ++dx) {
            xLut[dx] = miyoo_fb_mapCoordRotate180(dx, srcW, dstW);
        }
    }
    if (yLut != NULL) {
        for (int dy = 0; dy < dstH; ++dy) {
            yLut[dy] = miyoo_fb_mapCoordRotate180(dy, srcH, dstH);
        }
    }
}

void miyoo_fb_blitScaleRotate180_32(const uint32_t *src, int srcW, int srcH, int srcPitchPixels,
                                    uint32_t *dst, int dstW, int dstH, int dstPitchPixels,
                                    const int *xLut, const int *yLut) {
    if (src == NULL || dst == NULL ||
        srcW <= 0 || srcH <= 0 || dstW <= 0 || dstH <= 0 ||
        srcPitchPixels < srcW || dstPitchPixels < dstW) {
        return;
    }

    if (xLut == NULL && yLut == NULL && srcW == dstW && srcH == dstH) {
        miyoo_fb_blitRotate180_32(src, srcPitchPixels, dst, dstPitchPixels, srcW, srcH);
        return;
    }

    int stackXLut[1024];
    int *ownedXLut = NULL;
    const int *useXLut = xLut;
    if (useXLut == NULL) {
        if (dstW <= (int) (sizeof(stackXLut) / sizeof(stackXLut[0]))) {
            miyoo_fb_buildScaleRotate180Luts(srcW, srcH, dstW, dstH, stackXLut, NULL);
            useXLut = stackXLut;
        } else {
            ownedXLut = (int *) malloc((size_t) dstW * sizeof(int));
            if (ownedXLut != NULL) {
                miyoo_fb_buildScaleRotate180Luts(srcW, srcH, dstW, dstH, ownedXLut, NULL);
                useXLut = ownedXLut;
            }
        }
    }

    for (int dy = 0; dy < dstH; ++dy) {
        int sy = (yLut != NULL) ? yLut[dy] : miyoo_fb_mapCoordRotate180(dy, srcH, dstH);
        if (sy < 0) sy = 0;
        if (sy >= srcH) sy = srcH - 1;
        const uint32_t *sRow = src + (size_t) sy * (size_t) srcPitchPixels;
        uint32_t *dRow = dst + (size_t) dy * (size_t) dstPitchPixels;

        if (useXLut != NULL) {
            int dx = 0;
            for (; dx + 4 <= dstW; dx += 4) {
                int sx0 = useXLut[dx + 0];
                int sx1 = useXLut[dx + 1];
                int sx2 = useXLut[dx + 2];
                int sx3 = useXLut[dx + 3];
                dRow[dx + 0] = sRow[sx0];
                dRow[dx + 1] = sRow[sx1];
                dRow[dx + 2] = sRow[sx2];
                dRow[dx + 3] = sRow[sx3];
            }
            for (; dx < dstW; ++dx) {
                dRow[dx] = sRow[useXLut[dx]];
            }
        } else {
            for (int dx = 0; dx < dstW; ++dx) {
                int sx = miyoo_fb_mapCoordRotate180(dx, srcW, dstW);
                dRow[dx] = sRow[sx];
            }
        }
    }

    if (ownedXLut != NULL) {
        free(ownedXLut);
    }
}

#ifdef PLATFORM_MIYOOMINI

static int fb_fd = -1;
static uint8_t *fb_base = NULL;
static size_t fb_smem_len = 0;
static uint32_t fb_line_length = 0;
static uint32_t fb_xres = 0;
static uint32_t fb_yres = 0;
static uint32_t fb_back_yoffset = 0;
static bool fb_double_buffered = false;
static bool fb_active = false;
static struct fb_var_screeninfo fb_vinfo;

static int *fb_xLut = NULL;
static int *fb_yLut = NULL;
static int fb_lutSrcW = 0;
static int fb_lutSrcH = 0;

static void miyoo_fb_freeLuts(void) {
    if (fb_xLut != NULL) {
        free(fb_xLut);
        fb_xLut = NULL;
    }
    if (fb_yLut != NULL) {
        free(fb_yLut);
        fb_yLut = NULL;
    }
    fb_lutSrcW = 0;
    fb_lutSrcH = 0;
}

static bool miyoo_fb_ensureLuts(int srcW, int srcH) {
    if (srcW == (int) fb_xres && srcH == (int) fb_yres) {
        return true;
    }
    if (fb_xLut != NULL && fb_yLut != NULL && fb_lutSrcW == srcW && fb_lutSrcH == srcH) {
        return true;
    }
    if (fb_xLut == NULL) {
        fb_xLut = (int *) malloc((size_t) fb_xres * sizeof(int));
    }
    if (fb_yLut == NULL) {
        fb_yLut = (int *) malloc((size_t) fb_yres * sizeof(int));
    }
    if (fb_xLut == NULL || fb_yLut == NULL) {
        miyoo_fb_freeLuts();
        return false;
    }
    miyoo_fb_buildScaleRotate180Luts(srcW, srcH, (int) fb_xres, (int) fb_yres, fb_xLut, fb_yLut);
    fb_lutSrcW = srcW;
    fb_lutSrcH = srcH;
    return true;
}

static void miyoo_fb_panDisplay(uint32_t yoffset) {
    fb_vinfo.xoffset = 0;
    fb_vinfo.yoffset = yoffset;
    int rc;
    do {
        rc = ioctl(fb_fd, FBIOPAN_DISPLAY, &fb_vinfo);
    } while (rc < 0 && errno == EINTR);
}

bool miyoo_fb_init(void) {
    if (fb_active) {
        return true;
    }

    int fd = open("/dev/fb0", O_RDWR | O_CLOEXEC);
    if (fd < 0) {
        hal_writeLog("miyoo_fb", "open /dev/fb0 failed; falling back to SDL video");
        return false;
    }

    struct fb_fix_screeninfo finfo;
    struct fb_var_screeninfo vinfo;
    memset(&finfo, 0, sizeof(finfo));
    memset(&vinfo, 0, sizeof(vinfo));

    if (ioctl(fd, FBIOGET_FSCREENINFO, &finfo) != 0 ||
        ioctl(fd, FBIOGET_VSCREENINFO, &vinfo) != 0) {
        hal_writeLog("miyoo_fb", "fbdev ioctl query failed; falling back to SDL video");
        close(fd);
        return false;
    }

    if (vinfo.bits_per_pixel != 32u ||
        vinfo.xres < 640u || vinfo.yres < 480u ||
        finfo.line_length < vinfo.xres * 4u ||
        (finfo.line_length & 3u) != 0u ||
        (size_t) finfo.smem_len < (size_t) vinfo.yres * (size_t) finfo.line_length) {
        char msg[160];
        snprintf(msg, sizeof(msg),
                 "unsupported fb0 mode %ux%u bpp=%u stride=%u smem=%u; falling back to SDL video",
                 vinfo.xres, vinfo.yres, vinfo.bits_per_pixel, finfo.line_length, finfo.smem_len);
        hal_writeLog("miyoo_fb", msg);
        close(fd);
        return false;
    }

    bool dblBuf = false;
    if ((size_t) finfo.smem_len >= (size_t) vinfo.yres * 2u * (size_t) finfo.line_length) {
        struct fb_var_screeninfo tryVinfo = vinfo;
        tryVinfo.yres_virtual = vinfo.yres * 2u;
        tryVinfo.xoffset = 0;
        tryVinfo.yoffset = 0;
        if (ioctl(fd, FBIOPUT_VSCREENINFO, &tryVinfo) == 0 &&
            ioctl(fd, FBIOGET_VSCREENINFO, &vinfo) == 0 &&
            vinfo.yres_virtual >= vinfo.yres * 2u) {
            dblBuf = true;
        } else {
            // Restore queried vinfo on single-buffer fallback
            ioctl(fd, FBIOGET_VSCREENINFO, &vinfo);
        }
    }

    void *mapped = mmap(NULL, finfo.smem_len, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
    if (mapped == MAP_FAILED) {
        hal_writeLog("miyoo_fb", "mmap /dev/fb0 failed; falling back to SDL video");
        close(fd);
        return false;
    }

    fb_fd = fd;
    fb_base = (uint8_t *) mapped;
    fb_smem_len = (size_t) finfo.smem_len;
    fb_line_length = finfo.line_length;
    fb_xres = vinfo.xres;
    fb_yres = vinfo.yres;
    fb_vinfo = vinfo;
    fb_double_buffered = dblBuf;
    // Start rendering into the non-visible page so Frame 0 never tears on the live scanout buffer.
    fb_back_yoffset = dblBuf ? ((vinfo.yoffset == 0u) ? vinfo.yres : 0u) : 0u;

    if (fb_xres != 640u || fb_yres != 480u) {
        if (!miyoo_fb_ensureLuts(640, 480)) {
            hal_writeLog("miyoo_fb", "LUT alloc failed; falling back to SDL video");
            munmap(fb_base, fb_smem_len);
            close(fb_fd);
            fb_fd = -1;
            fb_base = NULL;
            fb_smem_len = 0;
            return false;
        }
    }

    fb_active = true;
    char msg[128];
    snprintf(msg, sizeof(msg), "active %ux%u@32bpp stride=%u dbl=%d",
             fb_xres, fb_yres, fb_line_length, fb_double_buffered ? 1 : 0);
    hal_writeLog("miyoo_fb", msg);
    return true;
}

void miyoo_fb_quit(void) {
    if (!fb_active) {
        return;
    }

    if (fb_fd >= 0) {
        struct fb_var_screeninfo curVinfo;
        memset(&curVinfo, 0, sizeof(curVinfo));
        if (ioctl(fb_fd, FBIOGET_VSCREENINFO, &curVinfo) != 0) {
            curVinfo = fb_vinfo;
        }
        // Preserve whatever is currently visible on-screen before panning back to yoffset = 0,
        // avoiding any stale back-buffer flash during shutdown/exit.
        if (fb_double_buffered && curVinfo.yoffset != 0u && fb_base != NULL) {
            size_t pageBytes = (size_t) fb_yres * (size_t) fb_line_length;
            size_t visOffset = (size_t) curVinfo.yoffset * (size_t) fb_line_length;
            if (visOffset + pageBytes <= fb_smem_len) {
                memcpy(fb_base, fb_base + visOffset, pageBytes);
            }
        }
        curVinfo.xoffset = 0;
        curVinfo.yoffset = 0;
        ioctl(fb_fd, FBIOPUT_VSCREENINFO, &curVinfo);
    }

    miyoo_fb_freeLuts();
    if (fb_base != NULL) {
        munmap(fb_base, fb_smem_len);
        fb_base = NULL;
    }
    if (fb_fd >= 0) {
        close(fb_fd);
        fb_fd = -1;
    }
    fb_smem_len = 0;
    fb_line_length = 0;
    fb_xres = 0;
    fb_yres = 0;
    fb_back_yoffset = 0;
    fb_double_buffered = false;
    fb_active = false;
}

bool miyoo_fb_isActive(void) {
    return fb_active;
}

bool miyoo_fb_isDoubleBuffered(void) {
    return fb_active && fb_double_buffered;
}

int miyoo_fb_width(void) {
    return (int) fb_xres;
}

int miyoo_fb_height(void) {
    return (int) fb_yres;
}

void miyoo_fb_syncBuffer(void) {
    if (!fb_active || fb_fd < 0) {
        return;
    }
    struct fb_var_screeninfo curVinfo;
    memset(&curVinfo, 0, sizeof(curVinfo));
    if (ioctl(fb_fd, FBIOGET_VSCREENINFO, &curVinfo) == 0) {
        fb_vinfo = curVinfo;
        if (fb_double_buffered) {
            if (fb_vinfo.yres_virtual < fb_yres * 2u &&
                fb_smem_len >= (size_t) fb_yres * 2u * (size_t) fb_line_length) {
                fb_vinfo.yres_virtual = fb_yres * 2u;
                ioctl(fb_fd, FBIOPUT_VSCREENINFO, &fb_vinfo);
            }
            fb_back_yoffset = (fb_vinfo.yoffset == 0u) ? fb_yres : 0u;
        } else {
            fb_back_yoffset = 0u;
        }
    }
}

bool miyoo_fb_present(const void *pixels, int srcW, int srcH, int srcPitchBytes) {
    if (!fb_active || fb_base == NULL || pixels == NULL ||
        srcW <= 0 || srcH <= 0 || srcPitchBytes < srcW * 4 || (srcPitchBytes & 3) != 0) {
        return false;
    }

    uint32_t targetYoff = fb_double_buffered ? fb_back_yoffset : 0u;
    size_t dstOffsetBytes = (size_t) targetYoff * (size_t) fb_line_length;
    size_t pageBytes = (size_t) fb_yres * (size_t) fb_line_length;
    if (dstOffsetBytes + pageBytes > fb_smem_len) {
        targetYoff = 0u;
        dstOffsetBytes = 0u;
    }

    const uint32_t *srcPixels = (const uint32_t *) pixels;
    uint32_t *dstPixels = (uint32_t *) (fb_base + dstOffsetBytes);
    int srcPitchPixels = srcPitchBytes / 4;
    int dstPitchPixels = (int) (fb_line_length / 4u);

    if (srcW == (int) fb_xres && srcH == (int) fb_yres) {
        miyoo_fb_blitRotate180_32(srcPixels, srcPitchPixels,
                                  dstPixels, dstPitchPixels,
                                  srcW, srcH);
    } else {
        bool hasLuts = miyoo_fb_ensureLuts(srcW, srcH);
        miyoo_fb_blitScaleRotate180_32(srcPixels, srcW, srcH, srcPitchPixels,
                                       dstPixels, (int) fb_xres, (int) fb_yres, dstPitchPixels,
                                       hasLuts ? fb_xLut : NULL,
                                       hasLuts ? fb_yLut : NULL);
    }

    miyoo_fb_panDisplay(targetYoff);
    if (fb_double_buffered) {
        fb_back_yoffset = (targetYoff == 0u) ? fb_yres : 0u;
    }
    return true;
}

#else

bool miyoo_fb_init(void) { return false; }
void miyoo_fb_quit(void) {}
bool miyoo_fb_isActive(void) { return false; }
bool miyoo_fb_isDoubleBuffered(void) { return false; }
int miyoo_fb_width(void) { return 0; }
int miyoo_fb_height(void) { return 0; }
void miyoo_fb_syncBuffer(void) {}
bool miyoo_fb_present(const void *pixels, int srcW, int srcH, int srcPitchBytes) {
    (void) pixels;
    (void) srcW;
    (void) srcH;
    (void) srcPitchBytes;
    return false;
}

#endif
