#ifndef AIOS_MOUSE_QUEUE_H
#define AIOS_MOUSE_QUEUE_H

#include <stdint.h>

#define MOUSE_QUEUE_CAP 128

typedef struct {
    int32_t x, y;
    uint8_t buttons;
    uint8_t transition;
} MouseEvent;

typedef struct {
    MouseEvent events[MOUSE_QUEUE_CAP];
    unsigned head, count;
    int overflow;
} MouseQueue;

static inline void mouse_queue_push(MouseQueue *q, int32_t x, int32_t y,
                                    uint8_t buttons, int transition)
{
    if (!transition && q->count) {
        unsigned last = (q->head + q->count - 1) % MOUSE_QUEUE_CAP;
        if (!q->events[last].transition && q->events[last].buttons == buttons) {
            q->events[last].x = x;
            q->events[last].y = y;
            return;
        }
    }
    if (q->count == MOUSE_QUEUE_CAP) {
        q->head = 0;
        q->count = 0;
        q->overflow = 1;
    }
    unsigned at = (q->head + q->count) % MOUSE_QUEUE_CAP;
    q->events[at] = (MouseEvent){ x, y, buttons, (uint8_t)(transition != 0) };
    ++q->count;
}

static inline int mouse_queue_pop(MouseQueue *q, MouseEvent *event)
{
    if (!q->count) return 0;
    *event = q->events[q->head];
    q->head = (q->head + 1) % MOUSE_QUEUE_CAP;
    --q->count;
    return 1;
}

#endif
