// jbuf.h -- audio between two clocks: the line's (the codec's) and the cell phone's (Bluetooth's), 8 kHz each and never
// quite alike.  One task writes and one reads.  The reader keeps the level near its target by stretching or squeezing
// a block by one sample, which can't be heard, in place of the click of a dropped or repeated block.
#pragma once
#include <stdatomic.h>
#include <stdint.h>

#define JB_SIZE 1024                    // samples, a power of two

typedef struct {
    int16_t b[JB_SIZE];
    atomic_uint w, r;
    int target;                         // samples waiting, as the reader finds them
    int primed;
    float level;                        // the same, smoothed
    uint32_t gaps, slips;               // times it ran dry; samples added or taken
} jbuf_t;

void jb_init(jbuf_t *j, int target);
void jb_put(jbuf_t *j, const int16_t *x, int n);    // (what doesn't fit is dropped)
void jb_get(jbuf_t *j, int16_t *x, int n);          // always n samples, silence when it has run dry; n up to 240
void jb_flush(jbuf_t *j);                           // the reader's: starts again from empty
