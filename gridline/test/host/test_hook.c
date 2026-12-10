// test_hook.c -- the switch hook: debounce, hang-up, pulse digits at 10 and 20 pps with contact bounce, flash.
#include "check.h"
#include "hook.h"

typedef struct {
    hook_t h;
    uint32_t t;
    char digits[32];
    int nd, offs, ons, flashes, bad;
    uint32_t t_off, t_on;
} hk_t;

static void hk_init(hk_t *s)
{
    memset(s, 0, sizeof *s);
    hook_init(&s->h, NULL, 0, 0);
}

// Hold the hook at `level` for ms milliseconds; bounce: chatter for the first `bounce` ms.
static void hold(hk_t *s, int level, int ms, int bounce)
{
    for (int i = 0; i < ms; i++, s->t++) {
        int raw = level;
        if (i < bounce && (i & 1)) raw = !level;
        switch (hook_feed(&s->h, s->t, raw)) {
        case HOOK_OFF: s->offs++; s->t_off = s->t; break;
        case HOOK_ON: s->ons++; s->t_on = s->t; break;
        case HOOK_DIGIT: s->digits[s->nd++] = (char)('0' + s->h.digit); break;
        case HOOK_FLASH: s->flashes++; break;
        case HOOK_BADPULSE: s->bad++; break;
        case HOOK_NONE: break;
        }
    }
}

static void pulse_digit(hk_t *s, int d, int brk, int mk, int bounce)
{
    int n = d ? d : 10;
    for (int i = 0; i < n; i++) {
        hold(s, 0, brk, bounce);
        hold(s, 1, mk, bounce);
    }
}

static void dial_pulses(const char *num, int brk, int mk, int interdigit, int bounce, const char *what)
{
    hk_t s;
    hk_init(&s);
    hold(&s, 0, 100, 0);
    hold(&s, 1, 500, bounce);
    for (const char *p = num; *p; p++) {
        pulse_digit(&s, *p - '0', brk, mk, bounce);
        hold(&s, 1, interdigit, 0);
    }
    hold(&s, 0, 800, bounce);
    s.digits[s.nd] = 0;
    CHECK(s.offs == 1 && s.ons == 1, "%s: %d off, %d on", what, s.offs, s.ons);
    CHECK(!strcmp(s.digits, num), "%s: dialed %s, got \"%s\"", what, num, s.digits);
    CHECK(s.flashes == 0, "%s: %d flashes", what, s.flashes);
}

void test_hook(void)
{
    g_test = "hook off/on";
    {
        hk_t s;
        hk_init(&s);
        hold(&s, 0, 50, 0);
        hold(&s, 1, 2000, 4);                               // off-hook with 4 ms of chatter
        CHECK(s.offs == 1, "%d off-hook events", s.offs);
        CHECK(s.t_off >= 50 + 10 && s.t_off <= 50 + 15, "off-hook reported at %u ms", (unsigned)s.t_off);
        hold(&s, 0, 599, 4);
        CHECK(s.ons == 0, "hung up before 600 ms");
        hold(&s, 0, 100, 0);
        CHECK(s.ons == 1, "%d on-hook events", s.ons);
        CHECK(s.t_on >= 2050 + 600 && s.t_on <= 2050 + 605, "hang-up reported at %u", (unsigned)s.t_on);
    }

    g_test = "hook glitch";
    {
        hk_t s;
        hk_init(&s);
        hold(&s, 1, 1000, 0);
        hold(&s, 0, 8, 0);                                  // shorter than the debounce
        hold(&s, 1, 1000, 0);
        hold(&s, 0, 12, 0);                                 // debounced, but shorter than a pulse
        hold(&s, 1, 1000, 0);
        CHECK(s.nd == 0 && s.flashes == 0 && s.ons == 0, "glitches made %d digits, %d flashes, %d on", s.nd,
              s.flashes, s.ons);
    }

    g_test = "hook seize bounce";                          // a lead chattering in as the call starts
    {
        hk_t s;
        hk_init(&s);
        hold(&s, 0, 100, 0);
        hold(&s, 1, 40, 0);
        hold(&s, 0, 30, 0);                                 // breaks 40 and 100 ms after going off-hook
        hold(&s, 1, 30, 0);
        hold(&s, 0, 40, 0);
        hold(&s, 1, 1000, 0);
        s.digits[s.nd] = 0;
        CHECK(s.offs == 1 && s.nd == 0 && s.flashes == 0, "seize bounce: %d off, digits \"%s\", %d flashes", s.offs,
              s.digits, s.flashes);
        pulse_digit(&s, 3, 60, 40, 0);                      // real dialing after the guard still counts
        hold(&s, 1, 700, 0);
        s.digits[s.nd] = 0;
        CHECK(!strcmp(s.digits, "3"), "after the guard: \"%s\"", s.digits);
    }

    g_test = "hook pulse";
    dial_pulses("300", 60, 40, 700, 0, "10 pps 60/40");
    dial_pulses("201", 60, 40, 700, 3, "10 pps with 3 ms bounce");
    dial_pulses("9081726354", 66, 34, 500, 2, "10 pps 66/34, all digits");
    dial_pulses("252", 33, 17, 500, 0, "20 pps");

    g_test = "hook flash";
    {
        hk_t s;
        hk_init(&s);
        hold(&s, 1, 1000, 0);
        hold(&s, 0, 400, 3);
        hold(&s, 1, 1000, 3);
        CHECK(s.flashes == 1 && s.ons == 0 && s.nd == 0, "flash: %d flashes, %d on, %d digits", s.flashes, s.ons,
              s.nd);
        CHECK(s.h.break_ms >= 398 && s.h.break_ms <= 402, "flash measured %u ms", (unsigned)s.h.break_ms);
    }

    g_test = "hook too many pulses";
    {
        hk_t s;
        hk_init(&s);
        hold(&s, 1, 500, 0);
        for (int i = 0; i < 12; i++) { hold(&s, 0, 60, 0); hold(&s, 1, 40, 0); }
        hold(&s, 1, 500, 0);
        CHECK(s.bad == 1 && s.nd == 0, "12 pulses: %d bad, %d digits", s.bad, s.nd);
    }
}
