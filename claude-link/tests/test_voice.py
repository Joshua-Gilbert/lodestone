"""gridvoice without a phone, a model or a network: GRIDLINE is played by Box, which keeps its clock and its buffer as
the ESP32 does; hearing, speaking and Claude are scripted.  python3 tests/test_voice.py [name]"""
import os, sys, tempfile, threading, time
sys.path.insert(0, os.path.join(os.path.dirname(os.path.abspath(__file__)), '..'))
import numpy as np
import json, subprocess
from gridlink import mcp, wireless
from gridvoice import bench, brain, call, desk, modem, phone_mcp, port
from gridvoice.config import Config
from fake_anthropic import FakeAnthropic, reply


class Box:
    """The box's end of the serial port, as a pyserial port would look."""
    def __init__(s):
        s.P = port.Parser(); s.out = bytearray(); s.wait = bytearray(); s.state = 'idle'; s.voice = False
        s.lock = threading.Lock(); s.commands = []; s.played = bytearray(); s.most = 0; s.gaps = 0; s.mic = None
        s.flushes = 0; s.t = time.monotonic(); s.lifts = False; s.hello = b'GRIDLINE voice 2'; s.modem = bytearray()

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
                if b.endswith(b'voice\r'): s.voice = True; s.t = time.monotonic(); s.put('H', s.hello)
                return
            for k, d in s.P.feed(b):
                if k == 'A' and s.state == 'voice': s.wait += d; s.most = max(s.most, len(s.wait))
                elif k == 'M': s.modem += d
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
        cfg.desk_file = s.dir.name + '/phone.json'; cfg.api_key = 'k'; cfg.brain = 'api'; cfg.user = 'Sam'
        cfg.term_socket = s.dir.name + '/none.sock'
        for k, v in kw.items(): setattr(cfg, k, v)
        s.api = FakeAnthropic(script); s.logs = []; s.box = Box(); s.speak = Speak()
        s.port = port.Port('box', None, None, s.log, ser=s.box)
        s.desk = desk.Desk(cfg.desk_file, lambda a, c: ('', True), s.log); s.desk.rules.update(quiet_from='00:00', quiet_to='00:00')
        s.phone = call.Phone(cfg, s.port, Hear(*lines), s.speak, Vad(), s.desk, s.log, lambda c, d, l: brain.ApiBrain(c, d, s.api))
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
        try: port.find(ports, lambda: None)
        except OSError as e: assert want in str(e), e
        else: assert 0, 'it took one'


def test_claude_code_found_by_a_service():
    with tempfile.TemporaryDirectory() as home:
        there = os.path.join(home, '.local', 'bin'); os.makedirs(there); exe = os.path.join(there, 'claude')
        with open(exe, 'w') as f: f.write('#!/bin/sh\nexec /bin/cat >/dev/null\n')
        os.chmod(exe, 0o755)
        old = {k: os.environ.get(k) for k in ('HOME', 'PATH')}
        os.environ.update(HOME=home, PATH='/usr/bin:/bin')
        try:
            from gridvoice.config import Config as VoiceConfig
            b = brain.CodeBrain(VoiceConfig(), lambda *a: None); assert b.p.args[0] == exe, b.p.args[0]; b.close()
        finally: os.environ.update({k: v for k, v in old.items() if v is not None})


