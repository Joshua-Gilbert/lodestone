// check.h -- the host tests' few helpers.
#pragma once
#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

extern int g_checks, g_fails;
extern const char *g_test;

#define CHECK(cond, ...) do {                                               \
        g_checks++;                                                         \
        if (!(cond)) {                                                      \
            g_fails++;                                                      \
            printf("  FAIL %s (%s:%d): %s: ", g_test, __FILE__, __LINE__, #cond); \
            printf(__VA_ARGS__);                                            \
            printf("\n");                                                   \
        }                                                                   \
    } while (0)

#define RATE 8000

// Goertzel power of x[0..n) at f, as the peak amplitude (fraction of full scale) of a sine there.
static inline double goertzel_amp(const int16_t *x, int n, double f)
{
    double c = 2.0 * cos(2.0 * M_PI * f / RATE), s1 = 0, s2 = 0;
    for (int k = 0; k < n; k++) {
        double s0 = x[k] / 32768.0 + c * s1 - s2;
        s2 = s1;
        s1 = s0;
    }
    double e = s1 * s1 + s2 * s2 - c * s1 * s2;
    return 2.0 * sqrt(e > 0 ? e : 0) / n;
}

static inline double db(double a) { return 20.0 * log10(a > 1e-12 ? a : 1e-12); }

// Signal building: x[pos..pos+n) += a dual tone (or silence when f1 = 0) at peak dBFS levels.
static inline void add_tone(int16_t *x, int pos, int n, double f1, double l1, double f2, double l2)
{
    double a1 = 32767.0 * pow(10.0, l1 / 20.0), a2 = 32767.0 * pow(10.0, l2 / 20.0);
    for (int k = 0; k < n; k++) {
        double v = x[pos + k];
        if (f1 > 0) v += a1 * sin(2.0 * M_PI * f1 * k / RATE + 0.3);
        if (f2 > 0) v += a2 * sin(2.0 * M_PI * f2 * k / RATE + 1.1);
        x[pos + k] = (int16_t)(v > 32767 ? 32767 : v < -32768 ? -32768 : v);
    }
}

// Deterministic white noise at an rms level in dBFS (re a full-scale sine's rms).
static inline void add_noise(int16_t *x, int n, double rms_dbfs, uint32_t *seed)
{
    double rms = 32767.0 / sqrt(2.0) * pow(10.0, rms_dbfs / 20.0);
    for (int k = 0; k < n; k++) {
        double u = 0;                                   // sum of 12 uniforms: ~N(0,1)
        for (int j = 0; j < 12; j++) {
            *seed = *seed * 1664525u + 1013904223u;
            u += (*seed >> 8) / 16777216.0;
        }
        double v = x[k] + (u - 6.0) * rms;
        x[k] = (int16_t)(v > 32767 ? 32767 : v < -32768 ? -32768 : v);
    }
}

void test_tones(void);
void test_dtmf(void);
void test_hook(void);
void test_ring(void);
void test_line(void);
void test_modem(void);
void test_v22(void);
void test_voice(void);
void test_hayes(void);
void test_cell(void);
