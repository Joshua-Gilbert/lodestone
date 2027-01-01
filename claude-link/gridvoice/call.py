"""The telephone conversation: who speaks when, being interrupted, and calling back."""
import collections, json, os, queue, re, threading, time, traceback
import numpy as np
from .brain import CONTROL, make_brain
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
    """Text as it is written, out as whole sentences; <callback> and <hangup/> are held back for the end."""
    def __init__(s, out): s.buf = ''; s.out = out

    def add(s, t):
        s.buf += t
        while '<' not in s.buf[:1]:
            m = SENTENCE.match(s.buf)
            if not m or '<' in m.group(0): return
            s.out(m.group(0)); s.buf = s.buf[m.end():].lstrip()

    def end(s):
        """-> the controls: [(minutes, what)], hang up?"""
        rest = s.buf; calls = []; bye = False; s.buf = ''
        for m in CONTROL.finditer(rest):
            if m.group(1): calls.append((float(m.group(1)), ' '.join(m.group(2).split())))
            else: bye = True
        rest = CONTROL.sub(' ', rest)
        if rest.strip(): s.out(rest)
        return calls, bye


class Callbacks:
    """What was promised, kept in a file so a restart doesn't forget it."""
    MOST = 10

    def __init__(s, path):
        s.path = path; s.lock = threading.Lock()
        try:
            with open(path) as f: s.list = json.load(f)
        except (OSError, ValueError): s.list = []

    def _save(s):
        os.makedirs(os.path.dirname(s.path), exist_ok=True)
        with open(s.path + '.tmp', 'w') as f: json.dump(s.list, f)
        os.replace(s.path + '.tmp', s.path)

    def add(s, minutes, what, tries=0):
        with s.lock:
            if len(s.list) >= s.MOST: return False
            s.list.append({'at': time.time() + max(0.2, min(minutes, 7 * 1440)) * 60, 'what': what, 'tries': tries,
                           'asked': time.strftime('%-I:%M %p')})
            s._save(); return True

    def due(s):
        with s.lock:
            now = time.time()
            for c in sorted(s.list, key=lambda c: c['at']):
                if c['at'] <= now: s.list.remove(c); s._save(); return c


class Phone:
    def __init__(s, cfg, port, hear, speaker, vad, log=print, brain=make_brain):
        s.cfg, s.port, s.hear, s.speaker, s.vad, s.log, s.brain_of = cfg, port, hear, speaker, vad, log, brain
        s.state = 'gone'; s.q = queue.Queue(); s.lock = threading.Lock()
        s.play = collections.deque()            # [sentence or None, u-law, bytes sent]
        s.heard_text = []; s.waiting = 0; s.talk_since = None; s.stop = threading.Event()
        s.thinking = None; s.last_sound = 0.0; s.call = 0; s.opening = None
        s.callbacks = Callbacks(cfg.callbacks_file); s.greeting = None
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
        if w[0] == 'call' and w[1] == '1':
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
            calls, bye = sp.end() if not s.stop.is_set() else ([], False)
            s.promise(calls)
        finally: s.thinking = None
        s.log('Claude (%.1f s): %s' % (time.monotonic() - t0, ' '.join(said.split())))
        s.drain()
        if s.stop.is_set() and s.state == 'voice':
            return brain.cut(' '.join(s.heard_text), ' [the callback is set]' if calls else ''), False
        return False, bye

    def promise(s, calls):
        for m, what in calls:
            s.log('callback in %g min: %s' % (m, what))
            if not s.callbacks.add(m, what): s.say("I already have too many calls to make, so I can't take that one.")

    def drain(s):
        """Till everything said has been heard, or they speak."""
        while (s.play or s.waiting > 160) and s.state == 'voice' and not s.stop.is_set(): time.sleep(0.05)

    def run(s, forever=True):
        brain = None; pending = ''; open_with = None
        while True:
            try: kind, val, call = s.q.get(timeout=1)
            except queue.Empty:
                if pending and s.state == 'voice' and not s.vad.talking: s.q.put(('more', None, s.call)); continue
                if brain is None and s.state == 'idle':
                    c = s.callbacks.due()
                    if c: brain, open_with = s.ring_back(c)
                continue
            try:
                if kind == 'quit': return
                if kind == 'ringing' and brain is None: brain = s.brain_of(s.cfg, s.log)   # (Claude Code starts meanwhile)
                elif kind == 'start':
                    s.stop.clear(); pending = ''
                    if open_with:
                        s.log('callback answered')
                        with s.lock: s.play.extend([t, a, 0] for t, a in open_with['audio'])
                    else:
                        s.log('call'); s.say(s.cfg.greeting)
                    if brain is None: brain = s.brain_of(s.cfg, s.log)
                elif kind == 'noanswer' and open_with:
                    c = open_with['c']; s.log('callback: no answer')
                    if c['tries'] < 2: s.callbacks.add(5, c['what'], c['tries'] + 1)
                    brain.close(); brain = open_with = None
                elif kind == 'end':
                    s.log('hung up'); open_with = None
                    if brain: brain.close(); brain = None
                elif kind in ('said', 'more') and call == s.call and s.state == 'voice':
                    if kind == 'said':
                        t0 = time.monotonic(); text = s.hear.text(val)
                        s.log('heard (%.1f s of it, %.1f s to read): %s' % (len(val) / 16000, time.monotonic() - t0, text or '-'))
                        if re.search(r'\w', text): pending = (pending + ' ' + text).strip()
                    if not pending: continue
                    if not s.q.empty() or s.vad.talking: continue        # they went on: all of it at once
                    text, pending = pending, ''
                    again, bye = s.turn(brain, text)
                    if again: pending = text
                    if bye and s.state == 'voice' and not s.stop.is_set(): time.sleep(0.4); s.port.command('hangup')
            except Exception as e:
                s.log(traceback.format_exc().rstrip()); s.stop.clear()
                if s.state == 'voice': s.say("I'm sorry, I've lost my connection. Try me again in a moment.")

    def ring_back(s, c):
        """Do what was promised, have the opening words ready, then ring."""
        s.log('callback: %s' % c['what']); brain = None
        try:
            brain = s.brain_of(s.cfg, s.log); audio = []
            s.stop.clear()

            def out(t):
                t = spoken(t)
                if t: audio.append((t, to_ulaw(np.concatenate([s.speaker.say(t), np.zeros(1200, np.float32)]))))
            sp = Speech(out)
            brain.ask('[You are calling them, as you promised at %s. The phone has not rung yet. What you were to do: %s\n'
                      'Do anything that needs doing now, saying nothing while you do. Then write only what you say when they '
                      'pick up, starting with who you are.]' % (c['asked'], c['what']), sp.add, s.stop)
            sp.end()
        except Exception as e:
            s.log(traceback.format_exc().rstrip())
            t = "Hello, it's Claude, calling back as I promised. It was about this: %s. I couldn't look into it, though." % c['what']
            audio = [(t, to_ulaw(s.speaker.say(t)))]
        if s.state != 'idle':                           # (they picked up meanwhile)
            s.callbacks.add(2, c['what'], c['tries'])
            if brain: brain.close()
            return None, None
        if brain is None: brain = s.brain_of(s.cfg, s.log)
        s.port.command('ring 5')
        return brain, {'c': c, 'audio': audio}
