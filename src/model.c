#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "model.h"

Model g_model;
pthread_mutex_t g_lock = PTHREAD_MUTEX_INITIALIZER;

static const char *jstr(const cJSON *o, const char *key)
{
    const cJSON *v = cJSON_GetObjectItemCaseSensitive(o, key);
    return cJSON_IsString(v) ? v->valuestring : "";
}

static int jint(const cJSON *o, const char *key)
{
    const cJSON *v = cJSON_GetObjectItemCaseSensitive(o, key);
    return cJSON_IsNumber(v) ? v->valueint : 0;
}

static const cJSON *jget(const cJSON *o, const char *key)
{
    return cJSON_GetObjectItemCaseSensitive(o, key);
}

void utf8_copy(char *dst, size_t size, const char *src)
{
    size_t n = strlen(src);
    if (n >= size) {
        n = size - 1;
        while (n > 0 && ((unsigned char)src[n] & 0xC0) == 0x80)
            n--;
    }
    memcpy(dst, src, n);
    dst[n] = '\0';
}

static void *grow(void *ptr, int *cap, int need, size_t item)
{
    if (need <= *cap)
        return ptr;
    int n = *cap ? *cap * 2 : 16;
    while (n < need)
        n *= 2;
    void *p = realloc(ptr, (size_t)n * item);
    if (!p)
        return NULL;
    *cap = n;
    return p;
}

static void clear_messages(void)
{
    for (int i = 0; i < g_model.message_count; i++)
        free(g_model.messages[i].content);
    g_model.message_count = 0;
    g_model.msg_version++;
}

static void changed(void) { g_model.version++; }

static Guild *add_guild(const char *id)
{
    Guild *list = grow(g_model.guilds, &g_model.guild_cap, g_model.guild_count + 1, sizeof(Guild));
    if (!list)
        return NULL;
    g_model.guilds = list;
    Guild *g = &list[g_model.guild_count++];
    memset(g, 0, sizeof(*g));
    utf8_copy(g->id, sizeof(g->id), id);
    return g;
}

static void free_guilds(void)
{
    for (int i = 0; i < g_model.guild_count; i++)
        free(g_model.guilds[i].channels);
    g_model.guild_count = 0;
}

/* Drops everything except which channel is open. */
void model_reset(void)
{
    free_guilds();
    clear_messages();
    Guild *dm = add_guild("");
    if (dm)
        strcpy(dm->name, "Direct messages");
    changed();
}

Guild *model_find_guild(const char *id)
{
    for (int i = 0; i < g_model.guild_count; i++)
        if (strcmp(g_model.guilds[i].id, id) == 0)
            return &g_model.guilds[i];
    return NULL;
}

static Channel *find_channel(const char *id, Guild **owner)
{
    for (int i = 0; i < g_model.guild_count; i++) {
        Guild *g = &g_model.guilds[i];
        for (int j = 0; j < g->count; j++)
            if (strcmp(g->channels[j].id, id) == 0) {
                if (owner)
                    *owner = g;
                return &g->channels[j];
            }
    }
    return NULL;
}

const char *model_category_name(const Guild *g, const char *id)
{
    if (!*id)
        return NULL;
    for (int i = 0; i < g->count; i++)
        if (g->channels[i].type == CH_CATEGORY && strcmp(g->channels[i].id, id) == 0)
            return g->channels[i].name;
    return NULL;
}

static const char *user_name(const cJSON *user)
{
    const char *n = jstr(user, "global_name");
    if (!*n)
        n = jstr(user, "username");
    return *n ? n : "unknown";
}

static bool wanted_type(int type)
{
    return type == CH_TEXT || type == CH_DM || type == CH_GROUP_DM ||
           type == CH_CATEGORY || type == CH_ANNOUNCEMENT;
}

/* Looks up a user in READY's top-level "users" array. */
static const cJSON *find_user(const cJSON *users, const char *id)
{
    const cJSON *u;
    cJSON_ArrayForEach(u, users)
        if (strcmp(jstr(u, "id"), id) == 0)
            return u;
    return NULL;
}

