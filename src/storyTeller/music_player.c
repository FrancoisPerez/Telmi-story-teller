#include "music_player.h"
#include "app_parameters.h"
#include "app_state.h"
#include "hal_hw.h"
#include "hal_paths.h"
#include "mp3_reader.h"
#include "music_meta.h"
#include "sdl_helper.h"
#include "time_util.h"

#include <dirent.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "utils/json.h"
#include "utils/str.h"

#define MUSICPLAYER_MODE_PLAYER 0
#define MUSICPLAYER_MODE_ALBUM 1

#define MUSICPLAYER_REPEAT_ALL 0
#define MUSICPLAYER_REPEAT_SHUFFLE 1
#define MUSICPLAYER_REPEAT_ALBUM 2
#define MUSICPLAYER_REPEAT_TITLE 3

static int musicPlayerMode = MUSICPLAYER_MODE_PLAYER;
static char **musicPlayerTracksList = NULL;
static int musicPlayerTracksCount = 0;
static int musicPlayerTrackIndex = 0;
static double musicPlayerTrackPosition = 0.0;
static int *musicPlayerAlbumsIndex = NULL;
static int musicPlayerAlbumsCount = 0;
static int musicPlayerAlbumIndex = 0;
static int musicPlayerRepeatMode = MUSICPLAYER_REPEAT_ALL;
static int musicPlayerDrawInterfaceTime = -1;
static long int musicPlayerScreenUpdateTime = 0;
static long int musicPlayerLastActivity = 0;
static long int musicPlayerSleepTimerEnd = 0;
static long int musicPlayerLastCheckpoint = 0;

// Cached static player backdrop (rebuilt only on track/repeat/duration change, not every 1s tick!).
static SDL_Surface *musicBackdropCache = NULL;
static int musicBackdropTrackIndex = -1;
static int musicBackdropRepeatMode = -1;
static int musicBackdropDuration = -2;

// Cached 9-album page surface + focus-glide tracking
static SDL_Surface *albumPageCache = NULL;
static int albumPageCachePage = -1;
static int lastDisplayedAlbumIndex = -1;
static int lastDisplayedAlbumPage = -1;

static UiRect musicplayer_albumTileRect(int idx) {
    int pos = idx % 9;
    if (pos < 0) pos += 9;
    UiRect r = {51 + (pos % 3) * 205, 28 + (pos / 3) * 148, 128, 128};
    return r;
}

static void (*callback_musicplayer_autoplay)(void) = NULL;

static int musicplayer_cmpAlpha(const void *a, const void *b) {
    return strcmp(*(const char *const *) a, *(const char *const *) b);
}

static void musicplayer_dirPath(char *out, size_t size) {
    hal_path(out, size, "Music/");
}

static void musicplayer_statePath(char *out, size_t size) {
    hal_path(out, size, "Saves/.music_state");
}

static void musicplayer_appSavePath(char *out, size_t size) {
    hal_path(out, size, "Saves/.session");
}

void musicplayer_sleepTimer_arm(void) {
    int minutes = parameters_getMusicSleepTimerMinutes();
    musicPlayerSleepTimerEnd = (minutes > 0) ? (get_time() + (long int) minutes * 60L) : 0;
}

static void musicplayer_sleepTimer_clear(void) {
    musicPlayerSleepTimerEnd = 0;
    audio_cancelSleepFade();
}

static bool musicplayer_sleepTimer_check(void) {
    if (audio_isSleepFadeCompleted()) {
        musicplayer_sleepTimer_clear();
        autosleep_forceSleep();
        return true;
    }
    if (musicPlayerSleepTimerEnd > 0 && !audio_isSleepFadeActive() && get_time() >= musicPlayerSleepTimerEnd) {
        audio_startSleepFade(parameters_getSleepFadeSeconds());
    }
    return false;
}

static void musicplayer_saveState(void) {
    char path[512];
    musicplayer_statePath(path, sizeof(path));
    hal_fileSave(path, "{\"repeatMode\":%d}", musicPlayerRepeatMode);
}

