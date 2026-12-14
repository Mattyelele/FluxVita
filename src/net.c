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
static char media_shared[512];     /* guarded by info_lock */

/* Requests from the UI thread, guarded by info_lock. */
/* One file upload. Guarded by info_lock, except that the upload thread alone
 * reads the request fields while "running". */
static struct {
    bool pending, running, done, cancel;
    pthread_t thread;
    char channel[ID_LEN], name[64], mime[32], path[512];
    char url[URL_LEN + 96], auth[360];
    char *caption;
    unsigned char *data;
    size_t len;
    int percent;
    char error[120];
    long long error_at;
} up;

static struct {
    bool quit, logout, retry_login, reload, open, reading, older;
    char guild[ID_LEN], channel[ID_LEN];
    char *send;
    char send_channel[ID_LEN];
    char reply_to[ID_LEN];
    bool reply_ping;
    bool del;
    char del_channel[ID_LEN], del_id[ID_LEN];
    char *edit;
    char edit_channel[ID_LEN], edit_id[ID_LEN];
    bool typing;
    bool self_set;                      /* change our status */
    char self_status, self_text[130];
    bool invite_look, invite_accept;    /* with inv.code and inv.gen */
} req;

/* The invite on screen, guarded by info_lock. Results of a request that was
 * closed meanwhile are dropped by comparing "gen". */
static InviteInfo inv;
static unsigned inv_gen;

/* Everything below is only touched by the network thread. */
static char instance[URL_LEN], api[URL_LEN], gateway[URL_LEN], webapp[URL_LEN];
static char token[300];
static char session_id[128];
static long long last_seq;
static bool have_seq;
static CURL *http;
static char cur_guild[ID_LEN], cur_channel[ID_LEN];
static bool history_wanted;
static long long next_older;
static char acked_channel[ID_LEN], acked_message[ID_LEN];
static long long next_ack;

typedef struct { char *data; size_t len, cap; } Buf;

static pthread_mutex_t log_lock = PTHREAD_MUTEX_INITIALIZER;
static char log_lines[DEBUG_LINES][DEBUG_WIDTH];
static int log_next, log_count;
static long long log_start;

static long long now_ms(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (long long)ts.tv_sec * 1000 + ts.tv_nsec / 1000000;
}

static void debug(const char *fmt, ...) __attribute__((format(printf, 1, 2)));
static void debug(const char *fmt, ...)
{
    char text[DEBUG_WIDTH - 16], path[URL_LEN];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(text, sizeof(text), fmt, ap);
    va_end(ap);
    long long t = now_ms() - log_start;

    pthread_mutex_lock(&log_lock);
    char *line = log_lines[log_next];
    snprintf(line, DEBUG_WIDTH, "%4lld.%01lld  %s", t / 1000, t % 1000 / 100, text);
    log_next = (log_next + 1) % DEBUG_LINES;
    if (log_count < DEBUG_LINES)
        log_count++;
    snprintf(path, sizeof(path), "%s/log.txt", cfg.data_dir);
    FILE *f = fopen(path, "a");
    if (f) {
        fprintf(f, "%s\n", line);
        fclose(f);
    }
    pthread_mutex_unlock(&log_lock);
}

bool net_debug_line(int back, char *out, size_t size)
{
    pthread_mutex_lock(&log_lock);
    bool ok = back >= 0 && back < log_count;
    if (ok)
        utf8_copy(out, size, log_lines[(log_next - 1 - back + 2 * DEBUG_LINES) % DEBUG_LINES]);
    pthread_mutex_unlock(&log_lock);
    return ok;
}

void net_log(const char *line) { debug("%s", line); }

void net_media_base(char *out, size_t size)
{
    pthread_mutex_lock(&info_lock);
    utf8_copy(out, size, media_shared);
    pthread_mutex_unlock(&info_lock);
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
    char copy[sizeof(info.status)];
    strcpy(copy, info.status);
    pthread_mutex_unlock(&info_lock);
    if (*copy)
        debug("%s", copy);
}