static void channel_name(Channel *c, const cJSON *j, const cJSON *users)
{
    const char *name = jstr(j, "name");
    if (*name) {
        utf8_copy(c->name, sizeof(c->name), name);
        return;
    }
    char buf[NAME_LEN * 2] = "";
    const cJSON *r;
    cJSON_ArrayForEach(r, jget(j, "recipients")) {
        const cJSON *u = r;
        if (!*jstr(r, "username") && users) {
            const cJSON *found = find_user(users, jstr(r, "id"));
            if (found)
                u = found;
        }
        size_t len = strlen(buf);
        if (len + 1 >= sizeof(buf))
            break;
        snprintf(buf + len, sizeof(buf) - len, "%s%s", len ? ", " : "", user_name(u));
    }
    if (*buf)
        utf8_copy(c->name, sizeof(c->name), buf);
    else if (!*c->name)
        strcpy(c->name, c->type == CH_DM ? "Direct message" : "Unnamed");
}

static int compare_ids(const char *a, const char *b)
{
    size_t la = strlen(a), lb = strlen(b);
    if (la != lb)
        return la < lb ? -1 : 1;
    return strcmp(a, b);
}

typedef struct {
    Channel c;
    int group, group_pos, is_header;
} SortItem;

static int sort_guild_item(const void *pa, const void *pb)
{
    const SortItem *a = pa, *b = pb;
    if (a->group != b->group)           /* uncategorised first */
        return a->group - b->group;
    if (a->group_pos != b->group_pos)
        return a->group_pos - b->group_pos;
    const char *ga = a->is_header ? a->c.id : a->c.parent_id;
    const char *gb = b->is_header ? b->c.id : b->c.parent_id;
    if (a->group && compare_ids(ga, gb))
        return compare_ids(ga, gb);
    if (a->is_header != b->is_header)
        return b->is_header - a->is_header;
    if (a->c.position != b->c.position)
        return a->c.position - b->c.position;
    return compare_ids(a->c.id, b->c.id);
}

static int sort_dm(const void *pa, const void *pb)
{
    const Channel *a = pa, *b = pb;     /* most recently active first */
    return compare_ids(*b->last_message_id ? b->last_message_id : b->id,
                       *a->last_message_id ? a->last_message_id : a->id);
}

static void sort_channels(Guild *g)
{
    if (g->count < 2)
        return;
    if (!*g->id) {
        qsort(g->channels, (size_t)g->count, sizeof(Channel), sort_dm);
        return;
    }
    SortItem *items = calloc((size_t)g->count, sizeof(*items));
    if (!items)
        return;
    for (int i = 0; i < g->count; i++) {
        SortItem *it = &items[i];
        it->c = g->channels[i];
        it->is_header = it->c.type == CH_CATEGORY;
        if (it->is_header) {
            it->group = 1;
            it->group_pos = it->c.position;
        } else if (*it->c.parent_id) {
            for (int k = 0; k < g->count; k++)
                if (g->channels[k].type == CH_CATEGORY &&
                    strcmp(g->channels[k].id, it->c.parent_id) == 0) {
                    it->group = 1;
                    it->group_pos = g->channels[k].position;
                }
        }
    }
    qsort(items, (size_t)g->count, sizeof(*items), sort_guild_item);
    for (int i = 0; i < g->count; i++)
        g->channels[i] = items[i].c;
    free(items);
}

/* Adds or updates one channel. Does not sort. */
static void put_channel(Guild *g, const cJSON *j, const cJSON *users)
{
    const char *id = jstr(j, "id");
    int type = jint(j, "type");
    if (!*id || !wanted_type(type))
        return;

    Channel *c = NULL;
    for (int i = 0; i < g->count; i++)
        if (strcmp(g->channels[i].id, id) == 0)
            c = &g->channels[i];
    if (!c) {
        Channel *list = grow(g->channels, &g->cap, g->count + 1, sizeof(Channel));
        if (!list)
            return;
        g->channels = list;
        c = &list[g->count++];
        memset(c, 0, sizeof(*c));
        utf8_copy(c->id, sizeof(c->id), id);
    }
    c->type = type;
    c->position = jint(j, "position");
    utf8_copy(c->parent_id, sizeof(c->parent_id), jstr(j, "parent_id"));
    if (*jstr(j, "last_message_id"))
        utf8_copy(c->last_message_id, sizeof(c->last_message_id), jstr(j, "last_message_id"));
    channel_name(c, j, users);
}

static void remove_channel(const char *id)
{
    Guild *g;
    Channel *c = find_channel(id, &g);
    if (!c)
        return;
    int i = (int)(c - g->channels);
    memmove(c, c + 1, (size_t)(g->count - i - 1) * sizeof(*c));
    g->count--;
}

