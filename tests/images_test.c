/* Decoding, and the background loader against a local server. */
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <netinet/in.h>
#include <sys/socket.h>
#include <pthread.h>
#include <curl/curl.h>
#include <png.h>
#include "images.h"

static unsigned char file[200000];
static size_t file_len;
static int listener, released;

static void *serve(void *arg)
{
    (void)arg;
    for (;;) {
        int c = accept(listener, NULL, NULL);
        if (c < 0)
            return NULL;
        char req[2048] = "", head[128];
        if (read(c, req, sizeof(req) - 1) > 0) {
            assert(!strstr(req, "Authorization"));
            int missing = strstr(req, "/missing") != NULL;
            int n = snprintf(head, sizeof(head), "HTTP/1.1 %s\r\nContent-Length: %zu\r\n"
                             "Connection: close\r\n\r\n", missing ? "404 No" : "200 OK",
                             missing ? 0 : file_len);
            if (write(c, head, n) == n && !missing && write(c, file, file_len) < 0)
                perror("write");
        }
        close(c);
    }
}

static void release(void *t) { (void)t; released++; }

static const Image *wait_for(const char *url)
{
    for (int i = 0; i < 300; i++) {
        const Image *im = img_want(url, 40, 40, true);
        if (im && (im->state == IMG_DECODED || im->state == IMG_READY || im->state == IMG_FAILED))
            return im;
        usleep(10000);
    }
    assert(!"timed out");
    return NULL;
}

int main(void)
{
    /* a 128x64 solid red picture */
    png_image png;
    memset(&png, 0, sizeof(png));
    png.version = PNG_IMAGE_VERSION;
    png.width = 128;
    png.height = 64;
    png.format = PNG_FORMAT_RGBA;
    static unsigned char pixels[128 * 64 * 4];
    for (int i = 0; i < 128 * 64; i++) {
        pixels[i * 4] = 255;
        pixels[i * 4 + 3] = 255;
    }
    png_alloc_size_t size = sizeof(file);
    assert(png_image_write_to_memory(&png, file, &size, 0, pixels, 0, NULL));
    file_len = size;

    int w, h;
    uint8_t *out = img_decode(file, file_len, 40, 40, false, &w, &h);
    assert(out && w == 40 && h == 20 && out[0] == 255 && out[1] == 0 && out[3] == 255);
    free(out);
    out = img_decode(file, file_len, 40, 40, true, &w, &h);
    assert(out && out[3] == 0);                         /* corner masked */
    free(out);
    assert(!img_decode(file, file_len / 2, 40, 40, false, &w, &h));   /* truncated */
    assert(!img_decode("not a png", 9, 40, 40, false, &w, &h));

    listener = socket(AF_INET, SOCK_STREAM, 0);
    struct sockaddr_in a = {.sin_family = AF_INET, .sin_addr.s_addr = htonl(INADDR_LOOPBACK)};
    socklen_t len = sizeof(a);
    assert(!bind(listener, (void *)&a, len) && !listen(listener, 16));
    getsockname(listener, (void *)&a, &len);
    pthread_t server;
    pthread_create(&server, NULL, serve, NULL);

    curl_global_init(CURL_GLOBAL_DEFAULT);
    ImgConfig c = {"/etc/ssl/certs/ca-certificates.crt", true, release, NULL};
    assert(!img_start(&c));
    char url[128];
    snprintf(url, sizeof(url), "http://127.0.0.1:%d/ok", ntohs(a.sin_port));
    img_frame();
    const Image *im = wait_for(url);
    assert(im->state == IMG_DECODED && im->w == 40);
    img_uploaded(im, &released);
    im = img_want(url, 40, 40, true);
    assert(im->state == IMG_READY && !im->pixels && im->texture == &released);
    snprintf(url, sizeof(url), "http://127.0.0.1:%d/missing", ntohs(a.sin_port));
    assert(wait_for(url)->state == IMG_FAILED);

    /* Filling the cache evicts the oldest and frees its texture. */
    for (int i = 0; i < IMG_SLOTS * 2; i++) {
        snprintf(url, sizeof(url), "http://127.0.0.1:%d/%d", ntohs(a.sin_port), i);
        img_frame();
        wait_for(url);
    }
    assert(released == 1);
    img_stop();
    curl_global_cleanup();
    puts("PASS images");
    return 0;
}
