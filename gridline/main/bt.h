// bt.h -- GRIDLINE's Bluetooth: a cell phone (as a hands-free kit, for outside calls: cell.h) and a computer's serial
// port (the same console, modem port and voice link as on USB).  A build without GRIDLINE_BT has none of it.
#pragma once
#include <stddef.h>
#include <stdint.h>
#include "line.h"

typedef struct {                        // for the display
    uint32_t code;                      // the number to compare while something pairs (0: none yet)
    uint8_t pairing;                    // the window is open
    uint8_t cell, port;                 // connected
    char caller[24];                    // of the call that's ringing
} bt_state_t;

void bt_start(void);
void bt_status(bt_state_t *s);
void bt_command(char *arg, void (*out)(const char *fmt, ...));      // console 'bt ...'
void cell_command(char *arg, char *arg2, void (*out)(const char *fmt, ...));     // console 'cell ...'
void bt_line(const line_event_t *e);    // from the line's tick

// the serial port
extern volatile int bt_port_up;
int bt_port_read(uint8_t *b, int n);    // what has come, without waiting
void bt_port_write(const void *d, size_t n);
void bt_port_pump(void);                // the port task's: sends what's waiting

// a cell call's sound, from the audio task: 80 samples a time
void bt_audio(const int16_t *up, int16_t *down, int n);
void bt_audio_flush(void);
