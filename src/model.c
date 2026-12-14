#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include "model.h"
#include "when.h"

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

static void free_message(Message *m)
{
    free(m->content);
    free(m->image_url);
    free(m->image_src);
    free(m->raw);
}

static void clear_messages(void)
{
    for (int i = 0; i < g_model.message_count; i++)
        free_message(&g_model.messages[i]);
    g_model.message_count = 0;
    g_model.msg_version++;
}

static void changed(void) { g_model.version++; }

/* Account-wide state from READY. Read markers are kept sorted by channel id
 * so channels that appear later can pick theirs up. */
typedef struct { char id[ID_LEN], last[ID_LEN]; int mentions; } ReadMark;
static ReadMark *marks;
static int mark_count, mark_cap;
static cJSON *settings;         /* array of user guild settings */
static char me[ID_LEN];

int model_compare_ids(const char *a, const char *b)
{
    size_t la = strlen(a), lb = strlen(b);
    if (la != lb)
        return la < lb ? -1 : 1;
    return strcmp(a, b);
}

bool channel_unread(const Channel *c)
{
    return *c->last_read_id && *c->last_message_id &&
           model_compare_ids(c->last_message_id, c->last_read_id) > 0;
}

/* Index of the mark for id, or where it would go. */
static int mark_index(const char *id, bool *found)
{
    int lo = 0, hi = mark_count;
    *found = false;
    while (lo < hi) {
        int mid = (lo + hi) / 2;
        int c = model_compare_ids(marks[mid].id, id);
        if (!c) {
            *found = true;
            return mid;
        }
        if (c < 0)
            lo = mid + 1;
        else
            hi = mid;
    }
    return lo;
}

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
    for (int i = 0; i < g_model.guild_count; i++) {
        free(g_model.guilds[i].channels);
        cJSON_Delete(g_model.guilds[i].my_roles);
        cJSON_Delete(g_model.guilds[i].roles);
        cJSON_Delete(g_model.guilds[i].overwrites);
    }
    g_model.guild_count = 0;
}

/* ---------- names, typing and presence of people ---------- */

#define NAME_CACHE 128
#define PRESENCE_CACHE 512
#define TYPING_MAX 6
#define TYPING_SECONDS 9

static struct { char id[ID_LEN]; char name[NAME_LEN]; } names[NAME_CACHE];
static int name_next;
static struct { char id[ID_LEN]; char status; } presences[PRESENCE_CACHE];
static int presence_next;
static struct { char id[ID_LEN]; long long until; } typing[TYPING_MAX];

static void note_user(const char *id, const char *name)
{
    if (!*id || !*name)
        return;
    int at = -1;
    for (int i = 0; i < NAME_CACHE && at < 0; i++)
        if (!strcmp(names[i].id, id))
            at = i;
    if (at < 0) {
        at = name_next;
        name_next = (name_next + 1) % NAME_CACHE;
        utf8_copy(names[at].id, ID_LEN, id);
    }
    utf8_copy(names[at].name, NAME_LEN, name);
}

static void typing_stop(const char *user_id)
{
    for (int i = 0; i < TYPING_MAX; i++)
        if (!strcmp(typing[i].id, user_id))
            typing[i].id[0] = '\0';
}

static void typing_start(const char *user_id)
{
    if (!*user_id || (*me && !strcmp(user_id, me)))
        return;
    long long until = (long long)time(NULL) + TYPING_SECONDS;
    int slot = -1;
    for (int i = 0; i < TYPING_MAX; i++) {
        if (!strcmp(typing[i].id, user_id)) {
            slot = i;
            break;
        }
        if (slot < 0 && !*typing[i].id)
            slot = i;
    }
    if (slot < 0) {                 /* full: replace the one that started first */
        slot = 0;
        for (int i = 1; i < TYPING_MAX; i++)
            if (typing[i].until < typing[slot].until)
                slot = i;
    }
    utf8_copy(typing[slot].id, ID_LEN, user_id);
    typing[slot].until = until;
}

void model_typing_text(long long now, char *out, size_t size)
{
    const char *who[TYPING_MAX];
    int n = 0;
    for (int i = 0; i < TYPING_MAX; i++) {
        if (*typing[i].id && typing[i].until <= now)
            typing[i].id[0] = '\0';
        if (!*typing[i].id)
            continue;
        const char *name = "Someone";
        for (int k = 0; k < NAME_CACHE; k++)
            if (!strcmp(names[k].id, typing[i].id))
                name = names[k].name;
        who[n++] = name;
    }
    if (n == 0)
        snprintf(out, size, "%s", "");
    else if (n == 1)
        snprintf(out, size, "%s is typing...", who[0]);
    else if (n == 2)
        snprintf(out, size, "%s and %s are typing...", who[0], who[1]);
    else
        snprintf(out, size, "Several people are typing...");
}

