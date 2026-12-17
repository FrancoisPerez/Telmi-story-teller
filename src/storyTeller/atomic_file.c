#include "atomic_file.h"

#include <stdio.h>
#include <string.h>
#include <unistd.h>

bool atomic_write_bytes(const char *path, const void *data, size_t len) {
    if (path == NULL || path[0] == '\0' || (len > 0 && data == NULL)) {
        return false;
    }

    char tmpPath[700];
    int n = snprintf(tmpPath, sizeof(tmpPath), "%s.tmp", path);
    if (n <= 0 || (size_t) n >= sizeof(tmpPath)) {
        return false;
    }

    FILE *fp = fopen(tmpPath, "wb");
    if (fp == NULL) {
        return false;
    }

    bool ok = true;
    if (len > 0 && fwrite(data, 1, len, fp) != len) {
        ok = false;
    }
    if (ok && fflush(fp) != 0) {
        ok = false;
    }
    if (ok) {
        int fd = fileno(fp);
        if (fd >= 0) {
            (void) fsync(fd);
        }
    }
    if (fclose(fp) != 0) {
        ok = false;
    }
    if (!ok) {
        remove(tmpPath);
        return false;
    }
    if (rename(tmpPath, path) != 0) {
        remove(tmpPath);
        return false;
    }
    return true;
}

bool atomic_write_text(const char *path, const char *text) {
    if (text == NULL) {
        return false;
    }
    return atomic_write_bytes(path, text, strlen(text));
}
