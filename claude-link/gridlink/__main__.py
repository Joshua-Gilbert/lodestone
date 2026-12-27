"""gridlink: Claude for GRiD, Pi side.

    python3 -m gridlink                      serve the GRiD through the GPIB bridge (Pico 2, or the AR488)
    python3 -m gridlink --console            talk to Claude in this terminal (no GRiD)
    python3 -m gridlink --save-bridge        also store the bridge settings in its EEPROM

The GRiD picks chat (CLAUDE, gridlink's own agent on an API key) or Term
(CLAUDE /T: the real Claude Code on this Pi, on your Claude subscription).
"""
import argparse, collections, logging, os, signal, sys, threading, time
from . import glp, __version__
from .config import BAUDS, GPIB_ADDR, Config, MODELS, int_in
from .link import AR488Serial, DebugTrace, serve
from .pico import PicoBridge
from .serline import SerialLink, ModemLink, GridlineLink
from .router import build_link

GLYPHS = glp.GLYPH_TEXT


def grid_text_to_ansi(data):
    out = []
    for b in data:
        if b == glp.T_NL: out.append('\n')
        elif b == glp.T_INV_ON: out.append('\x1b[7m')
        elif b == glp.T_INV_OFF: out.append('\x1b[27m')
        elif b == glp.T_UL_ON: out.append('\x1b[4m')
        elif b == glp.T_UL_OFF: out.append('\x1b[24m')
        elif b in GLYPHS: out.append(GLYPHS[b])
        elif 32 <= b < 127: out.append(chr(b))
    return ''.join(out)


class ConsoleTransport:
    frame_limit = glp.PATCHED_FRAME_MAX; version = 'console (no GRiD)'; patched = False


class ConsoleLink:
    """Stands in for the GRiD: prints what the GRiD would show, reads prompts
    from the keyboard.  GRiD tools answer "no GRiD connected"."""
    def __init__(s):
        s.S = None; s.t = ConsoleTransport(); s.stats = collections.Counter()
        s.ready = threading.Event(); s.lock = threading.Lock()

    def send(s, t, body=b''):
        with s.lock:
            if t == glp.P_TEXT:
                sys.stdout.write(grid_text_to_ansi(body)); sys.stdout.flush()
            elif t == glp.P_STATUS:
                if body: sys.stdout.write('\x1b[2m[%s]\x1b[0m\n' % body.decode('latin1')); sys.stdout.flush()
            elif t == glp.P_TITLE:
                sys.stdout.write('\x1b]0;%s\x07' % grid_text_to_ansi(body))
            elif t == glp.P_REQUEST:
                s.S.grid.on_reply(bytes([body[0], 0xF6]))
            elif t == glp.P_ASK:
                aid, kind = body[0], body[1]
                q, d, a = (body[2:].split(b'\0') + [b'', b'', b''])[:3]
                print('\n\x1b[7m %s \x1b[0m' % grid_text_to_ansi(q))
                if d: print('   ' + grid_text_to_ansi(d).replace('\n', '\n   '))
                opts = '[y]es  [a] %s  [n]o: ' % grid_text_to_ansi(a) if kind == 1 else '[y]es  [n]o: '
                ans = (input(opts).strip().lower() or 'n')[:1]
                s.S.on_message(glp.G_EVENT, bytes([glp.EV_ANSWER, aid, ord(ans)]))
            elif t == glp.P_READY:
                s.ready.set()
            elif t == glp.P_CLEAR:
                sys.stdout.write('\x1b[2J\x1b[H')
    send_first = send


def console(cfg, client, log):
    from .agent import Session
    link = ConsoleLink()
    S = Session(cfg, client, log=log); S.attach(link); link.S = S
    from .grid import DOS_ERRORS
    DOS_ERRORS[0xF6] = 'no GRiD connected (console mode)'
    threading.Thread(target=S.run, daemon=True).start()
    hello = bytes([1, 0, 0, 4, 80, 20]) + b'os=console on the Pi\ncwd=A:\\\n'
    S.on_message(glp.G_HELLO, hello)
    while True:
        link.ready.wait(); link.ready.clear()
        try:
            line = input('\n\x1b[1m>\x1b[0m ')
        except (EOFError, KeyboardInterrupt):
            print(); return
        if line.strip() in ('/exit', '/quit'): return
        S.on_message(glp.G_PROMPT, line.encode('cp437', 'replace'))
        # Ctrl-C while Claude works = Esc on the GRiD
        try:
            while not link.ready.wait(0.2): pass
            link.ready.set()
        except KeyboardInterrupt:
            S.on_message(glp.G_EVENT, bytes([glp.EV_INTERRUPT]))


