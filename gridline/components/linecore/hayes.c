// hayes.c -- see hayes.h.
#include "hayes.h"
#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static void act(hayes_t *h, hayes_act_type_t type, const void *d, int n)
{
    hayes_act_t a = {type, d, n};
    h->act(h->ctx, &a);
}

static void result(hayes_t *h, int code, const char *text)
{
    char b[40];
    if (h->quiet) return;
    int n = h->verbose ? snprintf(b, sizeof b, "\r\n%s\r\n", text) : snprintf(b, sizeof b, "%d\r", code);
    act(h, HA_OUT, b, n);
}

static void defaults(hayes_t *h)
{
    h->echo = h->verbose = 1;
    h->quiet = 0;
    h->s0 = 1;                      // answers by itself, as the box should with nobody setting it up
}

void hayes_init(hayes_t *h, void (*fn)(void *, const hayes_act_t *), void *ctx)
{
    memset(h, 0, sizeof *h);
    h->act = fn;
    h->ctx = ctx;
    h->baud = 300;
    defaults(h);
}

static void hang(hayes_t *h)
{
    h->call = h->online = 0;
    act(h, HA_HANGUP, NULL, 0);
}

static int number(const char **p)
{
    int v = 0;
    while (isdigit((unsigned char)**p)) { if (v < 1000) v = v * 10 + (**p - '0'); (*p)++; }
    return v;
}

static void command(hayes_t *h, uint32_t now)
{
    char *s = h->line;
    while (*s == ' ') s++;
    for (char *c = s; *c; c++) *c = (char)toupper((unsigned char)*c);
    if (!strcmp(s, "CONSOLE")) { act(h, HA_CONSOLE, NULL, 0); return; }
    if (s[0] != 'A' || s[1] != 'T') return;             // not ours (part of a frame, after a call dropped)
    const char *p = s + 2;
    while (*p) {
        char c = *p++;
        if (c == ' ') continue;
        if (c == '&') {                                 // &C &D &F &K ...: taken, and nothing to do
            if (!isalpha((unsigned char)*p)) { result(h, 4, "ERROR"); return; }
            char k = *p++;
            number(&p);
            if (k == 'F') { defaults(h); act(h, HA_S0, NULL, h->s0); }
            continue;
        }
        if (c == 'S') {
            int r = number(&p);
            if (*p == '?') {
                char b[24];
                p++;
                act(h, HA_OUT, b, snprintf(b, sizeof b, "\r\n%03d\r\n", r == 0 ? h->s0 : 0));
            } else if (*p == '=') {
                p++;
                int v = number(&p);
                if (r == 0) { h->s0 = v > 9 ? 9 : v; act(h, HA_S0, NULL, h->s0); }
            } else {
                result(h, 4, "ERROR");
                return;
            }
            continue;
        }
        if (c == 'A') { act(h, HA_ANSWER, NULL, 0); return; }       // (CONNECT or NO CARRIER comes later)
        if (c == 'D') { result(h, 3, "NO CARRIER"); return; }       // this end only answers
        int v = number(&p);
        switch (c) {
        case 'Z': hang(h); defaults(h); act(h, HA_S0, NULL, h->s0); break;
        case 'H': hang(h); break;
        case 'E': h->echo = v != 0; break;
        case 'V': h->verbose = v != 0; break;
        case 'Q': h->quiet = v != 0; break;
        case 'I': act(h, HA_OUT, "\r\nGRIDLINE\r\n", 12); break;
        case 'O':
            if (!h->call) { result(h, 3, "NO CARRIER"); return; }
            hayes_connect(h, now, h->baud);
            return;
        case 'B': case 'L': case 'M': case 'X': break;
        default: result(h, 4, "ERROR"); return;
        }
    }
    result(h, 0, "OK");
}

void hayes_input(hayes_t *h, uint32_t now, const uint8_t *d, int n)
{
    if (n <= 0) return;
    if (h->online) {
        // +++ with silence around it: all three, and nothing else, since the guard.  They go to the caller too.
        if (now - h->t_rx >= HAYES_GUARD_MS) h->plus = 0;
        else if (!h->plus) h->plus = -1;
        for (int k = 0; k < n; k++) h->plus = h->plus >= 0 && d[k] == '+' && h->plus < 3 ? h->plus + 1 : -1;
        h->t_rx = now;
        act(h, HA_LINE, d, n);
        return;
    }
    h->t_rx = now;
    for (int k = 0; k < n; k++) {
        char c = (char)d[k];
        if (h->echo) act(h, HA_OUT, &d[k], 1);
        if (c == '\r' || c == '\n') {
            h->line[h->len] = 0;
            int run = h->len > 0 && !h->over;
            h->len = h->over = 0;
            if (run) command(h, now);
        } else if (c == 8 || c == 127) {
            if (h->len) h->len--;
        } else if (h->len < (int)sizeof h->line - 1) {
            h->line[h->len++] = c;
        } else {
            h->over = 1;
        }
    }
}

void hayes_tick(hayes_t *h, uint32_t now)
{
    if (!h->online || h->plus != 3 || now - h->t_rx < HAYES_GUARD_MS) return;
    h->plus = 0;
    h->online = 0;                                      // command mode; the call stays up
    h->len = h->over = 0;
    result(h, 0, "OK");
}

void hayes_ring(hayes_t *h) { if (!h->call) result(h, 2, "RING"); }

void hayes_connect(hayes_t *h, uint32_t now, int baud)
{
    char b[24];
    h->baud = baud;
    snprintf(b, sizeof b, "CONNECT %d", baud);
    result(h, 1, b);
    h->call = h->online = 1;
    h->plus = -1;
    h->t_rx = now;
}

void hayes_no_carrier(hayes_t *h)
{
    h->call = h->online = 0;
    h->len = h->over = 0;
    result(h, 3, "NO CARRIER");
}
