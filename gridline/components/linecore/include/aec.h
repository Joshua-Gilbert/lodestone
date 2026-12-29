// aec.h -- takes our own voice out of what the line sends back, so the far end's speech recognition hears the person
// on the phone and not itself.  The SLIC's hybrid returns our signal some 15-20 dB down, after the codec's and the
// DMA queue's delay (about 10-60 ms).
//
// Two filters: one always learns; the other, which does the work, takes the learner's coefficients only while they
// do better, so somebody talking over us doesn't spoil it.  What is still left of our voice is then turned down
// unless the person is speaking.  Before the filter has learned the line (the first second or two of the first call),
// nothing gets through while we speak.  A person at the far end (a cell call) has open set: they'd sooner hear a second
// of faint echo than lose words, and their side is never quite silent.
#pragma once
#include <stdint.h>

#define AEC_TAPS 512                    // 64 ms
#define AEC_SKIP 64                     // samples of delay nothing can undercut

typedef struct {
    float w[AEC_TAPS], l[AEC_TAPS];     // the working filter, the learner
    float x[2 * (AEC_TAPS + AEC_SKIP)]; // what we sent, twice over
    int pos;
    float px;                           // its energy across the taps
    float e_mic, e_w, e_l, e_far;       // powers over about 80 ms: the line, each filter's output, our signal
    float y_hold;                       // the echo's estimated power, held a while
    float s_hold;                       // our signal's peak, held till its echo has died away
    float fast, gain;
    int trained;                        // the filter has once taken out most of the echo
    int run, learn, better;
    int open;                           // the far end is a person: never held shut
} aec_t;

void aec_init(aec_t *a);
void aec_call(aec_t *a);                // a new call: forget the past signal, keep what was learned about the line
void aec_run(aec_t *a, const int16_t *sent, const int16_t *line, int16_t *out, int n);
double aec_erle(const aec_t *a);        // dB of echo the filter takes out just now
