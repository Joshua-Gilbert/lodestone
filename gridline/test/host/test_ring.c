// test_ring.c -- the ringing cadence on RM and F/R.
#include "check.h"
#include "ring.h"

void test_ring(void)
{
    for (int rest = 0; rest < 2; rest++) {
        g_test = rest ? "ring cadence (F/R rest high)" : "ring cadence (F/R rest low)";
        ring_t r;
        ring_init(&r, rest);
        CHECK(r.rm == 0 && r.fr == rest, "idle outputs rm %d fr %d", r.rm, r.fr);
        ring_start(&r, 1000, 3);
        int bursts = 0, ended = 0, rm_ms = 0, fr_edges_in = 0, fr_edges_out = 0, prev_fr = r.fr, bad_rest = 0;
        uint32_t t_end = 0;
        for (uint32_t t = 1000; t < 1000 + 20000; t++) {
            ring_ev_t e = ring_tick(&r, t);
            if (e == RING_BURST) bursts++;
            if (e == RING_END) { ended++; t_end = t; }
            if (r.rm) rm_ms++;
            if (r.fr != prev_fr) { if (r.rm) fr_edges_in++; else fr_edges_out++; }
            if (!r.rm && r.fr != rest) bad_rest++;
            prev_fr = r.fr;
        }
        CHECK(bursts == 3 && ended == 1, "%d bursts, %d ends", bursts, ended);
        CHECK(t_end == 1000 + 18000, "ended at %u", (unsigned)t_end);
        CHECK(rm_ms == 3 * 2000, "RM high %d ms over 3 bursts", rm_ms);
        // 20 Hz for 2 s: 80 half-cycles per burst; each burst's first edge comes as RM rises, the last as it falls
        CHECK(fr_edges_in == 3 * 79 + 3, "%d F/R edges while RM high", fr_edges_in);
        CHECK(fr_edges_out == 0, "%d F/R edges with RM low", fr_edges_out);
        CHECK(bad_rest == 0, "F/R away from rest for %d ms with RM low", bad_rest);
        CHECK(r.rm == 0 && r.fr == rest && !r.active, "after the end: rm %d fr %d active %d", r.rm, r.fr, r.active);
    }

    g_test = "ring stop";
    {
        ring_t r;
        ring_init(&r, 0);
        ring_start(&r, 0, 0);
        for (uint32_t t = 0; t < 1037; t++) ring_tick(&r, t);
        CHECK(r.rm == 1, "ringing at 1 s");
        ring_stop(&r);
        CHECK(r.rm == 0 && r.fr == 0, "stop: rm %d fr %d", r.rm, r.fr);
        CHECK(ring_tick(&r, 1040) == RING_NONE && r.rm == 0, "stopped ring rang on");
    }
}
