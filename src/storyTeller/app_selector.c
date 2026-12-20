#include "app_selector.h"
#include "app_parameters.h"
#include "app_state.h"
#include "hal_hw.h"
#include "hal_paths.h"
#include "mp3_reader.h"
#include "music_player.h"
#include "sdl_helper.h"
#include "stories_reader.h"

#include "utils/json.h"

static bool appOpened = false;
static int appIndex = APP_STORIES;

static void app_refreshScreen(void) {
    if (appIndex < APP_STORIES) {
        appIndex = APP_MUSIC;
    } else if (appIndex > APP_MUSIC) {
        appIndex = APP_STORIES;
    }
    switch (appIndex) {
        case APP_STORIES:
            video_displayImage(video_systemResDir(), "selectStories.png");
            break;
        case APP_NIGHTMODE:
            video_displayImage(video_systemResDir(), "selectNightMode.png");
            break;
        case APP_MUSIC:
            video_displayImage(video_systemResDir(), "selectMusic.png");
            break;
    }
}

void app_forceRefreshScreen(void) {
    if (appOpened) {
        switch (appIndex) {
            case APP_STORIES:
            case APP_NIGHTMODE:
                stories_forceRefreshScreen();
                break;
            case APP_MUSIC:
                musicplayer_forceRefreshScreen();
                break;
        }
    } else if (hal_display_isEnabled()) {
        // Launcher surface is already rendered on appSurface; refresh HUD only without wiping/reloading!
        video_refreshHud();
    } else {
        hal_display_setScreen(true);
        app_refreshScreen();
    }
}

static void app_openSelected(bool isBoot) {
    appOpened = true;
    if (isBoot) {
        video_anim_prepareTransition(UI_TRANS_CROSSFADE, 260);
    } else {
        video_anim_prepareTransition(UI_TRANS_PUSH, 240);
    }
    switch (appIndex) {
        case APP_STORIES:
            stories_init();
            break;
        case APP_NIGHTMODE:
            stories_initNightMode();
            break;
        case APP_MUSIC:
            musicplayer_init();
            break;
    }
}

void app_previous(void) {
    if (appOpened) {
        switch (appIndex) {
            case APP_STORIES:
            case APP_NIGHTMODE:
                stories_previous();
                break;
            case APP_MUSIC:
                musicplayer_previous();
                break;
        }
    } else {
        appIndex--;
        if (appIndex == APP_NIGHTMODE && parameters_getStoryDisableNightMode()) {
            appIndex--;
        }
        video_anim_prepareTransition(UI_TRANS_SLIDE_RIGHT, 220);
        app_refreshScreen();
    }
}

void app_next(void) {
    if (appOpened) {
        switch (appIndex) {
            case APP_STORIES:
            case APP_NIGHTMODE:
                stories_next();
                break;
            case APP_MUSIC:
                musicplayer_next();
                break;
        }
    } else {
        appIndex++;
        if (appIndex == APP_NIGHTMODE && parameters_getStoryDisableNightMode()) {
            appIndex++;
        }
        video_anim_prepareTransition(UI_TRANS_SLIDE_LEFT, 220);
        app_refreshScreen();
    }
}

void app_up(void) {
    if (appOpened) {
        switch (appIndex) {
            case APP_STORIES:
            case APP_NIGHTMODE:
                stories_up();
                break;
            case APP_MUSIC:
                musicplayer_up();
                break;
        }
    } else {
        app_previous();
    }
}

void app_down(void) {
    if (appOpened) {
        switch (appIndex) {
            case APP_STORIES:
            case APP_NIGHTMODE:
                stories_down();
                break;
            case APP_MUSIC:
                musicplayer_down();
                break;
        }
    } else {
        app_next();
    }
}

void app_ok(void) {
    if (appOpened) {
        switch (appIndex) {
            case APP_STORIES:
            case APP_NIGHTMODE:
                stories_ok();
                break;
            case APP_MUSIC:
                musicplayer_ok();
                break;
        }
    } else {
        app_openSelected(false);
    }
}

void app_pause(void) {
    if (!appOpened) return;
    switch (appIndex) {
        case APP_STORIES:
        case APP_NIGHTMODE:
            stories_pause();
            break;
        case APP_MUSIC:
            musicplayer_pause();
            break;
    }
}

void app_menu(void) {
    if (!appOpened) return;
    switch (appIndex) {
        case APP_STORIES:
        case APP_NIGHTMODE:
            stories_menu();
            break;
        case APP_MUSIC:
            musicplayer_menu();
            break;
    }
}

void app_home(void) {
    if (!appOpened) return;
    switch (appIndex) {
        case APP_STORIES:
        case APP_NIGHTMODE:
            if (stories_home()) {
                appOpened = false;
                video_anim_prepareTransition(UI_TRANS_POP, 240);
                app_refreshScreen();
            }
            break;
        case APP_MUSIC:
            if (musicplayer_home()) {
                appOpened = false;
                video_anim_prepareTransition(UI_TRANS_POP, 240);
                app_refreshScreen();
            }
            break;
    }
}

