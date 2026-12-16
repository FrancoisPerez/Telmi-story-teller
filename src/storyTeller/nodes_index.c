#include "nodes_index.h"

#include <stdlib.h>
#include <string.h>

static int nodes_entryCmp(const void *a, const void *b) {
    const StoryNodeEntry *ea = (const StoryNodeEntry *) a;
    const StoryNodeEntry *eb = (const StoryNodeEntry *) b;
    return strcmp(ea->key, eb->key);
}

static int nodes_keySearchCmp(const void *keyPtr, const void *entryPtr) {
    const char *key = (const char *) keyPtr;
    const StoryNodeEntry *entry = (const StoryNodeEntry *) entryPtr;
    return strcmp(key, entry->key);
}

static void nodes_buildSection(cJSON *obj, StoryNodeEntry **outEntries, size_t *outCount) {
    *outEntries = NULL;
    *outCount = 0;
    if (obj == NULL || !cJSON_IsObject(obj)) {
        return;
    }
    size_t count = 0;
    for (cJSON *child = obj->child; child != NULL; child = child->next) {
        if (child->string != NULL) {
            count++;
        }
    }
    if (count == 0) {
        return;
    }
    StoryNodeEntry *entries = (StoryNodeEntry *) malloc(count * sizeof(StoryNodeEntry));
    if (entries == NULL) {
        return;
    }
    size_t i = 0;
    for (cJSON *child = obj->child; child != NULL; child = child->next) {
        if (child->string != NULL) {
            entries[i].key = child->string;
            entries[i].node = child;
            i++;
        }
    }
    qsort(entries, count, sizeof(StoryNodeEntry), nodes_entryCmp);
    *outEntries = entries;
    *outCount = count;
}

void nodes_index_init(StoryNodeIndex *idx) {
    if (idx == NULL) {
        return;
    }
    idx->stages = NULL;
    idx->stageCount = 0;
    idx->actions = NULL;
    idx->actionCount = 0;
}

void nodes_index_clear(StoryNodeIndex *idx) {
    if (idx == NULL) {
        return;
    }
    free(idx->stages);
    free(idx->actions);
    idx->stages = NULL;
    idx->stageCount = 0;
    idx->actions = NULL;
    idx->actionCount = 0;
}

void nodes_index_build(StoryNodeIndex *idx, cJSON *storyJson) {
    if (idx == NULL) {
        return;
    }
    nodes_index_clear(idx);
    if (storyJson == NULL) {
        return;
    }
    nodes_buildSection(cJSON_GetObjectItem(storyJson, "stages"), &idx->stages, &idx->stageCount);
    nodes_buildSection(cJSON_GetObjectItem(storyJson, "actions"), &idx->actions, &idx->actionCount);
}

static cJSON *nodes_lookup(const StoryNodeEntry *entries, size_t count, const char *key) {
    if (entries == NULL || count == 0 || key == NULL || key[0] == '\0') {
        return NULL;
    }
    StoryNodeEntry *found = (StoryNodeEntry *) bsearch(key, entries, count, sizeof(StoryNodeEntry), nodes_keySearchCmp);
    return found != NULL ? found->node : NULL;
}

cJSON *nodes_index_findStage(const StoryNodeIndex *idx, const char *key) {
    if (idx == NULL) {
        return NULL;
    }
    return nodes_lookup(idx->stages, idx->stageCount, key);
}

cJSON *nodes_index_findAction(const StoryNodeIndex *idx, const char *key) {
    if (idx == NULL) {
        return NULL;
    }
    return nodes_lookup(idx->actions, idx->actionCount, key);
}