static void musicplayer_loadState(void) {
    if (parameters_getMusicDisableRepeatModes()) {
        musicPlayerRepeatMode = MUSICPLAYER_REPEAT_ALL;
        return;
    }
    char path[512];
    musicplayer_statePath(path, sizeof(path));
    cJSON *state = json_load(path);
    if (state == NULL) {
        return;
    }
    int mode = MUSICPLAYER_REPEAT_ALL;
    if (json_getInt(state, "repeatMode", &mode) &&
        mode >= MUSICPLAYER_REPEAT_ALL &&
        mode <= MUSICPLAYER_REPEAT_TITLE) {
        musicPlayerRepeatMode = mode;
    }
    cJSON_Delete(state);
}

static void musicplayer_saveSession(void) {
    char path[512];
    musicplayer_appSavePath(path, sizeof(path));
    hal_fileSave(
        path,
        "{\"app\":%d, \"musicIndex\":%d, \"musicPosition\":%lf}",
        2, // APP_MUSIC
        musicPlayerTrackIndex,
        audio_getPosition()
    );
    musicPlayerLastCheckpoint = get_time();
}

static void musicplayer_clearSessionFile(void) {
    char path[512];
    musicplayer_appSavePath(path, sizeof(path));
    remove(path);
}

static void musicplayer_checkpointPlayback(bool force) {
    if (musicPlayerTracksCount == 0 || !audio_isPlaying()) return;
    long int now = get_time();
    if (!force && (now - musicPlayerLastCheckpoint) < 60) return;
    musicplayer_saveSession();
}

static void musicplayer_loadSession(void) {
    char path[512];
    musicplayer_appSavePath(path, sizeof(path));
    cJSON *savedState = json_load(path);
    int a = -1;
    if (savedState != NULL && json_getInt(savedState, "app", &a) && a == 2) {
        json_getInt(savedState, "musicIndex", &musicPlayerTrackIndex);
        json_getDouble(savedState, "musicPosition", &musicPlayerTrackPosition);
        remove(path);
    }
    if (savedState != NULL) {
        cJSON_Delete(savedState);
    }
}

static void musicplayer_autosleep_unlock(void) {
    autosleep_unlock(parameters_getScreenOnInactivityTime(), parameters_getScreenOffInactivityTime());
}

static void musicplayer_autosleep_lock(void) {
    autosleep_unlock(parameters_getMusicInactivityTime(), parameters_getMusicInactivityTime());
}

static void musicplayer_drawSideMusic(const char *musicDir, int index, int top) {
    int mIndex = musicPlayerTrackIndex + index;
    if (mIndex < 0) {
        mIndex = musicPlayerTracksCount + mIndex;
    } else if (mIndex >= musicPlayerTracksCount) {
        mIndex = mIndex - musicPlayerTracksCount;
    }
    if (mIndex < 0 || mIndex >= musicPlayerTracksCount) {
        return;
    }

    char fileImageName[STR_MAX], writeTitle[STR_MAX], writeArtist[STR_MAX];
    music_meta_parseTrack(
        musicPlayerTracksList[mIndex],
        writeTitle, sizeof(writeTitle),
        writeArtist, sizeof(writeArtist),
        fileImageName, sizeof(fileImageName)
    );

    video_screenAddRoundedCard(musicDir, fileImageName, 55, top + 9, 64, 64, 6);
    video_screenWriteFontEllipsis(writeTitle, fontBold20, colorWhite60, 150, top + 17, SDL_ALIGN_LEFT, 455);
    if (writeArtist[0] != '\0') {
        video_screenWriteFontEllipsis(writeArtist, fontRegular16, colorWhite60, 150, top + 43, SDL_ALIGN_LEFT, 455);
    }
}

