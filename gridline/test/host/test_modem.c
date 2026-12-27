// test_modem.c -- the Bell 103 modem against a caller built here from the standard's numbers with none of fsk.c's
// code: its own FSK with doubles, and a receiver that compares mark and space energy over each bit.
#include "check.h"
#include "modem.h"

#define N_MS 8

typedef struct {
    double ph, bit_t, baud, f_off, level;               // caller's transmitter
    int on, bit, nbits, frame;
    const uint8_t *tx; int ntx, itx, gap, gap_left;
    int16_t hist[64]; int nh;                           // caller's receiver: a sample delay line
    double rt; int rstate, rbit, rbyte;
    uint8_t rx[8192]; int nrx, rbad;
    int heard, go;                                      // ms of 2225 Hz heard; ms since it answered
} caller_t;

static double hz_pow(const int16_t *x, int n, double f)
{
    double a = goertzel_amp(x, n, f);
    return a * a;
}

static int caller_next_bit(caller_t *c)
{
    if (c->nbits == 0) {
        if (c->gap_left > 0) { c->gap_left--; return 1; }
        if (c->itx >= c->ntx || c->go < 1500) return 1;
        c->frame = c->tx[c->itx++] << 1 | 1 << 9;
        c->nbits = 10;
        c->gap_left = c->gap;
    }
    int b = c->frame & 1;
    c->frame >>= 1;
    c->nbits--;
    return b;
}

static void caller_run(caller_t *c, const int16_t *line_in, int16_t *line_out, int n)
{
    for (int k = 0; k < n; k++) {
        double v = 0;
        if (c->on) {
            c->bit_t += c->baud / RATE;
            if (c->bit_t >= 1) { c->bit_t -= 1; c->bit = caller_next_bit(c); }
            c->ph += 2 * M_PI * ((c->bit ? 1270 : 1070) + c->f_off) / RATE;
            v = 32767 * pow(10, c->level / 20) * sin(c->ph);
        }
        line_out[k] = (int16_t)lrint(v);

        memmove(c->hist, c->hist + 1, 26 * sizeof c->hist[0]);
        c->hist[26] = line_in[k];
        double m = hz_pow(c->hist, 27, 2225), s = hz_pow(c->hist, 27, 2025);
        int mark = m > s, loud = m + s > 1e-6;
        c->rt += 1;
        double tb = RATE / 300.0;
        if (!loud || !c->on) { c->rstate = 0; continue; }
        if (c->rstate == 0) { if (mark) c->rstate = 1; }
        else if (c->rstate == 1) { if (!mark) { c->rstate = 2; c->rt = 0; c->rbit = 0; c->rbyte = 0; } }
        else if (c->rt >= tb * (c->rbit + 0.5)) {
            if (c->rbit == 0) { if (mark) c->rstate = 1; }
            else if (c->rbit <= 8) c->rbyte |= mark << (c->rbit - 1);
            else {
                if (mark && c->nrx < (int)sizeof c->rx) c->rx[c->nrx++] = (uint8_t)c->rbyte;
                else c->rbad++;
                c->rstate = mark ? 1 : 0;
            }
            c->rbit++;
        }
    }
    // The caller's modem answers after hearing 2225 Hz for a while (Bell 103: about 0.5 s).
    if (hz_pow(line_in, n, 2225) > 1e-5) c->heard += n / N_MS; else if (!c->on) c->heard = 0;
    if (c->heard > 500 && !c->on) { c->on = 1; c->bit = 1; }
    if (c->on) c->go += n / N_MS;
}

typedef struct {
    const uint8_t *tx; int ntx, itx;
    uint8_t rx[8192]; int nrx;
    int connect, lost, none, heard;
    modem_ev_t last;
} us_t;

static int us_get(void *p) { us_t *u = p; return u->itx < u->ntx ? u->tx[u->itx++] : -1; }
static void us_put(void *p, uint8_t b) { us_t *u = p; if (u->nrx < (int)sizeof u->rx) u->rx[u->nrx++] = b; }
static void us_ev(void *p, const modem_ev_t *e)
{
    us_t *u = p;
    u->last = *e;
    if (e->type == ME_CONNECT) u->connect++;
    if (e->type == ME_LOST) u->lost++;
    if (e->type == ME_NO_CARRIER) u->none++;
    if (e->type == ME_HEARD) u->heard++;
}

