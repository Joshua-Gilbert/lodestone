"""The call desk: when Claude rings the phone, and why.  Calls asked for (now or later), alarms on the bench's
instruments, the rules about ringing, and the calls nobody answered.  Claude keeps it, on the phone or from Claude Code
(the phone_ tools below); it is all in one file, so a restart forgets nothing.

It only decides when the bell rings: an alarm asks its instrument one query, through gridlink's gpib_measure, and
nothing here can change a setting on the bench."""
import json, os, re, threading, time, traceback
from gridlink import mcp

AGAIN = 5 * 60                  # s between tries at a call nobody answers
TRIES = 3
MOST_CALLS, MOST_ALARMS = 20, 20
BLIND = 5 * 60                  # s an alarm may go without a reading before we say so
NUMBER = re.compile(r'(?:[-+]|(?<![\w.]))(?:\d+\.?\d*|\.\d+)(?:[eE][-+]?\d+)?')      # (not the 3478 of HP3478A)
RULES = {'quiet_from': '22:00', 'quiet_to': '08:00', 'per_hour': 4, 'rings': 5, 'alarms_ring_in_quiet_hours': False}


def sock_path(): return os.path.expanduser('~/.cache/gridlink/gridvoice.sock')


def clock(t, now=None):
    """A time as it would be said: 3:05 PM, tomorrow at 8:00 AM, Friday at 9:00 AM."""
    a, b = time.localtime(t), time.localtime(now or time.time())
    hm = time.strftime('%-I:%M %p', a)
    days = round((time.mktime(a[:3] + (12, 0, 0, 0, 0, -1)) - time.mktime(b[:3] + (12, 0, 0, 0, 0, -1))) / 86400)
    return hm if not days else ('tomorrow at ' if days == 1 else 'yesterday at ' if days == -1 else time.strftime('%A at ', a)) + hm