def test_wireless():
    import socket, types
    from gridlink import wireless as w
    said = {'devices': 'Device 11:22:33:44:55:66 Keyboard\nDevice AA:BB:CC:DD:EE:0F GRIDLINE\n'}
    run = lambda a, **k: types.SimpleNamespace(stdout=said.get(a[1], ''))
    assert w.paired(run) == 'AA:BB:CC:DD:EE:0F'
    said.clear(); assert w.paired(run) is None
    def none(*a, **k): raise FileNotFoundError('bluetoothctl')
    assert w.paired(none) is None
    keyspan = types.SimpleNamespace(device='/dev/ttyUSB0', vid=0x06CD, description='Keyspan')
    assert port.find([keyspan], lambda: 'AA:BB:CC:DD:EE:0F') == 'bluetooth'
    for spec, word in (('bluetooth', '*28'), ('bluetooth:nonsense', 'not a Bluetooth address')):
        try: w.open_wireless(spec, find=lambda: None)
        except OSError as e: assert word in str(e), e
        else: raise AssertionError('it opened')
    a, b = socket.socketpair(); p = w.WirelessPort(a)
    assert p.read(10) == b'' and p.in_waiting == 0
    b.sendall(b'hello'); time.sleep(.05); assert p.in_waiting == 5 and p.read(3) == b'hel'
    p.reset_input_buffer(); assert p.in_waiting == 0
    p.write(b'voice\r'); assert b.recv(10) == b'voice\r'
    b.close()
    try: p.read(1)
    except OSError: pass
    else: raise AssertionError('a dead link read as silence')
    p.close()


def test_modem_shared():
    """gridlink's end of the modem: refused by older firmware, one at a time, and dropped when the box starts again."""
    b = Bench([], [])
    try:
        m = modem.Modem(b.port, b.log, b.dir.name + '/modem.sock').start()
        def gone(k):
            b.until(lambda: m.c is None or k is not m.c)
            try:
                for _ in range(50): k.read(1)
            except OSError: return True
        b.port.has_modem = False
        assert gone(wireless.open_shared(m.path)) and not b.box.modem
        b.port.has_modem = True
        k = wireless.open_shared(m.path); k.write(b'ATZ\r'); b.until(lambda: b.box.modem == b'ATZ\r')
        with b.box.lock: b.box.put('M', b'\r\nOK\r\n')
        b.until(lambda: k.in_waiting == 6); assert k.read(64) == b'\r\nOK\r\n'
        other = wireless.open_shared(m.path, 0.2)
        try: other.read(1); assert False, 'a second gridlink had the modem'
        except OSError: pass
        k.close(); b.until(lambda: 'nomodem' in b.box.commands and m.c is None)
        k = wireless.open_shared(m.path); b.until(lambda: m.c)
        with b.box.lock: b.box.put('H', b.box.hello)
        b.until(lambda: m.c is None); assert gone(k)
    finally: b.close()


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
    b = Bench(['call me when it is done', 'yes', 'thanks bye'], [
        reply(('text', 'In a minute, to say the oven is done?')),
        reply(('tool', 'phone_call', {'message': 'say the oven is done', 'in_minutes': 0.01})), reply(('text', 'I will. Goodbye. <hangup/>')),
        reply(('text', "It's Claude. The oven is done.")), reply(('text', 'Bye. <hangup/>'))])
    b.box.lifts = True; b.start(); b.talk(); b.until(lambda: b.api.calls == 1); b.quiet(); b.talk()
    b.until(lambda: 'hangup' in b.box.commands)
    b.box.hang_up(); b.until(lambda: 'ring 5' in b.box.commands, 20)
    asked = b.api.requests[3]['messages'][0]['content']; assert 'say the oven is done' in asked and 'They asked for this call' in asked, asked
    b.until(lambda: b.box.state == 'voice'); n = len(b.box.played); time.sleep(1)
    assert not any(x != 255 for x in b.box.played[n:]), 'it spoke before the handset was up'
    b.until(lambda: any(x != 255 for x in b.box.played[n:])); b.quiet(); assert b.speak.said.count('Hello, this is Claude.') == 1
    b.talk(); b.until(lambda: b.box.commands.count('hangup') == 2); assert not b.desk.calls and not b.desk.missed
    b.close()


def test_hello_is_not_a_question():
    b = Bench(['who is this'], [reply(('text', "It's Claude, about the oven."))])
    b.box.lifts = True; b.desk.add('the oven')
    b.until(lambda: b.box.state == 'voice'); b.talk(0.4); b.until(lambda: any(x != 255 for x in b.box.played)); b.quiet()
    assert b.api.calls == 1 and not any('heard' in l for l in b.logs), b.logs; b.close()


