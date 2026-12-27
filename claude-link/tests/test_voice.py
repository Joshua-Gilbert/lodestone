"""gridvoice without a phone, a model or a network: GRIDLINE is played by Box, which keeps its clock and its buffer as
the ESP32 does; hearing, speaking and Claude are scripted.  python3 tests/test_voice.py [name]"""
import os, sys, tempfile, threading, time
sys.path.insert(0, os.path.join(os.path.dirname(os.path.abspath(__file__)), '..'))
import numpy as np
from gridvoice import brain, call, port
from gridvoice.config import Config
from fake_anthropic import FakeAnthropic, reply


class Box:
    """The box's end of the serial port, as a pyserial port would look."""
    def __init__(s):
        s.P = port.Parser(); s.out = bytearray(); s.wait = bytearray(); s.state = 'idle'; s.voice = False
        s.lock = threading.Lock(); s.commands = []; s.played = bytearray(); s.most = 0; s.gaps = 0; s.mic = None
        s.flushes = 0; s.t = time.monotonic(); s.lifts = False

    in_waiting = property(lambda s: len(s.out))

    def put(s, kind, d): s.out += port.frame(kind, d)
    def event(s, t): s.put('E', t.encode())
    def enter(s, st): s.state = st; s.wait.clear(); s.event('state ' + st)

    def read(s, n):
        time.sleep(0.002)
        with s.lock:
            while s.voice and time.monotonic() - s.t > 0.02:
                s.t += 0.02
                if s.state != 'voice': continue
                got = s.wait[:160]; del s.wait[:160]
                if s.played and 0 < len(got) < 160: s.gaps += 1
                s.played += got
                s.put('A', len(s.wait).to_bytes(2, 'big') + port.to_ulaw(np.full(160, 0.1 if s.mic else 0.0)))
            d = bytes(s.out[:n]); del s.out[:n]
            return d

    def write(s, b):
        with s.lock:
            if not s.voice:
                if b.endswith(b'voice\r'): s.voice = True; s.t = time.monotonic(); s.put('H', b'GRIDLINE voice 1')
                return
            for k, d in s.P.feed(b):
                if k == 'A' and s.state == 'voice': s.wait += d; s.most = max(s.most, len(s.wait))
                elif k == 'F': s.wait.clear(); s.flushes += 1
                elif k == 'C' and d == b'status': s.event('status erle 20')
                elif k == 'C':
                    c = d.decode(); s.commands.append(c)
                    if c == 'answer' and s.state == 'ringback': s.enter('voice')
                    if c == 'hangup' and s.state == 'voice': s.enter('lockout')
                    if c.startswith('ring'): s.enter('ringing'); threading.Timer(0.2, s.lifted).start()

    def lifted(s):
        with s.lock: s.enter('voice' if s.lifts else 'idle')
    def dial(s):
        with s.lock: s.enter('ringback'); s.event('call 1')
    def hang_up(s):
        with s.lock: s.enter('idle')


class Vad:
    """Speech is a level; what was said comes 0.2 s after it stops."""
    def __init__(s): s.reset()
    def reset(s): s.on = 0; s.off = 0; s.talking = False; s.ready = None
    def feed(s, x):
        if x.max() > 0.05: s.on += 1; s.off = 0; s.talking = True
        elif s.talking:
            s.off += 1
            if s.off > 10: s.talking = False; s.ready = np.ones(s.on * 320, np.float32); s.on = 0
    def take(s): r, s.ready = s.ready, None; return r


class Hear:
    def __init__(s, *lines): s.lines = list(lines)
    def text(s, x): return s.lines.pop(0) if s.lines else ''


class Speak:
    def __init__(s): s.said = []
    def say(s, t): s.said.append(t); return np.full(len(t) * 300, 0.2, np.float32)      # 27 letters a second