def span(s):
    s = int(round(s))
    if s % 3600 == 0: return '%d hour%s' % (s // 3600, '' if s == 3600 else 's')
    if s % 60 == 0: return '%d minute%s' % (s // 60, '' if s == 60 else 's')
    return '%d second%s' % (s, '' if s == 1 else 's')


def hhmm(v):
    m = re.fullmatch(r'\s*(\d{1,2}):(\d\d)\s*', v) if isinstance(v, str) else None
    if not m or int(m[1]) > 23 or int(m[2]) > 59: raise ValueError('a time must be like 22:00 (24-hour)')
    return '%02d:%s' % (int(m[1]), m[2])


def number(a, k, lo, hi, default=None):
    v = a.get(k, default)
    if v is None: return None
    if isinstance(v, bool) or not isinstance(v, (int, float)) or not lo <= v <= hi: raise ValueError('%s must be a number from %g to %g' % (k, lo, hi))
    return v


def words(a, k, most, need=True):
    v = a.get(k)
    if v is None and not need: return ''
    if not isinstance(v, str) or (need and not v.strip()): raise ValueError('%s is required' % k)
    v = ' '.join(v.split())
    if len(v) > most: raise ValueError('%s is longer than %d characters' % (k, most))
    return v


class Desk:
    def __init__(s, path, measure, log=print, now=time.time):
        """measure(address, command) -> (text, failed)"""
        s.path, s.measure, s.log, s.now = path, measure, log, now
        s.mu = threading.RLock(); s.stop = threading.Event()
        d = {}
        try:
            with open(path) as f: d = json.load(f)
        except FileNotFoundError: pass
        except (OSError, ValueError) as e:
            log('%s: %s; starting afresh, and it is kept as %s.bad' % (path, e, os.path.basename(path)))
            try: os.replace(path, path + '.bad')
            except OSError: pass
        s.rules = dict(RULES, **{k: v for k, v in d.get('rules', {}).items() if k in RULES})
        s.calls, s.alarms, s.missed, s.rang = (d.get(k, []) for k in ('calls', 'alarms', 'missed', 'rang'))
        s.next = d.get('next', 1)
        for a in s.alarms: a['due'] = 0

    def save(s):
        os.makedirs(os.path.dirname(s.path), exist_ok=True)
        with open(s.path + '.tmp', 'w') as f:
            json.dump({'rules': s.rules, 'calls': s.calls, 'alarms': s.alarms, 'missed': s.missed, 'rang': s.rang, 'next': s.next}, f, indent=1)
        os.replace(s.path + '.tmp', s.path)

    # ---- the rules --------------------------------------------------------------------------------------------
    def quiet_till(s, t):
        """When quiet hours that t falls in end, or None."""
        a, b = s.rules['quiet_from'], s.rules['quiet_to']
        if a == b: return None
        l = time.localtime(t); n = time.strftime('%H:%M', l)
        if not (a <= n < b if a < b else n >= a or n < b): return None
        e = time.mktime(l[:3] + (int(b[:2]), int(b[3:]), 0, 0, 0, -1))
        return e if e > t else time.mktime((l[0], l[1], l[2] + 1, int(b[:2]), int(b[3:]), 0, 0, 0, -1))

    def when(s, c):
        """When a call may ring: its time, or later by the rules."""
        t = max(c['at'], s.now())
        if not c['urgent']:
            q = s.quiet_till(t)
            if q: t = q
        most = s.rules['per_hour'] * (2 if c['urgent'] else 1)      # (an urgent one is let past, not without end)
        recent = sorted(r for r in s.rang if r > t - 3600)
        if len(recent) >= most: t = max(t, recent[-most] + 3600)
        return t

    # ---- calls -----------------------------------------------------------------------------------------------
    def add(s, message, at=None, urgent=False, why='asked', background='', tries=0):
        with s.mu:
            if len(s.calls) >= MOST_CALLS: raise ValueError('there are already %d calls waiting: cancel one first' % MOST_CALLS)
            c = {'id': s.next, 'at': at or s.now(), 'message': message, 'background': background, 'urgent': bool(urgent),
                 'why': why, 'asked': s.now(), 'tries': tries}
            s.next += 1; s.calls.append(c); s.save()
            return c

    def due(s):
        """The next call to make now, taken off the list (.again or .answered follows)."""
        with s.mu:
            ready = [c for c in s.calls if s.when(c) <= s.now()]
            if not ready: return None
            c = min(ready, key=lambda c: (not c['urgent'], c['at']))
            s.calls.remove(c); s.save()
            return c

    def put_back(s, c, wait):
        with s.mu: c['at'] = s.now() + wait; s.calls.append(c); s.save()

    def ringing(s, c):
        with s.mu: s.rang = [r for r in s.rang if r > s.now() - 3600] + [s.now()]; s.save()

    def unanswered(s, c, opening):
        """-> True when that was the last try"""
        with s.mu:
            c['tries'] += 1; c['opening'] = opening; c['rang'] = s.now()
            if c['tries'] < TRIES: s.put_back(c, AGAIN); return False
            s.missed = (s.missed + [c])[-10:]; s.save(); return True

    def take_missed(s):
        with s.mu:
            m = s.missed
            if m: s.missed = []; s.save()
            return m

    # ---- alarms ----------------------------------------------------------------------------------------------
    def read(s, a):
        """-> (the number, the reply)"""
        out, bad = s.measure(a['address'], a['command'])
        out = ' '.join(out.split())
        if bad: raise ValueError(out or 'no reply')
        n = NUMBER.search(out)
        if not n: raise ValueError('no number in the reply "%s"' % out[:60])
        return float(n.group()), out

    @staticmethod
    def beyond(a, v): return (a['below'] is not None and v < a['below']) or (a['above'] is not None and v > a['above'])

    @staticmethod
    def limits(a):
        w = [('below %g' % a['below']) if a['below'] is not None else '', ('above %g' % a['above']) if a['above'] is not None else '']
        return ' or '.join(filter(None, w))

    def look(s, a):
        """One reading.  Two in a row beyond the limits ring; three back inside arm it again."""
        t = s.now()
        try: v, out = s.read(a)
        except Exception as e:
            a['error'] = str(e)[:200]
            if a.get('last') and not a.get('blind') and t - a['last_at'] > BLIND:
                a['blind'] = True
                s.add('The alarm "%s" has gone blind: no reading from address %d for %s (%s).' % (
                    a['name'], a['address'], span(t - a['last_at'] - (t - a['last_at']) % 60), a['error']), urgent=a['urgent'], why='alarm')
            return
        a['error'] = None; a['blind'] = False; a['last'] = out[:80]; a['last_at'] = t
        if s.beyond(a, v):
            a['back'] = 0; a['bad'] = a.get('bad', 0) + 1
            if a['bad'] >= 2 and not a['tripped']:
                a['tripped'] = True; s.log('alarm "%s": %s' % (a['name'], out))
                s.add('The alarm "%s" went off at %s: the reading is %s, and they wanted to know if it went %s. %s' % (
                    a['name'], clock(t), out, s.limits(a), a['say']), urgent=a['urgent'] or s.rules['alarms_ring_in_quiet_hours'],
                    why='alarm', background='GPIB address %d, query %s, checked every %s' % (a['address'], a['command'], span(a['every'])))
        else:
            a['bad'] = 0; a['back'] = a.get('back', 0) + 1
            if a['tripped'] and a['back'] >= 3: a['tripped'] = False; s.log('alarm "%s": back in range, %s' % (a['name'], out))

    def watch(s):
        """The alarms' thread."""
        while not s.stop.wait(1):
            for a in list(s.alarms):
                if a['due'] > s.now(): continue
                try:
                    was = (a['tripped'], a.get('blind'), a.get('error'))
                    s.look(a)
                    a['due'] = s.now() + a['every']
                    with s.mu:
                        if (a['tripped'], a.get('blind'), a.get('error')) != was: s.save()
                except Exception: s.log(traceback.format_exc().rstrip()); a['due'] = s.now() + a['every']

    # ---- the tools -------------------------------------------------------------------------------------------
    def call(s, tool, a):
        """For mcp.ToolServer and the phone's own Claude -> (content, failed)"""
        if tool in ('ask_bench', 'phone_reply'):
            try: return [mcp.text(s.t_bench(tool, a))], False
            except ValueError as e: return [mcp.text(str(e))], True
        f = {'phone_call': s.t_call, 'phone_alarm': s.t_alarm, 'phone_rules': s.t_rules, 'phone_list': s.t_list,
             'phone_cancel': s.t_cancel}.get(tool)
        if not f: return [mcp.text('no tool %s' % tool)], True
        try: return [mcp.text(f(a))], False
        except ValueError as e: return [mcp.text(str(e))], True

    link = None                     # the session at the bench (bench.Link), when the phone may pass work to it

    def t_bench(s, tool, a):
        if s.link is None: raise ValueError('The phone is not linked to the session at the bench ([voice] bench).')
        if tool == 'ask_bench': return s.link.ask(words(a, 'request', 2000))
        return s.link.reply(int(number(a, 'request', 1, 1e9, 0)), words(a, 'words', 2000), a.get('more_to_come') is True)

    def said_when(s, c):
        t = s.when(c); late = t > max(c['at'], s.now()) + 1
        r = 'now' if t <= s.now() + 1 else clock(t, s.now())
        return r + (' (held back by the rules: %s)' % ('quiet hours' if not c['urgent'] and s.quiet_till(max(c['at'], s.now())) else 'calls an hour') if late else '')

    def t_call(s, a):
        minutes = number(a, 'in_minutes', 0, 7 * 1440, 0)
        c = s.add(words(a, 'message', 1000), s.now() + 60 * minutes, a.get('urgent') is True, 'asked', words(a, 'background', 4000, False))
        return 'Call %d is set. It will ring %s.' % (c['id'], s.said_when(c))

    def t_alarm(s, a):
        name = words(a, 'name', 60); below, above = number(a, 'below', -1e12, 1e12), number(a, 'above', -1e12, 1e12)
        if below is None and above is None: raise ValueError('give below, above, or both')
        if below is not None and above is not None and below >= above: raise ValueError('below must be under above: it rings outside the two')
        w = {'name': name, 'address': int(number(a, 'address', 0, 30, None) if a.get('address') is not None else -1), 'command': words(a, 'command', 200),
             'below': below, 'above': above, 'every': int(number(a, 'every_seconds', 5, 86400, 60)), 'urgent': a.get('urgent') is True,
             'say': words(a, 'say', 500, False), 'tripped': False, 'error': None, 'due': 0}
        if w['address'] < 0: raise ValueError('address is required')
        v, out = s.read(w)                              # (it has to work now)
        w['last'], w['last_at'], w['due'] = out[:80], s.now(), s.now() + w['every']
        with s.mu:
            old = [x for x in s.alarms if x['name'].lower() == name.lower()]
            if not old and len(s.alarms) >= MOST_ALARMS: raise ValueError('there are already %d alarms: cancel one first' % MOST_ALARMS)
            s.alarms = [x for x in s.alarms if x not in old] + [w]; s.save()
        return 'Alarm "%s" is %s: it asks address %d %s every %s and rings if the reading goes %s%s. It reads %s now%s.' % (
            name, 'changed' if old else 'set', w['address'], w['command'], span(w['every']), s.limits(w),
            ', in quiet hours too' if w['urgent'] or s.rules['alarms_ring_in_quiet_hours'] else ', but waits out quiet hours',
            out, ', which is already beyond that, so it will ring' if s.beyond(w, v) else '')

    def t_rules(s, a):
        new = {}
        for k in ('quiet_from', 'quiet_to'):
            if a.get(k) is not None: new[k] = hhmm(a[k])
        for k, lo, hi in (('per_hour', 1, 30), ('rings', 1, 20)):
            if a.get(k) is not None: new[k] = int(number(a, k, lo, hi))
        k = 'alarms_ring_in_quiet_hours'
        if a.get(k) is not None:
            if not isinstance(a[k], bool): raise ValueError('%s must be true or false' % k)
            new[k] = a[k]
        with s.mu: s.rules.update(new); s.save()
        return ('Changed. ' if new else '') + s.told_rules()

    def told_rules(s):
        r = s.rules
        return 'Quiet hours: %s. At most %d calls an hour (twice that for urgent ones), %d rings each. Alarms %s in quiet hours.' % (
            'none' if r['quiet_from'] == r['quiet_to'] else '%s to %s' % (r['quiet_from'], r['quiet_to']), r['per_hour'], r['rings'],
            'ring' if r['alarms_ring_in_quiet_hours'] else 'ring only if marked urgent')

    def t_list(s, a):
        with s.mu:
            o = [s.told_rules()]
            for c in sorted(s.calls, key=s.when):
                o.append('Call %d, %s%s: %s' % (c['id'], s.said_when(c), ', urgent' if c['urgent'] else '', c['message']))
            for w in s.alarms:
                o.append('Alarm "%s": address %d, %s, every %s, rings %s%s. %s' % (
                    w['name'], w['address'], w['command'], span(w['every']), s.limits(w), ', urgent' if w['urgent'] else '',
                    'It can\'t get a reading: %s' % w['error'] if w['error'] else 'Last reading %s at %s%s' % (
                        w['last'], clock(w['last_at'], s.now()), '; it has gone off, and arms again once back in range' if w['tripped'] else '')))
            for c in s.missed: o.append('Not answered at %s: %s' % (clock(c['rang'], s.now()), c['message']))
            if len(o) == 1: o.append('No calls waiting and no alarms.')
            return '\n'.join(o)

    def t_cancel(s, a):
        what = words(a, 'what', 60).strip('"').lower()
        with s.mu:
            for l, name in ((s.calls, lambda c: str(c['id'])), (s.alarms, lambda w: w['name'].lower())):
                for x in l:
                    if name(x) == what:
                        l.remove(x); s.save()
                        return 'Cancelled %s.' % ('call %d: %s' % (x['id'], x['message']) if 'id' in x else 'the alarm "%s"' % x['name'])
        raise ValueError('nothing called "%s". %s' % (what, s.t_list({})))


OK = {'readOnlyHint': False, 'destructiveHint': False}
TOOLS = [
    {'name': 'phone_call', 'title': 'Phone: ring the user', 'description': (
        "Ring the telephone on the user's workbench and speak to them when they pick up; they can talk back. Use it when they "
        "asked to be called (\"ring me when this is done\"), not to report what they are here to read. It rings a real bell. A "
        "Claude on the telephone takes the call: it knows only `message` and `background`, so put in them what the user will "
        "want to know and ask about (what was done, the results, what is needed from them)."),
     'inputSchema': {'type': 'object', 'required': ['message'], 'properties': {
         'message': {'type': 'string', 'maxLength': 1000, 'description': 'What to tell them, or to look into first and then tell them.'},
         'background': {'type': 'string', 'maxLength': 4000, 'description': 'What to know for their questions.'},
         'in_minutes': {'type': 'number', 'minimum': 0, 'maximum': 10080, 'description': 'When (default: now).'},
         'urgent': {'type': 'boolean', 'description': 'Ring in quiet hours too: only if the user said so.'}}},
     'annotations': dict(OK, title='Phone: ring the user')},
    {'name': 'phone_alarm', 'title': 'Phone: ring if a reading goes out of range', 'description': (
        "Watch a measuring instrument and ring the user when its reading goes below or above a limit (twice in a row, once each "
        "time it happens). It asks one query (READ?, FREQ?) at an address gpib_measure may use, takes the first number of the "
        "reply, and changes nothing on the instrument. It takes a reading before it is set and tells you: check that the "
        "limit is in the reply's own units (V, not mV). The same name again changes that alarm. Tell the user what you set."),
     'inputSchema': {'type': 'object', 'required': ['name', 'address', 'command'], 'properties': {
         'name': {'type': 'string', 'maxLength': 60, 'description': 'Short, as they would say it: "five volt rail".'},
         'address': {'type': 'integer', 'minimum': 0, 'maximum': 30}, 'command': {'type': 'string', 'maxLength': 200},
         'below': {'type': 'number'}, 'above': {'type': 'number'},
         'every_seconds': {'type': 'integer', 'minimum': 5, 'maximum': 86400, 'description': 'Default 60.'},
         'say': {'type': 'string', 'maxLength': 500, 'description': 'Anything to add when it goes off.'},
         'urgent': {'type': 'boolean', 'description': 'Ring in quiet hours too: only if the user said so.'}}},
     'annotations': dict(OK, title='Phone: ring if a reading goes out of range')},
    {'name': 'phone_rules', 'title': 'Phone: when it may ring', 'description': (
        'The rules for ringing: quiet hours (24-hour times; the same twice means none), calls an hour, rings before giving up, '
        'and whether every alarm may ring in quiet hours. Give only what changes; nothing just tells them.'),
     'inputSchema': {'type': 'object', 'properties': {
         'quiet_from': {'type': 'string', 'description': 'e.g. 22:00'}, 'quiet_to': {'type': 'string', 'description': 'e.g. 08:00'},
         'per_hour': {'type': 'integer', 'minimum': 1, 'maximum': 30}, 'rings': {'type': 'integer', 'minimum': 1, 'maximum': 20},
         'alarms_ring_in_quiet_hours': {'type': 'boolean'}}},
     'annotations': dict(OK, title='Phone: when it may ring')},
    {'name': 'phone_list', 'title': 'Phone: calls and alarms', 'description': 'The rules, the calls waiting, the alarms with their last readings, and calls not answered.',
     'inputSchema': {'type': 'object', 'properties': {}}, 'annotations': dict(mcp.LOOK, title='Phone: calls and alarms')},
    {'name': 'phone_cancel', 'title': 'Phone: cancel a call or an alarm', 'description': "Cancel a waiting call (its number) or an alarm (its name), as phone_list gives them.",
     'inputSchema': {'type': 'object', 'required': ['what'], 'properties': {'what': {'type': 'string', 'maxLength': 60}}},
     'annotations': dict(OK, title='Phone: cancel a call or an alarm')},
]
