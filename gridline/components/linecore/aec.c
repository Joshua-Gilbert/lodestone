// aec.c -- see aec.h.
#include "aec.h"
#include <math.h>
#include <string.h>

#define NX (AEC_TAPS + AEC_SKIP)
#define SLOW (1.0f / 640)
#define TRAINED 0.03f                    // 15 dB taken out: good enough to hear somebody over us
#define FAR_ON 1e-5f                    // our signal's power (full-scale square = 1) worth learning from: -50 dB
#define LOUD 0.6f                       // more than this of it coming back is somebody talking, not the hybrid

void aec_init(aec_t *a) { memset(a, 0, sizeof *a); a->gain = 1; }

void aec_call(aec_t *a)
{
    memset(a->x, 0, sizeof a->x);
    a->px = a->e_mic = a->e_w = a->e_l = a->e_far = a->y_hold = a->s_hold = a->fast = 0;
    a->gain = 1;
}

double aec_erle(const aec_t *a) { return 10 * log10((a->e_mic + 1e-12) / (a->e_w + 1e-12)); }

void aec_run(aec_t *a, const int16_t *sent, const int16_t *line, int16_t *out, int n)
{
    float sum = 0;                                              // (afresh, against rounding)
    for (int j = 0; j < AEC_TAPS; j++) { float v = a->x[a->pos + AEC_SKIP + j]; sum += v * v; }
    a->px = sum;
    for (int k = 0; k < n; k++) {
        float s = sent[k] * (1.0f / 32768), d = line[k] * (1.0f / 32768);
        a->pos = a->pos ? a->pos - 1 : NX - 1;                  // newest first
        float gone = a->x[a->pos], came = a->x[a->pos + AEC_SKIP];
        a->x[a->pos] = a->x[a->pos + NX] = s;
        a->px += came * came - gone * gone;
        const float *x = a->x + a->pos + AEC_SKIP;
        float yw = 0, yl = 0;
        for (int j = 0; j < AEC_TAPS; j += 4) {
            yw += a->w[j] * x[j] + a->w[j + 1] * x[j + 1] + a->w[j + 2] * x[j + 2] + a->w[j + 3] * x[j + 3];
            yl += a->l[j] * x[j] + a->l[j + 1] * x[j + 1] + a->l[j + 2] * x[j + 2] + a->l[j + 3] * x[j + 3];
        }
        float ew = d - yw, el = d - yl;
        a->e_mic += (d * d - a->e_mic) * SLOW;
        a->e_w += (ew * ew - a->e_w) * SLOW;
        a->e_l += (el * el - a->e_l) * SLOW;
        a->e_far += (s * s - a->e_far) * SLOW;

        a->learn ^= 1;                                          // every other sample is enough
        if (a->learn && a->e_far > FAR_ON && a->e_mic < LOUD * a->e_far) {
            float mu = 0.7f * el / (a->px + 0.02f);
            for (int j = 0; j < AEC_TAPS; j += 4) {
                a->l[j] += mu * x[j];
                a->l[j + 1] += mu * x[j + 1];
                a->l[j + 2] += mu * x[j + 2];
                a->l[j + 3] += mu * x[j + 3];
            }
        }
        if (++a->run >= 160) {                                  // every 20 ms: whose filter is better?
            a->run = 0;
            if (a->e_far > FAR_ON) {
                a->better = a->e_l < 0.7f * a->e_w && a->e_l < (a->trained ? 0.15f : 0.4f) * a->e_mic ? a->better + 1 : 0;
                if (a->better >= 5) {                           // (for 100 ms: chance fits don't last)
                    a->better = 0;
                    memcpy(a->w, a->l, sizeof a->w);
                    a->e_w = a->e_l;
                    if (a->e_l < TRAINED * a->e_mic && !a->open) a->trained = 1;    // (a person's side sends tones, too)
                } else if (a->e_l > 2 * a->e_w) {
                    memcpy(a->l, a->w, sizeof a->l);
                    a->e_l = a->e_w;
                }
            }
        }

        // What's left: well under the echo itself, and no louder than that, is ours.
        float py = yw * yw;
        a->y_hold = py > a->y_hold ? a->y_hold + (py - a->y_hold) * 0.05f : a->y_hold * (1 - 1.0f / 1200);
        a->fast += (ew * ew - a->fast) * (1.0f / 60);
        a->s_hold = s * s > a->s_hold ? s * s : a->s_hold * (1 - 1.0f / 300);
        float want = a->fast > 0.1f * a->y_hold + 1e-9f || a->y_hold < 1e-8f ? 1 : 0.03f;
        if (!a->trained && !a->open && a->s_hold > 1e-5f) want = 0.01f;     // till then, one at a time
        a->gain += (want - a->gain) * (want > a->gain ? 0.03f : 0.004f);
        float o = ew * a->gain * 32768;
        out[k] = (int16_t)(o > 32767 ? 32767 : o < -32768 ? -32768 : lrintf(o));
    }
}
