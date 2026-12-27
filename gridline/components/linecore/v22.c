// v22.c -- see v22.h.  8 kHz only: a symbol is 40/3 samples.
#include "v22.h"
#include <math.h>
#include <string.h>

#define PI2 6.28318530717958648f
#define MW_PEAK 22737.0f                // 0 dBm0, as in tonegen.c
#define FINE 24                         // the pulse's steps a sample
#define NPULSE ((V22_TAPS - 1) * FINE + 1)
#define SYM (40.0f / 3)                 // samples a symbol

static float pulse[NPULSE];             // both ends' filter: root raised cosine, 75 % roll-off
static int pulse_ready;

static double bessi0(double x)
{
    double s = 1, t = 1;
    for (int k = 1; k < 30; k++) { t *= (x / 2 / k) * (x / 2 / k); s += t; }
    return s;
}

static double rrc(double t)             // t in symbols
{
    const double a = 0.75;
    if (fabs(t) < 1e-9) return 1 - a + 4 * a / M_PI;
    if (fabs(fabs(t) - 1 / (4 * a)) < 1e-9)
        return a / sqrt(2) * ((1 + 2 / M_PI) * sin(M_PI / (4 * a)) + (1 - 2 / M_PI) * cos(M_PI / (4 * a)));
    return (sin(M_PI * t * (1 - a)) + 4 * a * t * cos(M_PI * t * (1 + a))) / (M_PI * t * (1 - 16 * a * a * t * t));
}

static void make_pulse(void)
{
    const double beta = 4.5;            // the window's sidelobes go under the other channel's carrier
    double e = 0;
    for (int k = 0; k <= NPULSE / 2; k++) {
        double m = k - NPULSE / 2, x = m / (NPULSE / 2);
        double h = rrc(m / FINE / (40.0 / 3)) * bessi0(beta * sqrt(1 - x * x)) / bessi0(beta);
        pulse[k] = pulse[NPULSE - 1 - k] = (float)h;
        e += (k == NPULSE / 2 ? 1 : 2) * h * h;
    }
    float g = (float)(1 / sqrt(e / FINE));      // unit energy at the sample rate
    for (int k = 0; k < NPULSE; k++) pulse[k] *= g;
    pulse_ready = 1;
}

static uint32_t inc_for(double f) { return (uint32_t)(f * 4294967296.0 / 8000 + 0.5); }
static float ang(uint32_t ph) { return (float)ph * (PI2 / 4294967296.0f); }

// 1 + x^-14 + x^-17, and after 64 1s in a row on the line the next bit is inverted.
static int guard(v22_scr_t *s, int line)
{
    int inv = s->ones >= 64;
    if (inv) s->ones = 0;
    s->ones = line ? s->ones + 1 : 0;
    return inv;
}

static int scramble(v22_scr_t *s, int b)
{
    int inv = s->ones >= 64;
    int out = (b ^ inv ^ (int)(s->reg >> 13) ^ (int)(s->reg >> 16)) & 1;
    guard(s, out);
    s->reg = s->reg << 1 | (uint32_t)out;
    return out;
}

static int descramble(v22_scr_t *s, int b)
{
    int d = (b ^ (int)(s->reg >> 13) ^ (int)(s->reg >> 16)) & 1;
    d ^= guard(s, b);
    s->reg = s->reg << 1 | (uint32_t)b;
    return d;
}

static const uint8_t turn_for[4] = {1, 0, 2, 3};        // the first two bits: quarter turns
static const uint8_t bits_for[4] = {1, 0, 2, 3};        // and back

static void quarter(float *a, float *b, int q)          // times j^q
{
    float x = *a, y = *b;
    switch (q & 3) {
    case 1: *a = -y; *b = x; break;
    case 2: *a = -x; *b = -y; break;
    case 3: *a = y; *b = -x; break;
    }
}

// ---- transmitter --------------------------------------------------------------------------------------------

void v22_tx_init(v22_tx_t *t, int carrier, double dbm0)
{
    if (!pulse_ready) make_pulse();
    memset(t, 0, sizeof *t);
    t->inc = inc_for(carrier);
    // A mean power of 10 a symbol, spread over its samples, makes the power of a sine at that level.
    t->amp = MW_PEAK * powf(10.0f, (float)dbm0 / 20.0f) * sqrtf(SYM / 10);
}

