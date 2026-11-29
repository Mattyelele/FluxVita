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
#include <psp2/sysmodule.h>
#include <psp2/system_param.h>
#include <vita2d.h>
#include "net.h"

/* READY for a busy account is large, so ask for a roomy heap. */
unsigned int _newlib_heap_size_user = 128 * 1024 * 1024;

#define SCREEN_W 960
#define LINE_H 24
#define TOP 48
#define BOTTOM 512
#define ROWS ((BOTTOM - TOP) / LINE_H)
#define INPUT_MAX 1000

#define C_BG     RGBA8(24, 25, 32, 255)
#define C_BAR    RGBA8(40, 42, 54, 255)
#define C_SELECT RGBA8(70, 74, 110, 255)
#define C_TEXT   RGBA8(230, 230, 235, 255)
#define C_DIM    RGBA8(150, 152, 165, 255)
#define C_ACCENT RGBA8(150, 160, 255, 255)

enum { VIEW_GUILDS, VIEW_CHANNELS, VIEW_CHAT };

static vita2d_pgf *font;
static int view = VIEW_GUILDS;
static int guild_sel, channel_sel;
static char open_guild[ID_LEN];
static char sel_channel[ID_LEN];
static char title[NAME_LEN * 2];
static int scroll;              /* chat lines up from the newest */
static bool confirm_logout;

static void text(int x, int y, unsigned color, const char *s)
{
    vita2d_pgf_draw_text(font, x, y, color, 1.0f, s);
}

/* ---------- chat line wrapping ---------- */

typedef struct { char *s; unsigned color; } Line;
static Line *lines;
static int line_count, line_cap;
static unsigned lines_version = (unsigned)-1;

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
    if (copy)
        lines[line_count++] = (Line){copy, color};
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
    char buf[512];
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
        memcpy(buf, s, n);
        buf[n] = '\0';
        int cw = vita2d_pgf_text_width(font, 1.0f, buf);
        if (len && (w + cw > width || len + n >= sizeof(buf))) {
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
    int before = line_count;
    for (int i = 0; i < line_count; i++)
        free(lines[i].s);
    line_count = 0;
    const char *last_author = "";
    for (int i = 0; i < g_model.message_count; i++) {
        const Message *m = &g_model.messages[i];
        if (strcmp(m->author, last_author) != 0)
            add_line(m->author, strlen(m->author), C_ACCENT);
        last_author = m->author;
        if (m->content)
            wrap(m->content, SCREEN_W - 48, C_TEXT);
    }
    if (scroll > 0 && line_count > before && before > 0)
        scroll += line_count - before;  /* stay put while reading history */
    lines_version = g_model.msg_version;
}

/* ---------- drawing ---------- */

static void draw_frame(const char *heading, const char *hint, const char *status)
{
    vita2d_draw_rectangle(0, 0, SCREEN_W, 38, C_BAR);
    vita2d_draw_rectangle(0, BOTTOM, SCREEN_W, 544 - BOTTOM, C_BAR);
    text(16, 27, C_TEXT, heading);
    text(16, 535, C_DIM, hint);
    if (*status) {
        int w = vita2d_pgf_text_width(font, 1.0f, status);
        vita2d_draw_rectangle(SCREEN_W - w - 24, BOTTOM - 30, w + 24, 30, C_SELECT);
        text(SCREEN_W - w - 12, BOTTOM - 8, C_TEXT, status);
    }
}

static void list_row(int row, bool selected, unsigned color, const char *label)
{
    int y = TOP + row * LINE_H;
    if (selected)
        vita2d_draw_rectangle(8, y, SCREEN_W - 16, LINE_H, C_SELECT);
    text(20, y + 19, color, label);
}

