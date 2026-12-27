// modem.c -- see modem.h.
#include "modem.h"
#include <math.h>
#include <string.h>

void modem_default_cfg(modem_cfg_t *c)
{
    c->rate = 8000;
    c->tx_dbm0 = -6.0;
    c->on_dbfs = -46.0;
    c->answer = MA_AUTO;
    c->silence_ms = 2000;
    c->mark_ms = 200;
    c->wait_ms = 30000;
    c->lost_ms = 700;
    c->max_baud = 2400;
    c->hold_ms = 600;
}

void modem_init(modem_t *m, const modem_cfg_t *c, fsk_get_fn get, fsk_put_fn put,
                void (*emit)(void *, const modem_ev_t *), void *ctx)
{
    memset(m, 0, sizeof *m);
    if (c) m->cfg = *c; else modem_default_cfg(&m->cfg);
    m->get = get;
    m->put = put;
    m->emit = emit;
    m->ctx = ctx;
}

typedef struct { int f1, f2, ms; } tone_step_t;         // ms 0: for as long as it takes

#define V22 (-1)                                        // f1: V.22's unscrambled 1s, at 2250 and 2850 Hz

// A Bell 103 caller takes V.22's 2250 Hz for its answer and speaks up; that ends the other turns early.
static const tone_step_t steps_auto[] = {
    {2100, 0, 3300}, {0, 0, 75}, {V22, 0, 3000}, {2225, 0, 4000}, {0, 0, 75}, {V22, 0, 3000}, {2225, 0, 4000}, {0, 0, 75},
    {V22, 0, 3000}, {2225, 0, 0},
};
static const tone_step_t steps_bell[] = {{2225, 0, 0}};
static const tone_step_t steps_v25[] = {{2100, 0, 3300}, {0, 0, 75}, {2225, 0, 0}};
static const tone_step_t steps_v21[] = {{2100, 0, 3300}, {0, 0, 75}, {1650, 0, 0}};
// The probe: the answers a caller might want.  2250 + 2850 Hz is V.22's answer, unscrambled ones.
static const tone_step_t steps_probe[] = {
    {2225, 0, 4000}, {0, 0, 500}, {2100, 0, 3300}, {0, 0, 75}, {2225, 0, 4000}, {0, 0, 75}, {1650, 0, 4000}, {0, 0, 75},
    {2250, 2850, 4000}, {2225, 0, 0},
};
static const tone_step_t *const steps[MA_COUNT] = {steps_auto, steps_bell, steps_v25, steps_v21, steps_probe};
static const char *const answer_names[MA_COUNT] = {"auto", "bell", "v25", "v21", "probe"};

const char *modem_answer_name(modem_answer_t a) { return (unsigned)a < MA_COUNT ? answer_names[a] : "?"; }

static const tone_step_t *step_now(const modem_t *m) { return &steps[m->cfg.answer][m->step]; }

static int step_hz(const modem_t *m) { return step_now(m)->f1 == V22 ? 2250 : step_now(m)->f1; }

static void listen_from(modem_t *m)                     // a fresh second for the filters
{
    memset(m->g1, 0, sizeof m->g1);
    memset(m->g2, 0, sizeof m->g2);
    memset(m->ge, 0, sizeof m->ge);
    m->gn = m->gblocks = m->heard_ms = 0;
    m->gc[MODEM_BINS] = 2.0f * cosf(6.2831853f * step_hz(m) / m->cfg.rate);
}

