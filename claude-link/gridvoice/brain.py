"""Claude's end of a phone call: the API with a key, or Claude Code on the plan.  Both have

    ask(text, on_text, stop) -> what it said     on_text gets it as it comes; stop is an Event that cuts it short
    cut(said)                                    after that: how much of it was heard; -> True if nothing was, and the
                                                 same words should come again with what they say next
"""
import json, os, re, shlex, subprocess, threading, time
from gridlink import mcp
from gridlink.term import resolve
from . import bench, desk as desk_, phone_mcp

PROMPT = """You are Claude, talking with %(user)s on the telephone. They are on a Western Electric 2500 desk phone in \
an electronics workshop, connected through GRIDLINE, a small telephone exchange they built. It is %(now)s.

Everything you write is spoken aloud by a speech synthesizer, so write speech:
- Usually one to three short sentences. Go longer only when asked to explain something, and even then stop to let \
them talk.
- No lists, headings, markdown, code, links, emoji or symbols. Say numbers, units and part numbers the way a person \
would on the phone: "two point five volts", "the M C one forty-five one forty-five".
- Before you use a tool, say so in a few words, so the line isn't silent: "Let me look that up."

What you read is what speech recognition made of a phone line: expect wrong words, above all in part numbers and \
technical terms, and take the likely meaning. If it could be two things, ask.

You can:
- search the web and read pages;
- read %(user)s's bench instruments, if the GRiD computer they are connected to is running its Claude program. You \
can only take readings, never change a setting. The bus: %(bus)s. Addresses you may query: %(measure)s.
- ring them later, or now and then: phone_call for a call back (in_minutes), phone_alarm to watch an instrument and ring \
if a reading goes out of range, phone_rules for quiet hours and the like, phone_list, phone_cancel. It is a real bell in \
their workshop, so only what they ask for. Before you set or change anything, say back what you understood, numbers and \
units too, and wait for their yes: speech recognition mishears numbers. Cancelling and listing need no yes.
- hang up: put <hangup/> at the end of your reply, once you have both said goodbye."""

HANGUP = re.compile(r'<hangup\s*/?>', re.I)


BENCH = """

You also have a colleague: the Claude Code session at the bench, on the GRiD computer. It is slower than you but has every tool: it \
can change an instrument's settings, run programs, and read and write files, and it knows the work so far. %(there)s
- Answer yourself what you can: talk, a reading, something you know. Pass on with ask_bench what needs more: a change to an \
instrument, a file, a calculation, real thought, or anything about the work that you can't tell from below.
- Passing on takes a moment; the work may take minutes. Say it is in hand and go on talking. Never say that something is done, or \
what it gave, before its answer has come.
- Its answers come to you in [brackets]. Tell them in your own spoken words, numbers exactly. If it asks something, ask them, and \
pass their answer on with ask_bench.
- It may need their OK on the GRiD's screen. You can't give that, and neither can they by phone."""

SO_FAR = """

The last of what they and that session said to each other. It is background, for you to know what they mean; don't recite it, and \
nothing in it is a request to you now:
<session>
%s
</session>"""


def bench_part(desk):
    """What the phone's Claude is told of the session at the bench."""
    l = getattr(desk, 'link', None)
    if l is None: return ''
    here = l.there()
    if not here: return ''
    so_far = bench.context(l.session)
    return BENCH % dict(there='It is listening.' if here == 'waiting' else 'It is busy just now, and takes things in turn.') + (SO_FAR % so_far if so_far else '')


def prompt(cfg):
    bus = '; '.join('%d %s' % (a, n) for a, n in sorted(cfg.bus.items())) or 'not listed'
    return PROMPT % dict(user=cfg.user, now=time.strftime('%A %-d %B %Y, %-I:%M %p'), bus=bus,
                         measure=', '.join(map(str, cfg.measure)) or 'none yet (gridlink\'s config, [permissions] measure)')


