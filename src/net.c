#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdarg.h>
#include <time.h>
#include <unistd.h>
#include <curl/curl.h>
#include "net.h"

#define USER_AGENT "FluxVita/0.1 (PS Vita homebrew)"
#define DEFAULT_INSTANCE "https://fluxer.com"
#define MAX_HTTP_BODY (8 * 1024 * 1024)
#define MAX_WS_MESSAGE (24 * 1024 * 1024)
#define URL_LEN 512

static NetConfig cfg;
static pthread_t thread;
static pthread_mutex_t info_lock = PTHREAD_MUTEX_INITIALIZER;
static NetInfo info;

/* Requests from the UI thread, guarded by info_lock. */
static struct {
    bool quit, logout, retry_login, reload, open;
    char guild[ID_LEN], channel[ID_LEN];
    char *send;
    char send_channel[ID_LEN];
} req;

/* Everything below is only touched by the network thread. */
static char instance[URL_LEN], api[URL_LEN], gateway[URL_LEN], webapp[URL_LEN];
static char token[300];
static char session_id[128];
static long long last_seq;
static bool have_seq;
static CURL *http;
static char cur_guild[ID_LEN], cur_channel[ID_LEN];
static bool history_wanted;

typedef struct { char *data; size_t len, cap; } Buf;

static long long now_ms(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (long long)ts.tv_sec * 1000 + ts.tv_nsec / 1000000;
}

static bool quitting(void)
{
    pthread_mutex_lock(&info_lock);
    bool q = req.quit;
    pthread_mutex_unlock(&info_lock);
    return q;
}

/* True when the session loop should stop: exit or sign out. */
static bool interrupted(void)
{
    pthread_mutex_lock(&info_lock);
    bool q = req.quit || req.logout;
    pthread_mutex_unlock(&info_lock);
    return q;
}

static void set_state(NetState state, const char *fmt, ...)
{
    va_list ap;
    pthread_mutex_lock(&info_lock);
    info.state = state;
    va_start(ap, fmt);
    vsnprintf(info.status, sizeof(info.status), fmt, ap);
    va_end(ap);
    pthread_mutex_unlock(&info_lock);
}

static void set_status(const char *fmt, ...)
{
    va_list ap;
    pthread_mutex_lock(&info_lock);
    va_start(ap, fmt);
    vsnprintf(info.status, sizeof(info.status), fmt, ap);
    va_end(ap);
    pthread_mutex_unlock(&info_lock);
}

static void nap(int ms)
{
    while (ms > 0 && !interrupted()) {
        usleep(50 * 1000);
        ms -= 50;
    }
}

static bool buf_add(Buf *b, const char *p, size_t n, size_t limit)
{
    if (b->len + n + 1 > limit)
        return false;
    if (b->len + n + 1 > b->cap) {
        size_t cap = b->cap ? b->cap : 4096;
        while (cap < b->len + n + 1)
            cap *= 2;
        char *d = realloc(b->data, cap);
        if (!d)
            return false;
        b->data = d;
        b->cap = cap;
    }
    memcpy(b->data + b->len, p, n);
    b->len += n;
    b->data[b->len] = '\0';
    return true;
}

static const char *jstr(const cJSON *o, const char *key)
{
    const cJSON *v = cJSON_GetObjectItemCaseSensitive(o, key);
    return cJSON_IsString(v) ? v->valuestring : "";
}

/* ---------- files ---------- */

static void data_path(char *out, size_t size, const char *name)
{
    snprintf(out, size, "%s/%s", cfg.data_dir, name);
}

static void read_line(FILE *f, char *out, size_t size)
{
    out[0] = '\0';
    if (f && fgets(out, (int)size, f))
        out[strcspn(out, "\r\n \t")] = '\0';
}

static void load_instance(void)
{
    char path[URL_LEN];
    data_path(path, sizeof(path), "instance.txt");
    FILE *f = fopen(path, "r");
    read_line(f, instance, sizeof(instance));
    if (f)
        fclose(f);
    if (!*instance)
        strcpy(instance, DEFAULT_INSTANCE);
    size_t n = strlen(instance);
    while (n && instance[n - 1] == '/')
        instance[--n] = '\0';
}

/* token.txt is two lines: the instance it belongs to, then the token.
 * A token is never sent to a different instance. */
