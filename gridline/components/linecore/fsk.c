// fsk.c -- see fsk.h.
#include "fsk.h"
#include <math.h>
#include <string.h>

#define PI2 6.28318530717958648f
#define MW_PEAK 22737.0f            // 0 dBm0, as in tonegen.c

static float taps[FSK_TAPS];
static int taps_ready;

// A Kaiser-windowed low-pass: flat over the signal's +-180 Hz or so, more than 75 dB down from 540 Hz out.
static double bessi0(double x)
{
    double s = 1, t = 1;
    for (int k = 1; k < 30; k++) { t *= (x / 2 / k) * (x / 2 / k); s += t; }
    return s;
}

static void make_taps(int rate)
{
    const double fc = 270.0, beta = 7.6;
    double sum = 0;
    for (int k = 0; k < FSK_TAPS; k++) {
        double m = k - (FSK_TAPS - 1) / 2.0, x = 2.0 * m / (FSK_TAPS - 1);
        double h = m == 0 ? 2.0 * fc / rate : sin(2.0 * M_PI * fc * m / rate) / (M_PI * m);
        h *= bessi0(beta * sqrt(1.0 - x * x)) / bessi0(beta);
        taps[k] = (float)h;
        sum += h;
    }
    for (int k = 0; k < FSK_TAPS; k++) taps[k] = (float)(taps[k] / sum);
    taps_ready = 1;
}

static uint32_t inc_for(double f, int rate) { return (uint32_t)(f * 4294967296.0 / rate + 0.5); }
static float ang(uint32_t ph) { return (float)ph * (PI2 / 4294967296.0f); }

void fsk_tx_init(fsk_tx_t *t, int rate, int baud, int mark, int space, double dbm0)
{
    memset(t, 0, sizeof *t);
    t->rate = rate;
    t->baud = baud;
    t->inc_mark = inc_for(mark, rate);
    t->inc_space = inc_for(space, rate);
    t->bit_inc = inc_for(baud, rate);
    t->amp = MW_PEAK * (float)pow(10.0, dbm0 / 20.0);
    t->bit = 1;
}

int fsk_tx_idle(const fsk_tx_t *t) { return t->shift == 0; }

void fsk_tx_fill(fsk_tx_t *t, int16_t *out, int n, fsk_get_fn get, void *ctx)
{
    for (int k = 0; k < n; k++) {
        uint32_t p = t->bit_ph + t->bit_inc;
        if (p < t->bit_ph) {                            // a bit boundary
            if (!t->shift && get) {
                int b = get(ctx);                       // start, 8 data, stop, and a 1 that marks the end
                if (b >= 0) t->shift = (uint16_t)((b & 0xFF) << 1 | 0x200 | 0x400);
            }
            if (t->shift) {
                t->bit = t->shift & 1;
                t->shift >>= 1;
                if (t->shift == 1) t->shift = 0;        // the stop bit is on the line: the next byte may follow it
            } else {
                t->bit = 1;
            }
        }
        t->bit_ph = p;
        t->ph += t->bit ? t->inc_mark : t->inc_space;   // the phase runs on: no clicks at a change
        out[k] = (int16_t)lrintf(t->amp * sinf(ang(t->ph)));
    }
}

enum { WAIT_MARK, HUNT, FRAME };

void fsk_rx_init(fsk_rx_t *r, int rate, int baud, int mark, int space, double on_dbfs)
{
    if (!taps_ready) make_taps(rate);
    memset(r, 0, sizeof *r);
    r->rate = rate;
    r->baud = baud;
    r->centre = (mark + space) / 2;
    r->dev = (mark - space) / 2.0f;
    r->inc = inc_for(r->centre, rate);
    r->tb = (float)rate / FSK_DECIM / baud;
    r->on = (float)pow(10.0, on_dbfs / 10.0);
    r->off = r->on * 0.316f;                            // 5 dB of hysteresis
    r->state = WAIT_MARK;
}

