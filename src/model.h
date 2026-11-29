/* App state shared between the network thread and the UI thread.
 * Every function here expects the caller to hold g_lock. */
#ifndef MODEL_H
#define MODEL_H

#include <pthread.h>
#include <stdbool.h>
#include "cJSON.h"

#define ID_LEN 24          /* snowflakes are decimal strings, at most 20 digits */
#define NAME_LEN 128
#define MAX_MESSAGES 100   /* only the open channel keeps messages */
#define MSG_LEN 2048       /* bytes of one message kept for display */

enum { CH_TEXT = 0, CH_DM = 1, CH_GROUP_DM = 3, CH_CATEGORY = 4, CH_ANNOUNCEMENT = 5 };

typedef struct {
    char id[ID_LEN];
    char parent_id[ID_LEN];
    char name[NAME_LEN];
    char last_message_id[ID_LEN];
    int type;
    int position;
    bool unread;           /* got a message since the app started */
} Channel;

typedef struct {
    char id[ID_LEN];       /* "" for the direct messages entry */
    char name[NAME_LEN];
    Channel *channels;     /* includes categories; UI skips them for selection */
    int count, cap;
} Guild;

typedef struct {
    char id[ID_LEN];
    char author[NAME_LEN];
    char *content;
} Message;

typedef struct {
    Guild *guilds;         /* guilds[0] is always "Direct messages" */
    int guild_count, guild_cap;

    char open_channel[ID_LEN];
    Message messages[MAX_MESSAGES];  /* oldest first */
    int message_count;

    unsigned version;      /* bumped on any change the UI should redraw */
    unsigned msg_version;  /* bumped when messages change */
} Model;

extern Model g_model;
extern pthread_mutex_t g_lock;

void model_reset(void);
void model_ready(const cJSON *d);
void model_dispatch(const char *event, const cJSON *d);
void model_open_channel(const char *channel_id);
/* Replaces the open channel's history with a REST response (newest first). */
void model_set_history(const char *channel_id, const cJSON *array);

Guild *model_find_guild(const char *id);
/* Name of a category, or NULL. */
const char *model_category_name(const Guild *g, const char *id);

/* Copies src into dst, never cutting a UTF-8 character in half. */
void utf8_copy(char *dst, size_t size, const char *src);

#endif
