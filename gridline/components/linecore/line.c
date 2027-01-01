// line.c -- see line.h.
#include "line.h"
#include <stdio.h>
#include <string.h>

// The spec's dial plan so far: 300 is the modem, and 252 is Claude, who answers when a computer runs the voice calls
// (vlink.h) and rings on otherwise.  201, the line's own number in docs/serial-link.md, is busy, as calling yourself
// is: it gives the GRiD's X4 a busy tone to find.  *28 (*BT) lets a phone or computer pair for two minutes.  9 and a number
// goes out through the cell phone, and so does 911; any other number ends after a short gap and gets reorder.
const plan_entry_t line_default_plan[] = {
    {"300", ROUTE_MODEM, "modem"},
    {"252", ROUTE_VOICE, "Claude"},
    {"201", ROUTE_BUSY, "this line"},
    {"*28", ROUTE_PAIR, "pairing"},
    {NULL, 0, NULL},
};

static const char *const state_names[LS_COUNT] = {
    "idle", "ringing", "dialtone", "digits", "ringback", "data", "voice", "cell", "busy", "reorder", "answered", "lockout",
};

const char *line_state_name(line_state_t s) { return (unsigned)s < LS_COUNT ? state_names[s] : "?"; }

const char *line_route_name(route_t r)
{
    return r == ROUTE_RINGBACK ? "ringback" : r == ROUTE_BUSY ? "busy" : r == ROUTE_MODEM ? "modem" : r == ROUTE_VOICE ? "voice" : r == ROUTE_CELL ? "cell" : r == ROUTE_PAIR ? "pairing" : "reorder";
}

void line_default_cfg(line_cfg_t *c)
{
    c->modem_rings = 1;
    c->fr_rest = 0;
    c->ringtrip_ms = 60;
    c->dialtone_ms = 30000;
    c->interdigit_ms = 4000;
    c->tone_ms = 60000;
    c->ring_cycles = 10;
    c->plan = line_default_plan;
    hook_default_params(&c->hook);
}

int line_plan_match(const plan_entry_t *plan, const char *digits, route_t *route, const char **what)
{
    for (const plan_entry_t *e = plan; e && e->number; e++)
        if (!strcmp(e->number, digits)) { *route = e->route; *what = e->what; return 1; }
    int out = digits[0] == '9';                         // (911 too)
    *route = out ? ROUTE_CELL : ROUTE_REORDER;
    *what = out ? "cell phone" : "no such number";
    return 0;
}

// 9 and a whole US number: no need to wait for the gap.  (911 does wait: a slip of the finger can still hang up.)
static int whole(const char *d, int n)
{
    return d[0] == '9' && ((n == 11 && d[1] >= '2' && d[1] <= '9') || (n == 12 && d[1] == '1' && d[2] >= '2' && d[2] <= '9'));
}

static void emit(line_t *l, line_event_t *e)
{
    e->t = l->now;
    if (l->emit) l->emit(l->ctx, e);
}

static void emit_simple(line_t *l, line_ev_type_t type)
{
    line_event_t e;
    memset(&e, 0, sizeof e);
    e.type = type;
    emit(l, &e);
}

static tone_id_t state_tone(line_state_t s)
{
    switch (s) {
    case LS_DIALTONE: return TONE_DIAL;
    case LS_RINGBACK: return TONE_RINGBACK;
    case LS_BUSY: return TONE_BUSY;
    case LS_REORDER: return TONE_REORDER;
    default: return TONE_OFF;
    }
}

static void update_tone(line_t *l)
{
    l->tone = l->tone_override >= 0 ? (tone_id_t)l->tone_override : state_tone(l->state);
}

static void enter(line_t *l, line_state_t s)
{
    l->state = s;
    l->t_state = l->now;
    if (s == LS_DIALTONE || s == LS_IDLE) l->ndig = 0, l->digits[0] = 0;
    update_tone(l);
    line_event_t e;
    memset(&e, 0, sizeof e);
    e.type = LE_STATE;
    e.state = s;
    emit(l, &e);
}

void line_init(line_t *l, const line_cfg_t *c, uint32_t now, int shk, line_emit_fn fn, void *ctx)
{
    memset(l, 0, sizeof *l);
    if (c) l->cfg = *c; else line_default_cfg(&l->cfg);
    l->emit = fn;
    l->ctx = ctx;
    l->now = now;
    l->tone_override = -1;
    hook_init(&l->hook, &l->cfg.hook, now, shk);
    ring_init(&l->ring, l->cfg.fr_rest);
    l->rm = l->ring.rm;
    l->fr = l->ring.fr;
    enter(l, shk ? LS_DIALTONE : LS_IDLE);
}

