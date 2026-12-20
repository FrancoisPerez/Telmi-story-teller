#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <time.h>

#include "app_parameters.h"
#include "app_selector.h"
#include "app_state.h"
#include "hal_hw.h"
#include "mp3_reader.h"
#include "parent_menu.h"
#include "power_telemetry.h"
#include "sdl_helper.h"
#include "stories_reader.h"
#include "time_util.h"

#define VOL_HOLD_INITIAL_MS 300UL
#define VOL_HOLD_REPEAT_MS  85UL

int main(int argc, char *argv[]) {
    (void) argc;
    (void) argv;
    srand((unsigned int) time(NULL));

    hal_display_init();
    video_initCore();

    // Frame 0: render boot splash immediately inside storyTeller (single-process fast boot)
    // while pre-scanning Stories/ + Saves/ + orphan cache pruning on a background worker thread
    // and loading the remaining 5 fonts + ALSA audio in parallel!
    video_displayBootSplash();
    stories_preloadStart();
    video_initRemaining();

    hal_settings_init();
    hal_hw_initModel();
    parameters_init();
    video_anim_setEnabled(parameters_getUiAnimations());
    audio_setLoudnessBoost(parameters_getAudioLoudnessBoost());
    audio_setAutoLevel(parameters_getAudioAutoLevel());
    hal_haptics_init();
    hal_headphone_init();
    hal_hall_init();

    hal_settings_setVolume(parameters_getAudioVolumeValidation(parameters_getAudioVolumeStartup()), true);
    hal_settings_setBrightness(parameters_getScreenBrightnessStartup(), true, false);
    autosleep_init(parameters_getScreenOnInactivityTime(), parameters_getScreenOffInactivityTime());
    power_telemetry_init();

    app_init();
    hal_input_init();

    bool isMenuPressed = false;
    bool menuPreventDefault = false;
    bool l1Held = false;
    bool r1Held = false;
    unsigned long parentComboStartMs = 0;
    bool parentComboTriggered = false;
    HalButton parentDismissSwallowBtn = HAL_BTN_NONE;
    bool startPowerPressed = false;
    long startPowerPressedTime = 0;
    bool startHoldPressed = false;
    bool startHoldTriggered = false;
    unsigned long startHoldPressedMs = 0;
    int volHoldDir = 0;
    bool volHoldBrightness = false;
    unsigned long volHoldNextMs = 0;
    bool isCriticalBatteryExit = false;
    bool lastDisplayEnabled = hal_display_isEnabled();
    audio_setEqMeterEnabled(lastDisplayEnabled);

    while (1) {
        if (app_battery_isCritical(parameters_getLowBatteryShutdownPercent())) {
            isCriticalBatteryExit = true;
            goto exit_loop;
        }
        if (autosleep_isSleepingTime() ||
            (startPowerPressed && (get_time() - startPowerPressedTime) > 1)) {
            goto exit_loop;
        }

        if (parentComboStartMs != 0 && !parent_menu_isOpen() &&
            (time_monotonicMs() - parentComboStartMs) >= 2000UL) {
            parentComboStartMs = 0;
            parentComboTriggered = true;
            volHoldDir = 0;
            autosleep_keepAwake();
            hal_display_setScreen(true);
            hal_haptics_confirm();
            parent_menu_open();
        }

        if (startHoldPressed && !startHoldTriggered && (time_monotonicMs() - startHoldPressedMs) >= 1000UL) {
            startHoldTriggered = true;
            video_anim_setHoldRing(false, 0, 0, 24, 0.0f);
            app_clearCurrentSave();
        }

        // Smooth circular golden hold progress rings (3s Menu Lock or 1s Start/Select Clear Save)
        bool holdRingShown = false;
        float lockProg = applock_getHoldProgress();
        if (lockProg > 0.0f) {
            video_anim_setHoldRing(true, 320, 413, 44, lockProg);
            holdRingShown = true;
        } else if (startHoldPressed && !startHoldTriggered) {
            unsigned long el = time_monotonicMs() - startHoldPressedMs;
            int rx = 0, ry = 0;
            if (el >= 150UL && app_getClearSaveRingPos(&rx, &ry)) {
                float p = (float) (el - 150UL) / 850.0f;
                if (p > 1.0f) p = 1.0f;
                video_anim_setHoldRing(true, rx, ry, 24, p);
                holdRingShown = true;
            }
        }
        if (!holdRingShown) {
            video_anim_setHoldRing(false, 0, 0, 24, 0.0f);
        }

        bool forceRefreshScreen = applock_checkLock();
        if (applock_isLocked()) {
            volHoldDir = 0;
        } else if (volHoldDir != 0) {
            unsigned long nowMs = time_monotonicMs();
            if (nowMs >= volHoldNextMs) {
                if (volHoldBrightness) {
                    int before = app_brightness_getCurrent();
                    bool canStep = (volHoldDir > 0)
                        ? (parameters_getScreenBrightnessValidation(before + 1) > before)
                        : (before > 0);
                    if (canStep) {
                        forceRefreshScreen = (volHoldDir > 0 ? app_brightness_up() : app_brightness_down()) || forceRefreshScreen;
                        volHoldNextMs = nowMs + VOL_HOLD_REPEAT_MS;
                    } else {
                        forceRefreshScreen = app_brightness_show() || forceRefreshScreen;
                        volHoldDir = 0;
                    }
                } else {
                    int before = app_volume_getCurrent();
                    bool canStep = (volHoldDir > 0)
                        ? (parameters_getAudioVolumeValidation(before + 1) > before)
                        : (before > 0);
                    if (canStep) {
                        forceRefreshScreen = (volHoldDir > 0 ? app_volume_up() : app_volume_down()) || forceRefreshScreen;
                        volHoldNextMs = nowMs + VOL_HOLD_REPEAT_MS;
                    } else {
                        forceRefreshScreen = app_volume_show() || forceRefreshScreen;
                        volHoldDir = 0;
                    }
                }
                autosleep_keepAwake();
                video_anim_cancelFadeToBlack();
                video_anim_touchActivity();
                app_onUserActivity();
            }
        }
        if (parent_menu_isOpen()) {
            parent_menu_tick();
            app_update();
        } else {
            forceRefreshScreen = app_volume_checkDisplay() || forceRefreshScreen;
            forceRefreshScreen = app_brightness_checkDisplay() || forceRefreshScreen;
            app_volume_enforceCap();
            app_update();
            video_anim_tick();
        }
        audio_syncPowerState();

        if (hal_headphone_checkDisconnect()) {
            app_pauseIfPlaying();
        }
        int hallEvent = hal_hall_check();
        if (hallEvent == HAL_HALL_CLOSED) {
            if (hal_display_isEnabled()) {
                hal_display_setScreen(false);
            }
            if (parameters_getAutoLockDuringPlayback() && audio_isPlaying() && !audio_isPaused()) {
                applock_autoLockSilent();
            }
        } else if (hallEvent == HAL_HALL_OPENED) {
            autosleep_keepAwake();
            if (!audio_isPlaying() || audio_isPaused()) {
                applock_autoUnlockIfAuto();
            }
            hal_display_setScreen(true);
            forceRefreshScreen = true;
        }

        bool displayEnabled = hal_display_isEnabled();
        if (displayEnabled != lastDisplayEnabled) {
            lastDisplayEnabled = displayEnabled;
            audio_setEqMeterEnabled(displayEnabled);
        }
        if (power_telemetry_isEnabled()) {
            PowerPlayState playState = POWER_PLAY_IDLE;
            if (audio_isPlaying()) {
                playState = audio_isPaused() ? POWER_PLAY_PAUSED : POWER_PLAY_PLAYING;
            }
            power_telemetry_tick(displayEnabled, playState, app_battery_getPercentage());
        }

        int pollTimeoutMs;
        if (parent_menu_isOpen()) {
            pollTimeoutMs = displayEnabled ? 100 : 500;
        } else if (video_anim_isActive() || app_isSurpriseShuffling() || holdRingShown) {
            pollTimeoutMs = 0;
        } else if (video_anim_isAmbientActive()) {
            pollTimeoutMs = video_anim_ambientWaitMs();
            if ((startPowerPressed || isMenuPressed || startHoldPressed) && pollTimeoutMs > 50) {
                pollTimeoutMs = 50;
            }
        } else if (startPowerPressed || isMenuPressed || startHoldPressed) {
            pollTimeoutMs = 50;
        } else if (displayEnabled) {
            pollTimeoutMs = 100;
        } else {
            pollTimeoutMs = 500;
        }
        if (parentComboStartMs != 0 && pollTimeoutMs > 50) {
            pollTimeoutMs = 50;
        }
        if (volHoldDir != 0) {
            unsigned long nowMs = time_monotonicMs();
            int remMs = (volHoldNextMs > nowMs) ? (int) (volHoldNextMs - nowMs) : 1;
            if (remMs < 1) remMs = 1;
            if (remMs > 50) remMs = 50;
            if (pollTimeoutMs > remMs) {
                pollTimeoutMs = remMs;
            }
        }
        HalKeyEvent ev;
        if (hal_input_poll(pollTimeoutMs, &ev)) {
            if (ev.action == HAL_KEY_QUIT) {
                goto exit_loop;
            }
            if (ev.action == HAL_KEY_PRESSED) {
                if (ev.button == HAL_BTN_L1) {
                    l1Held = true;
                } else if (ev.button == HAL_BTN_R1) {
                    r1Held = true;
                }
            } else if (ev.action == HAL_KEY_RELEASED) {
                if (ev.button == HAL_BTN_L1) {
                    l1Held = false;
                    parentComboStartMs = 0;
                } else if (ev.button == HAL_BTN_R1) {
                    r1Held = false;
                    parentComboStartMs = 0;
                } else if (ev.button == HAL_BTN_MENU) {
                    parentComboStartMs = 0;
                }
            }

            if (parent_menu_isOpen()) {
                if (ev.action == HAL_KEY_RELEASED && ev.button == HAL_BTN_MENU) {
                    isMenuPressed = false;
                    menuPreventDefault = false;
                }
                if (!l1Held && !r1Held && !isMenuPressed) {
                    parentComboTriggered = false;
                }
                autosleep_keepAwake();
                if (parent_menu_handleKey(&ev)) {
                    forceRefreshScreen = true;
                    if (ev.action == HAL_KEY_PRESSED) {
                        parentDismissSwallowBtn = ev.button;
                    }
                }
            } else if (ev.action == HAL_KEY_RELEASED &&
                       parentDismissSwallowBtn != HAL_BTN_NONE &&
                       ev.button == parentDismissSwallowBtn) {
                parentDismissSwallowBtn = HAL_BTN_NONE;
                if (ev.button == HAL_BTN_MENU) {
                    isMenuPressed = false;
                    menuPreventDefault = false;
                }
                if (!l1Held && !r1Held && !isMenuPressed) {
                    parentComboTriggered = false;
                }
            } else switch (ev.action) {
                case HAL_KEY_PRESSED:
                    parentDismissSwallowBtn = HAL_BTN_NONE;
                    switch (ev.button) {
                        case HAL_BTN_MENU:
                            isMenuPressed = true;
                            volHoldDir = 0;
                            forceRefreshScreen = applock_startTimer() || forceRefreshScreen;
                            if (applock_isLocked()) {
                                menuPreventDefault = true;
                            }
                            break;
                        case HAL_BTN_POWER:
                            if (!applock_isLocked()) {
                                startPowerPressedTime = get_time();
                                startPowerPressed = true;
                            }
                            break;
                        case HAL_BTN_START:
                        case HAL_BTN_SELECT:
                            if (!applock_isLocked() && app_canClearCurrentSave()) {
                                startHoldPressedMs = time_monotonicMs();
                                startHoldPressed = true;
                                startHoldTriggered = false;
                            }
                            break;
                        case HAL_BTN_VOLUME_UP:
                        case HAL_BTN_VOLUME_DOWN: {
                            if (applock_isLocked()) {
                                if (hal_display_isEnabled()) {
                                    video_anim_triggerLockWiggle();
                                    hal_haptics_tap();
                                }
                                break;
                            }
                            autosleep_keepAwake();
                            video_anim_cancelFadeToBlack();
                            video_anim_touchActivity();
                            app_onUserActivity();
                            int dir = (ev.button == HAL_BTN_VOLUME_UP) ? 1 : -1;
                            if (isMenuPressed) {
                                forceRefreshScreen = (dir > 0 ? app_brightness_up() : app_brightness_down()) || forceRefreshScreen;
                                applock_stopTimer();
                                menuPreventDefault = true;
                                volHoldBrightness = true;
                            } else {
                                forceRefreshScreen = (dir > 0 ? app_volume_up() : app_volume_down()) || forceRefreshScreen;
                                volHoldBrightness = false;
                            }
                            volHoldDir = dir;
                            volHoldNextMs = time_monotonicMs() + VOL_HOLD_INITIAL_MS;
                            break;
                        }
                        case HAL_BTN_L2:
                        case HAL_BTN_R2:
                            if (!applock_isLocked() && isMenuPressed) {
                                autosleep_keepAwake();
                                video_anim_cancelFadeToBlack();
                                video_anim_touchActivity();
                                app_onUserActivity();
                                forceRefreshScreen = (ev.button == HAL_BTN_R2 ? app_brightness_up() : app_brightness_down()) || forceRefreshScreen;
                                applock_stopTimer();
                                menuPreventDefault = true;
                            }
                            break;
                        default:
                            break;
                    }
                    if (l1Held && r1Held && isMenuPressed && !parent_menu_isOpen()) {
                        if (parentComboStartMs == 0) {
                            parentComboStartMs = time_monotonicMs();
                            applock_stopTimer();
                            menuPreventDefault = true;
                        }
                    }
                    break;

                case HAL_KEY_RELEASED:
                    if (ev.button == HAL_BTN_VOLUME_UP && volHoldDir > 0) {
                        volHoldDir = 0;
                    } else if (ev.button == HAL_BTN_VOLUME_DOWN && volHoldDir < 0) {
                        volHoldDir = 0;
                    }
                    if (applock_isLocked()) {
                        if (ev.button == HAL_BTN_MENU) {
                            isMenuPressed = false;
                            menuPreventDefault = false;
                            volHoldDir = 0;
                            forceRefreshScreen = applock_stopTimer() || forceRefreshScreen;
                        } else if (ev.button != HAL_BTN_VOLUME_UP && ev.button != HAL_BTN_VOLUME_DOWN && hal_display_isEnabled()) {
                            video_anim_triggerLockWiggle();
                            hal_haptics_tap();
                        }
                        if (!l1Held && !r1Held && !isMenuPressed) {
                            parentComboTriggered = false;
                        }
                        break;
                    }
                    if (ev.button == HAL_BTN_VOLUME_UP || ev.button == HAL_BTN_VOLUME_DOWN) {
                        break;
                    }
                    autosleep_keepAwake();
                    video_anim_cancelFadeToBlack();
                    video_anim_touchActivity();
                    app_onUserActivity();
                    switch (ev.button) {
                        case HAL_BTN_POWER:
                            startPowerPressed = false;
                            break;
                        case HAL_BTN_MENU:
                            if (!menuPreventDefault) {
                                app_menu();
                            }
                            isMenuPressed = false;
                            menuPreventDefault = false;
                            volHoldDir = 0;
                            forceRefreshScreen = applock_stopTimer() || forceRefreshScreen;
                            break;
                        case HAL_BTN_LEFT:
                            if (time_wait()) app_previous();
                            break;
                        case HAL_BTN_RIGHT:
                            if (time_wait()) app_next();
                            break;
                        case HAL_BTN_UP:
                            if (time_wait()) app_up();
                            break;
                        case HAL_BTN_DOWN:
                            if (time_wait()) app_down();
                            break;
                        case HAL_BTN_START:
                        case HAL_BTN_SELECT: {
                            bool wasTriggered = startHoldTriggered;
                            startHoldPressed = false;
                            startHoldTriggered = false;
                            if (!wasTriggered && time_wait()) {
                                app_pause();
                            }
                            break;
                        }
                        case HAL_BTN_A:
                        case HAL_BTN_B:
                            if (!isMenuPressed && time_wait()) app_ok();
                            break;
                        case HAL_BTN_Y:
                        case HAL_BTN_X:
                            if (!isMenuPressed && time_wait()) app_home();
                            break;
                        default:
                            break;
                    }

                    if (isMenuPressed) {
                        switch (ev.button) {
                            case HAL_BTN_A:
                                app_toggleFavorite();
                                applock_stopTimer();
                                menuPreventDefault = true;
                                break;
                            case HAL_BTN_B:
                                app_jumpNextFavorite();
                                applock_stopTimer();
                                menuPreventDefault = true;
                                break;
                            case HAL_BTN_Y:
                                app_jumpNextInProgress();
                                applock_stopTimer();
                                menuPreventDefault = true;
                                break;
                            case HAL_BTN_X:
                                app_surprise();
                                applock_stopTimer();
                                menuPreventDefault = true;
                                break;
                            default:
                                break;
                        }
                    } else {
                        switch (ev.button) {
                            case HAL_BTN_L1:
                                if (!r1Held && !parentComboTriggered && time_wait()) app_prevShelf();
                                break;
                            case HAL_BTN_R1:
                                if (!l1Held && !parentComboTriggered && time_wait()) app_nextShelf();
                                break;
                            case HAL_BTN_L2:
                                if (time_wait()) app_prevPage();
                                break;
                            case HAL_BTN_R2:
                                if (time_wait()) app_nextPage();
                                break;
                            default:
                                break;
                        }
                    }
                    if (!l1Held && !r1Held && !isMenuPressed) {
                        parentComboTriggered = false;
                    }
                    break;

                default:
                    break;
            }
        }

        if (forceRefreshScreen && !parent_menu_isOpen()) {
            app_forceRefreshScreen();
        }
    }

exit_loop:
    hal_input_quit();
    power_telemetry_shutdown();
    audio_startShutdownFade(250);
    video_displayGoodnight(isCriticalBatteryExit);
    stories_shutdown();
    app_save();
    video_audio_quit();
    hal_hw_shutdown();
    return EXIT_SUCCESS;
}
