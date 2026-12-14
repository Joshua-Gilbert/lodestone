// hook.h -- the switch hook: debounce, off-hook and hang-up, pulse digits, flashes.
//
// Fed the SLIC's SHK (1 = off-hook) once a millisecond.  A level counts once it has held for debounce_ms; its
// time is when it began, not when it was accepted, so break and make lengths are measured edge to edge.  Within a
// call, an on-hook break of pulse_min..pulse_max is a dial pulse; a make of interdigit_ms or more ends the digit
// (10 pulses: 0).  A break longer than pulse_max but shorter than hangup_ms is a flash; hangup_ms ends the call.
// A rotary dial at 10 pps breaks for about 60 ms and makes for 40; modems pulse-dial (ATDP) the same way.
// Breaks that begin within seize_guard_ms of going off-hook are the hookswitch bouncing, not dialing: no one
// can dial that soon, and a modem waits for dial tone first.
#pragma once
#include <stdint.h>

typedef enum {
    HOOK_NONE,
    HOOK_OFF,           // off-hook: a call starts
    HOOK_ON,            // on-hook for hangup_ms: the call ends
    HOOK_DIGIT,         // a pulse digit: hook_t.digit
    HOOK_FLASH,         // a break of pulse_max..hangup_ms: hook_t.break_ms
    HOOK_BADPULSE,      // more than 10 pulses in a digit: hook_t.pulses_bad
} hook_ev_t;

typedef struct {
    uint16_t debounce_ms, pulse_min_ms, pulse_max_ms, interdigit_ms, hangup_ms, seize_guard_ms;
} hook_params_t;

typedef struct {
    hook_params_t p;
    int raw, deb;               // last sample; debounced level
    uint32_t raw_since;         // when raw took its present level
    int call;                   // off-hook (between HOOK_OFF and HOOK_ON)
    int in_break;
    uint32_t t_break, t_make, t_off;
    int pulses;
    int digit;                  // HOOK_DIGIT's
    uint32_t break_ms;          // HOOK_FLASH's
    int pulses_bad;             // HOOK_BADPULSE's
} hook_t;

void hook_default_params(hook_params_t *p);
void hook_init(hook_t *h, const hook_params_t *p, uint32_t now, int raw);   // p NULL: the defaults
hook_ev_t hook_feed(hook_t *h, uint32_t now, int raw);
void hook_force(hook_t *h, uint32_t now, int offhook);  // after ring trip: the call starts off-hook
