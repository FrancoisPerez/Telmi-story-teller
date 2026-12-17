#include "stories_reader.h"
#include "app_parameters.h"
#include "app_state.h"
#include "atomic_file.h"
#include "hal_hw.h"
#include "hal_paths.h"
#include "mp3_reader.h"
#include "nodes_index.h"
#include "sdl_helper.h"
#include "thumb_cache.h"
#include "time_util.h"

#include <dirent.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include "SDL2/SDL_image.h"
#include "utils/file.h"
#include "utils/json.h"
#include "utils/str.h"

#define STORIES_DISPLAY_MODE_SINGLE 0
#define STORIES_DISPLAY_MODE_TILES 1

#define STR_DIRNAME 128
#define MAX_STORIES_NIGHT_MODE 16
#define TITLE_AUDIO_DEBOUNCE_MS 180UL

// Consolidated StorySession state (replaces scattered static globals).
typedef struct {
    cJSON *storyJson;
    StoryNodeIndex nodeIndex;
    char stageKey[STR_MAX];
    char actionKey[STR_MAX];
    int actionOptionIndex;
    int actionOptionsCount;
    double time;
    bool autoplay;
    bool okAction;
    bool screenEnabled;
    bool showTimeline;
    int drawTimelineTime;
    long int screenUpdateTime;
    long int screenEnableEndTime;
    bool hasInventory;
    int *inventoryCount;
    int inventoryCountLength;
    long lastPlayingTime;
    int playingTime;
    int volumeOffset;
    int volumeBaseline; // -1 => baseline not captured
    long int sleepTimerEnd;
    bool sleepPendingEnd;
    bool autoNextPending;
    long int autoNextTriggerTime;
} StorySession;

static StorySession session;

static int storiesDiplayMode = STORIES_DISPLAY_MODE_SINGLE;
static bool storiesNightModeEnabled = false;
static bool storiesNightModePlaying = false;
static int storiesNightModeIndex = 0;
static char storiesNightModePlaylist[MAX_STORIES_NIGHT_MODE][STR_MAX * 3];
static char storiesNightModeCurrentAudio[STR_MAX * 3] = "";

static char **storiesList = NULL;
static bool *storiesHasSaveList = NULL;
static bool *storiesFavoriteList = NULL;
static int storiesCount = 0;
static int storyIndex = 0;
static int *storiesCategoryStarts = NULL;
static int storiesCategoryCount = 0;

// Background pre-scan state
static pthread_t preloadThread;
static bool preloadStarted = false;
static bool preloadJoined = false;
static bool libraryIndexed = false;
static char preloadCacheDir[512] = "";

// Background Page N+1 thumbnail pre-warming worker (pure disk cache, zero SDL renderer access)
static pthread_t prewarmThread;
static pthread_mutex_t prewarmMutex = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t prewarmCond = PTHREAD_COND_INITIALIZER;
static bool prewarmStarted = false;
static bool prewarmQuit = false;
static bool prewarmHasJob = false;
static unsigned int prewarmGen = 0u;
static int prewarmCount = 0;
static int prewarmTargetWidth = 171;
static char prewarmPaths[9][640];
static char prewarmCacheDir[512] = "";
static int lastPrewarmedNextPage = -1;

// 180ms debounced title.mp3 preview
static bool titlePreviewPending = false;
static unsigned long titlePreviewDueMs = 0;

// Playful 480ms "Surprise Me!" decelerating 4-cover storybook shuffle
static bool surpriseShuffleActive = false;
static int surpriseShuffleStep = 0;
static int surpriseShuffleFinalIndex = 0;
static unsigned long surpriseShuffleNextMs = 0;
static const unsigned long surpriseShuffleDelaysMs[4] = {70UL, 100UL, 140UL, 170UL};

static void stories_cancelSurpriseShuffle(void) {
    surpriseShuffleActive = false;
}

bool stories_isSurpriseShuffling(void) {
    return surpriseShuffleActive;
}

// Same-page 9-tile cached backing surface (zero 9-tile re-blitting on same-page D-pad moves!)
static SDL_Surface *tilePageCache = NULL;
static int tilePageCachePage = -1;
static bool tilePageCacheNightMode = false;
static int lastDisplayedTileIndex = -1;
static int lastDisplayedTilePage = -1;

static UiRect stories_tileRectForIndex(int idx) {
    int pos = idx % 9;
    if (pos < 0) pos += 9;
    UiRect r = {33 + (pos % 3) * 201, 28 + (pos / 3) * 148, 171, 128};
    return r;
}

static void (*callback_stories_autoplay)(void) = NULL;
static void (*callback_stories_nightMode)(void) = NULL;
static void (*callback_stories_reset)(void) = NULL;
static void (*callback_stories_audio_hook)(void) = NULL;

// Forward declarations
static void stories_reset(void);
static void stories_title_internal(bool immediateAudio);
static void stories_title(void);
static void stories_load(void);
static void stories_ok_internal(void);
static void stories_prewarmPage(int page, int totalPages);

// --- Path helpers ---

static void path_storiesDir(char *out, size_t size) { hal_path(out, size, "Stories/"); }
static void path_savesDir(char *out, size_t size) { hal_path(out, size, "Saves/Stories/"); }
static void path_volumesDir(char *out, size_t size) { hal_path(out, size, "Saves/Stories/.volumes/"); }
static void path_lastFile(char *out, size_t size) { hal_path(out, size, "Saves/Stories/.last"); }
static void path_favoritesFile(char *out, size_t size) { hal_path(out, size, "Saves/Stories/.favorites"); }
static void path_nightModeFile(char *out, size_t size) { hal_path(out, size, "Saves/Stories/.nightmode_playlist"); }
static void path_appSaveFile(char *out, size_t size) { hal_path(out, size, "Saves/.session"); }

static int stories_cmpAlpha(const void *a, const void *b) {
    return strcmp(*(const char *const *) a, *(const char *const *) b);
}

static void stories_invalidateTileCache(void) {
    tilePageCachePage = -1;
}

static void stories_cancelTitlePreview(void) {
    titlePreviewPending = false;
}

static int stories_getStoryIndex(const char *name) {
    if (storiesCount <= 0 || storiesList == NULL || name == NULL) {
        return -1;
    }
    int min = 0, max = storiesCount;
    while (true) {
        int diff = max - min;
        int j = diff / 2 + min;
        int cmp = strcmp(name, storiesList[j]);
        if (cmp == 0) {
            return j;
        } else if (diff <= 1) {
            return -1;
        }
        if (cmp < 0) {
            max = j;
        } else {
            min = j;
        }
    }
}

static void stories_autosleep_unlock(void) {
    autosleep_unlock(parameters_getScreenOnInactivityTime(), parameters_getScreenOffInactivityTime());
}

static void stories_initPlayingTime(void) {
    session.playingTime = 0;
    session.lastPlayingTime = get_time();
}

static int stories_getPlayingTime(void) {
    long now = get_time();
    session.playingTime += (int) (now - session.lastPlayingTime);
    session.lastPlayingTime = now;
    return session.playingTime;
}

// --- Categories ---

static void stories_extractCategory(const char *dirName, char *out, size_t outSize) {
    if (outSize == 0) return;
    out[0] = '\0';
    if (dirName == NULL || dirName[0] == '\0' || dirName[0] == '_') return;
    const char *sep = strchr(dirName, '_');
    if (sep == NULL) return;
    size_t len = (size_t) (sep - dirName);
    if (len >= outSize) len = outSize - 1;
    memcpy(out, dirName, len);
    out[len] = '\0';
}

static void stories_buildCategories(void) {
    free(storiesCategoryStarts);
    storiesCategoryStarts = NULL;
    storiesCategoryCount = 0;
    if (storiesCount <= 0) return;

    storiesCategoryStarts = (int *) malloc((size_t) storiesCount * sizeof(int));
    if (storiesCategoryStarts == NULL) return;

    char lastCat[STR_DIRNAME] = {'\0'};
    char curCat[STR_DIRNAME] = {'\0'};
    for (int i = 0; i < storiesCount; ++i) {
        stories_extractCategory(storiesList[i], curCat, sizeof(curCat));
        if (i == 0 || strcmp(curCat, lastCat) != 0) {
            storiesCategoryStarts[storiesCategoryCount++] = i;
            strcpy(lastCat, curCat);
        }
    }
}

static int stories_getCurrentCategoryIndex(void) {
    if (storiesCategoryCount <= 0) return 0;
    int catIdx = storiesCategoryCount - 1;
    for (int i = 1; i < storiesCategoryCount; ++i) {
        if (storyIndex < storiesCategoryStarts[i]) {
            catIdx = i - 1;
            break;
        }
    }
    return catIdx;
}

// --- Per-story volume offsets ---

static void stories_volumeOffset_path(char *out, size_t size) {
    char dir[512];
    path_volumesDir(dir, sizeof(dir));
    snprintf(out, size, "%s%s", dir, storiesList[storyIndex]);
}

static int stories_volumeOffset_clamp(int v) {
    int cap = parameters_getAudioVolumeMax();
    if (v > cap) return cap;
    if (v < 0) return 0;
    return v;
}

static void stories_volumeOffset_load(void) {
    session.volumeOffset = 0;
    if (storiesCount == 0) return;
    char path[640];
    stories_volumeOffset_path(path, sizeof(path));
    cJSON *json = json_load(path);
    if (json != NULL) {
        json_getInt(json, "offset", &session.volumeOffset);
        cJSON_Delete(json);
    }
}

static void stories_volumeOffset_save(void) {
    if (storiesCount == 0) return;
    char path[640];
    stories_volumeOffset_path(path, sizeof(path));
    if (session.volumeOffset == 0) {
        remove(path);
        return;
    }
    hal_fileSave(path, "{\"offset\":%d}", session.volumeOffset);
}

static void stories_volumeOffset_applyFresh(void) {
    session.volumeBaseline = hal_settings_getVolume();
    int target = stories_volumeOffset_clamp(session.volumeBaseline + session.volumeOffset);
    hal_settings_setVolume(target, true);
}

static void stories_volumeOffset_applyResume(void) {
    int inferred = hal_settings_getVolume() - session.volumeOffset;
    if (inferred < 0) inferred = 0;
    session.volumeBaseline = inferred;
    app_volume_enforceCap();
}

static void stories_volumeOffset_track(void) {
    if (session.volumeBaseline < 0) return;
    int newOffset = hal_settings_getVolume() - session.volumeBaseline;
    if (newOffset != session.volumeOffset) {
        session.volumeOffset = newOffset;
    }
}

