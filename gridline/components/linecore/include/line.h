// line.h -- one subscriber line: dial tone, digit collection (DTMF and pulse), the dial plan's answer as ringback,
// busy or reorder, a data call answered by the modem, a voice call to or from the computer, and ringing the phone with ring trip.
//
// line_tick() runs once a millisecond with the SLIC's SHK; it owns the hook decoder and the ring cadence, and
// leaves the SLIC's RM and F/R levels and the tone to send in line_t.rm, .fr and .tone.  DTMF keys come from the
// audio side through line_dtmf().  What happens is reported through the emit callback (line_event_format() writes
// it as a log line).  Nothing here touches hardware or time sources: the tests drive it with simulated time.
#pragma once
#include <stddef.h>
#include <stdint.h>
#include "hook.h"
#include "ring.h"
#include "tonegen.h"

typedef enum {
    LS_IDLE,            // on-hook
    LS_RINGING,         // on-hook, being rung
    LS_DIALTONE,        // off-hook, no digit yet
    LS_DIGITS,          // collecting the number
    LS_RINGBACK,        // the number rings
    LS_DATA,            // the modem has answered: its audio is on the line
    LS_VOICE,           // the computer has answered, or its call has: its audio is on the line
    LS_CELL,            // on a call through the cell phone (cell.h): its audio is on the line
    LS_BUSY,
    LS_REORDER,         // a number not in the plan, or an outside call that can't be placed
    LS_ANSWERED,        // picked up while ringing
    LS_LOCKOUT,         // off-hook too long without hanging up: silence till on-hook
    LS_COUNT
} line_state_t;

typedef enum { ROUTE_RINGBACK = 1, ROUTE_BUSY, ROUTE_REORDER, ROUTE_MODEM, ROUTE_VOICE, ROUTE_CELL, ROUTE_PAIR } route_t;

typedef struct {
    const char *number;
    route_t route;
    const char *what;
} plan_entry_t;

extern const plan_entry_t line_default_plan[];      // ends with {NULL}

typedef enum {
    LE_OFFHOOK,
    LE_ONHOOK,
    LE_FLASH,           // .ms
    LE_DIGIT,           // .digit, .src 'T' (DTMF) or 'P' (pulse)
    LE_BADPULSE,        // .n pulses
    LE_ROUTE,           // .number, .route, .what
    LE_RING,            // .n: the burst starting (from 1)
    LE_RING_TRIP,       // .ms: from SHK rising to ringing stopped
    LE_NO_ANSWER,
    LE_REFUSED,         // ring asked while off-hook
    LE_TIMEOUT,         // .state: the state that timed out
    LE_STATE,           // .state: entered
    LE_CALL,            // the modem's or the computer's number is ringing: .n rings so far (from 1), .route
    LE_IGNORED,         // .digit, .src: a digit after the number was complete
} line_ev_type_t;

typedef struct {
    line_ev_type_t type;
    uint32_t t;
    char digit, src;
    int n;
    uint32_t ms;
    line_state_t state;
    route_t route;
    char number[24];
    const char *what;
} line_event_t;

typedef void (*line_emit_fn)(void *ctx, const line_event_t *e);

typedef struct {
    int modem_rings;                // the modem answers after this many rings (0: never by itself; -1: nobody wants its calls, so 300 is busy)
    int fr_rest;                    // F/R level at rest (the KS0835F's normal polarity)
    uint16_t ringtrip_ms;           // SHK high this long while ringing: answered
    uint32_t dialtone_ms;           // dial tone with no digit: then reorder
    uint32_t interdigit_ms;         // a gap this long ends a number that isn't in the plan
    uint32_t tone_ms;               // ringback, busy or reorder this long: then lockout (0: forever)
    int ring_cycles;                // bursts before no answer (0: till stopped)
    const plan_entry_t *plan;
    hook_params_t hook;
} line_cfg_t;

typedef struct {
    line_cfg_t cfg;
    line_state_t state;
    uint32_t t_state, t_digit, now;
    hook_t hook;
    ring_t ring;
    int trip_run;                   // SHK seen high during ringing ...
    uint32_t trip_since;            // ... since
    char digits[24];
    int ndig;
    route_t route;                  // what the number got
    int calls;                      // rings of that number so far
    line_state_t rings_for;         // what picking up starts: LS_ANSWERED, LS_VOICE (the computer's call) or LS_CELL
    int cell_ok;                    // a cell phone is there to take outside calls (set by the firmware)
    int tone_override;              // -1: none; else a tone_id_t from the bench
    tone_id_t tone;
    int rm, fr;
    line_emit_fn emit;
    void *ctx;
} line_t;

void line_default_cfg(line_cfg_t *c);
void line_init(line_t *l, const line_cfg_t *c, uint32_t now, int shk, line_emit_fn emit, void *ctx);
void line_tick(line_t *l, uint32_t now, int shk);
void line_dtmf(line_t *l, char key);
int line_ring(line_t *l, int cycles);       // -> 0, or -1 (off-hook or already ringing)
void line_ring_stop(line_t *l);
int line_answer(line_t *l);                 // the modem picks up now -> 0, or -1 (its number isn't ringing)
int line_voice_answer(line_t *l);           // the computer picks up -> 0, or -1 (its number isn't ringing)
int line_voice_ring(line_t *l, int cycles); // the computer calls: LS_VOICE when the phone is picked up
int line_cell_ring(line_t *l);              // the cell phone rings: so does the line, till line_cell_stop()
void line_cell_stop(line_t *l);
void line_cell_refuse(line_t *l);           // the outside call couldn't be placed: reorder
void line_hangup(line_t *l);                // the far end of a data, voice or cell call goes: silence till on-hook
const char *line_route_name(route_t r);
void line_tone_override(line_t *l, int tone);   // -1 to give the tone back to the state machine
const char *line_state_name(line_state_t s);
int line_event_format(const line_event_t *e, char *buf, size_t n);
// The dial plan: 1 when digits[] is one of its numbers (a full match ends the number at once); else 0, with
// *route/*what set to what the number gets when a gap ends it.
int line_plan_match(const plan_entry_t *plan, const char *digits, route_t *route, const char **what);
