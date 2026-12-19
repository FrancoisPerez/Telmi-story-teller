#ifndef DISPLAY_H__
#define DISPLAY_H__

#include <linux/fb.h>
#include <math.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <unistd.h>

#include "system.h"
#include "utils/file.h"
#include "utils/log.h"

#define display_on() display_setScreen(true)
#define display_off() display_setScreen(false)

static int DISPLAY_WIDTH = 640;
static int DISPLAY_HEIGHT = 480;

static uint32_t *fb_addr = NULL;
static int fb_fd = -1;
static uint8_t *fbofs = NULL;
static struct fb_fix_screeninfo finfo;
static struct fb_var_screeninfo vinfo;
static uint32_t stride = 0, bpp = 0;
static uint8_t *savebuf = NULL;
static bool display_enabled = true;

void display_init(void) {
    // Open and mmap FB
    if (fb_fd < 0) {
        fb_fd = open("/dev/fb0", O_RDWR);
    }

    if (fb_fd >= 0) {
        if (ioctl(fb_fd, FBIOGET_FSCREENINFO, &finfo) == 0 && finfo.smem_len > 0) {
            void *mapped = mmap(0, finfo.smem_len, PROT_READ | PROT_WRITE, MAP_SHARED, fb_fd, 0);
            if (mapped != MAP_FAILED) {
                fb_addr = (uint32_t *) mapped;
            } else {
                fb_addr = NULL;
            }
        }

        if (ioctl(fb_fd, FBIOGET_VSCREENINFO, &vinfo) == 0 &&
            vinfo.xres > 0 && vinfo.yres > 0) {
            DISPLAY_WIDTH = (int) vinfo.xres;
            DISPLAY_HEIGHT = (int) vinfo.yres;
        }
    }

    // Initialize responsive screen-ON DVFS profile (ondemand, min..~1.0GHz)
    system_cpu_initPerformanceProfile();
}

//
//    Get physical screen resolution
//
void display_getResolution(void) {
    FILE *file = fopen("/tmp/screen_resolution", "r");
    if (file == NULL) {
        return;
    }
    int w = 0, h = 0;
    if (fscanf(file, "%dx%d", &w, &h) == 2 && w > 0 && h > 0) {
        DISPLAY_WIDTH = w;
        DISPLAY_HEIGHT = h;
    }
    fclose(file);
}

//
//    Save/Clear Display area
//
void display_save(void) {
    if (savebuf != NULL || fb_addr == NULL || fb_fd < 0) {
        return;
    }

    stride = finfo.line_length;
    if (ioctl(fb_fd, FBIOGET_VSCREENINFO, &vinfo) != 0) {
        return;
    }
    bpp = vinfo.bits_per_pixel / 8; // byte per pixel
    if (bpp == 0 || stride < (uint32_t) DISPLAY_WIDTH * bpp) {
        return;
    }
    size_t yoff_bytes = (size_t) vinfo.yoffset * (size_t) stride;
    size_t frame_span = (size_t) DISPLAY_HEIGHT * (size_t) stride;
    if (yoff_bytes + frame_span > (size_t) finfo.smem_len) {
        return;
    }
    fbofs = (uint8_t *) fb_addr + yoff_bytes;

    // Save display area and clear
    size_t row_bytes = (size_t) DISPLAY_WIDTH * (size_t) bpp;
    if ((savebuf = (uint8_t *) malloc(row_bytes * (size_t) DISPLAY_HEIGHT))) {
        uint32_t i;
        size_t ofss = 0, ofsd = 0;
        for (i = (uint32_t) DISPLAY_HEIGHT; i > 0;
             i--, ofss += stride, ofsd += row_bytes) {
            memcpy(savebuf + ofsd, fbofs + ofss, row_bytes);
            memset(fbofs + ofss, 0, row_bytes);
        }
    }
}

//
//    Restore Display area
//
void display_restore(void) {
    // Restore display area
    if (savebuf != NULL && fb_addr != NULL && fbofs != NULL) {
        size_t row_bytes = (size_t) DISPLAY_WIDTH * (size_t) bpp;
        uint32_t i;
        size_t ofss = 0, ofsd = 0;
        for (i = (uint32_t) DISPLAY_HEIGHT; i > 0;
             i--, ofsd += stride, ofss += row_bytes) {
            memcpy(fbofs + ofsd, savebuf + ofss, row_bytes);
        }
        free(savebuf);
        savebuf = NULL;
    }
}

