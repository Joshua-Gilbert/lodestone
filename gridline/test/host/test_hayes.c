// test_hayes.c -- the modem port's commands, as gridlink's ModemLink sends them.
#include "check.h"
#include "hayes.h"

typedef struct { char out[512]; int n; char line[512]; int nl; int answers, hangs, s0, consoles; } port_t;

static void on_act(void *p, const hayes_act_t *a)
{
    port_t *o = p;
    switch (a->type) {
    case HA_OUT: memcpy(o->out + o->n, a->data, (size_t)a->n); o->n += a->n; o->out[o->n] = 0; break;
    case HA_LINE: memcpy(o->line + o->nl, a->data, (size_t)a->n); o->nl += a->n; o->line[o->nl] = 0; break;
    case HA_ANSWER: o->answers++; break;
    case HA_HANGUP: o->hangs++; break;
    case HA_S0: o->s0 = a->n; break;
    case HA_CONSOLE: o->consoles++; break;
    }
}

static void type(hayes_t *h, port_t *p, uint32_t t, const char *s)
{
    p->n = p->nl = 0;
    p->out[0] = p->line[0] = 0;
    hayes_input(h, t, (const uint8_t *)s, (int)strlen(s));
}

#define OUT_IS(want) CHECK(!strcmp(p.out, want), "said \"%s\"", p.out)

void test_hayes(void)
{
    hayes_t h;
    port_t p;
    memset(&p, 0, sizeof p);
    hayes_init(&h, on_act, &p);

    g_test = "hayes gridlink's setup";
    type(&h, &p, 0, "ATZ\r");
    OUT_IS("ATZ\r\r\nOK\r\n");
    type(&h, &p, 10, "ATE0V1Q0\r");
    OUT_IS("ATE0V1Q0\r\r\nOK\r\n");
    type(&h, &p, 20, "AT&C1&D2\r");
    OUT_IS("\r\nOK\r\n");
    type(&h, &p, 30, "ATS0=1\r");
    OUT_IS("\r\nOK\r\n");
    CHECK(p.s0 == 1, "S0 = %d", p.s0);

    g_test = "hayes a call";
    p.n = 0; p.out[0] = 0;
    hayes_ring(&h);
    hayes_connect(&h, 100, 300);
    OUT_IS("\r\nRING\r\n\r\nCONNECT 300\r\n");
    type(&h, &p, 200, "ATH\r");                             // online, that is data
    CHECK(p.n == 0 && !strcmp(p.line, "ATH\r") && p.hangs == 1, "line \"%s\", said \"%s\"", p.line, p.out);
    type(&h, &p, 5000, "a+++");                             // not alone
    hayes_tick(&h, 9000);
    CHECK(h.online, "a+++ escaped");
    type(&h, &p, 10000, "+++");
    type(&h, &p, 10300, "x");                               // not followed by silence
    hayes_tick(&h, 14000);
    CHECK(h.online, "+++x escaped");
    type(&h, &p, 15000, "++++");
    hayes_tick(&h, 19000);
    CHECK(h.online, "++++ escaped");
    type(&h, &p, 20000, "+"); type(&h, &p, 20050, "+"); type(&h, &p, 20100, "+");
    hayes_tick(&h, 20500);
    CHECK(h.online, "escaped before the guard");
    hayes_tick(&h, 21100);
    CHECK(!h.online && h.call, "+++ didn't escape");
    OUT_IS("\r\nOK\r\n");
    type(&h, &p, 21200, "ATO\r");
    OUT_IS("\r\nCONNECT 300\r\n");
    CHECK(h.online, "ATO didn't go back");
    type(&h, &p, 25000, "+++");
    hayes_tick(&h, 26000);
    type(&h, &p, 26100, "ATH0\r");
    OUT_IS("\r\nOK\r\n");
    CHECK(p.hangs == 2 && !h.call, "%d hang-ups", p.hangs);

    g_test = "hayes the caller goes";
    hayes_connect(&h, 30000, 300);
    p.n = 0;
    hayes_no_carrier(&h);
    OUT_IS("\r\nNO CARRIER\r\n");
    type(&h, &p, 30100, "\x47\x01\x10junk\rmore\n\r\r");       // the rest of a frame: no answer, no ERROR
    OUT_IS("");
    type(&h, &p, 30200, "ATS0?\r");
    OUT_IS("\r\n001\r\n\r\nOK\r\n");

    g_test = "hayes the rest";
    type(&h, &p, 31000, "at\r"); OUT_IS("\r\nOK\r\n");
    type(&h, &p, 31000, "ATX4M0L1\r"); OUT_IS("\r\nOK\r\n");
    type(&h, &p, 31000, "ATK\r"); OUT_IS("\r\nERROR\r\n");
    type(&h, &p, 31000, "ATDT5551212\r"); OUT_IS("\r\nNO CARRIER\r\n");
    type(&h, &p, 31000, "ATO\r"); OUT_IS("\r\nNO CARRIER\r\n");
    type(&h, &p, 31000, "ATV0\r"); OUT_IS("0\r");
    type(&h, &p, 31000, "ATV1S0=0\r"); OUT_IS("\r\nOK\r\n");
    CHECK(p.s0 == 0, "S0 = %d", p.s0);
    type(&h, &p, 31000, "ATA\r"); OUT_IS("");
    CHECK(p.answers == 1, "%d answers", p.answers);
    type(&h, &p, 31000, "ATQ1\r"); OUT_IS("");
    type(&h, &p, 31000, "ATQ0\r"); OUT_IS("\r\nOK\r\n");
    char big[200];
    memset(big, 'A', sizeof big); big[198] = '\r'; big[199] = 0;
    type(&h, &p, 31000, big); OUT_IS("");
    type(&h, &p, 31000, "AT\r"); OUT_IS("\r\nOK\r\n");
    type(&h, &p, 31000, "console\r");
    CHECK(p.consoles == 1, "%d", p.consoles);
}