static void stories_volumeOffset_restore(void) {
    if (session.volumeBaseline < 0) return;
    stories_volumeOffset_save();
    hal_settings_setVolume(stories_volumeOffset_clamp(session.volumeBaseline), true);
    session.volumeBaseline = -1;
    session.volumeOffset = 0;
}

// --- Sleep timer ---

void stories_sleepTimer_arm(void) {
    int minutes = parameters_getStorySleepTimerMinutes();
    session.sleepPendingEnd = false;
    session.sleepTimerEnd = (minutes > 0) ? (get_time() + (long int) minutes * 60L) : 0;
}

static void stories_sleepTimer_clear(void) {
    session.sleepTimerEnd = 0;
    session.sleepPendingEnd = false;
    audio_cancelSleepFade();
}

static bool stories_sleepTimer_check(void) {
    if (audio_isSleepFadeCompleted()) {
        stories_sleepTimer_clear();
        autosleep_forceSleep();
        return true;
    }
    if (session.sleepTimerEnd > 0 && !session.sleepPendingEnd && !audio_isSleepFadeActive() && get_time() >= session.sleepTimerEnd) {
        bool inEpisode = (session.autoplay || storiesNightModePlaying) && audio_isPlaying() && !audio_isPaused();
        if (parameters_getSleepTimerFinishEpisode() && inEpisode) {
            session.sleepPendingEnd = true;
        } else {
            audio_startSleepFade(parameters_getSleepFadeSeconds());
        }
    }
    return false;
}

// --- Last selected & favorites ---

static void stories_saveLastSelected(void) {
    if (storiesCount == 0 || storiesList == NULL || storyIndex < 0 || storyIndex >= storiesCount) return;
    char path[512];
    path_lastFile(path, sizeof(path));
    hal_fileSave(path, "{\"storyPath\":\"%s\"}", storiesList[storyIndex]);
}

static void stories_loadLastSelected(void) {
    if (storiesCount == 0 || storiesList == NULL) return;
    char path[512];
    path_lastFile(path, sizeof(path));
    cJSON *json = json_load(path);
    if (json == NULL) return;
    char lastPath[STR_MAX] = "";
    if (json_getString(json, "storyPath", lastPath)) {
        int idx = stories_getStoryIndex(lastPath);
        if (idx >= 0) storyIndex = idx;
    }
    cJSON_Delete(json);
}

static void stories_loadFavorites(void) {
    if (storiesCount == 0 || storiesFavoriteList == NULL) return;
    for (int i = 0; i < storiesCount; ++i) storiesFavoriteList[i] = false;
    char path[512];
    path_favoritesFile(path, sizeof(path));
    FILE *fp = fopen(path, "r");
    if (fp == NULL) return;
    char line[STR_MAX];
    while (fgets(line, sizeof(line), fp) != NULL) {
        size_t len = strlen(line);
        while (len > 0 && (line[len - 1] == '\n' || line[len - 1] == '\r')) line[--len] = '\0';
        if (len == 0) continue;
        int idx = stories_getStoryIndex(line);
        if (idx >= 0) storiesFavoriteList[idx] = true;
    }
    fclose(fp);
}

static void stories_saveFavorites(void) {
    if (storiesCount == 0 || storiesFavoriteList == NULL || storiesList == NULL) return;
    char path[512];
    path_favoritesFile(path, sizeof(path));

    size_t totalLen = 0;
    for (int i = 0; i < storiesCount; ++i) {
        if (storiesFavoriteList[i]) {
            totalLen += strlen(storiesList[i]) + 1u;
        }
    }
    char *buf = (char *) malloc(totalLen + 1u);
    if (buf == NULL) return;
    size_t pos = 0;
    for (int i = 0; i < storiesCount; ++i) {
        if (storiesFavoriteList[i]) {
            size_t len = strlen(storiesList[i]);
            memcpy(buf + pos, storiesList[i], len);
            pos += len;
            buf[pos++] = '\n';
        }
    }
    buf[pos] = '\0';
    atomic_write_bytes(path, buf, pos);
    free(buf);
}

static void stories_drawStarBadge(int bx, int by) {
    video_drawRectangle(bx, by, 22, 22, 37, 16, 58);
    video_drawRectangle(bx + 10, by + 3, 2, 16, 255, 181, 0);
    video_drawRectangle(bx + 9, by + 6, 4, 10, 255, 181, 0);
    video_drawRectangle(bx + 4, by + 8, 14, 3, 255, 181, 0);
    video_drawRectangle(bx + 6, by + 11, 10, 3, 255, 181, 0);
    video_drawRectangle(bx + 6, by + 14, 4, 4, 255, 181, 0);
    video_drawRectangle(bx + 12, by + 14, 4, 4, 255, 181, 0);
}

// --- Session save/load ---

static void stories_saveSession(const char *jsonPath) {
    if (storiesNightModeEnabled) {
        if (storiesNightModePlaying) {
            hal_fileSave(
                jsonPath,
                "{\"app\":%d, \"nightMode\":true, \"playlist\":[\"%s\",\"%s\",\"%s\",\"%s\",\"%s\",\"%s\",\"%s\",\"%s\",\"%s\",\"%s\",\"%s\",\"%s\",\"%s\",\"%s\",\"%s\",\"%s\"], \"storyIndex\":%d, \"storyTime\":%lf}",
                0,
                storiesNightModePlaylist[0], storiesNightModePlaylist[1], storiesNightModePlaylist[2], storiesNightModePlaylist[3],
                storiesNightModePlaylist[4], storiesNightModePlaylist[5], storiesNightModePlaylist[6], storiesNightModePlaylist[7],
                storiesNightModePlaylist[8], storiesNightModePlaylist[9], storiesNightModePlaylist[10], storiesNightModePlaylist[11],
                storiesNightModePlaylist[12], storiesNightModePlaylist[13], storiesNightModePlaylist[14], storiesNightModePlaylist[15],
                storiesNightModeIndex,
                session.time
            );
        }
    } else {
        char jsonInventory[STR_MAX * 2] = "";
        if (session.hasInventory && session.inventoryCount != NULL) {
            for (int i = 0; i < session.inventoryCountLength; ++i) {
                char tmp[16];
                snprintf(tmp, sizeof(tmp), i == 0 ? "%d" : ",%d", session.inventoryCount[i]);
                strcat(jsonInventory, tmp);
            }
        }
        hal_fileSave(
            jsonPath,
            "{\"app\":%d, \"storyPath\":\"%s\", \"storyActionKey\":\"%s\", \"storyActionOptionIndex\":%d, \"storyTime\":%lf, \"storyPlayingTime\":%d, \"inventory\":[%s]}",
            0,
            storiesList[storyIndex],
            session.actionKey,
            session.actionOptionIndex,
            session.time,
            stories_getPlayingTime(),
            jsonInventory
        );
    }
}

static bool stories_loadJsonSession(const char *pathJson) {
    session.actionKey[0] = '\0';
    session.actionOptionIndex = 0;
    session.time = 0.0;
    stories_initPlayingTime();

    cJSON *savedState = json_load(pathJson);
    if (savedState == NULL) return false;

    int a = -1;
    bool b = false;
    if (json_getInt(savedState, "app", &a) && a == 0) {
        if (json_getBool(savedState, "nightMode", &b) && b) {
            storiesNightModeEnabled = true;
            cJSON *playlistArray = cJSON_GetObjectItem(savedState, "playlist");
            if (playlistArray != NULL && cJSON_IsArray(playlistArray)) {
                int arrSize = cJSON_GetArraySize(playlistArray);
                for (int i = 0; i < MAX_STORIES_NIGHT_MODE && i < arrSize; ++i) {
                    const char *s = cJSON_GetStringValue(cJSON_GetArrayItem(playlistArray, i));
                    if (s != NULL) {
                        snprintf(storiesNightModePlaylist[i], sizeof(storiesNightModePlaylist[i]), "%s", s);
                    }
                }
            }
            json_getInt(savedState, "storyIndex", &storiesNightModeIndex);
        } else {
            char storyPath[STR_MAX] = "";
            if (!json_getString(savedState, "storyPath", storyPath)) {
                cJSON_Delete(savedState);
                return false;
            }
            storyIndex = stories_getStoryIndex(storyPath);
            if (storyIndex == -1) {
                storyIndex = 0;
                cJSON_Delete(savedState);
                return false;
            }
            json_getString(savedState, "storyActionKey", session.actionKey);
            json_getInt(savedState, "storyActionOptionIndex", &session.actionOptionIndex);
            json_getInt(savedState, "storyPlayingTime", &session.playingTime);

            free(session.inventoryCount);
            session.inventoryCount = NULL;
            session.inventoryCountLength = -1;

            cJSON *inventoryState = cJSON_GetObjectItem(savedState, "inventory");
            if (inventoryState != NULL && cJSON_IsArray(inventoryState) && cJSON_GetArraySize(inventoryState) > 0) {
                session.inventoryCountLength = cJSON_GetArraySize(inventoryState);
                session.inventoryCount = (int *) malloc((size_t) session.inventoryCountLength * sizeof(int));
                for (int i = 0; i < session.inventoryCountLength; ++i) {
                    session.inventoryCount[i] = (int) cJSON_GetNumberValue(cJSON_GetArrayItem(inventoryState, i));
                }
            }
        }
        json_getDouble(savedState, "storyTime", &session.time);
        int rewindSec = parameters_getStoryResumeRewindSeconds();
        if (rewindSec > 0 && session.time > 0.0) {
            session.time -= (double) rewindSec;
            if (session.time < 0.0) session.time = 0.0;
        }
        cJSON_Delete(savedState);
        return true;
    }
    cJSON_Delete(savedState);
    return false;
}

static bool stories_loadSession(const char *pathJson) {
    bool result = stories_loadJsonSession(pathJson);
    remove(pathJson);
    return result;
}

static void stories_saveCurrentSession(void) {
    if (storiesNightModeEnabled) return;
    char dir[512], jsonPath[640];
    path_savesDir(dir, sizeof(dir));
    snprintf(jsonPath, sizeof(jsonPath), "%s%s", dir, storiesList[storyIndex]);
    storiesHasSaveList[storyIndex] = true;
    stories_invalidateTileCache();
    stories_saveSession(jsonPath);
}

