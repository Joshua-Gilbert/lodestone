// dtmf.c -- see dtmf.h.  Samples are taken as fractions of full scale, so a sine of peak A (0..1) over a block of N
// samples gives a Goertzel energy of about (A N / 2)^2, and the block's sum of squares is about N A^2 / 2.
#include "dtmf.h"
#include <math.h>

static const float row_f[4] = {697, 770, 852, 941};
static const float col_f[4] = {1209, 1336, 1477, 1633};
static const char keymap[4][4] = {
    {'1', '2', '3', 'A'},
    {'4', '5', '6', 'B'},
    {'7', '8', '9', 'C'},
    {'*', '0', '#', 'D'},
};

void dtmf_default_params(dtmf_params_t *p)
{
    p->min_dbfs = -42.0f;
    p->normal_twist_db = 8.0f;
    p->reverse_twist_db = 8.0f;
    p->rel_peak_db = 6.0f;
    p->min_fraction = 0.45f;
}

static float db2pow(float db) { return powf(10.0f, db / 10.0f); }

static void reset_block(dtmf_t *d)
{
    for (int i = 0; i < 8; i++) d->s1[i] = d->s2[i] = 0.0f;
    d->energy = 0.0f;
    d->n = 0;
}

void dtmf_init(dtmf_t *d, int rate, const dtmf_params_t *p)
{
    dtmf_params_t def;
    if (!p) { dtmf_default_params(&def); p = &def; }
    d->rate = rate;
    d->n_block = (rate * 102 + 4000) / 8000;
    for (int i = 0; i < 4; i++) {
        d->coef[i] = 2.0f * cosf(2.0f * (float)M_PI * row_f[i] / rate);
        d->coef[4 + i] = 2.0f * cosf(2.0f * (float)M_PI * col_f[i] / rate);
    }
    float a = powf(10.0f, p->min_dbfs / 20.0f) * d->n_block / 2.0f;
    d->min_e = a * a;
    d->normal_twist = db2pow(p->normal_twist_db);
    d->reverse_twist = db2pow(p->reverse_twist_db);
    d->rel_peak = db2pow(p->rel_peak_db);
    d->min_fraction = p->min_fraction;
    d->last_hit = d->in_digit = 0;
    d->last.row_dbfs = d->last.col_dbfs = d->last.total_dbfs = -120.0f;
    d->last.key = 0;
    d->blocks = 0;
    reset_block(d);
}

static float to_dbfs(float e, int n)          // Goertzel energy -> the peak dBFS of the sine that would give it
{
    float a = 2.0f * sqrtf(e) / n;
    return a > 1e-6f ? 20.0f * log10f(a) : -120.0f;
}

static char block_decide(dtmf_t *d)
{
    float e[8];
    for (int i = 0; i < 8; i++) e[i] = d->s1[i] * d->s1[i] + d->s2[i] * d->s2[i] - d->coef[i] * d->s1[i] * d->s2[i];
    int r = 0, c = 4;
    for (int i = 1; i < 4; i++) {
        if (e[i] > e[r]) r = i;
        if (e[4 + i] > e[c]) c = 4 + i;
    }
    float er = e[r], ec = e[c];
    d->last.row_dbfs = to_dbfs(er, d->n_block);
    d->last.col_dbfs = to_dbfs(ec, d->n_block);
    float rms_peak = sqrtf(2.0f * d->energy / d->n_block);
    d->last.total_dbfs = rms_peak > 1e-6f ? 20.0f * log10f(rms_peak) : -120.0f;

    if (er < d->min_e || ec < d->min_e) return 0;
    if (ec > er) { if (ec > er * d->reverse_twist) return 0; }
    else if (er > ec * d->normal_twist) return 0;
    for (int i = 0; i < 4; i++) {
        if (i != r && e[i] * d->rel_peak > er) return 0;
        if (4 + i != c && e[4 + i] * d->rel_peak > ec) return 0;
    }
    if (er + ec < d->min_fraction * d->energy * d->n_block / 2.0f) return 0;
    return keymap[r][c - 4];
}

int dtmf_feed(dtmf_t *d, const int16_t *x, int n, char *keys, int max)
{
    int got = 0;
    for (int k = 0; k < n; k++) {
        float v = x[k] * (1.0f / 32768.0f);
        for (int i = 0; i < 8; i++) {
            float s0 = v + d->coef[i] * d->s1[i] - d->s2[i];
            d->s2[i] = d->s1[i];
            d->s1[i] = s0;
        }
        d->energy += v * v;
        if (++d->n < d->n_block) continue;

        char hit = block_decide(d);
        d->last.key = hit;
        d->blocks++;
        reset_block(d);
        if (hit == d->last_hit && hit != d->in_digit) {        // two blocks agree on a change
            d->in_digit = hit;
            if (hit && got < max) keys[got++] = hit;
        }
        d->last_hit = hit;
    }
    return got;
}