void v22_tx_mode(v22_tx_t *t, v22_tx_mode_t mode) { t->mode = mode; t->symbols = 0; t->s1 = 0; }

static int data_bit(v22_tx_t *t, fsk_get_fn get, void *ctx)
{
    if (!t->shift && get) {
        int b = get(ctx);
        if (b >= 0) t->shift = (uint16_t)((b & 0xFF) << 1 | 0x200 | 0x400);
    }
    if (!t->shift) return 1;
    int b = t->shift & 1;
    t->shift >>= 1;
    if (t->shift == 1) t->shift = 0;
    return b;
}

static void symbol(v22_tx_t *t, fsk_get_fn get, void *ctx)
{
    int b[4] = {1, 1, 0, 1};                            // (01: the point used at 1200)
    switch (t->mode) {
    case V22_ONES: break;
    case V22_S1: b[0] = b[1] = t->s1; t->s1 ^= 1; break;
    case V22_DATA12: case V22_DATA24:
        for (int k = 0; k < (t->mode == V22_DATA24 ? 4 : 2); k++) b[k] = scramble(&t->scr, data_bit(t, get, ctx));
        break;
    }
    t->quad = (t->quad + turn_for[b[0] << 1 | b[1]]) & 3;
    float x = b[3] ? 3 : 1, y = b[2] ? 3 : 1;
    quarter(&x, &y, t->quad);
    memmove(t->re + 1, t->re, sizeof t->re - sizeof t->re[0]);
    memmove(t->im + 1, t->im, sizeof t->im - sizeof t->im[0]);
    t->re[0] = x;
    t->im[0] = y;
    t->symbols++;
}

void v22_tx_fill(v22_tx_t *t, int16_t *out, int n, fsk_get_fn get, void *ctx)
{
    for (int k = 0; k < n; k++) {
        t->u += 3;
        if (t->u >= 40) { t->u -= 40; symbol(t, get, ctx); }
        float x = 0, y = 0;
        const float *h = pulse + t->u * (FINE / 3);
        for (int j = 0; j < V22_SPAN; j++, h += 40 * (FINE / 3)) { x += t->re[j] * *h; y += t->im[j] * *h; }
        t->ph += t->inc;
        float a = ang(t->ph), v = t->amp * (x * cosf(a) - y * sinf(a));
        out[k] = (int16_t)lrintf(v > 32767 ? 32767 : v < -32768 ? -32768 : v);
    }
}

// ---- receiver -----------------------------------------------------------------------------------------------

void v22_rx_restart(v22_rx_t *r)
{
    memset(r->wr, 0, sizeof r->wr);
    memset(r->wi, 0, sizeof r->wi);
    r->wr[V22_EQ / 2] = 1;
    r->th = r->f = r->t_adj = 0;
    r->mse = 10;
    r->age = r->ones = r->four = 0;
    r->bits = -1;
}

void v22_rx_init(v22_rx_t *r, int carrier, double on_dbfs)
{
    if (!pulse_ready) make_pulse();
    memset(r, 0, sizeof *r);
    r->inc = inc_for(carrier);
    r->due = 1;
    r->on = (float)pow(10.0, on_dbfs / 10.0);
    r->off = r->on * 0.316f;
    v22_rx_restart(r);
}

double v22_rx_dbfs(const v22_rx_t *r) { return 10.0 * log10(r->pwr > 1e-12f ? r->pwr : 1e-12f); }
double v22_rx_hz(const v22_rx_t *r, int carrier) { return carrier + r->f * (600 / PI2); }
double v22_rx_snr(const v22_rx_t *r) { return 10.0 * log10(10.0f / (r->mse > 1e-4f ? r->mse : 1e-4f)); }