static void load_token(void)
{
    char path[URL_LEN], owner[URL_LEN];
    data_path(path, sizeof(path), "token.txt");
    token[0] = '\0';
    FILE *f = fopen(path, "r");
    if (!f)
        return;
    read_line(f, owner, sizeof(owner));
    read_line(f, token, sizeof(token));
    fclose(f);
    if (strcmp(owner, instance) != 0)
        token[0] = '\0';
}

static bool save_token(void)
{
    char path[URL_LEN];
    data_path(path, sizeof(path), "token.txt");
    FILE *f = fopen(path, "w");
    if (!f)
        return false;
    fprintf(f, "%s\n%s\n", instance, token);
    return fclose(f) == 0;
}

static void forget_token(void)
{
    char path[URL_LEN];
    data_path(path, sizeof(path), "token.txt");
    remove(path);
    token[0] = '\0';
    session_id[0] = '\0';
    have_seq = false;
}

/* ---------- HTTP ---------- */

static size_t on_body(char *p, size_t size, size_t n, void *user)
{
    return buf_add(user, p, size * n, MAX_HTTP_BODY) ? size * n : 0;
}

static int on_progress(void *u, curl_off_t a, curl_off_t b, curl_off_t c, curl_off_t d)
{
    (void)u; (void)a; (void)b; (void)c; (void)d;
    return quitting();
}

static void common_options(CURL *c, const char *url)
{
    curl_easy_setopt(c, CURLOPT_URL, url);
    curl_easy_setopt(c, CURLOPT_USERAGENT, USER_AGENT);
    curl_easy_setopt(c, CURLOPT_CAINFO, cfg.ca_file);
    curl_easy_setopt(c, CURLOPT_NOSIGNAL, 1L);
    curl_easy_setopt(c, CURLOPT_CONNECTTIMEOUT, 10L);
}

static bool url_allowed(const char *url, const char *secure, const char *plain)
{
    if (strncmp(url, secure, strlen(secure)) == 0)
        return true;
    return cfg.allow_insecure && strncmp(url, plain, strlen(plain)) == 0;
}

/* Returns the HTTP status, or 0 on a network error. *out may be NULL. */
static long request(const char *method, const char *url, const char *body, bool auth, cJSON **out)
{
    if (out)
        *out = NULL;
    if (!url_allowed(url, "https://", "http://")) {
        set_status("Refusing a non-HTTPS address");
        return 0;
    }
    if (!http && !(http = curl_easy_init()))
        return 0;
    curl_easy_reset(http);      /* keeps the open connection */

    Buf b = {0};
    struct curl_slist *headers = curl_slist_append(NULL, "Accept: application/json");
    if (body)
        headers = curl_slist_append(headers, "Content-Type: application/json");
    if (auth) {
        char line[360];
        snprintf(line, sizeof(line), "Authorization: %s", token);
        headers = curl_slist_append(headers, line);
    }
    common_options(http, url);
    curl_easy_setopt(http, CURLOPT_HTTPHEADER, headers);
    if (!auth && !body) {       /* anonymous GET: safe to follow a moved address */
        curl_easy_setopt(http, CURLOPT_FOLLOWLOCATION, 1L);
        curl_easy_setopt(http, CURLOPT_MAXREDIRS, 3L);
        curl_easy_setopt(http, CURLOPT_REDIR_PROTOCOLS_STR, cfg.allow_insecure ? "http,https" : "https");
    }
    curl_easy_setopt(http, CURLOPT_CUSTOMREQUEST, method);
    curl_easy_setopt(http, CURLOPT_TIMEOUT, 15L);
    curl_easy_setopt(http, CURLOPT_WRITEFUNCTION, on_body);
    curl_easy_setopt(http, CURLOPT_WRITEDATA, &b);
    curl_easy_setopt(http, CURLOPT_NOPROGRESS, 0L);
    curl_easy_setopt(http, CURLOPT_XFERINFOFUNCTION, on_progress);
    if (body)
        curl_easy_setopt(http, CURLOPT_POSTFIELDS, body);

    CURLcode rc = curl_easy_perform(http);
    long status = 0;
    if (rc == CURLE_OK)
        curl_easy_getinfo(http, CURLINFO_RESPONSE_CODE, &status);
    else
        set_status("Network error: %s", curl_easy_strerror(rc));
    curl_slist_free_all(headers);
    if (out && b.data)
        *out = cJSON_Parse(b.data);
    free(b.data);
    return status;
}

