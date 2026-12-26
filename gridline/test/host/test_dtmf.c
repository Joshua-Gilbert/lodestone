// test_dtmf.c -- the DTMF receiver: every key, dialing speeds and alignments, levels, twist, frequency error,
// noise, and no digits from the call-progress tones or noise alone.
#include "check.h"
#include "dtmf.h"
#include "tonegen.h"

static const double row_f[4] = {697, 770, 852, 941}, col_f[4] = {1209, 1336, 1477, 1633};
static const char *keys = "123A456B789C*0#D";

#define MAXN (RATE * 20)
static int16_t sig[MAXN];

// Dial `s` into sig[] from `start`: on_ms of each key, then off_ms.  -> the samples used.
static int dial(const char *s, int start, int on_ms, int off_ms, double lrow, double lcol, double ferr)
{
    int pos = start;
    for (; *s; s++) {
        const char *p = strchr(keys, *s);
        int i = (int)(p - keys);
        int n = RATE * on_ms / 1000;
        add_tone(sig, pos, n, row_f[i / 4] * (1 + ferr), lrow, col_f[i % 4] * (1 + ferr), lcol);
        pos += n + RATE * off_ms / 1000;
    }
    return pos;
}

static void run(const int16_t *x, int n, char *out, int max)
{
    dtmf_t d;
    dtmf_init(&d, RATE, NULL);
    int got = 0;
    for (int k = 0; k < n; k += 80) {
        char kb[8];
        int m = dtmf_feed(&d, x + k, n - k < 80 ? n - k : 80, kb, 8);
        for (int j = 0; j < m && got < max - 1; j++) out[got++] = kb[j];
    }
    out[got] = 0;
}

static void expect(const char *dialed, int on, int off, double lr, double lc, double ferr, double noise,
                   const char *want, const char *what)
{
    memset(sig, 0, sizeof sig);
    int n = dial(dialed, RATE / 10, on, off, lr, lc, ferr) + RATE / 10;
    uint32_t seed = 12345;
    if (noise > -200) add_noise(sig, n, noise, &seed);
    char got[64];
    run(sig, n, got, sizeof got);
    CHECK(!strcmp(got, want), "%s: dialed %s, heard \"%s\", want \"%s\"", what, dialed, got, want);
}

void test_dtmf(void)
{
    g_test = "dtmf keys";
    expect("123A456B789C*0#D", 70, 70, -10, -8, 0, -300, "123A456B789C*0#D", "all 16 keys at 70/70 ms");
    expect("300", 95, 95, -10, -8, 0, -300, "300", "Hayes S11=95");
    expect("201", 50, 50, -10, -8, 0, -300, "201", "50/50 ms");
    expect("5555", 60, 60, -10, -8, 0, -300, "5555", "one key repeated");

    g_test = "dtmf alignment";
    {                                                       // 40 ms tone, 40 ms gap, at every offset in a block
        int bad = 0;
        for (int off = 0; off < 102; off += 7) {
            memset(sig, 0, sizeof sig);
            int n = dial("0123456789", RATE / 10 + off, 40, 40, -10, -8, 0) + RATE / 10;
            char got[32];
            run(sig, n, got, sizeof got);
            if (strcmp(got, "0123456789")) { bad++; printf("    offset %d: \"%s\"\n", off, got); }
        }
        CHECK(bad == 0, "40/40 ms dialing failed at %d offsets", bad);
    }

    g_test = "dtmf short";
    expect("1", 20, 100, -10, -8, 0, -300, "", "a 20 ms tone");

    g_test = "dtmf levels";
    expect("147", 70, 70, -30, -28, 0, -300, "147", "-30 dBFS");
    expect("147", 70, 70, -38, -38, 0, -300, "147", "-38 dBFS");
    expect("147", 70, 70, -50, -50, 0, -300, "", "-50 dBFS (below the floor)");
    expect("08", 70, 70, -1, -1, 0, -300, "08", "-1 dBFS each (clipping)");

    g_test = "dtmf twist";
    expect("369", 70, 70, -10, -4, 0, -300, "369", "high group +6 dB");
    expect("369", 70, 70, -4, -10, 0, -300, "369", "low group +6 dB");
    expect("369", 70, 70, -14, -2, 0, -300, "", "high group +12 dB");
    expect("369", 70, 70, -2, -14, 0, -300, "", "low group +12 dB");

    g_test = "dtmf frequency error";
    expect("2580", 70, 70, -10, -8, +0.015, -300, "2580", "+1.5%");
    expect("2580", 70, 70, -10, -8, -0.015, -300, "2580", "-1.5%");

    g_test = "dtmf noise";
    expect("1590", 70, 70, -10, -8, 0, -30, "1590", "noise 20 dB below");
    {
        memset(sig, 0, sizeof sig);
        uint32_t seed = 99;
        add_noise(sig, RATE * 10, -10, &seed);
        char got[64];
        run(sig, RATE * 10, got, sizeof got);
        CHECK(got[0] == 0, "10 s of -10 dBFS noise gave \"%s\"", got);
    }

    g_test = "dtmf talk-off";
    {                                                       // our own tones, loud, must never read as digits
        for (int id = TONE_DIAL; id < TONE_COUNT; id++) {
            tonegen_t g;
            tonegen_init(&g, RATE);
            tonegen_set(&g, (tone_id_t)id);
            int n = RATE * 13;
            for (int k = 0; k < n; k += 80) tonegen_fill(&g, sig + k, 80);
            for (int k = 0; k < n; k++) sig[k] = (int16_t)(sig[k] * 3 / 2);
            char got[64];
            run(sig, n, got, sizeof got);
            CHECK(got[0] == 0, "%s tone heard as \"%s\"", tone_name((tone_id_t)id), got);
        }
    }

    g_test = "dtmf over dial tone";
    {                                                       // a digit dialed before the dial tone stops
        memset(sig, 0, sizeof sig);
        tonegen_t g;
        tonegen_init(&g, RATE);
        tonegen_set(&g, TONE_DIAL);
        for (int k = 0; k < RATE; k += 80) tonegen_fill(&g, sig + k, 80);
        dial("3", RATE / 2, 100, 100, -10, -8, 0);
        char got[16];
        run(sig, RATE, got, sizeof got);
        CHECK(!strcmp(got, "3"), "over dial tone: \"%s\"", got);
    }
}
