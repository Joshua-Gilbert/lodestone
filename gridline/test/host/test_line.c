// test_line.c -- the call state machine, driven the way the firmware drives it: a 1 ms tick with SHK, and the line's
// audio (the phone's DTMF, plus an echo of our own tone through the SLIC's hybrid) through the real DTMF receiver.
#include "check.h"
#include "dtmf.h"
#include "line.h"
#include "tonegen.h"

static const double row_f[4] = {697, 770, 852, 941}, col_f[4] = {1209, 1336, 1477, 1633};
static const char *keys = "123A456B789C*0#D";

typedef struct {
    line_t l;
    dtmf_t d;
    tonegen_t g;
    uint32_t t;
    int shk;
    char key;                   // the phone's key down (0: none)
    double kph;                 // its phase
    // what came out
    char log[4096];
    int nlog;
    int offs, ons, routes, trips, calls, noans, refused, timeouts;
    route_t last_route;
    uint32_t trip_ms, t_shk_rise, t_rm_low;
    int max_rm_after_shk;       // ms that RM stayed high after SHK rose
    int rm_seen, fr_edges;
    int prev_fr;
    char digits[32];
    int nd;
} sim_t;

static void on_event(void *ctx, const line_event_t *e)
{
    sim_t *s = ctx;
    char b[128];
    line_event_format(e, b, sizeof b);
    int n = snprintf(s->log + s->nlog, sizeof s->log - s->nlog, "%s\n", b);
    if (n > 0 && s->nlog + n < (int)sizeof s->log) s->nlog += n;
    switch (e->type) {
    case LE_OFFHOOK: s->offs++; break;
    case LE_ONHOOK: s->ons++; break;
    case LE_ROUTE: s->routes++; s->last_route = e->route; break;
    case LE_RING_TRIP: s->trips++; s->trip_ms = e->ms; break;
    case LE_NO_ANSWER: s->noans++; break;
    case LE_CALL: s->calls++; break;
    case LE_REFUSED: s->refused++; break;
    case LE_TIMEOUT: s->timeouts++; break;
    case LE_DIGIT: if (s->nd < 31) s->digits[s->nd++] = e->digit, s->digits[s->nd] = 0; break;
    default: break;
    }
}

static void sim_init(sim_t *s, const line_cfg_t *cfg)
{
    memset(s, 0, sizeof *s);
    line_init(&s->l, cfg, 0, 0, on_event, s);
    dtmf_init(&s->d, RATE, NULL);
    tonegen_init(&s->g, RATE);
    s->prev_fr = s->l.fr;
}

// Run ms milliseconds: each ms, 8 samples of line audio into the DTMF receiver, then the line's tick.
static void run(sim_t *s, int ms)
{
    for (int i = 0; i < ms; i++, s->t++) {
        int16_t echo[8], x[8];
        tonegen_set(&s->g, s->l.tone);
        tonegen_fill(&s->g, echo, 8);
        for (int k = 0; k < 8; k++) {
            double v = echo[k] * 0.0316;                    // our tone back through the hybrid, 30 dB down
            if (s->key && s->shk) {
                const char *p = strchr(keys, s->key);
                int j = (int)(p - keys);
                double t = s->kph / RATE;
                v += 32767 * 0.32 * sin(2 * M_PI * row_f[j / 4] * t) + 32767 * 0.40 * sin(2 * M_PI * col_f[j % 4] * t);
            }
            s->kph += 1;
            x[k] = (int16_t)v;
        }
        char kb[4];
        int m = dtmf_feed(&s->d, x, 8, kb, 4);
        for (int j = 0; j < m; j++) line_dtmf(&s->l, kb[j]);
        line_tick(&s->l, s->t, s->shk);
        if (s->l.rm) s->rm_seen++;
        if (s->l.fr != s->prev_fr) s->fr_edges++;
        s->prev_fr = s->l.fr;
    }
}

static void off_hook(sim_t *s) { s->shk = 1; run(s, 300); }
static void on_hook(sim_t *s) { s->shk = 0; run(s, 1000); }

static void press(sim_t *s, const char *num, int on, int off)
{
    for (; *num; num++) {
        s->key = *num; s->kph = 0;
        run(s, on);
        s->key = 0;
        run(s, off);
    }
}

