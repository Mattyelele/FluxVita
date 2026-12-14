/* Saving a download to disk, against a local server. */
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <netinet/in.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <pthread.h>
#include <curl/curl.h>
#include "save.h"

static int listener;
static char body[100000];

static void *serve(void *arg)
{
    (void)arg;
    for (;;) {
        int c = accept(listener, NULL, NULL);
        if (c < 0)
            return NULL;
        char req[2048] = "", head[128];
        if (read(c, req, sizeof(req) - 1) > 0) {
            int missing = strstr(req, "/missing") != NULL;
            int n = snprintf(head, sizeof(head), "HTTP/1.1 %s\r\nContent-Length: %zu\r\n"
                             "Connection: close\r\n\r\n", missing ? "404 No" : "200 OK",
                             missing ? (size_t)0 : sizeof(body));
            if (write(c, head, n) == n && !missing && write(c, body, sizeof(body)) < 0)
                perror("write");
        }
        close(c);
    }
}

static void wait_done(void)
{
    for (int i = 0; i < 500 && save_active(); i++)
        usleep(20 * 1000);
    assert(!save_active());
}

static size_t size_of(const char *path)
{
    struct stat st;
    return stat(path, &st) == 0 ? (size_t)st.st_size : (size_t)-1;
}

int main(void)
{
    for (size_t i = 0; i < sizeof(body); i++)
        body[i] = (char)(i * 7);
    listener = socket(AF_INET, SOCK_STREAM, 0);
    struct sockaddr_in a = {.sin_family = AF_INET, .sin_addr.s_addr = htonl(INADDR_LOOPBACK)};
    int on = 1;
    setsockopt(listener, SOL_SOCKET, SO_REUSEADDR, &on, sizeof(on));
    assert(bind(listener, (struct sockaddr *)&a, sizeof(a)) == 0 && listen(listener, 4) == 0);
    socklen_t len = sizeof(a);
    getsockname(listener, (struct sockaddr *)&a, &len);
    pthread_t t;
    pthread_create(&t, NULL, serve, NULL);

    char url[128], miss[128], dir[] = "/tmp/save_test_XXXXXX", path[300], last[200];
    assert(mkdtemp(dir));
    snprintf(url, sizeof(url), "http://127.0.0.1:%d/a.png", ntohs(a.sin_port));
    snprintf(miss, sizeof(miss), "http://127.0.0.1:%d/missing", ntohs(a.sin_port));

    assert(!save_start("file:///etc/passwd", dir, "x.png"));    /* not over the network */
    save_config("", true);
    char sub[300];
    snprintf(sub, sizeof(sub), "%s/FluxVita", dir);
    assert(save_start(url, sub, "../my pic (1).png"));
    assert(!save_start(url, sub, "second.png"));                /* one at a time */
    wait_done();
    save_status(last, sizeof(last));
    assert(strstr(last, "Saved to ") == last);
    snprintf(path, sizeof(path), "%s/_._my_pic__1_.png", sub);  /* only safe characters */
    assert(size_of(path) == sizeof(body));
    FILE *f = fopen(path, "rb");
    char check[sizeof(body)];
    assert(f && fread(check, 1, sizeof(check), f) == sizeof(check) && !memcmp(check, body, sizeof(body)));
    fclose(f);
    puts("ok   saves a file with a safe name");

    assert(save_start(url, sub, "../my pic (1).png"));          /* same name again */
    wait_done();
    snprintf(path, sizeof(path), "%s/_._my_pic__1_-2.png", sub);
    assert(size_of(path) == sizeof(body));
    puts("ok   never overwrites");

    assert(save_start(miss, sub, "gone.png"));
    wait_done();
    save_status(last, sizeof(last));
    assert(strstr(last, "HTTP 404"));
    snprintf(path, sizeof(path), "%s/gone.png", sub);
    assert(size_of(path) == (size_t)-1);
    snprintf(path, sizeof(path), "%s/gone.png.part", sub);
    assert(size_of(path) == (size_t)-1);
    puts("ok   a failed download leaves nothing behind");

    save_stop();
    puts("PASS save");
    return 0;
}
