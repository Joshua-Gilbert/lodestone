// spandsp_call.c -- calls our modem with spandsp's V.22bis caller, over a line with an echo of our own signal, noise,
// a frequency shift and a clock difference.  Built and run by test/cross_spandsp.py.
// usage: spandsp_call RATE LEVEL_DBFS ECHO_DB NOISE_DBFS SHIFT_HZ PPM SECONDS
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <tiffio.h>
#undef fsk_tx_init                          // spandsp has these names too: ours are renamed on the command line
#undef fsk_rx_init
#include <spandsp.h>
#define fsk_tx_init gl_fsk_tx_init
#define fsk_rx_init gl_fsk_rx_init
#include "modem.h"

#define N 3000
#define MAX_S 120

static uint8_t to_caller[N], to_us[N];
static int us_sent, us_got, us_bad, connected, ended, caller_sent, caller_got, caller_bad;
static int ready, hold, sh, nsh, state = -1, byte;
static uint32_t seed = 7;

static double gauss(void)
{
    double u = 0;
    for (int j = 0; j < 12; j++) { seed = seed * 1664525u + 1013904223u; u += (seed >> 8) / 16777216.0; }
    return u - 6;
}

static int caller_bit(void *p)
{
    if (!nsh) {
        if (hold > 0) { hold--; return 1; }
        if (!ready || caller_sent >= N) return 1;
        sh = to_us[caller_sent++] << 1 | 0x200;
        nsh = 10;
    }
    int b = sh & 1;
    sh >>= 1;
    nsh--;
    return b;
}

static void caller_heard(void *p, int b)
{
    if (b < 0) {
        if (b == SIG_STATUS_TRAINING_SUCCEEDED) { ready = 1; hold = 1500; }
        return;
    }
    if (!ready) return;
    if (state < 0) { if (!b) state = byte = 0; return; }
    if (state < 8) { byte |= b << state++; return; }
    if (caller_got >= N || byte != to_caller[caller_got]) caller_bad++;
    caller_got++;
    state = b ? -1 : 0;
}

static int our_byte(void *p) { return us_sent < N ? to_caller[us_sent++] : -1; }
static void we_heard(void *p, uint8_t b) { if (us_got >= N || b != to_us[us_got]) us_bad++; us_got++; }
static void our_event(void *p, const modem_ev_t *e)
{
    if (e->type == ME_CONNECT) connected = e->baud;
    if (e->type == ME_LOST || e->type == ME_NO_CARRIER) ended = 1;
}

int main(int argc, char **argv)
{
    static modem_t m;
    static double raw[8000 * MAX_S];
    int16_t ours[80] = {0}, theirs[80], in[80];
    if (argc < 8) return 2;
    int rate = atoi(argv[1]), secs = atoi(argv[7]), nraw = 0;
    double level = atof(argv[2]), echo = pow(10, atof(argv[3]) / 20), noise = 32767 / sqrt(2) * pow(10, atof(argv[4]) / 20);
    double shift = atof(argv[5]), ppm = atof(argv[6]), slip = 0, ph = 0, g = pow(10, (level + 13.14) / 20);
    for (int i = 0; i < N; i++) { to_caller[i] = (uint8_t)(gauss() * 50); to_us[i] = (uint8_t)(gauss() * 77); }
    v22bis_state_t *s = v22bis_init(NULL, rate, V22BIS_GUARD_TONE_NONE, 1, caller_bit, NULL, caller_heard, NULL);
    v22bis_tx_power(s, -10);
    modem_init(&m, NULL, our_byte, we_heard, our_event, NULL);
    modem_answer(&m);
    for (int k = 0; k < secs * 100 && k < MAX_S * 100; k++) {
        v22bis_rx(s, ours, 80);
        int n = v22bis_tx(s, theirs, 80);
        for (; n < 80; n++) theirs[n] = 0;
        for (int j = 0; j < 80; j++) raw[nraw++] = theirs[j] * g;
        for (int j = 0; j < 80; j++) {          // resampled by a windowed sinc; shifted with its Hilbert partner
            double p = nraw - 140 + j + slip, re = 0, im = 0;
            int i0 = (int)floor(p);
            slip += ppm * 1e-6;
            for (int d = -24; i0 > 30 && d <= 24; d++) {
                double u = p - (i0 + d), w = 0.5 + 0.5 * cos(M_PI * u / 26);
                int zero = fabs(u) < 1e-9;
                re += raw[i0 + d] * w * (zero ? 1 : sin(M_PI * u) / (M_PI * u));
                im += raw[i0 + d] * w * (zero ? 0 : (1 - cos(M_PI * u)) / (M_PI * u));
            }
            ph += 2 * M_PI * shift / 8000;
            double y = re * cos(ph) - im * sin(ph) + echo * ours[j] + gauss() * noise;
            in[j] = (int16_t)(y > 32767 ? 32767 : y < -32768 ? -32768 : y);
        }
        modem_run(&m, in, ours, 80);
    }
    int ok = connected == rate && !ended && us_got == N && !us_bad && caller_got == N && !caller_bad;
    printf("%s %d: caller %g dBFS, echo %g dB, noise %g dBFS, %+g Hz, %+g ppm: CONNECT %d; %d bytes from it (%d wrong), "
           "%d to it (%d wrong)\n", ok ? "ok  " : "FAIL", rate, level, atof(argv[3]), atof(argv[4]), shift, ppm, connected,
           us_got, us_bad, caller_got, caller_bad);
    return !ok;
}
