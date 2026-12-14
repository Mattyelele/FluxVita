#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <pthread.h>
#include <curl/curl.h>
#include <png.h>
#include "images.h"

#define MAX_DOWNLOAD (3 * 1024 * 1024)
#define MAX_SOURCE_SIDE 1024

static ImgConfig cfg;
static Image slots[IMG_SLOTS];
static pthread_mutex_t lock = PTHREAD_MUTEX_INITIALIZER;
static pthread_t thread;
static volatile bool quit, running;
static unsigned frame;
static Image view;      /* copy handed to the UI thread, made under the lock */

typedef struct { uint8_t *data; size_t len; } Download;

uint8_t *img_decode_sized(const void *data, size_t len, int max_w, int max_h,
                          int max_source, bool circle, int *out_w, int *out_h)
{
    png_image png;
    memset(&png, 0, sizeof(png));
    png.version = PNG_IMAGE_VERSION;
    if (!png_image_begin_read_from_memory(&png, data, len))
        return NULL;
    int sw = (int)png.width, sh = (int)png.height;
    if (sw < 1 || sh < 1 || sw > max_source || sh > max_source) {
        png_image_free(&png);
        return NULL;
    }
    png.format = PNG_FORMAT_RGBA;
    uint8_t *src = malloc(PNG_IMAGE_SIZE(png));
    if (!src || !png_image_finish_read(&png, NULL, src, 0, NULL)) {
        png_image_free(&png);
        free(src);
        return NULL;
    }

    int w = sw, h = sh;
    if (w > max_w) {
        h = h * max_w / w;
        w = max_w;
    }
    if (h > max_h) {
        w = w * max_h / h;
        h = max_h;
    }
    if (w < 1) w = 1;
    if (h < 1) h = 1;

    uint8_t *dst = malloc((size_t)w * h * 4);
    if (!dst) {
        free(src);
        return NULL;
    }
    /* Box filter: average the source pixels behind each destination pixel. */
    for (int y = 0; y < h; y++) {
        int y0 = y * sh / h, y1 = (y + 1) * sh / h;
        if (y1 <= y0) y1 = y0 + 1;
        for (int x = 0; x < w; x++) {
            int x0 = x * sw / w, x1 = (x + 1) * sw / w;
            if (x1 <= x0) x1 = x0 + 1;
            unsigned sum[4] = {0}, n = 0;
            for (int j = y0; j < y1; j++)
                for (int i = x0; i < x1; i++, n++) {
                    const uint8_t *p = src + (j * sw + i) * 4;
                    for (int k = 0; k < 3; k++)
                        sum[k] += p[k] * p[3];
                    sum[3] += p[3];
                }
            uint8_t *q = dst + (y * w + x) * 4;
            for (int k = 0; k < 3; k++)
                q[k] = sum[3] ? (uint8_t)(sum[k] / sum[3]) : 0;
            q[3] = (uint8_t)(sum[3] / n);
            if (circle) {
                /* distance from the centre, in half-pixels */
                int dx = 2 * x + 1 - w, dy = 2 * y + 1 - h;
                if (dx * dx + dy * dy > w * w)
                    q[3] = 0;
            }
        }
    }
    free(src);
    *out_w = w;
    *out_h = h;
    return dst;
}

uint8_t *img_decode(const void *data, size_t len, int max_w, int max_h,
                    bool circle, int *out_w, int *out_h)
{
    return img_decode_sized(data, len, max_w, max_h, MAX_SOURCE_SIDE, circle, out_w, out_h);
}

static size_t on_data(char *p, size_t size, size_t n, void *user)
{
    Download *d = user;
    size_t add = size * n;
    if (d->len + add > MAX_DOWNLOAD)
        return 0;
    uint8_t *bigger = realloc(d->data, d->len + add);
    if (!bigger)
        return 0;
    d->data = bigger;
    memcpy(d->data + d->len, p, add);
    d->len += add;
    return add;
}

static int on_progress(void *u, curl_off_t a, curl_off_t b, curl_off_t c, curl_off_t e)
{
    (void)u; (void)a; (void)b; (void)c; (void)e;
    return quit;
}

static void report(const char *what, long code)
{
    char line[128];
    snprintf(line, sizeof(line), "image: %s %ld", what, code);
    if (cfg.log)
        cfg.log(line);
}

