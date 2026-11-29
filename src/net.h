/* Network thread: discovery, sign-in, Gateway and HTTP API calls.
 * Portable C (pthread + libcurl) so it can also be tested on a PC. */
#ifndef NET_H
#define NET_H

#include <stdbool.h>
#include "model.h"

typedef enum {
    NET_CONNECTING,   /* see status text */
    NET_LOGIN,        /* show login_url and login_code */
    NET_LOGIN_FAILED, /* waiting for the user to ask for a new code */
    NET_ONLINE
} NetState;

typedef struct {
    NetState state;
    char status[200];     /* what is happening, or the last error */
    char login_url[256];
    char login_code[32];
} NetInfo;

typedef struct {
    const char *data_dir;   /* holds instance.txt and token.txt */
    const char *ca_file;    /* CA bundle for TLS */
    bool allow_insecure;    /* tests only: permit http:// and ws:// */
} NetConfig;

int  net_start(const NetConfig *config);
void net_stop(void);

/* Safe to call from the UI thread; none of these block on the network. */
void net_get_info(NetInfo *out);
void net_open_channel(const char *guild_id, const char *channel_id);
bool net_send_message(const char *text);  /* false if one is still sending */
void net_reload(void);
void net_retry_login(void);
void net_logout(void);

#endif
