// test_voice.c -- the voice link's frames, and the echo canceller on a made-up line: our signal comes back late,
// coloured and 15 dB down, with the person on the phone speaking or not.
#include "aec.h"
#include "check.h"
#include "vlink.h"

static int seen;
static uint8_t last_type, last[VL_MAX];
static int last_n;
static void on_frame(void *p, uint8_t t, const uint8_t *d, int n) { seen++; last_type = t; last_n = n; memcpy(last, d, (size_t)n); }

static uint32_t rnd = 9;
static double noise(void) { double u = 0; for (int j = 0; j < 12; j++) { rnd = rnd * 1664525u + 1013904223u; u += (rnd >> 8) / 16777216.0; } return u - 6; }

// Something like speech: noise through two resonances, in syllables.
typedef struct { double a1, a2, b1, b2; int n; double f1, f2, rate; } talk_t;
static double talk(talk_t *t)
{
    double x = noise(), w1 = 2 * M_PI * t->f1 / RATE, w2 = 2 * M_PI * t->f2 / RATE;
    double y = x + 2 * 0.95 * cos(w1) * t->a1 - 0.9025 * t->a2, z = y + 2 * 0.93 * cos(w2) * t->b1 - 0.8649 * t->b2;
    t->a2 = t->a1; t->a1 = y; t->b2 = t->b1; t->b1 = z;
    double s = sin(M_PI * t->rate * t->n++ / RATE);
    return z * s * s / 60;
}

static double run(aec_t *a, int ms, int delay, double far_level, double near_level, double *left, double *near_err)
{
    static double h[800];
    static double out_hist[1024];
    static talk_t F = {.f1 = 500, .f2 = 1500, .rate = 4}, N = {.f1 = 700, .f2 = 1100, .rate = 3};
    double echo = 0, rest = 0, nn = 0, ne = 0;
    for (int t = 0; t < ms * 8; t += 80) {
        int16_t s[80], l[80], o[80];
        double nr[80];
        for (int k = 0; k < 80; k++) {
            double v = far_level * talk(&F);
            v = v > 1 ? 1 : v < -1 ? -1 : v;
            s[k] = ulaw_to(ulaw_from((int16_t)(v * 32000)));
            memmove(out_hist + 1, out_hist, 799 * sizeof h[0]);
            out_hist[0] = s[k];
            double e = 0;
            for (int j = 0; j < 40; j++) e += out_hist[delay + j] * 0.12 * exp(-j / 8.0) * cos(j * 0.9);
            nr[k] = near_level * talk(&N) * 32000;
            double x = e + nr[k] + noise() * 6;
            l[k] = (int16_t)(x > 32767 ? 32767 : x < -32768 ? -32768 : x);
            echo += e * e;
        }
        aec_run(a, s, l, o, 80);
        for (int k = 0; k < 80; k++) {
            double r = o[k] - (near_level > 0 ? nr[k] : 0);
            rest += r * r;
            nn += nr[k] * nr[k];
            ne += (o[k] - nr[k]) * (o[k] - nr[k]);
        }
    }
    if (left) *left = 10 * log10(rest / (ms * 8) / 32768 / 32768 + 1e-12);
    if (near_err) *near_err = 10 * log10(nn / (ne + 1));
    return 10 * log10(echo / (rest + 1));
}

// A person's side of a cell call hisses all the time, 45 dB down, and the filter knows nothing yet: whoever is on the
// line must be heard from the first word.  (Held shut for speech recognition, they aren't.)
static double through(int open)
{
    static aec_t a;
    static int16_t far[8000], line[8000], out[8000];
    uint32_t s1 = 5, s2 = 9;
    memset(far, 0, sizeof far);
    memset(line, 0, sizeof line);
    aec_init(&a);
    a.open = open;
    add_noise(far, 8000, -45, &s1);
    add_noise(line, 8000, -25, &s2);
    for (int k = 200; k < 8000; k++) line[k] = (int16_t)(line[k] + far[k - 200] / 6);
    double in = 0, got = 0;
    for (int k = 0; k < 8000; k += 80) aec_run(&a, far + k, line + k, out + k, 80);
    for (int k = 800; k < 8000; k++) in += (double)line[k] * line[k], got += (double)out[k] * out[k];
    return 10 * log10(got / in);
}

