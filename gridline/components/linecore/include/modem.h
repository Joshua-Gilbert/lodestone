// modem.h -- the answering end of a Bell 103 call (300 baud): silence, our 2225 Hz carrier, the caller's 1270 Hz,
// then data both ways until either end goes.  Runs on blocks of line audio; bytes and events go through callbacks.
#pragma once
#include <stdint.h>
#include "fsk.h"

typedef enum { MS_OFF, MS_SILENCE, MS_ANSWER, MS_ONLINE } modem_state_t;
typedef enum {
    ME_CONNECT,         // .baud
    ME_NO_CARRIER,      // nobody answered our carrier in time
    ME_LOST,            // the caller's carrier went
    ME_HEARD,           // once a second while waiting: .dbfs and .hz in the caller's band
} modem_ev_type_t;
typedef struct { modem_ev_type_t type; int baud; float dbfs, hz, spread; } modem_ev_t;

typedef struct {
    int rate;
    double tx_dbm0;                 // our carrier
    double on_dbfs;                 // the caller's carrier counts from here up
    int silence_ms;                 // after picking up, before our carrier (Bell 103: 1.3 s or more)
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
    fsk_get_fn get;
    fsk_put_fn put;
    void (*emit)(void *ctx, const modem_ev_t *e);
    void *ctx;
} modem_t;

void modem_default_cfg(modem_cfg_t *c);
void modem_init(modem_t *m, const modem_cfg_t *c, fsk_get_fn get, fsk_put_fn put,
                void (*emit)(void *, const modem_ev_t *), void *ctx);
void modem_answer(modem_t *m);
void modem_stop(modem_t *m);
void modem_run(modem_t *m, const int16_t *in, int16_t *out, int n);    // n: a whole number of ms