static void route(line_t *l)
{
    route_t r;
    const char *what;
    line_plan_match(l->cfg.plan, l->digits, &r, &what);
    if (r == ROUTE_CELL && !l->cell_ok) { r = ROUTE_REORDER; what = "no cell phone connected"; }
    if (r == ROUTE_MODEM && l->cfg.modem_rings < 0) { r = ROUTE_BUSY; what = "no computer at the modem"; }
    line_event_t e;
    memset(&e, 0, sizeof e);
    e.type = LE_ROUTE;
    e.route = r;
    e.what = what;
    snprintf(e.number, sizeof e.number, "%s", l->digits);
    emit(l, &e);
    l->route = r;
    l->calls = 0;
    enter(l, r == ROUTE_RINGBACK || r == ROUTE_MODEM || r == ROUTE_VOICE ? LS_RINGBACK : r == ROUTE_BUSY ? LS_BUSY
             : r == ROUTE_CELL ? LS_CELL : r == ROUTE_PAIR ? LS_LOCKOUT : LS_REORDER);
}

static void digit(line_t *l, char d, char src)
{
    line_event_t e;
    memset(&e, 0, sizeof e);
    e.digit = d;
    e.src = src;
    if (l->state == LS_VOICE || l->state == LS_CELL) { e.type = LE_DIGIT; emit(l, &e); return; }   // (for the other end)
    if (l->state != LS_DIALTONE && l->state != LS_DIGITS) {
        if (l->state != LS_IDLE && l->state != LS_RINGING) { e.type = LE_IGNORED; emit(l, &e); }
        return;
    }
    e.type = LE_DIGIT;
    emit(l, &e);
    if (l->ndig < (int)sizeof l->digits - 1) {
        l->digits[l->ndig++] = d;
        l->digits[l->ndig] = 0;
    }
    l->t_digit = l->now;
    if (l->state == LS_DIALTONE) enter(l, LS_DIGITS);
    route_t r;
    const char *what;
    if (line_plan_match(l->cfg.plan, l->digits, &r, &what) || whole(l->digits, l->ndig) || l->ndig >= (int)sizeof l->digits - 1) route(l);
}

void line_dtmf(line_t *l, char key) { digit(l, key, 'T'); }

int line_ring(line_t *l, int cycles)
{
    if (l->state != LS_IDLE) {
        emit_simple(l, LE_REFUSED);
        return -1;
    }
    ring_start(&l->ring, l->now, cycles ? cycles : l->cfg.ring_cycles);
    l->trip_run = 0;
    l->rings_for = LS_ANSWERED;
    enter(l, LS_RINGING);
    return 0;
}

int line_voice_ring(line_t *l, int cycles)
{
    if (line_ring(l, cycles)) return -1;
    l->rings_for = LS_VOICE;
    return 0;
}

int line_cell_ring(line_t *l)
{
    if (line_ring(l, 0)) return -1;
    l->ring.cycles = 0;                                 // (till stopped)
    l->rings_for = LS_CELL;
    return 0;
}

void line_cell_stop(line_t *l) { if (l->rings_for == LS_CELL) line_ring_stop(l); }

void line_cell_refuse(line_t *l) { if (l->state == LS_CELL) enter(l, LS_REORDER); }

int line_voice_answer(line_t *l)
{
    if (l->state != LS_RINGBACK || l->route != ROUTE_VOICE) return -1;
    enter(l, LS_VOICE);
    return 0;
}

void line_ring_stop(line_t *l)
{
    if (l->state != LS_RINGING) return;
    ring_stop(&l->ring);
    l->rm = l->ring.rm;
    l->fr = l->ring.fr;
    enter(l, LS_IDLE);
}

int line_answer(line_t *l)
{
    if (l->state != LS_RINGBACK || l->route != ROUTE_MODEM) return -1;
    enter(l, LS_DATA);
    return 0;
}

void line_hangup(line_t *l)
{
    if (l->state == LS_DATA || l->state == LS_VOICE || l->state == LS_CELL) enter(l, LS_LOCKOUT);
}

void line_tone_override(line_t *l, int tone)
{
    l->tone_override = tone < 0 || tone >= TONE_COUNT ? -1 : tone;
    update_tone(l);
}

static void timeout(line_t *l, line_state_t next)
{
    line_event_t e;
    memset(&e, 0, sizeof e);
    e.type = LE_TIMEOUT;
    e.state = l->state;
    emit(l, &e);
    enter(l, next);
}

static void tick_ringing(line_t *l, int shk)
{
    // Ring trip: SHK high for ringtrip_ms, in a burst or between bursts.  The hook decoder is set off-hook
    // directly, so the call starts at once instead of after its own debounce.
    if (shk) {
        if (!l->trip_run) { l->trip_run = 1; l->trip_since = l->now; }
        if (l->now - l->trip_since >= l->cfg.ringtrip_ms) {
            ring_stop(&l->ring);
            hook_force(&l->hook, l->now, 1);
            line_event_t e;
            memset(&e, 0, sizeof e);
            e.type = LE_RING_TRIP;
            e.ms = l->now - l->trip_since;
            emit(l, &e);
            enter(l, l->rings_for);
            return;
        }
    } else {
        l->trip_run = 0;
    }
    ring_ev_t re = ring_tick(&l->ring, l->now);
    if (re == RING_BURST) {
        line_event_t e;
        memset(&e, 0, sizeof e);
        e.type = LE_RING;
        e.n = l->ring.burst + 1;
        emit(l, &e);
    } else if (re == RING_END) {
        emit_simple(l, LE_NO_ANSWER);
        enter(l, LS_IDLE);
    }
}

