#!/usr/bin/env python3
"""GRIDLINE's host tests: builds the line core (components/linecore: tones, DTMF, hook, ring, the call state
machine) with the host's C compiler, with the sanitizers, and runs test/host against it.

usage: run_host_tests.py [suite]      (tones, dtmf, hook, ring, line, modem, v22, voice, hayes or cell; all by default)
"""
import os
import shutil
import subprocess
import sys
import tempfile

HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.normpath(os.path.join(HERE, '..'))
CORE = os.path.join(ROOT, 'components', 'linecore')


def main():
    cc = os.environ.get('CC') or shutil.which('cc') or shutil.which('gcc') or shutil.which('clang')
    if not cc:
        sys.exit('no C compiler')
    srcs = [os.path.join(CORE, f) for f in sorted(os.listdir(CORE)) if f.endswith('.c')]
    srcs += [os.path.join(HERE, 'host', f) for f in sorted(os.listdir(os.path.join(HERE, 'host'))) if f.endswith('.c')]
    work = tempfile.mkdtemp(prefix='gridline_host_')
    exe = os.path.join(work, 'host_tests')
    flags = ['-std=c11', '-D_DEFAULT_SOURCE', '-O1', '-g', '-Wall', '-Wextra', '-Werror', '-Wno-unused-parameter',
             '-fsanitize=address,undefined', '-fno-sanitize-recover=undefined',
             '-I', os.path.join(CORE, 'include'), '-I', os.path.join(HERE, 'host')]
    r = subprocess.run([cc] + flags + srcs + ['-o', exe, '-lm'])
    if r.returncode:
        sys.exit('build failed')
    r = subprocess.run([exe] + sys.argv[1:2])
    shutil.rmtree(work, ignore_errors=True)
    sys.exit(r.returncode)


if __name__ == '__main__':
    main()
