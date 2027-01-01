// gridline.h -- what the firmware's tasks share.
//
//   line tick (esp_timer, 1 ms)   owns line_t: reads SHK, sets RM and F/R, picks the tone; drains digit_q and cmd_q;
//                                 posts what happens to log_q
//   audio task                    I2S in and out at 8 kHz in 10 ms blocks: DTMF receiver -> digit_q; tone_now -> out
//   log task                      prints log_q on the console
//   bt task (bt.c)                the cell phone's calls (cell.c); the stack's own tasks bring it their news on bt_q
//   port task (console.c)         owns the serial port, USB's or Bluetooth's, whichever spoke last: the bench console, or, once a computer sends it an AT
//                                 command, the modem's port (hayes.c), or the voice link (vlink.h); reads dte_q, from_line; writes cmd_q, to_line
//
// A data call: the tick enters LS_DATA and sets modem_on; the audio task runs the modem on the line and reports to
// dte_q; the bytes go through to_line and from_line.  Whichever end goes, the audio task posts DE_END last.
//
// A cell call (LS_CELL) sets cell_on: the audio task trades blocks with bt.c.
//
// A voice call (LS_VOICE) sets voice_on instead: to_line and from_line carry u-law, 160 bytes each 20 ms from the line.
#pragma once
#include <stdint.h>
#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"
#include "freertos/stream_buffer.h"
#include "line.h"

#define GL_RATE 8000
#define GL_BLOCK 80                     // 10 ms

typedef enum { CMD_RING, CMD_STOP, CMD_TONE, CMD_DIGIT, CMD_STATUS, CMD_ANSWER, CMD_HANGUP, CMD_RINGS, CMD_VOICE_ANSWER, CMD_VOICE_RING,
               CMD_CELL_RING, CMD_CELL_STOP, CMD_CELL_OVER, CMD_CELL_REFUSE } cmd_type_t;
typedef struct { cmd_type_t type; int arg; } cmd_t;

typedef struct {
    line_state_t state;
    int shk, rm, fr;
    tone_id_t tone;
    char digits[24];
    uint32_t t;
} status_t;

typedef enum { LOG_EVENT, LOG_STATUS } log_kind_t;
typedef struct {
    log_kind_t kind;
    union { line_event_t e; status_t s; };
} log_item_t;

typedef enum { DE_RING, DE_CONNECT, DE_HEARD, DE_RETRAIN, DE_END, DE_LINE } dte_ev_type_t;
typedef struct {
    dte_ev_type_t type;
    int n;                              // DE_RING: rings so far; DE_CONNECT: baud
    float dbfs, hz;                     // DE_CONNECT, DE_HEARD: the caller's side
    int sent;                           // DE_HEARD: our tone, Hz ...
    float echo;                         // ... and how it comes back
    float snr;                          // DE_CONNECT, DE_RETRAIN: the caller's signal over its noise, dB (0 at 300)
    const char *why;                    // DE_END
    line_event_t e;                     // DE_LINE: what the line did, for the voice link
} dte_ev_t;

extern QueueHandle_t digit_q, cmd_q, log_q, dte_q;
extern StreamBufferHandle_t to_line, from_line;     // a data call's bytes
extern volatile int modem_on;           // the modem has the line (the tick, from LS_DATA)
extern volatile int modem_baud;         // 0: no caller connected
extern volatile int modem_snr;          // dB, at 1200 and 2400 (0: not connected, or at 300)
extern volatile int modem_us;           // the longest the modem has taken over a 10 ms block, this call
extern volatile int modem_how;          // modem_answer_t for the next call (console 'answertone')
extern volatile int modem_dbm0;         // our carrier's level (console 'carrier')
extern volatile int voice_port;         // a computer runs the voice calls over the port
extern volatile int voice_on;           // a voice call has the line (the tick, from LS_VOICE)
extern volatile int voice_flush;        // drop the audio waiting in to_line (the audio task clears it)
extern volatile int cell_on;            // a cell phone's call has the line (the tick, from LS_CELL)
extern volatile int cell_link_up;       // a cell phone is connected (the bt task)
extern volatile int missed_call;        // Claude rang and nobody answered: the display says so till the next call
extern volatile int voice_erle;         // dB of echo cancelled
extern volatile int port_quiet;         // a computer has the port: nothing but the modem's own words on it
extern volatile int tone_now;           // tone_id_t, set by the tick, played by the audio task
extern volatile int level_secs;         // console 'level n': the audio task reports for n seconds
extern volatile int tone_trim;          // dB added to the call-progress tones (console 'trim')
extern volatile int out_volume;         // the codec's, 0-33: console 'vol'
extern volatile int busy_boost;         // dB added to busy and reorder on top of that (console 'busy')
extern volatile int in_right;           // the line comes in on the right channel (console 'in r')
extern volatile int line_power;         // 0: the 5 V rail is down (the display stopped answering)
extern volatile int line_power_forced;  // console 'linepower force': ignore the display check (bench only)
extern volatile int slic_on;            // the SLIC powered (console 'slic on|off', through PD)
extern volatile uint32_t log_dropped;

void port_text(const char *s, size_t n);    // to whichever port has the console (console.c)
void say(const char *fmt, ...) __attribute__((format(printf, 1, 2)));    // to the console, unless port_quiet

esp_err_t audio_start(void);
void audio_run(void);
void console_start(void);
