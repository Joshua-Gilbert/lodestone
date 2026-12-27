// hayes.h -- the modem's computer side: enough of the Hayes command set for gridlink's ModemLink
// (claude-link/gridlink/serline.py), which was written for a USB modem.  It takes the bytes from the port and says
// what to do; it owns no hardware, no line and no clock.
#pragma once
#include <stddef.h>
#include <stdint.h>

typedef enum {
    HA_OUT,             // .data, .n: to the port
    HA_LINE,            // .data, .n: to the caller (online)
    HA_ANSWER,          // ATA
    HA_HANGUP,          // ATH, ATZ: end the call if there is one
    HA_S0,              // .n: answer after this many rings (0: don't)
    HA_CONSOLE,         // "console": give the port back to the bench console
} hayes_act_type_t;
typedef struct { hayes_act_type_t type; const uint8_t *data; int n; } hayes_act_t;

typedef struct {
    int echo, verbose, quiet, s0;
    int call;                       // a caller is connected
    int online;                     // ... and the port's bytes go to it (not in command mode after +++)
    char line[64];
    int len, over;
    int plus;                       // +'s seen after a guard's silence
    uint32_t t_rx;                  // the last byte's time
    int baud;
    void (*act)(void *ctx, const hayes_act_t *a);
    void *ctx;
} hayes_t;

#define HAYES_GUARD_MS 900          // silence before and after +++ (Hayes: 1 s; a little less, for the sender's timer)

void hayes_init(hayes_t *h, void (*act)(void *, const hayes_act_t *), void *ctx);
void hayes_input(hayes_t *h, uint32_t now, const uint8_t *d, int n);
void hayes_tick(hayes_t *h, uint32_t now);          // now and then, for the guard after +++
void hayes_ring(hayes_t *h);
void hayes_connect(hayes_t *h, uint32_t now, int baud);
void hayes_no_carrier(hayes_t *h);                  // the call ended, or never connected
