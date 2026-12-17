#ifndef STORYTELLER_ATOMIC_FILE_H__
#define STORYTELLER_ATOMIC_FILE_H__

#include <stdbool.h>
#include <stddef.h>

// Kid-proof atomic file write: writes to "<path>.tmp", flushes, fsyncs, closes, and atomically renames.
// On any error, removes "<path>.tmp" and leaves the previous file at `path` untouched.
bool atomic_write_bytes(const char *path, const void *data, size_t len);
bool atomic_write_text(const char *path, const char *text);

#endif // STORYTELLER_ATOMIC_FILE_H__
