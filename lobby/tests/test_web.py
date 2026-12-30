"""Tests for the lobby server's web UI (docs/LOBBY.md, "The web UI"): accounts, permissions, live updates, history
files, and the network access rule.

    python lobby/tests/test_web.py <path to mvc2_lobby(.exe)> [lobby port] [web port]
"""
import http.cookiejar, json, os, queue, shutil, socket, struct, subprocess, sys, tempfile, threading, time, urllib.error, urllib.parse, urllib.request
import wait_up

EXE = sys.argv[1]
PORT = int(sys.argv[2]) if len(sys.argv) > 2 else 7497
WEB = int(sys.argv[3]) if len(sys.argv) > 3 else 7496
PW = 'op-pass-1234'
failures = []


def check(cond, what):
    print(('  ok    ' if cond else '  FAIL  ') + what)
    if not cond:
        failures.append(what)


class Web:
    """One browser: its own cookies."""
    def __init__(self, host='127.0.0.1'):
        self.base = 'http://%s:%d' % (host, WEB)
        self.jar = http.cookiejar.CookieJar()
        self.op = urllib.request.build_opener(urllib.request.HTTPCookieProcessor(self.jar))

    def req(self, path, data=None, header=True):
        body = urllib.parse.urlencode(data).encode() if data is not None else None
        r = urllib.request.Request(self.base + path, data=body, method='POST' if data is not None else 'GET')
        if data is not None and header:
            r.add_header('X-MVC2', '1')
        try:
            with self.op.open(r, timeout=5) as resp:
                raw = resp.read()
                return resp.status, raw
        except urllib.error.HTTPError as e:
            return e.code, e.read()

    def json(self, path, data=None):
        st, raw = self.req(path, data)
        try:
            return st, json.loads(raw)
        except ValueError:
            return st, raw

    def act(self, **kw):
        return self.json('/api/action', kw)

    def login(self, name, pw):
        return self.req('/api/login', {'name': name, 'password': pw})[0]


class Player:
    n = 0

    def __init__(self, name):
        Player.n += 1
        self.install = '%032x' % (0xABC000 + Player.n)
        self.s = socket.create_connection(('127.0.0.1', PORT))
        self.q = queue.Queue()
        threading.Thread(target=self.reader, daemon=True).start()
        self.send('H', 'proto=1\nbuild=b1\nid=%s\nname=%s\nport=7000' % (self.install, name))

    def send(self, t, p=''):
        p = p.encode() if isinstance(p, str) else p
        self.s.sendall(struct.pack('<I', len(p) + 1) + t.encode() + p)

    def reader(self):
        buf = b''
        while True:
            try:
                d = self.s.recv(65536)
            except OSError:
                return
            if not d:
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
                else:
                    self.q.put((t, p))

    def wait(self, t, timeout=5):
        end = time.time() + timeout
        while time.time() < end:
            try:
                mt, p = self.q.get(timeout=end - time.time())
            except queue.Empty:
                return None
            if mt == t:
                return p
        return None


def play(a, b, winner, chars1='13,14,15', chars2='17,16,06', dmg1=300, dmg2=200):
    a.send('R'); time.sleep(0.05); b.send('R')
    g = a.wait('G')
    b.wait('G')
    m = int(dict(l.split('=', 1) for l in g.decode().split('\n'))['match'])
    for p, ch, d1 in ((a, chars1, dmg1), (b, chars2, dmg2)):
        p.send('M', 'match=%d\nwinner=%d\nchars=%s\ndmg=%d\nperfect=0\nleft=2' % (m, winner, ch, d1))
    a.wait('X'); b.wait('X')
    time.sleep(0.2)
    return m


def lan_ip():
    s = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
    try:
        s.connect(('192.0.2.1', 9))           # no packet is sent; it picks the address this PC would use
        return s.getsockname()[0]
    finally:
        s.close()


