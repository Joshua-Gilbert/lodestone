"""The phone_ tools for Claude Code: a stdio MCP server that passes them to a running gridvoice (desk.py)."""
import json, os, socket, sys
from gridlink import mcp
from . import bench, desk

LAUNCH = 'import sys; sys.path.insert(0, %r); from gridvoice.phone_mcp import main; main()'      # (isolated: see mcp.LAUNCH)
AWAY = 'gridvoice is not running on this Pi, so nothing can ring the phone (python -m gridvoice, or its service).'


def ask(tool, args, sock=None):
    try:
        with socket.socket(socket.AF_UNIX, socket.SOCK_STREAM) as c:
            c.connect(sock or os.environ.get('GRIDVOICE_SOCKET') or desk.sock_path())
            c.sendall(json.dumps({'tool': tool, 'arguments': args}).encode() + b'\n')
            return json.loads(c.makefile('rb').readline())
    except (OSError, ValueError): return {'content': [mcp.text(AWAY)], 'isError': True}


def tools():
    """The session's, or (GRIDVOICE_SIDE=phone) those of the Claude on the telephone."""
    return desk.TOOLS + [bench.ASK if os.environ.get('GRIDVOICE_SIDE') == 'phone' else bench.REPLY]


def entry(sock, side=None):
    pkg = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
    return {'type': 'stdio', 'command': sys.executable, 'args': ['-I', '-c', LAUNCH % pkg], 'env': dict({'GRIDVOICE_SOCKET': sock}, **({'GRIDVOICE_SIDE': side} if side else {}))}


def register(directory, sock, side=None):
    """In Claude Code's project file, beside gridlink's own server.  -> True if it changed"""
    p = os.path.join(directory, '.mcp.json')
    try:
        with open(p) as f: d = json.load(f)
    except FileNotFoundError: d = {}
    if not isinstance(d, dict) or not isinstance(d.setdefault('mcpServers', {}), dict): raise ValueError('%s is not what Claude Code writes' % p)
    if d['mcpServers'].get('phone') == entry(sock, side): return False
    d['mcpServers']['phone'] = entry(sock, side)
    os.makedirs(directory, exist_ok=True)
    with open(p + '.tmp', 'w') as f: json.dump(d, f, indent=2); f.write('\n')
    os.replace(p + '.tmp', p)
    return True


def handle(m):
    mid, method, p = m.get('id'), m.get('method'), m.get('params') or {}
    if mid is None: return None
    if method == 'initialize':
        v = p.get('protocolVersion')
        r = {'protocolVersion': v if v in mcp.PROTOCOLS else mcp.PROTOCOL, 'capabilities': {'tools': {}},
             'serverInfo': {'name': 'gridvoice', 'version': '1.0'},
             'instructions': "The telephone on the user's workbench: ring them, and set alarms on the instruments that do." + (
                 '' if os.environ.get('GRIDVOICE_SIDE') == 'phone' else ' The user can also pass you work from the phone: when they want that, run `%s` '
                 'in the background. It ends when something has come, and prints it with what to do; then run it again.' % bench.command())}
    elif method == 'ping': r = {}
    elif method == 'tools/list': r = {'tools': tools()}
    elif method == 'tools/call':
        if p.get('name') not in [t['name'] for t in tools()]: return mcp.rpc_error(mid, -32602, 'no tool %s' % p.get('name'))
        r = ask(p['name'], p.get('arguments') or {})
    else: return mcp.rpc_error(mid, -32601, 'no method %s' % method)
    return {'jsonrpc': '2.0', 'id': mid, 'result': r}


def main():
    for line in sys.stdin.buffer:
        if not line.strip(): continue
        try: m = json.loads(line); r = handle(m) if isinstance(m, dict) else mcp.rpc_error(None, -32600, 'invalid request')
        except (ValueError, RecursionError): r = mcp.rpc_error(None, -32700, 'parse error')
        except Exception as e: r = mcp.rpc_error(m.get('id'), -32603, 'internal error: %s' % e)
        if r is not None: sys.stdout.write(json.dumps(r) + '\n'); sys.stdout.flush()
