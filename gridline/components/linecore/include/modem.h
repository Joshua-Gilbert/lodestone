// modem.h -- the answering end of a 300-baud call: silence, perhaps the 2100 Hz answer tone, our carrier, the
// caller's, then data both ways until either end goes.  Bell 103 (we send 2225/2025 Hz, the caller 1270/1070) or
// V.21 (1650/1850 and 980/1180).  Runs on blocks of line audio; bytes and events go through callbacks.
#pragma once
#include <stdint.h>
#include "fsk.h"

typedef enum { MS_OFF, MS_SILENCE, MS_ANSWER, MS_ONLINE } modem_state_t;
typedef enum {
    ME_CONNECT,         // .baud
    ME_NO_CARRIER,      // nobody answered our carrier in time
    ME_LOST,            // the caller's carrier went
    ME_HEARD,           // once a second while waiting: what we send, how it comes back, and the strongest of 900-1500 Hz
} modem_ev_type_t;
typedef struct {
    modem_ev_type_t type;
    int baud;
    int sent;                       // Hz, the last second's tone (0: silence)
    float echo;                     // dBFS of it in what comes in: is it on the line?
    float hz, dbfs;                 // the caller's side
} modem_ev_t;

typedef enum {
    MA_BELL,                        // 2225 Hz at once
    MA_V25,                         // 2100 Hz for 3.3 s first, then 2225
    MA_V21,                         // 2100 Hz for 3.3 s first, then V.21's 1650
    MA_PROBE,                       // each answer in turn, to find what a caller takes; never connects
    MA_COUNT
} modem_answer_t;

#define MODEM_BINS 25               // 900 to 1500 Hz, 25 Hz apart

typedef struct {
    int rate;
    double tx_dbm0;                 // our carrier
    double on_dbfs;                 // the caller's carrier counts from here up
    modem_answer_t answer;
    int silence_ms;                 // after picking up, before any tone (Bell 103: 1.3 s or more)
    int mark_ms;                    // the caller's mark must hold this long
    int wait_ms;                    // give up
    int lost_ms;                    // the carrier gone this long: over (S10)
    int hold_ms;                    // after CONNECT, marks only: the caller's modem gets ready
} modem_cfg_t;

typedef struct {
    modem_cfg_t cfg;
    modem_state_t state;
    fsk_tx_t tx;
    fsk_rx_t rx;
    int ms, mark_run, lost_run, heard_ms;
    int step, step_ms, held;        // the answer's tones, one after another; held: a caller spoke, so stay on this one
    float g1[MODEM_BINS + 1], g2[MODEM_BINS + 1], gc[MODEM_BINS + 1];   // Goertzel filters: the caller's band, our tone
    float ge[MODEM_BINS + 1];       // their energy so far
    int gn, gblocks;
    uint32_t ph1, ph2;
    fsk_get_fn get;
    fsk_put_fn put;
    void (*emit)(void *ctx, const modem_ev_t *e);
    void *ctx;
} modem_t;

const char *modem_answer_name(modem_answer_t a);
void modem_default_cfg(modem_cfg_t *c);
void modem_init(modem_t *m, const modem_cfg_t *c, fsk_get_fn get, fsk_put_fn put,
                void (*emit)(void *, const modem_ev_t *), void *ctx);
void modem_answer(modem_t *m);
void modem_stop(modem_t *m);
void modem_run(modem_t *m, const int16_t *in, int16_t *out, int n);    // n: a whole number of ms
