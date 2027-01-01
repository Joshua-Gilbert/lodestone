"""GRIDLINE's voice link: its USB port while this program runs the voice calls (gridline's vlink.h has the frames)."""
import struct, threading, time
import numpy as np
from gridlink.wireless import is_wireless, open_wireless, paired

SYNC = 0xA6
MOST = 200


def frame(kind, data=b''):
    b = bytes([ord(kind), len(data)]) + data
    return bytes([SYNC]) + b + bytes([sum(b) & 255])


class Parser:
    def __init__(s): s.buf = bytearray(); s.bad = 0

    def feed(s, data):
        s.buf += data
        out = []
        while True:
            i = s.buf.find(SYNC)
            if i < 0: s.buf.clear(); return out
            del s.buf[:i]
            if len(s.buf) < 4: return out
            n = s.buf[2]
            if n > MOST: del s.buf[:1]; s.bad += 1; continue
            if len(s.buf) < n + 4: return out
            if sum(s.buf[1:n + 3]) & 255 != s.buf[n + 3]: del s.buf[:1]; s.bad += 1; continue
            out.append((chr(s.buf[1]), bytes(s.buf[3:n + 3])))
            del s.buf[:n + 4]


def _tables():
    u = ~np.arange(256, dtype=np.uint8)
    m = (((u & 15).astype(int) << 3) + 132) << ((u >> 4) & 7)
    dec = np.where(u & 0x80, 132 - m, m - 132).astype(np.float32) / 32768
    return dec


DEC = _tables()


def from_ulaw(b): return DEC[np.frombuffer(b, np.uint8)]


def to_ulaw(x):
    v = np.clip(np.asarray(x) * 32768, -32635, 32635).astype(int)
    m = np.abs(v) + 132
    e = np.floor(np.log2(m)).astype(int) - 7
    return (~((v < 0) * 0x80 | e << 4 | (m >> (e + 3)) & 15) & 255).astype(np.uint8).tobytes()


CP210X = 0x10C4                 # Silicon Labs: the Audio Kit's USB serial chip


def find(ports=None, wireless=paired):
    """GRIDLINE's port, by its USB chip; or over Bluetooth, if it's paired and there is no cable.  Other adapters are never opened: what we'd say isn't meant for them."""
    if ports is None:
        from serial.tools import list_ports
        ports = list(list_ports.comports())
    mine = sorted(p.device for p in ports if p.vid == CP210X)
    if len(mine) == 1: return mine[0]
    if not mine and wireless(): return 'bluetooth'
    others = ', '.join('%s (%s)' % (p.device, p.description) for p in ports if p.vid and p.vid != CP210X) or 'none'
    if mine: raise OSError('more than one CP210x serial port: %s. Say which with --port or [voice] port' % ', '.join(mine))
    raise OSError('not on USB (no CP210x serial port). Is the cable in the kit\'s UART socket, not POWER, and is it a data '
                  'cable? (It can do without one: README, "Without the cable".) Other serial ports: %s' % others)


class Port:
    """on_audio(samples, waiting) every 20 ms of a call and on_event(text), both on the reader's thread."""
    def __init__(s, path, on_audio, on_event, log=print, ser=None):
        s.path, s.on_audio, s.on_event, s.log = path, on_audio, on_event, log
        s.where = path; s.said = None; s.ser = ser; s.up = False; s.lock = threading.Lock(); s.stop = threading.Event()
        s.modem = None; s.has_modem = False     # (modem.py's; whether this box's firmware can share it)

    def _open(s):
        import serial
        path = find() if s.path == 'auto' else s.path
        if is_wireless(path):
            p = open_wireless(path); s.where = path; s.said = None
            return p
        p = serial.Serial()
        p.port, p.baudrate, p.timeout, p.write_timeout = path, 115200, 0.02, 5
        p.dtr = False; p.rts = False            # (they drive the ESP32's reset)
        p.open()
        s.where = path; s.said = None
        return p

    def write(s, b):
        with s.lock:
            if s.ser is not None: s.ser.write(b)

    def send(s, kind, data=b''): s.write(frame(kind, data))
    def command(s, text): s.send('C', text.encode())
    def play(s, ulaw):
        for i in range(0, len(ulaw), MOST): s.send('A', ulaw[i:i + MOST])

    def run(s):
        own = s.ser is None
        while not s.stop.is_set():
            try:
                if s.ser is None: s.ser = s._open()
                s._serve()
            except OSError as e:                # (serial's own errors are OSErrors)
                if str(e) != s.said: s.said = str(e); s.log('GRIDLINE: %s' % e)     # (once, not every 3 s)
            if s.up: s._gone()
            if not own: return
            try: s.ser and s.ser.close()
            except OSError: pass
            s.ser = None
            s.stop.wait(3)

    def _gone(s):
        s.up = False; s.on_event('state gone')
        if s.modem: s.modem.reset()

    def _serve(s):
        P = Parser(); asked = pinged = heard = 0.0; told = False
        while not s.stop.is_set():
            d = s.ser.read(max(1, min(4096, s.ser.in_waiting)))
            now = time.monotonic()
            for kind, data in P.feed(d):
                heard = now
                if kind == 'H':
                    if s.modem: s.modem.reset()
                    hello = data.decode('latin1'); s.has_modem = hello.split()[-1:] not in ([], ['1'])
                    s.up = True; told = False; s.log('GRIDLINE: %s' % hello); s.on_event('hello')
                elif not s.up: continue
                elif kind == 'A' and len(data) > 2:
                    s.on_audio(from_ulaw(data[2:]), struct.unpack('>H', data[:2])[0])
                elif kind == 'E': s.on_event(data.decode('latin1'))
                elif kind == 'M' and s.modem: s.modem.heard(data)
            if s.up and now - heard > 5:
                s.log('GRIDLINE stopped answering'); s._gone()
            if s.up:
                if now - pinged > 1: pinged = now; s.send('P'); s.command('status')
            elif now - asked > 2:
                if asked and not told: told = True; s.log('waiting for GRIDLINE on %s' % s.where)
                asked = now; s.write(b'\rconsole\r\rvoice\r')     # (out of the modem's port, if gridlink had it)
