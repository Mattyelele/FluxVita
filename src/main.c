/* PS Vita front end: setup, drawing and input. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <psp2/appmgr.h>
#include <psp2/apputil.h>
#include <psp2/common_dialog.h>
#include <psp2/ctrl.h>
#include <psp2/ime_dialog.h>
#include <psp2/io/stat.h>
#include <psp2/kernel/processmgr.h>
#include <psp2/net/net.h>
#include <psp2/net/netctl.h>
#include <psp2/rtc.h>
#include <psp2/touch.h>
#include <psp2/sysmodule.h>
#include <psp2/system_param.h>
#include <pthread.h>
#include <openssl/crypto.h>
#include <openssl/opensslv.h>
#include <time.h>
#include <vita2d.h>
#include <psp2/kernel/threadmgr.h>
#include "attach.h"
#include "net.h"
#include "gesture.h"
#include "images.h"
#include "save.h"
#include "when.h"

/* READY for a busy account is large, so ask for a roomy heap. */
unsigned int _newlib_heap_size_user = 128 * 1024 * 1024;

#define SCREEN_W 960
#define LINE_H 24
#define HEAD_H 44               /* heading bar */
#define TOP 44                  /* first row of messages */
#define FOOT 508                /* the footer of the list screens */
#define BOTTOM (*pick ? 470 : 478)   /* end of the messages */
#define ROWS ((BOTTOM - TOP) / LINE_H)
#define RAIL_W 72               /* the strip of community icons */
#define RAIL_ROW 56
#define RAIL_ROWS ((FOOT - 4) / RAIL_ROW)
#define SIDE_TOP 44
#define SIDE_ROW 34
#define SIDE_ROWS ((FOOT - SIDE_TOP) / SIDE_ROW)
#define SAVE_DIR "ux0:picture/FluxVita"
#define INPUT_MAX 1000
#define TEXT_X 64               /* messages sit right of the avatars */
#define AVATAR 40
#define ICON 22

/* The Fluxer / Discord dark palette. */
#define C_BG      RGBA8(49, 51, 56, 255)
#define C_SIDE    RGBA8(43, 45, 49, 255)
#define C_RAIL    RGBA8(30, 31, 34, 255)
#define C_BAR     C_SIDE
#define C_INPUT   RGBA8(56, 58, 64, 255)
#define C_SELECT  RGBA8(64, 66, 73, 255)
#define C_HOVER   RGBA8(46, 48, 53, 255)
#define C_MENTION RGBA8(68, 64, 55, 255)
#define C_LINE    RGBA8(78, 80, 88, 255)
#define C_TEXT    RGBA8(219, 222, 225, 255)
#define C_NAME    RGBA8(242, 243, 245, 255)
#define C_DIM     RGBA8(148, 155, 164, 255)
#define C_MUTED   RGBA8(109, 111, 120, 255)
#define C_ACCENT  RGBA8(88, 101, 242, 255)
#define C_LINK    RGBA8(0, 168, 252, 255)
#define C_PING    RGBA8(240, 178, 50, 255)
#define C_NEW     RGBA8(242, 63, 67, 255)

enum { VIEW_GUILDS, VIEW_CHANNELS, VIEW_CHAT };

static vita2d_pgf *font;
static int view = VIEW_GUILDS;
static int guild_sel, channel_sel;
static char open_guild[ID_LEN];
static char sel_channel[ID_LEN];
static char title[NAME_LEN * 2];
static int scroll;              /* chat lines up from the newest */
static bool confirm_logout;
static bool debug_open;
static int debug_scroll;        /* lines back from the newest */

/* ---------- pictures ---------- */

static int uploads_left;        /* textures to create this frame */

static void release_texture(void *t) { vita2d_free_texture(t); }

/* Returns a texture once the picture is downloaded, else NULL. */
static vita2d_texture *picture(const char *url, int w, int h, bool circle, bool *failed)
{
    const Image *im = img_want(url, w, h, circle);
    if (failed)
        *failed = im && im->state == IMG_FAILED;
    if (!im)
        return NULL;
    if (im->state == IMG_DECODED && uploads_left > 0) {
        uploads_left--;
        vita2d_texture *t = vita2d_create_empty_texture(im->w, im->h);
        if (t) {
            uint8_t *dst = vita2d_texture_get_datap(t);
            unsigned stride = vita2d_texture_get_stride(t);
            for (int y = 0; y < im->h; y++)
                memcpy(dst + y * stride, im->pixels + (size_t)y * im->w * 4, (size_t)im->w * 4);
            vita2d_texture_set_filters(t, SCE_GXM_TEXTURE_FILTER_LINEAR,
                                       SCE_GXM_TEXTURE_FILTER_LINEAR);
        }
        img_uploaded(im, t);
        return t;
    }
    return im->state == IMG_READY ? im->texture : NULL;
}

/* An avatar or icon, or a coloured circle with an initial. */
static void badge(const char *kind, const char *asset, const char *id,
                  const char *name, int x, int y, int size)
{
    if (*asset) {
        char base[512], url[IMG_URL_LEN];
        net_media_base(base, sizeof(base));
        if (*base) {
            snprintf(url, sizeof(url), "%s/%s/%s.png?size=128&animated=false", base, kind, asset);
            vita2d_texture *t = picture(url, AVATAR, AVATAR, true, NULL);
            if (t) {
                vita2d_draw_texture_scale(t, x, y,
                    (float)size / vita2d_texture_get_width(t),
                    (float)size / vita2d_texture_get_height(t));
                return;
            }
        }
    }
    static const unsigned colors[] = {
        RGBA8(88, 101, 242, 255), RGBA8(35, 165, 90, 255), RGBA8(240, 178, 50, 255),
        RGBA8(235, 69, 158, 255), RGBA8(0, 168, 252, 255),
    };
    unsigned h = 0;
    for (const char *p = *id ? id : name; *p; p++)
        h = h * 31 + (unsigned char)*p;
    vita2d_draw_fill_circle(x + size / 2.0f, y + size / 2.0f, size / 2.0f, colors[h % 5]);
    char initial[8] = "";
    size_t n = 1;
    while (((unsigned char)name[n] & 0xC0) == 0x80 && n < 4)
        n++;
    memcpy(initial, name, *name ? n : 0);
    float scale = size >= AVATAR ? 1.0f : 0.7f;
    int w = vita2d_pgf_text_width(font, scale, initial);
    vita2d_pgf_draw_text(font, x + (size - w) / 2, y + size / 2 + (int)(7 * scale),
                         C_NAME, scale, initial);
}


static void text_at(int x, int y, unsigned color, float scale, const char *s)
{
    vita2d_pgf_draw_text(font, x, y, color, scale, s);
}

static int text_w(float scale, const char *s)
{
    return vita2d_pgf_text_width(font, scale, s);
}

static void fill_round(int x, int y, int w, int h, int r, unsigned color)
{
    if (r * 2 > h)
        r = h / 2;
    if (r * 2 > w)
        r = w / 2;
    vita2d_draw_rectangle(x + r, y, w - 2 * r, h, color);
    vita2d_draw_rectangle(x, y + r, r, h - 2 * r, color);
    vita2d_draw_rectangle(x + w - r, y + r, r, h - 2 * r, color);
    vita2d_draw_fill_circle(x + r, y + r, r, color);
    vita2d_draw_fill_circle(x + w - r - 1, y + r, r, color);
    vita2d_draw_fill_circle(x + r, y + h - r - 1, r, color);
    vita2d_draw_fill_circle(x + w - r - 1, y + h - r - 1, r, color);
}

/* A red mention count whose right edge is at "right". Returns its width. */
static int count_badge(int right, int cy, int n)
{
    char s[16];
    snprintf(s, sizeof(s), "%d", n > 99 ? 99 : n);
    int w = text_w(0.75f, s), bw = w + 12;
    if (bw < 20)
        bw = 20;
    fill_round(right - bw, cy - 10, bw, 20, 10, C_NEW);
    text_at(right - bw + (bw - w) / 2, cy + 5, C_NAME, 0.75f, s);
    return bw;
}

/* The coloured dot of someone's status in the corner of their avatar. */
static void presence_dot(int cx, int cy, int r, unsigned ring, char status)
{
    unsigned color = status == 'o' ? RGBA8(35, 165, 90, 255)
                   : status == 'i' ? RGBA8(240, 178, 50, 255)
                   : status == 'd' ? RGBA8(242, 63, 67, 255)
                                   : RGBA8(128, 132, 142, 255);
    vita2d_draw_fill_circle(cx, cy, r + 2, ring);
    vita2d_draw_fill_circle(cx, cy, r, color);
}

static void status_chip(const char *status)
{
    if (!*status)
        return;
    int w = text_w(0.9f, status);
    fill_round(SCREEN_W - w - 40, 8, w + 28, 28, 14, C_SELECT);
    text_at(SCREEN_W - w - 26, 27, C_NAME, 0.9f, status);
}

/* ---------- message times ---------- */

#define GROUP_SECONDS (7 * 60)  /* a longer gap starts a new heading */

static int date_order = 1;
static bool clock24 = true;

/* Uses the console's time zone and daylight saving settings. */
static bool local_time(long long utc, LocalTime *out)
{
    SceDateTime d;
    SceRtcTick tick, local;
    if (utc <= 0 || sceRtcSetTime64_t(&d, (SceUInt64)utc) < 0 ||
        sceRtcGetTick(&d, &tick) < 0 ||
        sceRtcConvertUtcToLocalTime(&tick, &local) < 0 ||
        sceRtcSetTick(&d, &local) < 0)
        return false;
    *out = (LocalTime){d.year, d.month, d.day, d.hour, d.minute};
    return true;
}

static LocalTime local_now(void)
{
    SceDateTime d;
    memset(&d, 0, sizeof(d));
    sceRtcGetCurrentClockLocalTime(&d);
    return (LocalTime){d.year, d.month, d.day, d.hour, d.minute};
}

static bool new_group(long long before, long long after)
{
    LocalTime a, b;
    if (!before || !after)
        return false;
    if (after - before > GROUP_SECONDS)
        return true;
    return local_time(before, &a) && local_time(after, &b) && !when_same_day(&a, &b);
}

/* ---------- picking a message to reply to ---------- */

static char pick[ID_LEN];       /* id of the message picked, "" for none */
static bool pick_ping = true;   /* whether the reply notifies its author */
static bool reveal;             /* scroll the picked message into view */
static char viewing[ID_LEN];    /* message whose picture fills the screen */
static bool viewer_bars = true;
static bool status_open;         /* the status menu is on screen */
static int status_sel;
static int status_x, status_w;   /* the status chip on the home screen */
static bool invite_open;         /* the invite card is on screen */
static int join_x, join_w;      /* the "join a server" chip on the home screen */
static char del_msg[ID_LEN];    /* message waiting for "delete?" to be answered */