static void musicplayer_rebuildBackdrop(int musicDuration) {
    char musicDir[512];
    musicplayer_dirPath(musicDir, sizeof(musicDir));

    char fileImageName[STR_MAX], writeTitle[STR_MAX], writeArtist[STR_MAX], writeDuration[32];
    music_meta_parseTrack(
        musicPlayerTracksList[musicPlayerTrackIndex],
        writeTitle, sizeof(writeTitle),
        writeArtist, sizeof(writeArtist),
        fileImageName, sizeof(fileImageName)
    );
    if (musicDuration > 0) {
        snprintf(writeDuration, sizeof(writeDuration), "%i:%02i", musicDuration / 60, musicDuration % 60);
    } else {
        strcpy(writeDuration, "-:--");
    }

    video_screenBlack();
    video_screenAddImage(video_systemResDir(), "musicPlayer.png", 0, 0, 640);
    video_screenAddRoundedCard(musicDir, fileImageName, 24, 176, 128, 128, 10);
    video_screenWriteFontEllipsis(writeTitle, fontBold24, colorWhite, 185, 190, SDL_ALIGN_LEFT, 425);
    if (writeArtist[0] != '\0') {
        video_screenWriteFontEllipsis(writeArtist, fontRegular20, colorWhite, 185, 222, SDL_ALIGN_LEFT, 425);
    }
    video_screenWriteFont(writeDuration, fontRegular18, colorWhite, 605, 275, SDL_ALIGN_RIGHT);
    if (!parameters_getMusicDisableRepeatModes()) {
        char imageRepeatMode[64];
        snprintf(imageRepeatMode, sizeof(imageRepeatMode), "musicPlayerRepeatMode%i.png", musicPlayerRepeatMode);
        video_screenAddImage(video_systemResDir(), imageRepeatMode, 332, 274, 128);
    }
    musicplayer_drawSideMusic(musicDir, -2, 0);
    musicplayer_drawSideMusic(musicDir, -1, 83);
    musicplayer_drawSideMusic(musicDir, 1, 314);
    musicplayer_drawSideMusic(musicDir, 2, 397);

    if (musicBackdropCache == NULL) {
        musicBackdropCache = video_createAppSnapshot();
    }
    video_captureAppSurface(musicBackdropCache);
    musicBackdropTrackIndex = musicPlayerTrackIndex;
    musicBackdropRepeatMode = musicPlayerRepeatMode;
    musicBackdropDuration = musicDuration;
}

static void musicplayer_interfaceplayer_drawInterface(bool forceDraw) {
    int musicPosition = (int) audio_getPosition();
    if (!forceDraw && musicPosition == musicPlayerDrawInterfaceTime) {
        return;
    }
    musicPlayerDrawInterfaceTime = musicPosition;

    int musicDuration = (int) audio_getDuration();
    if (musicBackdropCache == NULL ||
        musicBackdropTrackIndex != musicPlayerTrackIndex ||
        musicBackdropRepeatMode != musicPlayerRepeatMode ||
        musicBackdropDuration != musicDuration) {
        musicplayer_rebuildBackdrop(musicDuration);
    }

    // Fast dirty-region update: restore cached backdrop, only repaint dynamic bar + clock + sleep badge!
    video_anim_setAmbientGlow(false);
    video_anim_focusCancel();
    video_restoreAppSurface(musicBackdropCache);
    if (musicDuration > 0) {
        int barW = (int) ((double) musicPosition * 422.0 / (double) musicDuration);
        if (barW < 0) barW = 0;
        if (barW > 422) barW = 422;
        video_drawPillBar(185, 258, barW, 12, 255, 186, 0);
    }
    char writeTime[32];
    snprintf(writeTime, sizeof(writeTime), "%i:%02i", musicPosition / 60, musicPosition % 60);
    video_screenWriteFont(writeTime, fontRegular18, colorWhite, 185, 275, SDL_ALIGN_LEFT);
    video_anim_setAmbientEq(!audio_isPaused() && audio_isPlaying(), 255, 279, 14);

    if (musicPlayerSleepTimerEnd > 0) {
        char strSleep[32];
        long int remSec = musicPlayerSleepTimerEnd - get_time();
        if (remSec <= 0) {
            strcpy(strSleep, "ZZZ <1m");
        } else {
            long int remMin = (remSec + 59) / 60;
            snprintf(strSleep, sizeof(strSleep), "ZZZ %ldm", remMin);
        }
        video_screenWriteFont(strSleep, fontRegular16, colorOrange, 515, 2, SDL_ALIGN_RIGHT);
    }
    video_applyToVideo();
}

