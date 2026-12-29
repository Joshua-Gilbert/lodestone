// test_cell.c -- the line as a cell phone's extension: line.c and cell.c together, as the firmware joins them (each
// other's news by queue, a moment later), against a phone that behaves as HFP says: its indicators change one at a
// time, some way behind what it's told.
#include "cell.h"
#include "check.h"
#include "jbuf.h"
#include "line.h"

typedef struct {
    line_t l;
    cell_t c;
    uint32_t t;
    int shk;
    line_event_t q[64];
    int nq;
    int cmd[64], ncmd;                  // what cell.c wants of the line
    char log[1024];                     // what it asked of the phone
    // the phone's plans: at .at, set these
    struct { uint32_t at; int call, setup, audio; } plan[16];
    int np;
} sim_t;

static void on_line(void *ctx, const line_event_t *e)
{
    sim_t *s = ctx;
    if (s->nq < 64) s->q[s->nq++] = *e;
}

static void later(sim_t *s, uint32_t ms, int call, int setup, int audio)
{
    s->plan[s->np].at = s->t + ms;
    s->plan[s->np].call = call;
    s->plan[s->np].setup = setup;
    s->plan[s->np++].audio = audio;
}

static void on_act(void *ctx, cell_act_t a, const char *arg)
{
    static const char *names[] = {"", "", "", "", "answer", "hangup", "dial", "key", "swap", "audio", "noaudio"};
    sim_t *s = ctx;
    if (a <= CA_LINE_REFUSE) { s->cmd[s->ncmd++] = a; return; }
    size_t n = strlen(s->log);
    snprintf(s->log + n, sizeof s->log - n, "%s%s%s;", names[a], *arg ? " " : "", arg);
    if (a == CA_ANSWER && s->c.setup == SETUP_INCOMING) { later(s, 100, 1, SETUP_INCOMING, 0); later(s, 130, 1, 0, 0); later(s, 400, 1, 0, 1); }
    if (a == CA_HANGUP) { later(s, 150, 0, s->c.setup, s->c.audio); later(s, 170, 0, 0, s->c.audio); later(s, 300, 0, 0, 0); }
    if (a == CA_AUDIO_ON) later(s, 200, s->c.call, s->c.setup, 1);
    if (a == CA_AUDIO_OFF) later(s, 200, s->c.call, s->c.setup, 0);
}

static void init(sim_t *s, int link)
{
    memset(s, 0, sizeof *s);
    s->t = 5000;
    cell_init(&s->c, on_act, s);
    line_init(&s->l, NULL, s->t, 0, on_line, s);
    cell_link(&s->c, link);
}

static void run(sim_t *s, int ms)
{
    for (int i = 0; i < ms; i++, s->t++) {
        s->l.cell_ok = s->c.link;
        for (int k = 0; k < s->ncmd; k++) {
            if (s->cmd[k] == CA_LINE_RING) line_cell_ring(&s->l);
            else if (s->cmd[k] == CA_LINE_STOP) line_cell_stop(&s->l);
            else if (s->cmd[k] == CA_LINE_OVER) line_hangup(&s->l);
            else line_cell_refuse(&s->l);
        }
        s->ncmd = 0;
        line_tick(&s->l, s->t, s->shk);
        for (int k = 0; k < s->np; k++)
            if (s->plan[k].at == s->t) { s->c.call = s->plan[k].call; s->c.setup = (cell_setup_t)s->plan[k].setup; s->c.audio = s->plan[k].audio; }
        if (s->t % 20) continue;
        for (int k = 0; k < s->nq; k++) cell_line(&s->c, s->t, &s->q[k]);
        s->nq = 0;
        cell_tick(&s->c, s->t);
    }
}

static void hook(sim_t *s, int up) { s->shk = up; run(s, up ? 300 : 1500); }
static void keys(sim_t *s, const char *k) { for (; *k; k++) { line_dtmf(&s->l, *k); run(s, 150); } }

#define STATE(st) CHECK(s.l.state == (st), "%s, not %s; log %s", line_state_name(s.l.state), line_state_name(st), s.log)
#define LOG(want) CHECK(!strcmp(s.log, want), "\"%s\"", s.log)