/* Touch targets in the message box. Rebuilt every frame. */
typedef enum { B_WRITE, B_FILE, B_PING, B_CANCEL, B_VIEW, B_DELETE, B_EDIT, B_INVITE } ButtonId;
static struct { int x, y, w, h; ButtonId id; } bar[8];
static int bar_count;

static void add_button(ButtonId id, int x, int y, int w, int h)
{
    if (bar_count < 8) {
        bar[bar_count].x = x;
        bar[bar_count].y = y;
        bar[bar_count].w = w;
        bar[bar_count].h = h;
        bar[bar_count++].id = id;
    }
}

/* The buttons of the full-screen picture, and of the delete question. */
#define V_BTN_Y 498
#define V_SAVE_X 700
#define V_SAVE_W 130
#define V_CLOSE_X 838
#define V_CLOSE_W 110
#define D_W 500
#define D_H 250
#define D_X ((SCREEN_W - D_W) / 2)
#define D_Y 140
#define D_BTN_Y (D_Y + 156)
#define D_BTN_W 150
#define D_BTN_DELETE_X (D_X + D_W - 24 - D_BTN_W)
#define D_BTN_CANCEL_X (D_BTN_DELETE_X - 12 - D_BTN_W)

/* Index of a message by id, or -1. Caller holds g_lock. */
static int find_message_index(const char *id)
{
    if (*id)
        for (int i = 0; i < g_model.message_count; i++)
            if (!strcmp(g_model.messages[i].id, id))
                return i;
    return -1;
}

/* Index of the picked message, or -1. Caller holds g_lock. */
static int find_pick(void)
{
    for (int i = 0; i < g_model.message_count; i++)
        if (!strcmp(g_model.messages[i].id, pick))
            return i;
    return -1;
}

/* ---------- chat line wrapping ---------- */

typedef struct {
    char *s;
    unsigned color;
    char msg[ID_LEN];   /* message the line belongs to, "" for notices */
    int part;
    int index;          /* into g_model.messages */
    bool header;        /* author line, with the avatar */
    int image_row;      /* row within a picture, -1 for text */
    bool reply;         /* the quoted message above a reply */
    bool divider;       /* the "new" marker */
    bool system;        /* a notice such as someone joining */
} Line;
static Line *lines;
static int line_count, line_cap;
static unsigned lines_version = (unsigned)-1;
static const char *line_msg = "";
static int line_part;
static int line_index;

static void add_line(const char *s, size_t n, unsigned color)
{
    if (line_count == line_cap) {
        int cap = line_cap ? line_cap * 2 : 256;
        Line *p = realloc(lines, (size_t)cap * sizeof(*p));
        if (!p)
            return;
        lines = p;
        line_cap = cap;
    }
    char *copy = strndup(s, n);
    if (!copy)
        return;
    Line *l = &lines[line_count++];
    l->s = copy;
    l->color = color;
    utf8_copy(l->msg, sizeof(l->msg), line_msg);
    l->part = line_part++;
    l->index = line_index;
    l->header = false;
    l->image_row = -1;
    l->reply = l->divider = l->system = false;
}

/* Measuring is slow enough to matter with hundreds of messages, so cache it. */
static int char_width(const char *s, size_t n)
{
    static struct { char c[8]; int w; } cache[1024];
    unsigned h = 0;
    for (size_t i = 0; i < n; i++)
        h = h * 131 + (unsigned char)s[i];
    h %= 1024;
    if (n < 8 && strlen(cache[h].c) == n && !memcmp(cache[h].c, s, n))
        return cache[h].w;
    char buf[16] = "";
    memcpy(buf, s, n < sizeof(buf) ? n : sizeof(buf) - 1);
    int w = vita2d_pgf_text_width(font, 1.0f, buf);
    if (n < 8) {
        memset(cache[h].c, 0, sizeof(cache[h].c));
        memcpy(cache[h].c, s, n);
        cache[h].w = w;
    }
    return w;
}

static size_t utf8_len(const char *s)
{
    size_t n = 1;
    while (((unsigned char)s[n] & 0xC0) == 0x80)
        n++;
    return n;
}

static void wrap(const char *s, int width, unsigned color)
{
    size_t len = 0, space = 0;      /* space: length up to the last blank */
    const char *start = s;
    int w = 0;

    while (*s) {
        if (*s == '\n') {
            add_line(start, len, color);
            start = ++s;
            len = space = 0;
            w = 0;
            continue;
        }
        size_t n = utf8_len(s);
        int cw = char_width(s, n);
        if (len && (w + cw > width || len + n >= 512)) {
            size_t cut = space ? space : len;
            add_line(start, cut, color);
            s = start + cut;
            while (*s == ' ')
                s++;
            start = s;
            len = space = 0;
            w = 0;
            continue;
        }
        if (*s == ' ')
            space = len;
        s += n;
        len += n;
        w += cw;
    }
    if (len)
        add_line(start, len, color);
}

/* Caller holds g_lock. */
static void rebuild_lines(void)
{
    if (lines_version == g_model.msg_version)
        return;

    /* While reading history, remember what is on screen so it stays put. */
    char anchor[ID_LEN] = "";
    int part = 0, row = 0;
    if (scroll > 0) {
        int top = line_count - ROWS - scroll;
        for (int i = top < 0 ? 0 : top; i < line_count; i++)
            if (*lines[i].msg) {
                strcpy(anchor, lines[i].msg);
                part = lines[i].part;
                row = i - top;
                break;
            }
    }

    for (int i = 0; i < line_count; i++)
        free(lines[i].s);
    line_count = 0;

    const char *last_author = "";
    long long last_sent = 0;
    bool marked = false;
    if (g_model.history_loaded) {
        const char *top = g_model.history_complete ? "- Start of the conversation -"
                        : g_model.message_count >= MAX_MESSAGES
                        ? "- No more can be held here -" : "- UP for older messages -";
        line_msg = "";
        line_part = 0;
        line_index = -1;
        add_line(top, strlen(top), C_DIM);
    }
    for (int i = 0; i < g_model.message_count; i++) {
        const Message *m = &g_model.messages[i];
        line_msg = m->id;
        line_part = 0;
        line_index = i;
        if (!marked && *g_model.new_after &&
            model_compare_ids(m->id, g_model.new_after) > 0) {
            add_line("NEW", 3, C_NEW);
            if (line_count)
                lines[line_count - 1].divider = true;
            marked = true;
            last_author = "";
        }
        if (m->system) {                /* a notice: no avatar, and it ends a run */
            last_author = "";
            last_sent = 0;
            int first = line_count;
            if (m->content)
                wrap(m->content, SCREEN_W - 56 - 16 - 130, C_DIM);
            for (int k = first; k < line_count; k++)
                lines[k].system = true;
            continue;
        }
        bool header = strcmp(m->author_id, last_author) != 0 || m->is_reply ||
                      new_group(last_sent, m->sent);
        last_sent = m->sent;
        if (m->is_reply) {
            char who[48], note[sizeof(who) + sizeof(m->reply_text) + 8];
            if (*m->reply_author) {
                utf8_copy(who, sizeof(who), m->reply_author);
                snprintf(note, sizeof(note), "@%s  %s", who, m->reply_text);
            } else {
                snprintf(note, sizeof(note), "Original message unavailable");
            }
            add_line(note, strlen(note), C_DIM);
            if (line_count)
                lines[line_count - 1].reply = true;
        }
        if (header) {
            add_line(m->author, strlen(m->author), C_NAME);
            if (line_count)
                lines[line_count - 1].header = true;
        }
        last_author = m->author_id;
        int before = line_count;
        if (m->content)
            wrap(m->content, SCREEN_W - TEXT_X - 16, C_TEXT);
        if (m->image_url) {
            int rows = (m->image_h + 8 + LINE_H - 1) / LINE_H;
            for (int r = 0; r < rows; r++) {
                int at = line_count;
                add_line("", 0, C_DIM);
                if (line_count > at)
                    lines[at].image_row = r;
            }
        } else if (header && line_count == before) {
            add_line("", 0, C_TEXT);    /* room for the avatar */
        }
    }

    if (*anchor)
        for (int i = 0; i < line_count; i++)
            if (!strcmp(lines[i].msg, anchor) && lines[i].part >= part) {
                scroll = line_count - ROWS - (i - row);
                break;
            }
    lines_version = g_model.msg_version;
}

/* ---------- drawing ---------- */

static void draw_frame(const char *heading, const char *hint, const char *status)
{
    vita2d_draw_rectangle(0, 0, SCREEN_W, HEAD_H, C_SIDE);
    vita2d_draw_rectangle(0, HEAD_H - 1, SCREEN_W, 1, C_RAIL);
    vita2d_draw_rectangle(0, FOOT, SCREEN_W, 544 - FOOT, C_RAIL);
    text_at(16, 30, C_NAME, 1.1f, heading);
    text_at(16, 531, C_DIM, 0.85f, hint);
    status_chip(status);
}

static int first_row(int selected, int count, int rows)
{
    int first = selected - rows / 2;
    if (first > count - rows)
        first = count - rows;
    return first < 0 ? 0 : first;
}

/* Channel selection follows the channel id, so reordering doesn't move it. */
static void fix_selection(const Guild *g)
{
    for (int i = 0; i < g->count; i++)
        if (strcmp(g->channels[i].id, sel_channel) == 0 && g->channels[i].type != CH_CATEGORY) {
            channel_sel = i;
            return;
        }
    if (channel_sel >= g->count)
        channel_sel = g->count - 1;
    if (channel_sel < 0)
        channel_sel = 0;
    for (int i = 0; i < g->count; i++) {
        int k = (channel_sel + i) % g->count;
        if (g->channels[k].type != CH_CATEGORY) {
            channel_sel = k;
            strcpy(sel_channel, g->channels[k].id);
            return;
        }
    }
    sel_channel[0] = '\0';
}

