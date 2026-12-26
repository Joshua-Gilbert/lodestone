// tonegen.c -- see tonegen.h.  Phase accumulators into a 1024-point sine table with linear interpolation, so the
// frequencies are exact to 0.001 Hz at 8 kHz and the phase runs on unbroken across a cadence's off periods.  Each
// burst rises and falls over 2 ms, which keeps the edges from clicking.
#include "tonegen.h"
#include <math.h>
#include <stddef.h>

#define TBL_BITS 10
#define TBL_N (1 << TBL_BITS)
#define FRAC_BITS 15
#define MW_PEAK 22737.0             // 0 dBm0: 32767 * 10^(-3.14/20)
#define RAMP_MS 2

static int16_t tbl[TBL_N + 1];
static int tbl_ready;

static const tone_spec_t specs[TONE_COUNT] = {
    [TONE_OFF]      = {0, 0, 0, 0, 0, 0},
    [TONE_DIAL]     = {350, 440, -13, -13, 0, 0},
    [TONE_RINGBACK] = {440, 480, -19, -19, 2000, 4000},
    [TONE_BUSY]     = {480, 620, -24, -24, 500, 500},
    [TONE_REORDER]  = {480, 620, -24, -24, 250, 250},
    [TONE_MW]       = {1004, 0, 0, 0, 0, 0},
};

static const char *const names[TONE_COUNT] = {"off", "dial", "ringback", "busy", "reorder", "mw"};

const tone_spec_t *tone_spec(tone_id_t id) { return (unsigned)id < TONE_COUNT ? &specs[id] : NULL; }
const char *tone_name(tone_id_t id) { return (unsigned)id < TONE_COUNT ? names[id] : "?"; }

static uint32_t inc_for(int f, int rate) { return (uint32_t)((double)f * 4294967296.0 / rate + 0.5); }
static int32_t amp_for(int f, int dbm0) { return f ? (int32_t)(MW_PEAK * pow(10.0, dbm0 / 20.0) + 0.5) : 0; }

void tonegen_init(tonegen_t *g, int rate)
{
    if (!tbl_ready) {
        for (int i = 0; i <= TBL_N; i++) tbl[i] = (int16_t)lrint(32767.0 * sin(2.0 * M_PI * i / TBL_N));
        tbl_ready = 1;
    }
    g->rate = rate;
    g->id = TONE_OFF;
    g->ph1 = g->ph2 = 0;
    g->inc1 = g->inc2 = 0;
    g->amp1 = g->amp2 = 0;
    g->pos = 0;
    g->on_n = g->period_n = 0;
    g->trim_db = g->busy_db = 0;
}

#define TRIM_MAX 9
#define BUSY_MAX 11             // brings busy and reorder up to dial tone's level; the sum still fits 16 bits at +9

static void set_amps(tonegen_t *g)
{
    const tone_spec_t *s = &specs[g->id];
    int t = g->id == TONE_MW ? 0 : g->trim_db;
    if (g->id == TONE_BUSY || g->id == TONE_REORDER) t += g->busy_db;
    g->amp1 = amp_for(s->f1, s->level1 + t);
    g->amp2 = amp_for(s->f2, s->level2 + t);
}

void tonegen_set_trim(tonegen_t *g, int db)
{
    g->trim_db = db < 0 ? 0 : db > TRIM_MAX ? TRIM_MAX : db;
    set_amps(g);
}

void tonegen_set_busy(tonegen_t *g, int db)
{
    g->busy_db = db < 0 ? 0 : db > BUSY_MAX ? BUSY_MAX : db;
    set_amps(g);
}

void tonegen_set(tonegen_t *g, tone_id_t id)
{
    if ((unsigned)id >= TONE_COUNT) id = TONE_OFF;
    if (id == g->id) return;
    const tone_spec_t *s = &specs[id];
    g->id = id;
    g->inc1 = inc_for(s->f1, g->rate);
    g->inc2 = inc_for(s->f2, g->rate);
    set_amps(g);
    g->pos = 0;
    g->on_n = (uint32_t)s->on_ms * g->rate / 1000;
    g->period_n = s->off_ms ? (uint32_t)(s->on_ms + s->off_ms) * g->rate / 1000 : 0;
}

static inline int32_t sine(uint32_t ph)
{
    uint32_t i = ph >> (32 - TBL_BITS);
    int32_t f = (int32_t)((ph >> (32 - TBL_BITS - FRAC_BITS)) & ((1 << FRAC_BITS) - 1));
    int32_t a = tbl[i], b = tbl[i + 1];
    return a + (((b - a) * f) >> FRAC_BITS);
}

void tonegen_fill(tonegen_t *g, int16_t *out, int n)
{
    if (g->id == TONE_OFF) {
        for (int k = 0; k < n; k++) out[k] = 0;
        return;
    }
    int32_t ramp = g->rate * RAMP_MS / 1000;
    for (int k = 0; k < n; k++) {
        int32_t v = (g->amp1 * sine(g->ph1) + g->amp2 * sine(g->ph2)) >> 15;
        g->ph1 += g->inc1;
        g->ph2 += g->inc2;
        int32_t gate;                                       // 0 .. ramp
        if (g->period_n) {
            uint32_t p = g->pos % g->period_n;
            if (p < g->on_n) {
                int32_t up = (int32_t)p + 1, down = (int32_t)(g->on_n - p);
                gate = up < down ? up : down;
                if (gate > ramp) gate = ramp;
            } else {
                gate = 0;
            }
        } else {
            gate = g->pos < (uint32_t)ramp ? (int32_t)g->pos + 1 : ramp;
        }
        g->pos++;
        if (g->period_n && g->pos >= 0x80000000u) g->pos %= g->period_n;     // (wrap on whole periods)
        if (!g->period_n && g->pos > (uint32_t)ramp) g->pos = ramp + 1;
        v = v * gate / ramp;
        out[k] = (int16_t)(v > 32767 ? 32767 : v < -32768 ? -32768 : v);
    }
}
