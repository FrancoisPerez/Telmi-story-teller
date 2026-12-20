#include "hal_hw.h"
#include "hal_paths.h"
#include "app_parameters.h"
#include "atomic_file.h"
#include "time_util.h"

#include <fcntl.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include "utils/file.h"
#include "utils/msleep.h"

#ifdef PLATFORM_MIYOOMINI
#include <linux/input.h>
#include <poll.h>
#include "system/battery.h"
#include "system/device_model.h"
#include "system/display.h"
#include "system/keymap_hw.h"
#include "system/rumble.h"
#include "system/settings.h"
#include "system/settings_sync.h"
#include "system/system.h"
#else
#include "SDL2/SDL.h"
#endif

void hal_writeLog(const char *tag, const char *msg) {
#ifdef PLATFORM_MIYOOMINI
    FILE *fp = fopen("/mnt/SDCARD/.tmp_update/logs/storyTeller.log", "a");
    if (fp != NULL) {
        fprintf(fp, "[%s] %s\n", tag, msg);
        fclose(fp);
    }
#else
    fprintf(stderr, "[%s] %s\n", tag, msg);
#endif
}

void hal_fileSave(const char *path, const char *fmt, ...) {
    if (path == NULL || fmt == NULL) return;
    va_list args;
    va_start(args, fmt);
    va_list argsCopy;
    va_copy(argsCopy, args);
    int needed = vsnprintf(NULL, 0, fmt, args);
    va_end(args);
    if (needed < 0) {
        va_end(argsCopy);
        return;
    }
    char stackBuf[1024];
    char *buf = stackBuf;
    if ((size_t) needed >= sizeof(stackBuf)) {
        buf = (char *) malloc((size_t) needed + 1u);
        if (buf == NULL) {
            va_end(argsCopy);
            return;
        }
    }
    vsnprintf(buf, (size_t) needed + 1u, fmt, argsCopy);
    va_end(argsCopy);
    atomic_write_bytes(path, buf, (size_t) needed);
    if (buf != stackBuf) {
        free(buf);
    }
}

#ifdef PLATFORM_MIYOOMINI

// --- Miyoo Mini / Plus / Flip hardware implementation ---

static int hal_inputFd = -1;
static struct pollfd hal_pollFds[1];
static bool hal_hapticsAvailable = false;

#define HEADPHONE_DETECT_GPIO "/sys/class/gpio/gpio45/value"
#define AUDIO_SWITCH_GPIO "/sys/class/gpio/gpio44/value"
#define GPIO_EXPORT_PATH "/sys/class/gpio/export"
#define GPIO45_DIRECTION "/sys/class/gpio/gpio45/direction"
#define GPIO44_DIRECTION "/sys/class/gpio/gpio44/direction"
#define HEADPHONE_CHECK_INTERVAL_MS 500UL

static bool hal_hpAvailable = false;
static int hal_hpLastState = -1;
static unsigned long hal_hpLastCheckMs = 0;

#define HALL_SENSOR_PATH "/sys/devices/soc0/soc/soc:hall-mh248/hallvalue"
#define HALL_CHECK_INTERVAL_MS 250UL

static bool hal_hallAvailable = false;
static int hal_hallLastState = 1;
static unsigned long hal_hallLastCheckMs = 0;

static int hal_sysfsReadInt(const char *path) {
    FILE *f = fopen(path, "r");
    if (!f) return -1;
    int val = -1;
    if (fscanf(f, "%d", &val) != 1) val = -1;
    fclose(f);
    return val;
}

static void hal_sysfsWriteInt(const char *path, int value) {
    FILE *f = fopen(path, "w");
    if (f) {
        fprintf(f, "%d", value);
        fclose(f);
    }
}

static void hal_gpioExport(int number) {
    char valuePath[64];
    snprintf(valuePath, sizeof(valuePath), "/sys/class/gpio/gpio%d/value", number);
    if (access(valuePath, F_OK) != 0) {
        hal_sysfsWriteInt(GPIO_EXPORT_PATH, number);
        usleep(50000);
    }
}

static void hal_gpioSetDirection(const char *path, const char *dir) {
    FILE *f = fopen(path, "w");
    if (f) {
        fprintf(f, "%s", dir);
        fclose(f);
    }
}