static void stories_loadCurrentSession(void) {
    if (storiesNightModeEnabled || !storiesHasSaveList[storyIndex]) return;
    char dir[512], jsonPath[640];
    path_savesDir(dir, sizeof(dir));
    snprintf(jsonPath, sizeof(jsonPath), "%s%s", dir, storiesList[storyIndex]);
    stories_loadSession(jsonPath);
    storiesHasSaveList[storyIndex] = false;
    stories_invalidateTileCache();
}

// --- Night Mode ---

static int stories_nightMode_count(void) {
    for (int i = 0; i < MAX_STORIES_NIGHT_MODE; ++i) {
        if (storiesNightModePlaylist[i][0] == '\0') return i;
    }
    return MAX_STORIES_NIGHT_MODE;
}

static void stories_nightMode_saveRoutine(void) {
    if (!parameters_getNightModeRememberPlaylist()) return;
    int count = stories_nightMode_count();
    if (count <= 0) return;
    char path[512];
    path_nightModeFile(path, sizeof(path));

    size_t totalLen = 0;
    for (int i = 0; i < count; ++i) {
        totalLen += strlen(storiesNightModePlaylist[i]) + 1u;
    }
    char *buf = (char *) malloc(totalLen + 1u);
    if (buf == NULL) return;
    size_t pos = 0;
    for (int i = 0; i < count; ++i) {
        size_t len = strlen(storiesNightModePlaylist[i]);
        memcpy(buf + pos, storiesNightModePlaylist[i], len);
        pos += len;
        buf[pos++] = '\n';
    }
    buf[pos] = '\0';
    atomic_write_bytes(path, buf, pos);
    free(buf);
}

static void stories_nightMode_loadRoutine(void) {
    if (!parameters_getNightModeRememberPlaylist() || stories_nightMode_count() > 0) return;
    char path[512];
    path_nightModeFile(path, sizeof(path));
    FILE *fp = fopen(path, "r");
    if (fp == NULL) return;
    char line[STR_MAX * 2];
    int idx = 0;
    while (idx < MAX_STORIES_NIGHT_MODE && fgets(line, sizeof(line), fp) != NULL) {
        size_t len = strlen(line);
        while (len > 0 && (line[len - 1] == '\n' || line[len - 1] == '\r')) line[--len] = '\0';
        if (len > 0 && exists(line)) {
            snprintf(storiesNightModePlaylist[idx], sizeof(storiesNightModePlaylist[idx]), "%s", line);
            idx++;
        }
    }
    fclose(fp);
}

static void stories_nightMode_reset(void) {
    storiesNightModeEnabled = false;
    storiesNightModePlaying = false;
    session.showTimeline = false;
    storiesNightModeIndex = 0;
    parameters_setNightModeActive(false);
    audio_setWarmEq(false);
    stories_sleepTimer_clear();
    applock_autoUnlockIfAuto();
    for (int i = 0; i < MAX_STORIES_NIGHT_MODE; ++i) {
        storiesNightModePlaylist[i][0] = '\0';
    }
}

static void stories_nightMode_screenDisplayCount(void) {
    char writePlaylist[16];
    snprintf(writePlaylist, sizeof(writePlaylist), "%i", stories_nightMode_count());
    video_screenAddImage(video_systemResDir(), "storytellerNightModeCounter.png", 33, 2, 64);
    video_screenWriteFont(writePlaylist, fontBold20, colorPurple, 74, 1, SDL_ALIGN_CENTER);
}

static bool stories_nightMode_isFull(void) {
    return storiesNightModePlaylist[MAX_STORIES_NIGHT_MODE - 1][0] != '\0';
}

static bool stories_nightMode_isPlaylistableAudio(void) {
    return storiesNightModeCurrentAudio[0] != '\0';
}

static bool stories_nightMode_addToPlaylist(void) {
    if (stories_nightMode_isFull()) return true;
    strcpy(storiesNightModePlaylist[stories_nightMode_count()], storiesNightModeCurrentAudio);
    hal_haptics_tap();
    return stories_nightMode_isFull();
}

static void stories_nightMode_play(void) {
    callback_stories_audio_hook = callback_stories_nightMode;
    audio_play_path(storiesNightModePlaylist[storiesNightModeIndex], session.time, true);
}

static void stories_nightMode_resume(void) {
    autosleep_lock();
    parameters_setNightModeActive(true);
    audio_setWarmEq(parameters_getNightModeWarmAudio());
    app_volume_enforceCap();
    stories_sleepTimer_arm();

    video_displayBlackScreen();
    hal_display_setScreen(false);
    session.screenEnabled = false;
    storiesNightModePlaying = true;
    session.showTimeline = !parameters_getStoryDisableTimeline();
    storiesNightModeCurrentAudio[0] = '\0';
    stories_nightMode_play();
    if (parameters_getAutoLockDuringPlayback()) {
        applock_autoLockSilent();
    }
}

static void stories_nightMode_start(void) {
    stories_nightMode_saveRoutine();
    session.autoplay = false;
    storiesNightModeIndex = 0;
    session.time = 0.0;
    stories_nightMode_resume();
}

static void stories_nightMode_next(void) {
    if (session.sleepPendingEnd) {
        stories_sleepTimer_clear();
        autosleep_forceSleep();
        return;
    }
    ++storiesNightModeIndex;
    if (stories_nightMode_count() > storiesNightModeIndex) {
        session.time = 0.0;
        stories_nightMode_play();
    } else {
        storiesNightModePlaying = false;
        session.showTimeline = false;
        callback_stories_audio_hook = NULL;
        stories_sleepTimer_clear();
        applock_autoUnlockIfAuto();
        autosleep_unlock(5, 5);
    }
}

// --- Inventory ---

static void stories_inventory_screenDraw(void) {
    if (!session.hasInventory || session.storyJson == NULL || session.inventoryCount == NULL) return;
    int itemsDisplayCount = 0;
    cJSON *inventory = cJSON_GetObjectItem(session.storyJson, "inventory");
    if (inventory == NULL) return;

    for (int i = 0; i < session.inventoryCountLength; ++i) {
        if (session.inventoryCount[i] > 0 &&
            ((int) cJSON_GetNumberValue(cJSON_GetObjectItem(cJSON_GetArrayItem(inventory, i), "display"))) < 2) {
            ++itemsDisplayCount;
        }
    }
    if (itemsDisplayCount == 0) return;

    video_screenAddImage(video_systemResDir(), "storytellerInventoryBg.png", 0, 384, 640);
    if (itemsDisplayCount > 8) itemsDisplayCount = 8;

    int itemWidth = 80;
    int width = itemsDisplayCount * itemWidth;
    int x = 320 + width / 2;
    int y = 400;
    char baseDir[512], storyPath[640];
    path_storiesDir(baseDir, sizeof(baseDir));
    snprintf(storyPath, sizeof(storyPath), "%s%s/images/", baseDir, storiesList[storyIndex]);

    for (int i = 0; i < session.inventoryCountLength; ++i) {
        if (session.inventoryCount[i] <= 0) continue;
        cJSON *item = cJSON_GetArrayItem(inventory, i);
        int display = (int) cJSON_GetNumberValue(cJSON_GetObjectItem(item, "display"));
        if (display == 2) continue;
        int maxNumber = (int) cJSON_GetNumberValue(cJSON_GetObjectItem(item, "maxNumber"));
        int xItem = x - itemsDisplayCount * itemWidth;
        video_screenAddImage(storyPath, cJSON_GetStringValue(cJSON_GetObjectItem(item, "image")), xItem, y, itemWidth);

        if (display == 0 && maxNumber > 1) {
            char strCountItem[32];
            snprintf(strCountItem, sizeof(strCountItem), "%d", session.inventoryCount[i]);
            video_screenWriteFont(strCountItem, fontBold24, colorWhite, xItem + itemWidth - 2, y + itemWidth - 27, SDL_ALIGN_RIGHT);
        } else if (display == 1 && maxNumber > 0) {
            video_drawRectangle(xItem + 4, y + 73, 72, 3, 75, 75, 75);
            video_drawRectangle(xItem + 4, y + 73, session.inventoryCount[i] * 72 / maxNumber, 3, 230, 230, 230);
            video_screenAddImage(video_systemResDir(), "storytellerInventoryBar.png", xItem + 2, y + 71, 76);
        }
        if (--itemsDisplayCount == 0) break;
    }
}

static void stories_inventory_defaultValue(void) {
    cJSON *inventory = cJSON_GetObjectItem(session.storyJson, "inventory");
    for (int i = 0; i < session.inventoryCountLength; ++i) {
        session.inventoryCount[i] = (int) cJSON_GetNumberValue(
            cJSON_GetObjectItem(cJSON_GetArrayItem(inventory, i), "initialNumber")
        );
    }
}

static int stories_inventory_updateGetValue(int type, int number, int itemNumber, int maxNumber) {
    switch (type) {
        case 0: itemNumber += number; break;
        case 1: itemNumber -= number; break;
        case 2: itemNumber = number; break;
        case 3: itemNumber *= number; break;
        case 4: if (number != 0) itemNumber /= number; break;
        case 5: if (number != 0) itemNumber %= number; break;
    }
    if (itemNumber > maxNumber) return maxNumber;
    if (itemNumber < 0) return 0;
    return itemNumber;
}

static int stories_inventory_update_getNumber(cJSON *updateItem) {
    int number = 0;
    if (json_getInt(updateItem, "number", &number)) return number;
    int item = 0;
    if (json_getInt(updateItem, "assignItem", &item)) return session.inventoryCount[item];
    bool playingTime = false;
    if (json_getBool(updateItem, "playingTime", &playingTime) && playingTime) return stories_getPlayingTime();
    return 0;
}

static void stories_inventory_update(cJSON *node) {
    cJSON *inventoryReset = cJSON_GetObjectItem(node, "inventoryReset");
    if (inventoryReset != NULL && cJSON_IsTrue(inventoryReset)) {
        stories_inventory_defaultValue();
    }
    cJSON *inventory = cJSON_GetObjectItem(session.storyJson, "inventory");
    cJSON *updateItems = cJSON_GetObjectItem(node, "items");
    if (updateItems != NULL && cJSON_IsArray(updateItems) && cJSON_GetArraySize(updateItems) > 0) {
        int size = cJSON_GetArraySize(updateItems);
        for (int i = 0; i < size; ++i) {
            cJSON *updateItem = cJSON_GetArrayItem(updateItems, i);
            int index = 0, type = 0;
            json_getInt(updateItem, "item", &index);
            json_getInt(updateItem, "type", &type);
            session.inventoryCount[index] = stories_inventory_updateGetValue(
                type,
                stories_inventory_update_getNumber(updateItem),
                session.inventoryCount[index],
                (int) cJSON_GetNumberValue(cJSON_GetObjectItem(cJSON_GetArrayItem(inventory, index), "maxNumber"))
            );
        }
    }
}

