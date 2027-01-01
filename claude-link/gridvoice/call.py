"""The telephone conversation: who speaks when, being interrupted, and Claude's own calls (desk.py says when)."""
import collections, queue, re, threading, time, traceback
import numpy as np
from .brain import HANGUP, make_brain
from .desk import clock
from .port import to_ulaw

AHEAD = 1920                    # u-law bytes kept waiting in the box: 240 ms
BARGE = 0.3                     # s of speech over ours before we stop
SENTENCE = re.compile(r'(.+?[.!?][")\']?)(?=\s)|(.+?:)(?=\s*\n)|(.+?)\n', re.S)
TICK = np.concatenate([np.sin(np.arange(160) * 2 * np.pi * 620 / 8000) * np.hanning(160) * 0.05, np.zeros(80)]).astype(np.float32)


def spoken(t):
    """What the speech synthesizer shouldn't read out, taken off."""
    t = re.sub(r'\[([^\]]+)\]\(\S+?\)', r'\1', t)
    t = re.sub(r'https?://\S+', 'a web link', t)
    t = re.sub(r'(?m)^\s*(?:[-*#>]+|\d+[.)])\s+', '', t)
    return re.sub(r'\s+', ' ', re.sub(r'[*_`#|<>]', '', t)).strip()


class Speech:
    """Text as it is written, out as whole sentences; <hangup/> is held back for the end."""
    def __init__(s, out): s.buf = ''; s.out = out

    def add(s, t):
        s.buf += t
        while '<' not in s.buf[:1]:
            m = SENTENCE.match(s.buf)
            if not m or '<' in m.group(0): return
            s.out(m.group(0)); s.buf = s.buf[m.end():].lstrip()

    def end(s):
        """-> hang up?"""
        rest = HANGUP.sub(' ', s.buf); bye = rest != s.buf; s.buf = ''
        if rest.strip(): s.out(rest)
        return bye


