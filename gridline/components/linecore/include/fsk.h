// fsk.h -- a 300-baud FSK transmitter and receiver with 8N1 framing: Bell 103's two directions.
//
//   the answerer (us) sends    mark 2225 Hz, space 2025 Hz
//   the caller (the GRiD) sends mark 1270 Hz, space 1070 Hz
//
// Both share the line's two wires, so the receiver hears our own carrier too, usually louder than the GRiD's.  It
// mixes its own band's centre down to 0 Hz and low-passes that hard, which leaves the other band about 80 dB down.
#pragma once
#include <stdint.h>

typedef int (*fsk_get_fn)(void *ctx);               // the next byte to send, or -1: idle (mark)
typedef void (*fsk_put_fn)(void *ctx, uint8_t b);   // a byte received

typedef struct {
    int rate, baud;
    uint32_t ph, inc_mark, inc_space;
    uint32_t bit_ph, bit_inc;                       // a bit ends when bit_ph wraps, so the baud rate is exact
    float amp;
    uint16_t shift;                                 // the frame going out, LSB first; 0: idle
    int bit;                                        // the level on the line now: 1 mark
} fsk_tx_t;

#define FSK_TAPS 81
#define FSK_DECIM 2
#define FSK_MA 5

typedef struct {
    int rate, baud, centre;
    float dev;                                      // half the shift, signed: mark above the centre
    uint32_t ph, inc;
    float re[2 * FSK_TAPS], im[2 * FSK_TAPS];       // the last FSK_TAPS mixed samples, twice over
    int pos, dec;
    float zr, zi;                                   // the last filtered sample, for the discriminator
    float ma[FSK_MA], ma_sum;
    int ma_pos;
    float s_prev;
    // framing, in decimated samples
    int state, bits;
    float tb, t, sum;                               // samples a bit; time since the start edge; the bit's integral
    int nsum;
    uint8_t byte;
    // carrier
    float pwr;                                      // the band's power (full-scale sine = 1)
    float f_avg, f_dev;                             // the frequency's average and spread, Hz
    float on, off;                                  // power thresholds
    int carrier;
    uint32_t bytes, framing;                        // counts
} fsk_rx_t;

void fsk_tx_init(fsk_tx_t *t, int rate, int baud, int mark, int space, double dbm0);
void fsk_tx_fill(fsk_tx_t *t, int16_t *out, int n, fsk_get_fn get, void *ctx);
int fsk_tx_idle(const fsk_tx_t *t);
void fsk_rx_init(fsk_rx_t *r, int rate, int baud, int mark, int space, double on_dbfs);
void fsk_rx_feed(fsk_rx_t *r, const int16_t *in, int n, fsk_put_fn put, void *ctx);
double fsk_rx_dbfs(const fsk_rx_t *r);              // the band's level, dB re a full-scale sine
double fsk_rx_hz(const fsk_rx_t *r);                // its average frequency
int fsk_rx_mark(const fsk_rx_t *r);                 // a steady mark right now
