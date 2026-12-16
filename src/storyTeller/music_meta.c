#include "music_meta.h"

#include <stdio.h>
#include <string.h>
#include <strings.h>

bool music_meta_isMp3File(const char *fileName) {
    if (fileName == NULL) {
        return false;
    }
    size_t len = strlen(fileName);
    return len >= 4 && strcasecmp(fileName + len - 4, ".mp3") == 0;
}

bool music_meta_isNewAlbum(const char *fileName, char *lastAlbum, size_t lastAlbumSize) {
    if (fileName == NULL || lastAlbum == NULL || lastAlbumSize == 0) {
        return false;
    }
    char albumName[256];
    const char *first = strchr(fileName, '_');
    const char *second = (first != NULL) ? strchr(first + 1, '_') : NULL;

    if (second != NULL) {
        size_t len = (size_t) (second - fileName);
        if (len >= sizeof(albumName)) {
            len = sizeof(albumName) - 1;
        }
        memcpy(albumName, fileName, len);
        albumName[len] = '\0';
    } else {
        strcpy(albumName, "_default_");
    }

    if (strcmp(albumName, lastAlbum) == 0) {
        return false;
    }

    snprintf(lastAlbum, lastAlbumSize, "%s", albumName);
    return true;
}

void music_meta_parseTrack(
    const char *fileName,
    char *writeTitle, size_t titleSize,
    char *writeArtist, size_t artistSize,
    char *fileImageName, size_t imgSize
) {
    if (writeTitle && titleSize > 0) writeTitle[0] = '\0';
    if (writeArtist && artistSize > 0) writeArtist[0] = '\0';
    if (fileImageName && imgSize > 0) fileImageName[0] = '\0';
    if (fileName == NULL) {
        return;
    }

    char imageName[256];
    char imageNameCopy[256];
    size_t len = strlen(fileName);
    if (len >= 4 && strcasecmp(fileName + len - 4, ".mp3") == 0) {
        len -= 4;
    }
    if (len >= sizeof(imageName) - 5) {
        len = sizeof(imageName) - 5;
    }
    memcpy(imageName, fileName, len);
    imageName[len] = '\0';
    strcpy(imageNameCopy, imageName);

    if (fileImageName && imgSize > 0) {
        snprintf(fileImageName, imgSize, "%s.png", imageName);
    }

    char *savePtr = NULL;
    char *artist = strtok_r(imageNameCopy, "_", &savePtr);
    char *album = strtok_r(NULL, "_", &savePtr);
    char *track = strtok_r(NULL, "_", &savePtr);
    char *title = strtok_r(NULL, "_", &savePtr);

    if (artist != NULL && album != NULL && track != NULL && title != NULL) {
        if (writeTitle && titleSize > 0) snprintf(writeTitle, titleSize, "%s. %s", track, title);
        if (writeArtist && artistSize > 0) snprintf(writeArtist, artistSize, "%s - %s", artist, album);
    } else if (artist != NULL && album != NULL && track != NULL) {
        if (writeTitle && titleSize > 0) snprintf(writeTitle, titleSize, "%s", track);
        if (writeArtist && artistSize > 0) snprintf(writeArtist, artistSize, "%s - %s", artist, album);
    } else if (artist != NULL && album != NULL) {
        if (writeTitle && titleSize > 0) snprintf(writeTitle, titleSize, "%s", album);
        if (writeArtist && artistSize > 0) snprintf(writeArtist, artistSize, "%s", artist);
    } else {
        const char *dash = strstr(imageName, " - ");
        if (dash != NULL) {
            size_t artistLen = (size_t) (dash - imageName);
            if (writeArtist && artistSize > 0) {
                if (artistLen >= artistSize) artistLen = artistSize - 1;
                memcpy(writeArtist, imageName, artistLen);
                writeArtist[artistLen] = '\0';
            }
            if (writeTitle && titleSize > 0) {
                snprintf(writeTitle, titleSize, "%s", dash + 3);
            }
        } else {
            if (writeTitle && titleSize > 0) {
                snprintf(writeTitle, titleSize, "%s", imageName);
            }
        }
    }
}