// Blocks of 40 ms under a Hann window: each filter is about 50 Hz wide, so the 25 Hz steps leave no gaps, and our own
// tone doesn't spill into the caller's band.
static void listen(modem_t *m, const int16_t *in, int n)
{
    const int len = m->cfg.rate / 25;
    float w[64];
    for (int k = 0; k < n; k++) w[k] = in[k] * (1.0f / 32768.0f) * (0.5f - 0.5f * cosf(6.2831853f * (m->gn + k) / len));
    for (int b = 0; b <= MODEM_BINS; b++) {
        float c = m->gc[b], s1 = m->g1[b], s2 = m->g2[b];
        for (int k = 0; k < n; k++) {
            float s0 = w[k] + c * s1 - s2;
            s2 = s1;
            s1 = s0;
        }
        m->g1[b] = s1;
        m->g2[b] = s2;
    }
    m->gn += n;
    if (m->gn < len) return;
    for (int b = 0; b <= MODEM_BINS; b++) {
        m->ge[b] += m->g1[b] * m->g1[b] + m->g2[b] * m->g2[b] - m->gc[b] * m->g1[b] * m->g2[b];
        m->g1[b] = m->g2[b] = 0;
    }
    m->gn = 0;
    m->gblocks++;
}

static float bin_dbfs(const modem_t *m, int b)
{
    const float len = m->cfg.rate / 25.0f;
    float a = m->gblocks ? 16.0f * m->ge[b] / (m->gblocks * len * len) : 0;     // the sine's amplitude, squared
    return 10.0f * log10f(a > 1e-12f ? a : 1e-12f);
}

static void ev(modem_t *m, modem_ev_type_t type)
{
    modem_ev_t e = {.type = type, .baud = m->baud, .dbfs = (float)fsk_rx_dbfs(&m->rx), .hz = (float)fsk_rx_hz(&m->rx)};
    if (m->baud > 300) {
        e.dbfs = (float)v22_rx_dbfs(&m->rx22);
        e.hz = (float)v22_rx_hz(&m->rx22, V22_LOW);
        e.snr = (float)v22_rx_snr(&m->rx22);
    }
    if (type == ME_HEARD) {
        int best = 0;
        for (int b = 1; b < MODEM_BINS; b++) if (bin_dbfs(m, b) > bin_dbfs(m, best)) best = b;
        e.hz = 900 + 25 * best;
        e.dbfs = bin_dbfs(m, best);
        e.sent = step_hz(m);
        e.echo = e.sent ? bin_dbfs(m, MODEM_BINS) : -120;
        if (m->cfg.answer == MA_PROBE && e.dbfs > -36) m->held = 1;
    }
    if (m->emit) m->emit(m->ctx, &e);
}

void modem_answer(modem_t *m)
{
    int v21 = m->cfg.answer == MA_V21;
    fsk_tx_init(&m->tx, m->cfg.rate, 300, v21 ? 1650 : 2225, v21 ? 1850 : 2025, m->cfg.tx_dbm0);
    fsk_rx_init(&m->rx, m->cfg.rate, 300, v21 ? 980 : 1270, v21 ? 1180 : 1070, m->cfg.on_dbfs);
    for (int b = 0; b < MODEM_BINS; b++) m->gc[b] = 2.0f * cosf(6.2831853f * (900 + 25 * b) / m->cfg.rate);
    v22_tx_init(&m->tx22, V22_HIGH, m->cfg.tx_dbm0);
    v22_rx_init(&m->rx22, V22_LOW, m->cfg.on_dbfs);
    m->baud = 300;
    m->retries = m->was_online = 0;
    m->ms = m->mark_run = m->lost_run = m->step = m->step_ms = m->held = 0;
    m->ph1 = m->ph2 = 0;
    listen_from(m);
    m->state = MS_SILENCE;
}

void modem_stop(modem_t *m) { m->state = MS_OFF; }

static void tones(modem_t *m, const tone_step_t *t, int16_t *out, int n)
{
    const float amp = 22737.0f * powf(10.0f, (float)m->cfg.tx_dbm0 / 20.0f) * (t->f2 ? 0.5f : 1.0f);
    const float k2pi = 6.2831853f / 4294967296.0f;
    uint32_t i1 = (uint32_t)(t->f1 * 4294967296.0 / m->cfg.rate), i2 = (uint32_t)(t->f2 * 4294967296.0 / m->cfg.rate);
    for (int k = 0; k < n; k++) {
        m->ph1 += i1;
        m->ph2 += i2;
        float v = t->f1 ? sinf((float)m->ph1 * k2pi) : 0;
        if (t->f2) v += sinf((float)m->ph2 * k2pi);
        out[k] = (int16_t)lrintf(amp * v);
    }
}