static bool stories_inventory_test(int comparator, int conditionNumber, int itemNumber) {
    switch (comparator) {
        case 0: return itemNumber < conditionNumber;
        case 1: return itemNumber <= conditionNumber;
        case 2: return itemNumber == conditionNumber;
        case 3: return itemNumber > conditionNumber;
        case 4: return itemNumber >= conditionNumber;
        case 5: return itemNumber != conditionNumber;
    }
    return false;
}

static int stories_inventory_testNode_getNumber(cJSON *condition) {
    int number = 0;
    if (json_getInt(condition, "number", &number)) return number;
    int item = 0;
    if (json_getInt(condition, "compareItem", &item)) return session.inventoryCount[item];
    return 0;
}

static bool stories_inventory_testNode(cJSON *node) {
    cJSON *conditions = cJSON_GetObjectItem(node, "conditions");
    if (conditions == NULL || !cJSON_IsArray(conditions) || cJSON_GetArraySize(conditions) == 0) return true;
    int size = cJSON_GetArraySize(conditions);
    for (int i = 0; i < size; ++i) {
        cJSON *condition = cJSON_GetArrayItem(conditions, i);
        int index = 0, comparator = 0;
        json_getInt(condition, "item", &index);
        json_getInt(condition, "comparator", &comparator);
        if (!stories_inventory_test(comparator, stories_inventory_testNode_getNumber(condition), session.inventoryCount[index])) {
            return false;
        }
    }
    return true;
}

// --- Timeline UI ---

static void stories_drawTimeline(bool forceDraw) {
    int storyPosition = (int) audio_getPosition();
    if (!forceDraw && session.drawTimelineTime == storyPosition) return;
    session.drawTimelineTime = storyPosition;
    int storyDuration = (int) audio_getDuration();

    char strCurrent[16], strTotal[16];
    snprintf(strCurrent, sizeof(strCurrent), "%i:%02i", storyPosition / 60, storyPosition % 60);
    if (storyDuration > 0) {
        snprintf(strTotal, sizeof(strTotal), "%i:%02i", storyDuration / 60, storyDuration % 60);
    } else {
        strcpy(strTotal, "-:--");
    }

    video_screenBlack();
    if (storyDuration > 0) {
        int barW = (int) (((double) storyPosition / (double) storyDuration) * 479.0);
        if (barW < 0) barW = 0;
        if (barW > 479) barW = 479;
        video_drawPillBar(80, 217, barW, 19, 255, 186, 0);
    }
    video_screenAddImage(video_systemResDir(), "storytellerStoryPlayer.png", 61, 203, 518);
    bool playingNow = !audio_isPaused() && audio_isPlaying();
    video_screenAddImage(video_systemResDir(), audio_isPaused() ? "storytellerPause.png" : "storytellerPlay.png", 308, 245, 24);
    video_anim_setAmbientGlow(false);
    video_anim_setAmbientEq(playingNow, 342, 249, 16);
    if (session.okAction) {
        video_screenAddImage(video_systemResDir(), "storytellerSkip.png", 270, 300, 101);
    }
    video_screenWriteFont(strCurrent, fontRegular20, colorWhite, 85, 244, SDL_ALIGN_LEFT);
    video_screenWriteFont(strTotal, fontRegular20, colorWhite, 554, 244, SDL_ALIGN_RIGHT);
    if (storiesNightModePlaying) {
        char strCount[16];
        snprintf(strCount, sizeof(strCount), "%i / %i", storiesNightModeIndex + 1, stories_nightMode_count());
        video_screenWriteFont(strCount, fontRegular20, colorWhite, 298, 244, SDL_ALIGN_RIGHT);
    }
    if (session.sleepTimerEnd > 0) {
        char strSleep[32];
        if (session.sleepPendingEnd) {
            strcpy(strSleep, "ZZZ end");
        } else {
            long int remSec = session.sleepTimerEnd - get_time();
            if (remSec <= 0) strcpy(strSleep, "ZZZ <1m");
            else snprintf(strSleep, sizeof(strSleep), "ZZZ %ldm", (remSec + 59) / 60);
        }
        video_screenWriteFont(strSleep, fontRegular16, colorOrange, 515, 2, SDL_ALIGN_RIGHT);
    }
    stories_inventory_screenDraw();
    video_applyToVideo();
}

static void stories_onBedtimeFadeComplete(void) {
    if (parameters_getAutoLockDuringPlayback() && (session.autoplay || storiesNightModePlaying) && !audio_isPaused()) {
        applock_autoLockSilent();
    }
}

static void stories_screenUpdate(void) {
    if (!hal_display_isEnabled() || !session.showTimeline) return;
    if (video_anim_isFadingToBlack()) return;
    long int cTime = get_time();
    if (cTime != session.screenUpdateTime) {
        session.screenUpdateTime = cTime;
        bool isBlackScreen = !applock_isLockRecentlyChanged() && !applock_isUnlocking() && !app_volume_isShowed() && !app_brightness_isShowed();
        if (isBlackScreen && cTime > session.screenEnableEndTime) {
            video_anim_startFadeToBlack(350, stories_onBedtimeFadeComplete);
            return;
        }
    }
    stories_drawTimeline(false);
}

static void stories_showTimeline(void) {
    if (!session.showTimeline) return;
    video_anim_cancelFadeToBlack();
    bool wasDark = !hal_display_isEnabled();
    session.screenEnableEndTime = get_time() + 5;
    hal_display_setScreen(true);
    if (wasDark) {
        video_anim_prepareTransition(UI_TRANS_CROSSFADE, 200);
    }
    stories_drawTimeline(true);
}

// --- O(log N) Indexed Stage / Action Engine ---

static cJSON *stories_getStage(void) {
    return nodes_index_findStage(&session.nodeIndex, session.stageKey);
}

static cJSON *stories_getAction(void) {
    return nodes_index_findAction(&session.nodeIndex, session.actionKey);
}

static void stories_readStage(void) {
    cJSON *stageNode = stories_getStage();
    if (stageNode == NULL) return;

    if (session.hasInventory) {
        stories_inventory_update(stageNode);
    }

    cJSON *controlJson = cJSON_GetObjectItem(stageNode, "control");
    session.autoplay = cJSON_IsTrue(cJSON_GetObjectItem(controlJson, "autoplay"));
    session.okAction = true;
    session.showTimeline = false;
    callback_stories_audio_hook = NULL;

    cJSON *audioJson = cJSON_GetObjectItem(stageNode, "audio");
    bool isAudioDefined = audioJson != NULL && cJSON_IsString(audioJson);

    if (!isAudioDefined && session.autoplay) {
        audio_free_music();
        session.okAction = false;
        session.screenEnabled = false;
        if (storiesNightModeEnabled) storiesNightModeCurrentAudio[0] = '\0';
        callback_stories_autoplay();
        return;
    }

    cJSON *imageJson = cJSON_GetObjectItem(stageNode, "image");
    bool isImageDefined = imageJson != NULL && cJSON_IsString(imageJson);

    char baseDir[512], story_audio_path[640], story_image_path[640];
    path_storiesDir(baseDir, sizeof(baseDir));
    snprintf(story_audio_path, sizeof(story_audio_path), "%s%s/audios/", baseDir, storiesList[storyIndex]);
    snprintf(story_image_path, sizeof(story_image_path), "%s%s/images/", baseDir, storiesList[storyIndex]);

    if (isAudioDefined) {
        audio_play(story_audio_path, cJSON_GetStringValue(audioJson), session.time, !isImageDefined);
        if (session.autoplay) {
            callback_stories_audio_hook = callback_stories_autoplay;
            session.okAction = cJSON_IsTrue(cJSON_GetObjectItem(controlJson, "ok"));
            autosleep_lock();
        } else {
            stories_autosleep_unlock();
        }
    } else {
        audio_free_music();
        stories_autosleep_unlock();
    }

    if (isImageDefined) {
        applock_autoUnlockIfAuto();
        video_anim_cancelFadeToBlack();
        video_anim_setAmbientGlow(false);
        video_anim_setAmbientEq(false, 0, 0, 0);
        video_anim_focusCancel();
        hal_display_setScreen(true);
        session.screenEnabled = true;
        video_screenBlack();
        video_screenAddImage(story_image_path, cJSON_GetStringValue(imageJson), 0, 0, 640);
        if (session.hasInventory) stories_inventory_screenDraw();
        if (storiesNightModeEnabled) {
            storiesNightModeCurrentAudio[0] = '\0';
            stories_nightMode_screenDisplayCount();
        }
        video_applyToVideo();
    } else {
        session.screenEnabled = false;
        if (storiesNightModeEnabled && session.autoplay && !session.okAction) {
            applock_autoUnlockIfAuto();
            video_anim_cancelFadeToBlack();
            video_anim_setAmbientGlow(false);
            video_anim_setAmbientEq(false, 0, 0, 0);
            video_anim_focusCancel();
            snprintf(storiesNightModeCurrentAudio, sizeof(storiesNightModeCurrentAudio), "%s%s", story_audio_path, cJSON_GetStringValue(audioJson));
            hal_display_setScreen(true);
            video_screenBlack();
            video_screenAddImage(video_systemResDir(), "storytellerNightMode.png", 0, 0, 640);
            stories_nightMode_screenDisplayCount();
            video_applyToVideo();
        } else {
            session.showTimeline = !parameters_getStoryDisableTimeline();
            if (!applock_isLockRecentlyChanged() && !applock_isUnlocking() && !app_volume_isShowed() && !app_brightness_isShowed()) {
                video_anim_startFadeToBlack(350, stories_onBedtimeFadeComplete);
            } else {
                video_displayBlackScreen();
            }
            if (storiesNightModeEnabled) storiesNightModeCurrentAudio[0] = '\0';
        }
    }
}

