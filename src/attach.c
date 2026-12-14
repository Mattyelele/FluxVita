#include "attach.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <psp2/ctrl.h>
#include <psp2/io/stat.h>
#include "camera.h"
#include "net.h"
#include "photo.h"

#define MAX_FILES 400
#define PAGE 18                 /* rows on screen */
#define PREVIEW_W 928
#define PREVIEW_H 420
#define CAMERA_DIR "ux0:data/fluxvita/camera"
#define UPLOAD_DIR "ux0:data/fluxvita/upload"

#define C_BG     RGBA8(49, 51, 56, 255)
#define C_BAR    RGBA8(30, 31, 34, 255)
#define C_SELECT RGBA8(64, 66, 73, 255)
#define C_TEXT   RGBA8(219, 222, 225, 255)
#define C_DIM    RGBA8(148, 155, 164, 255)
#define C_ERROR  RGBA8(242, 63, 67, 255)

static const char *const roots[] = {"ux0:picture", "ux0:video", CAMERA_DIR, UPLOAD_DIR};

typedef enum { CLOSED, LIST, CAMERA, OPENING, PREVIEW } Screen;

static Screen screen;
static vita2d_pgf *font;
static char title[200], notice[120];
static PhotoFile *files;
static int file_count;
static int selected;            /* 0 is the camera row, then the files */
static int device = CAMERA_BACK;
static char chosen[PHOTO_PATH];
static vita2d_texture *preview;
static bool opening_shown;

static void say(int x, int y, unsigned color, const char *s)
{
    vita2d_pgf_draw_text(font, x, y, color, 1.0f, s);
}

static void drop_preview(void)
{
    if (preview) {
        vita2d_wait_rendering_done();
        vita2d_free_texture(preview);
        preview = NULL;
    }
}

static void find_files(void)
{
    if (!files)
        files = malloc(MAX_FILES * sizeof(*files));
    file_count = 0;
    sceIoMkdir(CAMERA_DIR, 0777);
    sceIoMkdir(UPLOAD_DIR, 0777);
    if (!files)
        return;
    for (size_t i = 0; i < sizeof(roots) / sizeof(*roots); i++) {
        int before = file_count;
        file_count = photo_scan(roots[i], files, file_count, MAX_FILES);
        char line[120];
        snprintf(line, sizeof(line), "files: %s added %d", roots[i], file_count - before);
        net_log(line);
    }
    photo_sort(files, file_count);
}

void attach_open(vita2d_pgf *f, const char *channel_title)
{
    font = f;
    snprintf(title, sizeof(title), "%s", channel_title);
    notice[0] = '\0';
    selected = 0;
    find_files();
    screen = LIST;
}

void attach_close(void)
{
    camera_stop();
    drop_preview();
    free(files);
    files = NULL;
    file_count = 0;
    screen = CLOSED;
}

bool attach_active(void) { return screen != CLOSED; }

static void open_camera(void)
{
    notice[0] = '\0';
    int rc = camera_start(device);
    if (rc < 0) {
        snprintf(notice, sizeof(notice), "Camera not available (0x%08X)", (unsigned)rc);
        net_log(notice);
        screen = LIST;
        return;
    }
    screen = CAMERA;
}

static void choose(const char *path)
{
    snprintf(chosen, sizeof(chosen), "%s", path);
    notice[0] = '\0';
    opening_shown = false;
    screen = OPENING;
}

static void take_photo(void)
{
    uint8_t *pixels = camera_snapshot();
    if (!pixels)
        return;
    char path[PHOTO_PATH], stamp[32];
    time_t now = time(NULL);
    struct tm *t = localtime(&now);
    if (!t || !strftime(stamp, sizeof(stamp), "%Y%m%d_%H%M%S", t))
        snprintf(stamp, sizeof(stamp), "%lu", (unsigned long)now);
    snprintf(path, sizeof(path), "%s/IMG_%s.jpg", CAMERA_DIR, stamp);
    bool saved = photo_save_jpeg(path, pixels, CAMERA_W, CAMERA_H);
    free(pixels);
    camera_stop();
    if (!saved) {
        snprintf(notice, sizeof(notice), "Could not save the photo");
        screen = LIST;
        return;
    }
    find_files();               /* so it is in the list on the way back */
    choose(path);
}

