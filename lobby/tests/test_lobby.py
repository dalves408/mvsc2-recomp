"""Scripted tests for the lobby server (docs/LOBBY.md): fake clients, no game.

    python lobby/tests/test_lobby.py <path to mvc2_lobby(.exe)> [port]

Starts the server with an empty data folder, runs the scenarios against it, and stops it.
"""
import os, queue, shutil, socket, struct, subprocess, sys, tempfile, threading, time, json
import wait_up

EXE = sys.argv[1]
PORT = int(sys.argv[2]) if len(sys.argv) > 2 else 7499
BUILD = 'aa11bb22'
failures = []


def check(cond, what):
    print(('  ok    ' if cond else '  FAIL  ') + what)
    if not cond:
        failures.append(what)


def kv(payload):
    d = {}
    for line in payload.decode('utf-8', 'replace').split('\n'):
        if '=' in line:
            k, v = line.split('=', 1)
            d.setdefault(k, v)
    return d


class Client:
    """One fake person: reads in the background, answers pings, keeps every message."""
    n = 0

    def __init__(self, name, build=BUILD, install=None, port=7000, hello=True):
        Client.n += 1
        self.name = name
        self.install = install or ('%032x' % (0xC0FFEE0000 + Client.n))
        self.s = socket.create_connection(('127.0.0.1', PORT))
        self.q = queue.Queue()
        self.closed = False
        threading.Thread(target=self._reader, daemon=True).start()
        if hello:
            self.send('H', 'proto=1\nbuild=%s\nid=%s\nname=%s\nport=%d' % (build, self.install, name, port))

    def send(self, t, payload=b''):
        if isinstance(payload, str):
            payload = payload.encode()
        try:
            self.s.sendall(struct.pack('<I', len(payload) + 1) + t.encode() + payload)
        except OSError:
            pass

    def _reader(self):
        buf = b''
        while True:
            try:
                d = self.s.recv(65536)
            except OSError:
                d = b''
            if not d:
                self.closed = True
                self.q.put(('#', b'closed'))
                return
            buf += d
            while len(buf) >= 5:
                n = struct.unpack('<I', buf[:4])[0]
                if len(buf) < 4 + n:
                    break
                t, p = chr(buf[4]), buf[5:4 + n]
                buf = buf[4 + n:]
                if t == 'P':
                    self.send('P', p)
                    continue
                self.q.put((t, p))

    def wait(self, t, cond=lambda p: True, timeout=5.0):
        """The next message of type t that cond accepts (others of other types are kept aside)."""
        end = time.time() + timeout
        kept = []
        try:
            while True:
                left = end - time.time()
                if left <= 0:
                    return None
                try:
                    mt, p = self.q.get(timeout=left)
                except queue.Empty:
                    return None
                if mt == t and cond(p):
                    return p
                kept.append((mt, p))
        finally:
            for m in kept:
                self.q.put(m)

    def drain(self):
        while not self.q.empty():
            self.q.get()

    def room(self, cond=lambda r: True, timeout=5.0):
        p = self.wait('L', lambda p: cond(kv(p)), timeout)
        return kv(p) if p else None

    def close(self):
        try:
            self.s.close()
        except OSError:
            pass


def inputs(match, first, count, fb=4):
    data = bytes(((first + i) * 7 + j) & 0xFF for i in range(count) for j in range(fb))
    return struct.pack('<IIHH', match, first, count, fb) + data