def main(argv=None):
    ap = argparse.ArgumentParser(prog='gridlink', description='Claude for GRiD - Pi side')
    ap.add_argument('--config', help='TOML settings file')
    ap.add_argument('--port'); ap.add_argument('--baud', type=int); ap.add_argument('--address', type=int)
    ap.add_argument('--bridge', choices=['pico', 'ar488', 'serial', 'modem', 'gridline'],
                    help='which bridge (default: pico); serial, modem or gridline: SERLINK.COM on the GRiD, no GPIB')
    ap.add_argument('--model', help='opus, sonnet, haiku, fable or a model id')
    ap.add_argument('--mode', choices=['ask', 'edits', 'auto'])
    ap.add_argument('--console', action='store_true', help='chat in this terminal, no GRiD')
    ap.add_argument('--app', choices=['auto', 'chat', 'term'], help='what a GRiD gets when CLAUDE has no /T or /C')
    ap.add_argument('--term-command', help='Term: the program to run (default: claude)')
    ap.add_argument('--save-bridge', action='store_true', help='store bridge settings in its EEPROM')
    ap.add_argument('-v', '--verbose', action='store_true')
    ap.add_argument('--version', action='version', version='gridlink ' + __version__)
    a = ap.parse_args(argv)

    cfg = Config().load(a.config)
    if a.port: cfg.port = a.port
    if a.baud is not None: cfg.baud = int_in('--baud', a.baud, *BAUDS)    # (0 was taken for "not given")
    if a.address is not None:
        cfg.address = int_in('--address', a.address, *GPIB_ADDR, exclude=(21,),
                             what='a GPIB address (0-30), not 21 (the GRiD)')
    if a.bridge: cfg.bridge = a.bridge
    if a.model: cfg.model = MODELS.get(a.model, a.model)
    if a.mode: cfg.mode = a.mode
    if a.app: cfg.app = a.app
    if a.term_command: cfg.term_command = a.term_command

    logging.basicConfig(level=logging.DEBUG if a.verbose else logging.INFO,
                        format='%(asctime)s %(message)s', datefmt='%H:%M:%S')
    log = logging.getLogger('gridlink').info
    log('gridlink %s' % __version__)
    for w in cfg.warnings: log(w)

    key = cfg.api_key or os.environ.get('ANTHROPIC_API_KEY')

    def make_client():
        import anthropic
        return anthropic.Anthropic(api_key=key, max_retries=3)

    if a.console:
        if not key:
            sys.exit('No API key: set ANTHROPIC_API_KEY or api_key_file in the config (%s).'
                     % (cfg.source or '~/.config/gridlink/config.toml'))
        return console(cfg, make_client(), log)

    if cfg.bridge == 'serial':              # a null-modem cable to the GRiD's COM2 (SERLINK /P:2)
        port = cfg.port if cfg.port != 'auto' else '/dev/ttyUSB0'
        baud = a.baud if a.baud is not None else (cfg.baud if cfg.baud_set else 19200)
        t = SerialLink(port, baud, log=log)
        how = 'a serial line on %s at %d baud' % (port, baud)
    elif cfg.bridge == 'modem':             # a USB modem the GRiD dials (SERLINK /D:)
        port = cfg.port if cfg.port != 'auto' else '/dev/ttyACM0'
        t = ModemLink(port, a.baud if a.baud is not None else (cfg.baud if cfg.baud_set else 115200), log=log)
        how = 'a modem on %s' % port
    elif cfg.bridge == 'gridline':          # GRIDLINE, the phone line and its modem (SERLINK /D:300 /B:300)
        port = cfg.port if cfg.port != 'auto' else '/dev/ttyUSB0'
        t = GridlineLink(port, a.baud if a.baud is not None else (cfg.baud if cfg.baud_set else 115200), log=log)
        how = 'GRIDLINE on %s' % port
    elif cfg.bridge == 'ar488':
        port = cfg.port if cfg.port != 'auto' else '/dev/ttyUSB0'
        t = AR488Serial(port, cfg.baud, cfg.address, log=log)
        how = 'the AR488 Nano on %s at %d baud' % (port, cfg.baud)
    else:
        t = PicoBridge(cfg.port, cfg.address, log=log)
        how = 'the GPIB-Pico2 bridge on %s' % ('any Pico port' if cfg.port in ('auto', 'pico') else cfg.port)
    log('bridge = %s: %s (%s)' % (cfg.bridge, how, cfg.source or 'no config file: the defaults'))
    t.open()
    t.configure()
    if a.save_bridge:
        t.save(); log('bridge settings saved in its EEPROM')
    def make_agent(port):
        if not key: return None
        from .agent import Session
        S = Session(cfg, make_client(), log=log)
        S.attach(port)
        threading.Thread(target=S.run, daemon=True, name='agent').start()
        return S
    R, link = build_link(cfg, t, make_agent, log)
    if a.verbose:                       # every frame, ring and bridge event as a debug line
        link.trace = link.trace_sink = DebugTrace(logging.getLogger('gridlink').debug)
        if getattr(t, 'proto', None) is not None: t.proto.trace = link.trace
    if key:             # import it now: in the link thread it could outlast the GRiD's wait
        threading.Thread(target=lambda: __import__('anthropic'), daemon=True).start()
    stop = threading.Event()
    signal.signal(signal.SIGTERM, lambda *x: stop.set())
    log('waiting for the GRiD (run CLAUDE, CLAUDE /T for Claude Code, or CLAUDE /W for Firefox, on it)%s'
        % ('' if key else '; no API key, so chat is off'))
    try:
        serve(t, link, stop)
    except KeyboardInterrupt:
        pass
    if R.term is not None: R.term.stop()
    if R.web is not None: R.web.stop()
    log('stopped')


if __name__ == '__main__':
    main()
