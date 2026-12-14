/* The screens for sending a file: a list of pictures and videos, the camera,
 * and a preview to confirm. UI thread only. */
#ifndef ATTACH_H
#define ATTACH_H

#include <stdbool.h>
#include <vita2d.h>

typedef enum { ATTACH_NOTHING, ATTACH_WANT_CAPTION, ATTACH_SENT } AttachResult;

void attach_open(vita2d_pgf *font, const char *channel_title);
void attach_close(void);
bool attach_active(void);
AttachResult attach_input(unsigned pressed, unsigned cross, unsigned circle);
AttachResult attach_send(const char *caption);  /* sends what is previewed */
void attach_draw(void);
/* Touch: a tap (screen coordinates), and a drag measured in list rows. */
AttachResult attach_tap(int x, int y);
void attach_drag(int rows);
/* Does slow work (opening a picture) after the screen has said so. */
void attach_update(void);

#endif