def test_unanswered_then_told():
    b = Bench([], [reply(('text', "It's Claude. The rail fell."))] * 3 + [reply(('text', 'I rang about the rail.'))])
    was = desk.AGAIN; desk.AGAIN = 0
    try:
        b.desk.add('the rail fell', urgent=True, why='alarm'); b.until(lambda: 'missed' in b.box.commands, 20)
    finally: desk.AGAIN = was
    assert b.box.commands.count('ring 5') == 3 and 'An alarm they set went off' in b.api.requests[0]['messages'][0]['content']
    assert "didn't answer 2 earlier tries" in b.api.requests[2]['messages'][0]['content']
    assert desk.Desk(b.cfg.desk_file, None).missed[0]['opening'] == "It's Claude. The rail fell."
    b.start(); b.until(lambda: 'I rang about the rail.' in b.speak.said); assert not b.desk.missed
    assert 'The rail fell.' in b.api.requests[3]['messages'][-1]['content']; b.close()


def test_claude_away_the_message_still_rings():
    b = Bench([], []); b.api.messages.stream = lambda **k: 1 / 0; b.box.lifts = True
    b.desk.add('The build finished.'); b.until(lambda: "Hello, it's Claude. The build finished." in b.speak.said)
    b.until(lambda: b.box.state == 'voice'); b.close()


class Clock:
    def __init__(s, hm): s.t = time.mktime((2026, 12, 29, int(hm[:2]), int(hm[3:]), 0, 0, 0, -1))
    def __call__(s): return s.t


def a_desk(hm='15:00', reads='+4.98E0'):
    d = tempfile.mkdtemp(); c = Clock(hm); r = [reads]
    def m(a, q):
        if isinstance(r[0], Exception): return str(r[0]), True
        return r[0], False
    k = desk.Desk(d + '/phone.json', m, lambda *a: None, c); k.clock, k.reads = c, r
    return k


def do(k, tool, **a):
    out, bad = k.call(tool, a); return ('! ' if bad else '') + out[0]['text']


def test_quiet_hours():
    k = a_desk('23:10'); r = do(k, 'phone_call', message='x'); assert 'tomorrow at 8:00 AM' in r and 'quiet hours' in r, r
    assert k.due() is None; k.clock.t += 8 * 3600; assert k.due() is None; k.clock.t += 3600; assert k.due()['message'] == 'x'
    k = a_desk('03:00'); assert ' 8:00 AM' in do(k, 'phone_call', message='x') and 'tomorrow' not in do(k, 'phone_list')
    assert 'ring now' in do(k, 'phone_call', message='fire', urgent=True) and k.due()['message'] == 'fire'
    assert 'none' in do(k, 'phone_rules', quiet_from='00:00', quiet_to='0:00') and k.due()['message'] == 'x'
    assert do(k, 'phone_rules', quiet_from='25:00').startswith('!') and desk.Desk(k.path, None).rules['quiet_from'] == '00:00'


def test_calls_an_hour():
    k = a_desk()
    for i in range(6): do(k, 'phone_call', message=str(i))
    n = 0
    while True:
        c = k.due()
        if not c: break
        k.ringing(c); n += 1; k.clock.t += 60
    assert n == 4 and 'calls an hour' in do(k, 'phone_list'); assert k.add('u', urgent=True) and k.due()['message'] == 'u'
    k.clock.t += 3600; assert k.due()['message'] == '4'