void line_tick(line_t *l, uint32_t now, int shk)
{
    l->now = now;
    shk = shk ? 1 : 0;

    if (l->state == LS_RINGING) {
        tick_ringing(l, shk);
        if (l->state == LS_RINGING) l->hook.raw = l->hook.deb = 0, l->hook.raw_since = now;
        l->rm = l->ring.rm;
        l->fr = l->ring.fr;
        return;
    }
    l->rm = 0;
    l->fr = l->cfg.fr_rest;

    hook_ev_t h = hook_feed(&l->hook, now, shk);
    line_event_t e;
    memset(&e, 0, sizeof e);
    switch (h) {
    case HOOK_OFF:
        emit_simple(l, LE_OFFHOOK);
        enter(l, LS_DIALTONE);
        return;
    case HOOK_ON:
        emit_simple(l, LE_ONHOOK);
        enter(l, LS_IDLE);
        return;
    case HOOK_FLASH:
        e.type = LE_FLASH;
        e.ms = l->hook.break_ms;
        emit(l, &e);
        if (l->state != LS_CELL) enter(l, LS_DIALTONE);     // (there it's the other call's)
        return;
    case HOOK_DIGIT:
        digit(l, (char)('0' + l->hook.digit), 'P');
        return;
    case HOOK_BADPULSE:
        e.type = LE_BADPULSE;
        e.n = l->hook.pulses_bad;
        emit(l, &e);
        return;
    case HOOK_NONE:
        break;
    }

    uint32_t in_state = now - l->t_state;
    switch (l->state) {
    case LS_DIALTONE:
        if (l->cfg.dialtone_ms && in_state >= l->cfg.dialtone_ms) timeout(l, LS_REORDER);
        break;
    case LS_DIGITS:
        if (l->cfg.interdigit_ms && now - l->t_digit >= l->cfg.interdigit_ms) route(l);
        break;
    case LS_RINGBACK:
        if (l->route == ROUTE_MODEM || l->route == ROUTE_VOICE) {       // a ring: 2 s of ringback, 4 s of silence
            if (in_state >= (uint32_t)l->calls * 6000) {
                e.type = LE_CALL;
                e.route = l->route;
                e.n = ++l->calls;
                emit(l, &e);
            }
            int want = l->route == ROUTE_MODEM ? l->cfg.modem_rings : 0;
            if (want > 0 && in_state >= (uint32_t)(want - 1) * 6000 + 2000) { line_answer(l); break; }
        }
        // fall through
    case LS_BUSY:
    case LS_REORDER:
        if (l->cfg.tone_ms && in_state >= l->cfg.tone_ms) timeout(l, LS_LOCKOUT);
        break;
    default:
        break;
    }
}

int line_event_format(const line_event_t *e, char *buf, size_t n)
{
    unsigned s = e->t / 1000, ms = e->t % 1000;
    switch (e->type) {
    case LE_OFFHOOK: return snprintf(buf, n, "%u.%03u HOOK off", s, ms);
    case LE_ONHOOK: return snprintf(buf, n, "%u.%03u HOOK on", s, ms);
    case LE_FLASH: return snprintf(buf, n, "%u.%03u HOOK flash %u ms", s, ms, (unsigned)e->ms);
    case LE_DIGIT:
        return snprintf(buf, n, "%u.%03u DIGIT %c (%s)", s, ms, e->digit, e->src == 'P' ? "pulse" : "DTMF");
    case LE_IGNORED:
        return snprintf(buf, n, "%u.%03u DIGIT %c (%s) ignored", s, ms, e->digit, e->src == 'P' ? "pulse" : "DTMF");
    case LE_BADPULSE: return snprintf(buf, n, "%u.%03u PULSE %d pulses: not a digit", s, ms, e->n);
    case LE_ROUTE: {
        return snprintf(buf, n, "%u.%03u NUMBER %s -> %s (%s)", s, ms, e->number, line_route_name(e->route),
                        e->what ? e->what : "");
    }
    case LE_CALL: return snprintf(buf, n, "%u.%03u %s its number is ringing (%d)", s, ms, e->route == ROUTE_VOICE ? "CLAUDE" : "MODEM", e->n);
    case LE_RING: return snprintf(buf, n, "%u.%03u RING burst %d", s, ms, e->n);
    case LE_RING_TRIP: return snprintf(buf, n, "%u.%03u RING answered: stopped %u ms after SHK", s, ms, (unsigned)e->ms);
    case LE_NO_ANSWER: return snprintf(buf, n, "%u.%03u RING no answer", s, ms);
    case LE_REFUSED: return snprintf(buf, n, "%u.%03u RING refused: not on-hook and idle", s, ms);
    case LE_TIMEOUT: return snprintf(buf, n, "%u.%03u TIMEOUT in %s", s, ms, line_state_name(e->state));
    case LE_STATE: return snprintf(buf, n, "%u.%03u STATE %s", s, ms, line_state_name(e->state));
    }
    return snprintf(buf, n, "%u.%03u ?", s, ms);
}