def main():
    data = tempfile.mkdtemp(prefix='mvc2lobby_web_')
    env = dict(os.environ, MVC2_LOBBY_ADMIN_PASSWORD=PW, MVC2_LOBBY_WEB_PORT=str(WEB), MVC2_LOBBY_USAGE_SECS='3')
    srv = subprocess.Popen([EXE, '--data', data, '--port', str(PORT)], stdin=subprocess.PIPE, stdout=subprocess.PIPE,
                           stderr=subprocess.STDOUT, text=True, env=env)
    out = []
    threading.Thread(target=lambda: [out.append(l) for l in srv.stdout], daemon=True).start()
    wait_up.line(out, 'web UI on port ')
    try:
        print('page and sign-in')
        op = Web()
        st, page = op.req('/')
        check(st == 200 and b'MvC2 lobby' in page, 'the page loads')
        check(op.req('/api/state')[0] == 401, 'nothing without signing in')
        check(op.req('/api/login', {'name': 'operator', 'password': PW}, header=False)[0] == 403, 'a POST without X-MVC2 is refused')
        check(op.login('operator', 'wrong') == 401, 'a wrong password is refused')
        check(op.login('operator', PW) == 200, 'the operator signs in')
        st, s = op.json('/api/state')
        check(st == 200 and s['me']['role'] == 'operator', 'the state says who is signed in')
        check(op.act(a='set', key='max_players', value='6')[0] == 200 and op.json('/api/state')[1]['room']['max_players'] == 6,
              'the operator changes a setting')

        print('moderators')
        check(op.act(a='acct_add', name='mod1', password='mod-pass-1', stats=0)[0] == 200, 'the operator adds a moderator')
        check(op.act(a='acct_add', name='mod1', password='mod-pass-1')[0] == 400, 'a taken name is refused')
        mod = Web()
        check(mod.login('mod1', 'mod-pass-1') == 200, 'the moderator signs in')
        st, s = mod.json('/api/state')
        check(s['me']['role'] == 'moderator' and 'accounts' not in s, 'a moderator does not see accounts or sessions')
        check(mod.act(a='set', key='max_players', value='4')[0] == 400, 'a moderator cannot change settings')
        a, b = Player('Ana'), Player('Ben')
        a.wait('W'); b.wait('W')
        time.sleep(0.3)
        nb = [p['num'] for p in op.json('/api/state')[1]['people'] if p['name'] == 'Ben'][0]
        check(mod.act(a='ban', num=nb, minutes=0, reason='x')[0] == 400, 'a moderator cannot ban for good')
        check(mod.act(a='ban', num=nb, minutes=99999, reason='x')[0] == 400, 'a moderator cannot ban past the limit')
        check(mod.act(a='mute', num=nb)[0] == 200, 'a moderator can mute')
        mod.act(a='unmute', num=nb)

        print('live updates and chat')
        ev = urllib.request.Request(op.base + '/api/events')
        stream = op.op.open(ev, timeout=5)
        first = stream.readline()
        check(first.startswith(b'data: {'), 'the event stream sends the room')
        stream.readline()
        a.send('C', 'hello from Ana')
        got = None
        end = time.time() + 5
        while time.time() < end:
            line = stream.readline()
            if line.startswith(b'data: ') and b'hello from Ana' in line:
                got = json.loads(line[6:])
                break
        check(got is not None, 'a new chat message is pushed to the page')
        mid = [c['id'] for c in got['chat'] if c['text'] == 'hello from Ana'][0] if got else 0
        check(mod.act(a='delmsg', id=mid)[0] == 200, 'a moderator removes a message')
        d = b.wait('D')
        check(d == ('id=%d' % mid).encode(), 'the players are told to remove it')
        check(all(c['id'] != mid for c in op.json('/api/state')[1]['chat']), 'it is gone from the room')
        stream.close()

        print('history and stats')
        play(a, b, 1)
        play(a, b, 1, dmg1=500)
        m3 = play(a, b, 2)
        st, h = op.json('/api/history/main')
        check(st == 200 and h['matches'] == 3 and len(h['players']) == 2, 'the history has the matches and both players')
        pa = [p for p in h['players'] if p['name'] == 'Ana'][0]
        check(pa['wins'] == 2 and pa['losses'] == 1 and pa['dmg'] == 1100 and pa['provisional'] == 1, 'wins, losses and damage add up')
        check(pa['rating'] > 1500 and [c for c in pa['chars'] if c[0] == 0x13][0][1] == 3, 'the rating rose and characters are counted')
        check(mod.act(a='hist_void', name='main', id=m3)[0] == 400, 'a moderator without permission cannot void a match')
        op.act(a='acct_stats', name='mod1', on=1)
        check(mod.act(a='hist_void', name='main', id=m3)[0] == 200, 'with permission, a moderator voids a match')
        pa = [p for p in op.json('/api/history/main')[1]['players'] if p['name'] == 'Ana'][0]
        check(pa['wins'] == 2 and pa['losses'] == 0, 'a voided match no longer counts')
        check(op.act(a='hist_winner', name='main', id=m3, winner=1)[0] == 200, 'a result can be corrected')
        st, raw = op.req('/api/history/main/download')
        check(st == 200 and raw.count(b'\n') == 3 and b'"result":"corrected"' in raw, 'the history downloads as a file')
        check(op.act(a='hist_new', name='Season-2')[0] == 200 and op.act(a='hist_use', name='Season-2')[0] == 200, 'a new history is made and used')
        play(a, b, 2)
        h2 = op.json('/api/history/Season-2')[1]
        check(h2['matches'] == 1 and op.json('/api/history/main')[1]['matches'] == 3, 'new matches go into the history in use only')
        check(op.act(a='hist_reset', name='main')[0] == 200, 'a history is reset')
        s = op.json('/api/state')[1]
        backups = [x for x in s['histories'] if x['name'].startswith('main-backup-')]
        check(op.json('/api/history/main')[1]['matches'] == 0 and len(backups) == 1 and backups[0]['archived'] == 1,
              'the reset left a read-only backup copy')
        check(op.json('/api/history/' + backups[0]['name'])[1]['matches'] == 3, 'the backup has every match')
        check(op.act(a='hist_void', name=backups[0]['name'], id=m3)[0] == 400, 'an archived history cannot be changed')
        check(mod.act(a='hist_delete', name=backups[0]['name'])[0] == 400, 'a moderator cannot delete a history for good')
        check(op.act(a='hist_archive', name='Season-2', on=1)[0] == 400, 'the history in use cannot be archived')
        check(op.act(a='hist_merge', name='Season-2', **{'from': b.install, 'to': a.install})[0] == 200, 'two records are merged')
        ps = op.json('/api/history/Season-2')[1]['players']
        check(len(ps) == 1 and ps[0]['matches'] == 0, 'after the merge both sides are one player (a match against oneself does not count)')

        print('usage')
        check(Web().req('/api/usage?h=24')[0] == 401, 'the usage needs signing in')
        time.sleep(4)
        st, u = op.json('/api/usage?h=24')
        kinds = [e[0] for e in u['events']]
        names = {int(k): v[1] for k, v in u['who'].items()}
        check(st == 200 and kinds.count('S') == 1 and kinds.count('J') == 2 and kinds.count('M') == 4, 'the start, both joins and the four matches are in it')
        ms = [e for e in u['events'] if e[0] == 'M']
        check([names[ms[0][2]], names[ms[0][3]]] == ['Ana', 'Ben'] and [m[5] for m in ms] == [1, 1, 2, 2] and ms[0][13] == 'ok', 'a match has its players, winner and result')
        check(all(0 <= v[2] < 100 and v[2] <= v[3] and v[4] == 0 for v in u['who'].values()), "both players' pings were measured, none lost")
        check(u['load'] and max(l[2] for l in u['load']) == 2 and u['rss_kb'] > 500 and u['in_kb'] >= 1 and u['out_kb'] >= 1, 'people, memory and traffic are measured')
        st, pg = op.json('/api/usage/ping?h=1&id=' + a.install)
        check(st == 200 and pg['name'] == 'Ana' and pg['step'] == 60 and sum(q[3] for q in pg['ping']) >= 2, "one player's ping over time")
        check(op.req('/api/usage/ping?h=1&id=ffff')[0] == 404, 'an unknown player is refused')
        p0 = op.json('/api/state')[1]['people'][0]
        check(p0['ping_avg'] >= 0 and p0['ping_max'] >= p0['ping_avg'] and p0['ping_lost'] == 0, 'the room shows the average and highest ping')
        c = Player('Cy\tO')
        c.wait('W')
        c.q.put(('stop', b''))
        slow = Player('Slow')
        slow.wait('W')
        slow.send = lambda *x: None                              # answers no pings from here on
        time.sleep(7)
        w = [v for v in op.json('/api/usage?h=1')[1]['who'].values() if v[1] == 'Slow'][0]
        check(w[4] >= 400, 'pings not answered are counted as lost (%d in 1000)' % w[4])
        ns = [p['num'] for p in op.json('/api/state')[1]['people'] if p['name'] == 'Slow'][0]
        op.act(a='kick', num=ns)
        time.sleep(0.3)
        ev = [e for e in op.json('/api/usage?h=1')[1]['events'] if e[0] == 'L']
        check(len(ev) == 1 and ev[0][4] >= 6 and ev[0][5] == 0, 'someone who leaves is recorded with their time here')

        print('sign-out')
        sid = [x['id'] for x in op.json('/api/state')[1]['sessions'] if x['account'] == 'mod1'][0]
        check(op.act(a='signout', id=sid)[0] == 200 and mod.req('/api/state')[0] == 401, 'the operator signs a moderator out')
        check(op.act(a='acct_del', name='mod1')[0] == 200 and mod.login('mod1', 'mod-pass-1') == 401, 'a removed moderator cannot sign in')

        print('network access')
        ip = lan_ip()
        if ip.startswith('127.'):
            print('  (skipped: no network address)')
        else:
            far = Web(ip)
            try:
                st = far.req('/')[0]
            except Exception:
                st = None
            check(st is None, 'from %s (the local network) with web_access=local: refused' % ip)
            op.act(a='set', key='web_access', value='lan')
            try:
                st = far.req('/')[0]
            except Exception:
                st = None
            check(st == 200, 'with web_access=lan: allowed')
            op.act(a='set', key='web_access', value='local')

        print('sign-in limit')
        bad = Web()
        codes = [bad.login('operator', 'nope%d' % i) for i in range(6)]
        check(codes[-1] == 429, 'after 5 failures, sign-in is blocked for a minute')
        log = open(os.path.join(data, 'actions.log')).read()
        check('added moderator mod1' in log and 'voided match' in log and 'reset the history main' in log, 'web actions are in the action log')
    finally:
        try:
            srv.stdin.write('quit\n'); srv.stdin.flush(); srv.wait(timeout=5)
        except Exception:
            srv.kill()
        try:                                                     # what is kept: everyone's visit ended, and it reads back
            lines = open(os.path.join(data, 'usage.txt'), encoding='utf-8').read().splitlines()
            check(sum(l[0] == 'J' for l in lines) == sum(l[0] == 'L' for l in lines) == 4, 'stopping the server ends the visits in usage.txt')
            srv = subprocess.Popen([EXE, '--data', data, '--port', str(PORT)], stdin=subprocess.PIPE, stdout=subprocess.DEVNULL, env=env, text=True)
            wait_up.port(WEB)
            again = Web()
            again.login('operator', PW)
            u = again.json('/api/usage?h=0')[1]
            kinds = [e[0] for e in u['events']]
            check(kinds.count('M') == 4 and kinds.count('S') == 2 and len(u['who']) == 4, 'after a restart the usage is still there')
            srv.stdin.write('quit\n'); srv.stdin.flush(); srv.wait(timeout=5)
        except Exception as e:
            check(False, 'usage after a restart: %r' % e)
            srv.kill()
        shutil.rmtree(data, ignore_errors=True)
    print('\n%d failed' % len(failures) if failures else '\nall passed')
    if failures:
        print(''.join(out[-30:]))
    sys.exit(1 if failures else 0)


if __name__ == '__main__':
    main()