def test_alarm():
    k = a_desk(); r = do(k, 'phone_alarm', name='five volt rail', address=16, command='READ?', below=4.9, every_seconds=60)
    assert 'every 1 minute and rings if the reading goes below 4.9' in r and 'It reads +4.98E0 now' in r, r
    w = k.alarms[0]
    k.reads[0] = '+4.80E0'; k.look(w); assert not k.calls; k.reads[0] = '+4.98E0'; k.look(w); assert not k.calls     # one stray reading
    k.reads[0] = '+4.80E0'; k.look(w); k.look(w); k.look(w); assert len(k.calls) == 1 and k.calls[0]['why'] == 'alarm'
    assert 'five volt rail' in k.calls[0]['message'] and '+4.80E0' in k.calls[0]['message'] and 'it has gone off' in do(k, 'phone_list')
    k.reads[0] = '+4.98E0'; [k.look(w) for i in range(3)]; k.reads[0] = '+4.80E0'; k.look(w); k.look(w); assert len(k.calls) == 2
    k2 = desk.Desk(k.path, k.measure, lambda *a: None, k.clock); assert k2.alarms[0]['name'] == 'five volt rail'
    assert 'changed' in do(k, 'phone_alarm', name='Five volt rail', address=16, command='READ?', below=4.5) and len(k.alarms) == 1
    assert 'Cancelled' in do(k, 'phone_cancel', what='five volt RAIL') and not k.alarms
    assert do(k, 'phone_cancel', what='nope').startswith('!')


def test_alarm_refused():
    k = a_desk(); base = dict(name='n', address=16, command='READ?')
    for bad in ({}, {'below': 5, 'above': 4}, {'below': True}, {'above': 1, 'address': 31}, {'above': 1, 'every_seconds': 1}):
        assert do(k, 'phone_alarm', **dict(base, **bad)).startswith('!'), bad
    k.reads[0] = OSError('the GRiD is not there'); assert 'not there' in do(k, 'phone_alarm', above=1, **base) and not k.alarms
    k.reads[0] = 'HP3478A'; assert 'no number' in do(k, 'phone_alarm', above=1, **base)


def test_alarm_goes_blind():
    k = a_desk(); do(k, 'phone_alarm', name='oven', address=16, command='READ?', above=80); w = k.alarms[0]
    k.reads[0] = OSError('no GRiD'); k.clock.t += 120; k.look(w); assert not k.calls
    k.clock.t += 300; k.look(w); k.look(w); assert len(k.calls) == 1 and 'gone blind' in k.calls[0]['message'], k.calls


def test_numbers():
    k = a_desk()
    for t, v in (('+4.98E0', 4.98), ('NDCV+4.98E-3', 4.98e-3), ('DCV 4.98;', 4.98), ('-.5', -.5), ('1.0,2.0', 1), ('FREQ 1.0E+7;', 1e7)):
        k.reads[0] = t; assert k.read({'address': 1, 'command': 'x'})[0] == v, t


def test_claude_code_has_the_tools():
    k = a_desk(); d = tempfile.mkdtemp(); sock = d + '/v.sock'
    json.dump({'mcpServers': {'grid': {'command': 'x'}}}, open(d + '/.mcp.json', 'w'))
    assert phone_mcp.register(d, sock) and not phone_mcp.register(d, sock)
    e = json.load(open(d + '/.mcp.json'))['mcpServers']; assert 'grid' in e
    def talk(*m):
        p = subprocess.run([e['phone']['command']] + e['phone']['args'], input='\n'.join(json.dumps(x) for x in m) + '\n', capture_output=True,
                           text=True, env=dict(os.environ, **e['phone']['env'])); return [json.loads(l) for l in p.stdout.splitlines()]
    call_ = {'jsonrpc': '2.0', 'id': 3, 'method': 'tools/call', 'params': {'name': 'phone_call', 'arguments': {'message': 'done'}}}
    assert talk(call_)[0]['result']['isError']                      # (nobody running: it says so)
    v = mcp.ToolServer(sock, k, log=lambda *a: None).start()
    o = talk({'jsonrpc': '2.0', 'id': 1, 'method': 'initialize', 'params': {}}, {'jsonrpc': '2.0', 'method': 'notifications/initialized'},
             {'jsonrpc': '2.0', 'id': 2, 'method': 'tools/list'}, call_); v.stop()
    assert len(o) == 3 and [t['name'] for t in o[1]['result']['tools']][5:] == ['phone_reply'] and 'It will ring now' in o[2]['result']['content'][0]['text'], o
    assert k.calls[0]['message'] == 'done'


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


