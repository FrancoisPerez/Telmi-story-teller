#include "thumb_cache.h"
#include "crypt_helpers.h"

#include <dirent.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#if defined(__ARM_NEON) || defined(__ARM_NEON__)
#include <arm_neon.h>
#endif

#include "utils/file.h"

#define THUMB_CACHE_MAGIC 0x424D4854u // "THMB"
#define THUMB_CACHE_VERSION 2u        // v2 appends source path for orphan auto-pruning
#define THUMB_CACHE_MAX_DIM 1024
#define THUMB_CACHE_MAX_PATH_LEN 640u

typedef struct {
    uint32_t magic;
    uint32_t version;
    uint64_t srcSize;
    int64_t srcMtime;
    uint32_t width;
    uint32_t height;
    uint32_t pixfmt;
    uint32_t srcPathLen; // v2: length of trailing source path bytes (excluding NUL)
} ThumbDiskHeader;

void thumb_image_free(ThumbImage *img) {
    if (img == NULL) {
        return;
    }
    free(img->pixels);
    img->pixels = NULL;
    img->width = 0;
    img->height = 0;
    img->pixfmt = 0;
    img->byteSize = 0;
}

bool thumb_downscaleArgb(
    const uint32_t *srcPixels, int srcW, int srcH, int srcPitchPixels,
    int dstW, int dstH,
    uint32_t *dstPixels
) {
    if (srcPixels == NULL || dstPixels == NULL || srcW <= 0 || srcH <= 0 || dstW <= 0 || dstH <= 0 || srcPitchPixels < srcW) {
        return false;
    }
    for (int dy = 0; dy < dstH; ++dy) {
        int sy0 = (dy * srcH) / dstH;
        int sy1 = ((dy + 1) * srcH) / dstH;
        if (sy1 <= sy0) sy1 = sy0 + 1;
        if (sy1 > srcH) sy1 = srcH;
        uint32_t *dstRow = dstPixels + (size_t) dy * (size_t) dstW;

        for (int dx = 0; dx < dstW; ++dx) {
            int sx0 = (dx * srcW) / dstW;
            int sx1 = ((dx + 1) * srcW) / dstW;
            if (sx1 <= sx0) sx1 = sx0 + 1;
            if (sx1 > srcW) sx1 = srcW;

            uint32_t sumA = 0, sumR = 0, sumG = 0, sumB = 0;
            uint32_t count = (uint32_t) ((sy1 - sy0) * (sx1 - sx0));
            for (int sy = sy0; sy < sy1; ++sy) {
                const uint32_t *srcRow = srcPixels + (size_t) sy * (size_t) srcPitchPixels;
                for (int sx = sx0; sx < sx1; ++sx) {
                    uint32_t p = srcRow[sx];
                    sumA += (p >> 24) & 0xFFu;
                    sumR += (p >> 16) & 0xFFu;
                    sumG += (p >> 8) & 0xFFu;
                    sumB += p & 0xFFu;
                }
            }
            dstRow[dx] = ((sumA / count) << 24) |
                         ((sumR / count) << 16) |
                         ((sumG / count) << 8) |
                         (sumB / count);
        }
    }
    return true;
}

bool thumb_isOpaqueArgb(const uint32_t *pixels, int width, int height) {
    if (pixels == NULL || width <= 0 || height <= 0) {
        return true;
    }
    size_t count = (size_t) width * (size_t) height;
    for (size_t i = 0; i < count; ++i) {
        if ((pixels[i] >> 24) != 0xFFu) {
            return false;
        }
    }
    return true;
}

void thumb_argbToRgb565(const uint32_t *src, uint16_t *dst, int count) {
    int i = 0;
#if defined(__ARM_NEON) || defined(__ARM_NEON__)
    // Little-endian ARGB8888 bytes in memory: [B, G, R, A]
    for (; i + 8 <= count; i += 8) {
        uint8x8x4_t bgra = vld4_u8((const uint8_t *) (src + i));
        uint16x8_t r5 = vshlq_n_u16(vmovl_u8(vshr_n_u8(bgra.val[2], 3)), 11);
        uint16x8_t g6 = vshlq_n_u16(vmovl_u8(vshr_n_u8(bgra.val[1], 2)), 5);
        uint16x8_t b5 = vmovl_u8(vshr_n_u8(bgra.val[0], 3));
        uint16x8_t packed = vorrq_u16(vorrq_u16(r5, g6), b5);
        vst1q_u16(dst + i, packed);
    }
#endif
    for (; i < count; ++i) {
        uint32_t p = src[i];
        uint16_t r = (uint16_t) (((p >> 16) & 0xFFu) >> 3);
        uint16_t g = (uint16_t) (((p >> 8) & 0xFFu) >> 2);
        uint16_t b = (uint16_t) ((p & 0xFFu) >> 3);
        dst[i] = (uint16_t) ((r << 11) | (g << 5) | b);
    }
}

