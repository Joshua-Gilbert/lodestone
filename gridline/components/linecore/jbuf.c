// jbuf.c -- see jbuf.h.
#include "jbuf.h"
#include <string.h>

#define NEAR 48                         // the level may wander this far before a sample is moved
#define MOST 240

void jb_init(jbuf_t *j, int target)
{
    memset(j->b, 0, sizeof j->b);
    atomic_init(&j->w, 0);
    atomic_init(&j->r, 0);
    j->target = target;
    j->primed = 0;
    j->level = 0;
    j->gaps = j->slips = 0;
}

void jb_flush(jbuf_t *j)
{
    atomic_store(&j->r, atomic_load(&j->w));
    j->primed = 0;
}

void jb_put(jbuf_t *j, const int16_t *x, int n)
{
    unsigned w = atomic_load(&j->w), room = JB_SIZE - (w - atomic_load(&j->r));
    if ((unsigned)n > room) n = (int)room;
    for (int k = 0; k < n; k++) j->b[(w + (unsigned)k) & (JB_SIZE - 1)] = x[k];
    atomic_store(&j->w, w + (unsigned)n);
}

void jb_get(jbuf_t *j, int16_t *x, int n)
{
    if (n > MOST) { jb_get(j, x + MOST, n - MOST); n = MOST; }
    unsigned r = atomic_load(&j->r);
    int have = (int)(atomic_load(&j->w) - r);
    if (!j->primed && have >= j->target) { j->primed = 1; j->level = (float)have; }
    if (j->primed && have > 3 * j->target) {            // far behind (a stall): catch up at once
        r += (unsigned)(have - j->target);
        have = j->target;
        j->level = (float)have;
    }
    if (!j->primed || have < n + 1) {
        if (j->primed) j->gaps++;
        j->primed = 0;
        memset(x, 0, (size_t)n * sizeof *x);
        atomic_store(&j->r, r);
        return;
    }
    j->level += ((float)have - j->level) / 32;
    int take = n;
    if (j->level > j->target + NEAR) take = n + 1;
    else if (j->level < j->target - NEAR) take = n - 1;
    if (take != n) {                                    // take samples spread over n
        j->slips++;
        j->level += (float)(n - take);
        for (int k = 0; k < n; k++) {
            int at = (int)((int64_t)k * (take - 1) * 256 / (n - 1)), i = at >> 8, f = at & 255;
            int a = j->b[(r + (unsigned)i) & (JB_SIZE - 1)], b = i + 1 < take ? j->b[(r + (unsigned)i + 1) & (JB_SIZE - 1)] : a;
            x[k] = (int16_t)(a + (b - a) * f / 256);
        }
    } else {
        for (int k = 0; k < n; k++) x[k] = j->b[(r + (unsigned)k) & (JB_SIZE - 1)];
    }
    atomic_store(&j->r, r + (unsigned)take);
}
