// tonegen.h -- call-progress tone generator: two summed sines with an on/off cadence, at precise-tone levels.
//
// Levels are dBm0 per frequency, as in ANSI T1.401 / Bellcore precise tones.  0 dBm0 is the digital milliwatt:
// a sine 3.14 dB below digital full scale (peak 22737 of 32767).  How many volts that makes on TIP/RING depends on
// the codec's output volume, which is set once on the bench against the 1004 Hz milliwatt (README).
#pragma once
#include <stdint.h>

typedef enum {
    TONE_OFF,
    TONE_DIAL,          // 350 + 440 Hz, -13 dBm0 each, continuous
    TONE_RINGBACK,      // 440 + 480 Hz, -19 dBm0 each, 2 s on, 4 s off (audible ringing)
    TONE_BUSY,          // 480 + 620 Hz, -24 dBm0 each, 0.5 s on, 0.5 s off
    TONE_REORDER,       // 480 + 620 Hz, -24 dBm0 each, 0.25 s on, 0.25 s off (fast busy)
    TONE_MW,            // 1004 Hz at 0 dBm0, continuous: the level reference for the bench
    TONE_COUNT
} tone_id_t;

typedef struct {
    uint16_t f1, f2;            // Hz (0: none)
    int8_t level1, level2;      // dBm0
    uint16_t on_ms, off_ms;     // off_ms 0: continuous
} tone_spec_t;

typedef struct {
    int rate;
    tone_id_t id;
    uint32_t ph1, ph2, inc1, inc2;
    int32_t amp1, amp2;         // Q15 peak amplitudes
    uint32_t pos;               // samples since the tone (re)started, for the cadence
    uint32_t on_n, period_n;    // cadence in samples (period_n 0: continuous)
    int trim_db;                // added to the call-progress tones' levels (not the milliwatt)
    int busy_db;                // added to busy and reorder on top of trim_db
} tonegen_t;

const tone_spec_t *tone_spec(tone_id_t id);
const char *tone_name(tone_id_t id);
void tonegen_init(tonegen_t *g, int rate);
void tonegen_set(tonegen_t *g, tone_id_t id);     // the same tone again: no restart
void tonegen_fill(tonegen_t *g, int16_t *out, int n);
// Raise (or lower) dial, ringback, busy and reorder by db, 0..+9: the line side's gain is set once on the bench.
// The milliwatt stays at 0 dBm0 as the reference.  Takes effect at once, without restarting the cadence.
void tonegen_set_trim(tonegen_t *g, int db);
// Raise busy and reorder alone by db, 0..+11, on top of the trim.  The standard has them 11 dB below dial tone, and
// the GRiD's modem hears dial tone on this line but not busy at that level.
void tonegen_set_busy(tonegen_t *g, int db);
