// v22.h -- V.22bis's signals: 600 symbols a second of QAM, 4 bits each at 2400 bit/s or 2 at 1200 (which is V.22, and
// Bell 212A).  The caller sends around 1200 Hz and the answerer around 2400 Hz, so unlike V.32 there is no echo to
// cancel: the receive filter keeps our own side out.  modem.c runs the start of the call; this is the transmitter,
// the receiver (timing, equalizer, carrier) and 8N1 characters over them.
#pragma once
#include <stdint.h>
#include "fsk.h"

#define V22_LOW 1200                    // Hz: the caller's carrier
#define V22_HIGH 2400                   // the answerer's

typedef enum {
    V22_ONES,                           // 1s, not scrambled, at 1200: "I'm a V.22 modem"
    V22_S1,                             // 00 11 00 11 ..., not scrambled, at 1200: "I can do 2400"
    V22_DATA12,                         // scrambled at 1200: characters, 1s when there are none
    V22_DATA24,                         // ... at 2400
} v22_tx_mode_t;

typedef struct { uint32_t reg; int ones; } v22_scr_t;

#define V22_SPAN 18                     // the pulse's length, in symbols

typedef struct {
    v22_tx_mode_t mode;
    uint32_t ph, inc;
    float amp;
    int u;                              // thirds of a sample into this symbol (it is 40 long)
    float re[V22_SPAN], im[V22_SPAN];   // the last symbols, newest first
    int quad, s1;
    v22_scr_t scr;
    uint16_t shift;                     // the character going out, as in fsk_tx_t
    uint32_t symbols;                   // since v22_tx_mode
} v22_tx_t;

#define V22_TAPS 241                    // the receive filter, in samples
#define V22_EQ 17                       // the equalizer, in half symbols

typedef struct {
    int four;                           // 4 bits a symbol
    uint32_t ph, inc;
    float re[2 * V22_TAPS], im[2 * V22_TAPS];
    int pos;
    float due;                          // samples until the next half symbol
    float t_adj;                        // the caller's clock against ours, samples a half symbol
    int half;
    float hr[4], hi[4];                 // the last half symbols, newest first, for the timing
    float xr[V22_EQ], xi[V22_EQ];       // the equalizer's input, newest first
    float wr[V22_EQ], wi[V22_EQ];
    float gain2;                        // the power the gain is set from
    float th, f;                        // carrier: phase, and its change a symbol (rad)
    float mse;                          // the decisions' error, squared (the constellation's mean power is 10)
    int age;                            // symbols since the carrier came
    int quad;
    v22_scr_t scr;
    // what modem.c looks at
    float pwr;                          // full-scale sine = 1
    float on, off;
    int carrier;
    int ones;                           // descrambled 1s in a row
    int s1, s1_ended;                   // S1 coming in; a whole one went by (modem.c clears it)
    float s1_i[2];
    int s1_run;
    // characters
    int bits;                           // -1: none
    uint8_t byte;
    uint32_t bytes;
} v22_rx_t;

void v22_tx_init(v22_tx_t *t, int carrier, double dbm0);
void v22_tx_mode(v22_tx_t *t, v22_tx_mode_t mode);
void v22_tx_fill(v22_tx_t *t, int16_t *out, int n, fsk_get_fn get, void *ctx);
void v22_rx_init(v22_rx_t *r, int carrier, double on_dbfs);
void v22_rx_restart(v22_rx_t *r);       // train again from nothing, at 1200
void v22_rx_feed(v22_rx_t *r, const int16_t *in, int n, fsk_put_fn put, void *ctx);
double v22_rx_dbfs(const v22_rx_t *r);
double v22_rx_hz(const v22_rx_t *r, int carrier);
double v22_rx_snr(const v22_rx_t *r);   // dB, from the decisions' error