void hal_display_init(void) { display_init(); }
void hal_display_setScreen(bool enabled) { display_setScreen(enabled); }
bool hal_display_isEnabled(void) { return display_enabled; }
int hal_display_width(void) { return DISPLAY_WIDTH; }
int hal_display_height(void) { return DISPLAY_HEIGHT; }

void hal_hw_initModel(void) {
    getDeviceModel();
    char msg[64];
    snprintf(msg, sizeof(msg), "DEVICE_ID=%d", DEVICE_ID);
    hal_writeLog("storyTeller", msg);
}

int hal_hw_deviceId(void) { return DEVICE_ID; }
void hal_hw_shutdown(void) { system_shutdown(); }

void hal_settings_init(void) { settings_init(); }
int hal_settings_getVolume(void) { return settings.volume; }
void hal_settings_setVolume(int vol, bool apply) { settings_setVolume(vol, apply); }
int hal_settings_getBrightness(void) { return settings.brightness; }
void hal_settings_setBrightness(int brightness, bool apply, bool save) { settings_setBrightness(brightness, apply, save); }

int hal_battery_getPercentage(void) { return battery_getPercentage(); }
bool hal_battery_sensorReady(void) { return exists("/tmp/percBat"); }

void hal_haptics_init(void) {
    hal_hapticsAvailable = (access("/sys/class/gpio/export", W_OK) == 0);
}

static void hal_haptics_pulse(int durationMs) {
    if (!hal_hapticsAvailable || durationMs <= 0) {
        return;
    }
    rumble(true);
    msleep(durationMs);
    rumble(false);
}

void hal_haptics_tap(void) {
    if (parameters_getHapticMode() == HAPTIC_FULL) {
        hal_haptics_pulse(25);
    }
}

void hal_haptics_confirm(void) {
    if (parameters_getHapticMode() >= HAPTIC_CONFIRM_ONLY) {
        hal_haptics_pulse(50);
    }
}

void hal_headphone_init(void) {
    if (DEVICE_ID != MIYOO285) {
        hal_hpAvailable = false;
        return;
    }
    hal_gpioExport(45);
    hal_gpioExport(44);
    hal_gpioSetDirection(GPIO45_DIRECTION, "in");
    hal_gpioSetDirection(GPIO44_DIRECTION, "out");
    hal_hpAvailable = (access(HEADPHONE_DETECT_GPIO, F_OK) == 0);
    if (hal_hpAvailable) {
        hal_hpLastState = hal_sysfsReadInt(HEADPHONE_DETECT_GPIO);
        if (hal_hpLastState != -1) {
            hal_sysfsWriteInt(AUDIO_SWITCH_GPIO, hal_hpLastState);
            parameters_setHeadphoneConnected(hal_hpLastState == 1);
        }
    }
    char msg[64];
    snprintf(msg, sizeof(msg), "headphone init: available=%d state=%d", hal_hpAvailable, hal_hpLastState);
    hal_writeLog("headphone", msg);
}

bool hal_headphone_checkDisconnect(void) {
    if (!hal_hpAvailable) return false;
    unsigned long nowMs = time_monotonicMs();
    if (nowMs - hal_hpLastCheckMs < HEADPHONE_CHECK_INTERVAL_MS) return false;
    hal_hpLastCheckMs = nowMs;

    int current = hal_sysfsReadInt(HEADPHONE_DETECT_GPIO);
    if (current == -1 || current == hal_hpLastState) return false;

    bool disconnected = (hal_hpLastState == 1 && current == 0);
    hal_hpLastState = current;
    hal_sysfsWriteInt(AUDIO_SWITCH_GPIO, current);
    parameters_setHeadphoneConnected(current == 1);

    if (current == 1) {
        int cap = parameters_getAudioVolumeMax();
        if (settings.volume > cap) {
            settings_setVolume(cap, true);
        } else {
            settings_setVolume(settings.volume, true);
        }
    }
    char msg[64];
    snprintf(msg, sizeof(msg), "headphone %s", current ? "connected" : "disconnected");
    hal_writeLog("headphone", msg);
    return disconnected;
}

