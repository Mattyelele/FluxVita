#include "photo.h"
#include <dirent.h>
#include <setjmp.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/stat.h>
#include <jpeglib.h>
#include "images.h"

#define MAX_FILE (20 * 1024 * 1024)
#define MAX_PNG_UPLOAD (8 * 1024 * 1024)
#define MAX_JPEG_PIXELS (24 * 1000 * 1000)
#define MAX_PNG_SIDE 4096
#define SCAN_DEPTH 3

/* ---------- finding pictures ---------- */

static const char *video_type(const char *name)
{
    const char *dot = strrchr(name, '.');
    if (!dot)
        return NULL;
    if (!strcasecmp(dot, ".mp4") || !strcasecmp(dot, ".m4v"))
        return "video/mp4";
    if (!strcasecmp(dot, ".mov"))
        return "video/quicktime";
    return !strcasecmp(dot, ".webm") ? "video/webm" : NULL;
}

bool photo_is_video(const char *path) { return video_type(path) != NULL; }

static bool media_name(const char *name)
{
    const char *dot = strrchr(name, '.');
    return video_type(name) || (dot && (!strcasecmp(dot, ".jpg") ||
           !strcasecmp(dot, ".jpeg") || !strcasecmp(dot, ".png")));
}

static int scan(const char *dir, PhotoFile *list, int count, int max, int depth)
{
    DIR *d = opendir(dir);
    if (!d)
        return count;
    size_t n = strlen(dir);
    const char *slash = n && (dir[n - 1] == ':' || dir[n - 1] == '/') ? "" : "/";
    struct dirent *e;
    while ((e = readdir(d))) {
        if (e->d_name[0] == '.')
            continue;
        char path[PHOTO_PATH];
        if ((size_t)snprintf(path, sizeof(path), "%s%s%s", dir, slash, e->d_name) >= sizeof(path))
            continue;
        struct stat st;
        if (stat(path, &st) != 0)
            continue;
        if (S_ISDIR(st.st_mode)) {
            if (depth > 1)
                count = scan(path, list, count, max, depth - 1);
            continue;
        }
        if (!media_name(e->d_name) || st.st_size <= 0)
            continue;
        int at = count;
        if (count == max) {
            at = 0;
            for (int i = 1; i < max; i++)
                if (list[i].mtime < list[at].mtime)
                    at = i;
            if (list[at].mtime >= (long long)st.st_mtime)
                continue;
        } else {
            count++;
        }
        strcpy(list[at].path, path);
        list[at].mtime = (long long)st.st_mtime;
        list[at].size = (long long)st.st_size;
    }
    closedir(d);
    return count;
}

int photo_scan(const char *root, PhotoFile *list, int count, int max)
{
    return max > 0 ? scan(root, list, count, max, SCAN_DEPTH) : 0;
}

static int newer(const void *a, const void *b)
{
    const PhotoFile *x = a, *y = b;
    if (x->mtime != y->mtime)
        return x->mtime < y->mtime ? 1 : -1;
    return strcmp(y->path, x->path);
}

void photo_sort(PhotoFile *list, int count)
{
    qsort(list, (size_t)count, sizeof(*list), newer);
}

/* ---------- loading ---------- */

static uint8_t *read_file(const char *path, size_t *len)
{
    FILE *f = fopen(path, "rb");
    if (!f)
        return NULL;
    uint8_t *data = NULL;
    long n = -1;
    if (fseek(f, 0, SEEK_END) == 0)
        n = ftell(f);
    if (n > 0 && n <= MAX_FILE && fseek(f, 0, SEEK_SET) == 0 && (data = malloc((size_t)n))) {
        if (fread(data, 1, (size_t)n, f) != (size_t)n) {
            free(data);
            data = NULL;
        }
    }
    fclose(f);
    *len = data ? (size_t)n : 0;
    return data;
}

static bool is_jpeg(const uint8_t *d, size_t n)
{
    return n > 3 && d[0] == 0xFF && d[1] == 0xD8 && d[2] == 0xFF;
}

static bool is_png(const uint8_t *d, size_t n)
{
    return n > 8 && !memcmp(d, "\x89PNG\r\n\x1a\n", 8);
}