/* Instances publish this at the root; many also serve it under /api. */
static bool discover(void)
{
    static const char *paths[] = {"/.well-known/fluxer", "/api/.well-known/fluxer"};
    long first_status = 0;
    for (int i = 0; i < 2; i++) {
        char url[URL_LEN + 32];
        snprintf(url, sizeof(url), "%s%s", instance, paths[i]);
        cJSON *j;
        long status = request("GET", url, NULL, false, &j);
        const cJSON *e = cJSON_GetObjectItemCaseSensitive(j, "endpoints");
        utf8_copy(api, sizeof(api), jstr(e, "api_public"));
        utf8_copy(gateway, sizeof(gateway), jstr(e, "gateway"));
        utf8_copy(webapp, sizeof(webapp), jstr(e, "webapp"));
        cJSON_Delete(j);
        if (status == 200 && *api && *gateway)
            return true;
        if (!status)
            return false;       /* network error, already in the status text */
        if (!i)
            first_status = status;
    }
    set_status("No Fluxer instance found there (HTTP %ld)", first_status);
    return false;
}

/* ---------- sign-in by device handoff ---------- */

/* Returns true once a token has been received. */
static bool device_login(void)
{
    char url[URL_LEN + 128], code[32], secret[256];
    set_state(NET_CONNECTING, "Asking for a sign-in code...");

    snprintf(url, sizeof(url), "%s/v1/auth/handoff/initiate", api);
    cJSON *j;
    long status = request("POST", url, "{}", false, &j);
    utf8_copy(code, sizeof(code), jstr(j, "code"));
    utf8_copy(secret, sizeof(secret), jstr(j, "poll_secret"));
    cJSON_Delete(j);
    if (status != 200 || !*code || !*secret) {
        if (status)
            set_state(NET_LOGIN_FAILED, "Could not get a code: HTTP %ld", status);
        else
            set_state(NET_LOGIN_FAILED, "Could not get a code: check Wi-Fi");
        return false;
    }

    pthread_mutex_lock(&info_lock);
    utf8_copy(info.login_code, sizeof(info.login_code), code);
    snprintf(info.login_url, sizeof(info.login_url), "%.230s/login?handoff=1",
             *webapp ? webapp : instance);
    pthread_mutex_unlock(&info_lock);
    set_state(NET_LOGIN, "Waiting for approval (the code lasts 5 minutes)");

    cJSON *body = cJSON_CreateObject();
    cJSON_AddStringToObject(body, "poll_secret", secret);
    char *text = cJSON_PrintUnformatted(body);
    cJSON_Delete(body);
    snprintf(url, sizeof(url), "%s/v1/auth/handoff/%s/status", api, code);

    long long deadline = now_ms() + 5 * 60 * 1000;
    bool ok = false;
    const char *failure = "The code expired";
    while (!interrupted() && now_ms() < deadline) {
        nap(2500);
        status = request("POST", url, text, false, &j);
        const char *s = jstr(j, "status");
        if (status == 200 && !strcmp(s, "completed") && *jstr(j, "token")) {
            utf8_copy(token, sizeof(token), jstr(j, "token"));
            ok = true;
        }
        bool denied = !strcmp(s, "denied"), expired = !strcmp(s, "expired");
        cJSON_Delete(j);
        if (ok || denied || expired || status == 429) {
            if (denied)
                failure = "Sign-in was denied";
            if (status == 429)
                failure = "Too many attempts, wait a few minutes";
            break;
        }
    }
    free(text);
    if (ok) {
        if (!save_token())
            set_status("Signed in, but the token could not be saved");
    } else if (!interrupted()) {
        set_state(NET_LOGIN_FAILED, "%s", failure);
    }
    return ok;
}

/* ---------- Gateway ---------- */

static bool ws_send_json(CURL *ws, cJSON *root)
{
    char *text = cJSON_PrintUnformatted(root);
    cJSON_Delete(root);
    if (!text)
        return false;
    size_t len = strlen(text), off = 0;
    long long deadline = now_ms() + 10000;
    bool ok = true;
    while (off < len) {
        size_t sent = 0;
        CURLcode rc = curl_ws_send(ws, text + off, len - off, &sent, 0, CURLWS_TEXT);
        off += sent;
        if (rc == CURLE_AGAIN && now_ms() < deadline)
            usleep(10 * 1000);
        else if (rc != CURLE_OK) {
            ok = false;
            break;
        }
    }
    free(text);
    return ok;
}

