#ifndef PARENT_MENU_H__
#define PARENT_MENU_H__

#include <stdbool.h>
#include "hal_hw.h"

bool parent_menu_isOpen(void);
void parent_menu_open(void);
void parent_menu_close(void);
// Handles key events while open. Returns true if the menu was closed by this event.
bool parent_menu_handleKey(const HalKeyEvent *ev);
// Periodic tick (refreshes live Power Dashboard stats every ~2s while open on Power tab).
void parent_menu_tick(void);
void parent_menu_render(void);

#endif // PARENT_MENU_H__
