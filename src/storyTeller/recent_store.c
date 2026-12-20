#include "recent_store.h"

#include <stdio.h>
#include <string.h>
#include <sys/stat.h>

#include "atomic_file.h"
#include "hal_paths.h"

static char recent_keys[RECENT_STORE_MAX][RECENT_STORE_KEY_MAX];
static int recent_count = 0;

static bool recent_sanitizeKey(const char *key, char *out, size_t outSize) {
    if (key == NULL || out == NULL || outSize < 2) {
        return false;
    }
    size_t len = strlen(key);
    while (len > 0 && (key[len - 1] == '\n' || key[len - 1] == '\r')) {
        len--;
    }
    if (len == 0) {
        return false;
    }
    if (len >= outSize) {
        len = outSize - 1;
    }
    for (size_t i = 0; i < len; ++i) {
        if (key[i] == '\n' || key[i] == '\r') {
            return false;
        }
    }
    memcpy(out, key, len);
    out[len] = '\0';
    return true;
}

static void recent_defaultPath(char *out, size_t outSize) {
    hal_path(out, outSize, "Saves/.recent");
}

static void recent_ensureSavesDir(void) {
    char savesDir[512];
    hal_path(savesDir, sizeof(savesDir), "Saves");
    (void) mkdir(savesDir, 0777);
}

bool recent_store_loadFromPath(const char *path) {
    recent_count = 0;
    if (path == NULL || path[0] == '\0') {
        return false;
    }
    FILE *fp = fopen(path, "r");
    if (fp == NULL) {
        return false;
    }

    char line[RECENT_STORE_KEY_MAX + 32];
    while (recent_count < RECENT_STORE_MAX && fgets(line, (int) sizeof(line), fp) != NULL) {
        size_t len = strlen(line);
        bool hadNewline = (len > 0 && line[len - 1] == '\n');
        if (!hadNewline) {
            int ch;
            while ((ch = fgetc(fp)) != EOF && ch != '\n') {
            }
        }
        char cleaned[RECENT_STORE_KEY_MAX];
        if (!recent_sanitizeKey(line, cleaned, sizeof(cleaned))) {
            continue;
        }
        if (recent_store_rank(cleaned) >= 0) {
            continue;
        }
        snprintf(recent_keys[recent_count], sizeof(recent_keys[recent_count]), "%s", cleaned);
        recent_count++;
    }

    fclose(fp);
    return true;
}

void recent_store_load(void) {
    char path[512];
    recent_defaultPath(path, sizeof(path));
    (void) recent_store_loadFromPath(path);
}

bool recent_store_saveToPath(const char *path) {
    if (path == NULL || path[0] == '\0') {
        return false;
    }
    char buf[RECENT_STORE_MAX * (RECENT_STORE_KEY_MAX + 2) + 1];
    size_t pos = 0;
    buf[0] = '\0';

    for (int i = 0; i < recent_count; ++i) {
        size_t klen = strlen(recent_keys[i]);
        if (pos + klen + 1u >= sizeof(buf)) {
            break;
        }
        memcpy(buf + pos, recent_keys[i], klen);
        pos += klen;
        buf[pos++] = '\n';
    }
    buf[pos] = '\0';

    return atomic_write_text(path, buf);
}

int recent_store_rank(const char *key) {
    if (key == NULL || key[0] == '\0') {
        return -1;
    }
    char cleaned[RECENT_STORE_KEY_MAX];
    if (!recent_sanitizeKey(key, cleaned, sizeof(cleaned))) {
        return -1;
    }
    for (int i = 0; i < recent_count; ++i) {
        if (strcmp(recent_keys[i], cleaned) == 0) {
            return i;
        }
    }
    return -1;
}

bool recent_store_contains(const char *key) {
    return recent_store_rank(key) >= 0;
}

int recent_store_count(void) {
    return recent_count;
}

const char *recent_store_get(int idx) {
    if (idx < 0 || idx >= recent_count) {
        return NULL;
    }
    return recent_keys[idx];
}

bool recent_store_record(const char *key) {
    char cleaned[RECENT_STORE_KEY_MAX];
    if (!recent_sanitizeKey(key, cleaned, sizeof(cleaned))) {
        return false;
    }

    int existing = recent_store_rank(cleaned);
    if (existing > 0) {
        for (int i = existing; i > 0; --i) {
            memcpy(recent_keys[i], recent_keys[i - 1], sizeof(recent_keys[i]));
        }
        snprintf(recent_keys[0], sizeof(recent_keys[0]), "%s", cleaned);
    } else if (existing < 0) {
        int shiftEnd = (recent_count < RECENT_STORE_MAX) ? recent_count : (RECENT_STORE_MAX - 1);
        for (int i = shiftEnd; i > 0; --i) {
            memcpy(recent_keys[i], recent_keys[i - 1], sizeof(recent_keys[i]));
        }
        snprintf(recent_keys[0], sizeof(recent_keys[0]), "%s", cleaned);
        if (recent_count < RECENT_STORE_MAX) {
            recent_count++;
        }
    }

    recent_ensureSavesDir();
    char path[512];
    recent_defaultPath(path, sizeof(path));
    return recent_store_saveToPath(path);
}

void recent_store_clear(void) {
    recent_count = 0;
    recent_ensureSavesDir();
    char path[512];
    recent_defaultPath(path, sizeof(path));
    (void) recent_store_saveToPath(path);
}
