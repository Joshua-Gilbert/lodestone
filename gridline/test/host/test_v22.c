// test_v22.c -- 1200 and 2400 bit/s calls.  The caller here is v22.c turned round (its transmitter at 1200 Hz, its
// receiver at 2400) with the calling side of V.22bis's start written out below; test/cross_spandsp.py checks the same
// modem against somebody else's caller.
#include "check.h"
#include "modem.h"

typedef struct {
    v22_tx_t tx;
    v22_rx_t rx;
    int max, state, ms, baud, s1_left, t_ms;        // state 0 listening, 1 the pause, 2 training, 3 data
    const uint8_t *d; int nd, id;
    uint8_t got[8192]; int ngot;
    int ask;                                        // start a retrain now
    int retrains;
    int16_t hist[320];
} caller22_t;

static int c_get(void *p) { caller22_t *c = p; return c->id < c->nd ? c->d[c->id++] : -1; }
static void c_put(void *p, uint8_t b) { caller22_t *c = p; if (c->state == 3 && c->ngot < (int)sizeof c->got) c->got[c->ngot++] = b; }

static void c_s1(caller22_t *c, int t)
{
    c->state = 2;
    c->t_ms = t;
    c->s1_left = 100;
    c->tx.shift = 0;
    v22_tx_mode(&c->tx, V22_S1);
}

static void c_run(caller22_t *c, const int16_t *in, int16_t *out)       // 1 ms
{
    v22_rx_feed(&c->rx, in, 8, c_put, c);
    c->ms++;
    if (c->state < 2) memset(out, 0, 16);
    if (c->state == 0) {
        memmove(c->hist, c->hist + 8, sizeof c->hist - 16);         // 40 ms, enough to tell 2250 Hz from 2100
        memcpy(c->hist + 312, in, 16);
        if (c->ms % 5 == 0) {
            double a = goertzel_amp(c->hist, 320, 2250);
            c->t_ms = a > 0.01 && a > 4 * goertzel_amp(c->hist, 320, 2100) && a > 4 * goertzel_amp(c->hist, 320, 2225 - 50)
                    ? c->t_ms + 5 : 0;
        }
        if (c->t_ms >= 155) { c->state = 1; c->ms = 0; }
        return;
    }
    if (c->state == 1) {
        if (c->ms < 456) return;
        if (c->max == 2400) c_s1(c, -1);
        else { c->state = 2; c->t_ms = 0; c->baud = 1200; v22_tx_mode(&c->tx, V22_DATA12); }
        c->rx.s1_ended = 0;
        return;
    }
    v22_tx_fill(&c->tx, out, 8, c->state == 3 && c->ms > 700 ? c_get : NULL, c);
    if (c->s1_left && !--c->s1_left) v22_tx_mode(&c->tx, V22_DATA12);
    if (c->state == 3) {
        if (c->ask) { c->ask = 0; c->retrains++; c_s1(c, -1); c->rx.s1_ended = 0; }
        else if (c->rx.s1_ended) { c->rx.s1_ended = 0; c->retrains++; c_s1(c, 0); v22_rx_restart(&c->rx); }
        return;
    }
    if (c->baud == 1200) {
        c->t_ms = c->rx.ones > 32 ? c->t_ms + 1 : 0;
        if (c->t_ms > 765) { c->state = 3; c->ms = 0; }
        return;
    }
    if (c->t_ms < 0 && c->rx.s1_ended) { c->rx.s1_ended = 0; c->t_ms = 0; v22_rx_restart(&c->rx); }
    if (c->t_ms < 0) return;
    c->t_ms++;
    if (c->t_ms == 450) { c->rx.four = 1; c->rx.ones = 0; }
    if (c->t_ms == 600) v22_tx_mode(&c->tx, V22_DATA24);
    if (c->t_ms >= 800 && c->rx.ones >= 32) { c->state = 3; c->ms = 0; c->baud = 2400; }
}

typedef struct {
    const uint8_t *d; int nd, id;
    uint8_t got[8192]; int ngot;
    int baud, connects, lost, none, retrains;
} us22_t;

