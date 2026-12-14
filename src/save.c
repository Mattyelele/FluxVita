#include "save.h"
#include <curl/curl.h>
#include <pthread.h>
#include <stdio.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

static pthread_mutex_t lock = PTHREAD_MUTEX_INITIALIZER;
static char ca_file[256];
static bool insecure;
static struct {
    bool running, started, cancel;
    pthread_t thread;
    char url[768], dir[256], name[96];
    char status[240];
    time_t status_at;
} job;

typedef struct { FILE *f; size_t total; bool too_big; } Sink;

void save_config(const char *ca, bool allow_insecure)
{
    snprintf(ca_file, sizeof(ca_file), "%s", ca);
    insecure = allow_insecure;
}

#include <stdarg.h>
static void say(const char *fmt, ...) __attribute__((format(printf, 1, 2)));
static void say(const char *fmt, ...)
{
    va_list ap;
    va_start(ap, fmt);
    pthread_mutex_lock(&lock);
    vsnprintf(job.status, sizeof(job.status), fmt, ap);
    job.status_at = time(NULL);
    pthread_mutex_unlock(&lock);
    va_end(ap);
}

static size_t on_data(char *p, size_t size, size_t n, void *user)
{
    Sink *s = user;
    size_t add = size * n;
    if (s->total + add > SAVE_MAX) {
        s->too_big = true;
        return 0;
    }
    s->total += add;
    return fwrite(p, 1, add, s->f) == add ? add : 0;
}

static int on_progress(void *u, curl_off_t a, curl_off_t b, curl_off_t c, curl_off_t d)
{
    (void)u; (void)a; (void)b; (void)c; (void)d;
    pthread_mutex_lock(&lock);
    bool stop = job.cancel;
    pthread_mutex_unlock(&lock);
    return stop;
}

/* Letters, digits and . _ - only, and never a leading dot. */
static void clean_name(char *out, size_t size, const char *name)
{
    size_t n = 0;
    for (const char *p = name; *p && n + 1 < size; p++) {
        unsigned char c = (unsigned char)*p;
        bool ok = (c >= '0' && c <= '9') || (c >= 'a' && c <= 'z') ||
                  (c >= 'A' && c <= 'Z') || c == '.' || c == '_' || c == '-';
        out[n++] = ok ? (char)c : '_';
    }
    out[n] = '\0';
    if (out[0] == '.')
        out[0] = '_';
    if (!out[0])
        snprintf(out, size, "picture.png");
}

static bool exists(const char *path)
{
    struct stat st;
    return stat(path, &st) == 0;
}

/* dir/name, or dir/name-2.ext if that is taken. */
static void free_path(char *out, size_t size, const char *dir, const char *name)
{
    snprintf(out, size, "%s/%s", dir, name);
    const char *dot = strrchr(name, '.');
    int base = dot ? (int)(dot - name) : (int)strlen(name);
    for (int i = 2; exists(out) && i < 1000; i++)
        snprintf(out, size, "%s/%.*s-%d%s", dir, base, name, i, dot ? dot : "");
}

static void *work(void *arg)
{
    (void)arg;
    char name[96], path[512], part[520];
    clean_name(name, sizeof(name), job.name);
    mkdir(job.dir, 0777);
    free_path(path, sizeof(path), job.dir, name);
    snprintf(part, sizeof(part), "%s.part", path);

    FILE *f = fopen(part, "wb");
    CURL *c = curl_easy_init();
    if (!f || !c) {
        say("Could not save: cannot write to the memory card");
    } else {
        Sink sink = {f, 0, false};
        curl_easy_setopt(c, CURLOPT_URL, job.url);
        curl_easy_setopt(c, CURLOPT_USERAGENT, "FluxVita (PS Vita homebrew)");
        curl_easy_setopt(c, CURLOPT_CAINFO, ca_file);
        curl_easy_setopt(c, CURLOPT_NOSIGNAL, 1L);
        curl_easy_setopt(c, CURLOPT_CONNECTTIMEOUT, 10L);
        curl_easy_setopt(c, CURLOPT_LOW_SPEED_LIMIT, 1024L);
        curl_easy_setopt(c, CURLOPT_LOW_SPEED_TIME, 20L);
        curl_easy_setopt(c, CURLOPT_FAILONERROR, 1L);
        curl_easy_setopt(c, CURLOPT_WRITEFUNCTION, on_data);
        curl_easy_setopt(c, CURLOPT_WRITEDATA, &sink);
        curl_easy_setopt(c, CURLOPT_NOPROGRESS, 0L);
        curl_easy_setopt(c, CURLOPT_XFERINFOFUNCTION, on_progress);
        CURLcode rc = curl_easy_perform(c);
        long status = 0;
        curl_easy_getinfo(c, CURLINFO_RESPONSE_CODE, &status);
        bool closed = fclose(f) == 0;
        if (rc == CURLE_OK && closed && rename(part, path) == 0) {
            say("Saved to %s", path);
        } else {
            remove(part);
            if (sink.too_big)
                say("Could not save: the file is over %d MB", SAVE_MAX / (1024 * 1024));
            else if (rc == CURLE_HTTP_RETURNED_ERROR)
                say("Could not save: HTTP %ld", status);
            else if (rc == CURLE_ABORTED_BY_CALLBACK)
                say("Save cancelled");
            else
                say("Could not save: network error");
        }
    }
    if (c)
        curl_easy_cleanup(c);
    pthread_mutex_lock(&lock);
    job.running = false;
    pthread_mutex_unlock(&lock);
    return NULL;
}

static void reap(void)
{
    if (job.started) {
        pthread_join(job.thread, NULL);
        job.started = false;
    }
}

bool save_start(const char *url, const char *dir, const char *name)
{
    if (strncmp(url, "https://", 8) != 0 && !(insecure && !strncmp(url, "http://", 7)))
        return false;
    pthread_mutex_lock(&lock);
    bool busy = job.running;
    pthread_mutex_unlock(&lock);
    if (busy)
        return false;
    reap();
    snprintf(job.url, sizeof(job.url), "%s", url);
    snprintf(job.dir, sizeof(job.dir), "%s", dir);
    snprintf(job.name, sizeof(job.name), "%s", name);
    job.cancel = false;
    job.running = true;
    snprintf(job.status, sizeof(job.status), "Saving...");
    job.status_at = 0;
    pthread_attr_t attr;
    pthread_attr_init(&attr);
    pthread_attr_setstacksize(&attr, 256 * 1024);
    job.started = pthread_create(&job.thread, &attr, work, NULL) == 0;
    pthread_attr_destroy(&attr);
    if (!job.started)
        job.running = false;
    return job.started;
}

bool save_active(void)
{
    pthread_mutex_lock(&lock);
    bool r = job.running;
    pthread_mutex_unlock(&lock);
    return r;
}

void save_status(char *out, size_t size)
{
    pthread_mutex_lock(&lock);
    if (job.running)
        snprintf(out, size, "Saving...");
    else if (*job.status && time(NULL) - job.status_at < 8)
        snprintf(out, size, "%s", job.status);
    else if (size)
        out[0] = '\0';
    pthread_mutex_unlock(&lock);
}

void save_stop(void)
{
    pthread_mutex_lock(&lock);
    job.cancel = true;
    pthread_mutex_unlock(&lock);
    reap();
}