static unsigned get16(const uint8_t *p, bool little)
{
    return little ? p[0] | p[1] << 8 : p[0] << 8 | p[1];
}

static unsigned long get32(const uint8_t *p, bool little)
{
    return little ? get16(p, true) | (unsigned long)get16(p + 2, true) << 16
                  : (unsigned long)get16(p, false) << 16 | get16(p + 2, false);
}

/* The EXIF orientation tag (1 to 8), which phone cameras use instead of
 * turning the pixels. 1 if there is none. */
static int orientation(const uint8_t *d, size_t n)
{
    size_t at = 2;
    while (at + 4 <= n && d[at] == 0xFF && d[at + 1] != 0xDA) {
        size_t size = get16(d + at + 2, false);
        if (size < 2 || at + 2 + size > n)
            break;
        if (d[at + 1] == 0xE1 && size >= 16 && !memcmp(d + at + 4, "Exif\0\0", 6)) {
            const uint8_t *t = d + at + 10;
            size_t len = size - 8;
            bool little = t[0] == 'I';
            unsigned long ifd = get32(t + 4, little);
            if (ifd > len - 2)
                break;
            unsigned entries = get16(t + ifd, little);
            for (unsigned i = 0; i < entries; i++) {
                size_t e = ifd + 2 + (size_t)i * 12;
                if (e + 12 > len)
                    break;
                if (get16(t + e, little) == 0x0112) {
                    unsigned v = get16(t + e + 8, little);
                    return v >= 1 && v <= 8 ? (int)v : 1;
                }
            }
        }
        at += 2 + size;
    }
    return 1;
}

/* libjpeg's default is to exit() on a bad file. */
typedef struct {
    struct jpeg_error_mgr base;
    jmp_buf jump;
} JpegError;

static void jpeg_failed(j_common_ptr c)
{
    longjmp(((JpegError *)c->err)->jump, 1);
}

static void jpeg_quiet(j_common_ptr c) { (void)c; }

static struct jpeg_error_mgr *catch_errors(JpegError *e)
{
    jpeg_std_error(&e->base);
    e->base.error_exit = jpeg_failed;
    e->base.output_message = jpeg_quiet;
    return &e->base;
}

/* Decodes to RGBA, letting libjpeg shrink it while it stays over "want". */
static uint8_t *jpeg_decode(const uint8_t *data, size_t len, int want, int *w, int *h)
{
    struct jpeg_decompress_struct c;
    JpegError err;
    uint8_t *volatile pixels = NULL;
    uint8_t *volatile line = NULL;

    c.err = catch_errors(&err);
    if (setjmp(err.jump)) {
        jpeg_destroy_decompress(&c);
        free(pixels);
        free(line);
        return NULL;
    }
    jpeg_create_decompress(&c);
    jpeg_mem_src(&c, (unsigned char *)data, len);
    jpeg_read_header(&c, TRUE);
    if ((unsigned long long)c.image_width * c.image_height > MAX_JPEG_PIXELS)
        longjmp(err.jump, 1);
    unsigned longest = c.image_width > c.image_height ? c.image_width : c.image_height;
    c.scale_num = 1;
    c.scale_denom = 1;
    while (c.scale_denom < 8 && longest / (c.scale_denom * 2) >= (unsigned)want)
        c.scale_denom *= 2;
    c.out_color_space = JCS_RGB;
    jpeg_start_decompress(&c);
    int width = (int)c.output_width, height = (int)c.output_height;
    pixels = malloc((size_t)width * height * 4);
    line = malloc((size_t)width * 3);
    if (!pixels || !line)
        longjmp(err.jump, 1);
    while (c.output_scanline < c.output_height) {
        uint8_t *out = pixels + (size_t)c.output_scanline * width * 4;
        JSAMPROW row = line;
        if (jpeg_read_scanlines(&c, &row, 1) != 1)
            longjmp(err.jump, 1);
        for (int x = 0; x < width; x++) {
            memcpy(out + x * 4, line + x * 3, 3);
            out[x * 4 + 3] = 255;
        }
    }
    jpeg_finish_decompress(&c);
    jpeg_destroy_decompress(&c);
    free(line);
    *w = width;
    *h = height;
    return pixels;
}

