#ifndef JSON_H__
#define JSON_H__

#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include "./file.h"
#include "cjson/cJSON.h"

#define JSON_STRING_LEN 256
#define JSON_FORMAT_NUMBER "    \"%s\": %d,\n"
#define JSON_FORMAT_NUMBER_NC "    \"%s\": %d\n"
#define JSON_FORMAT_STRING "    \"%s\": \"%s\",\n"
#define JSON_FORMAT_STRING_NC "    \"%s\": \"%s\"\n"
#define JSON_FORMAT_TAB_NUMBER "	\"%s\":	%d,\n"
#define JSON_FORMAT_TAB_NUMBER_NC "	\"%s\":	%d\n"
#define JSON_FORMAT_TAB_STRING "	\"%s\":	\"%s\",\n"
#define JSON_FORMAT_TAB_STRING_NC "	\"%s\":	\"%s\"\n"

static inline bool json_getString(cJSON *object, const char *key, char *dest) {
    cJSON *json_object = cJSON_GetObjectItem(object, key);
    if (json_object) {
        strncpy(dest, cJSON_GetStringValue(json_object), JSON_STRING_LEN - 1);
        return true;
    }
    return false;
}

static inline bool json_getBool(cJSON *object, const char *key, bool *dest) {
    cJSON *json_object = cJSON_GetObjectItem(object, key);
    if (json_object) {
        *dest = cJSON_IsTrue(json_object);
        return true;
    }
    return false;
}

static inline bool json_getInt(cJSON *object, const char *key, int *dest) {
    cJSON *json_object = cJSON_GetObjectItem(object, key);
    if (json_object) {
        *dest = (int) cJSON_GetNumberValue(json_object);
        return true;
    }
    return false;
}

static inline bool json_getDouble(cJSON *object, const char *key, double *dest) {
    cJSON *json_object = cJSON_GetObjectItem(object, key);
    if (json_object) {
        *dest = cJSON_GetNumberValue(json_object);
        return true;
    }
    return false;
}

static inline bool json_setString(cJSON *object, const char *key, const char *value) {
    cJSON *json_object = cJSON_GetObjectItem(object, key);
    if (json_object) {
        cJSON_SetValuestring(json_object, value);
        return true;
    }
    return false;
}

static inline bool json_forceSetString(cJSON *object, const char *key, const char *value) {
    cJSON *json_object = cJSON_GetObjectItem(object, key);

    if (json_object) {
        cJSON_SetValuestring(json_object, value);
        return true;
    }

    return cJSON_AddStringToObject(object, key, value);
}

/**
 * @brief Loads and parses a json file.
 *
 * @param file_path
 * @return cJSON* Root json object. Remember to cJSON_Delete the result.
 */
static inline cJSON *json_load(const char *file_path) {
    char *data = (char *) file_read(file_path);
    cJSON *tree = data ? cJSON_Parse(data) : NULL;
    free(data);
    return tree;
}

static inline void json_save(cJSON *object, char *file_path) {
    if (object == NULL || file_path == NULL)
        return;

    char *output = cJSON_Print(object);
    if (output == NULL)
        return;

    char tmp_path[700];
    snprintf(tmp_path, sizeof(tmp_path), "%s.tmp", file_path);
    FILE *fp = fopen(tmp_path, "wb");
    if (fp != NULL) {
        size_t len = strlen(output);
        bool ok = (len == 0 || fwrite(output, 1, len, fp) == len) && (fflush(fp) == 0);
        if (ok) {
            int fd = fileno(fp);
            if (fd >= 0) {
                (void) fsync(fd);
            }
        }
        if (fclose(fp) != 0) ok = false;
        if (!ok || rename(tmp_path, file_path) != 0) {
            remove(tmp_path);
        }
    }

    cJSON_free(output);
}

#endif // JSON_H__
