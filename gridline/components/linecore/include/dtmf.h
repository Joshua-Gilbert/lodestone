// dtmf.h -- DTMF receiver: eight Goertzel filters on blocks of 102 samples (12.75 ms at 8 kHz).
//
// A block holds a digit when the strongest row and column tones are each above the level floor, stand out from
// the other tones of their group, are within the twist limits of each other, and carry most of the block's energy.
// A key is reported when two blocks in a row agree on it (so tones of 38 ms and up are caught, whatever their
// alignment with the blocks), and released after two blocks without it (gaps of 38 ms and up).  Modems dial at
// 50-100 ms tone and gap (Hayes S11: 70 or 95 ms); a 2500's keypad holds the tone as long as the key is down.
#pragma once
#include <stdint.h>

typedef struct {
    float min_dbfs;             // floor for each of the two tones (peak, dB re full scale)
    float normal_twist_db;      // row (low group) above column, at most
    float reverse_twist_db;     // column (high group) above row, at most
    float rel_peak_db;          // each chosen tone above the others in its group, at least
    float min_fraction;         // (row + column) energy / block energy, at least
} dtmf_params_t;

typedef struct {                // the last block, for the bench's 'dtmf' trace
    float row_dbfs, col_dbfs;   // the two strongest tones (peak dBFS)
    float total_dbfs;           // the block's rms, as a sine's peak dBFS
    char key;                   // what this block held (0: none)
} dtmf_block_t;

typedef struct {
    int rate, n_block;
    float coef[8];
    float s1[8], s2[8];
    float energy;
    int n;
    float min_e, normal_twist, reverse_twist, rel_peak, min_fraction;
    char last_hit, in_digit;
    dtmf_block_t last;
    uint32_t blocks;
} dtmf_t;

void dtmf_default_params(dtmf_params_t *p);
void dtmf_init(dtmf_t *d, int rate, const dtmf_params_t *p);     // p NULL: the defaults
// Feed samples; keys pressed (one per key-down) go into keys[], up to max.  -> how many.
int dtmf_feed(dtmf_t *d, const int16_t *x, int n, char *keys, int max);
static inline char dtmf_held(const dtmf_t *d) { return d->in_digit; }
