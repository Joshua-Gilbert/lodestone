"""The line between the phone's Claude and the Claude Code session at the bench.

The phone's Claude is quick but can only look; the session has the tools and knows what has been going on.  So the phone
hands work over (ask_bench) and goes on talking, and the answer (phone_reply) is spoken when it comes.  The session
waits with `python -m gridvoice --listen` in the background: that ends, and so wakes it, when there is something for it.
Nothing is typed into the session's terminal: a permission question may be up there, and a call must not answer it.
"""
import collections, glob, json, os, select, socket, sys, threading, time

BUSY = 1800             # s after the listener last left with something: still at work on it, most likely
MOST = 6000             # letters of the session, or of a call, that go across


def sock_path(): return os.path.expanduser('~/.cache/gridlink/gridvoice-bench.sock')


class Link:
    """gridvoice's end."""
    def __init__(s, path=None, log=print, now=time.time):
        s.path, s.log, s.now = path or sock_path(), log, now
        s.mu = threading.Condition()
        s.out = collections.deque()             # for the session: [{'id', 'kind', ...}]
        s.open = {}                             # asked and not answered: id -> what
        s.news = collections.deque()            # its answers, not spoken yet
        s.said = []                             # this call: (who, words)
        s.on_call = False; s.n = 0; s.session = None; s.left = None; s.waiting = None; s.sock = None

    # ---- the phone's side ------------------------------------------------------------------------------------
    def there(s):
        """'waiting', 'busy' or None: nobody."""
        with s.mu:
            if s.waiting: return 'waiting'
            return 'busy' if s.left is not None and s.now() - s.left < BUSY else None

    def begin(s):
        with s.mu: s.said = []; s.on_call = True

    def heard(s, who, words):
        with s.mu:
            if words.strip(): s.said.append((who, ' '.join(words.split())))

    def end(s):
        """The call is over: the session gets what was said."""
        with s.mu:
            said, s.said, s.on_call = s.said, [], False
            if any(w == 'user' for w, t in said) and (s.waiting or s.left is not None):
                s._put({'kind': 'ended', 'said': tail(said)})

    def ask(s, want):
        here = s.there()
        if not here:
            raise ValueError('The session at the bench is not listening, so nothing was passed on. Tell them: Claude Code on the '
                             'GRiD has to be running, and asked to listen for the phone.')
        with s.mu:
            s.n += 1; n = s.n; s.open[n] = want
            words = [t for w, t in s.said if w == 'user'][-6:]
            s._put({'kind': 'ask', 'id': n, 'want': want, 'words': words})
        s.log('to the bench (%d): %s' % (n, want))
        return ('Passed on, as request %d%s. Its answer will come to you by itself, as a message in [brackets]: do not wait for it or '
                'guess it. Tell them it is in hand, and go on talking.' % (n, '' if here == 'waiting' else '; it is busy, so it will start on it after that'))

    def _put(s, m): s.out.append(m); s.mu.notify_all()

    # ---- the session's side ----------------------------------------------------------------------------------
    def reply(s, n, words, more):
        with s.mu:
            if n not in s.open: raise ValueError('no open request %d%s' % (n, ' (open: %s)' % ', '.join(map(str, s.open)) if s.open else ''))
            want = s.open[n] if more else s.open.pop(n)
            s.news.append({'id': n, 'want': want, 'words': words, 'more': more})
            live = s.on_call
        s.log('from the bench (%d%s): %s' % (n, ', more to come' if more else '', words))
        return 'It will be spoken in a moment.' if live else (
            'They have hung up: it will be told at the next call. If they asked to be rung with it, use phone_call.')

    def start(s):
        os.makedirs(os.path.dirname(s.path), mode=0o700, exist_ok=True)
        try: os.unlink(s.path)
        except FileNotFoundError: pass
        s.sock = socket.socket(socket.AF_UNIX, socket.SOCK_STREAM)
        old = os.umask(0o077)
        try: s.sock.bind(s.path)
        finally: os.umask(old)
        s.sock.listen(4)
        threading.Thread(target=s._accept, daemon=True).start()
        return s

    def stop(s):
        if s.sock:
            try: s.sock.shutdown(socket.SHUT_RDWR)
            except OSError: pass
            s.sock.close()
        with s.mu: s.waiting = None; s.mu.notify_all()

    def _accept(s):
        while True:
            try: c, _ = s.sock.accept()
            except OSError: return
            threading.Thread(target=s._serve, args=(c,), daemon=True).start()

    def _serve(s, c):
        me = object()
        with c:
            try:
                c.settimeout(5); hello = json.loads(c.makefile('rb').readline(4096))
                session = str(hello.get('session') or '')
                with s.mu:
                    s.waiting = me; s.session = session; s.mu.notify_all()          # (the newest one has it)
                    while not s.out:
                        s.mu.wait(0.5)
                        if s.waiting is not me: c.sendall(b'{"other": true}\n'); return
                        if select.select([c], [], [], 0)[0]: s.waiting = None; s.left = None; return      # (it was stopped)
                    if s.waiting is not me: c.sendall(b'{"other": true}\n'); return
                    c.sendall(json.dumps({'for': list(s.out)}).encode() + b'\n')
                    s.out.clear(); s.waiting = None; s.left = s.now()
            except (OSError, ValueError, AttributeError) as e:
                s.log('the bench\'s listener: %r' % e)
                with s.mu:
                    if s.waiting is me: s.waiting = None