def linked(b):
    """The session at the bench, listening; -> (the link, listen() in a thread: what it printed)"""
    b.desk.link = bench.Link(b.dir.name + '/bench.sock', b.log).start(); return b.desk.link


def listener(l):
    got = []; n = l.there(); threading.Thread(target=bench.listen, args=(l.path, got.append), daemon=True).start()
    end = time.monotonic() + 5
    while l.there() != 'waiting' and not got: assert time.monotonic() < end; time.sleep(0.01)
    return got


def test_bench_asks_and_answers():
    b = Bench(['set the supply to five volts', 'what time is it'], [
        reply(('tool', 'ask_bench', {'request': 'PS5010 positive to 5 V, 100 mA'})), reply(('text', 'It is in hand.')),
        reply(('text', 'It is ten.')), reply(('text', 'The supply is at five volts.'))])
    l = linked(b); got = listener(l); b.start(); b.talk(); b.until(lambda: 'It is in hand.' in b.speak.said and got)
    assert 'REQUEST 1' in got[0] and 'PS5010 positive to 5 V, 100 mA' in got[0] and '"set the supply to five volts"' in got[0], got
    assert 'colleague' in b.api.requests[0]['system'] and 'ask_bench' in [t['name'] for t in b.api.requests[0]['tools']]
    b.quiet(); b.talk(); b.until(lambda: 'It is ten.' in b.speak.said); b.quiet()         # (talk goes on meanwhile)
    assert 'in a moment' in do(b.desk, 'phone_reply', request=1, words='Set; the meter reads 5.001 V.')
    b.until(lambda: 'The supply is at five volts.' in b.speak.said)
    m = b.api.requests[3]['messages'][-1]['content']; assert '5.001 V' in m and 'request 1' in m, m
    assert do(b.desk, 'phone_reply', request=1, words='again').startswith('!'); b.quiet(); assert not l.news
    got = listener(l); b.box.hang_up(); b.until(lambda: got)
    assert 'CALL IS OVER' in got[0] and 'They: what time is it' in got[0] and 'Claude: The supply is at five volts.' in got[0], got
    l.stop(); b.close()


def test_bench_answer_survives():
    """Claude can't be reached: the answer is read out as it came.  Hung up: it waits for the next call."""
    b = Bench([], [reply(('text', 'The sweep is done.'))]); l = linked(b); l.left = l.now(); real = b.api.messages.stream
    b.start(); l.ask('a sweep'); l.ask('a plot'); b.api.messages.stream = lambda **k: 1 / 0
    do(b.desk, 'phone_reply', request=1, words='It is plotted.'); b.until(lambda: 'From the bench: It is plotted.' in b.speak.said); b.quiet()
    b.api.messages.stream = real; b.box.hang_up(); b.until(lambda: any('hung up' in x for x in b.logs))
    assert 'hung up' in do(b.desk, 'phone_reply', request=2, words='Swept.'); time.sleep(1.2); assert l.news
    b.start(); b.until(lambda: 'The sweep is done.' in b.speak.said); b.quiet(); b.until(lambda: not l.news); l.stop(); b.close()


def test_bench_nobody_there():
    b = Bench(['hello'], [reply(('text', 'Hi.'))]); l = linked(b)
    b.start(); b.talk(); b.until(lambda: 'Hi.' in b.speak.said); r = b.api.requests[0]
    assert 'colleague' not in r['system'] and 'ask_bench' not in [t['name'] for t in r['tools']]
    assert 'not listening' in do(b.desk, 'ask_bench', request='x') and not l.out
    b.desk.link = None; assert 'not linked' in do(b.desk, 'ask_bench', request='x'); l.stop(); b.close()


