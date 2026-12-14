/* App state shared between the network thread and the UI thread.
 * Every function here expects the caller to hold g_lock. */
#ifndef MODEL_H
#define MODEL_H

#include <pthread.h>
#include <stdbool.h>
#include "cJSON.h"

#define ID_LEN 24          /* snowflakes are decimal strings, at most 20 digits */
#define NAME_LEN 128
#define MAX_MESSAGES 400   /* only the open channel keeps messages */
#define HISTORY_PAGE 40    /* messages asked for at a time */
#define MSG_LEN 2048       /* bytes of one message kept for display */
#define ASSET_LEN 96       /* "userid/hash" or "guildid/hash" */
#define THUMB_W 320
#define THUMB_H 192

enum { CH_TEXT = 0, CH_DM = 1, CH_GROUP_DM = 3, CH_CATEGORY = 4, CH_ANNOUNCEMENT = 5 };

typedef struct {
    char id[ID_LEN];
    char parent_id[ID_LEN];
    char name[NAME_LEN];
    char last_message_id[ID_LEN];
    int type;
    int position;
    char last_read_id[ID_LEN];  /* "" when the account has no read marker */
    int mentions;          /* unread mentions */
    bool muted;
    char icon[ASSET_LEN];  /* avatar of the other person in a 1:1 DM */
    char recipient[ID_LEN]; /* who that is */
    bool nsfw, warned;     /* marked 18+ / has a content warning */
    int nsfw_override;     /* -1 inherit, 0 no, 1 yes */
} Channel;

typedef struct {
    char id[ID_LEN];       /* "" for the direct messages entry */
    char name[NAME_LEN];
    Channel *channels;     /* includes categories; UI skips them for selection */
    int count, cap;
    cJSON *my_roles;       /* array of role id strings */
    cJSON *roles;          /* the community's roles */
    cJSON *overwrites;     /* channel id -> its permission overwrites */
    bool owner;            /* we own it */
    long long timeout_until;    /* our timeout, seconds since 1970 UTC */
    bool muted, suppress_everyone, suppress_roles;
    char icon[ASSET_LEN];
    bool nsfw, warned;
} Guild;

typedef struct {
    char id[ID_LEN];
    char author[NAME_LEN];
    char *content;
    bool mentions_me;
    char author_id[ID_LEN];
    char avatar[ASSET_LEN];     /* "" if the author has none */
    char *image_url;            /* first image attachment that may be shown */
    char *image_src;            /* the original of it, to save */
    char image_name[64];        /* its file name */
    bool mine;                  /* we wrote it */
    int system;                 /* the type of a notice such as a join, else 0 */
    char *raw;                  /* what we typed, to edit it; ours only */
    char invite[48];            /* code of the first invite link in it, or "" */
    bool edited;
    int image_w, image_h;       /* size to draw it at */
    long long sent;             /* seconds since 1970 UTC, 0 if unknown */
    bool is_reply;
    char reply_author[NAME_LEN];
    char reply_text[100];       /* one line; "" if the original is gone */
} Message;

typedef struct {
    Guild *guilds;         /* guilds[0] is always "Direct messages" */
    int guild_count, guild_cap;

    char open_channel[ID_LEN];
    Message messages[MAX_MESSAGES];  /* oldest first */
    int message_count;
    bool history_loaded;
    bool history_complete; /* messages[0] is the first in the channel */
    bool hide_images;      /* 18+ or content-warning channel */
    bool hold_read;        /* marked unread elsewhere: don't re-mark */
    char new_after[ID_LEN];     /* messages after this were new on opening */

    unsigned version;      /* bumped on any change the UI should redraw */
    unsigned msg_version;  /* bumped when messages change */
} Model;

extern Model g_model;
extern pthread_mutex_t g_lock;

void model_reset(void);
void model_ready(const cJSON *d);
void model_dispatch(const char *event, const cJSON *d);
void model_open_channel(const char *channel_id);

/* Finds an invite code in a link such as https://host/invite/CODE or
 * fluxer.gg/CODE. With "bare", text that is nothing but a code counts too.
 * False if there is none. */
bool model_find_invite(const char *text, bool bare, char *out, size_t size);

/* Who is typing in the open channel, as one line ("" if nobody), dropping
 * those who stopped before "now" (seconds since 1970). */
/* Our own status: 'o' online, 'i' idle, 'd' do not disturb, 'x' invisible,
 * and the custom status text ("" for none). */
char model_self_status(char *text, size_t size);
void model_set_self(char status, const char *text);

/* Unique authors of the open channel's messages, newest first. */
int model_authors(char out[][ID_LEN], int max);
void model_typing_text(long long now, char *out, size_t size);
/* 'o'nline, 'i'dle, 'd'o not disturb, offline 'x', or 0 if nothing is known. */
char model_presence(const char *user_id);
/* Replaces the open channel's history with a REST response (newest first). */
void model_set_history(const char *channel_id, const cJSON *array);
/* Adds the page that came before the message "before" (newest first, as the
 * API sends it). Ignored if the list has changed since it was asked for. */
void model_add_older(const char *channel_id, const char *before, const cJSON *array);
/* Whether there may be earlier messages and room for them. If so, "before"
 * (ID_LEN) gets the oldest id held. */
bool model_older_target(char *before);

void model_set_read(const char *channel_id, const char *message_id, int mentions);
/* True if viewing the open channel should move its read marker. */
bool model_read_target(char *channel_id, char *message_id);
bool channel_unread(const Channel *c);
/* Compares two snowflake ids. */
int model_compare_ids(const char *a, const char *b);

Guild *model_find_guild(const char *id);

/* What we may do in a channel. Allows everything when it can't tell, since the
 * server has the final say. */
typedef struct {
    bool send, attach;
    bool timed_out;        /* the reason neither is allowed */
    bool manage;           /* may delete other people's messages */
} Access;
Access model_access(const Guild *g, const char *channel_id);
Access model_open_access(void);
/* Name of a category, or NULL. */
const char *model_category_name(const Guild *g, const char *id);

/* Copies src into dst, never cutting a UTF-8 character in half. */
void utf8_copy(char *dst, size_t size, const char *src);

#endif
