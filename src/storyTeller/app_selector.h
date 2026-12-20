#ifndef STORYTELLER_APP_SELECTOR_H__
#define STORYTELLER_APP_SELECTOR_H__

#include <stdbool.h>

#define APP_STORIES 0
#define APP_NIGHTMODE 1
#define APP_MUSIC 2

void app_init(void);
void app_update(void);
void app_save(void);
void app_forceRefreshScreen(void);

void app_previous(void);
void app_next(void);
void app_up(void);
void app_down(void);
void app_ok(void);
void app_pause(void);
void app_menu(void);
void app_home(void);

void app_prevCategory(void);
void app_nextCategory(void);
void app_prevPage(void);
void app_nextPage(void);

bool app_canClearCurrentSave(void);
bool app_getClearSaveRingPos(int *outX, int *outY);
void app_clearCurrentSave(void);
void app_onUserActivity(void);
void app_pauseIfPlaying(void);

void app_surprise(void);
bool app_isSurpriseShuffling(void);
void app_toggleFavorite(void);
void app_jumpNextFavorite(void);
void app_jumpNextInProgress(void);
void app_prevShelf(void);
void app_nextShelf(void);

#endif // STORYTELLER_APP_SELECTOR_H__