// 8N1.  A modem whose computer runs a little fast leaves out a stop bit now and then, so after 8 data bits a 0 is
// the next character's start.
static void framer(v22_rx_t *r, int b, fsk_put_fn put, void *ctx)
{
    if (r->bits < 0) { if (!b) r->bits = 0; return; }
    if (r->bits < 8) { r->byte = (uint8_t)(r->byte >> 1 | b << 7); r->bits++; return; }
    r->bytes++;
    if (put) put(ctx, r->byte);
    r->bits = b ? -1 : 0;
}

static void line_bit(v22_rx_t *r, int b, fsk_put_fn put, void *ctx)
{
    int d = descramble(&r->scr, b);
    r->ones = d ? r->ones + 1 : 0;
    framer(r, d, put, ctx);
}

static float level(float v) { return v > 2 ? 3 : v > 0 ? 1 : v > -2 ? -1 : -3; }

static void decide(v22_rx_t *r, fsk_put_fn put, void *ctx)
{
    float zr = 0, zi = 0, px = 0;
    for (int j = 0; j < V22_EQ; j++) {
        zr += r->wr[j] * r->xr[j] - r->wi[j] * r->xi[j];
        zi += r->wr[j] * r->xi[j] + r->wi[j] * r->xr[j];
        px += r->xr[j] * r->xr[j] + r->xi[j] * r->xi[j];
    }
    const float c = cosf(r->th), s = sinf(r->th);
    float vr = zr * c + zi * s, vi = zi * c - zr * s, dr, di;
    int q;
    if (r->four) {
        dr = level(vr);
        di = level(vi);
        q = dr > 0 ? (di > 0 ? 0 : 3) : di > 0 ? 1 : 2;
    } else {
        float a = 3 * vr + vi, b = 3 * vi - vr;         // turned so that the four points lie on the axes
        q = fabsf(a) > fabsf(b) ? (a > 0 ? 0 : 2) : b > 0 ? 1 : 3;
        dr = 3;
        di = 1;
        quarter(&dr, &di, q);
    }
    float er = dr - vr, ei = di - vi;
    r->mse += (er * er + ei * ei - r->mse) * (1.0f / 64);

    // Carrier: the angle between the decision and what came.
    const int new = r->age < 300;
    float pe = (vi * dr - vr * di) / (dr * dr + di * di);
    r->f += pe * (new ? 0.004f : 0.0008f);
    if (r->f > 0.12f) r->f = 0.12f;                     // +-11 Hz
    if (r->f < -0.12f) r->f = -0.12f;
    r->th += r->f + pe * (new ? 0.12f : 0.05f);
    if (r->th > PI2) r->th -= PI2;
    if (r->th < -PI2) r->th += PI2;

    // Equalizer: not from S1, whose three tones say nothing about the rest of the band.
    if (r->age > 48 && !r->s1_run) {
        float mu = (new ? 0.06f : 0.01f) / (px + 1);
        float gr = mu * (er * c - ei * s), gi = mu * (er * s + ei * c);
        for (int j = 0; j < V22_EQ; j++) {
            r->wr[j] += gr * r->xr[j] + gi * r->xi[j];
            r->wi[j] += gi * r->xr[j] - gr * r->xi[j];
        }
    }

    int d = bits_for[(q - r->quad) & 3];
    r->quad = q;
    line_bit(r, d >> 1, put, ctx);
    line_bit(r, d & 1, put, ctx);
    if (r->four) {
        quarter(&dr, &di, -q);
        line_bit(r, di > 2, put, ctx);
        line_bit(r, dr > 2, put, ctx);
    }
    r->age++;
}

// S1 turns the phase a quarter forth and back, symbol after symbol; scrambled data averages out.  Told from the half
// symbols before the equalizer, at both timings, so it works on an untrained receiver.
static void s1_look(v22_rx_t *r, float zr, float zi)
{
    float pr = r->hr[1], pi = r->hi[1];                 // a symbol ago
    float a = sqrtf((zr * zr + zi * zi) * (pr * pr + pi * pi)), i = zi * pr - zr * pi;
    float *si = &r->s1_i[r->half];
    *si = -*si;                                         // (so the alternation adds up)
    *si += ((a > 0 ? i / a : 0) - *si) * (1.0f / 16);   // each counts the same: a click's ringing alternates too
    float m = 0;
    for (int k = 0; k < 2; k++) m = fmaxf(m, fabsf(r->s1_i[k]));
    if (!r->half) return;
    if (r->carrier && m > (r->s1_run ? 0.55f : 0.78f)) {
        r->s1_run++;
        r->s1 = r->s1_run >= 12;
    } else {
        if (r->s1_run >= 20) r->s1_ended = 1;           // (100 ms is 60 symbols; it takes 24 to be sure)
        r->s1_run = r->s1 = 0;
    }
}

