#ifndef STORYTELLER_STORIES_READER_H__
#define STORYTELLER_STORIES_READER_H__

#include <stdbool.h>

// Background pre-scan started behind Frame 0 boot splash.
void stories_preloadStart(void);
void stories_preloadWait(void);
void stories_shutdown(void);

void stories_init(void);
void stories_initNightMode(void);
void stories_update(void);
void stories_save(void);
void stories_forceRefreshScreen(void);

void stories_up(void);
void stories_down(void);
void stories_next(void);
void stories_previous(void);
void stories_ok(void);
void stories_pause(void);
void stories_menu(void);
bool stories_home(void);

void stories_jumpPage(int direction);
void stories_jumpCategory(int direction);
bool stories_canClearCurrentSave(void);
bool stories_getClearSaveRingPos(int *outX, int *outY);
void stories_clearCurrentSave(void);
void stories_sleepTimer_arm(void);

void stories_toggleFavorite(void);
void stories_jumpNextFavorite(void);
void stories_jumpNextInProgress(void);
void stories_prevShelf(void);
void stories_nextShelf(void);
void stories_pickRandom(void);
bool stories_isSurpriseShuffling(void);

#endif // STORYTELLER_STORIES_READER_H__
