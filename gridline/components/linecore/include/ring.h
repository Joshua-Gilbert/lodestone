// ring.h -- the ringing cadence for the SLIC: RM high and F/R toggling at 20 Hz for on_ms, then RM low and F/R at
// rest for off_ms (US: 2 s on, 4 s off).  F/R's first half-cycle is reversed, so a burst starts swinging at once.
#pragma once
#include <stdint.h>

typedef enum { RING_NONE, RING_BURST, RING_END } ring_ev_t;

typedef struct {
    uint16_t on_ms, off_ms, half_ms;
    int fr_rest;                // F/R between bursts and when not ringing
    int active;
    uint32_t t0;
    int cycles;                 // bursts to ring (0: till stopped)
    int burst;                  // the burst under way (from 0), -1 before the first
    int rm, fr;                 // outputs
} ring_t;

void ring_init(ring_t *r, int fr_rest);
void ring_start(ring_t *r, uint32_t now, int cycles);
void ring_stop(ring_t *r);      // RM low and F/R at rest, at once
ring_ev_t ring_tick(ring_t *r, uint32_t now);