/* Caller holds g_lock. */
static void draw_chat_line(const Line *l, int row, bool first)
{
    int y = TOP + row * LINE_H;
    if (l->index < 0) {         /* the notice at the top */
        text_at(TEXT_X, y + 19, l->color, 0.9f, l->s);
        return;
    }
    if (l->index >= g_model.message_count)
        return;
    const Message *m = &g_model.messages[l->index];
    if (*pick && !strcmp(l->msg, pick)) {
        vita2d_draw_rectangle(0, y, SCREEN_W, LINE_H, C_HOVER);
        vita2d_draw_rectangle(0, y, 3, LINE_H, C_ACCENT);
    } else if (m->mentions_me) {
        vita2d_draw_rectangle(0, y, SCREEN_W, LINE_H, C_MENTION);
        vita2d_draw_rectangle(0, y, 3, LINE_H, C_PING);
    }
    if (l->divider) {
        vita2d_draw_rectangle(16, y + 11, SCREEN_W - 32, 1, C_NEW);
        int w = text_w(0.7f, "NEW");
        fill_round(SCREEN_W - w - 40, y + 3, w + 20, 18, 9, C_NEW);
        text_at(SCREEN_W - w - 30, y + 17, C_NAME, 0.7f, "NEW");
        return;
    }
    if (l->reply) {             /* the line leading down to the avatar */
        vita2d_draw_rectangle(35, y + 11, 2, LINE_H - 11, C_LINE);
        vita2d_draw_rectangle(35, y + 11, 20, 2, C_LINE);
        text_at(TEXT_X, y + 17, C_DIM, 0.8f, l->s);
        return;
    }
    if (l->system) {
        if (l->part == 0) {
            vita2d_draw_fill_circle(30, y + 13, 4, m->system == 7 ? RGBA8(35, 165, 90, 255) : C_MUTED);
            LocalTime sent;
            if (local_time(m->sent, &sent)) {
                char stamp[64];
                LocalTime now = local_now();
                when_format(stamp, sizeof(stamp), &sent, &now, date_order, clock24);
                text_at(56 + text_w(1.0f, l->s) + 12, y + 19, C_MUTED, 0.75f, stamp);
            }
        }
        text_at(56, y + 19, m->system == 7 ? C_TEXT : l->color, 1.0f, l->s);
        return;
    }
    if (l->header) {
        badge("avatars", m->avatar, m->author_id, m->author, 16, y + 3, AVATAR);
        char st = model_presence(m->author_id);
        if (st)
            presence_dot(16 + AVATAR - 6, y + 3 + AVATAR - 6, 6, C_BG, st);
    }
    if (l->image_row < 0) {
        text_at(TEXT_X, y + 19, l->color, 1.0f, l->s);
        LocalTime sent;
        if (l->header && local_time(m->sent, &sent)) {
            char stamp[64];
            LocalTime now = local_now();
            when_format(stamp, sizeof(stamp), &sent, &now, date_order, clock24);
            if (m->edited && strlen(stamp) + 12 < sizeof(stamp))
                strcat(stamp, " (edited)");
            text_at(TEXT_X + text_w(1.0f, l->s) + 12, y + 19, C_DIM, 0.75f, stamp);
        }
    } else if ((l->image_row == 0 || first) && m->image_url) {
        int top = y - l->image_row * LINE_H + 4;
        bool failed;
        vita2d_texture *t = picture(m->image_url, m->image_w, m->image_h, false, &failed);
        if (t) {
            vita2d_draw_texture_scale(t, TEXT_X, top,
                (float)m->image_w / vita2d_texture_get_width(t),
                (float)m->image_h / vita2d_texture_get_height(t));
        } else {
            fill_round(TEXT_X, top, m->image_w, m->image_h, 8, C_SIDE);
            text_at(TEXT_X + 12, top + 24, C_DIM, 0.9f, failed ? "Image unavailable" : "Loading...");
        }
    }
}

/* Community icons on the left, the channels of one community on the right. */

/* ---------- status menu ---------- */

#define SM_W 420
#define SM_X ((SCREEN_W - SM_W) / 2)
#define SM_Y 70
#define SM_ROW 40
#define SM_TOP (SM_Y + 56)
#define SM_ROWS 6

static unsigned status_color(char c)
{
    return c == 'o' ? RGBA8(35, 165, 90, 255) : c == 'i' ? RGBA8(240, 178, 50, 255)
         : c == 'd' ? RGBA8(242, 63, 67, 255) : RGBA8(128, 132, 142, 255);
}

static const char *status_word(char c)
{
    return c == 'i' ? "Idle" : c == 'd' ? "Do not disturb" : c == 'x' ? "Invisible" : "Online";
}

static void draw_status_menu(void)
{
    static const char letters[4] = {'o', 'i', 'd', 'x'};
    char text[130];
    char cur = model_self_status(text, sizeof(text));
    vita2d_draw_rectangle(0, 0, SCREEN_W, 544, RGBA8(0, 0, 0, 170));
    fill_round(SM_X, SM_Y, SM_W, SM_TOP - SM_Y + SM_ROWS * SM_ROW + 40, 12, C_SIDE);
    text_at(SM_X + 24, SM_Y + 36, C_NAME, 1.2f, "Set your status");
    for (int i = 0; i < SM_ROWS; i++) {
        int y = SM_TOP + i * SM_ROW;
        if (i == status_sel)
            fill_round(SM_X + 10, y, SM_W - 20, SM_ROW - 4, 8, C_SELECT);
        if (i < 4) {
            vita2d_draw_fill_circle(SM_X + 36, y + 18, 8, status_color(letters[i]));
            text_at(SM_X + 56, y + 25, C_NAME, 1.0f, status_word(letters[i]));
            if (letters[i] == cur)
                text_at(SM_X + SM_W - 50, y + 25, C_ACCENT, 1.0f, "*");
        } else if (i == 4) {
            text_at(SM_X + 30, y + 25, C_NAME, 1.0f, "Status text...");
            if (*text) {
                char t[40];
                utf8_copy(t, sizeof(t), text);
                text_at(SM_X + 170, y + 25, C_DIM, 0.8f, t);
            }
        } else {
            text_at(SM_X + 30, y + 25, *text ? C_NAME : C_MUTED, 1.0f, "Clear status text");
        }
    }
    text_at(SM_X + 24, SM_TOP + SM_ROWS * SM_ROW + 24, C_MUTED, 0.75f, "X choose    O close");
}


static void draw_home(const char *status)
{
    Guild *g = view == VIEW_CHANNELS ? model_find_guild(open_guild) : NULL;
    if (view == VIEW_CHANNELS && !g)
        view = VIEW_GUILDS;
    bool rail_focus = view == VIEW_GUILDS;
    if (guild_sel >= g_model.guild_count)
        guild_sel = g_model.guild_count - 1;
    if (guild_sel < 0)
        guild_sel = 0;
    if (!g && guild_sel < g_model.guild_count)
        g = &g_model.guilds[guild_sel];

    vita2d_draw_rectangle(RAIL_W, 0, SCREEN_W - RAIL_W, FOOT, C_SIDE);
    vita2d_draw_rectangle(0, 0, RAIL_W, FOOT, C_RAIL);
    vita2d_draw_rectangle(0, FOOT, SCREEN_W, 544 - FOOT, C_RAIL);

    int first = first_row(guild_sel, g_model.guild_count, RAIL_ROWS);
    for (int r = 0; r < RAIL_ROWS && first + r < g_model.guild_count; r++) {
        const Guild *it = &g_model.guilds[first + r];
        int y = 4 + r * RAIL_ROW;
        bool unread = false;
        int mentions = 0;
        for (int i = 0; i < it->count; i++) {
            const Channel *c = &it->channels[i];
            unread |= !it->muted && !c->muted && channel_unread(c);
            mentions += c->mentions;
        }
        if (first + r == guild_sel) {
            vita2d_draw_rectangle(0, y + 8, 4, 40, C_NAME);
            if (rail_focus)
                vita2d_draw_fill_circle(RAIL_W / 2.0f, y + 28, 26, C_NAME);
        } else if (unread) {
            vita2d_draw_rectangle(0, y + 20, 4, 8, C_NAME);
        }
        if (*it->id) {
            badge("icons", it->icon, it->id, it->name, 14, y + 6, 44);
        } else {
            vita2d_draw_fill_circle(RAIL_W / 2.0f, y + 28, 22, C_ACCENT);
            text_at(RAIL_W / 2 - text_w(1.3f, "@") / 2, y + 36, C_NAME, 1.3f, "@");
        }
        if (mentions)
            count_badge(RAIL_W - 6, y + 46, mentions);
    }

    /* heading of the community */
    vita2d_draw_rectangle(RAIL_W, HEAD_H - 1, SCREEN_W - RAIL_W, 1, C_RAIL);
    if (g)
        text_at(RAIL_W + 16, 30, C_NAME, 1.1f, g->name);
    status_chip(status);
    join_w = 0;
    if (!*status) {
        const char *label = "+ Join a server";
        join_w = text_w(0.9f, label) + 28;
        join_x = SCREEN_W - join_w - 12;
        fill_round(join_x, 8, join_w, 28, 14, C_ACCENT);
        text_at(join_x + 14, 27, C_NAME, 0.9f, label);
        char own = model_self_status(NULL, 0);
        status_w = text_w(0.9f, status_word(own)) + 50;
        status_x = join_x - status_w - 8;
        fill_round(status_x, 8, status_w, 28, 14, C_SELECT);
        vita2d_draw_fill_circle(status_x + 18, 22, 6, status_color(own));
        text_at(status_x + 32, 27, C_NAME, 0.9f, status_word(own));
    } else {
        status_w = 0;
    }

    if (g) {
        if (view == VIEW_CHANNELS)
            fix_selection(g);
        int top = view == VIEW_CHANNELS ? first_row(channel_sel, g->count, SIDE_ROWS) : 0;
        for (int r = 0; r < SIDE_ROWS && top + r < g->count; r++) {
            const Channel *c = &g->channels[top + r];
            int y = SIDE_TOP + r * SIDE_ROW;
            if (c->type == CH_CATEGORY) {
                char name[NAME_LEN * 2 + 4] = "v ";
                size_t n = 2;
                for (const char *p = c->name; *p && n < sizeof(name) - 1; p++)
                    name[n++] = (*p >= 'a' && *p <= 'z') ? *p - 32 : *p;
                name[n] = '\0';
                text_at(RAIL_W + 16, y + 24, C_DIM, 0.8f, name);
                continue;
            }
            bool selected = view == VIEW_CHANNELS && top + r == channel_sel;
            bool unread = !c->muted && channel_unread(c);
            bool bright = selected || unread;
            unsigned color = bright ? C_NAME : c->muted ? C_MUTED : C_DIM;
            if (selected)
                fill_round(RAIL_W + 8, y + 1, SCREEN_W - RAIL_W - 16, SIDE_ROW - 2, 6, C_SELECT);
            if (unread && !selected)
                vita2d_draw_rectangle(RAIL_W, y + 11, 4, 12, C_NAME);
            if (*g->id) {
                text_at(RAIL_W + 20, y + 23, bright ? C_DIM : C_MUTED, 1.1f, "#");
                text_at(RAIL_W + 40, y + 23, color, 1.0f, c->name);
            } else {
                badge("avatars", c->icon, c->id, c->name, RAIL_W + 18, y + 4, 26);
                char st = model_presence(c->recipient);
                if (st)
                    presence_dot(RAIL_W + 18 + 22, y + 4 + 22, 5, selected ? C_SELECT : C_SIDE, st);
                text_at(RAIL_W + 54, y + 23, color, 1.0f, c->name);
            }
            int right = SCREEN_W - 24, cy = y + SIDE_ROW / 2;
            if (c->mentions)
                right -= count_badge(right, cy, c->mentions) + 8;
            Access access = model_access(g, c->id);
            if (!access.send) {
                const char *why = access.timed_out ? "timed out" : "read-only";
                text_at(right - text_w(0.75f, why), y + 22, C_MUTED, 0.75f, why);
            }
        }
        if (!g->count)
            text_at(RAIL_W + 16, SIDE_TOP + 28, C_DIM, 1.0f, "Nothing here yet");
    }

    const char *hint = view == VIEW_GUILDS
        ? (confirm_logout ? "Press SELECT again to sign out, O to cancel"
                          : "X open    TRIANGLE join    SQUARE status    SELECT sign out    START quit")
        : "X open    TRIANGLE join    SQUARE status    O back    START quit";
    text_at(16, 531, C_DIM, 0.85f, hint);
}