static void calls(void)
{
    sim_t s;

    g_test = "cell rings, answered on the line";
    init(&s, 1);
    s.c.setup = SETUP_INCOMING;
    run(&s, 9000);
    STATE(LS_RINGING);
    hook(&s, 1);
    STATE(LS_CELL);
    LOG("answer;");
    run(&s, 60000);
    STATE(LS_CELL);
    keys(&s, "5#");
    LOG("answer;key 5;key #;");
    hook(&s, 0);
    run(&s, 3000);
    LOG("answer;key 5;key #;hangup;");
    STATE(LS_IDLE);

    g_test = "cell rings long";                             // past the line's own ten bursts
    init(&s, 1);
    s.c.setup = SETUP_INCOMING;
    run(&s, 90000);
    STATE(LS_RINGING);

    g_test = "cell gives up, or answers itself";
    for (int call = 0; call < 2; call++) {
        init(&s, 1);
        s.c.setup = SETUP_INCOMING;
        run(&s, 3000);
        if (call) { s.c.call = 1; run(&s, 40); }
        s.c.setup = SETUP_NONE;
        run(&s, 100);
        STATE(LS_IDLE);
        run(&s, 5000);
        LOG("");
        hook(&s, 1);                                        // and the line is its own again
        STATE(LS_DIALTONE);
    }

    g_test = "cell rings while the line is busy";           // rings once it's free
    init(&s, 1);
    hook(&s, 1);
    s.c.setup = SETUP_INCOMING;
    run(&s, 4000);
    STATE(LS_DIALTONE);
    hook(&s, 0);
    run(&s, 1000);
    STATE(LS_RINGING);

    g_test = "cell ringing off";
    init(&s, 1);
    s.c.ring_on = 0;
    s.c.setup = SETUP_INCOMING;
    run(&s, 5000);
    STATE(LS_IDLE);

    g_test = "cell picked up as the caller gives up";
    init(&s, 1);
    s.c.setup = SETUP_INCOMING;
    run(&s, 3000);
    s.shk = 1;
    run(&s, 30);
    s.c.setup = SETUP_NONE;
    s.log[0] = 0;
    run(&s, 8000);
    CHECK(s.l.state != LS_CELL, "stuck in %s", line_state_name(s.l.state));

    g_test = "dial out";
    init(&s, 1);
    hook(&s, 1);
    keys(&s, "92535550100");                                // (whole: no gap to wait for)
    STATE(LS_CELL);
    LOG("dial 2535550100;");
    later(&s, 300, 0, SETUP_DIALING, 0);
    later(&s, 900, 0, SETUP_DIALING, 1);
    later(&s, 2000, 0, SETUP_ALERTING, 1);
    later(&s, 9000, 1, SETUP_ALERTING, 1);
    later(&s, 9030, 1, 0, 1);
    later(&s, 30000, 0, 0, 1);                              // they hang up first
    later(&s, 30100, 0, 0, 0);
    run(&s, 29900);
    STATE(LS_CELL);
    run(&s, 1000);
    STATE(LS_LOCKOUT);
    hook(&s, 0);
    LOG("dial 2535550100;");
    STATE(LS_IDLE);

    g_test = "dial forms";
    const char *in[] = {"912535550100", "9911", "911", "9*86", "90114420"}, *out[] = {"dial 12535550100;", "dial 911;", "dial 911;", "dial *86;", "dial 0114420;"};
    for (int k = 0; k < 5; k++) {
        init(&s, 1);
        hook(&s, 1);
        keys(&s, in[k]);
        if (k) { STATE(LS_DIGITS); LOG(""); run(&s, 4200); }
        LOG(out[k]);
        STATE(LS_CELL);
    }

    g_test = "dial hung up before the gap";
    init(&s, 1);
    hook(&s, 1);
    keys(&s, "911");
    hook(&s, 0);
    run(&s, 10000);
    LOG("");

    g_test = "dial refused, or never shows";
    init(&s, 1);
    hook(&s, 1);
    keys(&s, "92535550100");
    run(&s, 200);
    cell_failed(&s.c);
    run(&s, 100);
    STATE(LS_REORDER);
    init(&s, 1);
    hook(&s, 1);
    keys(&s, "92535550100");
    run(&s, 15200);
    STATE(LS_REORDER);

    g_test = "no cell phone";
    init(&s, 0);
    hook(&s, 1);
    keys(&s, "911");
    run(&s, 4200);
    STATE(LS_REORDER);
    LOG("");

    g_test = "the phone goes out of range";
    init(&s, 1);
    hook(&s, 1);
    keys(&s, "92535550100");
    later(&s, 100, 1, 0, 1);
    run(&s, 5000);
    cell_link(&s.c, 0);
    run(&s, 100);
    STATE(LS_LOCKOUT);

    g_test = "sound asked for";                             // a phone that keeps the call's sound to itself
    init(&s, 1);
    hook(&s, 1);
    keys(&s, "92535550100");
    later(&s, 100, 1, 0, 0);
    run(&s, 2500);
    LOG("dial 2535550100;audio;");
    CHECK(s.c.audio, "no sound");

    g_test = "the phone's own call";                        // its sound goes back; then 9 takes it over
    init(&s, 1);
    s.c.call = 1;
    s.c.audio = 1;
    run(&s, 2000);
    LOG("noaudio;");
    hook(&s, 1);
    STATE(LS_DIALTONE);
    keys(&s, "9");
    run(&s, 6000);
    LOG("noaudio;audio;");
    STATE(LS_CELL);
    init(&s, 1);
    hook(&s, 1);
    keys(&s, "9");
    run(&s, 4300);
    STATE(LS_REORDER);

    g_test = "call waiting";
    init(&s, 1);
    hook(&s, 1);
    keys(&s, "92535550100");
    later(&s, 100, 1, 0, 1);
    run(&s, 1000);
    s.shk = 0; run(&s, 500); s.shk = 1; run(&s, 500);       // a flash with nobody waiting does nothing
    STATE(LS_CELL);
    LOG("dial 2535550100;");
    s.c.setup = SETUP_INCOMING;
    run(&s, 1000);
    s.shk = 0; run(&s, 500); s.shk = 1; run(&s, 500);
    LOG("dial 2535550100;swap;");
    STATE(LS_CELL);

    g_test = "pairing code";
    init(&s, 0);
    hook(&s, 1);
    keys(&s, "*28");
    STATE(LS_LOCKOUT);
}