static void musicplayer_interfacealbum_drawAlbum(const char *musicDir, int baseIndex, int pos) {
    int albumIndex = baseIndex + pos;
    if (albumIndex >= musicPlayerAlbumsCount) {
        return;
    }
    int mIndex = musicPlayerAlbumsIndex[albumIndex];
    char fileImageName[STR_MAX], unusedTitle[STR_MAX], unusedArtist[STR_MAX];
    music_meta_parseTrack(
        musicPlayerTracksList[mIndex],
        unusedTitle, sizeof(unusedTitle),
        unusedArtist, sizeof(unusedArtist),
        fileImageName, sizeof(fileImageName)
    );

    int x = 51 + (pos % 3) * 205;
    int y = 28 + (pos / 3) * 148;
    video_screenAddRoundedCard(musicDir, fileImageName, x, y, 128, 128, 10);
}

static void musicplayer_interfacealbum_draw(void) {
    if (musicPlayerAlbumsCount <= 0) {
        return;
    }
    if (musicPlayerAlbumIndex >= musicPlayerAlbumsCount) {
        musicPlayerAlbumIndex = 0;
    } else if (musicPlayerAlbumIndex < 0) {
        musicPlayerAlbumIndex = musicPlayerAlbumsCount - 1;
    }

    char musicDir[512];
    musicplayer_dirPath(musicDir, sizeof(musicDir));

    int page = musicPlayerAlbumIndex / 9;
    int totalPages = (musicPlayerAlbumsCount + 8) / 9;
    int baseIndex = page * 9;

    if (albumPageCache == NULL || albumPageCachePage != page) {
        video_screenAddImage(video_systemResDir(), "musicPlayerAlbums.png", 0, 0, 640);
        for (int p = 0; p < 9; ++p) {
            musicplayer_interfacealbum_drawAlbum(musicDir, baseIndex, p);
        }
        if (albumPageCache == NULL) {
            albumPageCache = video_createAppSnapshot();
        }
        video_captureAppSurface(albumPageCache);
        albumPageCachePage = page;
    }

    video_restoreAppSurface(albumPageCache);
    video_drawPageDots(page, totalPages, 320, 465);
    char writePage[32];
    snprintf(writePage, sizeof(writePage), "%i / %i", musicPlayerAlbumIndex + 1, musicPlayerAlbumsCount);
    video_screenWriteFont(writePage, fontRegular16, colorWhite60, 590, 456, SDL_ALIGN_RIGHT);

    UiRect curRect = musicplayer_albumTileRect(musicPlayerAlbumIndex);
    video_anim_setFocusBackdropFromApp();
    video_anim_captureFocusCard(curRect.x, curRect.y, curRect.w, curRect.h);
    video_anim_setAmbientEq(false, 0, 0, 0);
    video_anim_setAmbientGlow(true);

    if (lastDisplayedAlbumPage == page && lastDisplayedAlbumIndex >= 0 && lastDisplayedAlbumIndex != musicPlayerAlbumIndex) {
        UiRect prevRect = musicplayer_albumTileRect(lastDisplayedAlbumIndex);
        video_anim_focusGlide(prevRect.x, prevRect.y, curRect.x, curRect.y, curRect.w, curRect.h);
    } else {
        video_anim_focusLandLift(curRect.x, curRect.y, curRect.w, curRect.h);
    }
    video_anim_drawRestingFocusCard(curRect.x, curRect.y, curRect.w, curRect.h);
    lastDisplayedAlbumIndex = musicPlayerAlbumIndex;
    lastDisplayedAlbumPage = page;
    video_applyToVideo();
}

static int musicplayer_getCurrentAlbumIndex(void) {
    int index = musicPlayerAlbumsCount - 1;
    for (int i = 1; i < musicPlayerAlbumsCount; i++) {
        if (musicPlayerTrackIndex < musicPlayerAlbumsIndex[i]) {
            index = i - 1;
            break;
        }
    }
    return index < 0 ? 0 : index;
}

static void musicplayer_screenUpdate(bool forceDraw) {
    if (!hal_display_isEnabled() || musicPlayerTracksList == NULL) {
        return;
    }
    if (video_anim_isFadingToBlack()) {
        return;
    }
    long int ts = get_time();
    if (musicPlayerScreenUpdateTime != ts) {
        musicPlayerScreenUpdateTime = ts;
        bool enableScreen = applock_isLockRecentlyChanged() || applock_isUnlocking() || app_volume_isShowed() || app_brightness_isShowed();
        long int inactivityTime = ts - musicPlayerLastActivity;
        if (inactivityTime > 10 && !enableScreen) {
            video_anim_startFadeToBlack(350, NULL);
            return;
        }
    }
    if (musicPlayerMode == MUSICPLAYER_MODE_PLAYER) {
        musicplayer_interfaceplayer_drawInterface(forceDraw);
    }
}