static cJSON *payload(int op, cJSON *d)
{
    cJSON *root = cJSON_CreateObject();
    cJSON_AddNumberToObject(root, "op", op);
    cJSON_AddItemToObject(root, "d", d);
    return root;
}

static bool send_heartbeat(CURL *ws)
{
    return ws_send_json(ws, payload(1, have_seq ? cJSON_CreateNumber((double)last_seq)
                                                : cJSON_CreateNull()));
}

static bool send_identify(CURL *ws)
{
    session_id[0] = '\0';
    have_seq = false;
    cJSON *d = cJSON_CreateObject();
    cJSON_AddStringToObject(d, "token", token);
    cJSON *p = cJSON_AddObjectToObject(d, "properties");
    cJSON_AddStringToObject(p, "os", "PS Vita");
    cJSON_AddStringToObject(p, "browser", "FluxVita");
    cJSON_AddStringToObject(p, "device", "PS Vita");
    cJSON_AddBoolToObject(p, "mobile", 1);
    const char *ignored[] = {"TYPING_START", "PRESENCE_UPDATE"};
    cJSON_AddItemToObject(d, "ignored_events", cJSON_CreateStringArray(ignored, 2));
    return ws_send_json(ws, payload(2, d));
}

static bool send_resume(CURL *ws)
{
    cJSON *d = cJSON_CreateObject();
    cJSON_AddStringToObject(d, "token", token);
    cJSON_AddStringToObject(d, "session_id", session_id);
    cJSON_AddNumberToObject(d, "seq", (double)last_seq);
    return ws_send_json(ws, payload(6, d));
}

/* Large communities only send full events once we say we're looking. */
static bool send_subscription(CURL *ws, const char *guild_id)
{
    cJSON *d = cJSON_CreateObject();
    cJSON *subs = cJSON_AddObjectToObject(d, "subscriptions");
    cJSON *g = cJSON_AddObjectToObject(subs, guild_id);
    cJSON_AddBoolToObject(g, "active", 1);
    return ws_send_json(ws, payload(14, d));
}

/* ---------- user actions ---------- */

static void fetch_history(void)
{
    char url[URL_LEN + 96], channel[ID_LEN];
    strcpy(channel, cur_channel);
    snprintf(url, sizeof(url), "%s/v1/channels/%s/messages?limit=40", api, channel);
    set_status("Loading messages...");
    cJSON *j;
    long status = request("GET", url, NULL, true, &j);
    if (status == 200 && cJSON_IsArray(j)) {
        pthread_mutex_lock(&g_lock);
        model_set_history(channel, j);
        pthread_mutex_unlock(&g_lock);
        set_status("%s", "");
    } else if (status == 429) {
        set_status("Rate limited, press Square in a moment");
    } else if (status) {
        set_status("Could not load messages: HTTP %ld", status);
    }
    cJSON_Delete(j);
}

static void post_message(const char *channel, const char *text)
{
    static unsigned counter;
    char url[URL_LEN + 96], nonce[32];
    snprintf(url, sizeof(url), "%s/v1/channels/%s/messages", api, channel);
    snprintf(nonce, sizeof(nonce), "v%lx%x", (unsigned long)time(NULL), ++counter);

    cJSON *body = cJSON_CreateObject();
    cJSON_AddStringToObject(body, "content", text);
    cJSON_AddStringToObject(body, "nonce", nonce);
    char *s = cJSON_PrintUnformatted(body);
    cJSON_Delete(body);

    set_status("Sending...");
    cJSON *j;
    long status = request("POST", url, s, true, &j);
    free(s);
    if (status >= 200 && status < 300) {
        /* Show it now; the Gateway echo has the same id and just updates it. */
        pthread_mutex_lock(&g_lock);
        if (j)
            model_dispatch("MESSAGE_CREATE", j);
        pthread_mutex_unlock(&g_lock);
        set_status("%s", "");
    } else if (status == 429) {
        set_status("Not sent: rate limited, try again shortly");
    } else if (status) {
        set_status("Not sent: HTTP %ld %s", status, jstr(j, "code"));
    } else {
        set_status("Not sent: network error (it may still arrive)");
    }
    cJSON_Delete(j);
}