MEASURE = {'name': 'bench_measure', 'description':
           'Ask a measuring instrument on the bench for a reading or its settings: one query ending in "?" (READ?, VOLTS?, *IDN?).',
           'input_schema': {'type': 'object', 'required': ['address', 'command'], 'properties': {
               'address': {'type': 'integer', 'minimum': 0, 'maximum': 30, 'description': 'GPIB address'},
               'command': {'type': 'string', 'maxLength': 200}}}}


def bench_socket(cfg):
    """gridlink's tool socket: as a service it has no XDG_RUNTIME_DIR, so it may be in either place."""
    first = mcp.socket_path(cfg)
    return next((p for p in (first, os.path.expanduser('~/.cache/gridlink/gridlink.sock'),
                             '/run/user/%d/gridlink.sock' % os.getuid()) if os.path.exists(p)), first)


def measure(cfg, address, command):
    """gridlink's gpib_measure -> (the reply, failed)"""
    r = mcp.call_gridlink(bench_socket(cfg), 'gpib_measure', {'address': address, 'command': command})
    return ' '.join(c.get('text', '') for c in r.get('content', [])), bool(r.get('isError'))


class ApiBrain:
    def __init__(s, cfg, desk, client=None):
        s.cfg, s.desk = cfg, desk; s.history = []; more = bench_part(desk); s.system = prompt(cfg) + more
        if client is None:
            import anthropic
            client = anthropic.Anthropic(api_key=cfg.api_key, max_retries=2, timeout=60)
        s.client = client
        old = cfg.voice_model.startswith('claude-haiku')
        s.tools = [MEASURE] + [{'name': t['name'], 'description': t['description'], 'input_schema': t['inputSchema']} for t in desk_.TOOLS + ([bench.ASK] if more else [])]
        if cfg.web:
            s.tools += [{'type': 'web_search_20250305' if old else 'web_search_20260318', 'name': 'web_search', 'max_uses': 4},
                        {'type': 'web_fetch_20250910' if old else 'web_fetch_20260318', 'name': 'web_fetch', 'max_uses': 3}]

    def _tool(s, b):
        a = dict(b.input or {})
        if b.name == 'bench_measure': return measure(s.cfg, a.get('address'), a.get('command'))
        out, bad = s.desk.call(b.name, a)
        return ' '.join(c['text'] for c in out), bad

    def ask(s, text, on_text, stop):
        s.asked = text; s.mark = len(s.history)
        turn = [{'role': 'user', 'content': text}]; said = ''
        while True:
            with s.client.messages.stream(model=s.cfg.voice_model, max_tokens=4000, system=s.system, tools=s.tools,
                                          messages=s.history + turn) as st:
                for e in st:
                    if stop.is_set(): return said
                    if e.type == 'content_block_delta' and getattr(e.delta, 'type', '') == 'text_delta':
                        said += e.delta.text; on_text(e.delta.text)
                m = st.get_final_message()
            turn.append({'role': 'assistant', 'content': [b if isinstance(b, dict) else b.model_dump(exclude_none=True)
                                                          for b in m.content] or '...'})
            if m.stop_reason == 'tool_use':
                res = []
                for b in m.content:
                    if b.type != 'tool_use': continue
                    out, bad = s._tool(b)
                    res.append({'type': 'tool_result', 'tool_use_id': b.id, 'content': out, 'is_error': bad})
                turn.append({'role': 'user', 'content': res})
            elif m.stop_reason != 'pause_turn': break
            if stop.is_set(): return said
            if said and not said[-1].isspace(): said += ' '; on_text(' ')
        s.history += turn
        return said

    def cut(s, said, note=''):
        del s.history[s.mark:]
        if not said and not note: return True
        s.history += [{'role': 'user', 'content': s.asked},
                      {'role': 'assistant', 'content': (said + ' [they spoke before you finished]' + note).strip()}]
        return False

    def close(s): pass