static void stories_readAction(int direction) {
    if (storiesCount == 0) return;
    session.actionOptionIndex += direction;
    if (direction == 0) direction = 1;

    cJSON *nodeAction = stories_getAction();
    if (nodeAction == NULL) return;

    int initialOptionIndex = -1;
    while (true) {
        if (session.actionOptionIndex < 0) session.actionOptionIndex = session.actionOptionsCount - 1;
        else if (session.actionOptionIndex >= session.actionOptionsCount) session.actionOptionIndex = 0;

        if (initialOptionIndex == session.actionOptionIndex) {
            callback_stories_reset();
            return;
        }
        if (initialOptionIndex == -1) initialOptionIndex = session.actionOptionIndex;

        cJSON *option = cJSON_GetArrayItem(nodeAction, session.actionOptionIndex);
        if (option == NULL || (session.hasInventory && !stories_inventory_testNode(option))) {
            session.actionOptionIndex += direction;
            continue;
        }
        json_getString(option, "stage", session.stageKey);
        stories_readStage();
        break;
    }
}

static void stories_loadAction(void) {
    cJSON *nodeAction = stories_getAction();
    if (nodeAction == NULL || !cJSON_IsArray(nodeAction)) {
        callback_stories_reset();
        return;
    }
    session.actionOptionsCount = cJSON_GetArraySize(nodeAction);
    if (session.actionOptionsCount == 0) {
        callback_stories_reset();
        return;
    }
    if (session.actionOptionIndex < 0) {
        if (!session.hasInventory) {
            session.actionOptionIndex = rand() % session.actionOptionsCount;
        } else {
            int *indexes = (int *) malloc((size_t) session.actionOptionsCount * sizeof(int));
            int count = 0;
            for (int i = 0; i < session.actionOptionsCount; ++i) {
                cJSON *opt = cJSON_GetArrayItem(nodeAction, i);
                if (stories_inventory_testNode(opt)) indexes[count++] = i;
            }
            if (count == 0) {
                free(indexes);
                callback_stories_reset();
                return;
            }
            session.actionOptionIndex = indexes[rand() % count];
            free(indexes);
        }
    }
    if (session.actionOptionIndex >= session.actionOptionsCount) {
        session.actionOptionIndex = session.actionOptionsCount - 1;
    }
    stories_readAction(0);
}

static void stories_loadAction_keyIndex(cJSON *transition) {
    session.time = 0.0;
    json_getString(transition, "action", session.actionKey);
    json_getInt(transition, "index", &session.actionOptionIndex);
}

static void stories_load(void) {
    if (storiesCount == 0) return;
    stories_cancelTitlePreview();
    stories_loadCurrentSession();
    stories_saveLastSelected();

    if (!storiesNightModeEnabled && session.volumeBaseline < 0) {
        stories_volumeOffset_load();
        if (session.actionKey[0] == '\0') stories_volumeOffset_applyFresh();
        else stories_volumeOffset_applyResume();
    }
    if (!storiesNightModeEnabled) {
        stories_sleepTimer_arm();
    }

    nodes_index_clear(&session.nodeIndex);
    if (session.storyJson != NULL) {
        cJSON_Delete(session.storyJson);
        session.storyJson = NULL;
    }

    char baseDir[512], story_path[640];
    path_storiesDir(baseDir, sizeof(baseDir));
    snprintf(story_path, sizeof(story_path), "%s%s/nodes.json", baseDir, storiesList[storyIndex]);
    session.storyJson = json_load(story_path);
    if (session.storyJson == NULL) return;

    // Build O(log N) binary-search index once per story open!
    nodes_index_build(&session.nodeIndex, session.storyJson);

    cJSON *inventory = cJSON_GetObjectItem(session.storyJson, "inventory");
    session.hasInventory = inventory != NULL && cJSON_IsArray(inventory) && cJSON_GetArraySize(inventory) > 0;
    if (session.hasInventory) {
        int invSize = cJSON_GetArraySize(inventory);
        if (session.inventoryCount != NULL && session.inventoryCountLength != invSize) {
            free(session.inventoryCount);
            session.inventoryCount = NULL;
            session.inventoryCountLength = -1;
        }
        if (session.inventoryCount == NULL) {
            session.inventoryCountLength = invSize;
            session.inventoryCount = (int *) malloc((size_t) invSize * sizeof(int));
            stories_inventory_defaultValue();
        }
    }

    if (session.actionKey[0] == '\0') {
        stories_initPlayingTime();
        cJSON *startTransition = cJSON_GetObjectItem(session.storyJson, "startAction");
        if (startTransition == NULL) {
            callback_stories_reset();
            return;
        }
        stories_loadAction_keyIndex(startTransition);
    }
    stories_loadAction();
}

// --- Cover & Same-Page Cached Tile Rendering ---

static void stories_title_single(void) {
    video_anim_setAmbientGlow(false);
    video_anim_setAmbientEq(false, 0, 0, 0);
    video_anim_focusCancel();
    char baseDir[512], story_path[640];
    path_storiesDir(baseDir, sizeof(baseDir));
    snprintf(story_path, sizeof(story_path), "%s%s/", baseDir, storiesList[storyIndex]);
    video_drawRectangle(0, 0, 640, 480, 0, 0, 0);
    video_screenAddImage(story_path, "title.png", 0, 0, 640);
    if (!storiesNightModeEnabled && storiesHasSaveList[storyIndex]) {
        video_screenAddImage(video_systemResDir(), "storytellerResumeStory.png", 15, 15, 48);
    }
    if (storiesFavoriteList != NULL && storiesFavoriteList[storyIndex]) {
        stories_drawStarBadge(603, 35);
    }
    video_applyToVideo();
}

static void stories_drawTileContent(const char *baseDir, int sIndex, int pos) {
    if (sIndex >= storiesCount) return;
    int x = 33 + (pos % 3) * 201;
    int y = 28 + (pos / 3) * 148;
    char story_path[640];
    snprintf(story_path, sizeof(story_path), "%s%s/", baseDir, storiesList[sIndex]);
    video_screenAddRoundedCard(story_path, "title.png", x, y, 171, 128, 10);
    if (!storiesNightModeEnabled && storiesHasSaveList[sIndex]) {
        video_screenAddImage(video_systemResDir(), "storytellerResumeStory.png", x + 5, y + 5, 48);
    }
    if (storiesFavoriteList != NULL && storiesFavoriteList[sIndex]) {
        stories_drawStarBadge(x + 171 - 26, y + 4);
    }
}

static void stories_title_tiles(void) {
    int page = storyIndex / 9;
    int totalPages = (storiesCount + 8) / 9;
    int baseIndex = page * 9;
    char baseDir[512];
    path_storiesDir(baseDir, sizeof(baseDir));

    // Rebuild un-highlighted 9-tile page snapshot ONLY when switching pages or badges changed!
    if (tilePageCache == NULL || tilePageCachePage != page || tilePageCacheNightMode != storiesNightModeEnabled) {
        video_screenAddImage(video_systemResDir(), "storiesTiles.png", 0, 0, 640);
        for (int p = 0; p < 9; ++p) {
            stories_drawTileContent(baseDir, baseIndex + p, p);
        }
        if (tilePageCache == NULL) {
            tilePageCache = video_createAppSnapshot();
        }
        video_captureAppSurface(tilePageCache);
        tilePageCachePage = page;
        tilePageCacheNightMode = storiesNightModeEnabled;
    }

    // Fast same-page update: restore cached page + dynamic footer + iOS windowed page dots!
    video_restoreAppSurface(tilePageCache);

    if (storiesNightModeEnabled) {
        stories_nightMode_screenDisplayCount();
    }
    char catLabel[STR_DIRNAME];
    stories_extractCategory(storiesList[storyIndex], catLabel, sizeof(catLabel));
    if (catLabel[0] != '\0') {
        video_screenWriteFontEllipsis(catLabel, fontRegular16, colorWhite60, 33, 456, SDL_ALIGN_LEFT, 205);
    }
    video_drawPageDots(page, totalPages, 320, 465);

    char writePage[32];
    snprintf(writePage, sizeof(writePage), "%i / %i", storyIndex + 1, storiesCount);
    video_screenWriteFont(writePage, fontRegular16, colorWhite60, 606, 456, SDL_ALIGN_RIGHT);

    UiRect curRect = stories_tileRectForIndex(storyIndex);
    video_anim_setFocusBackdropFromApp();
    video_anim_captureFocusCard(curRect.x, curRect.y, curRect.w, curRect.h);
    video_anim_setAmbientEq(false, 0, 0, 0);
    video_anim_setAmbientGlow(true);

    if (lastDisplayedTilePage == page && lastDisplayedTileIndex >= 0 && lastDisplayedTileIndex != storyIndex) {
        UiRect prevRect = stories_tileRectForIndex(lastDisplayedTileIndex);
        video_anim_focusGlide(prevRect.x, prevRect.y, curRect.x, curRect.y, curRect.w, curRect.h);
    } else {
        video_anim_focusLandLift(curRect.x, curRect.y, curRect.w, curRect.h);
    }
    video_anim_drawRestingFocusCard(curRect.x, curRect.y, curRect.w, curRect.h);
    lastDisplayedTileIndex = storyIndex;
    lastDisplayedTilePage = page;
    video_applyToVideo();

    // Silently pre-scale & disk-cache Page N+1 covers on background worker thread!
    if (totalPages > 1) {
        stories_prewarmPage((page + 1) % totalPages, totalPages);
    }
}

static void stories_playCurrentTitleAudio(void) {
    if (storiesCount == 0 || session.actionKey[0] != '\0' || storiesNightModePlaying) return;
    char baseDir[512], story_path[640];
    path_storiesDir(baseDir, sizeof(baseDir));
    snprintf(story_path, sizeof(story_path), "%s%s/", baseDir, storiesList[storyIndex]);
    audio_play(story_path, "title.mp3", 0.0, false);
}

static void stories_title_internal(bool immediateAudio) {
    applock_autoUnlockIfAuto();
    session.autoNextPending = false;
    if (storiesCount == 0) {
        video_displayImage(video_systemResDir(), "noStory.png");
        return;
    }
    if (storyIndex < 0) storyIndex = storiesCount - 1;
    else if (storyIndex >= storiesCount) storyIndex = 0;

    stories_autosleep_unlock();
    session.autoplay = false;
    session.time = 0.0;
    callback_stories_audio_hook = NULL;

    if (immediateAudio) {
        titlePreviewPending = false;
        stories_playCurrentTitleAudio();
    } else {
        audio_free_music();
        titlePreviewPending = true;
        titlePreviewDueMs = time_monotonicMs() + TITLE_AUDIO_DEBOUNCE_MS;
    }

    session.screenEnabled = true;
    hal_display_setScreen(true);
    if (storiesDiplayMode == STORIES_DISPLAY_MODE_SINGLE) {
        stories_title_single();
    } else {
        stories_title_tiles();
    }
}

