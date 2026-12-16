#ifndef STORYTELLER_NODES_INDEX_H__
#define STORYTELLER_NODES_INDEX_H__

#include <stddef.h>
#include "cjson/cJSON.h"

typedef struct {
    const char *key;
    cJSON *node;
} StoryNodeEntry;

typedef struct {
    StoryNodeEntry *stages;
    size_t stageCount;
    StoryNodeEntry *actions;
    size_t actionCount;
} StoryNodeIndex;

void nodes_index_init(StoryNodeIndex *idx);
void nodes_index_clear(StoryNodeIndex *idx);
void nodes_index_build(StoryNodeIndex *idx, cJSON *storyJson);
cJSON *nodes_index_findStage(const StoryNodeIndex *idx, const char *key);
cJSON *nodes_index_findAction(const StoryNodeIndex *idx, const char *key);

#endif // STORYTELLER_NODES_INDEX_H__