/* Caller holds g_lock. */
static void draw_chat(const char *status)
{
    rebuild_lines();
    int max_scroll = line_count > ROWS ? line_count - ROWS : 0;
    if (scroll > max_scroll)
        scroll = max_scroll;
    if (scroll < 0)
        scroll = 0;
    if (*pick && find_pick() < 0)
        pick[0] = '\0';                 /* it was deleted */
    if (reveal && *pick) {
        int at = -1, last = -1;
        for (int i = 0; i < line_count; i++)
            if (!strcmp(lines[i].msg, pick)) {
                if (at < 0)
                    at = i;
                last = i;
            }
        if (at >= 0) {
            int top = max_scroll - scroll;
            if (at < top)
                scroll = max_scroll - at;
            else if (last >= top + ROWS)
                scroll = max_scroll - (last - ROWS + 1);
            if (scroll > max_scroll)
                scroll = max_scroll;
            if (scroll < 0)
                scroll = 0;
        }
    }
    reveal = false;
    int first = max_scroll - scroll;
    for (int r = 0; r < ROWS && first + r < line_count; r++)
        draw_chat_line(&lines[first + r], r, r == 0);

    /* Heading. It also hides any picture that sticks out above the first row. */
    vita2d_draw_rectangle(0, 0, SCREEN_W, HEAD_H, C_BG);
    vita2d_draw_rectangle(0, HEAD_H - 1, SCREEN_W, 1, C_RAIL);
    text_at(16, 31, C_DIM, 1.4f, "<");
    if (title[0] == '#' && title[1] == ' ') {
        text_at(44, 31, C_DIM, 1.3f, "#");
        text_at(66, 30, C_NAME, 1.1f, title + 2);
    } else {
        text_at(44, 30, C_NAME, 1.1f, title);
    }
    status_chip(status);

    /* The box at the bottom, which also hides pictures that run past the end. */
    Access access = model_open_access();
    vita2d_draw_rectangle(0, BOTTOM, SCREEN_W, 544 - BOTTOM, C_BG);
    bar_count = 0;
    char typing[160];
    model_typing_text((long long)time(NULL), typing, sizeof(typing));
    if (*typing && !*pick) {
        int phase = (int)(sceKernelGetProcessTimeWide() / 350000 % 3);
        for (int i = 0; i < 3; i++)
            vita2d_draw_fill_circle(24 + i * 11, 490, 3, i == phase ? C_NAME : C_MUTED);
        text_at(54, 494, C_DIM, 0.8f, typing);
    }
    bool has_image = false, deletable = false, editable = false, has_invite = false;
    if (*pick) {
        int at = find_pick();
        const Message *pm = at >= 0 ? &g_model.messages[at] : NULL;
        has_image = pm && pm->image_url && pm->image_src;
        deletable = pm && (pm->mine || access.manage);
        editable = pm && pm->mine && pm->raw;
        has_invite = pm && *pm->invite;
        char name[28] = "", who[64];
        if (pm)
            utf8_copy(name, sizeof(name), pm->author);
        snprintf(who, sizeof(who), access.send ? "Replying to %s" : "Message by %s", name);
        fill_round(12, 472, SCREEN_W - 24, 40, 8, C_SIDE);
        text_at(28, 492, C_DIM, 0.85f, who);
        vita2d_draw_fill_circle(SCREEN_W - 38, 487, 11, C_RAIL);
        text_at(SCREEN_W - 38 - text_w(0.9f, "x") / 2, 492, C_NAME, 0.9f, "x");
        add_button(B_CANCEL, SCREEN_W - 56, 472, 44, 30);
        struct { ButtonId id; const char *label; unsigned color; } chips[5];
        int n = 0;
        if (access.send) {
            chips[n].id = B_PING;
            chips[n].label = pick_ping ? "@ ON" : "@ OFF";
            chips[n++].color = pick_ping ? C_NAME : C_DIM;
        }
        if (has_invite) {
            chips[n].id = B_INVITE;
            chips[n].label = "Join";
            chips[n++].color = RGBA8(35, 165, 90, 255);
        }
        if (editable) {
            chips[n].id = B_EDIT;
            chips[n].label = "Edit";
            chips[n++].color = C_NAME;
        }
        if (deletable) {
            chips[n].id = B_DELETE;
            chips[n].label = "Delete";
            chips[n++].color = C_NEW;
        }
        if (has_image) {
            chips[n].id = B_VIEW;
            chips[n].label = "View";
            chips[n++].color = C_LINK;
        }
        int right = SCREEN_W - 60;
        for (int i = 0; i < n; i++) {
            int w = text_w(0.85f, chips[i].label) + 24;
            text_at(right - w + 12, 492, chips[i].color, 0.85f, chips[i].label);
            add_button(chips[i].id, right - w, 472, w, 30);
            right -= w + 2;
        }
    }
    fill_round(12, 502, SCREEN_W - 24, 36, 8, C_INPUT);
    int tx = 30;
    if (access.send && access.attach && !*pick) {
        bool busy = net_upload_active();
        vita2d_draw_fill_circle(36, 520, 12, busy ? C_NEW : RGBA8(181, 186, 193, 255));
        const char *glyph = busy ? "x" : "+";
        text_at(36 - text_w(1.0f, glyph) / 2, 526, busy ? C_NAME : C_INPUT, 1.0f, glyph);
        add_button(B_FILE, 12, 502, 48, 36);
        tx = 58;
    }
    if (access.send) {
        char placeholder[NAME_LEN * 2 + 16];
        if (*pick)
            snprintf(placeholder, sizeof(placeholder), "Write your reply");
        else if (title[0] == '#' && title[1] == ' ')
            snprintf(placeholder, sizeof(placeholder), "Message #%s", title + 2);
        else
            snprintf(placeholder, sizeof(placeholder), "Message %s", title);
        text_at(tx, 526, C_DIM, 1.0f, placeholder);
        add_button(B_WRITE, tx - 4, 502, SCREEN_W - tx - 8, 36);
    } else {
        text_at(30, 526, C_MUTED, 0.95f, access.timed_out ?
                "You are timed out and cannot send messages." :
                "No permission to send messages here.");
    }
    char keys[200] = "";
    if (*pick) {
        if (access.send)
            strcat(keys, "X reply    SQUARE ping    ");
        if (has_image)
            strcat(keys, "TRIANGLE view    ");
        else if (has_invite)
            strcat(keys, "TRIANGLE join    ");
        if (editable)
            strcat(keys, "R edit    ");
        if (deletable)
            strcat(keys, "SELECT delete    ");
        strcat(keys, "O cancel");
    } else {
        strcat(keys, "X select");
        if (access.send)
            strcat(keys, "    TRIANGLE write");
        if (access.attach)
            strcat(keys, "    SELECT file");
    }
    text_at(SCREEN_W - 24 - text_w(0.7f, keys), 525, C_MUTED, 0.7f, keys);
}

static bool picture_message(const char *id, const Message **out)
{
    int i = find_message_index(id);
    if (i < 0)
        return false;
    *out = &g_model.messages[i];
    return (*out)->image_url && (*out)->image_src;
}

/* Caller holds g_lock. */
static void draw_viewer(void)
{
    const Message *m;
    if (!picture_message(viewing, &m)) {
        viewing[0] = '\0';         /* deleted, or its picture is not shown */
        return;
    }
    char url[IMG_URL_LEN];
    snprintf(url, sizeof(url), "%s%cwidth=%d&height=%d&format=png", m->image_src,
             strchr(m->image_src, '?') ? '&' : '?', SCREEN_W, 544);
    vita2d_draw_rectangle(0, 0, SCREEN_W, 544, RGBA8(0, 0, 0, 255));
    bool failed;
    vita2d_texture *t = picture(url, SCREEN_W, 544, false, &failed);
    if (t) {
        float w = (float)vita2d_texture_get_width(t), h = (float)vita2d_texture_get_height(t);
        float scale = SCREEN_W / w < 544 / h ? SCREEN_W / w : 544 / h;
        if (scale > 4.0f)
            scale = 4.0f;
        vita2d_draw_texture_scale(t, (SCREEN_W - w * scale) / 2, (544 - h * scale) / 2, scale, scale);
    } else {
        const char *msg = failed ? "Image unavailable" : "Loading...";
        text_at((SCREEN_W - text_w(1.1f, msg)) / 2, 280, C_DIM, 1.1f, msg);
    }
    char saved[260];
    save_status(saved, sizeof(saved));
    if (*saved) {
        int w = text_w(0.9f, saved);
        fill_round((SCREEN_W - w) / 2 - 14, 446, w + 28, 30, 15, RGBA8(0, 0, 0, 200));
        text_at((SCREEN_W - w) / 2, 467, C_NAME, 0.9f, saved);
    }
    if (!viewer_bars)
        return;
    vita2d_draw_rectangle(0, 0, SCREEN_W, 52, RGBA8(0, 0, 0, 170));
    text_at(18, 36, C_NAME, 1.4f, "<");
    char name[NAME_LEN + 70];
    snprintf(name, sizeof(name), "%s - %s", m->author, *m->image_name ? m->image_name : "picture");
    text_at(56, 34, C_NAME, 1.0f, name);
    vita2d_draw_rectangle(0, 492, SCREEN_W, 52, RGBA8(0, 0, 0, 170));
    text_at(16, 524, C_DIM, 0.8f, "SQUARE save    TRIANGLE hide bars    O close");
    fill_round(V_SAVE_X, V_BTN_Y, V_SAVE_W, 40, 8, C_ACCENT);
    const char *save = save_active() ? "Saving..." : "Save";
    text_at(V_SAVE_X + (V_SAVE_W - text_w(1.0f, save)) / 2, V_BTN_Y + 27, C_NAME, 1.0f, save);
    fill_round(V_CLOSE_X, V_BTN_Y, V_CLOSE_W, 40, 8, C_SELECT);
    text_at(V_CLOSE_X + (V_CLOSE_W - text_w(1.0f, "Close")) / 2, V_BTN_Y + 27, C_NAME, 1.0f, "Close");
}