class Phone:
    def __init__(s, cfg, port, hear, speaker, vad, desk, log=print, brain=make_brain):
        s.cfg, s.port, s.hear, s.speaker, s.vad, s.desk, s.log, s.brain_of = cfg, port, hear, speaker, vad, desk, log, brain
        s.state = 'gone'; s.q = queue.Queue(); s.lock = threading.Lock()
        s.play = collections.deque()            # [sentence or None, u-law, bytes sent]
        s.heard_text = []; s.waiting = 0; s.talk_since = None; s.stop = threading.Event()
        s.thinking = None; s.last_sound = 0.0; s.call = 0
        port.on_audio, port.on_event = s.on_audio, s.on_event

    # ---- the port's thread: every 20 ms of a call ------------------------------------------------------------
    def on_audio(s, x, waiting):
        now = time.monotonic()
        s.waiting = waiting
        s.vad.feed(x)
        speaking = bool(s.play) or waiting > 160
        if speaking: s.last_sound = now
        if s.vad.talking:
            if s.talk_since is None: s.talk_since = now
            if (speaking or s.thinking) and not s.stop.is_set() and now - s.talk_since > BARGE:
                s.hush('interrupted' if speaking else 'they went on')
        else: s.talk_since = None
        u = s.vad.take()
        if u is not None: s.q.put(('said', u, s.call))
        if s.thinking and not speaking and not s.vad.talking and now - max(s.last_sound, s.thinking) > 1.5:
            s.last_sound = now + 0.4; s.port.play(to_ulaw(TICK))        # still here
        room = AHEAD - waiting
        while room > 0:
            with s.lock:
                if not s.play: break
                p = s.play[0]; b = p[1][p[2]:p[2] + room]; p[2] += len(b)
                if p[2] >= len(p[1]):
                    s.play.popleft()
                    if p[0]: s.heard_text.append(p[0])
            s.port.play(b); room -= len(b)

    def hush(s, why):
        """Stop talking at once."""
        with s.lock:
            if s.play and s.play[0][0] and s.play[0][2] > len(s.play[0][1]) // 2: s.heard_text.append(s.play[0][0])
            s.play.clear()
        s.stop.set(); s.port.send('F'); s.log('  (%s)' % why)

    def on_event(s, e):
        w = e.split()
        if w[0] == 'hello':
            if s.state == 'gone': s.state = 'idle'      # (it tells only of changes; if the line is in use it refuses to ring)
        elif w[0] == 'call' and w[1] == '1':
            threading.Timer(1.5, lambda: s.port.command('answer')).start()     # (one ringback)
            s.q.put(('ringing', None, 0))
        elif w[0] == 'state':
            was, s.state = s.state, w[1]
            if s.state == 'voice':
                s.call += 1; s.vad.reset(); s.talk_since = None
                with s.lock: s.play.clear()
                s.q.put(('start', None, s.call))
            elif was == 'voice':
                s.stop.set()
                with s.lock: s.play.clear()
                s.q.put(('end', None, s.call))
            elif was == 'ringing' and s.state == 'idle': s.q.put(('noanswer', None, 0))
        elif w[0] == 'digit' and w[1] in '*#': s.hush('they pressed %s' % w[1])
        elif w[0] == 'refused': s.q.put(('noanswer', None, 0))

    # ---- the conversation's thread ---------------------------------------------------------------------------
    def say(s, text):
        text = spoken(text)
        if not text or s.stop.is_set(): return
        a = to_ulaw(np.concatenate([s.speaker.say(text), np.zeros(1200, np.float32)]))
        with s.lock:
            if not s.stop.is_set(): s.play.append([text, a, 0])

    def turn(s, brain, text):
        """One reply, till it has been heard, or cut short.  -> (whether the words go again with what comes next, bye)."""
        s.stop.clear(); s.heard_text = []; s.thinking = time.monotonic(); t0 = s.thinking
        sp = Speech(s.say)
        try:
            said = brain.ask(text, sp.add, s.stop)
            bye = not s.stop.is_set() and sp.end()
        finally: s.thinking = None
        s.log('Claude (%.1f s): %s' % (time.monotonic() - t0, ' '.join(said.split())))
        s.drain()
        if s.link: s.link.heard('claude', ' '.join(s.heard_text) if s.stop.is_set() else HANGUP.sub(' ', said))
        if s.stop.is_set() and s.state == 'voice':
            return brain.cut(' '.join(s.heard_text)), False
        return False, bye

    def drain(s):
        """Till everything said has been heard, or they speak."""
        while (s.play or s.waiting > 160) and s.state == 'voice' and not s.stop.is_set(): time.sleep(0.05)

    link = property(lambda s: getattr(s.desk, 'link', None))         # the session at the bench (bench.py)

    def brain(s): return s.brain_of(s.cfg, s.desk, s.log)

    def run(s):
        brain = None; pending = ''; ours = None         # ours: the call we are making, {'c': the desk's, 'audio': [...]}
        while True:
            try: kind, val, call = s.q.get(timeout=1)
            except queue.Empty:
                if pending and s.state == 'voice' and not s.vad.talking: s.q.put(('more', None, s.call)); continue
                if s.link and s.link.news and brain and s.state == 'voice' and not s.vad.talking and not s.play:
                    s.tell_news(brain); continue
                if brain is None and ours is None and s.state == 'idle':
                    c = s.desk.due()
                    if c: brain, ours = s.ring(c)
                continue
            try:
                if kind == 'quit': return
                if kind == 'ringing' and brain is None: brain = s.brain()               # (Claude Code starts meanwhile)
                elif kind == 'start':
                    s.stop.clear(); pending = ''
                    if s.link: s.link.begin()
                    if ours:
                        s.log('they answered'); s.hello(call)
                        with s.lock: s.play.extend([t, a, 0] for t, a in ours['audio'])
                        if s.link: s.link.heard('claude', ' '.join(t for t, a in ours['audio']))
                    else:
                        s.log('call'); s.say(s.cfg.greeting)
                    if brain is None: brain = s.brain()
                    if not ours: pending = s.tell_missed()
                    ours = None
                elif kind == 'noanswer' and ours:
                    s.gave_up(ours); brain and brain.close(); brain = ours = None
                elif kind == 'end':
                    s.log('hung up'); ours = None; pending = ''
                    if s.link: s.link.end()
                    if brain: brain.close(); brain = None
                elif kind in ('said', 'more') and call == s.call and s.state == 'voice':
                    if kind == 'said':
                        t0 = time.monotonic(); text = s.hear.text(val)
                        s.log('heard (%.1f s of it, %.1f s to read): %s' % (len(val) / 16000, time.monotonic() - t0, text or '-'))
                        if re.search(r'\w', text):
                            pending = (pending + ' ' + text).strip()
                            if s.link: s.link.heard('user', text)
                    if not pending: continue
                    if not s.q.empty() or s.vad.talking: continue        # they went on: all of it at once
                    text, pending = pending, ''
                    again, bye = s.turn(brain, text)
                    if again: pending = text
                    if bye and s.state == 'voice' and not s.stop.is_set(): time.sleep(0.4); s.port.command('hangup')
            except Exception as e:
                s.log(traceback.format_exc().rstrip()); s.stop.clear()
                if s.state == 'voice': s.say("I'm sorry, I've lost my connection. Try me again in a moment.")

    # ---- our own calls ---------------------------------------------------------------------------------------
    def hello(s, call):
        """They have picked up: let the handset reach their ear, and let them say hello."""
        t0 = time.monotonic()
        while s.state == 'voice' and time.monotonic() - t0 < (4 if s.vad.talking else 1.5):
            if any(k == 'said' and c == call for k, v, c in list(s.q.queue)): break
            time.sleep(0.02)
        kept = []
        while True:
            try: kept.append(s.q.get_nowait())
            except queue.Empty: break
        for k in kept:
            if not (k[0] == 'said' and len(k[1]) < 1.5 * 16000): s.q.put(k)     # ("hello?" wants no answer of its own)

    def tell_missed(s):
        """Words for Claude about calls they didn't answer, when they ring in."""
        m = s.desk.take_missed()
        if not m: return ''
        return ('[They have just picked up to call you, and have said nothing yet. You rang them and they didn\'t answer: %s. '
                'Tell them in a sentence or two, then ask what they need.]' % '; '.join(
                    'at %s, to say: %s' % (clock(c['rang']), c['opening']) for c in m))

    def tell_news(s, brain):
        """An answer from the session at the bench."""
        m = s.link.news[0]
        try:
            again, bye = s.turn(brain, '[From the session at the bench, on request %d (%s)%s: %s]' % (
                m['id'], m['want'], ', not finished yet' if m['more'] else '', m['words']))
            if again or s.state != 'voice': return              # (not a word of it was heard, or they hung up: again)
        except Exception:
            s.log(traceback.format_exc().rstrip()); s.stop.clear()
            s.say('From the bench: ' + m['words'])              # (as it came, then)
        s.link.news.popleft()

    def gave_up(s, ours):
        c = ours['c']; last = s.desk.unanswered(c, ' '.join(t for t, a in ours['audio']))
        s.log('no answer%s' % (', and that was the last try' if last else ''))
        if last: s.port.command('missed')

    def ring(s, c):
        """Look into it, have the opening words ready, then ring."""
        s.log('calling them: %s' % c['message']); brain = None; audio = []
        def out(t):
            t = spoken(t)
            if t: audio.append((t, to_ulaw(np.concatenate([s.speaker.say(t), np.zeros(1200, np.float32)]))))
        try:
            brain = s.brain(); s.stop.clear(); sp = Speech(out)
            brain.ask('[You are about to ring them: the phone has not rung yet. %s at %s.%s This is what the call is for: %s\n%s'
                      'Do anything that needs doing first (a reading, say), saying nothing while you do. Then write only what you '
                      'say when they pick up, starting with who you are.]' % (
                          'An alarm they set went off' if c['why'] == 'alarm' else 'They asked for this call', clock(c['asked']),
                          ' They didn\'t answer %d earlier tr%s.' % (c['tries'], 'y' if c['tries'] == 1 else 'ies') if c['tries'] else '',
                          c['message'], 'Background: %s\n' % c['background'] if c['background'] else ''), sp.add, s.stop)
            sp.end()
        except Exception:
            s.log(traceback.format_exc().rstrip()); audio = []
            if brain: brain.close(); brain = None               # (a new one when they answer)
        if not audio: out("Hello, it's Claude. %s" % c['message'])              # (Claude can't be reached: the bare message)
        if s.state != 'idle':                                                   # (they picked it up meanwhile)
            s.desk.put_back(c, 60)
            if brain: brain.close()
            return None, None
        s.desk.ringing(c); s.port.command('ring %d' % s.desk.rules['rings'])
        return brain, {'c': c, 'audio': audio}
