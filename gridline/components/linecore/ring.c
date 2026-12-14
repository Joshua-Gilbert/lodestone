// ring.c -- see ring.h.
#include "ring.h"

void ring_init(ring_t *r, int fr_rest)
{
    r->on_ms = 2000;
    r->off_ms = 4000;
    r->half_ms = 25;            // 20 Hz
    r->fr_rest = fr_rest ? 1 : 0;
    r->active = 0;
    r->t0 = 0;
    r->cycles = 0;
    r->burst = -1;
    r->rm = 0;
    r->fr = r->fr_rest;
}

void ring_start(ring_t *r, uint32_t now, int cycles)
{
    r->active = 1;
    r->t0 = now;
    r->cycles = cycles;
    r->burst = -1;
}

void ring_stop(ring_t *r)
{
    r->active = 0;
    r->rm = 0;
    r->fr = r->fr_rest;
}

ring_ev_t ring_tick(ring_t *r, uint32_t now)
{
    if (!r->active) { r->rm = 0; r->fr = r->fr_rest; return RING_NONE; }
    uint32_t el = now - r->t0, period = (uint32_t)r->on_ms + r->off_ms;
    int k = (int)(el / period);
    uint32_t ph = el % period;
    if (r->cycles && k >= r->cycles) { ring_stop(r); return RING_END; }
    if (ph < r->on_ms) {
        r->rm = 1;
        r->fr = (ph / r->half_ms) & 1 ? r->fr_rest : !r->fr_rest;
    } else {
        r->rm = 0;
        r->fr = r->fr_rest;
    }
    if (k != r->burst) { r->burst = k; return RING_BURST; }
    return RING_NONE;
}
