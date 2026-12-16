#ifndef STORYTELLER_MUSIC_PLAYER_H__
#define STORYTELLER_MUSIC_PLAYER_H__

#include <stdbool.h>

void musicplayer_init(void);
void musicplayer_update(void);
void musicplayer_save(void);
void musicplayer_forceRefreshScreen(void);

void musicplayer_up(void);
void musicplayer_down(void);
void musicplayer_next(void);
void musicplayer_previous(void);
void musicplayer_ok(void);
void musicplayer_pause(void);
void musicplayer_menu(void);
bool musicplayer_home(void);

void musicplayer_jumpAlbum(int direction);
void musicplayer_jumpPage(int direction);
void musicplayer_sleepTimer_arm(void);

#endif // STORYTELLER_MUSIC_PLAYER_H__