typedef struct { double level, echo, noise, f_off, baud; int gap; } cond_t;

static uint8_t data_a[1000], data_b[1000];

// One call: `secs` of line audio, 10 ms at a time, as the audio task runs it.
static void call(const cond_t *k, us_t *u, caller_t *c, modem_t *m, int secs, int drop_at_s)
{
    memset(u, 0, sizeof *u);
    memset(c, 0, sizeof *c);
    u->tx = data_a; u->ntx = sizeof data_a;
    c->tx = data_b; c->ntx = sizeof data_b;
    c->level = k->level; c->baud = k->baud; c->f_off = k->f_off; c->gap = k->gap;
    modem_init(m, NULL, us_get, us_put, us_ev, u);
    modem_answer(m);
    int16_t ours[80], theirs[80], mix[80];
    memset(ours, 0, sizeof ours);
    uint32_t seed = 7;
    double e = pow(10, k->echo / 20);
    for (int t = 0; t < secs * 100; t++) {
        if (drop_at_s && t == drop_at_s * 100) c->level = -200;
        caller_run(c, ours, theirs, 80);
        for (int j = 0; j < 80; j++) mix[j] = (int16_t)lrint(theirs[j] + e * ours[j]);
        if (k->noise > -100) add_noise(mix, 80, k->noise, &seed);
        modem_run(m, mix, ours, 80);
    }
}

