// hook.c -- see hook.h.
#include "hook.h"

void hook_default_params(hook_params_t *p)
{
    p->debounce_ms = 10;        // KS0835F / Ag1171: de-bounce SHK for 10 ms
    p->pulse_min_ms = 15;       // shorter breaks are noise
    p->pulse_max_ms = 150;      // 10 pps breaks ~60 ms, 20 pps ~33 ms
    p->interdigit_ms = 300;     // dials leave >= 500 ms between digits, makes within a digit ~40 ms
    p->hangup_ms = 600;
    p->seize_guard_ms = 250;
}

void hook_init(hook_t *h, const hook_params_t *p, uint32_t now, int raw)
{
    if (p) h->p = *p; else hook_default_params(&h->p);
    h->raw = h->deb = raw ? 1 : 0;
    h->raw_since = now;
    h->call = h->deb;           // (powered up off-hook: a call already)
    h->in_break = 0;
    h->t_break = h->t_make = h->t_off = now;
    h->pulses = 0;
    h->digit = 0;
    h->break_ms = 0;
    h->pulses_bad = 0;
}

void hook_force(hook_t *h, uint32_t now, int offhook)
{
    h->raw = h->deb = offhook ? 1 : 0;
    h->raw_since = now;
    h->call = h->deb;
    h->in_break = 0;
    h->pulses = 0;
    h->t_off = now;
}

hook_ev_t hook_feed(hook_t *h, uint32_t now, int raw)
{
    raw = raw ? 1 : 0;
    if (raw != h->raw) { h->raw = raw; h->raw_since = now; }

    if (h->raw != h->deb && now - h->raw_since >= h->p.debounce_ms) {
        uint32_t edge = h->raw_since;
        h->deb = h->raw;
        if (h->deb) {                                       // make (off-hook)
            if (!h->call) {
                h->call = 1; h->in_break = 0; h->pulses = 0;
                h->t_off = edge;
                return HOOK_OFF;
            }
            if (h->in_break) {
                uint32_t b = edge - h->t_break;
                h->in_break = 0;
                if (b < h->p.pulse_min_ms) return HOOK_NONE;
                if (h->t_break - h->t_off < h->p.seize_guard_ms && b <= h->p.pulse_max_ms) return HOOK_NONE;
                if (b <= h->p.pulse_max_ms) { h->pulses++; h->t_make = edge; return HOOK_NONE; }
                h->pulses = 0;
                h->break_ms = b;
                return HOOK_FLASH;
            }
        } else if (h->call) {                               // break (on-hook)
            h->in_break = 1;
            h->t_break = edge;
        }
    }

    if (h->call) {
        if (h->in_break && now - h->t_break >= h->p.hangup_ms) {
            h->call = 0; h->in_break = 0; h->pulses = 0;
            return HOOK_ON;
        }
        if (!h->in_break && h->pulses && now - h->t_make >= h->p.interdigit_ms) {
            int n = h->pulses;
            h->pulses = 0;
            if (n > 10) { h->pulses_bad = n; return HOOK_BADPULSE; }
            h->digit = n == 10 ? 0 : n;
            return HOOK_DIGIT;
        }
    }
    return HOOK_NONE;
}
