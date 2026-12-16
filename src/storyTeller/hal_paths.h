#ifndef STORYTELLER_HAL_PATHS_H__
#define STORYTELLER_HAL_PATHS_H__

#include <stddef.h>

// Root SD card path ("/mnt/SDCARD" on Miyoo Mini, $TELMI_SDCARD or "./sdcard_sim" on desktop).
const char *hal_rootPath(void);
void hal_setRootPathOverride(const char *path);

// Builds "<root>/<rel>" into `out` (with or without leading slash on `rel`).
void hal_path(char *out, size_t outSize, const char *rel);

#endif // STORYTELLER_HAL_PATHS_H__
