// vlink.h -- the voice link: what goes over the USB serial port while a computer runs GRIDLINE's voice calls
// (claude-link/gridvoice).  Frames both ways, at the port's 115200 baud:
//
//   A6h  type  length  payload (0-200 bytes)  check (the low byte of type + length + the payload's sum)
//
// to the computer:  'H' hello, text          'A' 20 ms of the line: how much of the computer's audio is still waiting
//                   'E' an event, text           (2 bytes, high first), then 160 bytes of u-law at 8 kHz
//                   'M' the modem's port's bytes (hayes.h), as if it had the serial port to itself (from voice 2 on)
// from it:          'P' still here           'A' u-law to play, any length
//                   'F' forget what's waiting    'C' a command, text
//                   'M' bytes for the modem's port
//
// The box keeps time: the computer watches the count in 'A' and stays a few hundred ms ahead.
#pragma once
#include <stdint.h>

#define VL_SYNC 0xA6
#define VL_MAX 200
#define VL_FRAME (VL_MAX + 4)

typedef void (*vl_fn)(void *ctx, uint8_t type, const uint8_t *d, int n);
typedef struct {
    int at;                             // bytes of the frame so far
    uint8_t type, len, sum;
    uint8_t d[VL_MAX];
    uint32_t bad;                       // frames thrown away
} vl_rx_t;

int vl_build(uint8_t *out, uint8_t type, const void *d, int n);     // -> the frame's length (out: VL_FRAME bytes)
void vl_feed(vl_rx_t *r, const uint8_t *in, int n, vl_fn fn, void *ctx);
uint8_t ulaw_from(int16_t v);
int16_t ulaw_to(uint8_t u);