/* Caller holds g_lock. */
static void draw_delete(void)
{
    int at = find_message_index(del_msg);
    if (at < 0) {
        del_msg[0] = '\0';
        return;
    }
    const Message *m = &g_model.messages[at];
    vita2d_draw_rectangle(0, 0, SCREEN_W, 544, RGBA8(0, 0, 0, 170));
    fill_round(D_X, D_Y, D_W, D_H, 12, C_SIDE);
    text_at(D_X + 24, D_Y + 46, C_NAME, 1.2f, "Delete Message");
    text_at(D_X + 24, D_Y + 76, C_DIM, 0.9f, "Are you sure you want to delete this message?");
    fill_round(D_X + 24, D_Y + 92, D_W - 48, 44, 8, C_RAIL);
    char preview[64], line[NAME_LEN + 80];
    snprintf(preview, sizeof(preview), "%s", "");
    if (m->content) {
        utf8_copy(preview, 48, m->content);
        for (char *c = preview; *c; c++)
            if (*c == '\n')
                *c = ' ';
    }
    char who[28];
    utf8_copy(who, sizeof(who), m->author);
    snprintf(line, sizeof(line), "%s: %s", who, *preview ? preview : "(picture)");
    text_at(D_X + 38, D_Y + 120, C_TEXT, 0.9f, line);
    fill_round(D_BTN_CANCEL_X, D_BTN_Y, D_BTN_W, 44, 8, C_SELECT);
    text_at(D_BTN_CANCEL_X + (D_BTN_W - text_w(1.0f, "Cancel")) / 2, D_BTN_Y + 29, C_NAME, 1.0f, "Cancel");
    fill_round(D_BTN_DELETE_X, D_BTN_Y, D_BTN_W, 44, 8, C_NEW);
    text_at(D_BTN_DELETE_X + (D_BTN_W - text_w(1.0f, "Delete")) / 2, D_BTN_Y + 29, C_NAME, 1.0f, "Delete");
    text_at(D_X + 24, D_Y + D_H - 14, C_MUTED, 0.75f, "X delete    O cancel");
}

/* The card for an invite. */
static void draw_invite(void)
{
    InviteInfo iv;
    net_invite_get(&iv);
    if (iv.state == INVITE_NONE) {
        invite_open = false;
        return;
    }
    const unsigned green = RGBA8(35, 165, 90, 255);
    vita2d_draw_rectangle(0, 0, SCREEN_W, 544, RGBA8(0, 0, 0, 170));
    fill_round(D_X, D_Y, D_W, D_H, 12, C_SIDE);
    if (iv.state == INVITE_LOADING) {
        text_at(D_X + (D_W - text_w(1.0f, "Looking up the invite...")) / 2, D_Y + 130, C_DIM, 1.0f,
                "Looking up the invite...");
        text_at(D_X + 24, D_Y + D_H - 14, C_MUTED, 0.75f, "O cancel");
        return;
    }
    if (iv.state == INVITE_ERROR) {
        text_at(D_X + 24, D_Y + 46, C_NAME, 1.2f, "Invite");
        text_at(D_X + 24, D_Y + 96, C_NEW, 1.0f, iv.error);
        fill_round(D_BTN_DELETE_X, D_BTN_Y, D_BTN_W, 44, 8, C_SELECT);
        text_at(D_BTN_DELETE_X + (D_BTN_W - text_w(1.0f, "Close")) / 2, D_BTN_Y + 29, C_NAME, 1.0f, "Close");
        text_at(D_X + 24, D_Y + D_H - 14, C_MUTED, 0.75f, "X or O close");
        return;
    }
    char name[32], line[96];
    utf8_copy(name, sizeof(name), iv.name);
    text_at(D_X + 24, D_Y + 36, C_DIM, 0.85f, iv.state == INVITE_JOINED ? "You joined" :
            iv.group ? "You have been invited to a group chat" : "You have been invited to join");
    badge("icons", iv.icon, iv.guild_id, iv.name, D_X + 24, D_Y + 52, 64);
    text_at(D_X + 104, D_Y + 88, C_NAME, 1.2f, name);
    if (iv.group)
        snprintf(line, sizeof(line), "%d people", iv.members);
    else
        snprintf(line, sizeof(line), "%d members    %d online", iv.members, iv.online);
    text_at(D_X + 104, D_Y + 112, C_DIM, 0.9f, line);
    if (!iv.group && *iv.channel) {
        char chan[NAME_LEN + 4];
        snprintf(chan, sizeof(chan), "#%s", iv.channel);
        text_at(D_X + 104, D_Y + 134, C_MUTED, 0.85f, chan);
    }
    if (iv.state == INVITE_READY) {
        fill_round(D_BTN_CANCEL_X, D_BTN_Y, D_BTN_W, 44, 8, C_SELECT);
        text_at(D_BTN_CANCEL_X + (D_BTN_W - text_w(1.0f, "Cancel")) / 2, D_BTN_Y + 29, C_NAME, 1.0f, "Cancel");
        fill_round(D_BTN_DELETE_X, D_BTN_Y, D_BTN_W, 44, 8, green);
        text_at(D_BTN_DELETE_X + (D_BTN_W - text_w(1.0f, "Join")) / 2, D_BTN_Y + 29, C_NAME, 1.0f, "Join");
        text_at(D_X + 24, D_Y + D_H - 14, C_MUTED, 0.75f, "X join    O cancel");
    } else if (iv.state == INVITE_JOINING) {
        text_at(D_BTN_CANCEL_X, D_BTN_Y + 29, C_DIM, 1.0f, "Joining...");
    } else {
        fill_round(D_BTN_DELETE_X, D_BTN_Y, D_BTN_W, 44, 8, C_ACCENT);
        text_at(D_BTN_DELETE_X + (D_BTN_W - text_w(1.0f, "Done")) / 2, D_BTN_Y + 29, C_NAME, 1.0f, "Done");
        text_at(D_X + 24, D_Y + D_H - 14, C_MUTED, 0.75f, "X or O close");
    }
}

static void draw_online(const NetInfo *ni)
{
    pthread_mutex_lock(&g_lock);
    char upload[128];
    net_upload_status(upload, sizeof(upload));
    const char *status = ni->state != NET_ONLINE ? "Reconnecting..."
                         : *upload ? upload : ni->status;
    char saved[260];
    save_status(saved, sizeof(saved));
    if (*saved)
        status = saved;
    if (*viewing) {
        draw_viewer();
    } else {
        if (view == VIEW_CHAT)
            draw_chat(status);
        else
            draw_home(status);
        if (*del_msg)
            draw_delete();
        if (invite_open)
            draw_invite();
        if (status_open)
            draw_status_menu();
    }
    pthread_mutex_unlock(&g_lock);
}

/* Newest at the bottom; long lines run onto a second or third row. */
static void draw_debug(const NetInfo *ni)
{
    static const char *states[] = {"connecting", "sign-in", "sign-in failed", "online"};
    char head[256], line[DEBUG_WIDTH];
    snprintf(head, sizeof(head), "Debug log - state: %s", states[ni->state]);
    int y = FOOT - 6;
    for (int back = debug_scroll; y > 56 && net_debug_line(back, line, sizeof(line)); back++) {
        const int per_row = 90;
        int len = (int)strlen(line);
        int rows = len ? (len + per_row - 1) / per_row : 1;
        for (int r = rows - 1; r >= 0 && y > 56; r--, y -= 19) {
            char part[100];
            snprintf(part, sizeof(part), "%.*s", per_row, line + r * per_row);
            vita2d_pgf_draw_text(font, 12, y, r ? C_DIM : C_TEXT, 0.8f, part);
        }
    }
    draw_frame(head, "UP/DOWN scroll    L+R or O close    START quit", "");
}

static void draw(const NetInfo *ni)
{
    img_frame();
    uploads_left = 2;
    if (debug_open) {
        draw_debug(ni);
        return;
    }
    if (attach_active()) {
        attach_draw();
    } else if (ni->state == NET_LOGIN) {
        draw_frame("Sign in to Fluxer", "L+R debug    START quit", "");
        fill_round(60, 62, 840, 424, 12, C_SIDE);
        text_at(90, 110, C_NAME, 1.0f, "1. On a phone or computer, open this address:");
        text_at(120, 152, C_LINK, 1.0f, ni->login_url);
        text_at(90, 210, C_NAME, 1.0f, "2. Sign in if asked, then enter this code:");
        fill_round(120, 228, 380, 92, 10, C_RAIL);
        text_at(144, 296, C_NAME, 2.5f, ni->login_code);
        text_at(90, 372, C_PING, 1.0f, "Only approve this if you are the one holding this Vita.");
        text_at(90, 430, C_DIM, 1.0f, ni->status);
    } else if (ni->state == NET_LOGIN_FAILED) {
        draw_frame("Sign in to Fluxer", "X get a new code    L+R debug    START quit", "");
        fill_round(60, 200, 840, 120, 12, C_SIDE);
        text_at(90, 270, C_NAME, 1.0f, ni->status);
    } else {
        pthread_mutex_lock(&g_lock);
        bool have_data = g_model.guild_count > 1 || g_model.guilds[0].count > 0;
        pthread_mutex_unlock(&g_lock);
        if (ni->state == NET_ONLINE || have_data) {
            draw_online(ni);
        } else {
            draw_frame("FluxVita 2.4", "L+R debug    START quit", "");
            text_at(60, 260, C_NAME, 1.0f, ni->status);
        }
    }
}

/* ---------- on-screen keyboard ---------- */

static SceWChar16 ime_title[32];
static SceWChar16 ime_initial[INPUT_MAX + 1];
static SceWChar16 ime_input[INPUT_MAX + 1];
static bool ime_open;
typedef enum { KB_MESSAGE, KB_CAPTION, KB_REPLY, KB_EDIT, KB_INVITE, KB_STATUS } KeyboardMode;
static KeyboardMode ime_mode;
static char ime_reply_to[ID_LEN];
static bool ime_reply_ping;
static char ime_edit_id[ID_LEN];
static char ime_edit_text[INPUT_MAX * 4 + 8];   /* what the message said before */
static unsigned long long typing_sent;          /* when we last said we were typing */

static void ascii_to_utf16(SceWChar16 *out, const char *in)
{
    while ((*out++ = (unsigned char)*in++))
        ;
}