static bool handle_requests(CURL *ws, bool ready)
{
    char *text = NULL, channel[ID_LEN];
    bool opened = false;

    pthread_mutex_lock(&info_lock);
    if (req.open) {
        req.open = false;
        opened = true;
        strcpy(cur_guild, req.guild);
        strcpy(cur_channel, req.channel);
        history_wanted = true;
    }
    if (req.reload) {
        req.reload = false;
        history_wanted = *cur_channel != '\0';
    }
    if (ready && req.send) {
        text = req.send;
        strcpy(channel, req.send_channel);
    }
    pthread_mutex_unlock(&info_lock);

    if (!ready)
        return true;
    if (opened && *cur_guild && !send_subscription(ws, cur_guild))
        return false;
    if (history_wanted) {
        history_wanted = false;
        fetch_history();
    }
    if (text) {
        post_message(channel, text);
        pthread_mutex_lock(&info_lock);
        free(req.send);
        req.send = NULL;
        pthread_mutex_unlock(&info_lock);
    }
    return true;
}

/* ---------- one Gateway connection ---------- */

typedef enum { END_RETRY, END_BAD_TOKEN, END_STOP } End;

typedef struct {
    CURL *ws;
    int interval;               /* heartbeat, ms; 0 until Hello */
    long long next_beat;
    bool acked, ready;
} Conn;

/* Returns false when the connection should be dropped. */
static bool handle_payload(Conn *c, const char *text)
{
    cJSON *root = cJSON_Parse(text);
    if (!root)
        return false;
    const cJSON *jop = cJSON_GetObjectItemCaseSensitive(root, "op");
    const cJSON *d = cJSON_GetObjectItemCaseSensitive(root, "d");
    int op = cJSON_IsNumber(jop) ? jop->valueint : -1;
    bool ok = true;

    if (op == 10) {             /* Hello */
        const cJSON *i = cJSON_GetObjectItemCaseSensitive(d, "heartbeat_interval");
        c->interval = cJSON_IsNumber(i) && i->valueint > 0 ? i->valueint : 41250;
        c->next_beat = now_ms() + rand() % c->interval;
        c->acked = true;
        ok = (*session_id && have_seq) ? send_resume(c->ws) : send_identify(c->ws);
    } else if (op == 11) {
        c->acked = true;
    } else if (op == 1) {
        ok = send_heartbeat(c->ws);
    } else if (op == 7) {       /* Reconnect: resume on a new socket */
        ok = false;
    } else if (op == 9) {       /* Invalid session: start over */
        ok = send_identify(c->ws);
        c->ready = false;
    } else if (op == 0) {
        const char *t = jstr(root, "t");
        const cJSON *s = cJSON_GetObjectItemCaseSensitive(root, "s");
        pthread_mutex_lock(&g_lock);
        if (!strcmp(t, "READY"))
            model_ready(d);
        else
            model_dispatch(t, d);
        pthread_mutex_unlock(&g_lock);
        if (cJSON_IsNumber(s)) {
            last_seq = (long long)s->valuedouble;
            have_seq = true;
        }
        if (!strcmp(t, "READY") || !strcmp(t, "RESUMED")) {
            if (!strcmp(t, "READY")) {
                utf8_copy(session_id, sizeof(session_id), jstr(d, "session_id"));
                history_wanted = *cur_channel != '\0';  /* may have missed some */
            }
            c->ready = true;
            set_state(NET_ONLINE, "%s", "");
            if (*cur_guild)
                ok = send_subscription(c->ws, cur_guild);
        }
    }
    cJSON_Delete(root);
    return ok;
}