void display_reset(void) {
    if (fb_fd < 0 || fb_addr == NULL) {
        return;
    }
    if (ioctl(fb_fd, FBIOGET_VSCREENINFO, &vinfo) == 0) {
        vinfo.yoffset = 0;
        memset(fb_addr, 0, finfo.smem_len);
        ioctl(fb_fd, FBIOPUT_VSCREENINFO, &vinfo);
    }
}

//
//    Screen On/Off
//    Note: FBIOBLANK is intentionally NOT used on SSD202D mstar_fb;
//    gpio4 + pwm0/enable + display_save/restore + DVFS powersave are verified safe on 283/354/285.
//
void display_setScreen(bool enabled) {
    if (display_enabled == enabled) {
        return;
    }

    // export gpio4, direction: out
    file_write(GPIO_DIR1 "export", "4", 1);
    file_write(GPIO_DIR2 "gpio4/direction", "out", 3);

    // screen on/off
    file_write(GPIO_DIR2 "gpio4/value", enabled ? "1" : "0", 1);

    // unexport gpio4
    file_write(GPIO_DIR1 "unexport", "4", 1);

    if (enabled) {
        system_powersave(false);
        // re-enable brightness control
        file_write(PWM_DIR "export", "0", 1);
        file_write(PWM_DIR "pwm0/enable", "0", 1);
        file_write(PWM_DIR "pwm0/enable", "1", 1);
        display_restore();
    } else {
        file_write(PWM_DIR "pwm0/enable", "0", 1);
        display_save();
        system_powersave(true);
    }

    display_enabled = enabled;
}

void display_toggle(void) { display_setScreen(!display_enabled); }

//
//    Set Brightness (Raw)
//
void display_setBrightnessRaw(uint32_t value) {
    FILE *fp;
    file_put_sync(fp, PWM_DIR "pwm0/duty_cycle", "%u", value);
    printf_debug("Raw brightness: %u\n", value);
}

// Set display brightness (0 - 10)
void display_setBrightness(uint32_t value) {
    // Exponential curve
    int value_raw = (int) round(3.0 * exp(0.350656 * (double) value));
    if (value_raw < 0) {
        value_raw = 0;
    }

    display_setBrightnessRaw((uint32_t) value_raw);
}

//
//    Draw frame, fixed 640x480x32bpp for now
//
void display_drawFrame(uint32_t color) {
    if (fb_addr == NULL) {
        return;
    }
    uint32_t *ofs = fb_addr;
    uint32_t i;
    for (i = 0; i < 640; i++) {
        ofs[i] = color;
    }
    ofs += 640 * 479;
    for (i = 0; i < 640 * 2; i++) {
        ofs[i] = color;
    }
    ofs += 640 * 480;
    for (i = 0; i < 640 * 2; i++) {
        ofs[i] = color;
    }
    ofs += 640 * 480;
    for (i = 0; i < 640; i++) {
        ofs[i] = color;
    }
    ofs = fb_addr + 639;
    for (i = 0; i < 480 * 3 - 1; i++, ofs += 640) {
        ofs[0] = color;
        ofs[1] = color;
    }
}

//
//    Draw a battery icon
//
void display_drawBatteryIcon(uint32_t color, int x, int y, int level,
                             uint32_t fillColor) {
    if (fb_addr == NULL) {
        return;
    }
    uint32_t *ofs = fb_addr;
    int i, j;

    // Draw battery body wireframe
    for (i = x; i < x + 30; i++) {
        ofs[i + y * 640] = color;        // Top border
        ofs[i + (y + 14) * 640] = color; // Bottom border
    }
    for (j = y; j < y + 15; j++) {
        ofs[x + j * 640] = color;      // Left border
        ofs[x + 29 + j * 640] = color; // Right border
    }

    // Draw battery charge level
    int levelWidth = (level * 26) / 100;
    for (i = x + 3 + 26 - levelWidth; i < x + 1 + 26; i++) {
        for (j = y + 3; j < y + 12; j++) {
            ofs[i + j * 640] = fillColor;
        }
    }

    // Draw battery head wireframe
    for (i = x - 4; i < x; i++) {
        for (j = y + 2; j < y + 13; j++) {
            ofs[i + j * 640] = color;
        }
    }
}

void display_free(void) {
    if (savebuf != NULL) {
        free(savebuf);
        savebuf = NULL;
    }
    if (fb_addr != NULL && fb_addr != MAP_FAILED) {
        munmap(fb_addr, finfo.smem_len);
        fb_addr = NULL;
    }
    if (fb_fd >= 0) {
        close(fb_fd);
        fb_fd = -1;
    }
}

#endif // DISPLAY_H__