void attach_update(void)
{
    if (screen != OPENING || !opening_shown)
        return;
    screen = PREVIEW;
    drop_preview();
    if (photo_is_video(chosen))
        return;
    int w, h;
    uint8_t *pixels = photo_load(chosen, PREVIEW_W, PREVIEW_H, &w, &h);
    if (pixels)
        preview = vita2d_create_empty_texture(w, h);
    if (preview) {
        uint8_t *dst = vita2d_texture_get_datap(preview);
        unsigned stride = vita2d_texture_get_stride(preview);
        for (int y = 0; y < h; y++)
            memcpy(dst + y * stride, pixels + (size_t)y * w * 4, (size_t)w * 4);
    } else {
        snprintf(notice, sizeof(notice), "Could not show that picture");
    }
    free(pixels);
}

AttachResult attach_send(const char *caption)
{
    if (screen != PREVIEW)
        return ATTACH_NOTHING;
    if (net_upload_active()) {
        snprintf(notice, sizeof(notice), "Another upload is still going");
        return ATTACH_NOTHING;
    }
    Upload u;
    const char *error = photo_prepare(chosen, &u);
    if (!error && !net_send_file(caption, u.data, u.len, u.data ? "" : chosen, u.name, u.mime)) {
        free(u.data);
        error = "Could not start the upload";
    }
    if (error) {
        snprintf(notice, sizeof(notice), "%s", error);
        return ATTACH_NOTHING;
    }
    attach_close();
    return ATTACH_SENT;
}

/* ---------- touch ---------- */

typedef struct { int x, w; const char *label; unsigned key; } Button;
static Button buttons[3];
static int button_count;

static void button_row(const Button *list, int n)
{
    int right = 948;
    button_count = 0;
    for (int i = n - 1; i >= 0; i--) {
        int w = (int)vita2d_pgf_text_width(font, 1.0f, list[i].label) + 24;
        right -= w;
        buttons[i] = list[i];
        buttons[i].x = right;
        buttons[i].w = w;
        right -= 8;
    }
    button_count = n;
    for (int i = 0; i < n; i++) {
        vita2d_draw_rectangle(buttons[i].x, 514, buttons[i].w, 26, C_SELECT);
        say(buttons[i].x + 12, 534, C_TEXT, buttons[i].label);
    }
}

static int list_first(void)
{
    int rows = file_count + 1, first = selected - PAGE / 2;
    if (first > rows - PAGE)
        first = rows - PAGE;
    return first < 0 ? 0 : first;
}

/* A tap on a row or button does what the matching key does. */
AttachResult attach_tap(int x, int y)
{
    const unsigned X = SCE_CTRL_CROSS, O = SCE_CTRL_CIRCLE;
    if (y < 38)
        return attach_input(O, X, O);
    if (y >= 512) {
        for (int i = 0; i < button_count; i++)
            if (x >= buttons[i].x && x < buttons[i].x + buttons[i].w)
                return attach_input(buttons[i].key, X, O);
        return ATTACH_NOTHING;
    }
    if (screen == LIST) {
        int r = (y - 46) / 24;
        if (y >= 46 && r < PAGE && list_first() + r <= file_count) {
            selected = list_first() + r;
            return attach_input(X, X, O);
        }
    }
    return ATTACH_NOTHING;
}

void attach_drag(int rows)
{
    if (screen != LIST)
        return;
    selected -= rows;
    if (selected < 0)
        selected = 0;
    if (selected > file_count)
        selected = file_count;
}

AttachResult attach_input(unsigned pressed, unsigned cross, unsigned circle)
{
    int rows = file_count + 1;
    switch (screen) {
    case LIST:
        if (pressed & SCE_CTRL_UP)
            selected = (selected + rows - 1) % rows;
        if (pressed & SCE_CTRL_DOWN)
            selected = (selected + 1) % rows;
        if (pressed & (SCE_CTRL_LEFT | SCE_CTRL_LTRIGGER))
            selected = selected > PAGE ? selected - PAGE : 0;
        if (pressed & (SCE_CTRL_RIGHT | SCE_CTRL_RTRIGGER))
            selected = selected + PAGE < rows ? selected + PAGE : rows - 1;
        if (pressed & circle)
            attach_close();
        else if (pressed & cross) {
            if (!selected)
                open_camera();
            else
                choose(files[selected - 1].path);
        }
        break;
    case CAMERA:
        if (pressed & circle) {
            camera_stop();
            screen = LIST;
        } else if (pressed & SCE_CTRL_TRIANGLE) {
            device = device == CAMERA_BACK ? CAMERA_FRONT : CAMERA_BACK;
            open_camera();
        } else if (pressed & cross) {
            take_photo();
        }
        break;
    case PREVIEW:
        if (pressed & circle) {
            drop_preview();
            notice[0] = '\0';
            screen = LIST;
        } else if (pressed & SCE_CTRL_TRIANGLE) {
            return ATTACH_WANT_CAPTION;
        } else if (pressed & cross) {
            return attach_send("");
        }
        break;
    default:
        break;
    }
    return ATTACH_NOTHING;
}