void hal_hall_init(void) {
    if (DEVICE_ID != MIYOO285) {
        hal_hallAvailable = false;
        return;
    }
    hal_hallAvailable = (access(HALL_SENSOR_PATH, R_OK) == 0);
    if (hal_hallAvailable) {
        int val = hal_sysfsReadInt(HALL_SENSOR_PATH);
        if (val == 0 || val == 1) hal_hallLastState = val;
    }
    char msg[64];
    snprintf(msg, sizeof(msg), "hall init: available=%d state=%d", hal_hallAvailable, hal_hallLastState);
    hal_writeLog("hall", msg);
}

int hal_hall_check(void) {
    if (!hal_hallAvailable) return HAL_HALL_NONE;
    unsigned long nowMs = time_monotonicMs();
    if (nowMs - hal_hallLastCheckMs < HALL_CHECK_INTERVAL_MS) return HAL_HALL_NONE;
    hal_hallLastCheckMs = nowMs;

    int current = hal_sysfsReadInt(HALL_SENSOR_PATH);
    if (current != 0 && current != 1) return HAL_HALL_NONE;
    if (current != hal_hallLastState) {
        hal_hallLastState = current;
        hal_writeLog("hall", current == 0 ? "lid closed" : "lid opened");
        return current == 0 ? HAL_HALL_CLOSED : HAL_HALL_OPENED;
    }
    return HAL_HALL_NONE;
}

void hal_input_init(void) {
    hal_inputFd = open("/dev/input/event0", O_RDONLY);
    memset(&hal_pollFds, 0, sizeof(hal_pollFds));
    hal_pollFds[0].fd = hal_inputFd;
    hal_pollFds[0].events = POLLIN;
}

void hal_input_quit(void) {
    if (hal_inputFd >= 0) {
        close(hal_inputFd);
        hal_inputFd = -1;
    }
}

static HalButton hal_mapHwCode(int code) {
    switch (code) {
        case HW_BTN_UP: return HAL_BTN_UP;
        case HW_BTN_DOWN: return HAL_BTN_DOWN;
        case HW_BTN_LEFT: return HAL_BTN_LEFT;
        case HW_BTN_RIGHT: return HAL_BTN_RIGHT;
        case HW_BTN_A: return HAL_BTN_A;
        case HW_BTN_B: return HAL_BTN_B;
        case HW_BTN_X: return HAL_BTN_X;
        case HW_BTN_Y: return HAL_BTN_Y;
        case HW_BTN_L1: return HAL_BTN_L1;
        case HW_BTN_R1: return HAL_BTN_R1;
        case HW_BTN_L2: return HAL_BTN_L2;
        case HW_BTN_R2: return HAL_BTN_R2;
        case HW_BTN_START: return HAL_BTN_START;
        case HW_BTN_SELECT: return HAL_BTN_SELECT;
        case HW_BTN_MENU: return HAL_BTN_MENU;
        case HW_BTN_POWER: return HAL_BTN_POWER;
        case HW_BTN_VOLUME_UP: return HAL_BTN_VOLUME_UP;
        case HW_BTN_VOLUME_DOWN: return HAL_BTN_VOLUME_DOWN;
        default: return HAL_BTN_NONE;
    }
}

bool hal_input_poll(int timeoutMs, HalKeyEvent *outEvent) {
    if (outEvent == NULL || hal_inputFd < 0) {
        return false;
    }
    outEvent->action = HAL_KEY_NONE;
    outEvent->button = HAL_BTN_NONE;
    int waitMs = timeoutMs;
    while (poll(hal_pollFds, 1, waitMs) > 0) {
        waitMs = 0;
        struct input_event ev;
        if (read(hal_inputFd, &ev, sizeof(ev)) != (ssize_t) sizeof(ev)) {
            return false;
        }
        if (ev.type != EV_KEY || (ev.value != 0 && ev.value != 1)) {
            continue;
        }
        HalButton btn = hal_mapHwCode(ev.code);
        if (btn == HAL_BTN_NONE) {
            continue;
        }
        outEvent->action = (ev.value == 1) ? HAL_KEY_PRESSED : HAL_KEY_RELEASED;
        outEvent->button = btn;
        return true;
    }
    return false;
}

#else

// --- Desktop SDL2 Simulator implementation ---

static bool sim_displayEnabled = true;
static int sim_volume = 8;
static int sim_brightness = 5;