static void stories_title(void) {
    stories_title_internal(false);
}

static void stories_transition(const char *transition) {
    if (storiesCount == 0) return;
    cJSON *stageNode = stories_getStage();
    if (stageNode == NULL) {
        callback_stories_reset();
        return;
    }
    cJSON *transitionNode = cJSON_GetObjectItem(stageNode, transition);
    if (transitionNode == NULL || cJSON_IsNull(transitionNode)) {
        callback_stories_reset();
        return;
    }
    callback_stories_audio_hook = NULL;
    stories_loadAction_keyIndex(transitionNode);
    stories_loadAction();
}

static void stories_setMode(int dm) {
    if (dm == STORIES_DISPLAY_MODE_SINGLE && storiesDiplayMode == STORIES_DISPLAY_MODE_TILES) {
        video_anim_prepareZoom(UI_TRANS_ZOOM_IN, stories_tileRectForIndex(storyIndex), 240);
        lastDisplayedTilePage = -1;
    } else if (dm == STORIES_DISPLAY_MODE_TILES && storiesDiplayMode == STORIES_DISPLAY_MODE_SINGLE) {
        video_anim_prepareZoom(UI_TRANS_ZOOM_OUT, stories_tileRectForIndex(storyIndex), 240);
        lastDisplayedTilePage = -1;
    }
    storiesDiplayMode = dm;
    if (storiesDiplayMode == STORIES_DISPLAY_MODE_SINGLE) {
        stories_title_single();
    } else {
        stories_title_tiles();
    }
}

static void stories_changeTitle(int direction) {
    stories_cancelSurpriseShuffle();
    if (storiesCount <= 1) {
        video_anim_triggerScreenBounce(direction > 0 ? -1 : 1);
        hal_haptics_tap();
        return;
    }
    int oldPage = storyIndex / 9;
    int nextIdx = storyIndex + direction;
    if (nextIdx < 0) nextIdx = storiesCount - 1;
    else if (nextIdx >= storiesCount) nextIdx = 0;
    int newPage = nextIdx / 9;

    if (storiesDiplayMode == STORIES_DISPLAY_MODE_SINGLE || newPage != oldPage) {
        video_anim_prepareTransition(direction > 0 ? UI_TRANS_SLIDE_LEFT : UI_TRANS_SLIDE_RIGHT, 240);
        lastDisplayedTilePage = -1;
    }
    storyIndex = nextIdx;
    stories_title();
}

// --- Navigation & Public Controls ---

void stories_jumpPage(int direction) {
    stories_cancelSurpriseShuffle();
    if (storiesCount == 0 || session.autoplay || session.actionKey[0] != '\0') return;
    if (storiesDiplayMode == STORIES_DISPLAY_MODE_TILES) {
        int totalPages = (storiesCount + 8) / 9;
        if (totalPages <= 1) {
            video_anim_triggerScreenBounce(direction > 0 ? -1 : 1);
            hal_haptics_tap();
            return;
        }
        int curPage = storyIndex / 9;
        int nextPage = (curPage + direction + totalPages) % totalPages;
        video_anim_prepareTransition(direction > 0 ? UI_TRANS_SLIDE_LEFT : UI_TRANS_SLIDE_RIGHT, 240);
        lastDisplayedTilePage = -1;
        storyIndex = nextPage * 9;
        stories_title();
    } else {
        stories_changeTitle(direction * 5);
    }
}

void stories_jumpCategory(int direction) {
    stories_cancelSurpriseShuffle();
    if (storiesCount == 0 || session.autoplay || session.actionKey[0] != '\0') return;
    if (storiesCategoryCount <= 1) {
        stories_jumpPage(direction);
        return;
    }
    int curCat = stories_getCurrentCategoryIndex();
    int nextCat = (curCat + direction + storiesCategoryCount) % storiesCategoryCount;
    int nextIdx = storiesCategoryStarts[nextCat];
    if (storiesDiplayMode == STORIES_DISPLAY_MODE_SINGLE || (nextIdx / 9) != (storyIndex / 9)) {
        video_anim_prepareTransition(direction > 0 ? UI_TRANS_SLIDE_LEFT : UI_TRANS_SLIDE_RIGHT, 240);
        lastDisplayedTilePage = -1;
    }
    storyIndex = nextIdx;
    stories_title();

    char catLabel[STR_DIRNAME];
    stories_extractCategory(storiesList[storyIndex], catLabel, sizeof(catLabel));
    if (catLabel[0] != '\0') {
        video_anim_showToast(catLabel, 1050);
    }
}

bool stories_canClearCurrentSave(void) {
    return storiesCount > 0 && session.actionKey[0] == '\0' && !storiesNightModeEnabled && storiesHasSaveList[storyIndex];
}

bool stories_getClearSaveRingPos(int *outX, int *outY) {
    if (!stories_canClearCurrentSave() || outX == NULL || outY == NULL) return false;
    if (storiesDiplayMode == STORIES_DISPLAY_MODE_TILES) {
        UiRect r = stories_tileRectForIndex(storyIndex);
        *outX = r.x + 29;
        *outY = r.y + 29;
    } else {
        *outX = 39;
        *outY = 39;
    }
    return true;
}

void stories_clearCurrentSave(void) {
    stories_cancelSurpriseShuffle();
    if (!stories_canClearCurrentSave()) return;
    int rx = 320, ry = 240;
    stories_getClearSaveRingPos(&rx, &ry);
    char dir[512], jsonPath[640];
    path_savesDir(dir, sizeof(dir));
    snprintf(jsonPath, sizeof(jsonPath), "%s%s", dir, storiesList[storyIndex]);
    remove(jsonPath);
    storiesHasSaveList[storyIndex] = false;
    stories_invalidateTileCache();
    hal_haptics_confirm();
    stories_title();
    video_anim_triggerStarPop(rx, ry, true);
}

void stories_toggleFavorite(void) {
    stories_cancelSurpriseShuffle();
    if (storiesCount == 0 || storiesFavoriteList == NULL || session.autoplay || session.actionKey[0] != '\0' || storiesNightModePlaying) return;
    storiesFavoriteList[storyIndex] = !storiesFavoriteList[storyIndex];
    bool added = storiesFavoriteList[storyIndex];
    stories_saveFavorites();
    stories_invalidateTileCache();
    hal_haptics_tap();
    stories_title();
    if (storiesDiplayMode == STORIES_DISPLAY_MODE_TILES) {
        UiRect r = stories_tileRectForIndex(storyIndex);
        video_anim_triggerStarPop(r.x + 171 - 15, r.y + 15, added);
    } else {
        video_anim_triggerStarPop(614, 46, added);
    }
}

void stories_jumpNextFavorite(void) {
    if (storiesCount <= 1 || storiesFavoriteList == NULL || session.autoplay || session.actionKey[0] != '\0' || storiesNightModePlaying) return;
    for (int step = 1; step <= storiesCount; ++step) {
        int idx = (storyIndex + step) % storiesCount;
        if (storiesFavoriteList[idx]) {
            if (storiesDiplayMode == STORIES_DISPLAY_MODE_SINGLE || (idx / 9) != (storyIndex / 9)) {
                video_anim_prepareTransition(UI_TRANS_SLIDE_LEFT, 240);
                lastDisplayedTilePage = -1;
            }
            storyIndex = idx;
            hal_haptics_tap();
            stories_title();
            return;
        }
    }
    video_anim_triggerScreenBounce(-1);
    hal_haptics_tap();
}

void stories_jumpNextInProgress(void) {
    if (storiesCount <= 1 || storiesHasSaveList == NULL || session.autoplay || session.actionKey[0] != '\0' || storiesNightModeEnabled) return;
    for (int step = 1; step <= storiesCount; ++step) {
        int idx = (storyIndex + step) % storiesCount;
        if (storiesHasSaveList[idx]) {
            if (storiesDiplayMode == STORIES_DISPLAY_MODE_SINGLE || (idx / 9) != (storyIndex / 9)) {
                video_anim_prepareTransition(UI_TRANS_SLIDE_LEFT, 240);
                lastDisplayedTilePage = -1;
            }
            storyIndex = idx;
            hal_haptics_tap();
            stories_title();
            return;
        }
    }
    video_anim_triggerScreenBounce(-1);
    hal_haptics_tap();
}

void stories_pickRandom(void) {
    if (storiesCount <= 1 || session.autoplay || session.actionKey[0] != '\0' || storiesNightModePlaying) return;
    int nextIdx = rand() % storiesCount;
    if (nextIdx == storyIndex) nextIdx = (nextIdx + 1) % storiesCount;

    if (!video_anim_isEnabled()) {
        storyIndex = nextIdx;
        hal_haptics_tap();
        stories_title();
        return;
    }

    // Playful 480ms decelerating 4-cover storybook shuffle!
    surpriseShuffleActive = true;
    surpriseShuffleStep = 0;
    surpriseShuffleFinalIndex = nextIdx;
    surpriseShuffleNextMs = time_monotonicMs();
    audio_free_music();
    stories_cancelTitlePreview();
}

void stories_up(void) {
    if (storiesCount == 0) return;
    if (session.autoplay || storiesNightModePlaying) {
        stories_showTimeline();
    } else if (session.actionKey[0] == '\0' && storiesDiplayMode == STORIES_DISPLAY_MODE_TILES) {
        stories_changeTitle(-3);
    }
}

void stories_down(void) {
    if (storiesCount == 0) return;
    if (session.autoplay || storiesNightModePlaying) {
        stories_showTimeline();
    } else if (session.actionKey[0] == '\0' && storiesDiplayMode == STORIES_DISPLAY_MODE_TILES) {
        stories_changeTitle(3);
    }
}

static void stories_rewind(double deltaSec) {
    double curPos = audio_getPosition();
    if (deltaSec < 0.0 && curPos <= 0.5) {
        video_anim_triggerScreenBounce(1);
        hal_haptics_tap();
        return;
    }
    session.time = curPos + deltaSec;
    double audioDuration = audio_getDuration();
    if (audioDuration > 0.0 && session.time >= audioDuration) {
        if (callback_stories_audio_hook != NULL) {
            callback_stories_audio_hook();
            return;
        }
        session.time = audioDuration - 1.0;
    } else if (session.time < 0.0) {
        session.time = 0.0;
    }
    audio_setPosition(session.time);
}