void test_modem(void)
{
    static us_t u;
    static caller_t c;
    static modem_t m;
    uint32_t s = 1;
    for (unsigned i = 0; i < sizeof data_a; i++) {
        s = s * 1664525u + 1013904223u; data_a[i] = (uint8_t)(s >> 24);
        s = s * 1664525u + 1013904223u; data_b[i] = (uint8_t)(s >> 24);
    }

    static const struct { const char *name; cond_t k; } conds[] = {
        {"plain", {-20, -100, -200, 0, 300, 0}},
        {"our echo 14 dB over the caller", {-26, -6, -200, 0, 300, 0}},
        {"loud echo, faint caller", {-40, -3, -200, 0, 300, 0}},
        {"noise 15 dB down", {-20, -10, -35, 0, 300, 0}},
        {"caller 7 Hz high, 1% fast", {-20, -10, -60, 7, 303, 0}},
        {"caller 7 Hz low, 1% slow", {-20, -10, -60, -7, 297, 0}},
        {"typed: gaps between bytes", {-20, -10, -60, 0, 300, 7}},
        {"loud caller", {-3, -6, -60, 0, 300, 0}},
    };
    for (unsigned i = 0; i < sizeof conds / sizeof conds[0]; i++) {
        g_test = conds[i].name;
        call(&conds[i].k, &u, &c, &m, conds[i].k.gap ? 65 : 40, 0);
        CHECK(u.connect == 1 && !u.lost && !u.none, "connect %d lost %d none %d", u.connect, u.lost, u.none);
        CHECK(u.nrx == (int)sizeof data_b && !memcmp(u.rx, data_b, sizeof data_b),
              "from the caller: %d bytes, framing errors %u", u.nrx, (unsigned)m.rx.framing);
        CHECK(c.nrx == (int)sizeof data_a && !memcmp(c.rx, data_a, sizeof data_a),
              "to the caller: %d bytes, %d bad", c.nrx, c.rbad);
    }

    g_test = "the caller goes";
    call(&conds[1].k, &u, &c, &m, 20, 18);
    CHECK(u.connect == 1 && u.lost == 1 && m.state == MS_OFF, "connect %d lost %d state %d", u.connect, u.lost, m.state);
    CHECK(!memcmp(u.rx, data_b, (size_t)u.nrx < 2 ? 0 : (size_t)u.nrx - 2), "junk before the drop was seen");

    g_test = "nobody there";                                    // only our own carrier's echo, and noise
    {
        cond_t k = {-200, -3, -50, 0, 300, 0};
        memset(&u, 0, sizeof u);
        call(&k, &u, &c, &m, 35, 0);
        CHECK(!u.connect && u.none == 1, "connect %d none %d", u.connect, u.none);
        CHECK(u.nrx == 0, "%d bytes from nowhere", u.nrx);
        CHECK(u.heard >= 28, "%d reports", u.heard);
    }

    g_test = "not a 300-baud caller";                           // steady tones and speech-band noise: no connect
    {
        const double f[] = {350, 480, 620, 1070, 1200, 2100, 2400};
        for (unsigned i = 0; i < sizeof f / sizeof f[0]; i++) {
            memset(&u, 0, sizeof u);
            modem_init(&m, NULL, us_get, us_put, us_ev, &u);
            modem_answer(&m);
            int16_t x[80], o[80];
            double ph = 0;
            for (int t = 0; t < 500; t++) {
                for (int j = 0; j < 80; j++) { ph += 2 * M_PI * f[i] / RATE; x[j] = (int16_t)(8000 * sin(ph)); }
                modem_run(&m, x, o, 80);
            }
            CHECK(!u.connect, "%.0f Hz taken for the caller's mark", f[i]);
        }
    }

    g_test = "answer tones";
    for (int how = MA_AUTO; how < MA_COUNT; how++) {
        static int16_t o[8000 * 24];
        int16_t in[80];
        memset(&u, 0, sizeof u);
        modem_cfg_t mc;
        modem_default_cfg(&mc);
        mc.answer = (modem_answer_t)how;
        modem_init(&m, &mc, us_get, us_put, us_ev, &u);
        modem_answer(&m);
        double ph = 0;
        int mark = how == MA_V21 ? 980 : 1270;
        for (int t = 0; t < 2400; t++) {                    // the caller speaks at 6.5 s; our echo is 10 dB down
            for (int j = 0; j < 80; j++) {
                ph += 2 * M_PI * mark / RATE;
                in[j] = (int16_t)((t > 650 ? 1500 * sin(ph) : 0) + (t ? 0.316 * o[80 * (t - 1) + j] : 0));
            }
            modem_run(&m, in, o + 80 * t, 80);
            if (t == 640) {
                int f = how == MA_AUTO ? 2250 : how == MA_BELL ? 2225 : how == MA_V21 ? 1650 : 2225;
                if (how != MA_PROBE) CHECK(u.last.sent == f, "%s sends %d at 6.4 s", modem_answer_name(how), u.last.sent);
                CHECK(how == MA_PROBE || fabs(u.last.echo + 19.2) < 0.5, "echo %.1f", u.last.echo);
                CHECK(u.last.dbfs < -60, "hears %.0f Hz at %.1f of nothing", u.last.hz, u.last.dbfs);
            }
        }
        double a = db(goertzel_amp(o + 8000 * 3, 8000, 2100)), want = 20 * log10(22737.0 / 32768) - 6;
        CHECK(how == MA_BELL || how == MA_PROBE ? a < -60 : fabs(a - want) < 0.1, "2100 Hz at %.1f at 3 s", a);
        if (how == MA_PROBE) {
            CHECK(!u.connect && m.held, "probe: connect %d held %d", u.connect, m.held);
            CHECK(fabs(u.last.hz - 1275) < 1 && fabs(u.last.dbfs - db(1500 / 32768.0)) < 1, "hears %.0f at %.1f", u.last.hz, u.last.dbfs);
        } else {
            CHECK(u.connect == 1, "%s: connect %d", modem_answer_name(how), u.connect);
        }
    }

    g_test = "our carrier";
    {
        int16_t o[8000], z[80] = {0};
        modem_cfg_t mc;
        modem_default_cfg(&mc);
        mc.answer = MA_BELL;
        modem_init(&m, &mc, us_get, us_put, us_ev, &u);
        modem_answer(&m);
        int first = -1;
        for (int t = 0; t < 250; t++) {
            modem_run(&m, z, o, 80);
            for (int j = 0; j < 80 && first < 0; j++) if (o[j]) first = t * 10;
        }
        CHECK(first >= 1990 && first <= 2010, "it starts at %d ms", first);
        for (int t = 0; t < 100; t++) modem_run(&m, z, o + 80 * t, 80);
        double want = 20 * log10(22737.0 / 32768) - 6;
        CHECK(fabs(db(goertzel_amp(o, 8000, 2225)) - want) < 0.1, "2225 Hz at %.2f dBFS", db(goertzel_amp(o, 8000, 2225)));
        CHECK(db(goertzel_amp(o, 8000, 1270)) < want - 70, "it leaks into the caller's band");
        CHECK(db(goertzel_amp(o, 8000, 2025)) < want - 60, "space while idle");
    }
}
