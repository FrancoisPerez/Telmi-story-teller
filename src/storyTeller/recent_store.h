#ifndef STORYTELLER_RECENT_STORE_H__
#define STORYTELLER_RECENT_STORE_H__

#include <stdbool.h>

#define RECENT_STORE_MAX 16
#define RECENT_STORE_KEY_MAX 128

// Loads MRU-first story keys from <SDCARD>/Saves/.recent (up to RECENT_STORE_MAX).
void recent_store_load(void);

// Pure path-injected load/save helpers for unit testing.
bool recent_store_loadFromPath(const char *path);
bool recent_store_saveToPath(const char *path);

// Records `key` as most-recently-used (rank 0), deduplicating and evicting oldest past RECENT_STORE_MAX,
// then atomically persists to <SDCARD>/Saves/.recent.
bool recent_store_record(const char *key);

// Query helpers:
bool recent_store_contains(const char *key);
int recent_store_rank(const char *key); // 0..count-1 (0 = MRU) or -1 if absent
int recent_store_count(void);
const char *recent_store_get(int idx);  // NULL if out of range

// Clears all entries in memory and atomically clears <SDCARD>/Saves/.recent.
void recent_store_clear(void);

#endif // STORYTELLER_RECENT_STORE_H__