def test_bench_listener():
    d = tempfile.mkdtemp(); t = [1000.0]; l = bench.Link(d + '/b.sock', lambda *a: None, lambda: t[0]).start()
    p = subprocess.Popen([sys.executable, '-c', 'from gridvoice import bench; bench.listen(%r)' % l.path], stdout=subprocess.PIPE, text=True,
                         cwd=os.path.join(os.path.dirname(os.path.abspath(__file__)), '..'), env=dict(os.environ, CLAUDE_CODE_SESSION_ID='s-1'))
    end = time.monotonic() + 10
    while l.there() != 'waiting': assert time.monotonic() < end; time.sleep(0.02)
    assert l.session == 's-1'; p.kill(); p.wait(); end = time.monotonic() + 5
    while l.there(): assert time.monotonic() < end, 'a dead listener counted'; time.sleep(0.02)
    one = listener(l); two = []; threading.Thread(target=bench.listen, args=(l.path, two.append), daemon=True).start()
    end = time.monotonic() + 5
    while not one: assert time.monotonic() < end; time.sleep(0.02)
    assert 'Another session' in one[0]; time.sleep(0.1); l.ask('a'); end = time.monotonic() + 5
    while not two: assert time.monotonic() < end; time.sleep(0.02)
    assert 'REQUEST 1' in two[0] and l.there() == 'busy' and 'busy' in l.ask('b'); t[0] += bench.BUSY + 1; assert not l.there()
    three = []; bench.listen(l.path, three.append); assert 'REQUEST 2' in three[0]; l.stop()
    none = []; assert bench.listen(d + '/nobody.sock', none.append) == 1 and 'not running' in none[0]


def test_bench_context():
    d = tempfile.mkdtemp(); os.makedirs(d + '/p'); L = [
        {'type': 'user', 'origin': {'kind': 'human'}, 'message': {'content': 'dump the cal'}},
        {'type': 'user', 'origin': {'kind': 'task-notification'}, 'message': {'content': 'NOISE'}},
        {'type': 'user', 'message': {'content': [{'type': 'tool_result', 'content': 'NOISE'}]}},
        {'type': 'assistant', 'message': {'content': [{'type': 'thinking', 'thinking': 'NOISE'}]}},
        {'type': 'assistant', 'message': {'content': [{'type': 'text', 'text': 'It is\nsaved.'}]}},
        {'type': 'user', 'isMeta': True, 'message': {'content': 'NOISE'}}]
    with open(d + '/p/s-1.jsonl', 'w') as f: f.write('\n'.join(map(json.dumps, L)) + '\n{"cut sho')
    assert bench.context('s-1', d) == 'They: dump the cal\nClaude: It is saved.', bench.context('s-1', d)
    assert bench.context('../p/s-1', d) == '' and bench.context(None, d) == '' and bench.context('s-2', d) == ''
    assert bench.tail([('user', 'a' * 50), ('user', 'b' * 50)], 60) == 'They: ' + 'b' * 50


def test_phone_side_tools():
    for side, has, no in (('phone', 'ask_bench', 'phone_reply'), (None, 'phone_reply', 'ask_bench')):
        e = phone_mcp.entry('/none', side); p = subprocess.run([e['command']] + e['args'], capture_output=True, text=True, env=dict(os.environ, **e['env']),
            input=json.dumps({'id': 1, 'method': 'initialize'}) + '\n' + json.dumps({'id': 2, 'method': 'tools/list'}) + '\n')
        i, t = [json.loads(x)['result'] for x in p.stdout.splitlines()]; n = [x['name'] for x in t['tools']]
        assert has in n and no not in n and ('--listen' in i['instructions']) == (side is None), (side, n)


if __name__ == '__main__':
    names = [n for n in sorted(globals()) if n.startswith('test_') and (len(sys.argv) < 2 or sys.argv[1] in n)]
    bad = 0
    for n in names:
        try: globals()[n](); print('ok  ', n)
        except Exception:
            import traceback; bad += 1; print('FAIL', n); traceback.print_exc()
    print('%d of %d passed' % (len(names) - bad, len(names))); sys.exit(bad != 0)
