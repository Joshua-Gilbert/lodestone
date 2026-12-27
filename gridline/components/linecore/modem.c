// modem.c -- see modem.h.
#include "modem.h"
#include <string.h>

void modem_default_cfg(modem_cfg_t *c)
{
    c->rate = 8000;
    c->tx_dbm0 = -6.0;
    c->on_dbfs = -46.0;
    c->silence_ms = 1500;
    c->mark_ms = 200;
    c->wait_ms = 30000;
    c->lost_ms = 700;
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

static void ev(modem_t *m, modem_ev_type_t type)
{
    modem_ev_t e = {.type = type, .baud = 300, .dbfs = (float)fsk_rx_dbfs(&m->rx), .hz = (float)fsk_rx_hz(&m->rx),
                    .spread = m->rx.f_dev};
    if (m->emit) m->emit(m->ctx, &e);
}

void modem_answer(modem_t *m)
{
    fsk_tx_init(&m->tx, m->cfg.rate, 300, 2225, 2025, m->cfg.tx_dbm0);
    fsk_rx_init(&m->rx, m->cfg.rate, 300, 1270, 1070, m->cfg.on_dbfs);
    m->ms = m->mark_run = m->lost_run = m->heard_ms = 0;
    m->state = MS_SILENCE;
}

void modem_stop(modem_t *m) { m->state = MS_OFF; }

static void put_online(void *ctx, uint8_t b)
{
    modem_t *m = ctx;
    if (m->state == MS_ONLINE && m->put) m->put(m->ctx, b);
}

static void step(modem_t *m, const int16_t *in, int16_t *out, int n)        // one millisecond
{
    if (m->state == MS_OFF || m->state == MS_SILENCE) memset(out, 0, (size_t)n * sizeof *out);
    if (m->state == MS_OFF) return;
    fsk_rx_feed(&m->rx, in, n, put_online, m);
    m->ms++;
    switch (m->state) {
    case MS_SILENCE:
        if (m->ms >= m->cfg.silence_ms) { m->state = MS_ANSWER; m->ms = 0; }
        return;
    case MS_ANSWER:
        fsk_tx_fill(&m->tx, out, n, NULL, NULL);
        m->mark_run = fsk_rx_mark(&m->rx) ? m->mark_run + 1 : 0;
        if (m->mark_run >= m->cfg.mark_ms) {
            m->state = MS_ONLINE;
            m->ms = m->lost_run = 0;
            m->rx.bytes = m->rx.framing = 0;
            ev(m, ME_CONNECT);
            return;
        }
        if (++m->heard_ms >= 1000) { m->heard_ms = 0; ev(m, ME_HEARD); }
        if (m->ms >= m->cfg.wait_ms) { m->state = MS_OFF; ev(m, ME_NO_CARRIER); }
        return;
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