static void put_presence(const char *user_id, const char *status)
{
    if (!*user_id)
        return;
    char s = !strcmp(status, "online") ? 'o' : !strcmp(status, "idle") ? 'i' :
             !strcmp(status, "dnd") ? 'd' : 'x';
    int at = -1;
    for (int i = 0; i < PRESENCE_CACHE && at < 0; i++)
        if (!strcmp(presences[i].id, user_id))
            at = i;
    if (at < 0) {
        at = presence_next;
        presence_next = (presence_next + 1) % PRESENCE_CACHE;
        utf8_copy(presences[at].id, ID_LEN, user_id);
    }
    presences[at].status = s;
}

static char self_status = 'o';
static char self_text[130];

char model_self_status(char *text, size_t size)
{
    if (text && size)
        utf8_copy(text, size, self_text);
    return self_status;
}

void model_set_self(char status, const char *text)
{
    self_status = status;
    utf8_copy(self_text, sizeof(self_text), text ? text : "");
}

char model_presence(const char *user_id)
{
    if (*user_id)
        for (int i = 0; i < PRESENCE_CACHE; i++)
            if (!strcmp(presences[i].id, user_id))
                return presences[i].status;
    return 0;
}

/* Drops everything except which channel is open. */
void model_reset(void)
{
    memset(typing, 0, sizeof(typing));
    memset(presences, 0, sizeof(presences));
    memset(names, 0, sizeof(names));
    free_guilds();
    clear_messages();
    mark_count = 0;
    cJSON_Delete(settings);
    settings = NULL;
    me[0] = '\0';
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

static void asset(char *out, const char *id, const char *hash)
{
    out[0] = '\0';
    if (*id && *hash && strlen(id) + strlen(hash) + 2 <= ASSET_LEN)
        snprintf(out, ASSET_LEN, "%s/%s", id, hash);
}

static void channel_name(Channel *c, const cJSON *j, const cJSON *users)
{
    const cJSON *first = cJSON_GetArrayItem(jget(j, "recipients"), 0);
    if (c->type == CH_DM && first) {
        const cJSON *u = first;
        if (!*jstr(u, "username") && users && find_user(users, jstr(u, "id")))
            u = find_user(users, jstr(u, "id"));
        asset(c->icon, jstr(u, "id"), jstr(u, "avatar"));
        utf8_copy(c->recipient, sizeof(c->recipient), jstr(u, "id"));
        note_user(jstr(u, "id"), user_name(u));
    }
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
    if (a->group && model_compare_ids(ga, gb))
        return model_compare_ids(ga, gb);
    if (a->is_header != b->is_header)
        return b->is_header - a->is_header;
    if (a->c.position != b->c.position)
        return a->c.position - b->c.position;
    return model_compare_ids(a->c.id, b->c.id);
}

static int sort_dm(const void *pa, const void *pb)
{
    const Channel *a = pa, *b = pb;     /* most recently active first */
    return model_compare_ids(*b->last_message_id ? b->last_message_id : b->id,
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

void model_set_read(const char *channel_id, const char *message_id, int mentions)
{
    bool found;
    int i = mark_index(channel_id, &found);
    if (!found) {
        ReadMark *list = grow(marks, &mark_cap, mark_count + 1, sizeof(ReadMark));
        if (!list)
            return;
        marks = list;
        memmove(&marks[i + 1], &marks[i], (size_t)(mark_count - i) * sizeof(*marks));
        mark_count++;
        utf8_copy(marks[i].id, ID_LEN, channel_id);
    }
    /* A marker with no message means nothing has been read yet. */
    utf8_copy(marks[i].last, ID_LEN, *message_id ? message_id : "0");
    marks[i].mentions = mentions;
    Channel *c = find_channel(channel_id, NULL);
    if (c) {
        strcpy(c->last_read_id, marks[i].last);
        c->mentions = mentions;
    }
    changed();
}

static const cJSON *guild_settings(const char *guild_id)
{
    const cJSON *s;
    cJSON_ArrayForEach(s, settings)
        if (strcmp(jstr(s, "guild_id"), guild_id) == 0)   /* null reads as "" */
            return s;
    return NULL;
}

/* A mute can have an end time ("2026-11-30T12:00:00Z", UTC). */
static bool is_muted(const cJSON *s)
{
    if (!cJSON_IsTrue(jget(s, "muted")))
        return false;
    const char *end = jstr(jget(s, "mute_config"), "end_time");
    char now[32];
    time_t t = time(NULL);
    strftime(now, sizeof(now), "%Y-%m-%dT%H:%M:%S", gmtime(&t));
    return !*end || strncmp(end, now, 19) > 0;
}

static void apply_settings(Guild *g)
{
    const cJSON *s = guild_settings(g->id);
    const cJSON *over = jget(s, "channel_overrides");
    g->muted = is_muted(s);
    g->suppress_everyone = cJSON_IsTrue(jget(s, "suppress_everyone"));
    g->suppress_roles = cJSON_IsTrue(jget(s, "suppress_roles"));
    for (int i = 0; i < g->count; i++) {
        Channel *c = &g->channels[i];
        c->muted = is_muted(jget(over, c->id)) ||
                   (*c->parent_id && is_muted(jget(over, c->parent_id)));
    }
}

static void put_settings(const cJSON *s)
{
    if (!settings && !(settings = cJSON_CreateArray()))
        return;
    const char *gid = jstr(s, "guild_id");
    for (int i = cJSON_GetArraySize(settings) - 1; i >= 0; i--)
        if (strcmp(jstr(cJSON_GetArrayItem(settings, i), "guild_id"), gid) == 0)
            cJSON_DeleteItemFromArray(settings, i);
    cJSON_AddItemToArray(settings, cJSON_Duplicate(s, 1));
    Guild *g = model_find_guild(gid);
    if (g)
        apply_settings(g);
}

/* Remembers which roles we hold, to recognise role mentions. */
static void take_member(Guild *g, const cJSON *member)
{
    if (!*me || strcmp(jstr(jget(member, "user"), "id"), me) != 0)
        return;
    cJSON_Delete(g->my_roles);
    g->my_roles = cJSON_Duplicate(jget(member, "roles"), 1);
    g->timeout_until = when_parse(jstr(member, "communication_disabled_until"));
}

/* ---------- permissions ---------- */

#define P_ADMINISTRATOR  (1ULL << 3)
#define P_SEND_MESSAGES  (1ULL << 11)
#define P_MANAGE_MESSAGES (1ULL << 13)
#define P_ATTACH_FILES   (1ULL << 15)

static unsigned long long mask(const cJSON *o, const char *key)
{
    return strtoull(jstr(o, key), NULL, 10);
}

static bool have_role(const Guild *g, const char *id)
{
    const cJSON *r;
    cJSON_ArrayForEach(r, g->my_roles)
        if (cJSON_IsString(r) && !strcmp(r->valuestring, id))
            return true;
    return false;
}

/* The order Fluxer applies: the roles, then the channel's overwrites for
 * everyone, for our roles together, and for us. */
static unsigned long long permissions(const Guild *g, const char *channel_id)
{
    unsigned long long p = 0, allow = 0, deny = 0;
    const cJSON *r;
    cJSON_ArrayForEach(r, g->roles)
        if (!strcmp(jstr(r, "id"), g->id) || have_role(g, jstr(r, "id")))
            p |= mask(r, "permissions");
    if (p & P_ADMINISTRATOR)
        return ~0ULL;

    const cJSON *list = jget(g->overwrites, channel_id), *o;
    cJSON_ArrayForEach(o, list)
        if (jint(o, "type") == 0 && !strcmp(jstr(o, "id"), g->id))
            p = (p & ~mask(o, "deny")) | mask(o, "allow");
    cJSON_ArrayForEach(o, list)
        if (jint(o, "type") == 0 && strcmp(jstr(o, "id"), g->id) && have_role(g, jstr(o, "id"))) {
            allow |= mask(o, "allow");
            deny |= mask(o, "deny");
        }
    p = (p & ~deny) | allow;
    cJSON_ArrayForEach(o, list)
        if (jint(o, "type") == 1 && !strcmp(jstr(o, "id"), me))
            p = (p & ~mask(o, "deny")) | mask(o, "allow");
    return p;
}

Access model_access(const Guild *g, const char *channel_id)
{
    Access a = {true, true, false, false};
    if (g && *g->id && g->owner) {
        a.manage = true;
        return a;
    }
    if (!g || !*g->id || !g->roles || !g->my_roles)
        return a;
    unsigned long long p = permissions(g, channel_id);
    if (p & P_ADMINISTRATOR) {
        a.manage = true;
        return a;
    }
    a.manage = (p & P_MANAGE_MESSAGES) != 0;
    if (g->timeout_until > (long long)time(NULL))
        return (Access){false, false, true, a.manage};
    a.send = (p & P_SEND_MESSAGES) != 0;
    a.attach = a.send && (p & P_ATTACH_FILES) != 0;
    return a;
}

Access model_open_access(void)
{
    Guild *g = NULL;
    find_channel(g_model.open_channel, &g);
    return model_access(g, g_model.open_channel);
}

static void put_overwrites(Guild *g, const cJSON *channel)
{
    const char *id = jstr(channel, "id");
    const cJSON *list = jget(channel, "permission_overwrites");
    if (!*g->id || !*id || !cJSON_IsArray(list))
        return;
    if (!g->overwrites)
        g->overwrites = cJSON_CreateObject();
    cJSON_DeleteItemFromObjectCaseSensitive(g->overwrites, id);
    cJSON_AddItemToObject(g->overwrites, id, cJSON_Duplicate(list, 1));
}

static void drop_role(Guild *g, const char *id)
{
    for (int i = cJSON_GetArraySize(g->roles) - 1; i >= 0; i--)
        if (!strcmp(jstr(cJSON_GetArrayItem(g->roles, i), "id"), id))
            cJSON_DeleteItemFromArray(g->roles, i);
}

static void put_role(Guild *g, const cJSON *role)
{
    if (!g->roles || !*jstr(role, "id"))
        return;
    drop_role(g, jstr(role, "id"));
    cJSON_AddItemToArray(g->roles, cJSON_Duplicate(role, 1));
}

static void take_owner(Guild *g, const cJSON *properties)
{
    const char *owner = jstr(properties, "owner_id");
    if (*owner)
        g->owner = *me && !strcmp(owner, me);
}

static bool mentions_me(const cJSON *m, const Guild *g)
{
    const cJSON *u, *r, *mine;
    if (!*me || strcmp(jstr(jget(m, "author"), "id"), me) == 0)
        return false;
    cJSON_ArrayForEach(u, jget(m, "mentions"))
        if (strcmp(jstr(u, "id"), me) == 0)
            return true;
    if (!g || !*g->id)
        return false;
    if (!g->suppress_everyone && (cJSON_IsTrue(jget(m, "mention_everyone")) ||
                                  cJSON_IsTrue(jget(m, "mention_here"))))
        return true;
    if (!g->suppress_roles)
        cJSON_ArrayForEach(r, jget(m, "mention_roles"))
            cJSON_ArrayForEach(mine, g->my_roles)
                if (cJSON_IsString(r) && cJSON_IsString(mine) &&
                    !strcmp(r->valuestring, mine->valuestring))
                    return true;
    return false;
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
        bool found;
        int m = mark_index(id, &found);
        if (found) {
            strcpy(c->last_read_id, marks[m].last);
            c->mentions = marks[m].mentions;
        }
    }
    c->type = type;
    c->position = jint(j, "position");
    const cJSON *override = jget(j, "nsfw_override");
    c->nsfw_override = cJSON_IsBool(override) ? cJSON_IsTrue(override) : -1;
    c->nsfw = cJSON_IsTrue(jget(j, "nsfw"));
    c->warned = jint(j, "content_warning_level") == 1;
    utf8_copy(c->parent_id, sizeof(c->parent_id), jstr(j, "parent_id"));
    if (*jstr(j, "last_message_id"))
        utf8_copy(c->last_message_id, sizeof(c->last_message_id), jstr(j, "last_message_id"));
    channel_name(c, j, users);
    put_overwrites(g, j);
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
    const cJSON *props = jget(j, "properties");
    asset(g->icon, id, jstr(props, "icon"));
    g->nsfw = cJSON_IsTrue(jget(props, "nsfw"));
    g->warned = jint(props, "content_warning_level") == 1;

    /* GUILD_CREATE and GUILD_SYNC replace the channel list; keep newer ids. */
    Channel *old = g->channels;
    int old_count = g->count;
    g->channels = NULL;
    g->count = g->cap = 0;
    const cJSON *c, *m;
    take_owner(g, props);
    if (cJSON_IsArray(jget(j, "roles"))) {
        cJSON_Delete(g->roles);
        g->roles = cJSON_Duplicate(jget(j, "roles"), 1);
    }
    cJSON_Delete(g->overwrites);
    g->overwrites = NULL;
    cJSON_ArrayForEach(c, jget(j, "channels"))
        put_channel(g, c, NULL);
    for (int i = 0; i < g->count; i++)
        for (int k = 0; k < old_count; k++)
            if (strcmp(g->channels[i].id, old[k].id) == 0 &&
                model_compare_ids(old[k].last_message_id, g->channels[i].last_message_id) > 0)
                strcpy(g->channels[i].last_message_id, old[k].last_message_id);
    free(old);
    cJSON_ArrayForEach(m, jget(j, "members"))
        take_member(g, m);
    apply_settings(g);
    sort_channels(g);
}

void model_ready(const cJSON *d)
{
    free_guilds();
    mark_count = 0;
    cJSON_Delete(settings);
    settings = cJSON_Duplicate(jget(d, "user_guild_settings"), 1);
    utf8_copy(me, sizeof(me), jstr(jget(d, "user"), "id"));
    const cJSON *r;
    {
        const cJSON *us = jget(d, "user_settings");
        const char *st = jstr(us, "status");
        char c = !strcmp(st, "idle") ? 'i' : !strcmp(st, "dnd") ? 'd' :
                 (!strcmp(st, "invisible") || !strcmp(st, "offline")) ? 'x' : 'o';
        const cJSON *cs = jget(us, "custom_status");
        model_set_self(c, cs && cJSON_IsObject(cs) ? jstr(cs, "text") : "");
    }
    cJSON_ArrayForEach(r, jget(d, "presences"))
        put_presence(jstr(jget(r, "user"), "id"), jstr(r, "status"));
    cJSON_ArrayForEach(r, jget(d, "read_states")) {
        const cJSON *n = jget(r, "mention_count");
        if (*jstr(r, "id"))
            model_set_read(jstr(r, "id"), jstr(r, "last_message_id"),
                           cJSON_IsNumber(n) ? n->valueint : 0);
    }
    Guild *dm = add_guild("");
    if (!dm)
        return;
    strcpy(dm->name, "Direct messages");
    const cJSON *c, *users = jget(d, "users");
    cJSON_ArrayForEach(c, jget(d, "private_channels"))
        put_channel(dm, c, users);
    apply_settings(dm);
    sort_channels(dm);
    cJSON_ArrayForEach(c, jget(d, "guilds"))
        put_guild(c);
    changed();
}

/* Spoilers and explicit media are never drawn. */
static bool flagged(const cJSON *attachment)
{
    return (jint(attachment, "flags") & (8 | 16)) != 0 ||
           cJSON_IsTrue(jget(attachment, "nsfw"));
}

static const char *attachment_url(const cJSON *a)
{
    const char *u = jstr(a, "proxy_url");
    return *u ? u : jstr(a, "url");
}

static const cJSON *first_image(const cJSON *m)
{
    const cJSON *a;
    cJSON_ArrayForEach(a, jget(m, "attachments"))
        if (!strncmp(jstr(a, "content_type"), "image/", 6) && !flagged(a) &&
            *attachment_url(a) && jint(a, "width") > 0 && jint(a, "height") > 0)
            return a;
    return NULL;
}

/* Asks the media proxy for a small PNG copy. */
static void set_image(Message *msg, const cJSON *a)
{
    free(msg->image_url);
    free(msg->image_src);
    msg->image_url = msg->image_src = NULL;
    msg->image_name[0] = '\0';
    if (!a)
        return;
    long long w = jint(a, "width"), h = jint(a, "height");
    if (w > THUMB_W) {
        h = h * THUMB_W / w;
        w = THUMB_W;
    }
    if (h > THUMB_H) {
        w = w * THUMB_H / h;
        h = THUMB_H;
    }
    msg->image_w = w < 1 ? 1 : (int)w;
    msg->image_h = h < 1 ? 1 : (int)h;
    const char *url = attachment_url(a);
    size_t size = strlen(url) + 64;
    msg->image_src = strdup(url);
    utf8_copy(msg->image_name, sizeof(msg->image_name), jstr(a, "filename"));
    msg->image_url = malloc(size);
    if (msg->image_url)
        snprintf(msg->image_url, size, "%s%cwidth=%d&height=%d&format=png", url,
                 strchr(url, '?') ? '&' : '?', msg->image_w, msg->image_h);
}

/* Turns <@id> into @name and <:emoji:id> into :emoji:, then adds media notes. */
static char *render_content(const cJSON *m, const cJSON *shown)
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
        if (a == shown || len + 100 >= MSG_LEN)
            continue;
        char file[64];
        utf8_copy(file, sizeof(file), jstr(a, "filename"));
        const char *kind = flagged(a) ? "hidden" : "file";
        snprintf(out + len, MSG_LEN - len, "%s[%s: %s]", len ? " " : "", kind, file);
    }
    const char *extra = NULL;
    if (cJSON_GetArraySize(jget(m, "stickers")) > 0)
        extra = "[sticker]";
    else if (!*out && !shown)
        extra = cJSON_GetArraySize(jget(m, "embeds")) > 0 ? "[embed]" : "[unsupported message]";
    if (extra && strlen(out) + 32 < MSG_LEN) {
        if (*out)
            strcat(out, " ");
        strcat(out, extra);
    }
    return out;
}