void stories_next(void) {
    stories_cancelSurpriseShuffle();
    session.autoNextPending = false;
    if (storiesCount == 0) return;
    if (session.autoplay || storiesNightModePlaying) {
        int step = time_adaptiveSeekStep(1);
        stories_rewind((double) step);
        stories_showTimeline();
        char pill[24];
        snprintf(pill, sizeof(pill), "+%ds >>", step);
        video_anim_showToast(pill, 750);
    } else if (session.actionKey[0] == '\0') {
        stories_changeTitle(1);
    } else {
        if (session.actionOptionsCount <= 1) {
            video_anim_triggerScreenBounce(-1);
            hal_haptics_tap();
            return;
        }
        video_anim_prepareTransition(UI_TRANS_SLIDE_LEFT, 220);
        stories_readAction(1);
    }
}

void stories_previous(void) {
    stories_cancelSurpriseShuffle();
    session.autoNextPending = false;
    if (storiesCount == 0) return;
    if (session.autoplay || storiesNightModePlaying) {
        int step = time_adaptiveSeekStep(-1);
        stories_rewind((double) step);
        stories_showTimeline();
        char pill[24];
        snprintf(pill, sizeof(pill), "<< -%ds", -step);
        video_anim_showToast(pill, 750);
    } else if (session.actionKey[0] == '\0') {
        stories_changeTitle(-1);
    } else {
        if (session.actionOptionsCount <= 1) {
            video_anim_triggerScreenBounce(1);
            hal_haptics_tap();
            return;
        }
        video_anim_prepareTransition(UI_TRANS_SLIDE_RIGHT, 220);
        stories_readAction(-1);
    }
}

void stories_forceRefreshScreen(void) {
    bool hudNeedsScreen = applock_isLockRecentlyChanged() || applock_isUnlocking() || app_volume_isShowed() || app_brightness_isShowed();
    if (hudNeedsScreen) {
        video_anim_cancelFadeToBlack();
        if (!hal_display_isEnabled()) {
            hal_display_setScreen(true);
            video_applyToVideo();
        } else {
            video_refreshHud();
        }
        return;
    }
    if (!session.screenEnabled) {
        if (hal_display_isEnabled() && !video_anim_isFadingToBlack()) {
            video_anim_startFadeToBlack(280, stories_onBedtimeFadeComplete);
        }
        return;
    }
    hal_display_setScreen(true);
    video_refreshHud();
}

void stories_menu(void) {
    session.autoNextPending = false;
    if (storiesCount == 0 || storiesNightModePlaying) return;
    if (session.actionKey[0] == '\0') {
        stories_setMode(storiesDiplayMode == STORIES_DISPLAY_MODE_SINGLE ? STORIES_DISPLAY_MODE_TILES : STORIES_DISPLAY_MODE_SINGLE);
    } else if (!storiesNightModeEnabled && !session.autoplay) {
        stories_saveCurrentSession();
        stories_reset();
    }
}

static void stories_ok_internal(void) {
    stories_cancelSurpriseShuffle();
    session.autoNextPending = false;
    stories_cancelTitlePreview();
    if (storiesCount == 0) return;
    if (storiesNightModeEnabled) {
        if (storiesNightModePlaying) return;
        if (stories_nightMode_isPlaylistableAudio()) {
            if (stories_nightMode_addToPlaylist()) {
                stories_nightMode_start();
            } else {
                stories_reset();
            }
            return;
        }
    }
    if (session.actionKey[0] == '\0') {
        if (storiesDiplayMode == STORIES_DISPLAY_MODE_TILES) {
            video_anim_prepareZoom(UI_TRANS_ZOOM_IN, stories_tileRectForIndex(storyIndex), 250);
        } else {
            video_anim_prepareTransition(UI_TRANS_PUSH, 240);
        }
        lastDisplayedTilePage = -1;
        stories_load();
    } else if (session.okAction) {
        video_anim_prepareTransition(UI_TRANS_PUSH, 240);
        stories_transition("ok");
    } else {
        stories_showTimeline();
    }
}

void stories_ok(void) {
    stories_ok_internal();
}

static void stories_autoplay(void) {
    if (session.sleepPendingEnd) {
        stories_sleepTimer_clear();
        autosleep_forceSleep();
        return;
    }

    bool shouldAutoNext = false;
    if (parameters_getStoryAutoNextEpisode() &&
        !storiesNightModeEnabled &&
        !session.hasInventory &&
        !session.screenEnabled &&
        session.autoplay &&
        !session.okAction) {
        cJSON *stageNode = stories_getStage();
        if (stageNode != NULL) {
            cJSON *okTrans = cJSON_GetObjectItem(stageNode, "ok");
            int nextIndex = 0;
            if (okTrans != NULL && json_getInt(okTrans, "index", &nextIndex) && nextIndex > 0) {
                shouldAutoNext = true;
            }
        }
    }

    session.okAction = true;
    stories_ok_internal();

    if (shouldAutoNext && session.actionKey[0] != '\0' && !session.autoplay && session.screenEnabled) {
        cJSON *menuStage = stories_getStage();
        cJSON *menuOk = menuStage != NULL ? cJSON_GetObjectItem(menuStage, "ok") : NULL;
        if (menuOk != NULL && !cJSON_IsNull(menuOk)) {
            session.autoNextPending = true;
            session.autoNextTriggerTime = get_time() + 2;
        }
    }
}

void stories_pause(void) {
    if (storiesCount == 0) return;
    if (storiesNightModeEnabled && !storiesNightModePlaying) {
        if (stories_nightMode_count() > 0) {
            stories_nightMode_start();
        }
        return;
    }
    if (session.autoplay || storiesNightModePlaying) {
        if (audio_isPlaying()) {
            if (audio_isPaused()) {
                autosleep_lock();
                audio_resume();
            } else {
                stories_autosleep_unlock();
                audio_pause();
            }
            stories_showTimeline();
        }
    }
}

bool stories_home(void) {
    stories_cancelSurpriseShuffle();
    session.autoNextPending = false;
    stories_cancelTitlePreview();
    if (storiesCount == 0) {
        stories_nightMode_reset();
        return true;
    }
    if (session.actionKey[0] == '\0' || storiesNightModePlaying) {
        stories_saveLastSelected();
        callback_stories_audio_hook = NULL;
        audio_free_music();
        stories_nightMode_reset();
        lastDisplayedTilePage = -1;
        return true;
    }
    video_anim_prepareTransition(UI_TRANS_POP, 240);
    stories_transition("home");
    return false;
}

void stories_save(void) {
    if (storiesCount == 0) return;
    if (audio_isPlaying() && !audio_isPaused()) {
        audio_pauseImmediate();
    }
    stories_volumeOffset_track();
    stories_volumeOffset_save();
    stories_saveLastSelected();
    char savePath[512];
    path_appSaveFile(savePath, sizeof(savePath));
    stories_saveSession(savePath);
}

static void stories_reset(void) {
    bool wasInStory = (session.actionKey[0] != '\0');
    stories_volumeOffset_track();
    stories_volumeOffset_restore();
    stories_sleepTimer_clear();
    stories_cancelTitlePreview();
    session.autoNextPending = false;
    callback_stories_audio_hook = NULL;
    session.autoplay = false;
    session.okAction = true;
    session.stageKey[0] = '\0';
    session.actionKey[0] = '\0';
    session.actionOptionIndex = 0;
    session.time = 0.0;
    session.showTimeline = false;
    session.screenUpdateTime = 0;
    session.screenEnableEndTime = 0;
    session.lastPlayingTime = 0;
    session.playingTime = 0;
    session.hasInventory = false;
    free(session.inventoryCount);
    session.inventoryCount = NULL;
    session.inventoryCountLength = -1;
    nodes_index_clear(&session.nodeIndex);
    if (session.storyJson != NULL) {
        cJSON_Delete(session.storyJson);
        session.storyJson = NULL;
    }
    lastDisplayedTilePage = -1;
    if (wasInStory) {
        if (!hal_display_isEnabled()) {
            video_screenBlack();
            hal_display_setScreen(true);
            video_anim_prepareTransition(UI_TRANS_CROSSFADE, 200);
        } else if (storiesDiplayMode == STORIES_DISPLAY_MODE_TILES) {
            video_anim_prepareZoom(UI_TRANS_ZOOM_OUT, stories_tileRectForIndex(storyIndex), 250);
        } else {
            video_anim_prepareTransition(UI_TRANS_POP, 240);
        }
    }
    stories_title_internal(true);
}

static bool stories_callCallback(void) {
    if (callback_stories_audio_hook != NULL && audio_isFinished()) {
        callback_stories_audio_hook();
        return true;
    }
    return false;
}

void stories_update(void) {
    stories_volumeOffset_track();
    if (stories_sleepTimer_check()) return;

    // Non-blocking decelerating 4-cover "Surprise Me!" storybook shuffle
    if (surpriseShuffleActive && storiesCount > 1) {
        unsigned long nowMs = time_monotonicMs();
        if (nowMs >= surpriseShuffleNextMs) {
            if (surpriseShuffleStep < 3) {
                int flashIdx = rand() % storiesCount;
                if (flashIdx == storyIndex) flashIdx = (flashIdx + 1) % storiesCount;
                if ((flashIdx / 9) != (storyIndex / 9) || storiesDiplayMode == STORIES_DISPLAY_MODE_SINGLE) {
                    video_anim_prepareTransition(UI_TRANS_CROSSFADE, 90);
                    lastDisplayedTilePage = -1;
                }
                storyIndex = flashIdx;
                hal_haptics_tap();
                if (storiesDiplayMode == STORIES_DISPLAY_MODE_SINGLE) stories_title_single();
                else stories_title_tiles();
                surpriseShuffleNextMs = nowMs + surpriseShuffleDelaysMs[surpriseShuffleStep];
                surpriseShuffleStep++;
            } else {
                surpriseShuffleActive = false;
                if ((surpriseShuffleFinalIndex / 9) != (storyIndex / 9) || storiesDiplayMode == STORIES_DISPLAY_MODE_SINGLE) {
                    video_anim_prepareTransition(UI_TRANS_CROSSFADE, 180);
                    lastDisplayedTilePage = -1;
                }
                storyIndex = surpriseShuffleFinalIndex;
                hal_haptics_confirm();
                stories_title();
                if (storiesDiplayMode == STORIES_DISPLAY_MODE_TILES) {
                    UiRect r = stories_tileRectForIndex(storyIndex);
                    video_anim_triggerStarPop(r.x + r.w / 2, r.y + r.h / 2, true);
                } else {
                    video_anim_triggerStarPop(320, 240, true);
                }
            }
        }
        return;
    }

    // Fire debounced title.mp3 preview once cursor settles for 180ms.
    if (titlePreviewPending && time_monotonicMs() >= titlePreviewDueMs) {
        titlePreviewPending = false;
        stories_playCurrentTitleAudio();
    }

    if (session.autoNextPending && (audio_isFinished() || get_time() >= session.autoNextTriggerTime)) {
        session.autoNextPending = false;
        stories_ok_internal();
        return;
    }
    if (!stories_callCallback()) {
        stories_screenUpdate();
    }
}