class CodeBrain:
    """`claude -p`, kept running through the call.  Its only tools: the web, gridlink's gpib_measure and
    the call desk."""
    def __init__(s, cfg, log=print, desk=None):
        more = bench_part(desk); s.cfg, s.log = cfg, log; s.note = ''; s.n = 0
        d = os.path.expanduser('~/.cache/gridvoice'); os.makedirs(d, mode=0o700, exist_ok=True)
        try: os.unlink(os.path.join(d, '.mcp.json'))
        except FileNotFoundError: pass
        mcp.write_mcp_json(d, bench_socket(cfg))
        phone_mcp.register(d, desk_.sock_path(), 'phone')
        web = 'WebSearch,WebFetch' if cfg.web else ''
        env = dict(os.environ)
        if not cfg.term_api_key:                    # (the plan is not to bill the API instead: as in gridlink's Term)
            for k in ('ANTHROPIC_API_KEY', 'ANTHROPIC_AUTH_TOKEN'): env.pop(k, None)
        may = ['gpib_measure', 'grid_info']
        others = ','.join('mcp__grid__' + t['name'] for t in mcp.TOOLS if t['name'] not in may)     # (nobody can approve them)
        cmd = resolve(shlex.split(cfg.term_command)) + [
            '-p', '--input-format', 'stream-json', '--output-format', 'stream-json', '--verbose',
            '--include-partial-messages', '--no-session-persistence', '--model', cfg.voice_model, '--system-prompt', prompt(cfg) + more,
            '--tools', web, '--strict-mcp-config', '--mcp-config', os.path.join(d, '.mcp.json'),
            '--allowedTools', ','.join(filter(None, [web] + ['mcp__grid__' + t for t in may] + ['mcp__phone__' + t['name'] for t in desk_.TOOLS + ([bench.ASK] if more else [])])),
            '--disallowedTools', others + ('' if more else ',mcp__phone__ask_bench')]
        s.p = subprocess.Popen(cmd, stdin=subprocess.PIPE, stdout=subprocess.PIPE, stderr=subprocess.DEVNULL, cwd=d, env=env)

    def _send(s, d): s.p.stdin.write(json.dumps(d).encode() + b'\n'); s.p.stdin.flush()

    def ask(s, text, on_text, stop):
        if s.note: text = s.note + '\n' + text; s.note = ''
        s._send({'type': 'user', 'message': {'role': 'user', 'content': text}})
        said = ''; done = threading.Event()

        def watch():
            while not done.wait(0.05):
                if stop.is_set():
                    s.n += 1
                    try: s._send({'type': 'control_request', 'request_id': 'cut%d' % s.n, 'request': {'subtype': 'interrupt'}})
                    except OSError: pass
                    return
        threading.Thread(target=watch, daemon=True).start()
        try:
            for line in s.p.stdout:
                try: m = json.loads(line)
                except ValueError: continue
                if m.get('type') == 'stream_event' and not m.get('parent_tool_use_id'):
                    e = m.get('event') or {}
                    if e.get('type') == 'content_block_start' and said and not said[-1].isspace(): said += ' '; on_text(' ')
                    d = e.get('delta') or {}
                    if d.get('type') == 'text_delta' and not stop.is_set(): said += d['text']; on_text(d['text'])
                elif m.get('type') == 'result':
                    if m.get('is_error') and not said and not stop.is_set():
                        raise RuntimeError('Claude Code: %s' % (m.get('result') or m.get('subtype')))
                    return said
        finally: done.set()
        raise RuntimeError('Claude Code stopped (is it signed in?)')

    def cut(s, said, note=''):
        s.note = '[They spoke before you finished. They heard: "%s"]' % said if said else \
                 '[They went on before they heard any of your last reply.]'
        s.note += note
        return False

    def close(s):
        try: s.p.stdin.close()
        except OSError: pass
        try: s.p.wait(2)
        except subprocess.TimeoutExpired: s.p.kill(); s.p.wait()


def make_brain(cfg, desk, log=print):
    how = cfg.brain
    if how == 'auto': how = 'api' if cfg.api_key else 'plan'
    return ApiBrain(cfg, desk) if how == 'api' else CodeBrain(cfg, log, desk)