static End run_gateway(bool *was_ready)
{
    char url[URL_LEN + 64];
    snprintf(url, sizeof(url), "%s%cv=1&encoding=json", gateway,
             strchr(gateway, '?') ? '&' : '?');
    if (!url_allowed(url, "wss://", "ws://")) {
        set_status("Refusing a non-TLS Gateway address");
        return END_RETRY;
    }

    Conn c = {0};
    c.ws = curl_easy_init();
    if (!c.ws)
        return END_RETRY;
    common_options(c.ws, url);
    curl_easy_setopt(c.ws, CURLOPT_CONNECT_ONLY, 2L);   /* WebSocket */
    CURLcode rc = curl_easy_perform(c.ws);
    if (rc != CURLE_OK) {
        set_status("Gateway: %s", curl_easy_strerror(rc));
        curl_easy_cleanup(c.ws);
        return END_RETRY;
    }

    Buf msg = {0};
    static char chunk[16384];
    End end = END_RETRY;
    long long hello_deadline = now_ms() + 20000;

    for (;;) {
        if (interrupted()) {
            /* 1000 ends the session on the server too. */
            size_t sent;
            const char code[2] = {0x03, (char)0xE8};
            curl_ws_send(c.ws, code, 2, &sent, 0, CURLWS_CLOSE);
            end = END_STOP;
            break;
        }

        /* Drain what has arrived, but come up for air to heartbeat. */
        bool drop = false;
        for (int reads = 0; reads < 256 && !drop; reads++) {
            size_t n = 0;
            const struct curl_ws_frame *meta = NULL;
            rc = curl_ws_recv(c.ws, chunk, sizeof(chunk), &n, &meta);
            if (rc == CURLE_AGAIN)
                break;
            if (rc != CURLE_OK || !meta) {
                set_status("Connection lost: %s", curl_easy_strerror(rc));
                drop = true;
            } else if (meta->flags & CURLWS_CLOSE) {
                int code = n >= 2 ? ((unsigned char)chunk[0] << 8 | (unsigned char)chunk[1]) : 0;
                set_status("Server closed the connection (%d)", code);
                if (code == 4004)
                    end = END_BAD_TOKEN;
                if (code == 4007) {
                    session_id[0] = '\0';
                    have_seq = false;
                }
                drop = true;
            } else if (meta->flags & (CURLWS_TEXT | CURLWS_BINARY | CURLWS_CONT)) {
                if (!buf_add(&msg, chunk, n, MAX_WS_MESSAGE)) {
                    set_status("Out of memory: too much data from the server");
                    drop = true;
                } else if (meta->bytesleft == 0 && !(meta->flags & CURLWS_CONT)) {
                    drop = !handle_payload(&c, msg.data);
                    if (c.ready)
                        *was_ready = true;
                    msg.len = 0;
                    if (msg.cap > 256 * 1024) {     /* give READY's memory back */
                        free(msg.data);
                        memset(&msg, 0, sizeof(msg));
                    }
                }
            }
        }
        if (drop)
            break;

        long long now = now_ms();
        if (!c.interval && now > hello_deadline) {
            set_status("Gateway did not answer");
            break;
        }
        if (c.interval && now >= c.next_beat) {
            if (!c.acked) {
                set_status("Connection timed out");
                break;
            }
            c.acked = false;
            if (!send_heartbeat(c.ws))
                break;
            c.next_beat = now + c.interval;
        }
        if (!handle_requests(c.ws, c.ready))
            break;
        usleep(20 * 1000);
    }

    free(msg.data);
    curl_easy_cleanup(c.ws);
    return end;
}

/* ---------- thread ---------- */

static void sign_out(void)
{
    if (*token && *api) {
        char url[URL_LEN + 32];
        snprintf(url, sizeof(url), "%s/v1/auth/logout", api);
        request("POST", url, NULL, true, NULL);
    }
    forget_token();
}