/* ---------- drawing ---------- */

static void frame(const char *heading, const char *hint)
{
    vita2d_draw_rectangle(0, 0, 960, 38, C_BAR);
    vita2d_draw_rectangle(0, 512, 960, 32, C_BAR);
    say(16, 27, C_TEXT, heading);
    say(16, 535, C_DIM, hint);
    if (*notice)
        say(16, 505, C_ERROR, notice);
}

static void size_text(char *out, size_t size, long long bytes)
{
    if (bytes >= 1024 * 1024)
        snprintf(out, size, "%.1f MB", bytes / (1024.0 * 1024.0));
    else
        snprintf(out, size, "%lld KB", (bytes + 1023) / 1024);
}

static void draw_list(void)
{
    char head[256];
    snprintf(head, sizeof(head), "Send to %.180s", title);
    int rows = file_count + 1;
    int first = selected - PAGE / 2;
    if (first > rows - PAGE)
        first = rows - PAGE;
    if (first < 0)
        first = 0;
    for (int r = 0; r < PAGE && first + r < rows; r++) {
        int i = first + r, y = 46 + r * 24;
        if (i == selected)
            vita2d_draw_rectangle(8, y, 944, 24, C_SELECT);
        if (!i) {
            say(20, y + 19, C_TEXT, "Take a photo with the camera");
            continue;
        }
        const PhotoFile *f = &files[i - 1];
        const char *name = strncmp(f->path, "ux0:", 4) ? f->path : f->path + 4;
        if (strlen(name) > 62)          /* keep the end, which has the file name */
            name += strlen(name) - 62;
        while (((unsigned char)*name & 0xC0) == 0x80)
            name++;
        say(20, y + 19, C_TEXT, name);
        char info[48], size[24];
        size_text(size, sizeof(size), f->size);
        snprintf(info, sizeof(info), "%s%s", photo_is_video(f->path) ? "video  " : "", size);
        say(940 - vita2d_pgf_text_width(font, 1.0f, info), y + 19, C_DIM, info);
    }
    if (!file_count)
        say(20, 100, C_DIM, "No pictures or videos found. You can copy some to " UPLOAD_DIR);
    frame(head, "X choose    UP/DOWN move    L/R page    O back");
    button_count = 0;
}

void attach_draw(void)
{
    if (screen == LIST) {
        draw_list();
    } else if (screen == CAMERA) {
        vita2d_texture *t = camera_frame();
        if (t) {
            float scale = 474.0f / CAMERA_H;
            vita2d_draw_texture_scale(t, (960 - CAMERA_W * scale) / 2, 38, scale, scale);
        } else {
            say(380, 280, C_DIM, "Starting camera...");
        }
        frame(device == CAMERA_BACK ? "Back camera" : "Front camera",
              "X take photo    TRIANGLE switch camera    O back");
        static const Button cam[] = {{0, 0, "Take photo", SCE_CTRL_CROSS},
                                     {0, 0, "Switch camera", SCE_CTRL_TRIANGLE}};
        button_row(cam, 2);
    } else if (screen == OPENING) {
        button_count = 0;
        say(420, 280, C_DIM, "Opening...");
        frame("Preview", "");
        opening_shown = true;
    } else if (screen == PREVIEW) {
        char head[256];
        snprintf(head, sizeof(head), "Send to %.180s?", title);
        if (preview) {
            int w = vita2d_texture_get_width(preview), h = vita2d_texture_get_height(preview);
            vita2d_draw_texture(preview, (960 - w) / 2, 48 + (PREVIEW_H - h) / 2);
        } else if (photo_is_video(chosen)) {
            say(80, 220, C_TEXT, "Video (there is no preview on the Vita)");
            const char *base = strrchr(chosen, '/');
            say(80, 260, C_DIM, base ? base + 1 : chosen);
            for (int i = 0; i < file_count; i++)
                if (!strcmp(files[i].path, chosen)) {
                    char size[24];
                    size_text(size, sizeof(size), files[i].size);
                    say(80, 290, C_DIM, size);
                }
        }
        frame(head, "X send    TRIANGLE caption    O back");
        static const Button prev[] = {{0, 0, "Send", SCE_CTRL_CROSS},
                                      {0, 0, "Add caption", SCE_CTRL_TRIANGLE}};
        button_row(prev, 2);
    }
}
