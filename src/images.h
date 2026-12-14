/* Downloads and decodes PNGs on a background thread, with a small cache.
 * Portable (pthread, libcurl, libpng); the front end turns pixels into
 * textures. All functions except the worker run on the UI thread. */
#ifndef IMAGES_H
#define IMAGES_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define IMG_SLOTS 64
#define IMG_URL_LEN 768

typedef enum { IMG_EMPTY, IMG_QUEUED, IMG_LOADING, IMG_DECODED, IMG_READY, IMG_FAILED } ImgState;

typedef struct {
    ImgState state;
    char url[IMG_URL_LEN];
    int max_w, max_h;
    bool circle;
    int w, h;
    uint8_t *pixels;     /* RGBA, set while IMG_DECODED */
    void *texture;       /* set by the front end, then IMG_READY */
    unsigned used;       /* frame it was last asked for */
    unsigned failed_at;
    int slot;
} Image;

typedef struct {
    const char *ca_file;
    bool allow_insecure;                 /* tests only */
    void (*release)(void *texture);      /* frees a texture on eviction */
    void (*log)(const char *line);       /* never given a URL */
} ImgConfig;

int  img_start(const ImgConfig *config);
void img_stop(void);
void img_frame(void);                    /* call once per drawn frame */

/* Asks for an image. Returns NULL while the cache is full of images in use,
 * else a copy of its entry that is valid until the next call. A failed image
 * is tried again after about 30 seconds.
 * In state IMG_DECODED the caller makes a texture and calls img_uploaded(). */
const Image *img_want(const char *url, int max_w, int max_h, bool circle);
void img_uploaded(const Image *image, void *texture);

/* Like img_decode, but accepting sources up to max_source pixels a side. */
uint8_t *img_decode_sized(const void *data, size_t len, int max_w, int max_h,
                          int max_source, bool circle, int *w, int *h);

/* Decodes and shrinks to fit; used by the worker and the tests. */
uint8_t *img_decode(const void *data, size_t len, int max_w, int max_h,
                    bool circle, int *w, int *h);

#endif
