// cell.c -- see cell.h.
#include "cell.h"
#include <stdio.h>
#include <string.h>

#define DIAL_WAIT 15000                 // a call dialed shows within this
#define ANSWER_WAIT 5000                // one answered or taken over, this
#define GONE_MS 400                     // no call for this long is its end (the indicators change one at a time)
#define AUDIO_WAIT 1500                 // the phone brings its sound by itself within this, usually
#define STRAY_MS 1000

static void act(cell_t *c, cell_act_t a, const char *arg) { c->act(c->ctx, a, arg ? arg : ""); }

void cell_init(cell_t *c, void (*fn)(void *, cell_act_t, const char *), void *ctx)
{
    memset(c, 0, sizeof *c);
    c->act = fn;
    c->ctx = ctx;
    c->ring_on = 1;
    c->line = LS_IDLE;
}

void cell_link(cell_t *c, int up)
{
    c->link = up;
    c->call = c->held = c->audio = 0;
    c->setup = SETUP_NONE;
    c->caller[0] = 0;
}

static void done(cell_t *c, cell_act_t how)
{
    c->ours = 0;
    act(c, how, NULL);
}

void cell_failed(cell_t *c)
{
    if (c->ours && !c->seen) done(c, CA_LINE_REFUSE);
}

static void take(cell_t *c, uint32_t now, uint32_t wait)
{
    c->ours = 1;
    c->seen = c->gone = 0;
    c->wait = wait;
    c->t_ours = c->t_audio = now;
}

void cell_line(cell_t *c, uint32_t now, const line_event_t *e)
{
    if (e->type == LE_ROUTE && e->route == ROUTE_CELL) {
        const char *n = e->number;
        if (strcmp(n, "911")) n++;                      // (the 9)
        take(c, now, *n ? DIAL_WAIT : ANSWER_WAIT);
        if (*n) act(c, CA_DIAL, n);
        else if (!c->call) done(c, CA_LINE_REFUSE);     // 9 alone, and the phone isn't on a call
    } else if (e->type == LE_STATE) {
        line_state_t was = c->line;
        c->line = e->state;
        if (e->state == LS_CELL) {
            if (c->ringing) {                           // picked up
                c->ringing = 0;
                take(c, now, ANSWER_WAIT);
                act(c, CA_ANSWER, NULL);
            }
        } else if (was == LS_CELL && c->ours) {
            c->ours = 0;
            act(c, CA_HANGUP, NULL);
        }
        if (was == LS_RINGING && e->state != LS_RINGING) c->ringing = 0;
    } else if (e->type == LE_DIGIT && c->line == LS_CELL && c->ours) {
        char k[2] = {e->digit, 0};
        act(c, CA_KEY, k);
    } else if (e->type == LE_FLASH && c->line == LS_CELL && c->ours && (c->held || (c->call && c->setup == SETUP_INCOMING))) {
        act(c, CA_SWAP, NULL);
    }
}

void cell_tick(cell_t *c, uint32_t now)
{
    int incoming = c->link && c->setup == SETUP_INCOMING && !c->call;
    if (c->ringing && !incoming) {
        c->ringing = 0;
        act(c, CA_LINE_STOP, NULL);
    } else if (incoming && !c->ringing && !c->ours && c->ring_on && c->line == LS_IDLE && (!c->t_try || now - c->t_try > 1000)) {
        c->t_try = now ? now : 1;                       // (the line may refuse it: again in a second)
        c->ringing = 1;
        act(c, CA_LINE_RING, NULL);
    } else if (c->ringing && c->line == LS_IDLE && now - c->t_try > 1000) {
        c->ringing = 0;                                 // it was refused
    }

    int any = c->link && (c->call || c->held || c->setup != SETUP_NONE);
    if (c->ours) {
        if (!c->link) { done(c, c->seen ? CA_LINE_OVER : CA_LINE_REFUSE); return; }
        if (any) {
            c->seen = 1;
            c->gone = 0;
        } else if (c->seen) {
            if (!c->gone) { c->gone = 1; c->t_gone = now; }
            else if (now - c->t_gone >= GONE_MS) { done(c, CA_LINE_OVER); return; }
        } else if (now - c->t_ours >= c->wait) {
            done(c, CA_LINE_REFUSE);
            return;
        }
        if (c->audio) c->t_audio = now;
        else if ((c->call || c->setup >= SETUP_DIALING) && now - c->t_audio >= AUDIO_WAIT) {
            c->t_audio = now;
            act(c, CA_AUDIO_ON, NULL);
        }
        c->stray = 0;
    } else if (c->audio && any && !incoming) {
        if (!c->stray) { c->stray = 1; c->t_audio = now; }
        else if (now - c->t_audio >= STRAY_MS) { c->stray = 0; act(c, CA_AUDIO_OFF, NULL); }
    } else c->stray = 0;
}