static void put_guild(const cJSON *j)
{
    const char *id = jstr(j, "id");
    if (!*id || cJSON_IsTrue(jget(j, "unavailable")))
        return;
    Guild *g = model_find_guild(id);
    if (!g)
        g = add_guild(id);
    if (!g)
        return;
    const char *name = jstr(jget(j, "properties"), "name");
    if (*name)
        utf8_copy(g->name, sizeof(g->name), name);
    else if (!*g->name)
        strcpy(g->name, "Unnamed community");

    /* GUILD_CREATE and GUILD_SYNC replace the channel list; keep unread marks. */
    Channel *old = g->channels;
    int old_count = g->count;
    g->channels = NULL;
    g->count = g->cap = 0;
    const cJSON *c;
    cJSON_ArrayForEach(c, jget(j, "channels"))
        put_channel(g, c, NULL);
    for (int i = 0; i < g->count; i++)
        for (int k = 0; k < old_count; k++)
            if (strcmp(g->channels[i].id, old[k].id) == 0)
                g->channels[i].unread = old[k].unread;
    free(old);
    sort_channels(g);
}

void model_ready(const cJSON *d)
{
    free_guilds();
    Guild *dm = add_guild("");
    if (!dm)
        return;
    strcpy(dm->name, "Direct messages");
    const cJSON *c, *users = jget(d, "users");
    cJSON_ArrayForEach(c, jget(d, "private_channels"))
        put_channel(dm, c, users);
    sort_channels(dm);
    cJSON_ArrayForEach(c, jget(d, "guilds"))
        put_guild(c);
    changed();
}

/* Turns <@id> into @name and <:emoji:id> into :emoji:, then adds media notes. */
static char *render_content(const cJSON *m)
{
    char *out = malloc(MSG_LEN);
    if (!out)
        return NULL;
    size_t n = 0;
    const char *s = jstr(m, "content");

    while (*s && n + 1 < MSG_LEN) {
        if (*s == '<') {
            const char *end = strchr(s, '>');
            if (end && end - s < 80) {
                if (s[1] == '@' && s[2] != '&') {
                    const char *id = s + 2 + (s[2] == '!');
                    const cJSON *u, *hit = NULL;
                    cJSON_ArrayForEach(u, jget(m, "mentions")) {
                        const char *uid = jstr(u, "id");
                        if (strlen(uid) == (size_t)(end - id) && strncmp(uid, id, strlen(uid)) == 0)
                            hit = u;
                    }
                    if (hit) {
                        n += (size_t)snprintf(out + n, MSG_LEN - n, "@%s", user_name(hit));
                        s = end + 1;
                        continue;
                    }
                }
                const char *name = s[1] == ':' ? s + 2 : (s[1] == 'a' && s[2] == ':') ? s + 3 : NULL;
                if (name && name < end) {
                    const char *colon = memchr(name, ':', (size_t)(end - name));
                    if (colon) {
                        n += (size_t)snprintf(out + n, MSG_LEN - n, ":%.*s:", (int)(colon - name), name);
                        s = end + 1;
                        continue;
                    }
                }
            }
        }
        out[n++] = *s++;
    }
    if (n >= MSG_LEN)
        n = MSG_LEN - 1;
    /* If we stopped early, don't leave half a UTF-8 character behind. */
    if (*s)
        while (n > 0 && ((unsigned char)out[n - 1] & 0x80)) {
            bool lead = ((unsigned char)out[n - 1] & 0xC0) == 0xC0;
            n--;
            if (lead)
                break;
        }
    out[n] = '\0';

    const cJSON *a;
    cJSON_ArrayForEach(a, jget(m, "attachments")) {
        size_t len = strlen(out);
        if (len + 100 < MSG_LEN) {
            char file[64];
            utf8_copy(file, sizeof(file), jstr(a, "filename"));
            snprintf(out + len, MSG_LEN - len, "%s[file: %s]", len ? " " : "", file);
        }
    }
    const char *extra = NULL;
    if (cJSON_GetArraySize(jget(m, "stickers")) > 0)
        extra = "[sticker]";
    else if (!*out)
        extra = cJSON_GetArraySize(jget(m, "embeds")) > 0 ? "[embed]" : "[unsupported message]";
    if (extra && strlen(out) + 32 < MSG_LEN) {
        if (*out)
            strcat(out, " ");
        strcat(out, extra);
    }
    return out;
}

