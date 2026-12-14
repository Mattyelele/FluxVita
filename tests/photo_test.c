/* Finding, loading and preparing pictures and videos. */
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <sys/stat.h>
#include "photo.h"

static char dir[] = "/tmp/fvphoto.XXXXXX";

static const char *at(const char *name)
{
    static char path[4][PHOTO_PATH];
    static int n;
    n = (n + 1) % 4;
    snprintf(path[n], PHOTO_PATH, "%s/%s", dir, name);
    return path[n];
}

static void put(const char *name, const void *data, size_t len)
{
    FILE *f = fopen(at(name), "wb");
    assert(f && fwrite(data, 1, len, f) == len);
    fclose(f);
}

static size_t get(const char *path, unsigned char *out, size_t size)
{
    FILE *f = fopen(path, "rb");
    assert(f);
    size_t n = fread(out, 1, size, f);
    fclose(f);
    return n;
}

int main(void)
{
    assert(mkdtemp(dir));

    /* A 2000x1000 picture, red on the left and blue on the right. */
    int W = 2000, H = 1000, w, h;
    uint8_t *px = malloc((size_t)W * H * 4);
    for (int y = 0; y < H; y++)
        for (int x = 0; x < W; x++) {
            uint8_t *p = px + (y * W + x) * 4;
            p[0] = x < W / 2 ? 255 : 0;
            p[1] = 0;
            p[2] = x < W / 2 ? 0 : 255;
            p[3] = 255;
        }
    assert(photo_save_jpeg(at("a.jpg"), px, W, H));
    free(px);

    uint8_t *got = photo_load(at("a.jpg"), 928, 420, &w, &h);
    assert(got && w == 840 && h == 420);
    assert(got[0] > 200 && got[2] < 60 && got[(w - 1) * 4 + 2] > 200);
    free(got);

    Upload u;
    assert(!photo_prepare(at("a.jpg"), &u));
    assert(u.data && !strcmp(u.mime, "image/jpeg") && !strcmp(u.name, "a.jpg"));
    put("small.jpg", u.data, u.len);
    free(u.data);
    got = photo_load(at("small.jpg"), 5000, 5000, &w, &h);
    assert(got && w == 1280 && h == 640);
    free(got);

    /* Add an EXIF "turn me a quarter clockwise" tag: red ends up on top. */
    static unsigned char file[600000], tagged[600100];
    size_t n = get(at("a.jpg"), file, sizeof(file));
    static const unsigned char exif[] = {
        0xFF, 0xE1, 0, 34, 'E', 'x', 'i', 'f', 0, 0, 'I', 'I', 42, 0, 8, 0, 0, 0,
        1, 0, 0x12, 0x01, 3, 0, 1, 0, 0, 0, 6, 0, 0, 0, 0, 0, 0, 0};
    memcpy(tagged, file, 2);
    memcpy(tagged + 2, exif, sizeof(exif));
    memcpy(tagged + 2 + sizeof(exif), file + 2, n - 2);
    put("turned.JPG", tagged, n + sizeof(exif));
    got = photo_load(at("turned.JPG"), 928, 420, &w, &h);
    assert(got && w == 210 && h == 420);
    assert(got[0] > 200 && got[(size_t)(h - 1) * w * 4 + 2] > 200);
    free(got);
    assert(!photo_prepare(at("turned.JPG"), &u));
    assert(!memmem(u.data, u.len, "Exif", 4));      /* metadata is dropped */
    free(u.data);

    /* Damaged and hostile input must fail cleanly. */
    put("cut.jpg", file, 100);
    got = photo_load(at("cut.jpg"), 100, 100, &w, &h);
    free(got);
    put("junk.jpg", "\xff\xd8\xff\xe1\x00\x10" "Exif\0\0II*\0\xff\xff\xff\xff", 20);
    assert(!photo_load(at("junk.jpg"), 100, 100, &w, &h));
    assert(photo_prepare(at("junk.jpg"), &u));
    assert(photo_prepare(at("missing.jpg"), &u));

    /* Videos go from the file, within the size limit. */
    mkdir(at("sub"), 0777);
    put("sub/My clip!.MP4", "not really a video", 18);
    assert(photo_is_video(at("sub/My clip!.MP4")));
    assert(!photo_prepare(at("sub/My clip!.MP4"), &u));
    assert(!u.data && u.len == 18 && !strcmp(u.mime, "video/mp4"));
    assert(!strcmp(u.name, "My_clip_.mp4"));
    put("big.mp4", "x", 1);
    assert(truncate(at("big.mp4"), VIDEO_MAX_UPLOAD + 1) == 0);
    assert(strstr(photo_prepare(at("big.mp4"), &u), "25 MB"));
    put("notes.txt", "x", 1);

    PhotoFile list[16];
    int count = photo_scan(dir, list, 0, 16);
    assert(count == 7);
    assert(photo_scan(dir, list, 0, 3) == 3);
    count = photo_scan("/nonexistent", list, 2, 16);
    assert(count == 2);
    photo_sort(list, count);

    char command[64];
    snprintf(command, sizeof(command), "rm -rf %s", dir);
    if (system(command))
        return 1;
    puts("PASS photo");
    return 0;
}
