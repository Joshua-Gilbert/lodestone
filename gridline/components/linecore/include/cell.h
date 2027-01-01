// cell.h -- outside calls: the line as an extension of a cell phone, which sees a Bluetooth hands-free kit.  No
// hardware here: the phone's indicators and the line's events come in, and what to do about them goes out through act().
//
//   it rings               the line rings while the phone does; picking up answers.  Answered on the phone itself, or
//                          given up: the ringing stops
//   9 and a number, 911    the phone places the call.  9 alone takes over the call the phone is already on
//   hanging up             ends the call.  If the other end goes first, the line is silent till on-hook
//   a call of the phone's own   isn't ours: its sound is handed back to the phone
#pragma once
#include <stdint.h>
#include "line.h"

typedef enum {
    CA_LINE_RING,       // ring the line till told to stop
    CA_LINE_STOP,
    CA_LINE_OVER,       // the call is over: line_hangup()
    CA_LINE_REFUSE,     // it couldn't be placed: line_cell_refuse()
    CA_ANSWER,          // the phone: answer ...
    CA_HANGUP,          // ... hang up (or refuse, or stop dialing) ...
    CA_DIAL,            // ... dial .arg ...
    CA_KEY,             // ... send the key .arg[0] to the other end ...
    CA_SWAP,            // ... change to the waiting or held call ...
    CA_AUDIO_ON,        // ... and bring the call's sound here, or give it back
    CA_AUDIO_OFF,
} cell_act_t;

typedef enum { SETUP_NONE, SETUP_INCOMING, SETUP_DIALING, SETUP_ALERTING } cell_setup_t;    // HFP's callsetup

typedef struct {
    // the phone, as it reports itself
    int link, call, held, audio;
    cell_setup_t setup;
    char caller[24];
    // us
    int ring_on;                        // incoming calls ring the line
    int ringing;                        // ... and one is
    int ours;                           // the line is on a call of the phone's
    int seen;                           // ... which its indicators have shown
    uint32_t wait;                      // ... or have this long to
    uint32_t t_ours, t_gone, t_audio, t_try;
    int gone, stray;
    line_state_t line;
    void (*act)(void *ctx, cell_act_t a, const char *arg);
    void *ctx;
} cell_t;

void cell_init(cell_t *c, void (*act)(void *, cell_act_t, const char *), void *ctx);
void cell_link(cell_t *c, int up);
void cell_failed(cell_t *c);                            // the phone answered a command with an error
void cell_line(cell_t *c, uint32_t now, const line_event_t *e);
void cell_tick(cell_t *c, uint32_t now);                // every 20 ms or so, and after the phone's fields change