void test_voice(void)
{
    g_test = "heard over hiss";
    CHECK(through(1) > -1, "%.1f dB", through(1));
    CHECK(through(0) < -20, "%.1f dB", through(0));

    g_test = "frames";
    {
        static vl_rx_t r;
        uint8_t f[VL_FRAME], d[VL_MAX];
        for (int k = 0; k < VL_MAX; k++) d[k] = (uint8_t)(k * 7 + 0xA0);
        for (int n = 0; n <= VL_MAX; n += 50) {
            int m = vl_build(f, 'A', d, n);
            CHECK(m == n + 4, "%d", m);
            seen = 0;
            for (int k = 0; k < m; k++) vl_feed(&r, f + k, 1, on_frame, NULL);
            CHECK(seen == 1 && last_type == 'A' && last_n == n && !memcmp(last, d, (size_t)n), "%d: seen %d n %d", n, seen, last_n);
        }
        int m = vl_build(f, 'C', "ring 4", 6);
        seen = 0;
        vl_feed(&r, (const uint8_t *)"\r\n> voice\r\n", 11, on_frame, NULL);       // the console's words before it
        f[5] ^= 1;
        vl_feed(&r, f, m, on_frame, NULL);
        CHECK(seen == 0 && r.bad == 1, "a broken frame got through (%d)", seen);
        f[5] ^= 1;
        vl_feed(&r, f, m, on_frame, NULL);
        CHECK(seen == 1 && last_n == 6 && !memcmp(last, "ring 4", 6), "after it: %d", seen);
    }
    g_test = "u-law";
    {
        int worst = 0;
        for (int v = -32768; v < 32768; v += 7) {
            int e = abs(ulaw_to(ulaw_from((int16_t)v)) - v);
            if (abs(v) < 32000 && e * 1000 / (abs(v) + 200) > worst) worst = e * 1000 / (abs(v) + 200);
        }
        CHECK(worst < 40, "error %d/1000", worst);
        CHECK(ulaw_from(0) == 0xFF && ulaw_to(0xFF) == 0 && ulaw_from(32767) == 0x80, "%02X %02X", ulaw_from(0), ulaw_from(32767));
    }
    const int delays[] = {90, 280, 500};
    for (int i = 0; i < 3; i++) {
        static aec_t a;
        g_test = "echo";
        aec_init(&a);
        double left, clean;
        double first = run(&a, 1000, delays[i], 1, 0, NULL, NULL);
        double then = run(&a, 3000, delays[i], 1, 0, &left, NULL);
        CHECK(first > 4, "delay %d: %.1f dB in the first second", delays[i], first);
        CHECK(then > 35, "delay %d: %.1f dB after it", delays[i], then);
        CHECK(aec_erle(&a) > 18, "the filter alone: %.1f dB", aec_erle(&a));
        run(&a, 3000, delays[i], 1, 1, NULL, &clean);
        CHECK(clean > 8, "delay %d: the person, over us: %.1f dB clean", delays[i], clean);
        then = run(&a, 1000, delays[i], 1, 0, NULL, NULL);
        CHECK(then > 30, "delay %d: %.1f dB after they both spoke", delays[i], then);
        run(&a, 1000, delays[i], 0, 1, NULL, NULL);
        run(&a, 2000, delays[i], 0, 1, NULL, &clean);
        CHECK(clean > 25, "delay %d: the person alone: %.1f dB clean", delays[i], clean);
        aec_call(&a);
        first = run(&a, 1000, delays[i], 1, 0, NULL, NULL);
        CHECK(first > 30, "delay %d: %.1f dB in a second call's first second", delays[i], first);
    }
}