static int find_message(const char *id)
{
    for (int i = 0; i < g_model.message_count; i++)
        if (strcmp(g_model.messages[i].id, id) == 0)
            return i;
    return -1;
}

static void put_message(const cJSON *m, bool append)
{
    const char *id = jstr(m, "id");
    if (!*id)
        return;
    int i = find_message(id);
    if (i < 0) {
        if (!append)
            return;
        if (g_model.message_count == MAX_MESSAGES) {
            free(g_model.messages[0].content);
            memmove(g_model.messages, g_model.messages + 1, (MAX_MESSAGES - 1) * sizeof(Message));
            g_model.message_count--;
        }
        i = g_model.message_count++;
        memset(&g_model.messages[i], 0, sizeof(Message));
        utf8_copy(g_model.messages[i].id, ID_LEN, id);
    }
    Message *msg = &g_model.messages[i];
    utf8_copy(msg->author, sizeof(msg->author), user_name(jget(m, "author")));
    free(msg->content);
    msg->content = render_content(m);
    g_model.msg_version++;
}

void model_open_channel(const char *channel_id)
{
    clear_messages();
    utf8_copy(g_model.open_channel, ID_LEN, channel_id);
    Channel *c = find_channel(channel_id, NULL);
    if (c)
        c->unread = false;
    changed();
}

void model_set_history(const char *channel_id, const cJSON *array)
{
    if (strcmp(channel_id, g_model.open_channel) != 0)
        return;     /* the user moved on while we were fetching */
    clear_messages();
    for (int i = cJSON_GetArraySize(array) - 1; i >= 0; i--)
        put_message(cJSON_GetArrayItem(array, i), true);
    changed();
}

void model_dispatch(const char *t, const cJSON *d)
{
    if (!strcmp(t, "MESSAGE_CREATE")) {
        const char *cid = jstr(d, "channel_id");
        Guild *g = NULL;
        Channel *c = find_channel(cid, &g);
        if (c) {
            utf8_copy(c->last_message_id, ID_LEN, jstr(d, "id"));
            if (strcmp(cid, g_model.open_channel) != 0)
                c->unread = true;
            if (!*g->id)
                sort_channels(g);
        }
        if (!strcmp(cid, g_model.open_channel))
            put_message(d, true);
    } else if (!strcmp(t, "MESSAGE_UPDATE")) {
        if (!strcmp(jstr(d, "channel_id"), g_model.open_channel))
            put_message(d, false);
    } else if (!strcmp(t, "MESSAGE_DELETE")) {
        int i = find_message(jstr(d, "id"));
        if (i >= 0) {
            free(g_model.messages[i].content);
            memmove(&g_model.messages[i], &g_model.messages[i + 1],
                    (size_t)(g_model.message_count - i - 1) * sizeof(Message));
            g_model.message_count--;
            g_model.msg_version++;
        }
    } else if (!strcmp(t, "GUILD_CREATE") || !strcmp(t, "GUILD_SYNC")) {
        put_guild(d);
    } else if (!strcmp(t, "GUILD_UPDATE")) {
        Guild *g = model_find_guild(*jstr(d, "guild_id") ? jstr(d, "guild_id") : jstr(d, "id"));
        if (g && *g->id && *jstr(d, "name"))
            utf8_copy(g->name, sizeof(g->name), jstr(d, "name"));
    } else if (!strcmp(t, "GUILD_DELETE")) {
        Guild *g = model_find_guild(jstr(d, "id"));
        if (g && *g->id) {
            int i = (int)(g - g_model.guilds);
            free(g->channels);
            memmove(g, g + 1, (size_t)(g_model.guild_count - i - 1) * sizeof(*g));
            g_model.guild_count--;
        }
    } else if (!strcmp(t, "CHANNEL_CREATE") || !strcmp(t, "CHANNEL_UPDATE")) {
        Guild *g = model_find_guild(jstr(d, "guild_id"));
        if (g) {
            put_channel(g, d, NULL);
            sort_channels(g);
        }
    } else if (!strcmp(t, "CHANNEL_UPDATE_BULK")) {
        Guild *g = model_find_guild(jstr(d, "guild_id"));
        if (g) {
            const cJSON *c;
            cJSON_ArrayForEach(c, jget(d, "channels"))
                put_channel(g, c, NULL);
            sort_channels(g);
        }
    } else if (!strcmp(t, "CHANNEL_DELETE")) {
        remove_channel(jstr(d, "id"));
    } else {
        return;
    }
    changed();
}
