"""Settings for gridlink: a TOML file plus command-line overrides."""
import os, shlex, sys
try:
    import tomllib
except ImportError:                     # Python < 3.11
    tomllib = None

PATHS = ['~/.config/gridlink/config.toml', '/etc/gridlink/config.toml']

# The author's bench (see the GPIB driver notes); edit [bus] in the config file.
DEFAULT_BUS = {
    1: 'Tek 4662 pen plotter (HP-GL, through its Nano; grid_plotter)', 2: 'Tek 11403 digitizing scope',
    3: 'Tek 7854 oscilloscope', 5: 'Tek AFG5101 arbitrary function generator', 6: 'Tek FG5010 function generator',
    11: 'Tek SI5020 switch', 13: 'Tek PS5004 power supply', 16: 'Tek DM5120 DMM',
    17: 'HP 4275A multi-frequency LCR meter',
    18: 'HP 8753D network analyzer', 19: 'HP 8753D, its second address (reserved: not another instrument)',
    28: 'Tek DM5010 DMM', 29: 'Tek DC5009 counter',
    30: 'Tek PS5010 power supply',
}

MODELS = {'opus': 'claude-opus-5-5', 'sonnet': 'claude-sonnet-5-5', 'haiku': 'claude-haiku-4-5',
          'fable': 'claude-fable-5-1'}
# $ per million tokens: input, output (cache reads/writes are derived)
PRICES = {'claude-fable-5-1': (10, 50), 'claude-opus-5-5': (4, 20), 'claude-sonnet-5-5': (2, 10),
          'claude-haiku-4-5': (1, 5)}
CACHE_READ = {'claude-fable-5-1': 0.025, 'claude-opus-5-5': 0.05}


GPIB_ADDR = (0, 30)
BAUDS = (50, 4000000)


def int_in(name, v, lo, hi, exclude=(), what=None):
    """v, if it is a whole number from lo to hi (not a bool, nor one of `exclude`); else SystemExit naming the
    setting (`name`: '[section] key' or '--option'), so a bad value says where it is, not a traceback."""
    if isinstance(v, int) and not isinstance(v, bool) and lo <= v <= hi and v not in exclude: return v
    raise SystemExit('%s must be %s, not %r' % (name, what or 'a whole number from %d to %d' % (lo, hi), v))