static void utf8_to_utf16(const char *in, SceWChar16 *out, size_t count)
{
    size_t n = 0;
    while (*in && n + 2 < count) {
        unsigned char c = (unsigned char)*in++;
        unsigned cp = c;
        int more = c >= 0xF0 ? 3 : c >= 0xE0 ? 2 : c >= 0xC0 ? 1 : 0;
        if (more)
            cp = c & (0x3F >> more);
        for (; more && ((unsigned char)*in & 0xC0) == 0x80; more--)
            cp = (cp << 6) | ((unsigned char)*in++ & 0x3F);
        if (cp >= 0x10000) {
            cp -= 0x10000;
            out[n++] = (SceWChar16)(0xD800 + (cp >> 10));
            out[n++] = (SceWChar16)(0xDC00 + (cp & 0x3FF));
        } else {
            out[n++] = (SceWChar16)cp;
        }
    }
    out[n] = 0;
}

static void utf16_to_utf8(const SceWChar16 *in, char *out, size_t size)
{
    size_t n = 0;
    while (*in && n + 5 < size) {
        unsigned c = *in++;
        if (c >= 0xD800 && c < 0xDC00 && *in >= 0xDC00 && *in < 0xE000)
            c = 0x10000 + ((c - 0xD800) << 10) + (*in++ - 0xDC00);
        if (c < 0x80) {
            out[n++] = (char)c;
        } else if (c < 0x800) {
            out[n++] = (char)(0xC0 | c >> 6);
            out[n++] = (char)(0x80 | (c & 0x3F));
        } else if (c < 0x10000) {
            out[n++] = (char)(0xE0 | c >> 12);
            out[n++] = (char)(0x80 | ((c >> 6) & 0x3F));
            out[n++] = (char)(0x80 | (c & 0x3F));
        } else {
            out[n++] = (char)(0xF0 | c >> 18);
            out[n++] = (char)(0x80 | ((c >> 12) & 0x3F));
            out[n++] = (char)(0x80 | ((c >> 6) & 0x3F));
            out[n++] = (char)(0x80 | (c & 0x3F));
        }
    }
    out[n] = '\0';
}

/* Our current status letter, for changing only the text. */
static char status_letter(void)
{
    pthread_mutex_lock(&g_lock);
    char c = model_self_status(NULL, 0);
    pthread_mutex_unlock(&g_lock);
    return c;
}

static void keyboard_open(KeyboardMode mode)
{
    SceImeDialogParam p;
    sceImeDialogParamInit(&p);
    ime_mode = mode;
    ascii_to_utf16(ime_title, mode == KB_CAPTION ? "Caption" : mode == KB_REPLY ? "Reply"
                                                 : mode == KB_EDIT ? "Edit message"
                                                 : mode == KB_INVITE ? "Invite link or code"
                                                 : mode == KB_STATUS ? "Status text" : "Message");
    memset(ime_input, 0, sizeof(ime_input));
    memset(ime_initial, 0, sizeof(ime_initial));
    if (mode == KB_EDIT || mode == KB_STATUS)
        utf8_to_utf16(ime_edit_text, ime_initial, INPUT_MAX);
    if (mode == KB_MESSAGE || mode == KB_REPLY) {
        net_typing();
        typing_sent = sceKernelGetProcessTimeWide();
    }
    p.type = SCE_IME_TYPE_DEFAULT;
    p.title = ime_title;
    p.maxTextLength = mode == KB_STATUS ? 128 : INPUT_MAX;
    p.initialText = ime_initial;
    p.inputTextBuffer = ime_input;
    ime_open = sceImeDialogInit(&p) >= 0;
}

static void keyboard_poll(void)
{
    if (sceImeDialogGetStatus() != SCE_COMMON_DIALOG_STATUS_FINISHED)
        return;
    SceImeDialogResult result;
    memset(&result, 0, sizeof(result));
    sceImeDialogGetResult(&result);
    if (result.button == SCE_IME_DIALOG_BUTTON_ENTER) {
        static char out[INPUT_MAX * 4 + 8];
        utf16_to_utf8(ime_input, out, sizeof(out));
        if (ime_mode == KB_CAPTION) {
            if (attach_send(out) == ATTACH_SENT)
                scroll = 0;
        } else if (ime_mode == KB_REPLY) {
            if (*out && net_send_reply(out, ime_reply_to, ime_reply_ping)) {
                scroll = 0;
                pick[0] = '\0';
            }
        } else if (ime_mode == KB_STATUS) {
            net_set_status(status_letter(), out);
        } else if (ime_mode == KB_INVITE) {
            char code[48];
            if (model_find_invite(out, true, code, sizeof(code))) {
                net_invite_open(code);
                invite_open = true;
            }
        } else if (ime_mode == KB_EDIT) {
            char channel[ID_LEN];
            pthread_mutex_lock(&g_lock);
            snprintf(channel, sizeof(channel), "%s", g_model.open_channel);
            pthread_mutex_unlock(&g_lock);
            if (*out && strcmp(out, ime_edit_text) != 0)
                net_edit_message(channel, ime_edit_id, out);
        } else if (*out && net_send_message(out)) {
            scroll = 0;
        }
    }
    sceImeDialogTerm();
    ime_open = false;
}

static void status_choose(int i)
{
    static const char letters[4] = {'o', 'i', 'd', 'x'};
    char text[130];
    pthread_mutex_lock(&g_lock);
    char cur = model_self_status(text, sizeof(text));
    pthread_mutex_unlock(&g_lock);
    if (i < 4) {
        net_set_status(letters[i], text);
        status_open = false;
    } else if (i == 4) {
        snprintf(ime_edit_text, sizeof(ime_edit_text), "%s", text);
        status_open = false;
        keyboard_open(KB_STATUS);
    } else {
        net_set_status(cur, "");
        status_open = false;
    }
}

/* ---------- input ---------- */

static void move_selection(int dir)
{
    pthread_mutex_lock(&g_lock);
    if (view == VIEW_GUILDS) {
        int n = g_model.guild_count;
        if (n)
            guild_sel = (guild_sel + dir + n) % n;
    } else if (view == VIEW_CHANNELS) {
        Guild *g = model_find_guild(open_guild);
        for (int i = 0; g && i < g->count; i++) {
            channel_sel = (channel_sel + dir + g->count) % g->count;
            if (g->channels[channel_sel].type != CH_CATEGORY) {
                strcpy(sel_channel, g->channels[channel_sel].id);
                break;
            }
        }
    } else {
        scroll -= dir;
    }
    pthread_mutex_unlock(&g_lock);
}

/* Moves the pick to the next or previous message, or picks the one at the
 * bottom of the screen if none is picked. Caller holds g_lock. */
static void pick_step(int dir)
{
    int i = *pick ? find_pick() : -1;
    if (i < 0) {
        int line = line_count - 1 - scroll;
        if (line >= line_count)
            line = line_count - 1;
        for (; line >= 0 && lines[line].index < 0; line--)
            ;
        if (line < 0)
            return;
        i = lines[line].index;
    } else {
        if (i + dir < 0)
            net_load_older();
        else if (i + dir < g_model.message_count)
            i += dir;
    }
    if (i >= 0 && i < g_model.message_count) {
        strcpy(pick, g_model.messages[i].id);
        reveal = true;
    }
}

static void view_picture(const char *id)
{
    pthread_mutex_lock(&g_lock);
    const Message *m;
    if (picture_message(id, &m)) {
        strcpy(viewing, id);
        viewer_bars = true;
    }
    pthread_mutex_unlock(&g_lock);
}

static void view_picked(void)
{
    char id[ID_LEN];
    pthread_mutex_lock(&g_lock);
    snprintf(id, sizeof(id), "%s", pick);
    pthread_mutex_unlock(&g_lock);
    if (*id)
        view_picture(id);
}

static void save_picture(void)
{
    char url[IMG_URL_LEN], name[64] = "";
    pthread_mutex_lock(&g_lock);
    const Message *m;
    bool ok = picture_message(viewing, &m) && strlen(m->image_src) < sizeof(url);
    if (ok) {
        strcpy(url, m->image_src);
        strcpy(name, m->image_name);
    }
    pthread_mutex_unlock(&g_lock);
    if (ok)
        save_start(url, SAVE_DIR, name);
}

/* Asks "delete this message?" about the picked one, if we may. */
static void ask_delete(void)
{
    pthread_mutex_lock(&g_lock);
    int i = *pick ? find_pick() : -1;
    if (i >= 0 && (g_model.messages[i].mine || model_open_access().manage))
        strcpy(del_msg, pick);
    pthread_mutex_unlock(&g_lock);
}

static void delete_now(void)
{
    char channel[ID_LEN], id[ID_LEN];
    pthread_mutex_lock(&g_lock);
    snprintf(channel, sizeof(channel), "%s", g_model.open_channel);
    snprintf(id, sizeof(id), "%s", del_msg);
    bool allowed = false;
    int i = find_message_index(id);
    if (i >= 0)
        allowed = g_model.messages[i].mine || model_open_access().manage;
    pthread_mutex_unlock(&g_lock);
    del_msg[0] = '\0';
    if (allowed)
        net_delete_message(channel, id);
}

static void open_invite_of_pick(void)
{
    char code[48] = "";
    pthread_mutex_lock(&g_lock);
    int i = *pick ? find_pick() : -1;
    if (i >= 0)
        snprintf(code, sizeof(code), "%s", g_model.messages[i].invite);
    pthread_mutex_unlock(&g_lock);
    if (*code) {
        net_invite_open(code);
        invite_open = true;
    }
}

/* Closes the card. After joining, the new community is the one selected. */
static void close_invite(void)
{
    InviteInfo iv;
    net_invite_get(&iv);
    if (iv.state == INVITE_JOINED && *iv.guild_id) {
        pthread_mutex_lock(&g_lock);
        for (int i = 0; i < g_model.guild_count; i++)
            if (!strcmp(g_model.guilds[i].id, iv.guild_id) && view == VIEW_GUILDS)
                guild_sel = i;
        pthread_mutex_unlock(&g_lock);
    }
    net_invite_close();
    invite_open = false;
}

static void invite_answer(bool yes)
{
    InviteInfo iv;
    net_invite_get(&iv);
    if (yes && iv.state == INVITE_READY)
        net_invite_join();
    else if (yes && (iv.state == INVITE_JOINED || iv.state == INVITE_ERROR))
        close_invite();
    else if (!yes)
        close_invite();
}

/* Edits the picked message if it is ours. */
static void pick_edit(void)
{
    bool ok = false;
    pthread_mutex_lock(&g_lock);
    int i = *pick ? find_pick() : -1;
    if (i >= 0 && g_model.messages[i].mine && g_model.messages[i].raw) {
        snprintf(ime_edit_text, sizeof(ime_edit_text), "%s", g_model.messages[i].raw);
        strcpy(ime_edit_id, pick);
        ok = true;
    }
    pthread_mutex_unlock(&g_lock);
    if (ok) {
        pick[0] = '\0';
        keyboard_open(KB_EDIT);
    }
}

