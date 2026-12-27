"""gridlink's GridlineLink against GRIDLINE's own command code: gridline/components/linecore/hayes.c, built for the
host and driven through ctypes behind a pyserial-like port, as the firmware's console.c drives it.

    python3 tests/test_gridline.py        (needs a C compiler)
"""
import ctypes, os, shutil, subprocess, sys, tempfile, time
HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, os.path.join(HERE, '..'))
from gridlink.serline import GridlineLink, frame_limit_for

CORE = os.path.join(HERE, '..', '..', 'gridline', 'components', 'linecore')
SHIM = r'''
#include "hayes.h"
static hayes_t h;
typedef void (*cb_t)(int type, const uint8_t *d, int n);
static cb_t cb;
static void on_act(void *c, const hayes_act_t *a) { cb(a->type, a->data, a->n); }
void sh_init(cb_t f) { cb = f; hayes_init(&h, on_act, 0); }
void sh_input(uint32_t now, const uint8_t *d, int n) { hayes_input(&h, now, d, n); }
void sh_tick(uint32_t now) { hayes_tick(&h, now); }
void sh_ring(void) { hayes_ring(&h); }
void sh_connect(uint32_t now, int baud) { hayes_connect(&h, now, baud); }
void sh_no_carrier(void) { hayes_no_carrier(&h); }
'''
OUT, LINE, ANSWER, HANGUP, S0, CONSOLE = range(6)
CB = ctypes.CFUNCTYPE(None, ctypes.c_int, ctypes.POINTER(ctypes.c_uint8), ctypes.c_int)
_lib = None


def lib():
    global _lib
    if _lib is None:
        cc = shutil.which('cc') or shutil.which('gcc') or shutil.which('clang')
        if not cc: sys.exit('no C compiler')
        d = tempfile.mkdtemp(prefix='gridline_')
        src, so = os.path.join(d, 'shim.c'), os.path.join(d, 'hayes.so')
        open(src, 'w').write(SHIM)
        subprocess.run([cc, '-shared', '-fPIC', '-O1', '-I', os.path.join(CORE, 'include'), src,
                        os.path.join(CORE, 'hayes.c'), '-o', so], check=True)
        _lib = ctypes.CDLL(so)
    return _lib


class Box:
    """GRIDLINE's end of the USB port.  It starts, and after reset() is again, a bench console: silent here till an
    AT command."""
    def __init__(s, boots=0.0):
        s.l = lib(); s.cb = CB(s._act)
        s.out = bytearray(); s.line = bytearray(); s.acts = []
        s.dtr = s.rts = False; s.timeout = 0.01
        s.up_at = 0.0; s.reset(boots)

    def reset(s, boots=0.0):
        s.l.sh_init(s.cb); s.console = True; s.typed = b''
        s.up_at = time.monotonic() + boots
        if boots: s.banner = b'rst:0x1 (POWERON_RESET)\r\n\r\nGRIDLINE stage 2 on the A1S\r\n> '
        else: s.banner = b''

    def now(s): return ctypes.c_uint32(int(time.monotonic() * 1000))

    def _act(s, t, d, n):
        if t == OUT: s.out += bytes(d[:n])
        elif t == LINE: s.line += bytes(d[:n])
        else: s.acts.append((t, n))

    def _up(s):
        if time.monotonic() < s.up_at: return False
        if s.banner: s.out += s.banner; s.banner = b''
        s.l.sh_tick(s.now())
        return True

    # pyserial's
    def write(s, data):
        if not s._up(): return len(data)            # (booting: lost)
        if s.console:                               # console.c: echoed; a line that starts with AT hands over
            s.out += data.replace(b'\r', b'\r\n'); s.typed += data
            if b'\r' not in s.typed: return len(data)
            line, s.typed = s.typed, b''
            if not line.upper().startswith(b'AT'): return len(data)
            s.console = False; n = len(s.out)
            s.l.sh_input(s.now(), line, len(line))
            i = s.out.find(b'\r\n', n); del s.out[n:max(i, n)]     # (its echo: the console did that)
            return len(data)
        s.l.sh_input(s.now(), bytes(data), len(data))
        return len(data)

    def read(s, n=1):
        s._up()
        if not s.out: time.sleep(s.timeout); s._up()
        d = bytes(s.out[:n]); del s.out[:n]
        return d

    @property
    def in_waiting(s): return len(s.out)
    def reset_input_buffer(s): s._up(); s.out.clear()
    def close(s): pass


