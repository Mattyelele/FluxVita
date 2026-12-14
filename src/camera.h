/* The Vita's cameras, drawn through a vita2d texture. UI thread only. */
#ifndef FV_CAMERA_H
#define FV_CAMERA_H

#include <stdint.h>
#include <vita2d.h>

#define CAMERA_W 640
#define CAMERA_H 480

enum { CAMERA_FRONT = 0, CAMERA_BACK = 1 };

int camera_start(int device);           /* 0, or a negative error code */
void camera_stop(void);
vita2d_texture *camera_frame(void);     /* NULL until a picture has arrived */
uint8_t *camera_snapshot(void);         /* malloc'd RGBA copy of the last frame */

#endif