double fsk_rx_dbfs(const fsk_rx_t *r) { return 10.0 * log10(r->pwr > 1e-12f ? r->pwr : 1e-12f); }
double fsk_rx_hz(const fsk_rx_t *r) { return r->centre + r->f_avg; }
int fsk_rx_mark(const fsk_rx_t *r)
{
    return r->carrier && fabsf(r->f_avg - r->dev) < 0.4f * fabsf(r->dev) && r->f_dev < 0.4f * fabsf(r->dev);
}

// One decimated sample's frequency offset (Hz) into the framer.
static void framer(fsk_rx_t *r, float f, fsk_put_fn put, void *ctx)
{
    float v = r->dev > 0 ? f : -f;                      // positive: mark
    r->ma_sum += v - r->ma[r->ma_pos];
    r->ma[r->ma_pos] = v;
    r->ma_pos = (r->ma_pos + 1) % FSK_MA;
    float s = r->ma_sum / FSK_MA, was = r->s_prev;
    r->s_prev = s;
    if (!r->carrier) { r->state = WAIT_MARK; return; }

    switch (r->state) {
    case WAIT_MARK:
        if (s > 0) r->state = HUNT;
        return;
    case HUNT:
        if (s > 0) return;
        // The edge, between the last two smoothed samples; the average lags the signal by (FSK_MA - 1) / 2.
        r->t = (FSK_MA - 1) / 2.0f + (was > s ? s / (s - was) : 0);
        r->state = FRAME;
        r->bits = 0;
        r->sum = 0;
        r->nsum = 0;
        r->byte = 0;
        return;
    case FRAME: {
        r->t += 1.0f;
        float into = r->t - r->bits * r->tb;            // into this bit: its middle 60 % counts
        if (into >= 0.2f * r->tb && into <= 0.8f * r->tb) { r->sum += v; r->nsum++; }
        if (into < 0.8f * r->tb) return;
        int mark = r->sum > 0;
        r->sum = 0;
        r->nsum = 0;
        if (r->bits == 0) {
            if (mark) { r->state = HUNT; return; }      // no start bit: a glitch
        } else if (r->bits <= 8) {
            r->byte = (uint8_t)(r->byte >> 1 | (mark ? 0x80 : 0));
        } else {
            if (mark) { r->bytes++; if (put) put(ctx, r->byte); r->state = HUNT; }
            else { r->framing++; r->state = WAIT_MARK; }
            return;
        }
        r->bits++;
        return;
    }
    }
}

void fsk_rx_feed(fsk_rx_t *r, const int16_t *in, int n, fsk_put_fn put, void *ctx)
{
    const float fs = (float)r->rate / FSK_DECIM;
    for (int k = 0; k < n; k++) {
        float x = in[k] * (1.0f / 32768.0f), a = ang(r->ph);
        r->ph += r->inc;
        r->re[r->pos] = r->re[r->pos + FSK_TAPS] = x * cosf(a);
        r->im[r->pos] = r->im[r->pos + FSK_TAPS] = -x * sinf(a);
        r->pos = (r->pos + 1) % FSK_TAPS;
        if (++r->dec < FSK_DECIM) continue;
        r->dec = 0;
        const float *p = r->re + r->pos, *q = r->im + r->pos;
        float zr = 0, zi = 0;
        for (int j = 0; j < FSK_TAPS; j++) { zr += taps[j] * p[j]; zi += taps[j] * q[j]; }
        float dr = zr * r->zr + zi * r->zi, di = zi * r->zr - zr * r->zi;
        r->zr = zr;
        r->zi = zi;
        float f = dr != 0 || di != 0 ? atan2f(di, dr) * (fs / PI2) : 0;

        r->pwr += (4.0f * (zr * zr + zi * zi) - r->pwr) * (1.0f / 40);          // 10 ms
        if (!r->carrier && r->pwr > r->on) r->carrier = 1;
        else if (r->carrier && r->pwr < r->off) r->carrier = 0;
        r->f_avg += (f - r->f_avg) * (1.0f / 80);                               // 20 ms
        r->f_dev += (fabsf(f - r->f_avg) - r->f_dev) * (1.0f / 80);
        framer(r, f, put, ctx);
    }
}
