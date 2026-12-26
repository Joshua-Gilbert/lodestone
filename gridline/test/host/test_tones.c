// test_tones.c -- the call-progress tones: frequencies, levels, purity, cadence, clean edges.
#include "check.h"
#include "tonegen.h"

static int16_t buf[RATE * 13];

static void render(tone_id_t id, int n)
{
    tonegen_t g;
    tonegen_init(&g, RATE);
    tonegen_set(&g, id);
    for (int k = 0; k < n; k += 80) tonegen_fill(&g, buf + k, n - k < 80 ? n - k : 80);   // the firmware's 10 ms blocks
}

// A tone's on and off periods, from its envelope, checked against on_ms/off_ms to 3 ms.  Two tones beat (ringback's
// 440 + 480 Hz nulls every 25 ms), so only 30 ms of quiet counts as off, timed from where the quiet began.
static void cadence(tone_id_t id, int seconds, int on_ms, int off_ms)
{
    int n = RATE * seconds;
    render(id, n);
    int win = RATE / 1000, on = 0, run_start = 0, runs = 0, bad = 0, last_loud = -1000;
    for (int ms = 0; ms * win < n; ms++) {
        int peak = 0;
        for (int k = 0; k < win; k++) { int v = abs(buf[ms * win + k]); if (v > peak) peak = v; }
        int edge = -1;
        if (peak > 200) {
            if (!on) edge = ms;
            last_loud = ms;
        } else if (on && ms - last_loud >= 30) {
            edge = last_loud + 1;
        }
        if (edge >= 0) {
            int len = edge - run_start;
            if (run_start > 0) {
                int want = on ? on_ms : off_ms;
                if (abs(len - want) > 3) bad++;
                runs++;
            }
            on = !on;
            run_start = edge;
        }
    }
    CHECK(bad == 0, "%s: %d of %d periods off cadence", tone_name(id), bad, runs);
    CHECK(runs >= 2 * seconds * 1000 / (on_ms + off_ms) - 2, "%s: only %d periods in %d s", tone_name(id), runs,
          seconds);
}

static void level(tone_id_t id, int n_ms)
{
    const tone_spec_t *s = tone_spec(id);
    int n = RATE * n_ms / 1000;
    render(id, n);
    int skip = RATE / 100;                                  // past the 2 ms rise
    double f[2] = {s->f1, s->f2}, l[2] = {s->level1, s->level2};
    for (int i = 0; i < 2; i++) {
        if (!f[i]) continue;
        double want = l[i] - 3.14;                          // dBm0 -> peak dBFS
        double got = db(goertzel_amp(buf + skip, n - skip, f[i]));
        CHECK(fabs(got - want) < 0.1, "%s %g Hz: %.2f dBFS, want %.2f", tone_name(id), f[i], got, want);
    }
    double stray = db(goertzel_amp(buf + skip, n - skip, 1700.0));        // nothing elsewhere
    CHECK(stray < -70.0, "%s: %.1f dBFS at 1700 Hz", tone_name(id), stray);
}