// Two clocks 200 ppm apart (HFP allows 20 each; the codec's is close), the phone's blocks of 60 arriving up to 15 ms
// late: a sine comes through whole.
static void clocks(double ppm)
{
    static jbuf_t j;
    static int16_t out[8000 * 60];
    int16_t x[60];
    uint32_t seed = 7;
    double tw = 0, ph = 0;
    int n = 0;
    jb_init(&j, 240);
    for (int ms10 = 0; ms10 < 6000; ms10++) {
        while (tw <= ms10 * 10.0) {
            for (int k = 0; k < 60; k++, ph += 1) x[k] = (int16_t)(8000 * sin(2 * M_PI * 400 * ph / 8000));
            jb_put(&j, x, 60);
            seed = seed * 1664525u + 1013904223u;
            static double due;
            if (ms10 == 0) due = 0;
            due += 7.5 / (1 + ppm * 1e-6);
            tw = due + (seed >> 24) * 15.0 / 255;
        }
        jb_get(&j, out + n, 80);
        n += 80;
    }
    CHECK(j.gaps == 0, "%u gaps at %.0f ppm", (unsigned)j.gaps, ppm);
    int want = (int)fabs(ppm * 1e-6 * n), lo = want > 80 ? want - 80 : 0;
    CHECK((int)j.slips >= lo && (int)j.slips <= want + 80, "%u slips at %.0f ppm, about %d expected", (unsigned)j.slips, ppm, want);
    int jump = 0;
    for (int k = 8001; k < n; k++) if (abs(out[k] - out[k - 1]) > jump) jump = abs(out[k] - out[k - 1]);
    CHECK(jump < 2700, "a step of %d (the sine's own is 2513)", jump);
}

void test_cell(void)
{
    calls();
    g_test = "two clocks";
    clocks(0);
    clocks(200);
    clocks(-200);

    g_test = "clock buffer dry and full";
    static jbuf_t j;
    int16_t x[80], big[600];
    for (int k = 0; k < 600; k++) big[k] = 1000;
    jb_init(&j, 240);
    jb_get(&j, x, 80);
    CHECK(x[0] == 0 && x[79] == 0, "sound from nothing");
    jb_put(&j, big, 600);
    jb_put(&j, big, 600);                                   // (more than it holds)
    jb_get(&j, x, 80);
    CHECK(x[40] == 1000, "%d", x[40]);
    for (int k = 0; k < 5; k++) jb_get(&j, x, 80);
    CHECK(x[40] == 0, "%d after it ran dry", x[40]);
}