/* No Authorization header: media URLs don't need one. */
static bool download(CURL *c, const char *url, Download *d)
{
    if (strncmp(url, "https://", 8) != 0 &&
        !(cfg.allow_insecure && strncmp(url, "http://", 7) == 0))
        return false;
    curl_easy_reset(c);
    curl_easy_setopt(c, CURLOPT_URL, url);
    curl_easy_setopt(c, CURLOPT_USERAGENT, "FluxVita/2.4 (PS Vita homebrew)");
    curl_easy_setopt(c, CURLOPT_CAINFO, cfg.ca_file);
    curl_easy_setopt(c, CURLOPT_NOSIGNAL, 1L);
    curl_easy_setopt(c, CURLOPT_CONNECTTIMEOUT, 10L);
    curl_easy_setopt(c, CURLOPT_TIMEOUT, 20L);
    curl_easy_setopt(c, CURLOPT_WRITEFUNCTION, on_data);
    curl_easy_setopt(c, CURLOPT_WRITEDATA, d);
    curl_easy_setopt(c, CURLOPT_NOPROGRESS, 0L);
    curl_easy_setopt(c, CURLOPT_XFERINFOFUNCTION, on_progress);
    CURLcode rc = curl_easy_perform(c);
    long status = 0;
    if (rc != CURLE_OK) {
        report("curl error", rc);
        return false;
    }
    curl_easy_getinfo(c, CURLINFO_RESPONSE_CODE, &status);
    if (status != 200)
        report("HTTP", status);
    return status == 200;
}

static void *worker(void *arg)
{
    (void)arg;
    CURL *c = curl_easy_init();
    while (!quit && c) {
        Image *next = NULL;
        char url[IMG_URL_LEN];
        int max_w = 0, max_h = 0;
        bool circle = false;

        pthread_mutex_lock(&lock);
        for (int i = 0; i < IMG_SLOTS; i++)     /* most recently seen first */
            if (slots[i].state == IMG_QUEUED && (!next || slots[i].used > next->used))
                next = &slots[i];
        if (next) {
            next->state = IMG_LOADING;          /* a loading slot is never evicted */
            strcpy(url, next->url);
            max_w = next->max_w;
            max_h = next->max_h;
            circle = next->circle;
        }
        pthread_mutex_unlock(&lock);

        if (!next) {
            usleep(30 * 1000);
            continue;
        }
        Download d = {0};
        uint8_t *pixels = NULL;
        int w = 0, h = 0;
        if (download(c, url, &d)) {
            pixels = img_decode(d.data, d.len, max_w, max_h, circle, &w, &h);
            if (!pixels)
                report("could not decode, bytes", (long)d.len);
        }
        free(d.data);

        pthread_mutex_lock(&lock);
        next->pixels = pixels;
        next->w = w;
        next->h = h;
        next->state = pixels ? IMG_DECODED : IMG_FAILED;
        next->failed_at = frame;
        pthread_mutex_unlock(&lock);
    }
    if (c)
        curl_easy_cleanup(c);
    return NULL;
}

int img_start(const ImgConfig *config)
{
    cfg = *config;
    quit = false;
    pthread_attr_t attr;
    pthread_attr_init(&attr);
    pthread_attr_setstacksize(&attr, 512 * 1024);
    running = pthread_create(&thread, &attr, worker, NULL) == 0;
    pthread_attr_destroy(&attr);
    return running ? 0 : -1;
}

static void clear_slot(Image *s)
{
    if (s->texture && cfg.release)
        cfg.release(s->texture);
    free(s->pixels);
    memset(s, 0, sizeof(*s));
}

void img_stop(void)
{
    quit = true;
    if (running)
        pthread_join(thread, NULL);
    running = false;
    for (int i = 0; i < IMG_SLOTS; i++)
        clear_slot(&slots[i]);
}

void img_frame(void)
{
    pthread_mutex_lock(&lock);
    frame++;
    pthread_mutex_unlock(&lock);
}

const Image *img_want(const char *url, int max_w, int max_h, bool circle)
{
    if (!*url || strlen(url) >= IMG_URL_LEN)
        return NULL;
    Image *found = NULL, *spare = NULL;

    pthread_mutex_lock(&lock);
    for (int i = 0; i < IMG_SLOTS && !found; i++) {
        Image *s = &slots[i];
        if (s->state != IMG_EMPTY && s->max_w == max_w && s->max_h == max_h && !strcmp(s->url, url))
            found = s;
        /* Reusable: empty, or the oldest one not shown this frame. */
        else if (s->state == IMG_EMPTY) {
            if (!spare || spare->state != IMG_EMPTY)
                spare = s;
        } else if (s->state != IMG_LOADING && s->used != frame &&
                   (!spare || (spare->state != IMG_EMPTY && s->used < spare->used))) {
            spare = s;
        }
    }
    if (!found && spare) {
        clear_slot(spare);
        found = spare;
        strcpy(found->url, url);
        found->max_w = max_w;
        found->max_h = max_h;
        found->circle = circle;
        found->state = IMG_QUEUED;
    }
    if (found) {
        if (found->state == IMG_FAILED && frame - found->failed_at > 1800)
            found->state = IMG_QUEUED;
        found->used = frame;
        view = *found;
        view.slot = (int)(found - slots);
    }
    pthread_mutex_unlock(&lock);
    return found ? &view : NULL;
}

void img_uploaded(const Image *image, void *texture)
{
    Image *s = &slots[image->slot];
    pthread_mutex_lock(&lock);
    free(s->pixels);
    s->pixels = NULL;
    s->texture = texture;
    s->state = texture ? IMG_READY : IMG_FAILED;
    s->failed_at = frame;
    pthread_mutex_unlock(&lock);
}
