"""GRIDLINE's serial port over Bluetooth, once it is paired with this Pi: the same bytes as on its USB cable.

A port named "bluetooth" is the paired box called GRIDLINE; "bluetooth:AA:BB:CC:DD:EE:FF" is that one.  One named
"gridvoice" is its modem's port alone, from the gridvoice that has the rest of it (gridvoice/modem.py)."""
import array, os, re, select, socket, subprocess, sys

NAME = 'GRIDLINE'
CHANNEL = 5                     # gridline/main/bt.c's SPP_CHANNEL
_MAC = re.compile(r'(?:[0-9A-F]{2}:){5}[0-9A-F]{2}', re.I)


def is_wireless(port): return str(port).lower().split(':', 1)[0] == 'bluetooth'


def paired(run=subprocess.run):
    """-> the address of the paired GRIDLINE, or None."""
    for words in (['devices', 'Paired'], ['paired-devices']):       # (bluez before 5.65 has the second)
        try: r = run(['bluetoothctl'] + words, capture_output=True, text=True, timeout=5)
        except (OSError, subprocess.SubprocessError): return None
        for l in r.stdout.splitlines():
            m = re.match(r'Device (\S+) (.*)', l.strip())
            if m and _MAC.fullmatch(m[1]) and m[2].strip() == NAME: return m[1]
    return None


class WirelessPort:
    """What gridlink and gridvoice use of a pyserial port, on a connected socket."""
    def __init__(s, sock, timeout=0.02, gone='the Bluetooth link went'):
        s.sock = sock; s.timeout = timeout; s.dtr = s.rts = False; s.gone = gone
        sock.settimeout(10)                                         # (a write's)

    @property
    def in_waiting(s):
        import fcntl, termios
        n = array.array('i', [0])
        fcntl.ioctl(s.sock, termios.FIONREAD, n)
        return n[0]

    def read(s, n=1):
        if not select.select([s.sock], [], [], s.timeout)[0]: return b''
        d = s.sock.recv(n)
        if not d: raise OSError(s.gone)
        return d

    def write(s, b):
        s.sock.sendall(b); return len(b)

    def reset_input_buffer(s):
        while select.select([s.sock], [], [], 0)[0]:
            if not s.sock.recv(4096): raise OSError(s.gone)

    def flush(s): pass
    def close(s): s.sock.close()


def open_wireless(port, timeout=0.02, find=paired):
    """-> a WirelessPort.  OSError, with what to do about it, when it can't be had."""
    mac = port.split(':', 1)[1] if ':' in port else find()
    if not mac:
        raise OSError('no GRIDLINE is paired with this Pi: dial *28 on its phone, then pair it with bluetoothctl (README, '
                      '"Without the cable")')
    if not _MAC.fullmatch(mac): raise OSError('%r is not a Bluetooth address' % mac)
    if not hasattr(socket, 'AF_BLUETOOTH') or not hasattr(socket, 'BTPROTO_RFCOMM'):
        raise OSError('this Python (%s) has no Bluetooth: use the system\'s /usr/bin/python3 for the venv' % sys.executable)
    k = socket.socket(socket.AF_BLUETOOTH, socket.SOCK_STREAM, socket.BTPROTO_RFCOMM)
    try:
        k.settimeout(12); k.connect((mac, CHANNEL))
    except OSError as e:
        k.close()
        raise OSError('GRIDLINE (%s) doesn\'t answer over Bluetooth: %s' % (mac, e.strerror or e)) from None
    return WirelessPort(k, timeout)


def modem_path(): return os.path.expanduser('~/.cache/gridlink/gridline-modem.sock')


def open_shared(path=None, timeout=0.02):
    """-> a WirelessPort on the modem's port a running gridvoice shares."""
    k = socket.socket(socket.AF_UNIX, socket.SOCK_STREAM)
    try: k.connect(path or modem_path())
    except OSError as e:
        k.close()
        raise OSError('gridvoice isn\'t running, or is older than this: %s' % (e.strerror or e)) from None
    return WirelessPort(k, timeout, 'gridvoice has no modem for us: GRIDLINE is away, its firmware is older, or another gridlink has it')