static void thumb_buildCachePath(const char *cacheDir, const char *srcPath, int reqWidth, const char *suffix, char *out, size_t outSize) {
    char key[640];
    snprintf(key, sizeof(key), "%s|%d", srcPath, reqWidth);
    char md5[33];
    md5_string(key, md5);
    snprintf(out, outSize, "%s/%s%s", cacheDir, md5, suffix);
}

static unsigned int thumbTmpSeq = 0u;

bool thumb_cache_hasValid(const char *cacheDir, const char *srcPath, int reqWidth) {
    if (cacheDir == NULL || srcPath == NULL || reqWidth <= 0) {
        return false;
    }
    struct stat st;
    if (stat(srcPath, &st) != 0 || st.st_size <= 0) {
        return false;
    }
    char path[512];
    thumb_buildCachePath(cacheDir, srcPath, reqWidth, ".raw", path, sizeof(path));
    FILE *fp = fopen(path, "rb");
    if (fp == NULL) {
        return false;
    }
    ThumbDiskHeader hdr;
    bool valid = (fread(&hdr, sizeof(hdr), 1, fp) == 1 &&
                  hdr.magic == THUMB_CACHE_MAGIC &&
                  hdr.version == THUMB_CACHE_VERSION &&
                  hdr.srcSize == (uint64_t) st.st_size &&
                  hdr.srcMtime == (int64_t) st.st_mtime &&
                  hdr.width > 0 && hdr.width <= THUMB_CACHE_MAX_DIM &&
                  hdr.height > 0 && hdr.height <= THUMB_CACHE_MAX_DIM &&
                  (hdr.pixfmt == THUMB_FMT_RGB565 || hdr.pixfmt == THUMB_FMT_ARGB8888) &&
                  hdr.srcPathLen <= THUMB_CACHE_MAX_PATH_LEN);
    fclose(fp);
    return valid;
}

bool thumb_cache_load(const char *cacheDir, const char *srcPath, int reqWidth, ThumbImage *outImg) {
    if (cacheDir == NULL || srcPath == NULL || reqWidth <= 0 || outImg == NULL) {
        return false;
    }
    memset(outImg, 0, sizeof(*outImg));

    struct stat st;
    if (stat(srcPath, &st) != 0 || st.st_size <= 0) {
        return false;
    }

    char path[512];
    thumb_buildCachePath(cacheDir, srcPath, reqWidth, ".raw", path, sizeof(path));
    FILE *fp = fopen(path, "rb");
    if (fp == NULL) {
        return false;
    }

    ThumbDiskHeader hdr;
    if (fread(&hdr, sizeof(hdr), 1, fp) != 1 ||
        hdr.magic != THUMB_CACHE_MAGIC ||
        hdr.version != THUMB_CACHE_VERSION ||
        hdr.srcSize != (uint64_t) st.st_size ||
        hdr.srcMtime != (int64_t) st.st_mtime ||
        hdr.width == 0 || hdr.width > THUMB_CACHE_MAX_DIM ||
        hdr.height == 0 || hdr.height > THUMB_CACHE_MAX_DIM ||
        (hdr.pixfmt != THUMB_FMT_RGB565 && hdr.pixfmt != THUMB_FMT_ARGB8888) ||
        hdr.srcPathLen > THUMB_CACHE_MAX_PATH_LEN) {
        fclose(fp);
        return false;
    }

    size_t bpp = (hdr.pixfmt == THUMB_FMT_RGB565) ? 2u : 4u;
    size_t byteSize = (size_t) hdr.width * (size_t) hdr.height * bpp;
    uint8_t *buf = (uint8_t *) malloc(byteSize);
    if (buf == NULL) {
        fclose(fp);
        return false;
    }

    if (fread(buf, 1, byteSize, fp) != byteSize) {
        free(buf);
        fclose(fp);
        return false;
    }
    fclose(fp);

    outImg->width = (int) hdr.width;
    outImg->height = (int) hdr.height;
    outImg->pixfmt = hdr.pixfmt;
    outImg->pixels = buf;
    outImg->byteSize = byteSize;
    return true;
}

