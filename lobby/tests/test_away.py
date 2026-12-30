"""Tests for the lobby server: draws, players whose connection or game is gone, names and chat that are not plain ASCII,
and answering on one address only.

    python lobby/tests/test_away.py <path to mvc2_lobby(.exe)> [port]
"""
import os
import shutil
import socket
import subprocess
import sys
import tempfile
import threading
import time

import test_lobby as L
import wait_up
from test_lobby import Client, check, failures, kv

EXE = sys.argv[1]
PORT = L.PORT = int(sys.argv[2]) if len(sys.argv) > 2 else 7593


def other_address():
    s = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
    try:
        s.connect(('192.0.2.1', 9))                                 # sends nothing: only picks this computer's address
        return s.getsockname()[0]
    except OSError:
        return None
    finally:
        s.close()


def main():
    data = tempfile.mkdtemp(prefix='mvc2lobby_away_')
    with open(os.path.join(data, 'lobby.ini'), 'w') as f:
        f.write('winner_secs=0\nearly_leave_secs=0\nport=%d\nweb_port=%d\n' % (PORT, PORT + 1))
    srv = subprocess.Popen([EXE, '--data', data, '--port', str(PORT)], stdin=subprocess.PIPE, stdout=subprocess.PIPE,
                           stderr=subprocess.STDOUT, encoding='utf-8', errors='replace', bufsize=1,
                           env=dict(os.environ, MVC2_LOBBY_BIND='127.0.0.1'))
    out = []
    threading.Thread(target=lambda: [out.append(l) for l in srv.stdout], daemon=True).start()
    wait_up.line(out, ' on port ')

    def started(*who):
        g = {}
        for w in who:
            g = kv(w.wait('G', timeout=10) or b'')
        for w in who:
            w.send('S', 'match=%s\nstate=running' % g.get('match'))
        time.sleep(0.3)
        return g

    def over(p, g, t=5):
        return kv(p.wait('X', lambda z: kv(z).get('match') == g.get('match'), timeout=t) or b'')

    def result(g, w, *who):
        for c in who:
            c.send('M', 'match=%s\nwinner=%s\nhow=time\nlife1=50\nlife2=50' % (g.get('match'), w))
        return over(who[0], g)
    try:
        print('one address')
        ip = other_address()
        if ip and not ip.startswith('127.'):
            try:
                socket.create_connection((ip, PORT), timeout=2).close()
                there = True
            except OSError:
                there = False
            check(not there, 'with MVC2_LOBBY_BIND=127.0.0.1 this computer\'s other address does not answer')

        print('letters')
        a = Client('Jos\u00e9')
        w = kv(a.wait('W'))
        check(w.get('name') == 'Jos\u00e9', 'a name with an accent arrives as it is')
        a.send('C', '\u30ab\u30d7\u30b3\u30f3 \u00fc'.encode() + b' \xff\xc3( ok')
        c = a.wait('C', lambda p: b'ok' in p)
        try:
            t = kv(c or b'').get('text')
            t = t if isinstance(t, str) else (t or b'').decode()
        except UnicodeDecodeError:
            t = None
        check(t == '\u30ab\u30d7\u30b3\u30f3 \u00fc ( ok', 'chat keeps other alphabets, and drops bytes that are no letters')
        a.send('C', ('\u30ab' * 200).encode())
        c = a.wait('C', lambda p: '\u30ab\u30ab\u30ab\u30ab\u30ab\u30ab'.encode() in p)
        try:
            (c or b'\xff').decode('utf-8')
            whole = True
        except UnicodeDecodeError:
            whole = False
        check(whole, 'a long line is cut between two letters')

        print('draws')
        b, z = Client('Ben'), Client('Zed')
        b.wait('W'), z.wait('W')
        a.send('R'); time.sleep(0.2); b.send('R'); time.sleep(0.2); z.send('R')
        g = started(a, b)
        r = result(g, 0, a, b)
        check(r.get('result') == 'draw' and r.get('winner') == '0' and r.get('how') == 'time', 'both games say nobody won: a draw')
        g = started(a, b)
        check((g.get('p1'), g.get('p2')) == ('Jos\u00e9', 'Ben'), 'the same two play again, before the next in line')
        b.send('M', 'match=%s\nwinner=x' % g.get('match'))
        r = result(g, 0, a, b)
        check(r.get('result') == 'draw', 'a winner that is no number is not taken for a draw')
        g = started(z, a)
        check((g.get('p1'), g.get('p2')) == ('Zed', 'Jos\u00e9'), 'after a second draw both go to the back of the line')
        r = result(g, 1, z, a)
        check(r.get('result') == 'ok' and r.get('winner') == '1', 'a win counts as before')
        g = started(z, b)
        r = result(g, 1, z, b)
        z.send('U'); time.sleep(0.3)
        a.send('R'); time.sleep(0.2); b.send('R')
        for k in range(3):
            g = started(a, b)
            r = result(g, 0, a, b)
        for q in (a, b):
            q.drain()
        check(r.get('result') == 'draw' and a.wait('G', timeout=2) is None, 'after a third draw in a row they get in line themselves')

        print('games that lose each other')
        a.send('R'); time.sleep(0.2); b.send('R')
        g = started(a, b)
        a.send('S', 'match=%s\nnet=lost' % g.get('match'))
        r = over(a, g, 12)
        check(r.get('result') == 'void-connection' and r.get('winner') == '0', 'with both players here it does not count')
        g2 = started(a, b)
        check(sorted((g2.get('p1'), g2.get('p2'))) == ['Ben', 'Jos\u00e9'], 'and they play again')
        b.s.shutdown(2); time.sleep(0.4)                            # Ben is gone, but the place is kept
        a.send('S', 'match=%s\nnet=lost' % g2.get('match'))
        r = over(a, g2, 5)
        check(r.get('result') == 'forfeit' and r.get('winner') == ('1' if g2.get('p1') == 'Jos\u00e9' else '2'),
              'one whose connection is gone too has lost, without a minute of waiting')

        print('someone away in line')
        a.send('U'); time.sleep(0.2)
        v, w, x = Client('Vic'), Client('Wes'), Client('Xia')
        v.wait('W'), w.wait('W'), x.wait('W')
        v.send('R'); time.sleep(0.2); w.send('R')
        g = started(v, w)
        x.send('R'); time.sleep(0.2); z.send('R'); time.sleep(0.2)  # Xia is next, then Zed
        x.s.shutdown(2); time.sleep(0.4)
        z.drain()
        result(g, 1, v, w)
        g = kv(z.wait('G', timeout=5) or b'')
        check((g.get('p1'), g.get('p2')) == ('Vic', 'Zed'), 'they are passed over for the next match')
        z.s.shutdown(2)                                             # and Zed goes before the fight, and does not come back
        r = over(v, g, 25)
        check(r.get('result') == 'void-left-early', 'someone gone before the fight does not hold the other one up')
        for c in (a, v, w):
            c.close()
        time.sleep(0.3)
    finally:
        try:
            srv.stdin.write('quit\n'); srv.stdin.flush(); srv.wait(timeout=5)
        except Exception:
            srv.kill()
        shutil.rmtree(data, ignore_errors=True)
    print('\n%d failed' % len(failures) if failures else '\nall passed')
    if failures:
        sys.stdout.buffer.write(''.join(out).encode('utf-8'))
    sys.exit(1 if failures else 0)


main()