static int u_get(void *p) { us22_t *u = p; return u->id < u->nd ? u->d[u->id++] : -1; }
static void u_put(void *p, uint8_t b) { us22_t *u = p; if (u->ngot < (int)sizeof u->got) u->got[u->ngot++] = b; }
static void u_ev(void *p, const modem_ev_t *e)
{
    us22_t *u = p;
    if (e->type == ME_CONNECT) { u->connects++; u->baud = e->baud; }
    if (e->type == ME_LOST) u->lost++;
    if (e->type == ME_NO_CARRIER) u->none++;
    if (e->type == ME_RETRAIN) u->retrains++;
}

typedef struct {
    int max, our_max;
    double level, echo, noise, bounce;              // bounce: a second path, 3 samples late
    int secs, ask_at, drop_at, hit_at;              // hit: the caller's signal jumps in phase and timing
} cond22_t;

static uint8_t da[3000], dbb[3000];

static void call22(const cond22_t *k, us22_t *u, caller22_t *c, modem_t *m)
{
    memset(u, 0, sizeof *u);
    memset(c, 0, sizeof *c);
    u->d = da; c->d = dbb;
    u->nd = c->nd = k->max == 2400 && k->our_max == 2400 ? 3000 : 1500;
    c->max = k->max;
    v22_tx_init(&c->tx, V22_LOW, -6);
    v22_rx_init(&c->rx, V22_HIGH, -46);
    modem_cfg_t mc;
    modem_default_cfg(&mc);
    mc.max_baud = k->our_max;
    modem_init(m, &mc, u_get, u_put, u_ev, u);
    modem_answer(m);
    int16_t ours[8] = {0}, theirs[8], mix[8];
    static double line[16];
    memset(line, 0, sizeof line);
    double g = pow(10, (k->level + 9.17) / 20), e = pow(10, k->echo / 20);
    uint32_t seed = 11;
    for (int t = 0; t < k->secs * 1000; t++) {
        if (k->ask_at && t == k->ask_at * 1000) c->ask = 1;
        if (k->drop_at && t == k->drop_at * 1000) g = 0;
        if (k->hit_at && t == k->hit_at * 1000) c->tx.ph += 0x20000000u, c->tx.u = (c->tx.u + 17) % 37;
        c_run(c, ours, theirs);
        for (int j = 0; j < 8; j++) {
            memmove(line + 1, line, 15 * sizeof line[0]);
            line[0] = g * theirs[j];
            double v = line[0] + k->bounce * line[3] + e * ours[j];
            mix[j] = (int16_t)(v > 32767 ? 32767 : v < -32768 ? -32768 : lrint(v));
        }
        add_noise(mix, 8, k->noise, &seed);
        modem_run(m, mix, ours, 8);
    }
}

