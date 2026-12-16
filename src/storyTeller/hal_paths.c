#include "hal_paths.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static char hal_rootOverride[512] = "";

void hal_setRootPathOverride(const char *path) {
    if (path == NULL) {
        hal_rootOverride[0] = '\0';
        return;
    }
    snprintf(hal_rootOverride, sizeof(hal_rootOverride), "%s", path);
}

const char *hal_rootPath(void) {
    if (hal_rootOverride[0] != '\0') {
        return hal_rootOverride;
    }
#ifdef PLATFORM_MIYOOMINI
    return "/mnt/SDCARD";
#else
    const char *env = getenv("TELMI_SDCARD");
    if (env != NULL && env[0] != '\0') {
        return env;
    }
    return "./sdcard_sim";
#endif
}

void hal_path(char *out, size_t outSize, const char *rel) {
    if (out == NULL || outSize == 0) {
        return;
    }
    const char *root = hal_rootPath();
    size_t rootLen = strlen(root);
    while (rootLen > 1 && root[rootLen - 1] == '/') {
        rootLen--;
    }
    if (rel == NULL || rel[0] == '\0') {
        snprintf(out, outSize, "%.*s", (int) rootLen, root);
        return;
    }
    if (rel[0] == '/') {
        rel++;
    }
    snprintf(out, outSize, "%.*s/%s", (int) rootLen, root, rel);
}