static bool musicplayer_callCallback(void) {
    if (callback_musicplayer_autoplay != NULL && audio_isFinished()) {
        callback_musicplayer_autoplay();
        return true;
    }
    return false;
}

void musicplayer_update(void) {
    if (musicplayer_sleepTimer_check()) {
        return;
    }
    if (!musicplayer_callCallback()) {
        musicplayer_screenUpdate(false);
    }
    if (audio_isPlaying() && !audio_isPaused()) {
        musicplayer_checkpointPlayback(false);
    }
}

static void musicplayer_screenActivate(void) {
    video_anim_cancelFadeToBlack();
    musicPlayerLastActivity = get_time();
    hal_display_setScreen(true);
}

static void musicplayer_setMode(int mode) {
    musicPlayerMode = mode;
    if (musicPlayerMode == MUSICPLAYER_MODE_PLAYER) {
        musicplayer_screenUpdate(true);
    } else {
        musicPlayerAlbumIndex = musicplayer_getCurrentAlbumIndex();
        musicplayer_interfacealbum_draw();
    }
}

static void musicplayer_load(void) {
    if (musicPlayerTracksCount == 0) {
        video_displayImage(video_systemResDir(), "noMusic.png");
        return;
    }
    if (musicPlayerTrackIndex < 0) {
        musicPlayerTrackIndex = musicPlayerTracksCount - 1;
    } else if (musicPlayerTrackIndex >= musicPlayerTracksCount) {
        musicPlayerTrackIndex = 0;
    }

    bool paused = audio_isPlaying() && audio_isPaused();
    char musicDir[512];
    musicplayer_dirPath(musicDir, sizeof(musicDir));
    audio_play(musicDir, musicPlayerTracksList[musicPlayerTrackIndex], musicPlayerTrackPosition, true);
    if (paused) {
        audio_pause();
    }
    musicplayer_checkpointPlayback(true);
    musicplayer_screenUpdate(true);
}

static void musicplayer_changeSong(int direction) {
    if (musicPlayerTracksCount <= 1) {
        video_anim_triggerScreenBounce(direction > 0 ? -1 : 1);
        hal_haptics_tap();
        return;
    }
    // Vertical slide matches the Music Player's vertical track list!
    video_anim_prepareTransition(direction > 0 ? UI_TRANS_SLIDE_UP : UI_TRANS_SLIDE_DOWN, 220);
    musicPlayerTrackPosition = 0.0;
    musicPlayerTrackIndex += direction;
    musicplayer_load();
}

static void musicplayer_nextSong(void) {
    musicPlayerTrackPosition = 0.0;
    switch (musicPlayerRepeatMode) {
        case MUSICPLAYER_REPEAT_ALL:
            musicPlayerTrackIndex++;
            break;
        case MUSICPLAYER_REPEAT_SHUFFLE:
            if (musicPlayerTracksCount > 1) {
                musicPlayerTrackIndex = rand() % musicPlayerTracksCount;
            }
            break;
        case MUSICPLAYER_REPEAT_ALBUM: {
            int currentAlbumIndex = musicplayer_getCurrentAlbumIndex();
            int nextAlbumIndex = currentAlbumIndex + 1;
            int minIndex = musicPlayerAlbumsIndex[currentAlbumIndex];
            int maxIndex = nextAlbumIndex >= musicPlayerAlbumsCount ? musicPlayerTracksCount : musicPlayerAlbumsIndex[nextAlbumIndex];
            musicPlayerTrackIndex++;
            if (musicPlayerTrackIndex >= maxIndex) {
                musicPlayerTrackIndex = minIndex;
            }
            break;
        }
        case MUSICPLAYER_REPEAT_TITLE:
            break;
    }
    musicplayer_load();
}