void test_v22(void)
{
    static us22_t u;
    static caller22_t c;
    static modem_t m;
    uint32_t s = 5;
    for (unsigned i = 0; i < sizeof da; i++) {
        s = s * 1664525u + 1013904223u; da[i] = (uint8_t)(s >> 24);
        s = s * 1664525u + 1013904223u; dbb[i] = (uint8_t)(s >> 24);
    }
    static const struct { const char *name; cond22_t k; int baud; } conds[] = {
        {"2400", {2400, 2400, -20, -10, -70, 0, 27, 0, 0, 0}, 2400},
        {"2400, our echo 20 dB over the caller", {2400, 2400, -30, -1, -70, 0, 27, 0, 0, 0}, 2400},
        {"2400, noise 20 dB down", {2400, 2400, -20, -10, -40, 0, 27, 0, 0, 0}, 2400},
        {"2400, a second path", {2400, 2400, -20, -10, -60, 0.35, 27, 0, 0, 0}, 2400},
        {"1200 caller", {1200, 2400, -20, -10, -70, 0, 27, 0, 0, 0}, 1200},
        {"1200 caller, noise 14 dB down", {1200, 2400, -20, -6, -34, 0, 27, 0, 0, 0}, 1200},
    };
    for (unsigned i = 0; i < sizeof conds / sizeof conds[0]; i++) {
        g_test = conds[i].name;
        call22(&conds[i].k, &u, &c, &m);
        CHECK(u.connects == 1 && u.baud == conds[i].baud && !u.lost && !u.none && !u.retrains,
              "connects %d at %d, lost %d none %d retrains %d", u.connects, u.baud, u.lost, u.none, u.retrains);
        CHECK(u.ngot == c.nd && !memcmp(u.got, dbb, (size_t)c.nd), "from the caller: %d bytes of %d", u.ngot, c.nd);
        CHECK(c.ngot == u.nd && !memcmp(c.got, da, (size_t)u.nd), "to the caller: %d bytes of %d", c.ngot, u.nd);
    }

    g_test = "the caller goes";
    call22(&(cond22_t){2400, 2400, -20, -10, -70, 0, 27, 0, 25, 0}, &u, &c, &m);
    CHECK(u.connects == 1 && u.lost == 1 && m.state == MS_OFF, "connects %d lost %d state %d", u.connects, u.lost, m.state);
    CHECK(u.ngot >= c.nd && u.ngot < c.nd + 40, "%d bytes of junk after it", u.ngot - c.nd);

    g_test = "the caller asks for a retrain";
    call22(&(cond22_t){2400, 2400, -20, -10, -70, 0, 32, 13, 0, 0}, &u, &c, &m);
    CHECK(u.connects == 1 && u.retrains == 1 && !u.lost && m.state == MS_ONLINE, "connects %d retrains %d lost %d state %d",
          u.connects, u.retrains, u.lost, m.state);
    CHECK(u.ngot > 2900 && !memcmp(u.got + u.ngot - 500, dbb + 2500, 500), "from the caller after it: %d", u.ngot);
    CHECK(c.ngot > 2900 && !memcmp(c.got + c.ngot - 500, da + 2500, 500), "to the caller after it: %d", c.ngot);

    g_test = "the caller's timing and phase jump";
    call22(&(cond22_t){2400, 2400, -20, -10, -70, 0, 34, 0, 0, 13}, &u, &c, &m);
    CHECK(u.connects == 1 && !u.lost && m.state == MS_ONLINE, "connects %d lost %d state %d", u.connects, u.lost, m.state);
    CHECK(u.ngot > 1500 && !memcmp(u.got + u.ngot - 300, dbb + 2700, 300), "from the caller after it: %d (retrains %d)",
          u.ngot, u.retrains);

    g_test = "nobody there";                            // our own signals' echo, louder than any caller
    call22(&(cond22_t){2400, 2400, -200, -1, -55, 0, 35, 0, 0, 0}, &u, &c, &m);
    CHECK(!u.connects && u.none == 1 && !u.ngot, "connects %d none %d bytes %d", u.connects, u.none, u.ngot);

    g_test = "our signal";
    {
        static int16_t o[8000];
        v22_tx_t t;
        v22_tx_init(&t, V22_HIGH, -6);
        v22_tx_mode(&t, V22_DATA24);
        v22_tx_fill(&t, o, 800, NULL, NULL);
        v22_tx_fill(&t, o, 8000, NULL, NULL);
        double p = 0, low = 0;
        int peak = 0;
        for (int k = 0; k < 8000; k++) { p += (double)o[k] * o[k]; if (abs(o[k]) > peak) peak = abs(o[k]); }
        for (int f = 700; f < 1700; f++) { double a = goertzel_amp(o, 8000, f); low += a * a; }
        double lvl = 10 * log10(p / 8000 * 2 / 32768 / 32768), want = 20 * log10(22737.0 / 32768) - 6;
        CHECK(fabs(lvl - want) < 0.5, "level %.1f dBFS, wanted %.1f", lvl, want);
        CHECK(peak < 32767, "it clips");
        CHECK(10 * log10(low) < lvl - 45, "%.1f dBFS of it in the caller's band", 10 * log10(low));
    }
}