// --- Background Library Indexing ---

static void stories_indexLibrarySync(void) {
    if (libraryIndexed) return;

    char savesDir[512], volDir[512], storiesDir[512];
    path_savesDir(savesDir, sizeof(savesDir));
    path_volumesDir(volDir, sizeof(volDir));
    path_storiesDir(storiesDir, sizeof(storiesDir));
    mkdirs(savesDir);
    mkdirs(volDir);

    DIR *d = opendir(storiesDir);
    if (d == NULL) {
        storiesCount = 0;
        libraryIndexed = true;
        return;
    }
    int count = 0;
    struct dirent *dir;
    while ((dir = readdir(d)) != NULL) {
        if ((dir->d_type == DT_DIR || dir->d_type == DT_UNKNOWN) &&
            strcmp(dir->d_name, ".") != 0 && strcmp(dir->d_name, "..") != 0 && dir->d_name[0] != '.') {
            count++;
        }
    }
    storiesCount = count;
    if (storiesCount == 0) {
        closedir(d);
        libraryIndexed = true;
        return;
    }

    storiesList = (char **) malloc((size_t) storiesCount * sizeof(char *));
    storiesHasSaveList = (bool *) malloc((size_t) storiesCount * sizeof(bool));
    storiesFavoriteList = (bool *) malloc((size_t) storiesCount * sizeof(bool));

    rewinddir(d);
    int i = 0;
    while ((dir = readdir(d)) != NULL && i < storiesCount) {
        if ((dir->d_type == DT_DIR || dir->d_type == DT_UNKNOWN) &&
            strcmp(dir->d_name, ".") != 0 && strcmp(dir->d_name, "..") != 0 && dir->d_name[0] != '.') {
            storiesList[i] = (char *) malloc(STR_DIRNAME);
            snprintf(storiesList[i], STR_DIRNAME, "%.*s", STR_DIRNAME - 1, dir->d_name);
            i++;
        }
    }
    closedir(d);
    storiesCount = i;

    qsort(storiesList, (size_t) storiesCount, sizeof(char *), stories_cmpAlpha);
    stories_buildCategories();

    for (int j = 0; j < storiesCount; ++j) {
        storiesHasSaveList[j] = false;
        storiesFavoriteList[j] = false;
    }
    stories_loadFavorites();

    d = opendir(savesDir);
    if (d != NULL) {
        while ((dir = readdir(d)) != NULL) {
            if (dir->d_type == DT_REG || dir->d_type == DT_UNKNOWN) {
                int sIndex = stories_getStoryIndex(dir->d_name);
                if (sIndex != -1) storiesHasSaveList[sIndex] = true;
            }
        }
        closedir(d);
    }
    libraryIndexed = true;
}

static void *stories_prewarmWorker(void *arg) {
    (void) arg;
    char localPaths[9][640];
    char localCacheDir[512];
    while (true) {
        int localCount = 0;
        int localW = 171;
        unsigned int localGen = 0u;

        pthread_mutex_lock(&prewarmMutex);
        while (!prewarmHasJob && !prewarmQuit) {
            pthread_cond_wait(&prewarmCond, &prewarmMutex);
        }
        if (prewarmQuit) {
            pthread_mutex_unlock(&prewarmMutex);
            break;
        }
        localCount = prewarmCount;
        localW = prewarmTargetWidth;
        localGen = prewarmGen;
        snprintf(localCacheDir, sizeof(localCacheDir), "%s", prewarmCacheDir);
        for (int i = 0; i < localCount; ++i) {
            memcpy(localPaths[i], prewarmPaths[i], sizeof(localPaths[i]));
            localPaths[i][sizeof(localPaths[i]) - 1] = '\0';
        }
        prewarmHasJob = false;
        pthread_mutex_unlock(&prewarmMutex);

        for (int i = 0; i < localCount; ++i) {
            pthread_mutex_lock(&prewarmMutex);
            bool abortJob = prewarmQuit || (prewarmGen != localGen);
            pthread_mutex_unlock(&prewarmMutex);
            if (abortJob) break;

            if (thumb_cache_hasValid(localCacheDir, localPaths[i], localW)) {
                continue;
            }
            SDL_Surface *img = IMG_Load(localPaths[i]);
            if (img != NULL) {
                if (img->w > localW && img->h > 0) {
                    int dstH = (int) (((int64_t) img->h * (int64_t) localW + img->w / 2) / img->w);
                    if (dstH >= 1 && dstH <= 1024 && img->h > dstH) {
                        SDL_Surface *rgba = SDL_ConvertSurfaceFormat(img, SDL_PIXELFORMAT_ARGB8888, 0);
                        if (rgba != NULL) {
                            uint32_t *dstPix = (uint32_t *) malloc((size_t) localW * (size_t) dstH * sizeof(uint32_t));
                            if (dstPix != NULL) {
                                if (thumb_downscaleArgb((const uint32_t *) rgba->pixels, rgba->w, rgba->h,
                                                        rgba->pitch / 4, localW, dstH, dstPix)) {
                                    thumb_cache_saveArgb(localCacheDir, localPaths[i], localW, dstPix, localW, dstH);
                                }
                                free(dstPix);
                            }
                            SDL_FreeSurface(rgba);
                        }
                    }
                }
                SDL_FreeSurface(img);
                usleep(3000); // Yield cleanly so 60fps foreground animations never stutter
            }
        }
    }
    return NULL;
}

static void stories_prewarmPage(int page, int totalPages) {
    if (storiesCount <= 0 || storiesList == NULL || totalPages <= 1 || page == lastPrewarmedNextPage) {
        return;
    }
    int baseIndex = page * 9;
    if (baseIndex >= storiesCount) return;

    char baseDir[512];
    path_storiesDir(baseDir, sizeof(baseDir));
    const char *cacheDir = video_getThumbCacheDir();

    pthread_mutex_lock(&prewarmMutex);
    if (prewarmQuit) {
        pthread_mutex_unlock(&prewarmMutex);
        return;
    }
    if (!prewarmStarted) {
        prewarmStarted = (pthread_create(&prewarmThread, NULL, stories_prewarmWorker, NULL) == 0);
        if (!prewarmStarted) {
            pthread_mutex_unlock(&prewarmMutex);
            return;
        }
    }
    snprintf(prewarmCacheDir, sizeof(prewarmCacheDir), "%s", cacheDir);
    prewarmTargetWidth = 171;
    prewarmCount = 0;
    for (int p = 0; p < 9 && (baseIndex + p) < storiesCount; ++p) {
        snprintf(prewarmPaths[prewarmCount], sizeof(prewarmPaths[prewarmCount]),
                 "%s%s/title.png", baseDir, storiesList[baseIndex + p]);
        prewarmCount++;
    }
    prewarmGen++;
    prewarmHasJob = (prewarmCount > 0);
    lastPrewarmedNextPage = page;
    pthread_cond_signal(&prewarmCond);
    pthread_mutex_unlock(&prewarmMutex);
}

static void *stories_preloadWorker(void *arg) {
    (void) arg;
    stories_indexLibrarySync();
    if (preloadCacheDir[0] != '\0') {
        thumb_cache_pruneOrphans(preloadCacheDir);
    }
    return NULL;
}

void stories_preloadStart(void) {
    if (preloadStarted || libraryIndexed) return;
    memset(&session, 0, sizeof(session));
    session.okAction = true;
    session.inventoryCountLength = -1;
    session.volumeBaseline = -1;
    nodes_index_init(&session.nodeIndex);
    snprintf(preloadCacheDir, sizeof(preloadCacheDir), "%s", video_getThumbCacheDir());

    preloadStarted = true;
    if (pthread_create(&preloadThread, NULL, stories_preloadWorker, NULL) != 0) {
        preloadStarted = false;
        stories_indexLibrarySync();
        thumb_cache_pruneOrphans(preloadCacheDir);
    }
}

void stories_preloadWait(void) {
    if (preloadStarted && !preloadJoined) {
        pthread_join(preloadThread, NULL);
        preloadJoined = true;
    }
    if (!libraryIndexed) {
        stories_indexLibrarySync();
    }
}

void stories_shutdown(void) {
    stories_preloadWait();
    pthread_mutex_lock(&prewarmMutex);
    prewarmQuit = true;
    prewarmHasJob = false;
    bool needJoin = prewarmStarted;
    pthread_cond_broadcast(&prewarmCond);
    pthread_mutex_unlock(&prewarmMutex);
    if (needJoin) {
        pthread_join(prewarmThread, NULL);
        prewarmStarted = false;
    }
}

void stories_init(void) {
    stories_preloadWait();

    if (callback_stories_autoplay != NULL) {
        stories_title_internal(true);
        return;
    }

    callback_stories_autoplay = &stories_autoplay;
    callback_stories_reset = &stories_reset;
    callback_stories_nightMode = &stories_nightMode_next;
    storiesDiplayMode = parameters_getStoryDisplayNine() ? STORIES_DISPLAY_MODE_TILES : STORIES_DISPLAY_MODE_SINGLE;

    if (storiesCount == 0) {
        stories_title_internal(true);
        return;
    }

    stories_loadLastSelected();

    char savePath[512];
    path_appSaveFile(savePath, sizeof(savePath));
    if (stories_loadSession(savePath)) {
        if (storiesNightModeEnabled) {
            stories_nightMode_resume();
            return;
        } else if (session.actionKey[0] != '\0') {
            stories_load();
            return;
        }
    }
    stories_title_internal(true);
}

void stories_initNightMode(void) {
    storiesNightModeEnabled = true;
    parameters_setNightModeActive(true);
    app_volume_enforceCap();
    stories_nightMode_loadRoutine();
    stories_init();
}