static void musicplayer_changeAlbum(int direction) {
    if (musicPlayerAlbumsCount <= 1) {
        video_anim_triggerScreenBounce(direction > 0 ? -1 : 1);
        hal_haptics_tap();
        return;
    }
    int oldPage = musicPlayerAlbumIndex / 9;
    int nextIdx = musicPlayerAlbumIndex + direction;
    if (nextIdx >= musicPlayerAlbumsCount) nextIdx = 0;
    else if (nextIdx < 0) nextIdx = musicPlayerAlbumsCount - 1;
    int newPage = nextIdx / 9;
    if (newPage != oldPage) {
        video_anim_prepareTransition(direction > 0 ? UI_TRANS_SLIDE_LEFT : UI_TRANS_SLIDE_RIGHT, 240);
        lastDisplayedAlbumPage = -1;
    }
    musicPlayerAlbumIndex = nextIdx;
    musicplayer_interfacealbum_draw();
}

void musicplayer_up(void) {
    if (musicPlayerTracksCount == 0) return;
    musicplayer_screenActivate();
    if (musicPlayerMode == MUSICPLAYER_MODE_PLAYER) {
        musicplayer_changeSong(-1);
    } else {
        musicplayer_changeAlbum(-3);
    }
}

void musicplayer_down(void) {
    if (musicPlayerTracksCount == 0) return;
    musicplayer_screenActivate();
    if (musicPlayerMode == MUSICPLAYER_MODE_PLAYER) {
        if (musicPlayerTracksCount <= 1) {
            video_anim_triggerScreenBounce(-1);
            hal_haptics_tap();
            return;
        }
        video_anim_prepareTransition(UI_TRANS_SLIDE_UP, 220);
        musicplayer_nextSong();
    } else {
        musicplayer_changeAlbum(3);
    }
}

static void musicplayer_rewind(int deltaSec) {
    double curPos = audio_getPosition();
    if (deltaSec < 0 && curPos <= 0.5) {
        video_anim_triggerScreenBounce(1);
        hal_haptics_tap();
        return;
    }
    double musicDuration = audio_getDuration();
    musicPlayerTrackPosition = curPos + (double) deltaSec;
    if (musicPlayerTrackPosition < 0.0) {
        musicPlayerTrackPosition = 0.0;
    } else if (musicDuration > 0.0 && musicPlayerTrackPosition >= musicDuration) {
        if (callback_musicplayer_autoplay != NULL) {
            callback_musicplayer_autoplay();
        }
        return;
    }
    audio_setPosition(musicPlayerTrackPosition);
    musicplayer_checkpointPlayback(true);
    musicplayer_interfaceplayer_drawInterface(true);
}

void musicplayer_next(void) {
    if (musicPlayerTracksCount == 0) return;
    musicplayer_screenActivate();
    if (musicPlayerMode == MUSICPLAYER_MODE_PLAYER) {
        int step = time_adaptiveSeekStep(1);
        musicplayer_rewind(step);
        char pill[24];
        snprintf(pill, sizeof(pill), "+%ds >>", step);
        video_anim_showToast(pill, 750);
    } else {
        musicplayer_changeAlbum(1);
    }
}

void musicplayer_previous(void) {
    if (musicPlayerTracksCount == 0) return;
    musicplayer_screenActivate();
    if (musicPlayerMode == MUSICPLAYER_MODE_PLAYER) {
        int step = time_adaptiveSeekStep(-1);
        musicplayer_rewind(step);
        char pill[24];
        snprintf(pill, sizeof(pill), "<< -%ds", -step);
        video_anim_showToast(pill, 750);
    } else {
        musicplayer_changeAlbum(-1);
    }
}