/* Box filter down to fit; returns the input if it already does. */
static uint8_t *shrink(uint8_t *src, int *w, int *h, int max_w, int max_h)
{
    int sw = *w, sh = *h, dw = sw, dh = sh;
    if (dw > max_w) {
        dh = (int)((long long)dh * max_w / dw);
        dw = max_w;
    }
    if (dh > max_h) {
        dw = (int)((long long)dw * max_h / dh);
        dh = max_h;
    }
    if (dw < 1) dw = 1;
    if (dh < 1) dh = 1;
    if (dw == sw && dh == sh)
        return src;
    uint8_t *dst = malloc((size_t)dw * dh * 4);
    if (!dst) {
        free(src);
        return NULL;
    }
    for (int y = 0; y < dh; y++) {
        int y0 = (int)((long long)y * sh / dh), y1 = (int)((long long)(y + 1) * sh / dh);
        for (int x = 0; x < dw; x++) {
            int x0 = (int)((long long)x * sw / dw), x1 = (int)((long long)(x + 1) * sw / dw);
            unsigned sum[3] = {0}, n = 0;
            for (int j = y0; j < y1; j++)
                for (int i = x0; i < x1; i++, n++) {
                    const uint8_t *p = src + ((size_t)j * sw + i) * 4;
                    for (int k = 0; k < 3; k++)
                        sum[k] += p[k];
                }
            uint8_t *q = dst + ((size_t)y * dw + x) * 4;
            for (int k = 0; k < 3; k++)
                q[k] = (uint8_t)(sum[k] / n);
            q[3] = 255;
        }
    }
    free(src);
    *w = dw;
    *h = dh;
    return dst;
}

static uint8_t *turn(uint8_t *src, int *w, int *h, int how)
{
    if (how <= 1)
        return src;
    int sw = *w, sh = *h;
    int dw = how >= 5 ? sh : sw, dh = how >= 5 ? sw : sh;
    uint8_t *dst = malloc((size_t)dw * dh * 4);
    if (!dst) {
        free(src);
        return NULL;
    }
    for (int y = 0; y < dh; y++)
        for (int x = 0; x < dw; x++) {
            int sx = x, sy = y;
            switch (how) {
            case 2: sx = sw - 1 - x; break;
            case 3: sx = sw - 1 - x; sy = sh - 1 - y; break;
            case 4: sy = sh - 1 - y; break;
            case 5: sx = y; sy = x; break;
            case 6: sx = y; sy = sh - 1 - x; break;
            case 7: sx = sw - 1 - y; sy = sh - 1 - x; break;
            case 8: sx = sw - 1 - y; sy = x; break;
            }
            memcpy(dst + ((size_t)y * dw + x) * 4, src + ((size_t)sy * sw + sx) * 4, 4);
        }
    free(src);
    *w = dw;
    *h = dh;
    return dst;
}

static uint8_t *load_jpeg(const uint8_t *data, size_t len, int max_w, int max_h, int *w, int *h)
{
    int how = orientation(data, len);
    if (how >= 5) {             /* the box applies after turning */
        int t = max_w;
        max_w = max_h;
        max_h = t;
    }
    uint8_t *p = jpeg_decode(data, len, max_w > max_h ? max_w : max_h, w, h);
    if (p)
        p = shrink(p, w, h, max_w, max_h);
    if (p)
        p = turn(p, w, h, how);
    return p;
}

uint8_t *photo_load(const char *path, int max_w, int max_h, int *w, int *h)
{
    size_t len;
    uint8_t *data = read_file(path, &len), *pixels = NULL;
    if (!data)
        return NULL;
    if (is_jpeg(data, len))
        pixels = load_jpeg(data, len, max_w, max_h, w, h);
    else if (is_png(data, len))
        pixels = img_decode_sized(data, len, max_w, max_h, MAX_PNG_SIDE, false, w, h);
    free(data);
    return pixels;
}

/* ---------- writing ---------- */

