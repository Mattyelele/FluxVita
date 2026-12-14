#include "gesture.h"
#include <stdlib.h>

#define SLOP 14     /* pixels a finger may wander and still be a tap */

Gesture gesture_update(GestureState *s, bool down, int x, int y)
{
    Gesture g = {GESTURE_NONE, 0, 0, 0};
    if (down && !s->down) {
        s->down = true;
        s->moved = false;
        s->start_x = x;
        s->start_y = s->last_y = y;
    } else if (down) {
        if (!s->moved && (abs(x - s->start_x) > SLOP || abs(y - s->start_y) > SLOP)) {
            s->moved = true;
            s->last_y = s->start_y;     /* the slop counts as part of the drag */
        }
        if (s->moved && y != s->last_y) {
            g.kind = GESTURE_DRAG;
            g.x = s->start_x;           /* which part of the screen it began on */
            g.y = s->start_y;
            g.dy = y - s->last_y;
            s->last_y = y;
        }
    } else if (s->down) {
        s->down = false;
        if (!s->moved) {
            g.kind = GESTURE_TAP;
            g.x = s->start_x;
            g.y = s->start_y;
        }
    }
    return g;
}