void musicplayer_ok(void) {
    if (musicPlayerTracksCount == 0) return;
    if (!hal_display_isEnabled()) {
        musicplayer_screenActivate();
        return;
    }
    if (musicPlayerMode == MUSICPLAYER_MODE_PLAYER) {
        if (!parameters_getMusicDisableRepeatModes()) {
            musicPlayerRepeatMode++;
            if (musicPlayerRepeatMode > MUSICPLAYER_REPEAT_TITLE) {
                musicPlayerRepeatMode = MUSICPLAYER_REPEAT_ALL;
            }
            musicplayer_saveState();
            musicplayer_interfaceplayer_drawInterface(true);
        }
    } else {
        UiRect hero = musicplayer_albumTileRect(musicPlayerAlbumIndex);
        video_anim_prepareZoom(UI_TRANS_ZOOM_IN, hero, 250);
        lastDisplayedAlbumPage = -1;
        musicPlayerMode = MUSICPLAYER_MODE_PLAYER;
        musicPlayerTrackPosition = 0.0;
        musicPlayerTrackIndex = musicPlayerAlbumsIndex[musicPlayerAlbumIndex];
        musicplayer_load();
    }
}

void musicplayer_jumpAlbum(int direction) {
    if (musicPlayerTracksCount == 0) return;
    musicplayer_screenActivate();
    if (musicPlayerAlbumsCount <= 1) {
        video_anim_triggerScreenBounce(direction > 0 ? -1 : 1);
        hal_haptics_tap();
        return;
    }
    if (musicPlayerMode == MUSICPLAYER_MODE_PLAYER) {
        int curAlbum = musicplayer_getCurrentAlbumIndex();
        int nextAlbum = (curAlbum + direction + musicPlayerAlbumsCount) % musicPlayerAlbumsCount;
        video_anim_prepareTransition(direction > 0 ? UI_TRANS_SLIDE_LEFT : UI_TRANS_SLIDE_RIGHT, 240);
        musicPlayerTrackPosition = 0.0;
        musicPlayerTrackIndex = musicPlayerAlbumsIndex[nextAlbum];
        musicplayer_load();
    } else {
        musicplayer_changeAlbum(direction);
    }
}

void musicplayer_jumpPage(int direction) {
    if (musicPlayerTracksCount == 0) return;
    musicplayer_screenActivate();
    if (musicPlayerMode == MUSICPLAYER_MODE_ALBUM) {
        int totalPages = (musicPlayerAlbumsCount + 8) / 9;
        if (totalPages <= 1) {
            video_anim_triggerScreenBounce(direction > 0 ? -1 : 1);
            hal_haptics_tap();
            return;
        }
        int curPage = musicPlayerAlbumIndex / 9;
        int nextPage = (curPage + direction + totalPages) % totalPages;
        video_anim_prepareTransition(direction > 0 ? UI_TRANS_SLIDE_LEFT : UI_TRANS_SLIDE_RIGHT, 240);
        lastDisplayedAlbumPage = -1;
        musicPlayerAlbumIndex = nextPage * 9;
        musicplayer_interfacealbum_draw();
    } else {
        musicplayer_jumpAlbum(direction);
    }
}

void musicplayer_pause(void) {
    if (musicPlayerTracksCount == 0) return;
    musicplayer_screenActivate();
    if (audio_isPlaying()) {
        if (audio_isPaused()) {
            audio_resume();
            musicplayer_autosleep_lock();
        } else {
            audio_pause();
            musicPlayerTrackPosition = audio_getPosition();
            musicplayer_autosleep_unlock();
            musicplayer_checkpointPlayback(true);
        }
    }
}

bool musicplayer_home(void) {
    if (musicPlayerTracksCount == 0) {
        musicplayer_sleepTimer_clear();
        return true;
    }
    if (musicPlayerMode == MUSICPLAYER_MODE_PLAYER) {
        if (audio_isPlaying() && !audio_isPaused()) {
            musicPlayerTrackPosition = audio_getPosition();
        }
        musicplayer_sleepTimer_clear();
        musicplayer_clearSessionFile();
        audio_free_music();
        return true;
    }
    musicplayer_screenActivate();
    UiRect hero = musicplayer_albumTileRect(musicPlayerAlbumIndex);
    video_anim_prepareZoom(UI_TRANS_ZOOM_IN, hero, 250);
    lastDisplayedAlbumPage = -1;
    musicplayer_setMode(MUSICPLAYER_MODE_PLAYER);
    return false;
}

void musicplayer_forceRefreshScreen(void) {
    bool enableScreen = applock_isLockRecentlyChanged() || applock_isUnlocking() || app_volume_isShowed() || app_brightness_isShowed();
    if (!hal_display_isEnabled() && enableScreen) {
        hal_display_setScreen(true);
        musicplayer_setMode(musicPlayerMode);
        return;
    }
    video_refreshHud();
}