/* Triangle on a picked message: its picture, or else its invite. */
static void view_or_join(void)
{
    bool image = false;
    pthread_mutex_lock(&g_lock);
    int i = *pick ? find_pick() : -1;
    if (i >= 0)
        image = g_model.messages[i].image_url && g_model.messages[i].image_src;
    pthread_mutex_unlock(&g_lock);
    if (image)
        view_picked();
    else
        open_invite_of_pick();
}

static void pick_reply(void)
{
    pthread_mutex_lock(&g_lock);
    int i = *pick && model_open_access().send ? find_pick() : -1;
    if (i >= 0) {
        strcpy(ime_reply_to, pick);
        ime_reply_ping = pick_ping;
    }
    pthread_mutex_unlock(&g_lock);
    if (i >= 0)
        keyboard_open(KB_REPLY);
}

static void go_back(void)
{
    if (view > VIEW_GUILDS) {
        if (view == VIEW_CHAT) {
            net_close_channel();
            pick[0] = '\0';
        }
        view--;
    }
}

/* Caller holds g_lock. */
static void open_guild_at(int index)
{
    if (index < 0 || index >= g_model.guild_count)
        return;
    guild_sel = index;
    strcpy(open_guild, g_model.guilds[index].id);
    channel_sel = 0;
    sel_channel[0] = '\0';
    view = VIEW_CHANNELS;
}

static void confirm(void)
{
    char channel[ID_LEN] = "";
    pthread_mutex_lock(&g_lock);
    if (view == VIEW_GUILDS && guild_sel < g_model.guild_count) {
        open_guild_at(guild_sel);
    } else if (view == VIEW_CHANNELS) {
        Guild *g = model_find_guild(open_guild);
        if (g && channel_sel < g->count && g->channels[channel_sel].type != CH_CATEGORY) {
            strcpy(channel, g->channels[channel_sel].id);
            snprintf(title, sizeof(title), "%s%s", *g->id ? "# " : "", g->channels[channel_sel].name);
        }
    }
    pthread_mutex_unlock(&g_lock);
    if (*channel) {
        net_open_channel(open_guild, channel);
        scroll = 0;
        pick[0] = '\0';
        lines_version = (unsigned)-1;
        view = VIEW_CHAT;
    }
}

static void handle_input(const NetInfo *ni, unsigned pressed, unsigned cross, unsigned circle)
{
    if (ni->state == NET_LOGIN_FAILED) {
        if (pressed & cross)
            net_retry_login();
        view = VIEW_GUILDS;
        return;
    }
    if (ni->state == NET_LOGIN) {
        view = VIEW_GUILDS;
        return;
    }

    if (*viewing) {
        if (pressed & circle)
            viewing[0] = '\0';
        else if (pressed & SCE_CTRL_SQUARE)
            save_picture();
        else if (pressed & SCE_CTRL_TRIANGLE)
            viewer_bars = !viewer_bars;
        return;
    }
    if (*del_msg) {
        if (pressed & cross)
            delete_now();
        else if (pressed & circle)
            del_msg[0] = '\0';
        return;
    }

    if (invite_open) {
        if (pressed & cross)
            invite_answer(true);
        else if (pressed & circle)
            invite_answer(false);
        return;
    }

    if (status_open) {
        if (pressed & SCE_CTRL_UP)
            status_sel = (status_sel + SM_ROWS - 1) % SM_ROWS;
        else if (pressed & SCE_CTRL_DOWN)
            status_sel = (status_sel + 1) % SM_ROWS;
        else if (pressed & cross)
            status_choose(status_sel);
        else if (pressed & circle)
            status_open = false;
        return;
    }
    if (view != VIEW_CHAT && (pressed & SCE_CTRL_SQUARE)) {
        status_open = true;
        status_sel = 0;
        return;
    }
    bool picking = view == VIEW_CHAT && *pick;
    if (view != VIEW_CHAT && (pressed & SCE_CTRL_TRIANGLE)) {
        keyboard_open(KB_INVITE);
        return;
    }
    if (picking) {
        pthread_mutex_lock(&g_lock);
        if (pressed & SCE_CTRL_UP)
            pick_step(-1);
        if (pressed & SCE_CTRL_DOWN)
            pick_step(1);
        pthread_mutex_unlock(&g_lock);
    } else {
        if (pressed & SCE_CTRL_UP)
            move_selection(-1);
        if (pressed & SCE_CTRL_DOWN)
            move_selection(1);
    }
    if (view == VIEW_CHAT) {
        if (pressed & SCE_CTRL_LTRIGGER)
            scroll += ROWS - 1;
        if ((pressed & SCE_CTRL_RTRIGGER) && picking)
            pick_edit();
        else if (pressed & SCE_CTRL_RTRIGGER)
            scroll -= ROWS - 1;
        /* Within a screen of the top: fetch the page before. */
        if ((pressed & (SCE_CTRL_UP | SCE_CTRL_LTRIGGER)) && scroll >= line_count - 2 * ROWS)
            net_load_older();
        pthread_mutex_lock(&g_lock);
        Access access = model_open_access();
        pthread_mutex_unlock(&g_lock);
        if (pressed & SCE_CTRL_TRIANGLE) {
            if (picking)
                view_or_join();
            else if (access.send)
                keyboard_open(KB_MESSAGE);
        }
        if (pressed & SCE_CTRL_SQUARE) {
            if (picking)
                pick_ping = !pick_ping;
            else
                net_reload();
        }
        if (pressed & cross) {
            if (picking) {
                pick_reply();
            } else {
                pthread_mutex_lock(&g_lock);
                pick_step(0);
                pthread_mutex_unlock(&g_lock);
            }
        }
        if (pressed & SCE_CTRL_SELECT) {
            if (picking)
                ask_delete();
            else if (net_upload_active())
                net_cancel_upload();
            else if (ni->state == NET_ONLINE && access.attach)
                attach_open(font, title);
            return;
        }
    }
    if ((pressed & cross) && view != VIEW_CHAT)
        confirm();
    if (pressed & circle) {
        if (confirm_logout)
            confirm_logout = false;
        else if (picking)
            pick[0] = '\0';
        else
            go_back();
    }
    if ((pressed & SCE_CTRL_SELECT) && view == VIEW_GUILDS) {
        if (confirm_logout)
            net_logout();
        confirm_logout = !confirm_logout;
    }
}

/* ---------- touch ---------- */

/* Like move_selection, but stops at the ends. x is where the finger went down. */
static void drag_selection(int rows, int x)
{
    int dir = rows < 0 ? -1 : 1;
    pthread_mutex_lock(&g_lock);
    for (int n = rows < 0 ? -rows : rows; n > 0; n--) {
        if (view == VIEW_GUILDS) {
            if (guild_sel + dir >= 0 && guild_sel + dir < g_model.guild_count)
                guild_sel += dir;
        } else if (view == VIEW_CHANNELS && x >= RAIL_W) {
            Guild *g = model_find_guild(open_guild);
            for (int k = channel_sel + dir; g && k >= 0 && k < g->count; k += dir)
                if (g->channels[k].type != CH_CATEGORY) {
                    channel_sel = k;
                    strcpy(sel_channel, g->channels[k].id);
                    break;
                }
        }
    }
    pthread_mutex_unlock(&g_lock);
}

static void tap_home(int x, int y)
{
    bool open = false;
    if (y < 4 || y >= FOOT)
        return;
    pthread_mutex_lock(&g_lock);
    if (x < RAIL_W) {
        open_guild_at(first_row(guild_sel, g_model.guild_count, RAIL_ROWS) + (y - 4) / RAIL_ROW);
    } else if (y >= SIDE_TOP) {
        if (view == VIEW_GUILDS)
            open_guild_at(guild_sel);
        Guild *g = model_find_guild(open_guild);
        int at = g ? first_row(channel_sel, g->count, SIDE_ROWS) + (y - SIDE_TOP) / SIDE_ROW : -1;
        if (g && at >= 0 && at < g->count && g->channels[at].type != CH_CATEGORY) {
            channel_sel = at;
            strcpy(sel_channel, g->channels[at].id);
            open = true;
        }
    }
    pthread_mutex_unlock(&g_lock);
    if (open)
        confirm();
}

static void tap_chat(const NetInfo *ni, int x, int y)
{
    for (int i = 0; i < bar_count; i++) {
        if (x < bar[i].x || x >= bar[i].x + bar[i].w || y < bar[i].y || y >= bar[i].y + bar[i].h)
            continue;
        switch (bar[i].id) {
        case B_WRITE:
            if (*pick)
                pick_reply();
            else
                keyboard_open(KB_MESSAGE);
            break;
        case B_FILE:
            if (net_upload_active())
                net_cancel_upload();
            else if (ni->state == NET_ONLINE)
                attach_open(font, title);
            break;
        case B_PING:
            pick_ping = !pick_ping;
            break;
        case B_CANCEL:
            pick[0] = '\0';
            break;
        case B_VIEW:
            view_picked();
            break;
        case B_DELETE:
            ask_delete();
            break;
        case B_EDIT:
            pick_edit();
            break;
        case B_INVITE:
            open_invite_of_pick();
            break;
        }
        return;
    }
    if (y < TOP || y >= BOTTOM)
        return;
    pthread_mutex_lock(&g_lock);
    int max_scroll = line_count > ROWS ? line_count - ROWS : 0;
    int s = scroll > max_scroll ? max_scroll : scroll;
    int line = max_scroll - s + (y - TOP) / LINE_H;
    bool again = false;
    char show[ID_LEN] = "";
    if (line >= 0 && line < line_count && lines[line].index >= 0) {
        const char *id = lines[line].msg;
        if (lines[line].image_row >= 0)
            strcpy(show, id);                   /* touching a picture opens it */
        else {
            again = !strcmp(id, pick);
            if (!again)
                strcpy(pick, id);
        }
    } else {
        pick[0] = '\0';
    }
    pthread_mutex_unlock(&g_lock);
    if (*show)
        view_picture(show);
    else if (again)
        pick_reply();
}