void app_update(void) {
    if (!appOpened) return;
    switch (appIndex) {
        case APP_STORIES:
        case APP_NIGHTMODE:
            stories_update();
            break;
        case APP_MUSIC:
            musicplayer_update();
            break;
    }
}

void app_save(void) {
    if (!appOpened) return;
    switch (appIndex) {
        case APP_STORIES:
        case APP_NIGHTMODE:
            stories_save();
            break;
        case APP_MUSIC:
            musicplayer_save();
            break;
    }
}

void app_prevCategory(void) {
    if (!appOpened) return;
    if (appIndex == APP_STORIES || appIndex == APP_NIGHTMODE) {
        stories_jumpCategory(-1);
    } else if (appIndex == APP_MUSIC) {
        musicplayer_jumpAlbum(-1);
    }
}

void app_nextCategory(void) {
    if (!appOpened) return;
    if (appIndex == APP_STORIES || appIndex == APP_NIGHTMODE) {
        stories_jumpCategory(1);
    } else if (appIndex == APP_MUSIC) {
        musicplayer_jumpAlbum(1);
    }
}

void app_prevPage(void) {
    if (!appOpened) return;
    if (appIndex == APP_STORIES || appIndex == APP_NIGHTMODE) {
        stories_jumpPage(-1);
    } else if (appIndex == APP_MUSIC) {
        musicplayer_jumpPage(-1);
    }
}

void app_nextPage(void) {
    if (!appOpened) return;
    if (appIndex == APP_STORIES || appIndex == APP_NIGHTMODE) {
        stories_jumpPage(1);
    } else if (appIndex == APP_MUSIC) {
        musicplayer_jumpPage(1);
    }
}

bool app_canClearCurrentSave(void) {
    return appOpened && appIndex == APP_STORIES && stories_canClearCurrentSave();
}

bool app_getClearSaveRingPos(int *outX, int *outY) {
    if (!app_canClearCurrentSave()) return false;
    return stories_getClearSaveRingPos(outX, outY);
}

void app_clearCurrentSave(void) {
    if (app_canClearCurrentSave()) {
        stories_clearCurrentSave();
    }
}

void app_onUserActivity(void) {
    if (!appOpened || !audio_isSleepFadeActive()) return;
    audio_cancelSleepFade();
    if (appIndex == APP_STORIES || appIndex == APP_NIGHTMODE) {
        stories_sleepTimer_arm();
    } else if (appIndex == APP_MUSIC) {
        musicplayer_sleepTimer_arm();
    }
}

void app_pauseIfPlaying(void) {
    if (appOpened && audio_isPlaying() && !audio_isPaused()) {
        app_pause();
    }
}

void app_surprise(void) {
    if (appOpened && (appIndex == APP_STORIES || appIndex == APP_NIGHTMODE)) {
        stories_pickRandom();
    }
}

bool app_isSurpriseShuffling(void) {
    return appOpened && (appIndex == APP_STORIES || appIndex == APP_NIGHTMODE) && stories_isSurpriseShuffling();
}

void app_toggleFavorite(void) {
    if (appOpened && (appIndex == APP_STORIES || appIndex == APP_NIGHTMODE)) {
        stories_toggleFavorite();
    }
}

void app_jumpNextFavorite(void) {
    if (appOpened && (appIndex == APP_STORIES || appIndex == APP_NIGHTMODE)) {
        stories_jumpNextFavorite();
    }
}

void app_jumpNextInProgress(void) {
    if (appOpened && appIndex == APP_STORIES) {
        stories_jumpNextInProgress();
    }
}

void app_prevShelf(void) {
    if (appOpened && (appIndex == APP_STORIES || appIndex == APP_NIGHTMODE)) {
        stories_prevShelf();
    }
}

void app_nextShelf(void) {
    if (appOpened && (appIndex == APP_STORIES || appIndex == APP_NIGHTMODE)) {
        stories_nextShelf();
    }
}

void app_init(void) {
    char savePath[512];
    hal_path(savePath, sizeof(savePath), "Saves/.session");
    cJSON *savedState = json_load(savePath);
    bool hasSaved = savedState != NULL && json_getInt(savedState, "app", &appIndex);
    if (savedState != NULL) {
        cJSON_Delete(savedState);
    }
    if (hasSaved) {
        app_openSelected(true);
    } else if (parameters_getAutoOpenStories()) {
        appIndex = APP_STORIES;
        app_openSelected(true);
    } else {
        video_anim_prepareTransition(UI_TRANS_CROSSFADE, 260);
        app_refreshScreen();
    }
}