static bool code_char(char c)
{
    return (c >= '0' && c <= '9') || (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
           c == '-' || c == '_';
}

bool model_find_invite(const char *text, bool bare, char *out, size_t size)
{
    const char *at = strstr(text, "/invite/");
    if (at)
        at += 8;
    else if ((at = strstr(text, "fluxer.gg/")))
        at += 10;
    size_t n = 0;
    if (at) {
        while (code_char(at[n]) && n + 1 < size) {
            out[n] = at[n];
            n++;
        }
    } else if (bare) {
        while (*text == ' ' || *text == '\n' || *text == '\t')
            text++;
        while (code_char(text[n]) && n + 1 < size) {
            out[n] = text[n];
            n++;
        }
        const char *rest = text + n;
        while (*rest == ' ' || *rest == '\n' || *rest == '\t')
            rest++;
        if (*rest)
            n = 0;                      /* more than a code */
    }
    out[n] = '\0';
    return n > 0;
}

/* Message types that are notices from the server, not something a person wrote. */
static bool system_type(int type)
{
    switch (type) {
    case 1: case 2: case 3: case 4: case 5: case 6: case 7: case 12: case 18:
    case 21: case 27: case 28: case 29: case 30: case 31:
        return true;
    }
    return false;
}

/* The line shown for a notice. */
static char *system_text(const cJSON *m, int type)
{
    char *out = malloc(MSG_LEN);
    if (!out)
        return NULL;
    char who[NAME_LEN], target[NAME_LEN], extra[200];
    utf8_copy(who, sizeof(who), user_name(jget(m, "author")));
    const cJSON *first = cJSON_GetArrayItem(jget(m, "mentions"), 0);
    utf8_copy(target, sizeof(target), first ? user_name(first) : "someone");
    utf8_copy(extra, sizeof(extra), jstr(m, "content"));
    switch (type) {
    case 1: snprintf(out, MSG_LEN, "%s added %s to the group.", who, target); break;
    case 2: snprintf(out, MSG_LEN, "%s removed %s from the group.", who, target); break;
    case 3: snprintf(out, MSG_LEN, "%s started a call.", who); break;
    case 4: snprintf(out, MSG_LEN, "%s changed the group name to %s.", who, extra); break;
    case 5: snprintf(out, MSG_LEN, "%s changed the group icon.", who); break;
    case 6: snprintf(out, MSG_LEN, "%s pinned a message to this channel.", who); break;
    case 7: snprintf(out, MSG_LEN, "Welcome in, %s!", who); break;
    case 12: snprintf(out, MSG_LEN, "This channel now follows an announcement channel."); break;
    case 18: snprintf(out, MSG_LEN, "%s started a thread.", who); break;
    case 21: snprintf(out, MSG_LEN, "The start of a thread."); break;
    case 27: snprintf(out, MSG_LEN, "%s started a stage: %s", who, extra); break;
    case 28: snprintf(out, MSG_LEN, "%s ended the stage.", who); break;
    case 29: snprintf(out, MSG_LEN, "%s became a speaker.", who); break;
    case 30: snprintf(out, MSG_LEN, "%s raised a hand.", who); break;
    case 31: snprintf(out, MSG_LEN, "%s changed the stage topic to %s", who, extra); break;
    default: snprintf(out, MSG_LEN, "[notice]"); break;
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

/* One line of the message being replied to, newlines flattened. */
static void reply_preview(Message *msg, const cJSON *ref)
{
    msg->reply_text[0] = '\0';
    utf8_copy(msg->reply_author, sizeof(msg->reply_author), user_name(jget(ref, "author")));
    char *s = render_content(ref, NULL);
    if (s && !*s && cJSON_GetArraySize(jget(ref, "attachments")))
        snprintf(msg->reply_text, sizeof(msg->reply_text), "[file]");
    else if (s) {
        for (char *c = s; *c; c++)
            if (*c == '\n' || *c == '\r')
                *c = ' ';
        utf8_copy(msg->reply_text, 60, s);      /* 60 bytes at most keeps it on one line */
        if (strlen(s) > strlen(msg->reply_text))
            strcat(msg->reply_text, "...");
    }
    free(s);
}

static void fill_message(Message *msg, const cJSON *m)
{
    Guild *g = NULL;
    find_channel(g_model.open_channel, &g);
    const cJSON *author = jget(m, "author");
    utf8_copy(msg->author, sizeof(msg->author), user_name(author));
    utf8_copy(msg->author_id, sizeof(msg->author_id), jstr(author, "id"));
    int type = jint(m, "type");
    if (jget(m, "type"))
        msg->system = system_type(type) ? type : 0;
    msg->mine = !msg->system && *me && !strcmp(msg->author_id, me);
    note_user(msg->author_id, msg->author);
    asset(msg->avatar, jstr(author, "id"), jstr(author, "avatar"));
    const cJSON *shown = g_model.hide_images ? NULL : first_image(m);
    set_image(msg, shown);
    free(msg->content);
    msg->content = msg->system ? system_text(m, msg->system) : render_content(m, shown);
    const cJSON *raw = jget(m, "content");
    if (msg->mine && cJSON_IsString(raw)) {
        free(msg->raw);
        msg->raw = strdup(raw->valuestring);
    }
    if (cJSON_IsString(raw))
        model_find_invite(raw->valuestring, false, msg->invite, sizeof(msg->invite));
    const cJSON *edited = jget(m, "edited_timestamp");
    if (edited)
        msg->edited = cJSON_IsString(edited) && *edited->valuestring;
    msg->mentions_me = !msg->system && mentions_me(m, g);
    long long sent = when_parse(jstr(m, "timestamp"));
    if (sent)
        msg->sent = sent;
    /* An update may leave these out; then keep what we had. */
    const cJSON *ref = jget(m, "referenced_message");
    if (cJSON_IsObject(ref)) {
        msg->is_reply = true;
        reply_preview(msg, ref);
    } else if (jget(m, "message_reference") && jint(jget(m, "message_reference"), "type") == 0) {
        msg->is_reply = true;               /* the original was deleted or is unknown */
        msg->reply_author[0] = msg->reply_text[0] = '\0';
    }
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
            free_message(&g_model.messages[0]);
            memmove(g_model.messages, g_model.messages + 1, (MAX_MESSAGES - 1) * sizeof(Message));
            g_model.message_count--;
            g_model.history_complete = false;
        }
        i = g_model.message_count++;
        memset(&g_model.messages[i], 0, sizeof(Message));
        utf8_copy(g_model.messages[i].id, ID_LEN, id);
    }
    fill_message(&g_model.messages[i], m);
    g_model.msg_version++;
}

bool model_read_target(char *channel_id, char *message_id)
{
    if (!g_model.history_loaded || g_model.hold_read || !g_model.message_count)
        return false;
    Channel *c = find_channel(g_model.open_channel, NULL);
    if (!c)
        return false;
    const char *newest = g_model.messages[g_model.message_count - 1].id;
    if (model_compare_ids(c->last_message_id, newest) > 0)
        newest = c->last_message_id;    /* the latest one was deleted */
    if (*c->last_read_id && !c->mentions &&
        model_compare_ids(newest, c->last_read_id) <= 0)
        return false;
    strcpy(channel_id, c->id);
    strcpy(message_id, newest);
    return true;
}

/* The most specific setting wins; any warning above the channel also hides. */
static bool channel_sensitive(const char *id)
{
    Guild *g = NULL;
    Channel *c = find_channel(id, &g);
    if (!c)
        return true;
    const Channel *parent = NULL;
    for (int i = 0; i < g->count; i++)
        if (g->channels[i].type == CH_CATEGORY && !strcmp(g->channels[i].id, c->parent_id))
            parent = &g->channels[i];
    bool warned = c->warned || g->warned || (parent && parent->warned);
    if (c->nsfw_override >= 0)
        return warned || c->nsfw_override;
    return warned || c->nsfw || g->nsfw ||
           (parent && (parent->nsfw || parent->nsfw_override == 1));
}

void model_open_channel(const char *channel_id)
{
    clear_messages();
    memset(typing, 0, sizeof(typing));
    utf8_copy(g_model.open_channel, ID_LEN, channel_id);
    g_model.history_loaded = g_model.history_complete = g_model.hold_read = false;
    g_model.hide_images = *channel_id && channel_sensitive(channel_id);
    Channel *c = find_channel(channel_id, NULL);
    g_model.new_after[0] = '\0';
    if (c && channel_unread(c))
        strcpy(g_model.new_after, c->last_read_id);
    changed();
}

void model_set_history(const char *channel_id, const cJSON *array)
{
    if (strcmp(channel_id, g_model.open_channel) != 0)
        return;     /* the user moved on while we were fetching */
    g_model.hide_images = channel_sensitive(channel_id);
    clear_messages();
    for (int i = cJSON_GetArraySize(array) - 1; i >= 0; i--)
        put_message(cJSON_GetArrayItem(array, i), true);
    g_model.history_loaded = true;
    g_model.history_complete = cJSON_GetArraySize(array) < HISTORY_PAGE;
    changed();
}

bool model_older_target(char *before)
{
    if (!g_model.history_loaded || g_model.history_complete || !g_model.message_count ||
        g_model.message_count >= MAX_MESSAGES)
        return false;
    utf8_copy(before, ID_LEN, g_model.messages[0].id);
    return true;
}

void model_add_older(const char *channel_id, const char *before, const cJSON *array)
{
    if (strcmp(channel_id, g_model.open_channel) != 0 || !g_model.history_loaded ||
        !g_model.message_count || strcmp(g_model.messages[0].id, before) != 0)
        return;
    const cJSON *older[HISTORY_PAGE], *m;
    int found = 0;
    cJSON_ArrayForEach(m, array)        /* newest first */
        if (found < HISTORY_PAGE && *jstr(m, "id") &&
            model_compare_ids(jstr(m, "id"), before) < 0)
            older[found++] = m;
    int room = MAX_MESSAGES - g_model.message_count;
    int take = found < room ? found : room;
    memmove(&g_model.messages[take], g_model.messages,
            (size_t)g_model.message_count * sizeof(Message));
    memset(g_model.messages, 0, (size_t)take * sizeof(Message));
    for (int i = 0; i < take; i++) {
        Message *msg = &g_model.messages[take - 1 - i];
        utf8_copy(msg->id, ID_LEN, jstr(older[i], "id"));
        fill_message(msg, older[i]);
    }
    g_model.message_count += take;
    /* "found == 0" also stops a server that ignores "before" being asked forever. */
    if (take == found && (cJSON_GetArraySize(array) < HISTORY_PAGE || !found))
        g_model.history_complete = true;
    g_model.msg_version++;
    changed();
}

void model_dispatch(const char *t, const cJSON *d)
{
    if (!strcmp(t, "MESSAGE_CREATE")) {
        const char *cid = jstr(d, "channel_id"), *id = jstr(d, "id");
        Guild *g = NULL;
        Channel *c = find_channel(cid, &g);
        /* The same message can arrive twice (our own send, then the echo). */
        if (c && model_compare_ids(id, c->last_message_id) > 0) {
            bool mine = *me && strcmp(jstr(jget(d, "author"), "id"), me) == 0;
            /* Without a marker, count from just before this message. */
            if (!mine && !*c->last_read_id)
                model_set_read(cid, c->last_message_id, 0);
            bool ping = !mine && !c->muted && (!*g->id || mentions_me(d, g));
            utf8_copy(c->last_message_id, ID_LEN, id);
            if (mine)
                model_set_read(cid, id, 0);
            else if (ping)
                model_set_read(cid, c->last_read_id, c->mentions + 1);
            if (!*g->id)
                sort_channels(g);
        }
        if (!strcmp(cid, g_model.open_channel)) {
            put_message(d, true);
            typing_stop(jstr(jget(d, "author"), "id"));
        }
    } else if (!strcmp(t, "TYPING_START")) {
        if (*g_model.open_channel && !strcmp(jstr(d, "channel_id"), g_model.open_channel))
            typing_start(jstr(d, "user_id"));
    } else if (!strcmp(t, "PRESENCE_UPDATE")) {
        put_presence(jstr(jget(d, "user"), "id"), jstr(d, "status"));
    } else if (!strcmp(t, "MESSAGE_ACK")) {
        const cJSON *n = jget(d, "mention_count");
        model_set_read(jstr(d, "channel_id"), jstr(d, "message_id"),
                       cJSON_IsNumber(n) ? n->valueint : 0);
        if (cJSON_IsTrue(jget(d, "manual")) && !strcmp(jstr(d, "channel_id"), g_model.open_channel))
            g_model.hold_read = true;
    } else if (!strcmp(t, "PASSIVE_UPDATES")) {
        const cJSON *c;
        cJSON_ArrayForEach(c, jget(d, "channels")) {
            Channel *ch = find_channel(c->string, NULL);
            if (ch && cJSON_IsString(c) &&
                model_compare_ids(c->valuestring, ch->last_message_id) > 0)
                utf8_copy(ch->last_message_id, ID_LEN, c->valuestring);
        }
    } else if (!strcmp(t, "USER_GUILD_SETTINGS_UPDATE")) {
        put_settings(d);
    } else if (!strcmp(t, "GUILD_MEMBER_UPDATE")) {
        Guild *g = model_find_guild(jstr(d, "guild_id"));
        if (g)
            take_member(g, d);
    } else if (!strcmp(t, "GUILD_ROLE_CREATE") || !strcmp(t, "GUILD_ROLE_UPDATE")) {
        Guild *g = model_find_guild(jstr(d, "guild_id"));
        if (g)
            put_role(g, jget(d, "role"));
    } else if (!strcmp(t, "GUILD_ROLE_UPDATE_BULK")) {
        Guild *g = model_find_guild(jstr(d, "guild_id"));
        const cJSON *r;
        if (g)
            cJSON_ArrayForEach(r, jget(d, "roles"))
                put_role(g, r);
    } else if (!strcmp(t, "GUILD_ROLE_DELETE")) {
        Guild *g = model_find_guild(jstr(d, "guild_id"));
        if (g)
            drop_role(g, jstr(d, "role_id"));
    } else if (!strcmp(t, "MESSAGE_UPDATE")) {
        if (!strcmp(jstr(d, "channel_id"), g_model.open_channel))
            put_message(d, false);
    } else if (!strcmp(t, "MESSAGE_DELETE")) {
        int i = find_message(jstr(d, "id"));
        if (i >= 0) {
            free_message(&g_model.messages[i]);
            memmove(&g_model.messages[i], &g_model.messages[i + 1],
                    (size_t)(g_model.message_count - i - 1) * sizeof(Message));
            g_model.message_count--;
            g_model.msg_version++;
        }
    } else if (!strcmp(t, "GUILD_CREATE") || !strcmp(t, "GUILD_SYNC")) {
        put_guild(d);
    } else if (!strcmp(t, "GUILD_UPDATE")) {
        Guild *g = model_find_guild(*jstr(d, "guild_id") ? jstr(d, "guild_id") : jstr(d, "id"));
        if (g && *g->id)
            take_owner(g, d);
        if (g && *g->id && *jstr(d, "name")) {
            utf8_copy(g->name, sizeof(g->name), jstr(d, "name"));
            asset(g->icon, g->id, jstr(d, "icon"));
            g->nsfw = cJSON_IsTrue(jget(d, "nsfw"));
            g->warned = jint(d, "content_warning_level") == 1;
        }
    } else if (!strcmp(t, "GUILD_DELETE")) {
        Guild *g = model_find_guild(jstr(d, "id"));
        if (g && *g->id) {
            int i = (int)(g - g_model.guilds);
            free(g->channels);
            cJSON_Delete(g->my_roles);
            cJSON_Delete(g->roles);
            cJSON_Delete(g->overwrites);
            memmove(g, g + 1, (size_t)(g_model.guild_count - i - 1) * sizeof(*g));
            g_model.guild_count--;
        }
    } else if (!strcmp(t, "CHANNEL_CREATE") || !strcmp(t, "CHANNEL_UPDATE")) {
        Guild *g = model_find_guild(jstr(d, "guild_id"));
        if (g) {
            put_channel(g, d, NULL);
            apply_settings(g);
            sort_channels(g);
        }
    } else if (!strcmp(t, "CHANNEL_UPDATE_BULK")) {
        Guild *g = model_find_guild(jstr(d, "guild_id"));
        if (g) {
            const cJSON *c;
            cJSON_ArrayForEach(c, jget(d, "channels"))
                put_channel(g, c, NULL);
            apply_settings(g);
            sort_channels(g);
        }
    } else if (!strcmp(t, "CHANNEL_DELETE")) {
        remove_channel(jstr(d, "id"));
    } else {
        return;
    }
    /* A channel just marked sensitive loses its pictures at once. */
    if ((!strncmp(t, "CHANNEL_", 8) || !strncmp(t, "GUILD_", 6)) &&
        *g_model.open_channel && channel_sensitive(g_model.open_channel)) {
        g_model.hide_images = true;
        for (int i = 0; i < g_model.message_count; i++)
            set_image(&g_model.messages[i], NULL);
        g_model.msg_version++;
    }
    changed();
}

int model_authors(char out[][ID_LEN], int max)
{
    int n = 0;
    for (int i = g_model.message_count - 1; i >= 0 && n < max; i--) {
        const char *id = g_model.messages[i].author_id;
        bool seen = !*id;
        for (int k = 0; k < n && !seen; k++)
            seen = !strcmp(out[k], id);
        if (!seen)
            utf8_copy(out[n++], ID_LEN, id);
    }
    return n;
}