static void set_status(const char *fmt, ...)
{
    va_list ap;
    pthread_mutex_lock(&info_lock);
    va_start(ap, fmt);
    vsnprintf(info.status, sizeof(info.status), fmt, ap);
    va_end(ap);
    char copy[sizeof(info.status)];
    strcpy(copy, info.status);
    pthread_mutex_unlock(&info_lock);
    if (*copy)
        debug("%s", copy);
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

    char detail[CURL_ERROR_SIZE] = "", where[80];
    curl_easy_setopt(http, CURLOPT_ERRORBUFFER, detail);
    /* Path only, with the sign-in code hidden. */
    const char *path = strstr(url, "://");
    path = path ? strchr(path + 3, '/') : NULL;
    utf8_copy(where, sizeof(where), path ? path : "/");
    if (strstr(where, "/auth/handoff/") && strstr(where, "/status"))
        strcpy(where, "/auth/handoff/(code)/status");

    long long began = now_ms();
    CURLcode rc = curl_easy_perform(http);
    long status = 0;
    if (rc != CURLE_OK)
        debug("%s %s: curl %d %s (%lld ms)", method, where, rc,
              *detail ? detail : curl_easy_strerror(rc), now_ms() - began);
    if (rc == CURLE_OK)
        curl_easy_getinfo(http, CURLINFO_RESPONSE_CODE, &status);
    if (rc == CURLE_OK)
        debug("%s %s: HTTP %ld, %u bytes (%lld ms)", method, where, status,
              (unsigned)b.len, now_ms() - began);
    else
        set_status("Network error: %s", curl_easy_strerror(rc));
    curl_slist_free_all(headers);
    if (out && b.data) {
        *out = cJSON_Parse(b.data);
        if (!*out)
            debug("response was not JSON (or out of memory)");
    }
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
        pthread_mutex_lock(&info_lock);
        utf8_copy(media_shared, sizeof(media_shared), jstr(e, "media"));
        pthread_mutex_unlock(&info_lock);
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
            debug("gateway send: curl %d %s", rc, curl_easy_strerror(rc));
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

/* Large communities only send full events once we say we're looking, and
 * only tell us about the status of members we name. */
#define SUB_MEMBERS 100
static char sub_sent[SUB_MEMBERS * ID_LEN];

static bool send_subscription(CURL *ws, const char *guild_id)
{
    char ids[SUB_MEMBERS][ID_LEN];
    pthread_mutex_lock(&g_lock);
    int n = model_authors(ids, SUB_MEMBERS);
    pthread_mutex_unlock(&g_lock);
    cJSON *d = cJSON_CreateObject();
    cJSON *subs = cJSON_AddObjectToObject(d, "subscriptions");
    cJSON *g = cJSON_AddObjectToObject(subs, guild_id);
    cJSON_AddBoolToObject(g, "active", 1);
    cJSON_AddBoolToObject(g, "typing", 1);
    cJSON *m = cJSON_AddArrayToObject(g, "members");
    sub_sent[0] = '\0';
    for (int i = 0; i < n; i++) {
        cJSON_AddItemToArray(m, cJSON_CreateString(ids[i]));
        strncat(sub_sent, ids[i], sizeof(sub_sent) - strlen(sub_sent) - 2);
        strcat(sub_sent, ",");
    }
    return ws_send_json(ws, payload(14, d));
}

/* Names anyone new in the open channel so their status reaches us. */
static bool refresh_subscription(CURL *ws)
{
    char ids[SUB_MEMBERS][ID_LEN], now[sizeof(sub_sent)] = "";
    pthread_mutex_lock(&g_lock);
    int n = model_authors(ids, SUB_MEMBERS);
    pthread_mutex_unlock(&g_lock);
    for (int i = 0; i < n; i++) {
        strncat(now, ids[i], sizeof(now) - strlen(now) - 2);
        strcat(now, ",");
    }
    if (!strcmp(now, sub_sent))
        return true;
    return send_subscription(ws, cur_guild);
}

/* ---------- user actions ---------- */

static void fetch_history(void)
{
    char url[URL_LEN + 96], channel[ID_LEN];
    strcpy(channel, cur_channel);
    snprintf(url, sizeof(url), "%s/v1/channels/%s/messages?limit=%d", api, channel,
             HISTORY_PAGE);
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

static void fetch_older(void)
{
    char url[URL_LEN + 128], channel[ID_LEN], before[ID_LEN];
    if (now_ms() < next_older)
        return;
    strcpy(channel, cur_channel);
    pthread_mutex_lock(&g_lock);
    bool wanted = !strcmp(g_model.open_channel, channel) && model_older_target(before);
    pthread_mutex_unlock(&g_lock);
    if (!wanted)
        return;
    snprintf(url, sizeof(url), "%s/v1/channels/%s/messages?limit=%d&before=%s", api, channel,
             HISTORY_PAGE, before);
    set_status("Loading older messages...");
    cJSON *j;
    long status = request("GET", url, NULL, true, &j);
    next_older = now_ms() + 800;
    if (status == 200 && cJSON_IsArray(j)) {
        pthread_mutex_lock(&g_lock);
        model_add_older(channel, before, j);
        pthread_mutex_unlock(&g_lock);
        set_status("%s", "");
    } else if (status == 429) {
        next_older = now_ms() + 5000;
        set_status("Rate limited, scroll up again in a moment");
    } else if (status) {
        set_status("Could not load older messages: HTTP %ld", status);
    }
    cJSON_Delete(j);
}

/* Moves the account's read marker, so other devices show it as read too. */
static void mark_read(void)
{
    char channel[ID_LEN], message[ID_LEN], url[URL_LEN + 128];
    if (now_ms() < next_ack)
        return;
    pthread_mutex_lock(&g_lock);
    bool wanted = model_read_target(channel, message) && !strcmp(channel, cur_channel);
    pthread_mutex_unlock(&g_lock);
    /* One attempt per message: a refusal is not retried in a loop. */
    if (!wanted || (!strcmp(channel, acked_channel) && !strcmp(message, acked_message)))
        return;
    strcpy(acked_channel, channel);
    strcpy(acked_message, message);
    next_ack = now_ms() + 1500;

    snprintf(url, sizeof(url), "%s/v1/channels/%s/messages/%s/ack", api, channel, message);
    long status = request("POST", url, "{}", true, NULL);
    if (status >= 200 && status < 300) {
        pthread_mutex_lock(&g_lock);
        model_set_read(channel, message, 0);
        pthread_mutex_unlock(&g_lock);
    } else if (status) {
        set_status("Could not mark as read: HTTP %ld", status);
    }
}

static void post_message(const char *channel, const char *text, const char *reply_to,
                         bool ping)
{
    static unsigned counter;
    char url[URL_LEN + 96], nonce[32];
    snprintf(url, sizeof(url), "%s/v1/channels/%s/messages", api, channel);
    snprintf(nonce, sizeof(nonce), "v%lx%x", (unsigned long)time(NULL), ++counter);

    cJSON *body = cJSON_CreateObject();
    cJSON_AddStringToObject(body, "content", text);
    cJSON_AddStringToObject(body, "nonce", nonce);
    if (*reply_to) {
        cJSON *ref = cJSON_AddObjectToObject(body, "message_reference");
        cJSON_AddStringToObject(ref, "message_id", reply_to);
        cJSON_AddStringToObject(ref, "channel_id", channel);
        cJSON_AddNumberToObject(ref, "type", 0);
        if (!ping) {
            /* Only the reply ping is switched off; typed mentions still work. */
            cJSON *allowed = cJSON_AddObjectToObject(body, "allowed_mentions");
            cJSON_AddFalseToObject(allowed, "replied_user");
        }
    }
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

/* ---------- file upload ---------- */

static int upload_progress(void *u, curl_off_t dt, curl_off_t dn, curl_off_t total, curl_off_t now)
{
    (void)u; (void)dt; (void)dn;
    pthread_mutex_lock(&info_lock);
    if (total > 0)
        up.percent = (int)(now * 100 / total);
    bool stop = up.cancel || req.quit || req.logout;
    pthread_mutex_unlock(&info_lock);
    return stop;
}

static void upload_failed(const char *fmt, ...) __attribute__((format(printf, 1, 2)));
static void upload_failed(const char *fmt, ...)
{
    char text[sizeof(up.error)];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(text, sizeof(text), fmt, ap);
    va_end(ap);
    pthread_mutex_lock(&info_lock);
    strcpy(up.error, text);
    up.error_at = now_ms();
    pthread_mutex_unlock(&info_lock);
    debug("%s", text);
}

static void upload_post(void)
{
    static unsigned counter;
    char nonce[32];
    snprintf(nonce, sizeof(nonce), "f%lx%x", (unsigned long)time(NULL), ++counter);
    cJSON *body = cJSON_CreateObject();
    cJSON_AddStringToObject(body, "content", up.caption);
    cJSON_AddStringToObject(body, "nonce", nonce);
    cJSON *list = cJSON_AddArrayToObject(body, "attachments");
    cJSON *a = cJSON_CreateObject();
    cJSON_AddNumberToObject(a, "id", 0);
    cJSON_AddStringToObject(a, "filename", up.name);
    cJSON_AddItemToArray(list, a);
    char *json = cJSON_PrintUnformatted(body);
    cJSON_Delete(body);

    CURL *c = curl_easy_init();
    if (!c || !json) {
        upload_failed("Not sent: out of memory");
        if (c)
            curl_easy_cleanup(c);
        free(json);
        return;
    }
    curl_mime *form = curl_mime_init(c);
    curl_mimepart *part = curl_mime_addpart(form);
    curl_mime_name(part, "payload_json");
    curl_mime_type(part, "application/json");
    curl_mime_data(part, json, CURL_ZERO_TERMINATED);
    part = curl_mime_addpart(form);
    curl_mime_name(part, "files[0]");
    CURLcode rc = up.data ? curl_mime_data(part, (const char *)up.data, up.len)
                          : curl_mime_filedata(part, up.path);
    curl_mime_filename(part, up.name);
    curl_mime_type(part, up.mime);

    struct curl_slist *headers = curl_slist_append(NULL, "Accept: application/json");
    headers = curl_slist_append(headers, up.auth);
    headers = curl_slist_append(headers, "Expect:");
    Buf b = {0};
    common_options(c, up.url);
    curl_easy_setopt(c, CURLOPT_HTTPHEADER, headers);
    curl_easy_setopt(c, CURLOPT_MIMEPOST, form);
    curl_easy_setopt(c, CURLOPT_LOW_SPEED_LIMIT, 1L);
    curl_easy_setopt(c, CURLOPT_LOW_SPEED_TIME, 60L);
    curl_easy_setopt(c, CURLOPT_WRITEFUNCTION, on_body);
    curl_easy_setopt(c, CURLOPT_WRITEDATA, &b);
    curl_easy_setopt(c, CURLOPT_NOPROGRESS, 0L);
    curl_easy_setopt(c, CURLOPT_XFERINFOFUNCTION, upload_progress);

    long status = 0;
    debug("uploading %u bytes (%s)", (unsigned)up.len, up.mime);
    if (rc == CURLE_OK)
        rc = curl_easy_perform(c);
    if (rc == CURLE_OK)
        curl_easy_getinfo(c, CURLINFO_RESPONSE_CODE, &status);
    debug("upload finished: curl %d, HTTP %ld", rc, status);
    cJSON *j = b.data ? cJSON_Parse(b.data) : NULL;
    if (rc == CURLE_ABORTED_BY_CALLBACK) {
        upload_failed("Upload cancelled (it may still arrive)");
    } else if (rc == CURLE_READ_ERROR) {
        upload_failed("Not sent: could not read the file");
    } else if (rc != CURLE_OK) {
        upload_failed("Not sent: %.60s", curl_easy_strerror(rc));
    } else if (status == 413) {
        upload_failed("Not sent: the server says it is too large");
    } else if (status == 429) {
        upload_failed("Not sent: rate limited, try again shortly");
    } else if (status < 200 || status >= 300) {
        upload_failed("Not sent: HTTP %ld %.60s", status, jstr(j, "code"));
    } else if (j) {
        pthread_mutex_lock(&g_lock);
        model_dispatch("MESSAGE_CREATE", j);
        pthread_mutex_unlock(&g_lock);
    }
    cJSON_Delete(j);
    free(b.data);
    free(json);
    curl_slist_free_all(headers);
    curl_mime_free(form);
    curl_easy_cleanup(c);
}

static void *upload_main(void *arg)
{
    (void)arg;
    upload_post();
    pthread_mutex_lock(&info_lock);
    up.done = true;
    pthread_mutex_unlock(&info_lock);
    return NULL;
}

static void upload_release(void)
{
    free(up.data);
    free(up.caption);
    up.data = NULL;
    up.caption = NULL;
}

/* Network thread: finishes an upload that has ended. With "stop" it also
 * cancels a running one and waits for it. */
static void upload_reap(bool stop)
{
    pthread_mutex_lock(&info_lock);
    if (stop)
        up.cancel = true;
    bool join = up.running && (stop || up.done);
    pthread_mutex_unlock(&info_lock);
    if (join)
        pthread_join(up.thread, NULL);
    pthread_mutex_lock(&info_lock);
    if (join || (stop && up.pending)) {
        upload_release();
        up.running = up.pending = false;
    }
    if (stop)
        up.error[0] = '\0';
    pthread_mutex_unlock(&info_lock);
}

/* Network thread, once signed in and connected. */
static void upload_start(void)
{
    pthread_mutex_lock(&info_lock);
    bool wanted = up.pending && !up.running;
    if (wanted) {
        up.pending = false;
        up.running = true;
        up.done = false;
        snprintf(up.url, sizeof(up.url), "%s/v1/channels/%s/messages", api, up.channel);
        snprintf(up.auth, sizeof(up.auth), "Authorization: %s", token);
    }
    pthread_mutex_unlock(&info_lock);
    if (!wanted)
        return;
    if (!url_allowed(up.url, "https://", "http://")) {
        upload_failed("Not sent: refusing a non-HTTPS address");
        goto drop;
    }
    pthread_attr_t attr;
    pthread_attr_init(&attr);
    pthread_attr_setstacksize(&attr, 512 * 1024);
    int rc = pthread_create(&up.thread, &attr, upload_main, NULL);
    pthread_attr_destroy(&attr);
    if (!rc)
        return;
    upload_failed("Not sent: could not start the upload");
drop:
    pthread_mutex_lock(&info_lock);
    upload_release();
    up.running = false;
    pthread_mutex_unlock(&info_lock);
}

bool net_send_file(const char *caption, unsigned char *data, size_t len,
                   const char *path, const char *filename, const char *mime)
{
    char channel[ID_LEN];
    pthread_mutex_lock(&g_lock);
    strcpy(channel, g_model.open_channel);
    pthread_mutex_unlock(&g_lock);

    char *text = strdup(caption);
    bool ok = false;
    pthread_mutex_lock(&info_lock);
    if (text && *channel && len && !up.pending && !up.running) {
        up.caption = text;
        up.data = data;
        up.len = len;
        utf8_copy(up.path, sizeof(up.path), path);
        utf8_copy(up.name, sizeof(up.name), filename);
        utf8_copy(up.mime, sizeof(up.mime), mime);
        strcpy(up.channel, channel);
        up.percent = 0;
        up.cancel = false;
        up.error[0] = '\0';
        up.pending = ok = true;
    }
    pthread_mutex_unlock(&info_lock);
    if (!ok)
        free(text);
    return ok;
}

bool net_upload_active(void)
{
    pthread_mutex_lock(&info_lock);
    /* Busy until the thread has been joined, matching net_send_file. */
    bool active = up.pending || up.running;
    pthread_mutex_unlock(&info_lock);
    return active;
}

void net_cancel_upload(void)
{
    pthread_mutex_lock(&info_lock);
    up.cancel = true;
    if (up.pending) {           /* not started yet */
        upload_release();
        up.pending = false;
    }
    pthread_mutex_unlock(&info_lock);
}

void net_upload_status(char *out, size_t size)
{
    pthread_mutex_lock(&info_lock);
    if (up.pending)
        snprintf(out, size, "Waiting to upload...");
    else if (up.running && !up.done)
        snprintf(out, size, up.percent >= 100 ? "Finishing upload..." : "Uploading %d%%",
                 up.percent);
    else if (*up.error && now_ms() - up.error_at < 12000)
        snprintf(out, size, "%s", up.error);
    else if (size)
        out[0] = '\0';
    pthread_mutex_unlock(&info_lock);
}

static void delete_message(const char *channel, const char *id)
{
    char url[URL_LEN + 96];
    snprintf(url, sizeof(url), "%s/v1/channels/%s/messages/%s", api, channel, id);
    set_status("Deleting...");
    cJSON *j;
    long status = request("DELETE", url, NULL, true, &j);
    if ((status >= 200 && status < 300) || status == 404) {     /* gone either way */
        cJSON *d = cJSON_CreateObject();
        cJSON_AddStringToObject(d, "id", id);
        cJSON_AddStringToObject(d, "channel_id", channel);
        pthread_mutex_lock(&g_lock);
        model_dispatch("MESSAGE_DELETE", d);
        pthread_mutex_unlock(&g_lock);
        cJSON_Delete(d);
        set_status("%s", "");
    } else if (status == 403) {
        set_status("Not deleted: you may not delete that message");
    } else if (status == 429) {
        set_status("Not deleted: rate limited, try again shortly");
    } else if (status) {
        set_status("Not deleted: HTTP %ld %s", status, jstr(j, "code"));
    } else {
        set_status("Not deleted: network error");
    }
    cJSON_Delete(j);
}

static const char *invite_problem(const char *code, long status)
{
    if (!strcmp(code, "UNKNOWN_INVITE") || !strcmp(code, "UNKNOWN_GUILD") ||
        !strcmp(code, "UNKNOWN_CHANNEL"))
        return "This invite is invalid or has expired.";
    if (!strcmp(code, "MAX_GUILDS"))
        return "You are in the maximum number of communities.";
    if (!strcmp(code, "USER_BANNED_FROM_GUILD") || !strcmp(code, "USER_IP_BANNED_FROM_GUILD"))
        return "You are banned from that community.";
    if (!strcmp(code, "NSFW_CONTENT_AGE_RESTRICTED"))
        return "That community is age-restricted.";
    if (!strcmp(code, "INVITES_DISABLED") || !strcmp(code, "FEATURE_TEMPORARILY_DISABLED"))
        return "Invites are turned off right now.";
    if (!strcmp(code, "ACCOUNT_LIMITED"))
        return "Your account is limited and cannot join.";
    if (!strcmp(code, "MAX_GUILD_MEMBERS") || !strcmp(code, "MAX_GROUP_DM_RECIPIENTS"))
        return "That one is full.";
    if (status == 429)
        return "Rate limited, try again shortly.";
    return status ? "Could not use that invite." : "Network error.";
}

/* Fills "inv" from an invite object, if it is still the one on screen. */
static void invite_result(unsigned gen, InviteState state, long status, const cJSON *j)
{
    pthread_mutex_lock(&info_lock);
    if (gen == inv_gen) {
        inv.state = state;
        if (state == INVITE_ERROR) {
            snprintf(inv.error, sizeof(inv.error), "%s", invite_problem(jstr(j, "code"), status));
        } else if (j) {
            const cJSON *guild = cJSON_GetObjectItemCaseSensitive(j, "guild");
            const cJSON *channel = cJSON_GetObjectItemCaseSensitive(j, "channel");
            inv.group = !guild;
            utf8_copy(inv.name, sizeof(inv.name), guild ? jstr(guild, "name") : jstr(channel, "name"));
            if (!*inv.name)
                strcpy(inv.name, inv.group ? "Group chat" : "Community");
            utf8_copy(inv.guild_id, sizeof(inv.guild_id), jstr(guild, "id"));
            utf8_copy(inv.channel, sizeof(inv.channel), jstr(channel, "name"));
            inv.icon[0] = '\0';
            if (*inv.guild_id && *jstr(guild, "icon") &&
                strlen(inv.guild_id) + strlen(jstr(guild, "icon")) + 2 <= ASSET_LEN)
                snprintf(inv.icon, sizeof(inv.icon), "%s/%s", inv.guild_id, jstr(guild, "icon"));
            const cJSON *n = cJSON_GetObjectItemCaseSensitive(j, "member_count");
            if (cJSON_IsNumber(n))
                inv.members = n->valueint;
            n = cJSON_GetObjectItemCaseSensitive(j, "presence_count");
            if (cJSON_IsNumber(n))
                inv.online = n->valueint;
        }
    }
    pthread_mutex_unlock(&info_lock);
}

static void invite_look(const char *code, unsigned gen)
{
    char url[URL_LEN + 96];
    snprintf(url, sizeof(url), "%s/v1/invites/%s", api, code);
    cJSON *j;
    long status = request("GET", url, NULL, false, &j);
    bool ok = status >= 200 && status < 300 && j;
    invite_result(gen, ok ? INVITE_READY : INVITE_ERROR, status, j);
    cJSON_Delete(j);
}

static void invite_accept(const char *code, unsigned gen)
{
    char url[URL_LEN + 96];
    snprintf(url, sizeof(url), "%s/v1/invites/%s", api, code);
    cJSON *j;
    long status = request("POST", url, "", true, &j);
    bool ok = status >= 200 && status < 300;
    invite_result(gen, ok ? INVITE_JOINED : INVITE_ERROR, status, j);
    cJSON_Delete(j);
}

static bool code_ok(const char *code)
{
    if (!*code || strlen(code) >= sizeof(inv.code))
        return false;
    for (const char *p = code; *p; p++)
        if (!((*p >= '0' && *p <= '9') || (*p >= 'a' && *p <= 'z') ||
              (*p >= 'A' && *p <= 'Z') || *p == '-' || *p == '_'))
            return false;
    return true;
}

void net_invite_open(const char *code)
{
    if (!code_ok(code))
        return;
    pthread_mutex_lock(&info_lock);
    memset(&inv, 0, sizeof(inv));
    inv_gen++;
    strcpy(inv.code, code);
    inv.state = INVITE_LOADING;
    req.invite_look = true;
    req.invite_accept = false;
    pthread_mutex_unlock(&info_lock);
}

void net_invite_join(void)
{
    pthread_mutex_lock(&info_lock);
    if (inv.state == INVITE_READY) {
        inv.state = INVITE_JOINING;
        req.invite_accept = true;
    }
    pthread_mutex_unlock(&info_lock);
}

void net_invite_close(void)
{
    pthread_mutex_lock(&info_lock);
    memset(&inv, 0, sizeof(inv));
    inv_gen++;
    req.invite_look = req.invite_accept = false;
    pthread_mutex_unlock(&info_lock);
}

void net_invite_get(InviteInfo *out)
{
    pthread_mutex_lock(&info_lock);
    *out = inv;
    pthread_mutex_unlock(&info_lock);
}

static const char *status_name(char c)
{
    return c == 'i' ? "idle" : c == 'd' ? "dnd" : c == 'x' ? "invisible" : "online";
}

static cJSON *custom_status(const char *text)
{
    if (!*text)
        return cJSON_CreateNull();
    cJSON *c = cJSON_CreateObject();
    cJSON_AddStringToObject(c, "text", text);
    return c;
}

/* Saves the status with the account, then tells this session. */
static bool set_self_status(CURL *ws, char status, const char *text)
{
    char url[URL_LEN + 96];
    snprintf(url, sizeof(url), "%s/v1/users/@me/settings", api);
    cJSON *body = cJSON_CreateObject();
    cJSON_AddStringToObject(body, "status", status_name(status));
    cJSON_AddItemToObject(body, "custom_status", custom_status(text));
    char *s = cJSON_PrintUnformatted(body);
    cJSON_Delete(body);
    cJSON *j;
    long code = request("PATCH", url, s, true, &j);
    free(s);
    cJSON_Delete(j);
    if (code < 200 || code >= 300) {
        if (code == 429)
            set_status("Status not changed: rate limited, try again shortly");
        else if (code)
            set_status("Status not changed: HTTP %ld", code);
        else
            set_status("Status not changed: network error");
        return true;
    }
    pthread_mutex_lock(&g_lock);
    model_set_self(status, text);
    pthread_mutex_unlock(&g_lock);
    set_status("%s", "");
    cJSON *d = cJSON_CreateObject();
    cJSON_AddStringToObject(d, "status", status_name(status));
    cJSON_AddBoolToObject(d, "afk", 0);
    cJSON_AddItemToObject(d, "custom_status", custom_status(text));
    return ws_send_json(ws, payload(3, d));
}

static void edit_message(const char *channel, const char *id, char *text)
{
    char url[URL_LEN + 96];
    snprintf(url, sizeof(url), "%s/v1/channels/%s/messages/%s", api, channel, id);
    cJSON *body = cJSON_CreateObject();
    cJSON_AddStringToObject(body, "content", text);
    char *s = cJSON_PrintUnformatted(body);
    cJSON_Delete(body);
    set_status("Saving the edit...");
    cJSON *j;
    long status = request("PATCH", url, s, true, &j);
    free(s);
    if (status >= 200 && status < 300) {
        if (j) {
            pthread_mutex_lock(&g_lock);
            model_dispatch("MESSAGE_UPDATE", j);
            pthread_mutex_unlock(&g_lock);
        }
        set_status("%s", "");
    } else if (status == 403) {
        set_status("Not edited: you may not edit that message");
    } else if (status == 429) {
        set_status("Not edited: rate limited, try again shortly");
    } else if (status) {
        set_status("Not edited: HTTP %ld %s", status, jstr(j, "code"));
    } else {
        set_status("Not edited: network error");
    }
    cJSON_Delete(j);
}

bool net_edit_message(const char *channel, const char *message, const char *text)
{
    if (!*channel || !*message || !*text)
        return false;
    pthread_mutex_lock(&info_lock);
    bool ok = !req.edit;
    if (ok) {
        req.edit = strdup(text);
        ok = req.edit != NULL;
        utf8_copy(req.edit_channel, sizeof(req.edit_channel), channel);
        utf8_copy(req.edit_id, sizeof(req.edit_id), message);
    }
    pthread_mutex_unlock(&info_lock);
    return ok;
}

bool net_set_status(char status, const char *text)
{
    pthread_mutex_lock(&info_lock);
    bool ok = !req.self_set;
    if (ok) {
        req.self_set = true;
        req.self_status = status;
        utf8_copy(req.self_text, sizeof(req.self_text), text ? text : "");
    }
    pthread_mutex_unlock(&info_lock);
    return ok;
}

void net_typing(void)
{
    pthread_mutex_lock(&info_lock);
    req.typing = true;
    pthread_mutex_unlock(&info_lock);
}

bool net_delete_message(const char *channel, const char *message)
{
    if (!*channel || !*message)
        return false;
    pthread_mutex_lock(&info_lock);
    bool ok = !req.del;
    if (ok) {
        req.del = true;
        utf8_copy(req.del_channel, sizeof(req.del_channel), channel);
        utf8_copy(req.del_id, sizeof(req.del_id), message);
    }
    pthread_mutex_unlock(&info_lock);
    return ok;
}

static bool handle_requests(CURL *ws, bool ready)
{
    char *text = NULL, channel[ID_LEN], reply_to[ID_LEN] = "";
    char del_channel[ID_LEN] = "", del_id[ID_LEN] = "";
    char edit_channel[ID_LEN] = "", edit_id[ID_LEN] = "", *edit = NULL;
    bool typing = false, self_set = false;
    char self_status = 'o', self_text[130] = "";
    char invite_code[64] = "";
    bool look = false, accept = false;
    unsigned invite_gen = 0;
    bool reply_ping = true;
    bool opened = false, reading;

    pthread_mutex_lock(&info_lock);
    if (req.open) {
        req.open = false;
        strcpy(cur_channel, req.channel);
        acked_channel[0] = '\0';
        if (*cur_channel) {     /* closing keeps the community subscription */
            opened = true;
            strcpy(cur_guild, req.guild);
        }
        history_wanted = *cur_channel != '\0';
    }
    reading = req.reading;
    bool older = ready && req.older && !opened;
    if (ready)
        req.older = false;
    if (req.reload) {
        req.reload = false;
        history_wanted = *cur_channel != '\0';
    }
    if (ready && req.send) {
        text = req.send;
        strcpy(channel, req.send_channel);
        strcpy(reply_to, req.reply_to);
        reply_ping = req.reply_ping;
    }
    if (ready && req.edit) {
        edit = req.edit;                /* ours until we free it below */
        req.edit = NULL;
        strcpy(edit_channel, req.edit_channel);
        strcpy(edit_id, req.edit_id);
    }
    if (ready && (req.invite_look || req.invite_accept)) {
        look = req.invite_look;
        accept = req.invite_accept;
        req.invite_look = req.invite_accept = false;
        strcpy(invite_code, inv.code);
        invite_gen = inv_gen;
    }
    if (ready && req.self_set) {
        req.self_set = false;
        self_set = true;
        self_status = req.self_status;
        strcpy(self_text, req.self_text);
    }
    if (ready && req.typing) {
        req.typing = false;
        typing = *cur_channel != '\0';
    }
    if (ready && req.del) {
        req.del = false;
        strcpy(del_channel, req.del_channel);
        strcpy(del_id, req.del_id);
    }
    pthread_mutex_unlock(&info_lock);

    upload_reap(false);
    if (!ready)
        return true;
    upload_start();
    if (opened && *cur_guild && !send_subscription(ws, cur_guild))
        return false;
    if (!opened && *cur_guild && *cur_channel && !refresh_subscription(ws))
        return false;
    if (history_wanted) {
        history_wanted = false;
        fetch_history();
    } else if (older) {
        fetch_older();
    }
    if (reading)
        mark_read();
    if (look)
        invite_look(invite_code, invite_gen);
    if (accept)
        invite_accept(invite_code, invite_gen);
    if (*del_id)
        delete_message(del_channel, del_id);
    if (edit) {
        edit_message(edit_channel, edit_id, edit);
        free(edit);
    }
    if (self_set && !set_self_status(ws, self_status, self_text))
        return false;
    if (typing) {
        char url[URL_LEN + 96];
        snprintf(url, sizeof(url), "%s/v1/channels/%s/typing", api, cur_channel);
        cJSON *j;
        request("POST", url, "", true, &j);
        cJSON_Delete(j);
    }
    if (text) {
        post_message(channel, text, reply_to, reply_ping);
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
    if (!root) {
        debug("could not parse %u bytes (out of memory?)", (unsigned)strlen(text));
        return false;
    }
    const cJSON *jop = cJSON_GetObjectItemCaseSensitive(root, "op");
    const cJSON *d = cJSON_GetObjectItemCaseSensitive(root, "d");
    int op = cJSON_IsNumber(jop) ? jop->valueint : -1;
    bool ok = true;

    if (op == 7 || op == 9)
        debug("server sent op %d (%s)", op, op == 7 ? "reconnect" : "invalid session");
    if (op == 10) {             /* Hello */
        debug("hello; %s", (*session_id && have_seq) ? "resuming" : "identifying");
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
        long long began = now_ms();
        if (!strcmp(t, "READY"))
            debug("READY received, %u bytes", (unsigned)strlen(text));
        pthread_mutex_lock(&g_lock);
        if (!strcmp(t, "READY"))
            model_ready(d);
        else
            model_dispatch(t, d);
        int guilds = g_model.guild_count - 1;
        pthread_mutex_unlock(&g_lock);
        if (!strcmp(t, "READY") || !strcmp(t, "RESUMED"))
            debug("%s handled: %d communities, %lld ms", t, guilds, now_ms() - began);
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
    char detail[CURL_ERROR_SIZE] = "";
    curl_easy_setopt(c.ws, CURLOPT_ERRORBUFFER, detail);
    debug("gateway connecting: %.100s", url);
    CURLcode rc = curl_easy_perform(c.ws);
    debug("gateway connect: curl %d %s", rc, *detail ? detail : curl_easy_strerror(rc));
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
                debug("gateway receive: curl %d %s, %u bytes buffered", rc, detail, (unsigned)msg.len);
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
            if (!send_heartbeat(c.ws)) {
                debug("heartbeat send failed");
                break;
            }
            c.next_beat = now + c.interval;
        }
        if (!handle_requests(c.ws, c.ready)) {
            debug("dropping gateway: could not send a request");
            break;
        }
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
    debug("FluxVita 2.4, %.80s", curl_version());
    debug("instance %.120s, %s", instance, *token ? "signed in" : "not signed in");
    int backoff = 1000;
    bool discovered = false;

    while (!quitting()) {
        upload_reap(false);     /* also while there is no connection */
        pthread_mutex_lock(&info_lock);
        bool logout = req.logout;
        req.logout = false;
        pthread_mutex_unlock(&info_lock);
        if (logout) {
            upload_reap(true);
            sign_out();
            cur_guild[0] = cur_channel[0] = '\0';
            history_wanted = false;
            pthread_mutex_lock(&info_lock);
            free(req.send);
            free(req.edit);
            req.send = req.edit = NULL;
            req.open = req.reload = req.reading = req.older = false;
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
            upload_reap(true);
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

    upload_reap(true);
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
    memset(&up, 0, sizeof(up));
    log_start = now_ms();
    log_next = log_count = 0;
    char log_path[URL_LEN];
    data_path(log_path, sizeof(log_path), "log.txt");
    remove(log_path);           /* one run per file */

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
    free(req.edit);
    req.send = req.edit = NULL;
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
    return net_send_reply(text, "", true);
}

bool net_send_reply(const char *text, const char *reply_to, bool ping)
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
        utf8_copy(req.reply_to, ID_LEN, reply_to);
        req.reply_ping = ping;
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

void net_close_channel(void) { net_open_channel("", ""); }

void net_set_reading(bool reading)
{
    pthread_mutex_lock(&info_lock);
    req.reading = reading;
    pthread_mutex_unlock(&info_lock);
}

void net_reload(void)      { flag(&req.reload); }
void net_load_older(void)  { flag(&req.older); }
void net_retry_login(void) { flag(&req.retry_login); }
void net_logout(void)      { flag(&req.logout); }