bool thumb_cache_saveArgb(const char *cacheDir, const char *srcPath, int reqWidth, const uint32_t *argbPixels, int width, int height) {
    if (cacheDir == NULL || srcPath == NULL || reqWidth <= 0 || argbPixels == NULL || width <= 0 || height <= 0 ||
        width > THUMB_CACHE_MAX_DIM || height > THUMB_CACHE_MAX_DIM) {
        return false;
    }
    struct stat st;
    if (stat(srcPath, &st) != 0 || st.st_size <= 0) {
        return false;
    }

    mkdirs(cacheDir);

    size_t pathLen = strlen(srcPath);
    if (pathLen > THUMB_CACHE_MAX_PATH_LEN) {
        pathLen = THUMB_CACHE_MAX_PATH_LEN;
    }

    bool opaque = thumb_isOpaqueArgb(argbPixels, width, height);
    ThumbDiskHeader hdr;
    hdr.magic = THUMB_CACHE_MAGIC;
    hdr.version = THUMB_CACHE_VERSION;
    hdr.srcSize = (uint64_t) st.st_size;
    hdr.srcMtime = (int64_t) st.st_mtime;
    hdr.width = (uint32_t) width;
    hdr.height = (uint32_t) height;
    hdr.pixfmt = opaque ? THUMB_FMT_RGB565 : THUMB_FMT_ARGB8888;
    hdr.srcPathLen = (uint32_t) pathLen;

    char finalPath[512];
    char tmpPath[544];
    char tmpSuffix[32];
    unsigned int seq = __sync_add_and_fetch(&thumbTmpSeq, 1u);
    snprintf(tmpSuffix, sizeof(tmpSuffix), ".%u.tmp", seq);
    thumb_buildCachePath(cacheDir, srcPath, reqWidth, ".raw", finalPath, sizeof(finalPath));
    thumb_buildCachePath(cacheDir, srcPath, reqWidth, tmpSuffix, tmpPath, sizeof(tmpPath));

    FILE *fp = fopen(tmpPath, "wb");
    if (fp == NULL) {
        return false;
    }

    bool ok = (fwrite(&hdr, sizeof(hdr), 1, fp) == 1);
    if (ok) {
        int pixelCount = width * height;
        if (opaque) {
            uint16_t *packed = (uint16_t *) malloc((size_t) pixelCount * sizeof(uint16_t));
            if (packed == NULL) {
                ok = false;
            } else {
                thumb_argbToRgb565(argbPixels, packed, pixelCount);
                ok = (fwrite(packed, sizeof(uint16_t), (size_t) pixelCount, fp) == (size_t) pixelCount);
                free(packed);
            }
        } else {
            ok = (fwrite(argbPixels, sizeof(uint32_t), (size_t) pixelCount, fp) == (size_t) pixelCount);
        }
    }
    if (ok && pathLen > 0) {
        ok = (fwrite(srcPath, 1, pathLen, fp) == pathLen);
    }

    if (fclose(fp) != 0 || !ok) {
        remove(tmpPath);
        return false;
    }
    if (rename(tmpPath, finalPath) != 0) {
        remove(tmpPath);
        return false;
    }
    return true;
}

int thumb_cache_pruneOrphans(const char *cacheDir) {
    if (cacheDir == NULL || cacheDir[0] == '\0') {
        return 0;
    }
    DIR *d = opendir(cacheDir);
    if (d == NULL) {
        return 0;
    }

    int pruned = 0;
    struct dirent *ent;
    while ((ent = readdir(d)) != NULL) {
        if (ent->d_name[0] == '.') continue;
        size_t nlen = strlen(ent->d_name);
        bool isRaw = (nlen > 4 && strcmp(ent->d_name + nlen - 4, ".raw") == 0);
        bool isTmp = (nlen > 4 && strcmp(ent->d_name + nlen - 4, ".tmp") == 0);
        if (!isRaw && !isTmp) continue;

        char filePath[640];
        snprintf(filePath, sizeof(filePath), "%s/%s", cacheDir, ent->d_name);
        if (isTmp) {
            remove(filePath);
            pruned++;
            continue;
        }

        bool shouldRemove = false;
        FILE *fp = fopen(filePath, "rb");
        if (fp == NULL) continue;

        ThumbDiskHeader hdr;
        if (fread(&hdr, sizeof(hdr), 1, fp) != 1 ||
            hdr.magic != THUMB_CACHE_MAGIC ||
            hdr.version != THUMB_CACHE_VERSION ||
            hdr.width == 0 || hdr.width > THUMB_CACHE_MAX_DIM ||
            hdr.height == 0 || hdr.height > THUMB_CACHE_MAX_DIM ||
            (hdr.pixfmt != THUMB_FMT_RGB565 && hdr.pixfmt != THUMB_FMT_ARGB8888) ||
            hdr.srcPathLen == 0 || hdr.srcPathLen > THUMB_CACHE_MAX_PATH_LEN) {
            shouldRemove = true;
        } else {
            size_t bpp = (hdr.pixfmt == THUMB_FMT_RGB565) ? 2u : 4u;
            long pixBytes = (long) ((size_t) hdr.width * (size_t) hdr.height * bpp);
            if (fseek(fp, pixBytes, SEEK_CUR) != 0) {
                shouldRemove = true;
            } else {
                char srcPath[THUMB_CACHE_MAX_PATH_LEN + 1];
                if (fread(srcPath, 1, hdr.srcPathLen, fp) != hdr.srcPathLen) {
                    shouldRemove = true;
                } else {
                    srcPath[hdr.srcPathLen] = '\0';
                    if (access(srcPath, F_OK) != 0) {
                        shouldRemove = true;
                    }
                }
            }
        }
        fclose(fp);

        if (shouldRemove) {
            remove(filePath);
            pruned++;
        }
    }
    closedir(d);
    return pruned;
}
