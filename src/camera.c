#include "camera.h"
#include <stdlib.h>
#include <string.h>
#include <psp2/camera.h>

static vita2d_texture *texture;
static int open_device = -1;
static int have_frame;

int camera_start(int device)
{
    camera_stop();
    texture = vita2d_create_empty_texture(CAMERA_W, CAMERA_H);
    if (!texture)
        return -1;

    /* The camera writes straight into the texture. */
    SceCameraInfo info;
    memset(&info, 0, sizeof(info));
    info.size = sizeof(info);
    info.format = SCE_CAMERA_FORMAT_ABGR;
    info.resolution = SCE_CAMERA_RESOLUTION_640_480;
    info.framerate = SCE_CAMERA_FRAMERATE_30_FPS;
    info.pitch = vita2d_texture_get_stride(texture) - CAMERA_W * 4;
    info.sizeIBase = CAMERA_W * CAMERA_H * 4;
    info.pIBase = vita2d_texture_get_datap(texture);

    int rc = sceCameraOpen(device, &info);
    if (rc >= 0) {
        rc = sceCameraStart(device);
        if (rc < 0)
            sceCameraClose(device);
    }
    if (rc < 0) {
        vita2d_free_texture(texture);
        texture = NULL;
        return rc;
    }
    open_device = device;
    have_frame = 0;
    return 0;
}

void camera_stop(void)
{
    if (open_device >= 0) {
        sceCameraStop(open_device);
        sceCameraClose(open_device);
        open_device = -1;
    }
    if (texture) {
        vita2d_wait_rendering_done();
        vita2d_free_texture(texture);
        texture = NULL;
    }
    have_frame = 0;
}

vita2d_texture *camera_frame(void)
{
    if (open_device < 0)
        return NULL;
    SceCameraRead read;
    memset(&read, 0, sizeof(read));
    read.size = sizeof(read);
    if (sceCameraRead(open_device, &read) >= 0)
        have_frame = 1;
    return have_frame ? texture : NULL;
}

uint8_t *camera_snapshot(void)
{
    if (!texture || !have_frame)
        return NULL;
    uint8_t *copy = malloc((size_t)CAMERA_W * CAMERA_H * 4);
    if (!copy)
        return NULL;
    const uint8_t *src = vita2d_texture_get_datap(texture);
    unsigned stride = vita2d_texture_get_stride(texture);
    for (int y = 0; y < CAMERA_H; y++)
        memcpy(copy + (size_t)y * CAMERA_W * 4, src + (size_t)y * stride, CAMERA_W * 4);
    return copy;
}
