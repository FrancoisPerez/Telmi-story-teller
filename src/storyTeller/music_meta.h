#ifndef STORYTELLER_MUSIC_META_H__
#define STORYTELLER_MUSIC_META_H__

#include <stdbool.h>
#include <stddef.h>

bool music_meta_isMp3File(const char *fileName);
bool music_meta_isNewAlbum(const char *fileName, char *lastAlbum, size_t lastAlbumSize);
void music_meta_parseTrack(
    const char *fileName,
    char *writeTitle, size_t titleSize,
    char *writeArtist, size_t artistSize,
    char *fileImageName, size_t imgSize
);

#endif // STORYTELLER_MUSIC_META_H__