static void half_symbol(v22_rx_t *r, float zr, float zi, fsk_put_fn put, void *ctx)
{
    const float p = zr * zr + zi * zi;
    r->half ^= 1;
    r->pwr += (0.369f * p - r->pwr) * (1.0f / 24);      // (matched filter to a sine's level, both timings' mean)
    if (!r->carrier && r->pwr > r->on) {
        r->carrier = 1;
        r->gain2 = p;
        v22_rx_restart(r);
    } else if (r->carrier && r->pwr < r->off) {
        r->carrier = 0;
        r->ones = 0;
        r->bits = -1;
    }
    s1_look(r, zr, zi);
    memmove(r->hr + 1, r->hr, sizeof r->hr - sizeof r->hr[0]);
    memmove(r->hi + 1, r->hi, sizeof r->hi - sizeof r->hi[0]);
    r->hr[0] = zr;
    r->hi[0] = zi;
    if (!r->carrier) return;

    r->gain2 += (p - r->gain2) * (r->age < 40 ? 1.0f / 24 : r->age < 300 ? 1.0f / 200 : 1.0f / 4000);
    const float g = sqrtf(8.125f / (r->gain2 > 1e-14f ? r->gain2 : 1e-14f));
    memmove(r->xr + 1, r->xr, sizeof r->xr - sizeof r->xr[0]);
    memmove(r->xi + 1, r->xi, sizeof r->xi - sizeof r->xi[0]);
    r->xr[0] = zr * g;
    r->xi[0] = zi * g;
    if (r->half) return;

    // Timing (Gardner): halfway between two symbols the signal should be halfway between them.
    float e = r->hr[1] * (r->hr[0] - r->hr[2]) + r->hi[1] * (r->hi[0] - r->hi[2]);
    e /= r->gain2 > 1e-14f ? r->gain2 : 1e-14f;
    if (e > 1) e = 1;
    if (e < -1) e = -1;
    r->t_adj -= e * (r->age < 300 ? 0.0004f : 0.00004f);
    if (r->t_adj > 0.004f) r->t_adj = 0.004f;           // +-600 ppm
    if (r->t_adj < -0.004f) r->t_adj = -0.004f;
    r->due -= e * (r->age < 60 ? 0.4f : r->age < 300 ? 0.12f : 0.03f);
    decide(r, put, ctx);
}

void v22_rx_feed(v22_rx_t *r, const int16_t *in, int n, fsk_put_fn put, void *ctx)
{
    for (int k = 0; k < n; k++) {
        float x = in[k] * (1.0f / 32768.0f), a = ang(r->ph);
        r->ph += r->inc;
        r->re[r->pos] = r->re[r->pos + V22_TAPS] = x * cosf(a);
        r->im[r->pos] = r->im[r->pos + V22_TAPS] = -x * sinf(a);
        r->pos = r->pos + 1 == V22_TAPS ? 0 : r->pos + 1;
        r->due -= 1;
        if (r->due > 0) continue;
        // The half symbol falls between this sample and the one before: the pulse that much later.
        int f = (int)(-r->due * FINE + 0.5f);
        if (f < 0) f = 0;
        if (f > FINE) f = FINE;
        const float *p = r->re + r->pos, *q = r->im + r->pos;           // oldest first; the pulse is symmetrical
        const float *h = pulse + f;
        float zr = 0, zi = 0;
        for (int j = 0; j < V22_TAPS - 1; j++, h += FINE) { zr += *h * p[j]; zi += *h * q[j]; }
        r->due += SYM / 2 + r->t_adj;
        half_symbol(r, zr, zi, put, ctx);
    }
}
