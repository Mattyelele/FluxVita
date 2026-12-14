/* Runs the app's real network and model code on a PC against mock_server.py. */
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>
#include "net.h"

#define WAIT(what, cond) do { int i_ = 0; for (;; i_++) { \
    pthread_mutex_lock(&g_lock); int ok_ = (cond); pthread_mutex_unlock(&g_lock); \
    if (ok_) break; \
    if (i_ > 600) { NetInfo n_; net_get_info(&n_); \
        printf("FAIL %s (state %d: %s)\n", what, n_.state, n_.status); exit(1); } \
    usleep(20000); } printf("ok   %s\n", what); } while (0)

static NetState state(void) { NetInfo n; net_get_info(&n); return n.state; }
static int has(const char *s)
{
    for (int i = 0; i < g_model.message_count; i++)
        if (strstr(g_model.messages[i].content, s))
            return 1;
    return 0;
}

int main(int argc, char **argv)
{
    (void)argc;
    setvbuf(stdout, NULL, _IONBF, 0);
    NetConfig c = {argv[1], "/etc/ssl/certs/ca-certificates.crt", true};
    assert(net_start(&c) == 0);

    WAIT("shows a sign-in code", state() == NET_LOGIN);
    NetInfo n;
    net_get_info(&n);
    assert(!strcmp(n.login_code, "ABCDEF-GHJKMN"));
    assert(strstr(n.login_url, "/login?handoff=1"));
    WAIT("signs in and receives READY", state() == NET_ONLINE);
    WAIT("lists DMs and community", g_model.guild_count == 2 &&
         !strcmp(g_model.guilds[0].channels[0].name, "Sam") &&
         !strcmp(g_model.guilds[1].name, "Test Community"));
    WAIT("orders channels under categories", g_model.guilds[1].count == 3 &&
         !strcmp(g_model.guilds[1].channels[0].name, "lobby") &&
         !strcmp(g_model.guilds[1].channels[1].name, "Chat") &&
         !strcmp(g_model.guilds[1].channels[2].name, "general"));
    WAIT("applies read markers, mentions and mutes",
         channel_unread(&g_model.guilds[1].channels[2]) &&
         g_model.guilds[1].channels[2].mentions == 2 &&
         g_model.guilds[1].channels[0].muted);
    net_open_channel("100", "201");
    WAIT("loads history oldest first", g_model.message_count == 2 &&
         !strcmp(g_model.messages[0].content, "first") &&
         !strcmp(g_model.messages[1].content, "hi @Sam :wave: [file: a.png]"));
    pthread_mutex_lock(&g_lock);
    assert(g_model.history_complete);       /* a short first page */
    g_model.history_complete = false;       /* pretend there is more */
    pthread_mutex_unlock(&g_lock);
    net_load_older();
    WAIT("loads older messages", g_model.message_count == 3 &&
         !strcmp(g_model.messages[0].content, "much older") && g_model.history_complete);
    sleep(1);
    pthread_mutex_lock(&g_lock);
    assert(channel_unread(&g_model.guilds[1].channels[2]));  /* not on screen yet */
    assert(!strcmp(g_model.new_after, "500"));
    pthread_mutex_unlock(&g_lock);
    net_set_reading(true);
    WAIT("subscribes and gets a live message", has("live after subscribe"));
    WAIT("marks the channel read", !channel_unread(&g_model.guilds[1].channels[2]) &&
         g_model.guilds[1].channels[2].mentions == 0);
    InviteInfo iv;
    net_invite_open("gone");
    WAIT("reports a dead invite", (net_invite_get(&iv), iv.state == INVITE_ERROR &&
         strstr(iv.error, "invalid or has expired")));
    net_invite_open("abc-123");
    WAIT("looks an invite up", (net_invite_get(&iv), iv.state == INVITE_READY &&
         !strcmp(iv.name, "Fresh Place") && iv.members == 1234 && iv.online == 56 &&
         !strcmp(iv.channel, "welcome") && !strcmp(iv.icon, "900/iconhash") && !iv.group));
    net_invite_join();
    WAIT("joins from an invite", (net_invite_get(&iv), iv.state == INVITE_JOINED &&
         !strcmp(iv.guild_id, "900")));
    net_invite_close();
    net_invite_get(&iv);
    assert(iv.state == INVITE_NONE);
    net_invite_open("not/a code");
    net_invite_get(&iv);
    assert(iv.state == INVITE_NONE);                    /* refused, nothing is sent */
    char who[160];
    WAIT("shows who is typing", (model_typing_text(time(NULL), who, sizeof(who)),
         !strcmp(who, "Sam is typing...")));
    WAIT("learns a presence", model_presence("2") == 'i' && !model_presence("9"));
    WAIT("reads READY presences", model_presence("3") == 'd');
    WAIT("reads our status from READY", (model_self_status(who, sizeof(who)),
         model_self_status(NULL, 0) == 'i' && !strcmp(who, "hello")));
    assert(net_set_status('d', "gone fishing"));
    WAIT("sets status and text", (model_self_status(who, sizeof(who)),
         model_self_status(NULL, 0) == 'd' && !strcmp(who, "gone fishing")));
    assert(net_set_status('d', ""));
    WAIT("clears the text", (model_self_status(who, sizeof(who)), !*who));
    net_typing();
    assert(net_edit_message("201", "503", "edited text"));
    WAIT("edits a message", has("edited text") && !has("live after subscribe"));
    WAIT("marks it edited", g_model.messages[g_model.message_count - 1].edited);
    assert(net_delete_message("201", "503"));
    WAIT("deletes a message", !has("edited text"));
    /* Uploads: from memory, from a file, and one the server refuses. */
    static char blob[300001];
    for (int i = 0; i < 30000; i++)
        memcpy(blob + i * 10, "0123456789", 10);
    char video[600], upload[128];
    snprintf(video, sizeof(video), "%s/v.mp4", argv[1]);
    FILE *vf = fopen(video, "wb");
    assert(vf && fwrite(blob, 1, 300000, vf) == 300000);
    fclose(vf);
    unsigned char *copy = malloc(300000);
    memcpy(copy, blob, 300000);
    assert(net_send_file("a photo", copy, 300000, "", "p.jpg", "image/jpeg"));
    assert(net_upload_active());
    assert(!net_send_file("", NULL, 300000, video, "v.mp4", "video/mp4"));
    WAIT("uploads a picture with its caption", has("a photo [file: p.jpg]"));
    WAIT("upload finishes", !net_upload_active());
    assert(net_send_file("a clip", NULL, 300000, video, "v.mp4", "video/mp4"));
    WAIT("uploads a video from a file", has("a clip [file: v.mp4]"));
    WAIT("second upload finishes", !net_upload_active());
    assert(net_send_file("", NULL, 300000, video, "refuse.mp4", "video/mp4"));
    WAIT("reports a refused upload", (net_upload_status(upload, sizeof(upload)),
         strstr(upload, "HTTP 403 MISSING_PERMISSIONS") != NULL));

    assert(net_send_message("hello from vita \xe2\x9c\x93"));
    WAIT("sends a message once", has("hello from vita"));
    WAIT("resumes after a dropped socket", has("replayed after resume"));
    WAIT("back online", state() == NET_ONLINE);
    pthread_mutex_lock(&g_lock);
    int copies = 0;
    for (int i = 0; i < g_model.message_count; i++)
        copies += strstr(g_model.messages[i].content, "hello from vita") != NULL;
    pthread_mutex_unlock(&g_lock);
    assert(copies == 1);
    assert(net_send_reply("a reply", "500", false));
    WAIT("sends a reply", has("a reply"));
    assert(net_send_message("revoke me"));
    WAIT("stops on a rejected token", state() == NET_LOGIN_FAILED);
    sleep(3);
    assert(state() == NET_LOGIN_FAILED);
    char line[DEBUG_WIDTH];
    int requests = 0, secrets = 0;
    for (int i = 0; net_debug_line(i, line, sizeof(line)); i++) {
        requests += strstr(line, ": HTTP 20") != NULL;
        secrets += strstr(line, "flx_test") || strstr(line, "s3cret") ||
                   strstr(line, "ABCDEF") || strstr(line, "hello from vita");
    }
    assert(requests > 3 && !secrets);
    puts("ok   debug log records requests without secrets");
    net_stop();
    puts("PASS");
    return 0;
}