class Config:
    def __init__(s):
        s.bridge = 'pico'                   # pico (the GPIB-Pico2 bridge) or ar488 (the Nano)
        s.port = 'auto'; s.baud = 115200; s.address = 7
        s.baud_set = False                      # (the config file gave one: serial/modem's own default otherwise)
        s.model = 'claude-opus-5-5'; s.max_tokens = 32000; s.web = True
        s.compact_at = 300000
        s.set_clock = True; s.mode = 'ask'
        s.auto_mode = []                        # tools Claude Code's own mode decides on (no forced prompt)
        s.measure = []                          # GPIB addresses gpib_measure may query without asking
        s.plotter = 1                           # GPIB address of the 4662's HP-GL Nano (grid_plotter)
        s.workdir = os.path.expanduser('~/gridlink/work')
        s.memory_dir = os.path.expanduser('~/gridlink/memories')
        s.sessions_dir = os.path.expanduser('~/gridlink/sessions')
        s.bash_timeout = 180
        s.bus = dict(DEFAULT_BUS)
        s.api_key = None; s.user = 'the user'
        s.extra_prompt = ''
        s.app = 'auto'                          # chat, term, or auto (chat when there is a key)
        s.term_command = 'claude'               # Term: the program in the pty
        s.term_dir = os.path.expanduser('~/grid')
        s.term_socket = None                    # MCP bridge socket (default $XDG_RUNTIME_DIR/gridlink.sock)
        s.term_api_key = False                  # pass ANTHROPIC_API_KEY on to Claude Code (normally not)
        # CLAUDE /W: Firefox as text (gridfox) in the pty, on gridlink's own
        # Python (the venv: wcwidth is there, through pyte)
        s.web_command = '%s -m gridfox' % shlex.quote(sys.executable)
        s.web_dir = os.path.expanduser('~/.cache/gridfox')   # where it runs (not ~/grid)
        s.source = None
        s.warnings = []                         # what main() logs at the start (a key file not there...)

    def load(s, path=None):
        cands = [path] if path else PATHS
        for p in cands:
            p = os.path.expanduser(p)
            if p and os.path.exists(p):
                if tomllib is None: raise SystemExit('Python 3.11+ is needed to read %s' % p)
                with open(p, 'rb') as f: d = tomllib.load(f)
                s.apply(d); s.source = p
                break
        return s

    def apply(s, d):
        b = d.get('bridge', {}); c = d.get('claude', {}); g = d.get('grid', {}); pm = d.get('permissions', {})
        s.bridge = str(b.get('kind', s.bridge)).lower()
        if s.bridge not in ('pico', 'ar488', 'serial', 'modem', 'gridline'):
            raise SystemExit('[bridge] kind must be pico, ar488, serial, modem or gridline, not %r' % b.get('kind'))
        s.baud_set = 'baud' in b
        s.port = b.get('port', s.port)
        s.baud = int_in('[bridge] baud', b.get('baud', s.baud), *BAUDS)
        s.address = int_in('[bridge] address', b.get('address', s.address), *GPIB_ADDR, exclude=(21,),
                           what='a GPIB address (0-30), not 21 (the GRiD)')
        s.model = MODELS.get(c.get('model', ''), c.get('model', s.model))
        s.max_tokens = int_in('[claude] max_tokens', c.get('max_tokens', s.max_tokens), 1, 1000000)
        s.web = bool(c.get('web', s.web))
        s.compact_at = int_in('[claude] compact_at', c.get('compact_at', s.compact_at), 1000, 100000000)
        s.extra_prompt = c.get('extra_prompt', s.extra_prompt)
        key = c.get('api_key'); keyfile = c.get('api_key_file')
        if key: s.api_key = key
        elif keyfile:
            # A key file that isn't there, or can't be read, is said at the start, not an exit: the shipped
            # config names one, and an install for Term alone never makes it (an exit would crash-loop it).
            # Chat is off then only if ANTHROPIC_API_KEY isn't set either: main() says so
            p = os.path.expanduser(keyfile)
            if not os.path.exists(p):
                s.warnings.append('[claude] api_key_file %s is not there (chat needs it or ANTHROPIC_API_KEY; '
                                  'Term needs no key)' % p)
            else:
                try:
                    mode = os.stat(p).st_mode
                    s.api_key = open(p).read().strip()
                except OSError as e:                # (one the service user can't read, say)
                    s.warnings.append('[claude] api_key_file %s cannot be read (%s): chat needs it or '
                                      'ANTHROPIC_API_KEY' % (p, e.strerror or e))
                else:
                    if mode & 0o077:
                        s.warnings.append('[claude] api_key_file %s can be read by others (mode %03o): chmod '
                                          '600 it' % (p, mode & 0o777))
        s.set_clock = bool(g.get('set_clock', s.set_clock)); s.user = g.get('user', s.user)
        s.app = str(g.get('app', s.app)).lower()
        t = d.get('term', {})
        s.term_command = t.get('command', s.term_command)
        if 'dir' in t: s.term_dir = os.path.expanduser(t['dir'])
        if 'socket' in t: s.term_socket = t['socket']
        s.term_api_key = bool(t.get('keep_api_key', s.term_api_key))
        w = d.get('web', {})
        s.web_command = w.get('command', s.web_command)
        if 'dir' in w: s.web_dir = os.path.expanduser(w['dir'])
        for k in ('workdir', 'memory_dir', 'sessions_dir'):
            if k in g: setattr(s, k, os.path.expanduser(g[k]))
        s.bash_timeout = int_in('[grid] bash_timeout', g.get('bash_timeout', s.bash_timeout), 1, 86400)
        s.mode = pm.get('mode', s.mode)
        if 'measure' in pm:
            m = pm['measure']
            what = 'a list of GPIB addresses (0-30)'
            if not isinstance(m, list): raise SystemExit('[permissions] measure must be %s, not %r' % (what, m))
            s.measure = sorted(set(int_in('[permissions] measure', a, *GPIB_ADDR, what=what) for a in m))
        if 'auto_mode' in pm:
            m = pm['auto_mode']; ok = ('gpib_send', 'grid_command', 'grid_change_files', 'grid_type', 'grid_plotter')
            if not isinstance(m, list) or not all(x in ok for x in m):
                raise SystemExit('[permissions] auto_mode must list some of: %s' % ', '.join(ok))
            s.auto_mode = sorted(set(m))
        if 'bus' in d:
            s.bus = {int(k): str(v) for k, v in d['bus'].items()}
        if 'address' in d.get('plotter', {}):
            s.plotter = int_in('[plotter] address', d['plotter']['address'], *GPIB_ADDR, exclude=(21, s.address),
                               what='a GPIB address (0-30), not 21 (the GRiD) or the bridge\'s (%d)' % s.address)

    def env_key(s):
        return bool(os.environ.get('ANTHROPIC_API_KEY'))

    def price(s, model=None):
        return PRICES.get(model or s.model, (4, 20))
