/* Network thread: discovery, sign-in, Gateway and HTTP API calls.
 * Portable C (pthread + libcurl) so it can also be tested on a PC. */
#ifndef NET_H
#define NET_H

#include <stdbool.h>
#include <stddef.h>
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
/* The same, as a reply to a message of the open channel. "ping" says whether
 * it notifies the author. */
bool net_send_reply(const char *text, const char *reply_to, bool ping);
/* Sends a file with an optional caption to the open channel, on its own thread
 * so that chat keeps working. The contents are "data" (malloc'd, and owned by
 * this module once it returns true) or, if data is NULL, the file at "path".
 * False if an upload is already going or no channel is open. */
bool net_send_file(const char *caption, unsigned char *data, size_t len,
                   const char *path, const char *filename, const char *mime);
bool net_upload_active(void);
void net_cancel_upload(void);
/* Progress, or why the last upload failed; "" otherwise. */
void net_upload_status(char *out, size_t size);
/* Deletes a message of the open channel. False if a delete is still waiting. */
bool net_delete_message(const char *channel, const char *message);
/* Replaces the text of one of our own messages in the open channel. */
bool net_edit_message(const char *channel, const char *message, const char *text);
/* Joining a community or group chat from an invite. net_invite_open looks the
 * code up (state LOADING, then READY or ERROR), net_invite_join accepts it
 * (JOINING, then JOINED or ERROR), and net_invite_close forgets it all. */
typedef enum { INVITE_NONE, INVITE_LOADING, INVITE_READY, INVITE_JOINING, INVITE_JOINED,
               INVITE_ERROR } InviteState;
typedef struct {
    InviteState state;
    char code[64];
    char name[NAME_LEN];        /* the community, or the group chat */
    char guild_id[ID_LEN];
    char icon[ASSET_LEN];
    char channel[NAME_LEN];
    int members, online;
    bool group;                 /* a group chat, not a community */
    char error[120];
} InviteInfo;
void net_invite_open(const char *code);
void net_invite_join(void);
void net_invite_close(void);
void net_invite_get(InviteInfo *out);

/* Tells the others we are typing in the open channel; lasts about 8 seconds. */
void net_typing(void);
/* Sets our status ('o','i','d','x') and custom text ("" for none). */
bool net_set_status(char status, const char *text);
void net_reload(void);
/* Fetches the page before the oldest message held, if there is one. */
void net_load_older(void);
void net_close_channel(void);
/* Whether the newest messages are on screen, so they can be marked read. */
void net_set_reading(bool reading);
void net_retry_login(void);
void net_logout(void);

/* Debug log: also written to log.txt in the data directory. It never holds
 * the token, sign-in codes or message text. */
#define DEBUG_LINES 200
#define DEBUG_WIDTH 220
/* Copies line "back" places from the newest (0 = newest). False past the end. */
bool net_debug_line(int back, char *out, size_t size);

/* Base URL for avatars and icons, "" until discovery has run. */
void net_media_base(char *out, size_t size);
void net_log(const char *line);

#endif
