/* Turns finger positions into taps and drags. Portable, so tested on a PC. */
#ifndef GESTURE_H
#define GESTURE_H

#include <stdbool.h>

typedef enum { GESTURE_NONE, GESTURE_TAP, GESTURE_DRAG } GestureKind;

typedef struct {
    GestureKind kind;
    int x, y;       /* where a tap landed */
    int dy;         /* how far a drag moved since the last report */
} Gesture;

typedef struct {
    bool down, moved;
    int start_x, start_y, last_y;
} GestureState;

/* Call once a frame with the first finger (or down = false). A tap is reported
 * when the finger lifts without having moved past a small slop. */
Gesture gesture_update(GestureState *s, bool down, int x, int y);

#endif
