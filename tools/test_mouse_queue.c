#include "drivers/mouse_queue.h"

#include <assert.h>
#include <stdio.h>

int main(void)
{
    MouseQueue q = {0};
    MouseEvent e;

    mouse_queue_push(&q, 10, 20, 1, 1);
    mouse_queue_push(&q, 10, 20, 0, 1);
    assert(mouse_queue_pop(&q, &e) && e.buttons == 1 && e.x == 10 && e.y == 20);
    assert(mouse_queue_pop(&q, &e) && e.buttons == 0 && e.x == 10 && e.y == 20);
    assert(!mouse_queue_pop(&q, &e));

    mouse_queue_push(&q, 1, 2, 1, 1);
    mouse_queue_push(&q, 3, 4, 1, 0);
    mouse_queue_push(&q, 5, 6, 1, 0);
    mouse_queue_push(&q, 7, 8, 0, 1);
    assert(mouse_queue_pop(&q, &e) && e.buttons == 1 && e.x == 1 && e.y == 2);
    assert(mouse_queue_pop(&q, &e) && e.buttons == 1 && e.x == 5 && e.y == 6);
    assert(mouse_queue_pop(&q, &e) && e.buttons == 0 && e.x == 7 && e.y == 8);
    assert(!mouse_queue_pop(&q, &e));

    for (unsigned i = 0; i <= MOUSE_QUEUE_CAP; ++i)
        mouse_queue_push(&q, (int32_t)i, 0, (uint8_t)(i & 1), 1);
    assert(q.overflow && mouse_queue_pop(&q, &e));
    assert(e.x == MOUSE_QUEUE_CAP && !mouse_queue_pop(&q, &e));
    puts("mouse queue tests passed");
    return 0;
}
