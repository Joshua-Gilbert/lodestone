"""GRIDLINE's modem, for gridlink, while gridvoice has the port: `gridlink --bridge gridline --port gridvoice` connects
here, and its bytes go to and from the box in the voice link's 'M' frames.  With nobody connected, 300 is busy."""
import os, socket, threading
from gridlink.wireless import modem_path
from .port import MOST


class Modem:
    """One gridlink at a time.  Connecting to it means the box is there: whenever it goes, so does the connection, and
    gridlink sets the modem up afresh when it connects again."""
    def __init__(s, port, log=print, path=None):
        s.port, s.log, s.path = port, log, path or modem_path()
        s.c = None; s.lock = threading.Lock(); port.modem = s

    def start(s):
        os.makedirs(os.path.dirname(s.path), mode=0o700, exist_ok=True)
        try: os.unlink(s.path)
        except FileNotFoundError: pass
        s.sock = socket.socket(socket.AF_UNIX, socket.SOCK_STREAM)
        old = os.umask(0o077)
        try: s.sock.bind(s.path)
        finally: os.umask(old)
        s.sock.listen(2)
        threading.Thread(target=s._accept, daemon=True, name='modem').start()
        return s

    def _accept(s):
        while True:
            try: c, _ = s.sock.accept()
            except OSError: return
            with s.lock:
                ok = s.c is None and s.port.up and s.port.has_modem
                if ok: c.settimeout(5); s.c = c
            if ok: threading.Thread(target=s._serve, args=(c,), daemon=True).start()
            else: c.close()

    def _serve(s, c):
        s.log('gridlink has the modem: 300 answers')
        try:
            while True:
                try: d = c.recv(MOST)
                except TimeoutError: continue
                if not d: break
                s.port.send('M', d)
        except OSError: pass
        try: s.port.up and s.port.command('nomodem')
        except OSError: pass                    # (the port's own thread says so)
        with s.lock: s.c = None
        c.close()
        s.log('gridlink left the modem: 300 is busy')

    def heard(s, d):                            # from the box, on the port's thread
        c = s.c
        try: c and c.sendall(d)
        except OSError: s.reset()

    def reset(s):                               # the box went, or started again
        c = s.c
        try: c and c.shutdown(socket.SHUT_RDWR)
        except OSError: pass