def link(box, log):
    t = GridlineLink('/dev/gl', log=log.append, opener=lambda p: box)
    t.open(); t.configure()
    return t


def pump(t, secs, want=None):
    got = b''; end = time.monotonic() + secs
    while time.monotonic() < end:
        got += t.read()
        if want and want(): break
    return got


def test_a_call():
    b, log = Box(), []
    t = link(b, log)
    assert not b.console and not t.online and (S0, 1) in b.acts, (b.acts, log)
    assert not b.dtr and not b.rts                              # (they reset the ESP32)
    b.l.sh_ring(); b.l.sh_connect(b.now(), 300)
    pump(t, 1, lambda: t.online)
    assert t.online and t.line_baud == 300 and t.frame_limit == frame_limit_for(300), log
    frame = bytes(range(256))                                   # every byte value, both ways, untouched
    b.out += frame
    assert pump(t, 0.3) == frame
    t.answer(frame)
    assert bytes(b.line) == frame
    b.l.sh_no_carrier()
    pump(t, 2, lambda: not t.online)
    assert not t.online and any('call ended' in l for l in log), log
    b.l.sh_ring(); b.l.sh_connect(b.now(), 300)                 # the next call needs no setting up
    pump(t, 1, lambda: t.online)
    assert t.online and t.calls == 2, log


def test_the_words_inside_a_frame():
    b, log = Box(), []
    t = link(b, log)
    b.l.sh_connect(b.now(), 300)
    pump(t, 1, lambda: t.online)
    b.out += b'G..\r\nNO CARRIER\r\n'
    pump(t, 0.1)
    b.out += b'\x12\x34'                                        # the frame's check follows
    pump(t, 0.6)
    assert t.online, log


def test_hanging_up():
    b, log = Box(), []
    t = link(b, log)
    b.l.sh_connect(b.now(), 300)
    pump(t, 1, lambda: t.online)
    n = b.acts.count((HANGUP, 0))
    t.hangup()
    assert not t.online and b.acts.count((HANGUP, 0)) == n + 1, b.acts
    b.l.sh_ring(); b.l.sh_connect(b.now(), 300)
    pump(t, 1, lambda: t.online)
    assert t.online, log


def test_reset_by_opening_the_port():
    b, log = Box(boots=2.5), []                                 # its first commands fall into the boot
    t = link(b, log)
    assert not b.console and (S0, 1) in b.acts, (b.acts, log)


def test_reset_while_waiting_and_in_a_call():
    b, log = Box(), []
    t = link(b, log)
    b.acts.clear(); b.reset(0.2)
    pump(t, 5, lambda: (S0, 1) in b.acts)
    assert (S0, 1) in b.acts and not b.console, log
    b.l.sh_connect(b.now(), 300)
    pump(t, 1, lambda: t.online)
    b.acts.clear(); b.reset(0.2)
    pump(t, 5, lambda: (S0, 1) in b.acts)
    assert (S0, 1) in b.acts and not t.online, log


if __name__ == '__main__':
    names = [n for n in sorted(globals()) if n.startswith('test_')]
    if len(sys.argv) > 1: names = [n for n in names if any(a in n for a in sys.argv[1:])]
    ok = 0
    for n in names:
        try:
            globals()[n](); ok += 1; print('ok  ', n)
        except Exception:
            import traceback; print('FAIL', n); traceback.print_exc()
    print('%d of %d passed' % (ok, len(names)))
    sys.exit(0 if ok == len(names) else 1)
