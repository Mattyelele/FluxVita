#include <assert.h>
#include <stdio.h>
#include "gesture.h"

int main(void)
{
    GestureState s = {0};
    Gesture g;

    assert(gesture_update(&s, false, 0, 0).kind == GESTURE_NONE);
    /* A tap with a little wobble. */
    assert(gesture_update(&s, true, 100, 200).kind == GESTURE_NONE);
    assert(gesture_update(&s, true, 104, 205).kind == GESTURE_NONE);
    g = gesture_update(&s, false, 0, 0);
    assert(g.kind == GESTURE_TAP && g.x == 100 && g.y == 200);
    assert(gesture_update(&s, false, 0, 0).kind == GESTURE_NONE);

    /* A drag reports distance, never a tap. */
    gesture_update(&s, true, 50, 300);
    assert(gesture_update(&s, true, 50, 310).kind == GESTURE_NONE);
    g = gesture_update(&s, true, 50, 330);
    assert(g.kind == GESTURE_DRAG && g.dy == 30);
    g = gesture_update(&s, true, 50, 320);
    assert(g.kind == GESTURE_DRAG && g.dy == -10);
    assert(gesture_update(&s, true, 50, 320).kind == GESTURE_NONE);
    assert(gesture_update(&s, false, 0, 0).kind == GESTURE_NONE);

    /* Moving back to the start after a drag is still not a tap. */
    gesture_update(&s, true, 10, 10);
    gesture_update(&s, true, 10, 60);
    gesture_update(&s, true, 10, 10);
    assert(gesture_update(&s, false, 0, 0).kind == GESTURE_NONE);
    puts("PASS gesture");
    return 0;
}
