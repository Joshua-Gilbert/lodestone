// gridline.h -- what the firmware's tasks share.
//
//   line tick (esp_timer, 1 ms)   owns line_t: reads SHK, sets RM and F/R, picks the tone; drains digit_q and cmd_q;
//                                 posts what happens to log_q
//   audio task                    I2S in and out at 8 kHz in 10 ms blocks: DTMF receiver -> digit_q; tone_now -> out
//   log task                      prints log_q on the console
//   console task                  reads commands from the console -> cmd_q (codec settings directly)
#pragma once
#include <stdint.h>
#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"
#include "line.h"

#define GL_RATE 8000
#define GL_BLOCK 80                     // 10 ms

typedef enum { CMD_RING, CMD_STOP, CMD_TONE, CMD_DIGIT, CMD_STATUS } cmd_type_t;
typedef struct { cmd_type_t type; int arg; } cmd_t;

typedef struct {
    line_state_t state;
    int shk, rm, fr;
    tone_id_t tone;
    char digits[16];
    uint32_t t;
} status_t;

typedef enum { LOG_EVENT, LOG_STATUS } log_kind_t;
typedef struct {
    log_kind_t kind;
    union { line_event_t e; status_t s; };
} log_item_t;

extern QueueHandle_t digit_q, cmd_q, log_q;
extern volatile int tone_now;           // tone_id_t, set by the tick, played by the audio task
extern volatile int level_secs;         // console 'level n': the audio task reports for n seconds
extern volatile int tone_trim;          // dB added to the call-progress tones (console 'trim')
extern volatile int busy_boost;         // dB added to busy and reorder on top of that (console 'busy')
extern volatile int in_right;           // the line comes in on the right channel (console 'in r')
extern volatile int line_power;         // 0: the 5 V rail is down (the display stopped answering)
extern volatile int line_power_forced;  // console 'linepower force': ignore the display check (bench only)
extern volatile int slic_on;            // the SLIC powered (console 'slic on|off', through PD)
extern volatile uint32_t log_dropped;

esp_err_t audio_start(void);
void audio_run(void);
void console_start(void);