class Bench:
    def __init__(s, lines, script, **kw):
        s.dir = tempfile.TemporaryDirectory(); cfg = s.cfg = Config()
        cfg.callbacks_file = s.dir.name + '/cb.json'; cfg.api_key = 'k'; cfg.brain = 'api'; cfg.user = 'Sam'
        cfg.term_socket = s.dir.name + '/none.sock'
        for k, v in kw.items(): setattr(cfg, k, v)
        s.api = FakeAnthropic(script); s.logs = []; s.box = Box(); s.speak = Speak()
        s.port = port.Port('box', None, None, s.log, ser=s.box)
        s.phone = call.Phone(cfg, s.port, Hear(*lines), s.speak, Vad(), s.log, lambda c, l: brain.ApiBrain(c, s.api))
        threading.Thread(target=s.port.run, daemon=True).start(); threading.Thread(target=s.phone.run, daemon=True).start()
        s.until(lambda: s.box.voice)

    def log(s, *a): s.logs.append(' '.join(map(str, a)))
    def until(s, f, t=10):
        end = time.monotonic() + t
        while not f():
            assert time.monotonic() < end, '\n'.join(s.logs + s.box.commands)
            time.sleep(0.01)
    def talk(s, secs=0.4): s.box.mic = True; time.sleep(secs); s.box.mic = False
    def quiet(s): s.until(lambda: not s.phone.play and not s.box.wait and s.phone.thinking is None)
    def start(s):
        n = len(s.speak.said); s.box.dial(); s.until(lambda: len(s.speak.said) > n and s.box.played); s.quiet()
    def close(s): s.port.stop.set(); s.phone.q.put(('quit', None, 0)); s.dir.cleanup()


def test_frames():
    P = port.Parser(); f = port.frame('A', bytes(range(100, 260 - 100)) * 2)
    out = []
    for i in range(0, len(f)): out += P.feed(f[i:i + 1])
    assert out == [('A', bytes(range(100, 160)) * 2)], out
    bad = bytearray(f); bad[9] ^= 4
    assert P.feed(b'> voice\r\n' + bytes(bad) + port.frame('E', b'state idle')) == [('E', b'state idle')] and P.bad


def test_finds_the_box():
    class P:
        def __init__(s, device, vid, description=''): s.device, s.vid, s.description = device, vid, description
    keyspan, pico, box = P('/dev/ttyUSB0', 0x06CD, 'Keyspan USA-19H'), P('/dev/ttyACM0', 0x2E8A, 'Pico'), P('/dev/ttyUSB1', 0x10C4)
    assert port.find([keyspan, pico, box]) == '/dev/ttyUSB1'
    for ports, want in (([keyspan, pico], 'Keyspan'), ([], 'none'), ([box, P('/dev/ttyUSB2', 0x10C4)], 'more than one')):
        try: port.find(ports)
        except OSError as e: assert want in str(e), e
        else: assert 0, 'it took one'


def test_call_and_answer():
    b = Bench(['what is two and two'], [reply(('text', 'It is four. Anything else? See https://x.org/a **now**.'))])
    b.start(); assert b.box.commands == ['answer'] and b.speak.said == ['Hello, this is Claude.']
    b.talk(); b.until(lambda: len(b.speak.said) >= 4); b.quiet()
    assert b.speak.said[1:] == ['It is four.', 'Anything else?', 'See a web link now.'], b.speak.said
    assert b.api.requests[0]['messages'][-1]['content'] == 'what is two and two'
    assert b.box.most <= call.AHEAD + 400 and b.box.gaps <= 5, (b.box.most, b.box.gaps)    # (one short block ends each sentence run)
    b.close()


def test_interrupted():
    b = Bench(['tell me a story', 'stop'], [reply(('text', 'Once upon a time there was a scope. ' * 8)), reply(('text', 'All right.'))])
    b.start(); b.talk(); b.until(lambda: len(b.box.played) > 20000)
    b.talk(0.6); b.until(lambda: b.box.flushes == 1, 2)
    n = len(b.box.played); time.sleep(0.2); assert len(b.box.played) - n < 400, 'it talked on'
    b.until(lambda: b.api.calls == 2); h = b.api.requests[1]['messages']
    assert h[1]['role'] == 'assistant' and h[1]['content'].endswith('[they spoke before you finished]'), h
    assert 1 <= h[1]['content'].count('Once upon') < 8 and h[2]['content'] == 'stop', h
    b.close()