static int first_row(int selected, int count)
{
    int first = selected - ROWS / 2;
    if (first > count - ROWS)
        first = count - ROWS;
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

static void draw_online(const NetInfo *ni)
{
    char label[NAME_LEN * 2];
    pthread_mutex_lock(&g_lock);
    const char *status = ni->state == NET_ONLINE ? ni->status : "Reconnecting...";

    Guild *g = view == VIEW_GUILDS ? NULL : model_find_guild(open_guild);
    if (view == VIEW_CHANNELS && !g)
        view = VIEW_GUILDS;

    if (view == VIEW_GUILDS) {
        draw_frame("Communities",
                   confirm_logout ? "Press SELECT again to sign out, O to cancel"
                                  : "X open    SELECT sign out    START quit",
                   status);
        if (guild_sel >= g_model.guild_count)
            guild_sel = g_model.guild_count - 1;
        if (guild_sel < 0)
            guild_sel = 0;
        int first = first_row(guild_sel, g_model.guild_count);
        for (int r = 0; r < ROWS && first + r < g_model.guild_count; r++) {
            const Guild *it = &g_model.guilds[first + r];
            bool unread = false;
            for (int i = 0; i < it->count; i++)
                unread |= it->channels[i].unread;
            snprintf(label, sizeof(label), "%s%s", unread ? "* " : "", it->name);
            list_row(r, first + r == guild_sel, unread ? C_ACCENT : C_TEXT, label);
        }
    } else if (view == VIEW_CHANNELS) {
        draw_frame(g->name, "X open    O back", status);
        fix_selection(g);
        int first = first_row(channel_sel, g->count);
        for (int r = 0; r < ROWS && first + r < g->count; r++) {
            const Channel *c = &g->channels[first + r];
            if (c->type == CH_CATEGORY) {
                list_row(r, false, C_DIM, c->name);
                continue;
            }
            snprintf(label, sizeof(label), "   %s%s%s", c->unread ? "* " : "",
                     *g->id ? "# " : "", c->name);
            list_row(r, first + r == channel_sel, c->unread ? C_ACCENT : C_TEXT, label);
        }
        if (!g->count)
            text(20, TOP + 19, C_DIM, "Nothing here yet");
    } else {
        rebuild_lines();
        int max_scroll = line_count > ROWS ? line_count - ROWS : 0;
        if (scroll > max_scroll)
            scroll = max_scroll;
        if (scroll < 0)
            scroll = 0;
        int first = max_scroll - scroll;
        for (int r = 0; r < ROWS && first + r < line_count; r++)
            text(lines[first + r].color == (unsigned)C_ACCENT ? 16 : 32, TOP + r * LINE_H + 19,
                 lines[first + r].color, lines[first + r].s);
        draw_frame(title, "TRIANGLE write    SQUARE reload    O back    UP/DOWN scroll", status);
    }
    pthread_mutex_unlock(&g_lock);
}

static void draw(const NetInfo *ni)
{
    if (ni->state == NET_LOGIN) {
        draw_frame("Sign in to Fluxer", "START quit", "");
        text(60, 120, C_TEXT, "1. On a phone or computer, open this address:");
        text(90, 160, C_ACCENT, ni->login_url);
        text(60, 220, C_TEXT, "2. Sign in if asked, then enter this code:");
        vita2d_pgf_draw_text(font, 90, 300, C_ACCENT, 2.5f, ni->login_code);
        text(60, 370, C_TEXT, "Only approve this if you are the one holding this Vita.");
        text(60, 430, C_DIM, ni->status);
    } else if (ni->state == NET_LOGIN_FAILED) {
        draw_frame("Sign in to Fluxer", "X get a new code    START quit", "");
        text(60, 260, C_TEXT, ni->status);
    } else {
        pthread_mutex_lock(&g_lock);
        bool have_data = g_model.guild_count > 1 || g_model.guilds[0].count > 0;
        pthread_mutex_unlock(&g_lock);
        if (ni->state == NET_ONLINE || have_data) {
            draw_online(ni);
        } else {
            draw_frame("FluxVita 1.0.1", "START quit", "");
            text(60, 260, C_TEXT, ni->status);
        }
    }
}

/* ---------- on-screen keyboard ---------- */

static SceWChar16 ime_title[32];
static SceWChar16 ime_initial[1];
static SceWChar16 ime_input[INPUT_MAX + 1];
static bool ime_open;

static void ascii_to_utf16(SceWChar16 *out, const char *in)
{
    while ((*out++ = (unsigned char)*in++))
        ;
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

static void keyboard_open(void)
{
    SceImeDialogParam p;
    sceImeDialogParamInit(&p);
    ascii_to_utf16(ime_title, "Message");
    memset(ime_input, 0, sizeof(ime_input));
    p.type = SCE_IME_TYPE_DEFAULT;
    p.title = ime_title;
    p.maxTextLength = INPUT_MAX;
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
        if (*out && net_send_message(out))
            scroll = 0;
    }
    sceImeDialogTerm();
    ime_open = false;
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

static void confirm(void)
{
    char channel[ID_LEN] = "";
    pthread_mutex_lock(&g_lock);
    if (view == VIEW_GUILDS && guild_sel < g_model.guild_count) {
        strcpy(open_guild, g_model.guilds[guild_sel].id);
        channel_sel = 0;
        sel_channel[0] = '\0';
        view = VIEW_CHANNELS;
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

    if (pressed & SCE_CTRL_UP)
        move_selection(-1);
    if (pressed & SCE_CTRL_DOWN)
        move_selection(1);
    if (view == VIEW_CHAT) {
        if (pressed & SCE_CTRL_LTRIGGER)
            scroll += ROWS - 1;
        if (pressed & SCE_CTRL_RTRIGGER)
            scroll -= ROWS - 1;
        if (pressed & SCE_CTRL_TRIANGLE)
            keyboard_open();
        if (pressed & SCE_CTRL_SQUARE)
            net_reload();
    }
    if (pressed & cross)
        confirm();
    if (pressed & circle) {
        if (confirm_logout)
            confirm_logout = false;
        else if (view > VIEW_GUILDS)
            view--;
    }
    if ((pressed & SCE_CTRL_SELECT) && view == VIEW_GUILDS) {
        if (confirm_logout)
            net_logout();
        confirm_logout = !confirm_logout;
    }
}

/* ---------- startup ---------- */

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

    vita2d_init();
    vita2d_set_clear_color(C_BG);
    font = vita2d_load_default_pgf();

    NetConfig config = {"ux0:data/fluxvita", "app0:assets/cacert.pem", false};
    if (net_start(&config) != 0)
        sceKernelExitProcess(1);

    unsigned previous = 0;
    int held = 0;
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

        if (ime_open) {
            keyboard_poll();
        } else {
            if (pressed & SCE_CTRL_START)
                break;
            handle_input(&ni, pressed, cross, circle);
        }

        vita2d_start_drawing();
        vita2d_clear_screen();
        draw(&ni);
        vita2d_end_drawing();
        vita2d_common_dialog_update();
        vita2d_swap_buffers();
        vita2d_wait_rendering_done();
    }

    net_stop();
    vita2d_fini();
    vita2d_free_pgf(font);
    sceKernelExitProcess(0);
    return 0;
}