void hal_display_init(void) { sim_displayEnabled = true; }
void hal_display_setScreen(bool enabled) { sim_displayEnabled = enabled; }
bool hal_display_isEnabled(void) { return sim_displayEnabled; }
int hal_display_width(void) { return 640; }
int hal_display_height(void) { return 480; }

void hal_hw_initModel(void) {
    hal_writeLog("simulator", "Desktop SDL2 simulator mode");
}

int hal_hw_deviceId(void) { return 0; }
void hal_hw_shutdown(void) { hal_writeLog("simulator", "shutdown requested"); }

void hal_settings_init(void) {}
int hal_settings_getVolume(void) { return sim_volume; }
void hal_settings_setVolume(int vol, bool apply) {
    (void) apply;
    if (vol < 0) vol = 0;
    if (vol > 25) vol = 25;
    sim_volume = vol;
}
int hal_settings_getBrightness(void) { return sim_brightness; }
void hal_settings_setBrightness(int brightness, bool apply, bool save) {
    (void) apply;
    (void) save;
    if (brightness < 0) brightness = 0;
    if (brightness > 10) brightness = 10;
    sim_brightness = brightness;
}

int hal_battery_getPercentage(void) { return 85; }
bool hal_battery_sensorReady(void) { return false; }

void hal_haptics_init(void) {}
void hal_haptics_tap(void) {}
void hal_haptics_confirm(void) {}

void hal_headphone_init(void) {}
bool hal_headphone_checkDisconnect(void) { return false; }

void hal_hall_init(void) {}
int hal_hall_check(void) { return HAL_HALL_NONE; }

void hal_input_init(void) {}
void hal_input_quit(void) {}

static HalButton sim_mapKey(SDL_Keycode key) {
    switch (key) {
        case SDLK_UP: return HAL_BTN_UP;
        case SDLK_DOWN: return HAL_BTN_DOWN;
        case SDLK_LEFT: return HAL_BTN_LEFT;
        case SDLK_RIGHT: return HAL_BTN_RIGHT;
        case SDLK_RETURN:
        case SDLK_z: return HAL_BTN_A;
        case SDLK_b: return HAL_BTN_B;
        case SDLK_x: return HAL_BTN_X;
        case SDLK_BACKSPACE:
        case SDLK_ESCAPE:
        case SDLK_y: return HAL_BTN_Y;
        case SDLK_q: return HAL_BTN_L1;
        case SDLK_w:
        case SDLK_e: return HAL_BTN_R1;
        case SDLK_LEFTBRACKET: return HAL_BTN_L2;
        case SDLK_RIGHTBRACKET: return HAL_BTN_R2;
        case SDLK_SPACE: return HAL_BTN_START;
        case SDLK_TAB: return HAL_BTN_SELECT;
        case SDLK_m: return HAL_BTN_MENU;
        case SDLK_p: return HAL_BTN_POWER;
        case SDLK_EQUALS:
        case SDLK_PLUS: return HAL_BTN_VOLUME_UP;
        case SDLK_MINUS: return HAL_BTN_VOLUME_DOWN;
        default: return HAL_BTN_NONE;
    }
}

bool hal_input_poll(int timeoutMs, HalKeyEvent *outEvent) {
    if (outEvent == NULL) {
        return false;
    }
    outEvent->action = HAL_KEY_NONE;
    outEvent->button = HAL_BTN_NONE;

    SDL_Event ev;
    int hasEv = (timeoutMs <= 0) ? SDL_PollEvent(&ev) : SDL_WaitEventTimeout(&ev, timeoutMs);
    if (!hasEv) {
        return false;
    }
    if (ev.type == SDL_QUIT) {
        outEvent->action = HAL_KEY_QUIT;
        return true;
    }
    if (ev.type == SDL_KEYDOWN && !ev.key.repeat) {
        HalButton btn = sim_mapKey(ev.key.keysym.sym);
        if (btn != HAL_BTN_NONE) {
            outEvent->action = HAL_KEY_PRESSED;
            outEvent->button = btn;
            return true;
        }
    } else if (ev.type == SDL_KEYUP) {
        HalButton btn = sim_mapKey(ev.key.keysym.sym);
        if (btn != HAL_BTN_NONE) {
            outEvent->action = HAL_KEY_RELEASED;
            outEvent->button = btn;
            return true;
        }
    }
    return false;
}

#endif
