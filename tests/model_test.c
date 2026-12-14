/* Mention counting and read markers, without a network. */
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "model.h"

static void event(const char *name, const char *json)
{
    cJSON *j = cJSON_Parse(json);
    assert(j);
    if (!strcmp(name, "READY"))
        model_ready(j);
    else
        model_dispatch(name, j);
    cJSON_Delete(j);
}

#define MSG(id, ch, author, extra) "{\"id\":\"" id "\",\"channel_id\":\"" ch \
    "\",\"content\":\"x\",\"author\":{\"id\":\"" author "\"}" extra "}"

/* "count" messages as the API lists them: newest first, ids going down. */
static cJSON *make_page(int newest, int count)
{
    cJSON *a = cJSON_CreateArray();
    for (int i = 0; i < count; i++) {
        char id[16], text[16];
        snprintf(id, sizeof(id), "%d", newest - i);
        snprintf(text, sizeof(text), "m%d", newest - i);
        cJSON *m = cJSON_CreateObject();
        cJSON_AddStringToObject(m, "id", id);
        cJSON_AddStringToObject(m, "content", text);
        cJSON_AddItemToArray(a, m);
    }
    return a;
}

int main(void)
{
    model_reset();
    event("READY", "{\"user\":{\"id\":\"1\"},\"private_channels\":[{\"id\":\"30\",\"type\":1}],"
        "\"guilds\":[{\"id\":\"10\",\"properties\":{\"name\":\"g\"},"
        "\"members\":[{\"user\":{\"id\":\"1\"},\"roles\":[\"77\"]}],"
        "\"channels\":[{\"id\":\"20\",\"type\":0,\"last_message_id\":\"100\"}]}]}");
    Channel *c = &model_find_guild("10")->channels[0];
    assert(!channel_unread(c));                 /* no marker: not unread */

    event("MESSAGE_CREATE", MSG("101", "20", "2", ""));
    assert(channel_unread(c) && c->mentions == 0);
    event("MESSAGE_CREATE", MSG("102", "20", "2", ",\"mention_roles\":[\"77\"]"));
    event("MESSAGE_CREATE", MSG("103", "20", "2", ",\"mention_everyone\":true"));
    event("MESSAGE_CREATE", MSG("104", "20", "2", ",\"mentions\":[{\"id\":\"1\"}]"));
    event("MESSAGE_CREATE", MSG("104", "20", "2", ",\"mentions\":[{\"id\":\"1\"}]"));
    assert(c->mentions == 3);                   /* the repeat isn't counted */

    event("MESSAGE_ACK", "{\"channel_id\":\"20\",\"message_id\":\"104\",\"mention_count\":0}");
    assert(!channel_unread(c) && c->mentions == 0);

    event("USER_GUILD_SETTINGS_UPDATE", "{\"guild_id\":\"10\",\"suppress_everyone\":true}");
    event("MESSAGE_CREATE", MSG("105", "20", "2", ",\"mention_everyone\":true"));
    assert(c->mentions == 0 && channel_unread(c));
    event("MESSAGE_CREATE", MSG("106", "20", "1", ""));     /* our own */
    assert(!channel_unread(c));
    event("PASSIVE_UPDATES", "{\"guild_id\":\"10\",\"channels\":{\"20\":\"200\"}}");
    assert(channel_unread(c));

    event("USER_GUILD_SETTINGS_UPDATE", "{\"guild_id\":\"10\",\"muted\":true,"
          "\"mute_config\":{\"end_time\":\"2000-01-01T00:00:00Z\"}}");
    assert(!model_find_guild("10")->muted);                 /* expired */
    event("USER_GUILD_SETTINGS_UPDATE", "{\"guild_id\":\"10\",\"muted\":true,"
          "\"mute_config\":{\"end_time\":\"2999-01-01T00:00:00Z\"}}");
    assert(model_find_guild("10")->muted);

    event("MESSAGE_CREATE", MSG("300", "30", "2", ""));     /* any DM counts */
    assert(g_model.guilds[0].channels[0].mentions == 1);

    /* Only the newest MAX_MESSAGES are kept. */
    model_open_channel("20");
    for (int i = 0; i < MAX_MESSAGES + 5; i++) {
        char json[128];
        snprintf(json, sizeof(json), "{\"id\":\"%d\",\"channel_id\":\"20\"}", 900 + i);
        event("MESSAGE_CREATE", json);
    }
    assert(g_model.message_count == MAX_MESSAGES);
    assert(!strcmp(g_model.messages[0].id, "905"));
    /* Pictures: thumbnails, but never spoilers, explicit or 18+ channels. */
    const char *pics = ",\"author\":{\"id\":\"2\",\"avatar\":\"abc\"},\"attachments\":["
        "{\"filename\":\"s.png\",\"content_type\":\"image/png\",\"width\":10,\"height\":10,\"flags\":8,\"url\":\"https://m/s\"},"
        "{\"filename\":\"x.png\",\"content_type\":\"image/png\",\"width\":10,\"height\":10,\"nsfw\":true,\"url\":\"https://m/x\"},"
        "{\"filename\":\"ok.jpg\",\"content_type\":\"image/jpeg\",\"width\":1280,\"height\":640,\"url\":\"https://m/ok?hm=1\"}]";
    char json[1024];
    snprintf(json, sizeof(json), "{\"id\":\"2000\",\"channel_id\":\"20\"%s}", pics);
    event("MESSAGE_CREATE", json);
    Message *p = &g_model.messages[g_model.message_count - 1];
    assert(p->image_url && !strcmp(p->image_url, "https://m/ok?hm=1&width=320&height=160&format=png"));
    assert(p->image_w == 320 && p->image_h == 160);
    assert(p->image_src && !strcmp(p->image_src, "https://m/ok?hm=1") &&
           !strcmp(p->image_name, "ok.jpg"));
    assert(strstr(p->content, "[hidden: s.png]") && strstr(p->content, "[hidden: x.png]"));
    assert(!strstr(p->content, "ok.jpg") && !strcmp(p->avatar, "2/abc"));

    event("CHANNEL_UPDATE", "{\"id\":\"20\",\"guild_id\":\"10\",\"type\":0,\"nsfw\":true}");
    assert(g_model.hide_images);
    for (int i = 0; i < g_model.message_count; i++)
        assert(!g_model.messages[i].image_url);
    snprintf(json, sizeof(json), "{\"id\":\"2001\",\"channel_id\":\"20\"%s}", pics);
    event("MESSAGE_CREATE", json);
    assert(!g_model.messages[g_model.message_count - 1].image_url);

    event("CHANNEL_UPDATE", "{\"id\":\"20\",\"guild_id\":\"10\",\"type\":0,\"content_warning_level\":1}");
    model_open_channel("20");
    assert(g_model.hide_images);
    event("CHANNEL_UPDATE", "{\"id\":\"20\",\"guild_id\":\"10\",\"type\":0}");
    model_open_channel("20");
    assert(!g_model.hide_images);

    /* The send time is kept, also through an update that omits it. */
    event("MESSAGE_CREATE", "{\"id\":\"3000\",\"channel_id\":\"20\",\"content\":\"t\","
          "\"timestamp\":\"1970-01-01T00:01:00.000Z\"}");
    assert(g_model.messages[g_model.message_count - 1].sent == 60);
    event("MESSAGE_UPDATE", "{\"id\":\"3000\",\"channel_id\":\"20\",\"content\":\"u\"}");
    assert(g_model.messages[g_model.message_count - 1].sent == 60);

    /* Paging back: a full first page means there may be more. */
    model_open_channel("20");
    char before[ID_LEN];
    assert(!model_older_target(before));
    cJSON *page = make_page(10000, HISTORY_PAGE);
    model_set_history("20", page);
    cJSON_Delete(page);
    assert(g_model.message_count == HISTORY_PAGE && !g_model.history_complete);
    assert(model_older_target(before) && !strcmp(before, "9961"));
    page = make_page(9960, HISTORY_PAGE);
    model_add_older("20", "1234", page);        /* stale: ignored */
    model_add_older("99", before, page);        /* other channel: ignored */
    assert(g_model.message_count == HISTORY_PAGE);
    model_add_older("20", before, page);
    cJSON_Delete(page);
    assert(g_model.message_count == 2 * HISTORY_PAGE && !g_model.history_complete);
    for (int i = 1; i < g_model.message_count; i++)
        assert(model_compare_ids(g_model.messages[i - 1].id, g_model.messages[i].id) < 0);
    assert(!strcmp(g_model.messages[0].content, "m9921"));
    /* Fill to the limit, keeping the ones next to what is already held. */
    while (model_older_target(before)) {
        page = make_page(atoi(before) - 1, HISTORY_PAGE);
        model_add_older("20", before, page);
        cJSON_Delete(page);
    }
    assert(g_model.message_count == MAX_MESSAGES && !g_model.history_complete);
    assert(!strcmp(g_model.messages[0].id, "9601"));
    assert(!strcmp(g_model.messages[MAX_MESSAGES - 1].id, "10000"));
    /* A short page is the beginning. */
    model_open_channel("20");
    page = make_page(10000, HISTORY_PAGE);
    model_set_history("20", page);
    cJSON_Delete(page);
    assert(model_older_target(before));
    page = make_page(9960, 3);
    model_add_older("20", before, page);
    cJSON_Delete(page);
    assert(g_model.message_count == HISTORY_PAGE + 3 && g_model.history_complete);
    assert(!model_older_target(before));

    /* Permissions: everyone may send (2048) and attach (32768) by default. */
    event("GUILD_CREATE", "{\"id\":\"50\",\"properties\":{\"name\":\"p\",\"owner_id\":\"9\"},"
        "\"roles\":[{\"id\":\"50\",\"permissions\":\"34816\"},{\"id\":\"60\",\"permissions\":\"0\"},"
        "{\"id\":\"61\",\"permissions\":\"0\"}],"
        "\"members\":[{\"user\":{\"id\":\"1\"},\"roles\":[\"60\",\"61\"]}],"
        "\"channels\":[{\"id\":\"51\",\"type\":0},"
        "{\"id\":\"52\",\"type\":0,\"permission_overwrites\":["
            "{\"id\":\"50\",\"type\":0,\"allow\":\"0\",\"deny\":\"2048\"}]},"
        "{\"id\":\"53\",\"type\":0,\"permission_overwrites\":["
            "{\"id\":\"60\",\"type\":0,\"allow\":\"0\",\"deny\":\"2048\"},"
            "{\"id\":\"61\",\"type\":0,\"allow\":\"2048\",\"deny\":\"32768\"}]},"
        "{\"id\":\"54\",\"type\":0,\"permission_overwrites\":["
            "{\"id\":\"61\",\"type\":0,\"allow\":\"2048\",\"deny\":\"0\"},"
            "{\"id\":\"1\",\"type\":1,\"allow\":\"0\",\"deny\":\"2048\"}]}]}");
#define CAN(ch) model_access(model_find_guild("50"), ch)
    assert(CAN("51").send && CAN("51").attach);
    assert(!CAN("52").send && !CAN("52").attach);       /* denied to everyone */
    assert(CAN("53").send && !CAN("53").attach);        /* a role's allow wins */
    assert(!CAN("54").send);                            /* ours beats roles */
    event("CHANNEL_UPDATE", "{\"id\":\"52\",\"guild_id\":\"50\",\"type\":0,\"permission_overwrites\":[]}");
    assert(CAN("52").send);
    event("GUILD_ROLE_UPDATE", "{\"guild_id\":\"50\",\"role\":{\"id\":\"50\",\"permissions\":\"0\"}}");
    assert(!CAN("51").send);
    event("GUILD_ROLE_UPDATE_BULK", "{\"guild_id\":\"50\",\"roles\":[{\"id\":\"60\",\"permissions\":\"2048\"}]}");
    assert(CAN("51").send && !CAN("51").attach);
    event("GUILD_ROLE_DELETE", "{\"guild_id\":\"50\",\"role_id\":\"60\"}");
    assert(!CAN("51").send);
    event("GUILD_ROLE_CREATE", "{\"guild_id\":\"50\",\"role\":{\"id\":\"61\",\"permissions\":\"8\"}}");
    assert(CAN("54").send && CAN("54").attach);         /* administrator */
    event("GUILD_ROLE_UPDATE", "{\"guild_id\":\"50\",\"role\":{\"id\":\"61\",\"permissions\":\"2048\"}}");
    event("GUILD_MEMBER_UPDATE", "{\"guild_id\":\"50\",\"user\":{\"id\":\"1\"},\"roles\":[\"61\"],"
          "\"communication_disabled_until\":\"2999-01-01T00:00:00Z\"}");
    assert(!CAN("51").send && CAN("51").timed_out);
    assert(!CAN("51").manage);
    event("GUILD_ROLE_UPDATE", "{\"guild_id\":\"50\",\"role\":{\"id\":\"61\",\"permissions\":\"8192\"}}");
    assert(CAN("51").manage);                           /* Manage Messages, even when timed out */
    event("GUILD_ROLE_UPDATE", "{\"guild_id\":\"50\",\"role\":{\"id\":\"61\",\"permissions\":\"2048\"}}");
    event("GUILD_MEMBER_UPDATE", "{\"guild_id\":\"50\",\"user\":{\"id\":\"1\"},\"roles\":[],"
          "\"communication_disabled_until\":null}");
    assert(!CAN("51").send && !CAN("51").timed_out);
    event("GUILD_UPDATE", "{\"id\":\"50\",\"name\":\"p\",\"owner_id\":\"1\"}");
    assert(CAN("51").send && CAN("51").attach && CAN("51").manage);  /* we own it now */
    assert(!model_access(&g_model.guilds[0], "30").manage);
    assert(model_access(&g_model.guilds[0], "30").send);  /* direct messages */
    assert(model_access(model_find_guild("10"), "20").send);  /* roles unknown */
    event("GUILD_DELETE", "{\"id\":\"50\"}");

    event("GUILD_DELETE", "{\"id\":\"10\"}");

    /* replies: preview, deleted original, plain message */
    model_reset();
    event("READY", "{\"user\":{\"id\":\"1\"},\"private_channels\":[{\"id\":\"30\",\"type\":1}]}");
    model_open_channel("30");
    { cJSON *empty = cJSON_CreateArray(); model_set_history("30", empty); cJSON_Delete(empty); }
    event("MESSAGE_CREATE", "{\"id\":\"901\",\"channel_id\":\"30\",\"content\":\"yes\",\"author\":{\"id\":\"2\"},"
          "\"message_reference\":{\"message_id\":\"900\",\"type\":0},"
          "\"referenced_message\":{\"id\":\"900\",\"content\":\"line one\\nline two\",\"author\":{\"id\":\"3\",\"username\":\"kim\"}}}");
    event("MESSAGE_CREATE", "{\"id\":\"902\",\"channel_id\":\"30\",\"content\":\"ok\",\"author\":{\"id\":\"2\"},"
          "\"message_reference\":{\"message_id\":\"1\",\"type\":0},\"referenced_message\":null}");
    event("MESSAGE_CREATE", "{\"id\":\"903\",\"channel_id\":\"30\",\"content\":\"hi\",\"author\":{\"id\":\"2\"}}");
    {
        int found = 0;
        for (int i = 0; i < g_model.message_count; i++) {
            Message *m = &g_model.messages[i];
            if (!strcmp(m->id, "901")) {
                found++;
                assert(m->is_reply && !strcmp(m->reply_author, "kim"));
                assert(strchr(m->reply_text, '\n') == NULL && strstr(m->reply_text, "line one"));
            } else if (!strcmp(m->id, "902")) {
                found++;
                assert(m->is_reply && !*m->reply_author && !*m->reply_text);
            } else if (!strcmp(m->id, "903")) {
                found++;
                assert(!m->is_reply);
            }
        }
        assert(found == 3);
    }

    /* typing, presence, edits */
    model_reset();
    event("READY", "{\"user\":{\"id\":\"1\"},\"private_channels\":[{\"id\":\"30\",\"type\":1}]}");
    model_open_channel("30");
    { cJSON *empty = cJSON_CreateArray(); model_set_history("30", empty); cJSON_Delete(empty); }
    char who[200];
    event("MESSAGE_CREATE", "{\"id\":\"910\",\"channel_id\":\"30\",\"content\":\"x\","
          "\"author\":{\"id\":\"2\",\"username\":\"sam\",\"global_name\":\"Sam\"}}");
    long long now = (long long)time(NULL);
    model_typing_text(now, who, sizeof(who));
    assert(!*who);
    event("TYPING_START", "{\"channel_id\":\"30\",\"user_id\":\"2\"}");
    event("TYPING_START", "{\"channel_id\":\"31\",\"user_id\":\"3\"}");   /* another channel */
    event("TYPING_START", "{\"channel_id\":\"30\",\"user_id\":\"1\"}");   /* ourselves */
    model_typing_text(now, who, sizeof(who));
    assert(!strcmp(who, "Sam is typing..."));
    event("TYPING_START", "{\"channel_id\":\"30\",\"user_id\":\"4\"}");
    model_typing_text(now, who, sizeof(who));
    assert(!strcmp(who, "Sam and Someone are typing..."));
    event("TYPING_START", "{\"channel_id\":\"30\",\"user_id\":\"5\"}");
    model_typing_text(now, who, sizeof(who));
    assert(!strcmp(who, "Several people are typing..."));
    event("MESSAGE_CREATE", "{\"id\":\"911\",\"channel_id\":\"30\",\"content\":\"y\","
          "\"author\":{\"id\":\"2\",\"username\":\"sam\",\"global_name\":\"Sam\"}}");
    model_typing_text(now, who, sizeof(who));
    assert(!strcmp(who, "Someone and Someone are typing..."));   /* Sam sent it, so stopped */
    model_typing_text(now + 60, who, sizeof(who));
    assert(!*who);                                               /* the rest timed out */
    event("TYPING_START", "{\"channel_id\":\"30\",\"user_id\":\"2\"}");
    model_open_channel("30");
    model_typing_text(now, who, sizeof(who));
    assert(!*who);                                               /* a new channel starts clean */

    assert(!model_presence("2"));
    event("PRESENCE_UPDATE", "{\"user\":{\"id\":\"2\"},\"status\":\"idle\"}");
    assert(model_presence("2") == 'i');
    event("PRESENCE_UPDATE", "{\"user\":{\"id\":\"2\"},\"status\":\"online\"}");
    assert(model_presence("2") == 'o');
    event("PRESENCE_UPDATE", "{\"user\":{\"id\":\"2\"},\"status\":\"dnd\"}");
    assert(model_presence("2") == 'd');
    event("PRESENCE_UPDATE", "{\"user\":{\"id\":\"2\"},\"status\":\"offline\"}");
    assert(model_presence("2") == 'x' && !model_presence("3"));

    { cJSON *empty = cJSON_CreateArray(); model_set_history("30", empty); cJSON_Delete(empty); }
    event("MESSAGE_CREATE", "{\"id\":\"920\",\"channel_id\":\"30\",\"content\":\"hello **x**\","
          "\"author\":{\"id\":\"1\",\"username\":\"me\"}}");
    event("MESSAGE_CREATE", "{\"id\":\"921\",\"channel_id\":\"30\",\"content\":\"theirs\","
          "\"author\":{\"id\":\"2\",\"username\":\"sam\"}}");
    {
        Message *mine = &g_model.messages[g_model.message_count - 2];
        Message *theirs = &g_model.messages[g_model.message_count - 1];
        assert(!strcmp(mine->id, "920") && mine->mine && !mine->edited);
        assert(mine->raw && !strcmp(mine->raw, "hello **x**") && !theirs->raw);
        event("MESSAGE_UPDATE", "{\"id\":\"920\",\"channel_id\":\"30\",\"content\":\"hello again\","
              "\"author\":{\"id\":\"1\",\"username\":\"me\"},\"edited_timestamp\":\"2026-01-01T00:00:00Z\"}");
        mine = &g_model.messages[g_model.message_count - 2];
        assert(mine->edited && !strcmp(mine->raw, "hello again") && !strcmp(mine->content, "hello again"));
        event("MESSAGE_UPDATE", "{\"id\":\"920\",\"channel_id\":\"30\",\"author\":{\"id\":\"1\"}}");
        mine = &g_model.messages[g_model.message_count - 2];
        assert(mine->edited && !strcmp(mine->raw, "hello again"));  /* an update may omit them */
    }

    /* invite links */
    char code[48];
    assert(model_find_invite("join https://fluxer.gg/AbC-12_x now", false, code, sizeof(code)) &&
           !strcmp(code, "AbC-12_x"));
    assert(model_find_invite("https://web.fluxer.app/invite/xyz789?x=1", false, code, sizeof(code)) &&
           !strcmp(code, "xyz789"));
    assert(model_find_invite("fluxer.gg/invite/q1w2", false, code, sizeof(code)) && !strcmp(code, "q1w2"));
    assert(!model_find_invite("see https://example.com/page", false, code, sizeof(code)) && !*code);
    assert(!model_find_invite("hello", false, code, sizeof(code)));
    assert(model_find_invite("  abc123\n", true, code, sizeof(code)) && !strcmp(code, "abc123"));
    assert(!model_find_invite("two words", true, code, sizeof(code)));
    assert(!model_find_invite("", true, code, sizeof(code)));
    model_reset();
    event("READY", "{\"user\":{\"id\":\"1\"},\"private_channels\":[{\"id\":\"30\",\"type\":1}]}");
    model_open_channel("30");
    { cJSON *empty = cJSON_CreateArray(); model_set_history("30", empty); cJSON_Delete(empty); }
    event("MESSAGE_CREATE", "{\"id\":\"930\",\"channel_id\":\"30\",\"content\":\"come to https://fluxer.gg/hello1\","
          "\"author\":{\"id\":\"2\",\"username\":\"sam\"}}");
    event("MESSAGE_CREATE", "{\"id\":\"931\",\"channel_id\":\"30\",\"content\":\"no link\","
          "\"author\":{\"id\":\"2\",\"username\":\"sam\"}}");
    assert(!strcmp(g_model.messages[g_model.message_count - 2].invite, "hello1"));
    assert(!*g_model.messages[g_model.message_count - 1].invite);
    event("MESSAGE_UPDATE", "{\"id\":\"930\",\"channel_id\":\"30\",\"content\":\"gone\","
          "\"author\":{\"id\":\"2\",\"username\":\"sam\"}}");
    assert(!*g_model.messages[g_model.message_count - 2].invite);   /* the edit removed it */

    /* notices from the server */
    model_reset();
    event("READY", "{\"user\":{\"id\":\"1\"},\"private_channels\":[{\"id\":\"30\",\"type\":1}]}");
    model_open_channel("30");
    { cJSON *empty = cJSON_CreateArray(); model_set_history("30", empty); cJSON_Delete(empty); }
    event("MESSAGE_CREATE", "{\"id\":\"940\",\"channel_id\":\"30\",\"type\":7,\"content\":\"\","
          "\"author\":{\"id\":\"1\",\"username\":\"me\",\"global_name\":\"Matty\"}}");
    event("MESSAGE_CREATE", "{\"id\":\"941\",\"channel_id\":\"30\",\"type\":1,\"content\":\"\","
          "\"author\":{\"id\":\"2\",\"username\":\"sam\"},\"mentions\":[{\"id\":\"3\",\"username\":\"kim\"}]}");
    event("MESSAGE_CREATE", "{\"id\":\"942\",\"channel_id\":\"30\",\"type\":19,\"content\":\"a reply\","
          "\"author\":{\"id\":\"2\",\"username\":\"sam\"}}");
    {
        Message *j = &g_model.messages[g_model.message_count - 3];
        Message *a = &g_model.messages[g_model.message_count - 2];
        Message *r = &g_model.messages[g_model.message_count - 1];
        assert(j->system == 7 && !j->mine && !strcmp(j->content, "Welcome in, Matty!"));
        assert(a->system == 1 && !strcmp(a->content, "sam added kim to the group."));
        assert(!r->system && !strcmp(r->content, "a reply"));
    }
    model_reset();
    puts("PASS model");
    return 0;
}