void musicplayer_menu(void) {
    if (musicPlayerTracksCount == 0) return;
    musicplayer_screenActivate();
    if (musicPlayerMode == MUSICPLAYER_MODE_PLAYER) {
        int targetAlbum = musicplayer_getCurrentAlbumIndex();
        UiRect hero = musicplayer_albumTileRect(targetAlbum);
        video_anim_prepareZoom(UI_TRANS_ZOOM_OUT, hero, 250);
        lastDisplayedAlbumPage = -1;
        musicplayer_setMode(MUSICPLAYER_MODE_ALBUM);
    } else {
        UiRect hero = musicplayer_albumTileRect(musicPlayerAlbumIndex);
        video_anim_prepareZoom(UI_TRANS_ZOOM_IN, hero, 250);
        lastDisplayedAlbumPage = -1;
        musicplayer_setMode(MUSICPLAYER_MODE_PLAYER);
    }
}

void musicplayer_save(void) {
    if (musicPlayerTracksCount == 0) return;
    if (audio_isPlaying() && !audio_isPaused()) {
        audio_pauseImmediate();
    }
    musicplayer_sleepTimer_clear();
    musicplayer_saveState();
    musicplayer_saveSession();
}

void musicplayer_init(void) {
    musicplayer_autosleep_lock();
    musicplayer_screenActivate();
    musicplayer_sleepTimer_arm();

    if (musicPlayerTracksList != NULL) {
        musicplayer_load();
        return;
    }

    video_displayImage(video_systemResDir(), "loadingMusic.png");
    callback_musicplayer_autoplay = &musicplayer_nextSong;

    char musicDir[512];
    musicplayer_dirPath(musicDir, sizeof(musicDir));

    musicPlayerTracksCount = 0;
    DIR *d = opendir(musicDir);
    if (d == NULL) {
        musicplayer_load();
        return;
    }
    struct dirent *dir;
    while ((dir = readdir(d)) != NULL) {
        if ((dir->d_type == DT_REG || dir->d_type == DT_UNKNOWN) && music_meta_isMp3File(dir->d_name)) {
            musicPlayerTracksCount++;
        }
    }
    if (musicPlayerTracksCount == 0) {
        closedir(d);
        musicplayer_load();
        return;
    }

    musicPlayerTracksList = (char **) malloc((size_t) musicPlayerTracksCount * sizeof(char *));
    int i = 0;
    rewinddir(d);
    while ((dir = readdir(d)) != NULL && i < musicPlayerTracksCount) {
        if ((dir->d_type == DT_REG || dir->d_type == DT_UNKNOWN) && music_meta_isMp3File(dir->d_name)) {
            musicPlayerTracksList[i] = (char *) malloc(STR_MAX);
            snprintf(musicPlayerTracksList[i], STR_MAX, "%s", dir->d_name);
            i++;
        }
    }
    closedir(d);
    musicPlayerTracksCount = i;

    qsort(musicPlayerTracksList, (size_t) musicPlayerTracksCount, sizeof(char *), musicplayer_cmpAlpha);

    char lastAlbum[STR_MAX] = {'\0'};
    musicPlayerAlbumsCount = 0;
    for (i = 0; i < musicPlayerTracksCount; i++) {
        if (music_meta_isNewAlbum(musicPlayerTracksList[i], lastAlbum, sizeof(lastAlbum))) {
            musicPlayerAlbumsCount++;
        }
    }
    musicPlayerAlbumsIndex = (int *) malloc(sizeof(int) * (size_t) musicPlayerAlbumsCount);
    lastAlbum[0] = '\0';
    int j = 0;
    for (i = 0; i < musicPlayerTracksCount; i++) {
        if (music_meta_isNewAlbum(musicPlayerTracksList[i], lastAlbum, sizeof(lastAlbum))) {
            musicPlayerAlbumsIndex[j++] = i;
        }
    }

    musicplayer_loadState();
    musicplayer_loadSession();
    video_anim_prepareTransition(UI_TRANS_CROSSFADE, 220);
    musicplayer_load();
}