static void put_online(void *ctx, uint8_t b)
{
    modem_t *m = ctx;
    if (m->state == MS_ONLINE && m->put) m->put(m->ctx, b);
}

static void online(modem_t *m)
{
    m->state = MS_ONLINE;
    m->ms = m->lost_run = m->bad_run = m->since = 0;
    ev(m, ME_CONNECT);
}

// ---- 1200 and 2400 (V.22bis, 6.3) ---------------------------------------------------------------------------

// The caller has sent S1: it can do 2400.  We answer with S1 (unless that was its answer to ours) and 1s at 1200, take
// 4 bits a symbol from 450 ms, send them from 600, and carry data from 800 once the caller's 1s come through.
static void train24(modem_t *m, int ask)                // ask: we start it; the clock waits for the caller's S1
{
    m->baud = 2400;
    m->ms = 0;
    m->t_ms = ask ? -1 : 0;
    m->s1_left = m->asked && !ask ? 0 : 100;
    m->asked = ask;
    v22_rx_restart(&m->rx22);
    m->tx22.shift = 0;                                  // (a character cut short is lost)
    v22_tx_mode(&m->tx22, m->s1_left ? V22_S1 : V22_DATA12);
}

static void train12(modem_t *m)
{
    m->baud = 1200;
    m->ms = m->t_ms = 0;
    m->s1_left = m->asked = 0;
    v22_tx_mode(&m->tx22, V22_DATA12);
}

static int v22_heard(modem_t *m)                        // while our answer is out: a V.22 caller?
{
    v22_rx_t *r = &m->rx22;
    if (r->s1_ended && m->cfg.max_baud >= 2400) {
        r->s1_ended = 0;
        m->state = MS_TRAIN;
        m->asked = 0;
        train24(m, 0);
        return 1;
    }
    if (r->ones >= 324 && !r->s1) {                     // 270 ms of 1s, and no S1 before them
        m->state = MS_TRAIN;
        train12(m);
        return 1;
    }
    return 0;
}

static void train(modem_t *m, int16_t *out, int n)
{
    v22_rx_t *r = &m->rx22;
    v22_tx_fill(&m->tx22, out, n, NULL, NULL);
    m->ms++;
    if (m->s1_left && !--m->s1_left) v22_tx_mode(&m->tx22, V22_DATA12);
    if (m->baud == 1200) {
        if (++m->t_ms >= 765 && r->ones >= 32) online(m);
    } else {
        if (r->s1_ended) {
            r->s1_ended = 0;
            if (m->t_ms < 0 || m->t_ms > 400) train24(m, 0);
        }
        if (m->t_ms >= 0) {
            m->t_ms++;
            if (m->t_ms == 450) { r->four = 1; r->ones = 0; }
            if (m->t_ms == 600) v22_tx_mode(&m->tx22, V22_DATA24);
            if (m->t_ms >= 800 && r->ones >= 32) {
                if (!m->was_online) { online(m); return; }
                m->state = MS_ONLINE;
                m->ms = m->lost_run = m->bad_run = m->since = 0;    // (1s for hold_ms again)
                return;
            }
        }
        if (m->ms >= 3000) { m->retries++; train24(m, 1); }     // no good: ask for it again
    }
    m->lost_run = r->carrier ? 0 : m->lost_run + 1;
    if (m->lost_run >= m->cfg.lost_ms || m->retries > 3) {
        m->state = MS_OFF;
        ev(m, m->was_online ? ME_LOST : ME_NO_CARRIER);
    }
}

