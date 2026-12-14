/* Pictures and videos on disk: finding them, loading pictures for a preview and
 * preparing files for upload. Portable (libjpeg, libpng), so it is tested on a PC. */
#ifndef PHOTO_H
#define PHOTO_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define PHOTO_PATH 512
#define PHOTO_SEND_SIDE 1280    /* longest side of an uploaded photo */
#define VIDEO_MAX_UPLOAD (25 * 1024 * 1024)     /* Fluxer's default limit */

typedef struct {
    char path[PHOTO_PATH];
    long long mtime, size;
} PhotoFile;

typedef struct {
    unsigned char *data;        /* malloc'd; NULL means send the file as it is */
    size_t len;
    char name[64];
    const char *mime;
} Upload;

bool photo_is_video(const char *path);

/* Adds the .jpg, .png and video files under root to a list of "count" entries, and
 * returns the new count. When the list is full the oldest entries give way. */
int photo_scan(const char *root, PhotoFile *list, int count, int max);
void photo_sort(PhotoFile *list, int count);    /* newest first */

/* RGBA pixels shrunk to fit and turned the right way up; NULL if unreadable. */
uint8_t *photo_load(const char *path, int max_w, int max_h, int *w, int *h);

/* Videos are sent as they are, straight from the file. Photos are re-encoded smaller, which also drops their metadata (such as
 * where they were taken). PNGs go as they are. Returns NULL, or what is wrong. */
const char *photo_prepare(const char *path, Upload *out);

bool photo_save_jpeg(const char *path, const uint8_t *rgba, int w, int h);

#endif
