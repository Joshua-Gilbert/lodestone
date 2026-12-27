#!/usr/bin/env python3
"""The 1200 and 2400 baud modem against somebody else's: spandsp's V.22bis as the caller, 3,000 random bytes each way at
once, over lines with echo, noise, frequency shift and clock differences.  Wants libspandsp-dev and libtiff-dev.

spandsp 0.0.6 can't finish a retrain it asks for, even with itself, so that is tested in test/host/test_v22.c only.
"""
import os
import subprocess
import sys
import tempfile

HERE = os.path.dirname(os.path.abspath(__file__))
CORE = os.path.normpath(os.path.join(HERE, '..', 'components', 'linecore'))
#        rate  caller echo noise shift ppm seconds
CALLS = [(2400, -20, -10, -60, 0, 0, 30), (2400, -20, 0, -60, 0, 0, 30), (2400, -40, 0, -80, 0, 0, 30),
         (2400, -9, -6, -60, 0, 0, 30), (2400, -20, -10, -60, 7, 150, 30), (2400, -20, -10, -60, -7, -150, 30),
         (2400, -20, -6, -40, 1, 50, 30), (1200, -20, -10, -60, 0, 0, 45), (1200, -20, 0, -34, 7, 150, 45),
         (1200, -20, 0, -60, -7, -150, 45)]


def main():
    with tempfile.TemporaryDirectory(prefix='gridline_cross_') as work:
        exe = os.path.join(work, 'spandsp_call')
        srcs = [os.path.join(HERE, 'cross', 'spandsp_call.c')] + [os.path.join(CORE, f) for f in ('v22.c', 'fsk.c', 'modem.c')]
        r = subprocess.run(['cc', '-O2', '-Wall', '-Dfsk_tx_init=gl_fsk_tx_init', '-Dfsk_rx_init=gl_fsk_rx_init',
                            '-I', os.path.join(CORE, 'include')] + srcs +
                           ['-o', exe, '-lspandsp', '-ltiff', '-lm'])
        if r.returncode:
            sys.exit('build failed (libspandsp-dev and libtiff-dev?)')
        bad = sum(subprocess.run([exe] + [str(v) for v in c]).returncode != 0 for c in CALLS)
    print('%d of %d calls good' % (len(CALLS) - bad, len(CALLS)))
    sys.exit(bad != 0)


if __name__ == '__main__':
    main()
