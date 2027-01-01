// vlink.c -- see vlink.h.
#include "vlink.h"
#include <string.h>

int vl_build(uint8_t *out, uint8_t type, const void *d, int n)
{
    if (n > VL_MAX) n = VL_MAX;
    out[0] = VL_SYNC;
    out[1] = type;
    out[2] = (uint8_t)n;
    if (n) memcpy(out + 3, d, (size_t)n);
    uint8_t sum = 0;
    for (int k = 1; k < n + 3; k++) sum = (uint8_t)(sum + out[k]);
    out[n + 3] = sum;
    return n + 4;
}

void vl_feed(vl_rx_t *r, const uint8_t *in, int n, vl_fn fn, void *ctx)
{
    for (int k = 0; k < n; k++) {
        uint8_t c = in[k];
        if (r->at == 0) {
            if (c == VL_SYNC) r->at = 1;
        } else if (r->at == 1) {
            r->type = r->sum = c;
            r->at = c == VL_SYNC ? 1 : 2;
        } else if (r->at == 2) {
            r->len = c;
            r->sum = (uint8_t)(r->sum + c);
            r->at = c > VL_MAX ? 0 : 3;
            if (c > VL_MAX) r->bad++;
        } else if (r->at < 3 + r->len) {
            r->d[r->at++ - 3] = c;
            r->sum = (uint8_t)(r->sum + c);
        } else {
            r->at = 0;
            if (c == r->sum) fn(ctx, r->type, r->d, r->len);
            else r->bad++;
        }
    }
}

uint8_t ulaw_from(int16_t v)            // G.711
{
    int s = v < 0 ? 0x80 : 0, m = v < 0 ? -(int)v : v, e = 7;
    m = (m > 32635 ? 32635 : m) + 132;
    while (e > 0 && !(m & (0x80 << e))) e--;
    return (uint8_t)~(s | e << 4 | (m >> (e + 3) & 15));
}

int16_t ulaw_to(uint8_t u)
{
    u = (uint8_t)~u;
    int m = (((u & 15) << 3) + 132) << (u >> 4 & 7);
    return (int16_t)(u & 0x80 ? 132 - m : m - 132);
}