static void pulse(sim_t *s, const char *num)
{
    for (; *num; num++) {
        int n = *num == '0' ? 10 : *num - '0';
        for (int i = 0; i < n; i++) { s->shk = 0; run(s, 60); s->shk = 1; run(s, 40); }
        run(s, 700);
    }
}

#define STATE_IS(s, st) CHECK((s)->l.state == (st), "state %s, want %s\n%s", line_state_name((s)->l.state), \
                              line_state_name(st), (s)->log)

void test_line(void)
{
    sim_t s;

    g_test = "line dial tone";
    sim_init(&s, NULL);
    STATE_IS(&s, LS_IDLE);
    CHECK(s.l.tone == TONE_OFF, "tone %s on-hook", tone_name(s.l.tone));
    s.shk = 1;
    run(&s, 30);
    STATE_IS(&s, LS_DIALTONE);
    CHECK(s.l.tone == TONE_DIAL, "tone %s off-hook", tone_name(s.l.tone));
    on_hook(&s);
    STATE_IS(&s, LS_IDLE);
    CHECK(s.l.tone == TONE_OFF && s.ons == 1, "after hang-up: tone %s, %d on", tone_name(s.l.tone), s.ons);

    g_test = "line DTMF 300";
    sim_init(&s, NULL);
    off_hook(&s);
    press(&s, "3", 100, 100);
    STATE_IS(&s, LS_DIGITS);
    CHECK(s.l.tone == TONE_OFF, "dial tone still on after the first digit (%s)", tone_name(s.l.tone));
    press(&s, "00", 100, 100);
    STATE_IS(&s, LS_RINGBACK);
    CHECK(!strcmp(s.digits, "300"), "digits \"%s\"", s.digits);
    CHECK(s.l.tone == TONE_RINGBACK, "tone %s", tone_name(s.l.tone));
    run(&s, 1500);
    STATE_IS(&s, LS_RINGBACK);
    run(&s, 600);                                           // one ring, then the modem answers
    STATE_IS(&s, LS_DATA);
    CHECK(s.l.tone == TONE_OFF && s.calls == 1, "tone %s, %d rings", tone_name(s.l.tone), s.calls);
    run(&s, 120000);                                        // for as long as the call lasts
    STATE_IS(&s, LS_DATA);
    line_hangup(&s.l);
    STATE_IS(&s, LS_LOCKOUT);
    on_hook(&s);
    STATE_IS(&s, LS_IDLE);

    g_test = "line modem not answering by itself";
    sim_init(&s, NULL);
    s.l.cfg.modem_rings = 0;
    CHECK(line_answer(&s.l) == -1, "answered with nothing ringing");
    off_hook(&s);
    press(&s, "300", 100, 100);
    run(&s, 19000);
    STATE_IS(&s, LS_RINGBACK);
    CHECK(s.calls == 4, "%d rings in 19 s", s.calls);
    CHECK(line_answer(&s.l) == 0, "ATA refused");
    STATE_IS(&s, LS_DATA);
    on_hook(&s);
    STATE_IS(&s, LS_IDLE);
    s.l.cfg.modem_rings = -1;                               // nobody at the modem's port
    off_hook(&s);
    press(&s, "300", 100, 100);
    STATE_IS(&s, LS_BUSY);
    CHECK(line_answer(&s.l) == -1, "answered a busy number");
    on_hook(&s);
    s.l.cfg.modem_rings = 2;
    off_hook(&s);
    press(&s, "300", 100, 100);
    run(&s, 7500);
    STATE_IS(&s, LS_RINGBACK);
    run(&s, 500);
    STATE_IS(&s, LS_DATA);
    on_hook(&s);
    off_hook(&s);
    press(&s, "252", 100, 100);                             // Claude's number rings till a computer answers
    CHECK(line_answer(&s.l) == -1, "the modem answered 252");
    run(&s, 20000);
    STATE_IS(&s, LS_RINGBACK);
    CHECK(line_voice_answer(&s.l) == 0, "the computer couldn't answer 252");
    STATE_IS(&s, LS_VOICE);
    CHECK(s.l.tone == TONE_OFF, "tone %s", tone_name(s.l.tone));
    press(&s, "3", 100, 100);
    STATE_IS(&s, LS_VOICE);
    line_hangup(&s.l);
    STATE_IS(&s, LS_LOCKOUT);
    CHECK(line_voice_ring(&s.l, 3) == -1, "it rang a phone off the hook");
    on_hook(&s);
    CHECK(line_voice_ring(&s.l, 3) == 0, "the computer couldn't ring");
    run(&s, 1000);
    s.shk = 1;
    run(&s, 200);
    STATE_IS(&s, LS_VOICE);
    on_hook(&s);
    STATE_IS(&s, LS_IDLE);
    CHECK(line_ring(&s.l, 3) == 0, "ring");
    run(&s, 1000);
    s.shk = 1;
    run(&s, 200);
    STATE_IS(&s, LS_ANSWERED);                              // (anybody else's ring is still just answered)
    on_hook(&s);

    g_test = "line DTMF 201 busy";
    sim_init(&s, NULL);
    off_hook(&s);
    press(&s, "201", 70, 70);
    STATE_IS(&s, LS_BUSY);
    CHECK(s.l.tone == TONE_BUSY, "tone %s", tone_name(s.l.tone));

    g_test = "line other number";                          // ends on a gap
    sim_init(&s, NULL);
    off_hook(&s);
    press(&s, "2535550100", 70, 70);
    STATE_IS(&s, LS_DIGITS);
    CHECK(s.routes == 0, "routed before the gap");
    run(&s, 3500);
    STATE_IS(&s, LS_DIGITS);
    run(&s, 1000);
    STATE_IS(&s, LS_REORDER);
    CHECK(s.last_route == ROUTE_REORDER && !strcmp(s.digits, "2535550100"), "route %d, digits \"%s\"",
          s.last_route, s.digits);
    press(&s, "55", 70, 70);
    CHECK(s.nd == 10, "digits after the number was complete were taken (%s)", s.digits);

    g_test = "line prefix of a number";                    // "30" then a gap: not 300
    sim_init(&s, NULL);
    off_hook(&s);
    press(&s, "30", 70, 70);
    run(&s, 4100);
    STATE_IS(&s, LS_REORDER);

    g_test = "line pulse 201";
    sim_init(&s, NULL);
    off_hook(&s);
    pulse(&s, "201");
    STATE_IS(&s, LS_BUSY);
    CHECK(!strcmp(s.digits, "201") && s.ons == 0, "pulse digits \"%s\", %d hang-ups", s.digits, s.ons);

    g_test = "line pulse 300";
    sim_init(&s, NULL);
    off_hook(&s);
    pulse(&s, "300");
    STATE_IS(&s, LS_RINGBACK);

    g_test = "line slow dialing";                         // up to the 4 s gap
    sim_init(&s, NULL);
    off_hook(&s);
    press(&s, "3", 100, 100);
    run(&s, 3600);
    press(&s, "0", 100, 100);                              // 3.7 s between digits: still one number
    run(&s, 3600);
    press(&s, "0", 100, 100);
    STATE_IS(&s, LS_RINGBACK);

    g_test = "line dial tone timeout";
    sim_init(&s, NULL);
    off_hook(&s);
    run(&s, 30000);
    STATE_IS(&s, LS_REORDER);
    run(&s, 60000);
    STATE_IS(&s, LS_LOCKOUT);
    CHECK(s.l.tone == TONE_OFF && s.timeouts == 2, "lockout tone %s, %d timeouts", tone_name(s.l.tone), s.timeouts);
    on_hook(&s);
    STATE_IS(&s, LS_IDLE);

    g_test = "line flash";
    sim_init(&s, NULL);
    off_hook(&s);
    press(&s, "201", 70, 70);
    s.shk = 0; run(&s, 400); s.shk = 1; run(&s, 200);
    STATE_IS(&s, LS_DIALTONE);
    CHECK(s.l.ndig == 0, "digits kept over a flash");

    g_test = "line ring trip in a burst";
    sim_init(&s, NULL);
    run(&s, 100);
    CHECK(line_ring(&s.l, 0) == 0, "ring refused on-hook");
    run(&s, 6000 + 1000);                                   // into the second burst
    CHECK(s.l.rm == 1 && s.l.state == LS_RINGING, "not ringing 1 s into burst 2 (rm %d)", s.l.rm);
    s.shk = 1;
    s.t_shk_rise = s.t;
    int rm_high = 0;
    for (int i = 0; i < 1000; i++) { run(&s, 1); if (s.l.rm) rm_high = i + 1; }
    CHECK(s.trips == 1, "%d ring trips\n%s", s.trips, s.log);
    CHECK(rm_high < 500, "RM high %d ms after off-hook (spec: under 500)", rm_high);
    CHECK(s.trip_ms < 500, "trip reported %u ms", (unsigned)s.trip_ms);
    STATE_IS(&s, LS_ANSWERED);
    CHECK(s.l.fr == s.l.cfg.fr_rest, "F/R left at %d", s.l.fr);
    on_hook(&s);
    STATE_IS(&s, LS_IDLE);

    g_test = "line ring trip between bursts";
    sim_init(&s, NULL);
    line_ring(&s.l, 0);
    run(&s, 3500);
    CHECK(s.l.rm == 0, "RM high in the silent part");
    s.shk = 1;
    run(&s, 200);
    CHECK(s.trips == 1, "no trip between bursts\n%s", s.log);
    STATE_IS(&s, LS_ANSWERED);
    run(&s, 5000);
    CHECK(s.l.rm == 0, "rang again after answer");

    g_test = "line ring glitch";
    sim_init(&s, NULL);
    line_ring(&s.l, 0);
    run(&s, 500);
    for (int i = 0; i < 20; i++) { s.shk = 1; run(&s, 30); s.shk = 0; run(&s, 70); }   // 30 ms spikes
    CHECK(s.trips == 0 && s.l.state == LS_RINGING, "spikes tripped the ring\n%s", s.log);

    g_test = "line ring no answer";
    sim_init(&s, NULL);
    line_ring(&s.l, 3);
    run(&s, 19000);
    CHECK(s.noans == 1, "%d no-answers", s.noans);
    STATE_IS(&s, LS_IDLE);
    CHECK(s.rm_seen == 3 * 2000, "RM high %d ms over 3 bursts", s.rm_seen);
    CHECK(s.fr_edges == 3 * 80, "%d F/R edges", s.fr_edges);
    CHECK(s.offs == 0, "off-hook while ringing on-hook");

    g_test = "line ring refused";
    sim_init(&s, NULL);
    off_hook(&s);
    CHECK(line_ring(&s.l, 0) == -1 && s.refused == 1, "rang an off-hook phone");
    CHECK(s.l.rm == 0, "RM high off-hook");

    g_test = "line ring stop";
    sim_init(&s, NULL);
    line_ring(&s.l, 0);
    run(&s, 1000);
    line_ring_stop(&s.l);
    CHECK(s.l.rm == 0 && s.l.state == LS_IDLE, "stop: rm %d, %s", s.l.rm, line_state_name(s.l.state));
    run(&s, 10000);
    CHECK(s.l.rm == 0, "rang after stop");

    g_test = "line tone override";
    sim_init(&s, NULL);
    line_tone_override(&s.l, TONE_MW);
    CHECK(s.l.tone == TONE_MW, "override: %s", tone_name(s.l.tone));
    off_hook(&s);
    CHECK(s.l.tone == TONE_MW, "override lost off-hook: %s", tone_name(s.l.tone));
    line_tone_override(&s.l, -1);
    CHECK(s.l.tone == TONE_DIAL, "back to %s", tone_name(s.l.tone));

    // The GRiD's modem dialing ATDT300 with X4: it goes off-hook, waits for dial tone (up to S6, 2 s), dials at
    // S11's spacing, then listens: ringback until it gives up (S7) and hangs up.  ATDT201 hears busy and
    // reports BUSY.  The line must give dial tone well within S6 and the right tone after the last digit.
    g_test = "line GRiD ATDT300";
    sim_init(&s, NULL);
    s.shk = 1;
    run(&s, 50);
    CHECK(s.l.tone == TONE_DIAL, "no dial tone 50 ms after off-hook");
    run(&s, 2000);
    press(&s, "300", 95, 95);
    STATE_IS(&s, LS_RINGBACK);
    run(&s, 30000);
    STATE_IS(&s, LS_DATA);
    on_hook(&s);
    STATE_IS(&s, LS_IDLE);
    s.shk = 1;
    run(&s, 2050);
    press(&s, "201", 70, 70);
    STATE_IS(&s, LS_BUSY);
    on_hook(&s);
    CHECK(s.offs == 2 && s.ons == 2 && s.routes == 2, "%d off, %d on, %d routes\n%s", s.offs, s.ons, s.routes,
          s.log);
}