static void *net_main(void *arg)
{
    (void)arg;
    load_instance();
    load_token();
    int backoff = 1000;
    bool discovered = false;

    while (!quitting()) {
        pthread_mutex_lock(&info_lock);
        bool logout = req.logout;
        req.logout = false;
        pthread_mutex_unlock(&info_lock);
        if (logout) {
            sign_out();
            cur_guild[0] = cur_channel[0] = '\0';
            history_wanted = false;
            pthread_mutex_lock(&info_lock);
            free(req.send);
            req.send = NULL;
            req.open = req.reload = false;
            pthread_mutex_unlock(&info_lock);
            pthread_mutex_lock(&g_lock);
            model_open_channel("");
            model_reset();
            pthread_mutex_unlock(&g_lock);
        }

        if (!discovered) {
            set_state(NET_CONNECTING, "Contacting %.150s", instance);
            discovered = discover();
            if (!discovered) {
                nap(backoff);
                backoff = backoff < 30000 ? backoff * 2 : 60000;
                continue;
            }
            backoff = 1000;
        }

        if (!*token) {
            if (!device_login() && !interrupted()) {
                /* Wait for the user, so we don't burn through the rate limit. */
                for (;;) {
                    pthread_mutex_lock(&info_lock);
                    bool retry = req.retry_login;
                    req.retry_login = false;
                    pthread_mutex_unlock(&info_lock);
                    if (retry || interrupted())
                        break;
                    usleep(50 * 1000);
                }
            }
            continue;
        }

        pthread_mutex_lock(&info_lock);
        info.state = NET_CONNECTING;
        if (!*info.status)
            strcpy(info.status, "Connecting...");
        pthread_mutex_unlock(&info_lock);

        bool was_ready = false;
        End end = run_gateway(&was_ready);
        if (was_ready)
            backoff = 1000;
        if (end == END_BAD_TOKEN) {
            /* Never retry a rejected token: repeats can get the IP banned. */
            forget_token();
            set_state(NET_LOGIN_FAILED, "Your session ended, sign in again");
            for (;;) {
                pthread_mutex_lock(&info_lock);
                bool retry = req.retry_login;
                req.retry_login = false;
                pthread_mutex_unlock(&info_lock);
                if (retry || interrupted())
                    break;
                usleep(50 * 1000);
            }
        } else if (end == END_RETRY) {
            pthread_mutex_lock(&info_lock);
            info.state = NET_CONNECTING;
            pthread_mutex_unlock(&info_lock);
            nap(backoff + rand() % 500);
            backoff = backoff < 30000 ? backoff * 2 : 60000;
        }
    }

    if (http)
        curl_easy_cleanup(http);
    http = NULL;
    return NULL;
}

int net_start(const NetConfig *config)
{
    cfg = *config;
    srand((unsigned)time(NULL));
    if (curl_global_init(CURL_GLOBAL_DEFAULT) != CURLE_OK)
        return -1;
    pthread_mutex_lock(&g_lock);
    model_reset();
    pthread_mutex_unlock(&g_lock);
    memset(&req, 0, sizeof(req));

    pthread_attr_t attr;
    pthread_attr_init(&attr);
    pthread_attr_setstacksize(&attr, 512 * 1024);   /* TLS and JSON need room */
    int rc = pthread_create(&thread, &attr, net_main, NULL);
    pthread_attr_destroy(&attr);
    return rc ? -1 : 0;
}

void net_stop(void)
{
    pthread_mutex_lock(&info_lock);
    req.quit = true;
    pthread_mutex_unlock(&info_lock);
    pthread_join(thread, NULL);
    free(req.send);
    req.send = NULL;
    curl_global_cleanup();
}

void net_get_info(NetInfo *out)
{
    pthread_mutex_lock(&info_lock);
    *out = info;
    pthread_mutex_unlock(&info_lock);
}

void net_open_channel(const char *guild_id, const char *channel_id)
{
    pthread_mutex_lock(&g_lock);
    model_open_channel(channel_id);
    pthread_mutex_unlock(&g_lock);

    pthread_mutex_lock(&info_lock);
    utf8_copy(req.guild, ID_LEN, guild_id);
    utf8_copy(req.channel, ID_LEN, channel_id);
    req.open = true;
    pthread_mutex_unlock(&info_lock);
}

bool net_send_message(const char *text)
{
    char channel[ID_LEN];
    pthread_mutex_lock(&g_lock);
    strcpy(channel, g_model.open_channel);
    pthread_mutex_unlock(&g_lock);

    bool ok = false;
    pthread_mutex_lock(&info_lock);
    if (!req.send && *channel && *text) {
        req.send = strdup(text);
        strcpy(req.send_channel, channel);
        ok = req.send != NULL;
    }
    pthread_mutex_unlock(&info_lock);
    return ok;
}

static void flag(bool *f)
{
    pthread_mutex_lock(&info_lock);
    *f = true;
    pthread_mutex_unlock(&info_lock);
}

void net_reload(void)      { flag(&req.reload); }
void net_retry_login(void) { flag(&req.retry_login); }
void net_logout(void)      { flag(&req.logout); }