void test_tones(void)
{
    g_test = "tone levels";
    level(TONE_DIAL, 1000);
    level(TONE_RINGBACK, 1500);
    level(TONE_BUSY, 400);
    level(TONE_REORDER, 200);
    level(TONE_MW, 1000);

    g_test = "tone frequency";
    {                                                       // 1004 Hz, counted over 10 s of zero crossings
        int n = RATE * 10;
        render(TONE_MW, n);
        int up = 0;
        double first = -1, last = 0;
        for (int k = 1; k < n; k++)
            if (buf[k - 1] < 0 && buf[k] >= 0) {
                double t = (k - 1 + (double)-buf[k - 1] / (buf[k] - buf[k - 1])) / RATE;
                if (first < 0) first = t; else up++;
                last = t;
            }
        double f = up / (last - first);
        CHECK(fabs(f - 1004.0) < 0.01, "1004 Hz tone measures %.4f Hz", f);
    }

    g_test = "tone cadence";
    cadence(TONE_RINGBACK, 13, 2000, 4000);
    cadence(TONE_BUSY, 5, 500, 500);
    cadence(TONE_REORDER, 3, 250, 250);
    {
        render(TONE_DIAL, RATE * 2);
        int gaps = 0;
        for (int k = RATE / 100; k < RATE * 2; k += RATE / 1000) {
            int peak = 0;
            for (int j = 0; j < RATE / 1000 * 4; j++) { int v = abs(buf[k + j]); if (v > peak) peak = v; }
            if (peak < 1000) gaps++;
        }
        CHECK(gaps == 0, "dial tone has %d quiet stretches", gaps);
    }

    g_test = "tone edges";
    {                                                       // busy's on/off edges rise over 2 ms, no steps
        render(TONE_BUSY, RATE * 2);
        int worst = 0;
        for (int k = 1; k < RATE * 2; k++) { int d = abs(buf[k] - buf[k - 1]); if (d > worst) worst = d; }
        // the largest step of two -24 dBm0 sines at 620 Hz is about 2 * 1435 * 2pi * 620/8000 = 1400
        CHECK(worst < 1500, "a %d-count step in busy tone", worst);
        CHECK(abs(buf[0]) < 100, "busy starts at %d", buf[0]);
    }

    g_test = "tone trim";
    {
        tonegen_t g;
        tonegen_init(&g, RATE);
        for (int trim = 0; trim <= 12; trim += 3) {                     // 12 clamps to 9
            int want = trim > 9 ? 9 : trim;
            tonegen_set_trim(&g, trim);
            for (int id = TONE_DIAL; id < TONE_COUNT; id++) {
                tonegen_set(&g, (tone_id_t)id);
                const tone_spec_t *s = tone_spec((tone_id_t)id);
                int n = RATE / 2;
                tonegen_fill(&g, buf, n);
                int skip = RATE / 100, peak = 0;
                for (int k = 0; k < n; k++) if (abs(buf[k]) > peak) peak = abs(buf[k]);
                double got = db(goertzel_amp(buf + skip, s->on_ms && s->on_ms < 500 ? RATE / 5 : n - skip, s->f1));
                double exp = s->level1 + (id == TONE_MW ? 0 : want) - 3.14;
                CHECK(fabs(got - exp) < 0.15, "%s trim %d: %.2f dBFS, want %.2f", tone_name((tone_id_t)id), trim, got, exp);
                CHECK(peak < 32767, "%s trim %d clips", tone_name((tone_id_t)id), trim);
            }
            tonegen_set(&g, TONE_OFF);
        }
        tonegen_set_trim(&g, 6);                                         // mid-burst: level changes, cadence goes on
        tonegen_set(&g, TONE_BUSY);
        tonegen_fill(&g, buf, 800);
        uint32_t pos = g.pos;
        tonegen_set_trim(&g, 0);
        CHECK(g.pos == pos, "trim restarted the cadence");
    }

    g_test = "busy boost";
    {
        tonegen_t g;
        tonegen_init(&g, RATE);
        tonegen_set_trim(&g, 9);
        tonegen_set_busy(&g, 20);                                        // clamps to 11: dial tone's level
        for (int id = TONE_DIAL; id < TONE_COUNT; id++) {
            tonegen_set(&g, (tone_id_t)id);
            const tone_spec_t *s = tone_spec((tone_id_t)id);
            int n = RATE / 2, skip = RATE / 100, peak = 0;
            tonegen_fill(&g, buf, n);
            for (int k = 0; k < n; k++) if (abs(buf[k]) > peak) peak = abs(buf[k]);
            double got = db(goertzel_amp(buf + skip, s->on_ms && s->on_ms < 500 ? RATE / 5 : n - skip, s->f1));
            double exp = s->level1 + (id == TONE_MW ? 0 : 9) + (id == TONE_BUSY || id == TONE_REORDER ? 11 : 0) - 3.14;
            CHECK(fabs(got - exp) < 0.15, "%s boosted: %.2f dBFS, want %.2f", tone_name((tone_id_t)id), got, exp);
            CHECK(peak < 32767, "%s boosted clips", tone_name((tone_id_t)id));
        }
    }

    g_test = "tone switching";
    {
        tonegen_t g;
        tonegen_init(&g, RATE);
        tonegen_set(&g, TONE_BUSY);
        tonegen_fill(&g, buf, 2400);                        // 300 ms into a burst
        tonegen_set(&g, TONE_BUSY);                         // the same again: no restart
        CHECK(g.pos == 2400, "setting the same tone restarted it (pos %u)", (unsigned)g.pos);
        tonegen_set(&g, TONE_OFF);
        tonegen_fill(&g, buf, 80);
        int nz = 0;
        for (int k = 0; k < 80; k++) nz |= buf[k];
        CHECK(nz == 0, "TONE_OFF is not silent");
    }
}