def main():
    data = tempfile.mkdtemp(prefix='mvc2lobby_')
    with open(os.path.join(data, 'lobby.ini'), 'w') as f:       # the next match at once; leaving early loses too
        f.write('winner_secs=0\nearly_leave_secs=0\nchat_burst=5\nchat_window=5\narcade_rules=2\nport=%d\n' % PORT)
    srv = subprocess.Popen([EXE, '--data', data, '--port', str(PORT)], env=dict(os.environ, MVC2_LOBBY_BIND='127.0.0.1'), stdin=subprocess.PIPE, stdout=subprocess.PIPE,
                           stderr=subprocess.STDOUT, text=True, bufsize=1)
    out = []
    threading.Thread(target=lambda: [out.append(l) for l in srv.stdout], daemon=True).start()

    def cmd(line):
        srv.stdin.write(line + '\n')
        srv.stdin.flush()
        time.sleep(0.3)

    wait_up.line(out, ' on port ')
    try:
        print('joining')
        a, b, c = Client('Ana'), Client('Ben'), Client('Cal')
        wa, wb = kv(a.wait('W')), kv(b.wait('W'))
        check(wa.get('you') == '1' and wb.get('you') == '2', 'people get numbers in the order they join')
        c.wait('W')
        bad = Client('Dee', build='ffff0000')
        e = bad.wait('E')
        check(e is not None and b'different build' in e, 'a different game build is refused')
        bad.close()
        dup = Client('Ana')
        check(kv(dup.wait('W') or b'').get('name') == 'Ana (2)', 'a name already in use gets a number')
        dup.close()

        print('first match')
        a.send('R'); time.sleep(0.1); b.send('R')
        ga, gb = kv(a.wait('G') or b''), kv(b.wait('G') or b'')
        check(ga.get('side') == '1' and ga.get('role') == 'host' and ga.get('port') == '7000', 'the first in line hosts as player 1')
        check(gb.get('side') == '2' and gb.get('role') == 'join' and gb.get('peer') == '127.0.0.1:7000', 'the second joins the host')
        m1 = int(ga['match'])
        vc = kv(c.wait('V') or b'')
        check(vc.get('match') == str(m1) and vc.get('p1') == 'Ana', 'a spectator is told the match starts')
        a.send('S', 'match=%d\nstate=running' % m1); b.send('S', 'match=%d\nstate=running\nping=31' % m1)
        r = c.room(lambda r: r.get('match', '').endswith('running'))
        check(r is not None, 'the match shows as running once both games report it')
        a.send('I', inputs(m1, 0, 60)); a.send('I', inputs(m1, 30, 60))      # overlapping: frames 0-89 once
        got = b''
        while True:
            p = c.wait('I', timeout=1.0)
            if not p:
                break
            got += p
        check(len(got) == 2 * 12 + 60 * 4 + 60 * 4, 'the spectator gets the host\'s inputs as sent')
        b.send('I', inputs(m1, 90, 10))
        check(c.wait('I', timeout=0.5) is None, 'inputs from the player who is not the host are ignored')
        late = Client('Eve')
        late.wait('W')
        lv = late.wait('V')
        li = late.wait('I')
        check(lv is not None and li is not None and struct.unpack('<IIHH', li[:12])[1:3] == (0, 90),
              'someone joining mid-match gets the match from frame 0 to catch up')

        print('results')
        a.send('M', 'match=%d\nwinner=1\ndamage1=120' % m1); b.send('M', 'match=%d\nwinner=1\ndamage1=120' % m1)
        x = kv(c.wait('X') or b'')
        check(x.get('result') == 'ok' and x.get('winner') == '1', 'two agreeing results end the match')
        hist = os.path.join(data, 'history', 'main.jsonl')
        rec = json.loads(open(hist).readline()) if os.path.exists(hist) else {}
        check(rec.get('winner') == 1 and rec.get('p1', {}).get('name') == 'Ana', 'the match is saved in the history file')
        a.drain(); b.drain(); c.drain()

        print('winner stays; a disconnect loses')
        c.send('R')
        gc = kv(c.wait('G') or b'')
        ga = kv(a.wait('G') or b'')
        check(ga.get('side') == '1' and gc.get('side') == '2', 'the winner keeps its side, the next in line takes the other')
        check(b.wait('G', timeout=0.5) is None, 'the loser is not put back in line without Ready')
        m2 = int(ga['match'])
        a.send('S', 'match=%d\nstate=running' % m2); c.send('S', 'match=%d\nstate=running' % m2)     # leaving before the fight counts for nobody

        print('the games\' states against each other, and problems, in the log')
        hsh = lambda f, h: struct.pack('<IIQ', m2, f, h)
        a.send('h', hsh(60, 7)); c.send('h', hsh(60, 7)); b.send('h', hsh(60, 7))
        c.send('h', hsh(120, 9)); a.send('h', hsh(120, 8)); time.sleep(0.3)
        b.send('h', hsh(120, 8))
        a.send('h', hsh(180, 5)); c.send('h', hsh(180, 5)); time.sleep(0.3)
        b.send('h', hsh(180, 4)); b.send('B', 'crash: at x+0x1\r\nfake line'); time.sleep(0.5)
        said = [l for l in out if 'match %d:' % m2 in l or 'PROBLEM' in l]
        check(sum('OUT OF SYNC' in l for l in said) == 2, 'one line for each game that differs')
        check(any('(player 2) differs' in l and 'at frame 120 ' in l for l in said), 'player 2 differs from frame 120, whoever sends first')
        check(any('same as' in l and 'at frame 180' in l for l in said), 'and is the same again at 180')
        check(any('(watching) differs' in l and 'at frame 180 ' in l for l in said), 'a spectator differs from frame 180')
        check(any('crash: at x+0x1' in l for l in said) and not any('fake line' in l for l in out), 'a crash is one line, and only one')
        c.send('Q')
        x = kv(a.wait('X', lambda p: kv(p).get('match') == str(m2)) or b'')
        check(x.get('result') == 'forfeit' and x.get('winner') == '1', 'leaving mid-match loses it')
        c.close()

        print('disagreeing results')
        a.drain(); b.drain()
        b.send('R')
        ga = kv(a.wait('G') or b'')
        m3 = int(ga.get('match', 0))
        a.send('M', 'match=%d\nwinner=1' % m3); b.send('M', 'match=%d\nwinner=2' % m3)
        x = kv(a.wait('X', lambda p: kv(p).get('match') == str(m3)) or b'')
        check(x.get('result') == 'void-disagree', 'disagreeing results void the match')
        a.drain(); b.drain()

        print('win-streak cap')
        cmd('set streak_cap 1')
        a.send('R'); time.sleep(0.15); b.send('R')
        ga = kv(a.wait('G', timeout=10) or b'')
        m4 = int(ga.get('match', 0))
        a.send('M', 'match=%d\nwinner=1' % m4); b.send('M', 'match=%d\nwinner=1' % m4)
        a.wait('X', timeout=10)
        r = a.room(lambda r: r.get('match') == '0' and r.get('line') == '1', timeout=10)
        check(r is not None, 'a winner at the cap goes to the back of the line by itself')
        cmd('set streak_cap 0')
        a.send('U')
        a.drain(); b.drain()

        print('chat')
        late.drain()
        for i in range(6):
            a.send('C', 'hello %d' % i)
        msgs = []
        while True:
            p = late.wait('C', timeout=0.7)
            if not p:
                break
            msgs.append(kv(p))
        check(sum(1 for m in msgs if m.get('name') == 'Ana') == 5, 'chat is limited to 5 messages in 5 seconds')
        cmd('mute 1')
        a.drain()
        time.sleep(5.2)
        a.send('C', 'muted?')
        p = kv(a.wait('C') or b'')
        check(p.get('text') == 'You are muted', 'a muted person\'s chat is not shown')
        cmd('unmute 1')

        print('the line, moderation')
        a.send('R'); time.sleep(0.15); b.send('R')                # a and b play
        a.wait('G'); b.wait('G')
        f1, f2 = Client('Fay'), Client('Gus')
        f1.wait('W'); f2.wait('W')
        f1.send('R'); time.sleep(0.1); f2.send('R')
        time.sleep(0.3)
        nf1, nf2 = None, None
        r = a.room(lambda r: len(r.get('line', '').split()) == 2)
        if r:
            nf1, nf2 = r['line'].split()
        cmd('move %s 1' % nf2)
        r = a.room(lambda r: r.get('line', '').split() == [nf2, nf1])
        check(r is not None, 'a moderator can reorder the line')
        cmd('out %s' % nf1)
        r = a.room(lambda r: r.get('line', '') == nf2)
        check(r is not None, 'a moderator can take someone out of the line')
        cmd('kick %s being rude' % nf2)
        k = f2.wait('K')
        check(k == b'being rude' and f2.wait('#') is not None, 'kick tells them why and disconnects them')
        cmd('ban %s 0 cheating' % nf1)
        f1.wait('K')
        again = Client('Fay', install=f1.install)
        e = again.wait('E')
        check(e is not None and b'banned' in e, 'a banned install is refused')
        cmd('unban %s' % f1.install)
        again2 = Client('Fay', install=f1.install)
        check(again2.wait('W') is not None, 'unbanned, they can join again')
        same = Client('Fay', install=f1.install)
        same.wait('W')
        check(again2.wait('K') is not None, 'the same install connecting again replaces the old connection')

        print('room size, pause')
        cmd('set max_players 2')
        full = Client('Hal')
        e = full.wait('E')
        check(e is not None and b'full' in e, 'a full room refuses new people')
        cmd('set max_players 8')
        cmd('void')
        a.drain(); b.drain()
        cmd('pause')
        a.send('R'); time.sleep(0.15); b.send('R')
        check(a.wait('G', timeout=1.5) is None, 'a paused line starts no match')
        cmd('resume')
        check(a.wait('G') is not None, 'resuming starts the next match')

        print('restarting games')
        mr = int(kv(b.wait('G') or b'').get('match', 0))

        def back(old, token, name):
            n = Client(name, install=old.install, hello=False)
            n.send('H', 'proto=1\nbuild=%s\nid=%s\nname=%s\nport=7000\nresume=%s' % (BUILD, old.install, name, token))
            return n
        check(wa.get('token') and len(wa['token']) == 32 and wa['token'] != wb.get('token'), 'each person gets a resume token')
        a.close(); b.close()                     # both games restart into the match
        time.sleep(0.3)
        a2, b2 = back(a, wa['token'], 'Ana'), back(b, wb['token'], 'Ben')
        w2 = kv(a2.wait('W') or b'')
        b2.wait('W')
        check(w2.get('you') == wa.get('you') and w2.get('name') == 'Ana', 'a restarted game gets its place back')
        a2.send('M', 'match=%d\nwinner=1' % mr); b2.send('M', 'match=%d\nwinner=1' % mr)
        x = kv(a2.wait('X') or b'')
        check(x.get('match') == str(mr) and x.get('result') == 'ok', 'the match carries on after both games restart')
        bogus = Client('Zed', hello=False)        # another install with Ana's token: not Ana
        bogus.send('H', 'proto=1\nbuild=%s\nid=%s\nname=Zed\nport=7000\nresume=%s' % (BUILD, bogus.install, wa['token']))
        wz = kv(bogus.wait('W') or b'')
        check(wz.get('you') and wz.get('you') != wa.get('you') and wz.get('name') == 'Zed', "another install can't take a place with someone's token")
        bogus.send('Q'); bogus.close()
        ivy = Client('Ivy')
        wi = kv(ivy.wait('W') or b'')
        a2.send('R'); time.sleep(0.15); b2.send('R')
        g = kv(a2.wait('G') or b'')
        b2.wait('G')
        mi = int(g.get('match', 0))
        host = a2 if g.get('side') == '1' else b2
        host.send('I', inputs(mi, 0, 100, fb=8))
        time.sleep(0.3)
        ivy.close()                              # the spectator's game restarts to watch
        time.sleep(0.3)
        ivy2 = back(ivy, wi['token'], 'Ivy')
        v = ivy2.wait('V')
        i = ivy2.wait('I')
        check(v is not None and i is not None and struct.unpack('<II', i[4:12][:8]) == (0, 100 | (8 << 16)),
              'a spectator coming back gets the match from its first frame')

        print('UDP: registration, relay')
        check(g.get('auto') == '1' and g.get('unlock') == '1' and g.get('rules') == '2',
              "a match start carries the room's rules (unlock, fight rules, auto)")
        srv_addr = ('127.0.0.1', PORT)
        side_a = g.get('side')
        tok1, tok2 = (wa['token'], wb['token']) if side_a == '1' else (wb['token'], wa['token'])
        u1, u2, ux = (socket.socket(socket.AF_INET, socket.SOCK_DGRAM) for _ in range(3))
        for u in (u1, u2, ux):
            u.bind(('127.0.0.1', 0))
            u.settimeout(2)

        def reg(u, tok, m):
            u.sendto(b'MVP1' + tok.encode() + struct.pack('<I', m), srv_addr)
            try:
                return u.recvfrom(64)[0]
            except OSError:                  # a timeout, or (Windows) a reset after an unanswered packet
                return None

        r1 = reg(u1, tok1, mi)
        check(r1 is not None and r1[:4] == b'MVPE' and r1[4:10] == bytes(6), 'registering is answered; the other player is not known yet')
        r2 = reg(u2, tok2, mi)
        check(r2 is not None and r2[4:8] == socket.inet_aton('127.0.0.1') and struct.unpack('>H', r2[8:10])[0] == u1.getsockname()[1],
              "the second player learns the first one's address")
        r1 = reg(u1, tok1, mi)
        check(r1 is not None and struct.unpack('>H', r1[8:10])[0] == u2.getsockname()[1], "and the first the second's")
        check(reg(ux, tok1[:-1] + ('0' if tok1[-1] != '0' else '1'), mi) is None, 'a wrong token gets no answer')
        check(reg(ux, tok1, mi + 1) is None, 'another match number gets no answer')
        u1.sendto(b'x' * 332, srv_addr)
        try:
            d = u2.recvfrom(2000)[0]
        except OSError:
            d = None
        u2.sendto(b'y' * 332, srv_addr)
        try:
            e = u1.recvfrom(2000)[0]
        except OSError:
            e = None
        check(d == b'x' * 332 and e == b'y' * 332, "the server relays the two players' packets both ways")
        ux.sendto(b'z' * 332, srv_addr)
        u2.settimeout(0.5)
        try:
            z = u2.recvfrom(2000)[0]
        except OSError:
            z = None
        check(z is None, 'nothing is relayed for anyone else')
        for u in (u1, u2, ux):
            u.close()

        cmd('set resume_secs 2')
        other = b2 if host is a2 else a2
        for u in (host, other):
            u.send('S', 'match=%s\nstate=running' % g['match'])
        time.sleep(0.3)
        other.close()
        x = kv(host.wait('X', timeout=8) or b'')
        check(x.get('result') == 'forfeit' and x.get('winner') == g.get('side'), 'a game that does not come back loses the match')
        cmd('set resume_secs 60')

        print('files')
        ini = open(os.path.join(data, 'lobby.ini')).read()
        check('max_players=8' in ini and 'match_seq=' in ini, 'settings are saved')
        log = open(os.path.join(data, 'actions.log')).read()
        check('kicked Gus' in log and 'banned Fay' in log and 'moved Gus' in log, 'moderation is in the action log')
    finally:
        try:
            cmd('quit')
            srv.wait(timeout=5)
        except Exception:
            srv.kill()
        shutil.rmtree(data, ignore_errors=True)
    print('\n%d failed' % len(failures) if failures else '\nall passed')
    if failures:
        print(''.join(out[-40:]))
    sys.exit(1 if failures else 0)


if __name__ == '__main__':
    main()
