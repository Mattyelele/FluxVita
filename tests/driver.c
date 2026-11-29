/* Runs the app's real network and model code on a PC against mock_server.py. */
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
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
    net_open_channel("100", "201");
    WAIT("loads history oldest first", g_model.message_count == 2 &&
         !strcmp(g_model.messages[0].content, "first") &&
         !strcmp(g_model.messages[1].content, "hi @Sam :wave: [file: a.png]"));
    WAIT("subscribes and gets a live message", has("live after subscribe"));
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
    assert(net_send_message("revoke me"));
    WAIT("stops on a rejected token", state() == NET_LOGIN_FAILED);
    sleep(3);
    assert(state() == NET_LOGIN_FAILED);
    net_stop();
    puts("PASS");
    return 0;
}