def tail(said, most=MOST):
    """The last of a conversation, whole lines, as text."""
    out = []; n = 0
    for who, t in reversed(said):
        l = '%s: %s' % ({'user': 'They', 'claude': 'Claude'}[who], t if len(t) <= 1500 else t[:1500] + ' ...')
        n += len(l)
        if out and n > most: break
        out.append(l)
    return '\n'.join(reversed(out))


def context(session, root='~/.claude/projects', most=MOST):
    """What was said lately in the session, from its transcript: typed and answered, without tools or thinking."""
    if not session or not session.replace('-', '').isalnum(): return ''
    f = glob.glob(os.path.join(os.path.expanduser(root), '*', session + '.jsonl'))
    if not f: return ''
    said = []
    try:
        with open(f[0], 'rb') as h:
            h.seek(0, 2); at = max(0, h.tell() - 4000000); h.seek(at)
            lines = h.read().split(b'\n')[1 if at else 0:]
    except OSError: return ''
    for l in lines:
        try: d = json.loads(l)
        except ValueError: continue
        if not isinstance(d, dict) or d.get('isMeta') or d.get('isSidechain'): continue
        k = (d.get('message') or {}).get('content') if isinstance(d.get('message'), dict) else None
        if d.get('type') == 'user' and isinstance(k, str) and (d.get('origin') or {'kind': 'human'}).get('kind') == 'human': said.append(('user', k))
        elif d.get('type') == 'assistant' and isinstance(k, list):
            t = ' '.join(b.get('text', '') for b in k if isinstance(b, dict) and b.get('type') == 'text')
            if t.strip(): said.append(('claude', t))
    return tail([(w, ' '.join(t.split())) for w, t in said], most)


def told(m):
    """One message, as the session reads it."""
    if m['kind'] == 'ended':
        return ('THE CALL IS OVER. For your information, nothing to do unless it says so. What was said (speech recognition, so expect wrong '
                'words):\n%s' % m['said'])
    return ('REQUEST %d FROM THE PHONE, passed on by the Claude that is talking with the user there.\nIt understood: %s\nTheir own last words, as '
            'speech recognition had them:\n%s\nIf the two don\'t agree, or a number is in doubt, ask rather than act. The rules for the instruments and the '
            'permission questions on the screen hold as always.\nAnswer with phone_reply, request %d: a few sentences to be spoken, no markdown. '
            'If it will take long, or needs their OK on the GRiD\'s screen, say that first with more_to_come.' % (
                m['id'], m['want'], '\n'.join('  "%s"' % w for w in m['words']) or '  (none)', m['id']))


def listen(path=None, out=print):
    """Till there is something for the session.  -> exit code"""
    first = True
    while True:
        try:
            with socket.socket(socket.AF_UNIX, socket.SOCK_STREAM) as c:
                c.connect(path or sock_path()); first = False
                c.sendall(json.dumps({'session': os.environ.get('CLAUDE_CODE_SESSION_ID', '')}).encode() + b'\n')
                l = c.makefile('rb').readline()
            if l:
                d = json.loads(l)
                if d.get('other'): out('Another session listens for the phone now: this one has stopped.'); return 0
                out('\n\n'.join(told(m) for m in d['for']) + '\n\n(Then run this listener again in the background, to hear the next.)'); return 0
        except (OSError, ValueError):
            if first: out('gridvoice is not running on this Pi, or is too old for this.'); return 1
        time.sleep(2)                           # (gridvoice is being restarted)


COMMAND = 'cd %s && %s -m gridvoice --listen'
def command(): return COMMAND % (os.path.dirname(os.path.dirname(os.path.abspath(__file__))), sys.executable)


REPLY = {'name': 'phone_reply', 'title': 'Phone: answer a request from the phone', 'description': (
    'Answer a request that came from the phone (the listener printed it, with its number). It is spoken to the user by the Claude on the '
    'telephone, which goes on talking meanwhile: plain sentences, the result first, numbers with their units.'),
    'inputSchema': {'type': 'object', 'required': ['request', 'words'], 'properties': {
        'request': {'type': 'integer', 'minimum': 1}, 'words': {'type': 'string', 'maxLength': 2000},
        'more_to_come': {'type': 'boolean', 'description': 'This is only progress, or a question: the request stays open.'}}},
    'annotations': {'readOnlyHint': False, 'destructiveHint': False, 'title': 'Phone: answer a request from the phone'}}

ASK = {'name': 'ask_bench', 'title': 'Pass work to the session at the bench', 'description': (
    'Hand something to the Claude Code session at the bench, which has all the tools, the files and the history. It returns at once; the '
    'answer comes later as a message. For an instrument\'s setting, first say back the instrument, output, value and limit, and get their yes.'),
    'inputSchema': {'type': 'object', 'required': ['request'], 'properties': {
        'request': {'type': 'string', 'maxLength': 2000, 'description': 'What they want, complete in itself, numbers and units as they confirmed them.'}}},
    'annotations': {'readOnlyHint': False, 'destructiveHint': False, 'title': 'Pass work to the session at the bench'}}