static bool jpeg_encode(const uint8_t *rgba, int w, int h, unsigned char **out, size_t *out_len)
{
    struct jpeg_compress_struct c;
    JpegError err;
    unsigned char *buffer = NULL;
    unsigned long size = 0;
    uint8_t *volatile line = NULL;

    c.err = catch_errors(&err);
    if (setjmp(err.jump)) {
        /* The buffer is not recoverable here; this only happens out of memory. */
        jpeg_destroy_compress(&c);
        free(line);
        return false;
    }
    jpeg_create_compress(&c);
    jpeg_mem_dest(&c, &buffer, &size);
    c.image_width = (JDIMENSION)w;
    c.image_height = (JDIMENSION)h;
    c.input_components = 3;
    c.in_color_space = JCS_RGB;
    jpeg_set_defaults(&c);
    jpeg_set_quality(&c, 85, TRUE);
    line = malloc((size_t)w * 3);
    if (!line)
        longjmp(err.jump, 1);
    jpeg_start_compress(&c, TRUE);
    while (c.next_scanline < c.image_height) {
        const uint8_t *in = rgba + (size_t)c.next_scanline * w * 4;
        for (int x = 0; x < w; x++)
            memcpy(line + x * 3, in + x * 4, 3);
        JSAMPROW row = line;
        jpeg_write_scanlines(&c, &row, 1);
    }
    jpeg_finish_compress(&c);
    jpeg_destroy_compress(&c);
    free(line);
    *out = buffer;
    *out_len = size;
    return buffer != NULL;
}

bool photo_save_jpeg(const char *path, const uint8_t *rgba, int w, int h)
{
    unsigned char *data;
    size_t len;
    if (!jpeg_encode(rgba, w, h, &data, &len))
        return false;
    FILE *f = fopen(path, "wb");
    bool ok = f && fwrite(data, 1, len, f) == len;
    if (f && fclose(f) != 0)
        ok = false;
    if (!ok)
        remove(path);
    free(data);
    return ok;
}

/* The file's name with anything unusual replaced, and the given extension. */
static void upload_name(char *out, size_t size, const char *path, const char *ext)
{
    const char *base = strrchr(path, '/');
    if (!base)
        base = strrchr(path, ':');
    base = base ? base + 1 : path;
    const char *dot = strrchr(base, '.');
    size_t n = dot ? (size_t)(dot - base) : strlen(base), i;
    for (i = 0; i < n && i + strlen(ext) + 1 < size; i++) {
        char c = base[i];
        bool plain = (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
                     (c >= '0' && c <= '9') || c == '-' || c == '_';
        out[i] = plain ? c : '_';
    }
    if (!i)
        out[i++] = 'p';
    snprintf(out + i, size - i, "%s", ext);
}

const char *photo_prepare(const char *path, Upload *out)
{
    memset(out, 0, sizeof(*out));
    const char *video = video_type(path);
    if (video) {
        struct stat st;
        if (stat(path, &st) != 0 || st.st_size <= 0)
            return "Could not read that file";
        if (st.st_size > VIDEO_MAX_UPLOAD)
            return "That video is over the 25 MB limit";
        out->len = (size_t)st.st_size;
        out->mime = video;
        const char *dot = strrchr(path, '.');
        char ext[8];
        snprintf(ext, sizeof(ext), "%s", dot);
        for (char *c = ext; *c; c++)
            if (*c >= 'A' && *c <= 'Z')
                *c += 'a' - 'A';
        upload_name(out->name, sizeof(out->name), path, ext);
        return NULL;
    }
    size_t len;
    uint8_t *data = read_file(path, &len);
    if (!data)
        return "Could not read that file";
    if (is_png(data, len)) {
        if (len > MAX_PNG_UPLOAD) {
            free(data);
            return "That PNG is over 8 MB";
        }
        out->data = data;
        out->len = len;
        out->mime = "image/png";
        upload_name(out->name, sizeof(out->name), path, ".png");
        return NULL;
    }
    int w, h;
    uint8_t *pixels = is_jpeg(data, len)
        ? load_jpeg(data, len, PHOTO_SEND_SIDE, PHOTO_SEND_SIDE, &w, &h) : NULL;
    free(data);
    if (!pixels)
        return "Could not open that picture";
    bool ok = jpeg_encode(pixels, w, h, &out->data, &out->len);
    free(pixels);
    if (!ok)
        return "Not enough memory to prepare it";
    out->mime = "image/jpeg";
    upload_name(out->name, sizeof(out->name), path, ".jpg");
    return NULL;
}