static void handle_touch(const NetInfo *ni, Gesture g)
{
    static int carry;
    if (ni->state == NET_LOGIN || ni->state == NET_LOGIN_FAILED)
        return;
    if (*viewing) {
        if (g.kind == GESTURE_TAP) {
            bool in_row = g.y >= V_BTN_Y - 4 && g.y < V_BTN_Y + 44;
            if (viewer_bars && in_row && g.x >= V_SAVE_X && g.x < V_SAVE_X + V_SAVE_W)
                save_picture();
            else if (viewer_bars && ((in_row && g.x >= V_CLOSE_X) || (g.y < 52 && g.x < 160)))
                viewing[0] = '\0';
            else
                viewer_bars = !viewer_bars;
        }
        return;
    }
    if (*del_msg) {
        if (g.kind == GESTURE_TAP && g.y >= D_BTN_Y && g.y < D_BTN_Y + 44) {
            if (g.x >= D_BTN_DELETE_X && g.x < D_BTN_DELETE_X + D_BTN_W)
                delete_now();
            else if (g.x >= D_BTN_CANCEL_X && g.x < D_BTN_CANCEL_X + D_BTN_W)
                del_msg[0] = '\0';
        }
        return;
    }
    if (invite_open) {
        if (g.kind == GESTURE_TAP && g.y >= D_BTN_Y && g.y < D_BTN_Y + 44) {
            if (g.x >= D_BTN_DELETE_X && g.x < D_BTN_DELETE_X + D_BTN_W)
                invite_answer(true);
            else if (g.x >= D_BTN_CANCEL_X && g.x < D_BTN_CANCEL_X + D_BTN_W)
                invite_answer(false);
        }
        return;
    }
    if (status_open) {
        if (g.kind == GESTURE_TAP) {
            int row = (g.y - SM_TOP) / SM_ROW;
            if (g.x >= SM_X && g.x < SM_X + SM_W && g.y >= SM_TOP && row < SM_ROWS)
                status_choose(row);
            else if (g.x < SM_X || g.x >= SM_X + SM_W || g.y < SM_Y || g.y > SM_TOP + SM_ROWS * SM_ROW + 40)
                status_open = false;
        }
        return;
    }
    if (g.kind == GESTURE_TAP && view != VIEW_CHAT && status_w && g.y >= 4 && g.y < 40 &&
        g.x >= status_x && g.x < status_x + status_w) {
        status_open = true;
        status_sel = 0;
        return;
    }
    if (g.kind == GESTURE_TAP && view != VIEW_CHAT && join_w && g.y >= 4 && g.y < 40 &&
        g.x >= join_x && g.x < join_x + join_w) {
        keyboard_open(KB_INVITE);
        return;
    }
    if (g.kind == GESTURE_TAP) {
        carry = 0;
        if (g.y < HEAD_H) {                 /* the heading goes back */
            if (confirm_logout)
                confirm_logout = false;
            else if (view == VIEW_CHAT && *pick)
                pick[0] = '\0';
            else
                go_back();
        } else if (view == VIEW_CHAT) {
            tap_chat(ni, g.x, g.y);
        } else {
            tap_home(g.x, g.y);
        }
    } else if (g.kind == GESTURE_DRAG) {
        int unit = view == VIEW_CHAT ? LINE_H
                   : (view == VIEW_GUILDS || g.x < RAIL_W) ? RAIL_ROW : SIDE_ROW;
        carry += g.dy;
        int rows = carry / unit;
        carry -= rows * unit;
        if (!rows)
            return;
        if (view == VIEW_CHAT) {
            scroll += rows;             /* the content follows the finger */
            if (scroll >= line_count - 2 * ROWS)
                net_load_older();
        } else {
            drag_selection(-rows, g.x);
        }
    }
}

/* ---------- startup ---------- */

/* OpenSSL before 1.1 is only thread safe if the app supplies the locks. */
#if OPENSSL_VERSION_NUMBER < 0x10100000L
static pthread_mutex_t *tls_locks;

static void tls_lock(int mode, int n, const char *file, int line)
{
    (void)file; (void)line;
    if (mode & CRYPTO_LOCK)
        pthread_mutex_lock(&tls_locks[n]);
    else
        pthread_mutex_unlock(&tls_locks[n]);
}

static void tls_thread_id(CRYPTO_THREADID *id)
{
    CRYPTO_THREADID_set_numeric(id, (unsigned long)sceKernelGetThreadId());
}

static void tls_threads_init(void)
{
    int n = CRYPTO_num_locks();
    tls_locks = malloc((size_t)n * sizeof(*tls_locks));
    if (!tls_locks)
        sceKernelExitProcess(1);
    for (int i = 0; i < n; i++)
        pthread_mutex_init(&tls_locks[i], NULL);
    CRYPTO_THREADID_set_callback(tls_thread_id);
    CRYPTO_set_locking_callback(tls_lock);
}
#else
static void tls_threads_init(void) {}
#endif

static char net_memory[1024 * 1024];

static void platform_init(void)
{
    sceSysmoduleLoadModule(SCE_SYSMODULE_NET);
    SceNetInitParam net = {net_memory, sizeof(net_memory), 0};
    sceNetInit(&net);
    sceNetCtlInit();

    SceAppUtilInitParam init;
    SceAppUtilBootParam boot;
    memset(&init, 0, sizeof(init));
    memset(&boot, 0, sizeof(boot));
    sceAppUtilInit(&init, &boot);

    SceCommonDialogConfigParam dialog;
    sceCommonDialogConfigParamInit(&dialog);
    sceAppUtilSystemParamGetInt(SCE_SYSTEM_PARAM_ID_LANG, (int *)&dialog.language);
    sceAppUtilSystemParamGetInt(SCE_SYSTEM_PARAM_ID_ENTER_BUTTON, (int *)&dialog.enterButtonAssign);
    sceCommonDialogSetConfigParam(&dialog);

    sceIoMkdir("ux0:data/fluxvita", 0777);
}

int main(void)
{
    platform_init();

    int enter = SCE_SYSTEM_PARAM_ENTER_BUTTON_CROSS;
    sceAppUtilSystemParamGetInt(SCE_SYSTEM_PARAM_ID_ENTER_BUTTON, &enter);
    /* Japanese consoles confirm with circle. */
    bool swapped = enter == SCE_SYSTEM_PARAM_ENTER_BUTTON_CIRCLE;
    unsigned cross = swapped ? SCE_CTRL_CIRCLE : SCE_CTRL_CROSS;
    unsigned circle = swapped ? SCE_CTRL_CROSS : SCE_CTRL_CIRCLE;

    int value;
    if (sceAppUtilSystemParamGetInt(SCE_SYSTEM_PARAM_ID_DATE_FORMAT, &value) >= 0)
        date_order = value;
    if (sceAppUtilSystemParamGetInt(SCE_SYSTEM_PARAM_ID_TIME_FORMAT, &value) >= 0)
        clock24 = value == SCE_SYSTEM_PARAM_TIME_FORMAT_24HR;

    vita2d_init();
    vita2d_set_clear_color(C_BG);
    font = vita2d_load_default_pgf();

    NetConfig config = {"ux0:data/fluxvita", "app0:assets/cacert.pem", false};
    tls_threads_init();
    if (net_start(&config) != 0)
        sceKernelExitProcess(1);
    /* After net_start, which initialises libcurl. */
    ImgConfig pictures = {config.ca_file, false, release_texture, net_log};
    img_start(&pictures);
    save_config(config.ca_file, false);

    unsigned previous = 0;
    int held = 0;
    GestureState finger = {0};
    sceTouchSetSamplingState(SCE_TOUCH_PORT_FRONT, SCE_TOUCH_SAMPLING_STATE_START);
    for (;;) {
        SceCtrlData pad;
        memset(&pad, 0, sizeof(pad));
        sceCtrlPeekBufferPositive(0, &pad, 1);
        unsigned pressed = pad.buttons & ~previous;
        /* Key repeat for the d-pad. */
        unsigned dpad = pad.buttons & (SCE_CTRL_UP | SCE_CTRL_DOWN);
        held = dpad && dpad == (previous & dpad) ? held + 1 : 0;
        if (held > 20 && held % 4 == 0)
            pressed |= dpad;
        previous = pad.buttons;

        NetInfo ni;
        net_get_info(&ni);

        SceTouchData touch;
        memset(&touch, 0, sizeof(touch));
        sceTouchPeek(SCE_TOUCH_PORT_FRONT, &touch, 1);
        bool blocked = ime_open || debug_open;
        /* The panel is 1920x1088, twice the screen. */
        Gesture gesture = gesture_update(&finger, touch.reportNum > 0 && !blocked,
                                         touch.report[0].x / 2, touch.report[0].y / 2);
        if (attach_active() && (ni.state == NET_LOGIN || ni.state == NET_LOGIN_FAILED))
            attach_close();

        if (ime_open) {
            if ((ime_mode == KB_MESSAGE || ime_mode == KB_REPLY) &&
                sceKernelGetProcessTimeWide() - typing_sent > 7000000ULL) {
                net_typing();                   /* it lasts about 8 seconds */
                typing_sent = sceKernelGetProcessTimeWide();
            }
            keyboard_poll();
        } else {
            if (pressed & SCE_CTRL_START)
                break;
            const unsigned both = SCE_CTRL_LTRIGGER | SCE_CTRL_RTRIGGER;
            bool chord = (pad.buttons & both) == both;
            if (chord && (pressed & both)) {
                debug_open = !debug_open;
                debug_scroll = 0;
            } else if (debug_open) {
                char line[DEBUG_WIDTH];
                if ((pressed & SCE_CTRL_UP) && net_debug_line(debug_scroll + 1, line, sizeof(line)))
                    debug_scroll++;
                if ((pressed & SCE_CTRL_DOWN) && debug_scroll > 0)
                    debug_scroll--;
                if (pressed & circle)
                    debug_open = false;
            } else if (!chord && attach_active()) {
                AttachResult result = attach_input(pressed, cross, circle);
                if (gesture.kind == GESTURE_TAP && result == ATTACH_NOTHING)
                    result = attach_tap(gesture.x, gesture.y);
                else if (gesture.kind == GESTURE_DRAG)
                    attach_drag(-gesture.dy / 24);
                if (result == ATTACH_WANT_CAPTION)
                    keyboard_open(KB_CAPTION);
                else if (result == ATTACH_SENT)
                    scroll = 0;
            } else if (!chord) {
                handle_input(&ni, pressed, cross, circle);
                if (gesture.kind != GESTURE_NONE && !attach_active() && !ime_open)
                    handle_touch(&ni, gesture);
            }
        }

        vita2d_start_drawing();
        vita2d_clear_screen();
        draw(&ni);
        net_set_reading(!debug_open && !attach_active() && ni.state == NET_ONLINE && view == VIEW_CHAT && scroll == 0);
        vita2d_end_drawing();
        vita2d_common_dialog_update();
        vita2d_swap_buffers();
        vita2d_wait_rendering_done();
        if (!debug_open)
            attach_update();
    }

    vita2d_wait_rendering_done();
    attach_close();
    save_stop();
    img_stop();
    net_stop();
    vita2d_fini();
    vita2d_free_pgf(font);
    sceKernelExitProcess(0);
    return 0;
}