def test_went_on_before_the_answer():
    b = Bench(['what is the', 'boiling point of water'], [reply(('text', 'The what? '), delay=0.6), reply(('text', 'One hundred.'))])
    b.start(); b.talk(); b.until(lambda: b.api.calls == 1); b.talk(0.5)
    b.until(lambda: 'One hundred.' in b.speak.said); assert 'The what?' not in b.speak.said
    m = b.api.requests[1]['messages']; assert [x['content'] for x in m] == ['what is the boiling point of water'], m
    b.close()


def test_measure():
    seen = []; was = brain.mcp.call_gridlink
    brain.mcp.call_gridlink = lambda sock, tool, a: seen.append((tool, a)) or {'content': [{'type': 'text', 'text': '+4.98E0'}]}
    try:
        b = Bench(['what does the meter say'], [reply(('text', 'Let me look.'), ('tool', 'bench_measure', {'address': 16, 'command': 'READ?'})),
                                               reply(('text', 'Four point nine eight volts.'))])
        b.start(); b.talk(); b.until(lambda: 'Four point nine eight volts.' in b.speak.said)
    finally: brain.mcp.call_gridlink = was
    assert seen == [('gpib_measure', {'address': 16, 'command': 'READ?'})] and 'Let me look.' in b.speak.said
    r = b.api.requests[1]['messages'][-1]['content'][0]; assert r['content'] == '+4.98E0' and not r['is_error'], r
    b.close()


def test_callback_and_goodbye():
    b = Bench(['call me when it is done', 'thanks bye'], [
        reply(('text', 'I will. Goodbye. <callback minutes="0.01">say the oven is done</callback><hangup/>')),
        reply(('text', "It's Claude. The oven is done.")), reply(('text', 'Bye. <hangup/>'))])
    b.box.lifts = True; b.start(); b.talk(); b.until(lambda: 'hangup' in b.box.commands)
    assert not any('callback' in t for t in b.speak.said), b.speak.said
    b.box.hang_up(); b.until(lambda: 'ring 5' in b.box.commands, 20)
    assert 'say the oven is done' in b.api.requests[1]['messages'][0]['content']
    b.until(lambda: b.box.state == 'voice'); b.quiet(); assert b.speak.said.count('Hello, this is Claude.') == 1
    b.talk(); b.until(lambda: b.box.commands.count('hangup') == 2); assert not b.phone.callbacks.list
    b.close()


def test_callback_unanswered():
    b = Bench([], [reply(('text', "It's Claude."))])
    b.box.lifts = False; b.phone.callbacks.add(0, 'x'); b.phone.callbacks.list[0]['at'] = 0; b.phone.state = 'idle'
    b.until(lambda: any('no answer' in l for l in b.logs)); b.until(lambda: b.phone.callbacks.list)
    assert b.phone.callbacks.list[0]['tries'] == 1 and call.Callbacks(b.cfg.callbacks_file).list == b.phone.callbacks.list
    b.close()


def test_claude_fails():
    b = Bench(['hello', 'hello'], [reply(('text', 'Hi.'))]); real = b.api.messages.stream
    b.api.messages.stream = lambda **k: 1 / 0
    b.start(); b.talk(); b.until(lambda: any("lost my connection" in t for t in b.speak.said)); b.quiet()
    b.api.messages.stream = real; b.talk(); b.until(lambda: 'Hi.' in b.speak.said); b.close()


def test_hung_up_mid_reply():
    b = Bench(['go'], [reply(('text', 'Word after word. ' * 20))])
    b.start(); b.talk(); b.until(lambda: len(b.box.played) > 12000); b.box.hang_up()
    b.until(lambda: any('hung up' in l for l in b.logs)); assert not b.phone.play and b.box.state == 'idle'
    b.start(); assert b.speak.said[-1] == 'Hello, this is Claude.'; b.close()


if __name__ == '__main__':
    names = [n for n in sorted(globals()) if n.startswith('test_') and (len(sys.argv) < 2 or sys.argv[1] in n)]
    bad = 0
    for n in names:
        try: globals()[n](); print('ok  ', n)
        except Exception:
            import traceback; bad += 1; print('FAIL', n); traceback.print_exc()
    print('%d of %d passed' % (len(names) - bad, len(names))); sys.exit(bad != 0)
