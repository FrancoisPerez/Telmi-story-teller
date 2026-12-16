#ifndef STORYTELLER_HAL_HW_H__
#define STORYTELLER_HAL_HW_H__

#include <stdbool.h>
#include <stddef.h>

#define HAL_HALL_NONE 0
#define HAL_HALL_CLOSED 1
#define HAL_HALL_OPENED 2

typedef enum {
    HAL_KEY_NONE = 0,
    HAL_KEY_PRESSED = 1,
    HAL_KEY_RELEASED = 2,
    HAL_KEY_QUIT = 3
} HalKeyAction;

typedef enum {
    HAL_BTN_NONE = 0,
    HAL_BTN_UP,
    HAL_BTN_DOWN,
    HAL_BTN_LEFT,
    HAL_BTN_RIGHT,
    HAL_BTN_A,
    HAL_BTN_B,
    HAL_BTN_X,
    HAL_BTN_Y,
    HAL_BTN_L1,
    HAL_BTN_R1,
    HAL_BTN_L2,
    HAL_BTN_R2,
    HAL_BTN_START,
    HAL_BTN_SELECT,
    HAL_BTN_MENU,
    HAL_BTN_POWER,
    HAL_BTN_VOLUME_UP,
    HAL_BTN_VOLUME_DOWN
} HalButton;

typedef struct {
    HalKeyAction action;
    HalButton button;
} HalKeyEvent;

// Logging & file helpers
void hal_writeLog(const char *tag, const char *msg);
void hal_fileSave(const char *path, const char *fmt, ...);

// Platform lifecycle
void hal_display_init(void);
void hal_display_setScreen(bool enabled);
bool hal_display_isEnabled(void);
int hal_display_width(void);
int hal_display_height(void);

void hal_hw_initModel(void);
int hal_hw_deviceId(void);
void hal_hw_shutdown(void);

// Audio volume & screen brightness settings
void hal_settings_init(void);
int hal_settings_getVolume(void);
void hal_settings_setVolume(int vol, bool apply);
int hal_settings_getBrightness(void);
void hal_settings_setBrightness(int brightness, bool apply, bool save);

// Battery sensor
int hal_battery_getPercentage(void);
bool hal_battery_sensorReady(void);

// Haptics, Flip headphone jack & Flip Hall lid sensor
void hal_haptics_init(void);
void hal_haptics_tap(void);
void hal_haptics_confirm(void);

void hal_headphone_init(void);
bool hal_headphone_checkDisconnect(void);

void hal_hall_init(void);
int hal_hall_check(void);

// Unified input polling (blocking with timeoutMs; instant wakeup on input)
void hal_input_init(void);
void hal_input_quit(void);
bool hal_input_poll(int timeoutMs, HalKeyEvent *outEvent);

#endif // STORYTELLER_HAL_HW_H__