static void data22(modem_t *m, int16_t *out, int n)
{
    v22_rx_t *r = &m->rx22;
    v22_tx_fill(&m->tx22, out, n, m->ms > m->cfg.hold_ms ? m->get : NULL, m->ctx);
    m->ms++;
    m->since++;
    m->bad_run = r->four && r->carrier && r->mse > 1.0f ? m->bad_run + 1 : 0;
    if (m->baud == 2400 && (r->s1_ended || (m->bad_run >= 1000 && m->since >= 3000))) {
        int ask = !r->s1_ended;
        r->s1_ended = 0;
        m->state = MS_TRAIN;
        m->asked = m->retries = 0;
        m->was_online = 1;
        ev(m, ME_RETRAIN);
        train24(m, ask);
        return;
    }
    m->lost_run = r->carrier ? 0 : m->lost_run + 1;
    if (m->lost_run >= m->cfg.lost_ms) { m->state = MS_OFF; ev(m, ME_LOST); }
}

static void step(modem_t *m, const int16_t *in, int16_t *out, int n)        // one millisecond
{
    if (m->state == MS_OFF || m->state == MS_SILENCE) memset(out, 0, (size_t)n * sizeof *out);
    if (m->state == MS_OFF) return;
    if (m->baud == 300) fsk_rx_feed(&m->rx, in, n, put_online, m);
    if (m->baud > 300 || (m->cfg.answer == MA_AUTO && m->state == MS_ANSWER))
        v22_rx_feed(&m->rx22, in, n, m->baud > 300 ? put_online : NULL, m);
    if (m->state == MS_TRAIN) { train(m, out, n); return; }
    if (m->state == MS_ONLINE && m->baud > 300) { data22(m, out, n); return; }
    m->ms++;
    switch (m->state) {
    case MS_SILENCE:
        if (m->ms >= m->cfg.silence_ms) { m->state = MS_ANSWER; m->ms = 0; }
        return;
    case MS_ANSWER: {
        const tone_step_t *t = step_now(m);
        const int autom = m->cfg.answer == MA_AUTO, mark = fsk_rx_mark(&m->rx);
        m->mark_run = m->cfg.answer != MA_PROBE && mark ? m->mark_run + 1 : 0;
        int next = t->ms && !m->held && m->step_ms >= t->ms;
        if (autom && m->mark_run >= m->cfg.mark_ms && t->f1 != 2225) {      // a Bell 103 caller: our mark, and its again
            next = 1;
            m->mark_run = 0;
            m->step = (int)(sizeof steps_auto / sizeof steps_auto[0]) - 2;
        }
        if (next) {
            m->step++;
            m->step_ms = 0;
            t = step_now(m);
            listen_from(m);
            if (t->f1 == V22) v22_tx_mode(&m->tx22, V22_ONES);
        }
        m->step_ms++;
        const int bell = autom ? t->f1 == 2225 : !t->ms && m->cfg.answer != MA_PROBE;       // the carrier itself
        if (bell) fsk_tx_fill(&m->tx, out, n, NULL, NULL);
        else if (t->f1 == V22) v22_tx_fill(&m->tx22, out, n, NULL, NULL);
        else tones(m, t, out, n);
        listen(m, in, n);
        if (autom && m->step >= 2 && v22_heard(m)) return;
        if (bell && m->mark_run >= m->cfg.mark_ms) {
            m->rx.bytes = m->rx.framing = 0;
            online(m);
            return;
        }
        if (++m->heard_ms >= 1000) { ev(m, ME_HEARD); listen_from(m); }
        if (m->ms >= m->cfg.wait_ms) { m->state = MS_OFF; ev(m, ME_NO_CARRIER); }
        return;
    }
    case MS_ONLINE:
        fsk_tx_fill(&m->tx, out, n, m->ms > m->cfg.hold_ms ? m->get : NULL, m->ctx);
        m->lost_run = m->rx.carrier ? 0 : m->lost_run + 1;
        if (m->lost_run >= m->cfg.lost_ms) { m->state = MS_OFF; ev(m, ME_LOST); }
        return;
    default:
        return;
    }
}

void modem_run(modem_t *m, const int16_t *in, int16_t *out, int n)
{
    int b = m->cfg.rate / 1000;
    for (int k = 0; k + b <= n; k += b) step(m, in + k, out + k, b);
}
