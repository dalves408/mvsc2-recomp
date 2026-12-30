"""Tests for the room's bots (lobby_bots.c; docs/LOBBY.md, "Bots"): who may be one, people first, the shared learning,
the web UI's actions, and (Linux) starting and stopping their games, with a stand-in for the game.

    python lobby/tests/test_bots.py <path to mvc2_lobby(.exe)> [lobby port] [web port]
"""
import json, os, shutil, subprocess, sys, tempfile, threading, time, urllib.request
import wait_up
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
EXE = sys.argv[1]
PORT = int(sys.argv[2]) if len(sys.argv) > 2 else 7487
WEB = int(sys.argv[3]) if len(sys.argv) > 3 else 7486
sys.argv = [sys.argv[0], EXE, str(PORT), str(WEB)]
import test_lobby as L
import test_web as W
L.PORT = W.PORT = PORT; W.WEB = WEB
check, kv, failures = L.check, L.kv, L.failures


def bot(b, build=L.BUILD, key=None):
    c = L.Client(b['name'], hello=False, install=b['id'])
    c.send('H', 'proto=1\nbuild=%s\nid=%s\nname=x\nport=7000\nbot=%s' % (build, b['id'], key or b['key']))
    return c


def main():
    data = tempfile.mkdtemp(prefix='mvc2bots_')
    fake = os.path.join(data, 'fakegame')
    with open(os.path.join(data, 'lobby.ini'), 'w') as f:
        f.write('winner_secs=0\nearly_leave_secs=0\nresume_secs=2\nmax_players=4\nport=%d\nweb_port=%d\n' % (PORT, WEB))
        if os.name != 'nt':
            f.write('bot_program=%s\n' % fake)
    if os.name != 'nt':
        with open(fake, 'w') as f:
            f.write('#!/bin/sh\necho "$MVC2_LOBBY_ID $MVC2_BOT_KEY $MVC2_LOBBY_PORT $RECOMP_HEADLESS $2" >> %s/started\nexec sleep 1000\n' % data)
        os.chmod(fake, 0o755)
    env = dict(os.environ, MVC2_LOBBY_ADMIN_PASSWORD=W.PW, MVC2_LOBBY_WEB_PORT=str(WEB))
    srv = subprocess.Popen([EXE, '--data', data, '--port', str(PORT)] + ([] if os.name == 'nt' else ['-cli']), stdin=subprocess.PIPE, stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True, bufsize=1, env=env)
    out = []
    threading.Thread(target=lambda: [out.append(l) for l in srv.stdout], daemon=True).start()

    def cmd(line):
        srv.stdin.write(line + '\n'); srv.stdin.flush(); time.sleep(0.3)
    wait_up.line(out, 'web UI on port ')
    try:
        w = W.Web()
        check(w.login('operator', W.PW) == 200, 'the operator signs in')
        state = lambda: w.json('/api/state')[1]
        blist = lambda: state()['bots']['list']

        print('who may be a bot')
        for n in ('Robo', 'Tin'):
            check(w.act(a='bot_add', name=n, away=1, level=7)[0] == 200, 'the operator adds %s' % n)
        bs = blist()
        for b in bs:
            b['key'] = w.json('/api/bots/key?id=' + b['id'])[1]['key']
        check('key' not in json.dumps(state()['bots']), 'the page\'s state does not hold the keys')
        x = bot(bs[0], key='0' * 32)
        check(b'no such bot' in (x.wait('E') or b''), 'a wrong key is refused')
        x = L.Client('Sly', install=bs[0]['id'])
        check(b'belongs to one' in (x.wait('E') or b''), 'a bot\'s install ID without its key is refused')
        r1, r2 = bot(bs[0]), bot(bs[1])
        check(kv(r1.wait('W') or b'').get('name') == 'Robo', 'a bot joins under the name the operator gave it')
        a1 = r1.wait('A')
        check(a1 is not None and a1.startswith(b'level=7\n\n'), 'it gets its level and the brain')
        r2.wait('W'); r2.wait('A')

        print('people first')
        r1.send('R'); r2.send('R')
        check(r1.wait('G', timeout=1.5) is None, 'bots do not play while nobody is here')
        a = L.Client('Ana'); a.wait('W')
        g = kv(r1.wait('G', timeout=12) or b'')
        check(g.get('match'), 'with a person watching, the bots play each other')
        a.send('R')
        time.sleep(1.2)
        r1.send('R'); r2.send('R')                            # a real bot gets back in line by itself
        g = kv(a.wait('G', timeout=4) or b'')
        check(g.get('match'), 'their match ends when the person gets ready, who plays at once')
        time.sleep(.2)
        m = int(g.get('match', 0))
        p1, opp = (g.get('side') == '1'), None
        r1.drain(); r2.drain()
        st = state()['match']
        botc = r1 if 'Robo' in (st['p1'], st['p2']) else r2
        win = 2 if p1 else 1
        for c in (a, botc):
            c.send('S', 'match=%d\nstate=running' % m)
        time.sleep(.2)
        for c in (a, botc):
            c.send('M', 'match=%d\nwinner=%d\ndamage1=1' % (m, win))
        time.sleep(.6)
        check(sum(b['w'] for b in blist()) == 1, 'the bot\'s win over a person is counted for it')
        check(not json.dumps(w.json('/api/stats')[1]).count('Ana'), 'but not in the rankings')
        b = L.Client('Ben'); b.wait('W')
        for r in (r1, r2):
            r.send('U')
        time.sleep(.3)
        st = state()
        if st['match']:                                       # end whatever began meanwhile
            cmd('void')
        r1.send('R'); r2.send('R'); time.sleep(.2); a.send('R'); b.send('R')
        end = time.time() + 6; ok = False
        while time.time() < end and not ok:
            st = state()['match']
            ok = bool(st) and {st['p1'], st['p2']} == {'Ana', 'Ben'}
            if st and not ok and state()['line']:
                time.sleep(.1)
        line = [next(p for p in state()['people'] if p['num'] == n)['name'] for n in state()['line']]
        check(ok or line[:1] in (['Ana'], ['Ben']), 'people stand before the bots in the line (%s; %s)' % (st, line))

        print('only for one person with nobody to play')
        def names():
            s = state()
            return [next(p for p in s['people'] if p['num'] == n)['name'] for n in s['line']]
        def match():
            s = state()['match']
            return {s['p1'], s['p2']} if s else set()
        def until(f, secs=4):
            t1 = time.time() + secs
            while time.time() < t1:
                robo('R')                                     # as a real one: it asks all the time, unless it plays
                if f():
                    return True
                time.sleep(.2)
            return False
        def robo(what):
            for r_ in (r1, r2):
                if not r_.closed:
                    r_.send(what)
        def over(winner):                                     # the match on now ends, won by that name
            s = state()['match']
            by = {'Ana': a, 'Ben': b, 'Robo': r1, 'Tin': r2}
            pl = [by[s['p1']], by[s['p2']]]
            for c_ in pl:
                c_.send('S', 'match=%d\nstate=running' % s['id'])
            time.sleep(.2)
            for c_ in pl:
                c_.send('M', 'match=%d\nwinner=%d\ndamage1=1' % (s['id'], 1 if s['p1'] == winner else 2))
            time.sleep(.3)
        bots_ = {'Robo', 'Tin'}
        for p_ in (a, b):
            p_.send('U')
        robo('U'); cmd('void')
        for p_ in (a, b):
            p_.send('U')
        check(state()['bots']['wait'] == 15 and w.act(a='set', key='bots_wait', value=4)[0] == 200 and state()['bots']['wait'] == 4, 'the wait after a match is 15 s and the page changes it')
        w.act(a='set', key='bots_upto', value=1); w.act(a='set', key='bots_below', value=3)
        time.sleep(1); robo('R'); time.sleep(.4)
        check(not names() and not match(), 'nobody waits: the bots are not in the line (%s)' % names())
        when = state()['bots']['when']
        w.act(a='set', key='bots_when', value='always'); robo('R'); time.sleep(1)
        check(not names() and not match(), 'always, but people are here and nobody waits: still not (%s)' % names())
        a.close(); b.close()
        check(until(lambda: robo('R') or match() == bots_, 15), 'always, and the room is empty: the bots practise (%s)' % match())
        a = L.Client('Ana'); b = L.Client('Ben'); a.wait('W'); b.wait('W'); time.sleep(.5)
        check(match() == bots_, 'people come in: the bots play on')
        a.send('R')
        check(until(lambda: match() != bots_, 3), 'one of them is ready: the bots stop')
        a.send('U'); w.act(a='set', key='bots_when', value=when); cmd('void'); a.send('U'); time.sleep(4.5)
        check(not names() and not match(), 'and nobody is left in the line (%s)' % names())
        a.send('R')
        check(not until(lambda: bots_ & set(names()) or match(), 2.5), 'one person waits, another is here: no bot yet')
        b.send('R'); time.sleep(.5)
        check(match() == {'Ana', 'Ben'} and not names(), 'another person lines up: the two play (%s, %s)' % (match(), names()))
        check(not until(lambda: names(), 1.5), 'no bot lines up during their match')
        w.act(a='set', key='bots_idle', value=1)
        check(state()['bots']['idle'] == 1 and not until(lambda: names(), 1), 'the bots may fight with people here: not during people\'s match')
        over('Ana')
        time.sleep(.3)
        a.send('U'); b.send('U'); time.sleep(.3)
        check(not until(lambda: match(), 2), 'nor right after it')
        check(until(lambda: match() == bots_, 5), 'then, with two people here and nobody ready, the bots fight')
        over('Robo')
        check(until(lambda: match() == bots_, 14), 'and again')
        a.send('R')
        check(until(lambda: not match(), 2), 'someone gets ready: they stop')
        check(until(lambda: 'Ana' in match(), 7) and len(match() & bots_) == 1 and not bots_ & set(names()), 'one bot plays them, the other stays out (%s, %s)' % (match(), names()))
        check(not until(lambda: names(), 1.5), 'during the whole match')
        over('Ana'); time.sleep(.3); a.send('U'); w.act(a='set', key='bots_idle', value=0); time.sleep(5)
        a.send('R')
        check(not until(lambda: names() != ['Ana'], 2.8), 'with someone else here the bot gives them time first')
        check(until(lambda: 'Ana' in match(), 4) and match() & bots_, 'then it plays the one who waits (%s)' % match())
        b.send('R'); time.sleep(.5)
        check(names() == ['Ben'], 'someone lines up during the bot\'s match: they are next (%s)' % names())
        over(next(iter(match() & bots_)))
        a.send('R')
        check(until(lambda: match() == {'Ana', 'Ben'}, 3), 'the bot won but gives its place up: the two people play (%s, %s)' % (match(), names()))
        over('Ben')
        time.sleep(.3); a.send('U'); b.send('U'); time.sleep(.3)
        w.act(a='set', key='bots_below', value=2); time.sleep(4.2); a.send('R')
        check(not until(lambda: bots_ & set(names()) or match(), 5.5), 'too many people here: no bot lines up')
        a.send('U'); b.close(); time.sleep(3); a.send('R')
        check(until(lambda: 'Ana' in match(), 3) and match() & bots_, 'alone in the room: the bot plays them at once')
        time.sleep(.3); over('Ana'); t0 = time.time(); a.send('R')
        check(until(lambda: 'Ana' in match(), 8) and 3.3 < time.time() - t0 < 6, 'and lines up again only after the wait (%.1f s)' % (time.time() - t0))
        print('the other rules')
        put_ = lambda k, v: w.act(a='set', key=k, value=v)[0]
        def fresh():                                          # nobody plays or waits
            a.send('U'); time.sleep(.2); cmd('void'); a.send('U'); time.sleep(.2)
        put_('bots_wait', 0); fresh()
        hr = time.localtime().tm_hour
        check(put_('bots_from', (hr + 2) % 24) == 200 and put_('bots_to', (hr + 5) % 24) == 200, 'the hours are set')
        a.send('R')
        check(not until(lambda: match() or bots_ & set(names()), 2), 'outside their hours no bot lines up')
        put_('bots_from', (hr + 23) % 24); put_('bots_to', (hr + 2) % 24)
        check(until(lambda: 'Ana' in match(), 3), 'inside them one does')
        put_('bots_from', 0); put_('bots_to', 0); fresh()
        put_('bots_row', 2); put_('bots_rest', 1)
        for k_ in range(2):
            a.send('R'); check(until(lambda: 'Ana' in match(), 4), 'match %d in a row' % (k_ + 1)); time.sleep(.3); over('Ana')
        a.send('R')
        check(not until(lambda: match(), 2.5), 'then the bot rests')
        check(a.wait('C', lambda p_: 'rests for 1 minute' in (p_ if isinstance(p_, str) else p_.decode('utf-8', 'replace')), 3) is not None, 'the room is told')
        put_('bots_row', 0); b = L.Client('Ben'); b.wait('W'); b.send('R'); a.send('R'); time.sleep(.6)
        check(match() == {'Ana', 'Ben'}, 'two people play meanwhile'); over('Ana')
        b.send('U'); time.sleep(.2); b.close(); time.sleep(3)
        a.send('R')
        check(until(lambda: match() & bots_, 4), 'and that ends the rest'); fresh()
        put_('bots_ask', 1); a.send('R')
        check(not until(lambda: match(), 2), 'only when asked: no bot comes by itself')
        a.send('C', '!bot')
        check(until(lambda: match() & bots_, 3), '!bot in the chat brings one')
        check('!bot' not in json.dumps(state().get('chat', '')), 'the others do not see it')
        r_a = a.drain(); a.send('C', '!bot'); a.send('C', '!bot !bot')
        said = lambda c_, w_, s_=2: c_.wait('C', lambda p_: w_ in (p_ if isinstance(p_, str) else p_.decode('utf-8', 'replace')), s_) is not None
        check(said(a, 'ask again when the fight is over') and said(a, 'ask again when the fight is over'), 'while a bot fights, !bot and !bot !bot are refused')
        fresh(); put_('bots_ask', 0)
        print('!bot at any time, and !bot !bot')
        put_('bots_from', (hr + 2) % 24); put_('bots_to', (hr + 5) % 24); put_('bots_below', 2); put_('bots_wait', 60)
        b = L.Client('Ben'); b.wait('W'); a.send('R'); a.send('C', '!bot')
        check(not until(lambda: match(), 1.5), 'the option off: !bot is only chat')
        check(put_('bots_any', 1) == 200 and state()['bots']['any'] == 1, 'the option is switched on')
        a.send('C', '!BOT')
        check(until(lambda: 'Ana' in match() and match() & bots_, 3), 'then !bot works outside the hours, the limits and the wait')
        fresh(); a.drain(); b.drain()
        check(not until(lambda: match(), 1), 'nobody ready: no match')
        a.send('C', '!Bot !Bot')
        check(until(lambda: match() == bots_, 3), '!bot !bot: the bots play each other')
        b.send('C', '!bot!bot')
        check(said(b, 'ask again when the fight is over'), 'a second request during it is refused')
        over('Robo'); 
        check(not until(lambda: match(), 2.5), 'one fight each time: no second one by itself')
        b.send('C', '!bot !bot')
        check(until(lambda: match() == bots_, 3), 'after it a new request is accepted')
        a.send('R')
        check(until(lambda: match() != bots_, 3), 'a person gets ready: they stop')
        fresh(); a.send('R'); time.sleep(.3); b.drain(); b.send('C', '!bot !bot')
        check(said(b, 'only while nobody is'), 'not while someone is ready'); fresh()
        b.send('C', '!bot !robot')
        check(not until(lambda: match(), 1), 'a line that says anything else is chat')
        b.drain()
        for k_ in range(12):
            b.send('C', '!bot')
        check(said(b, 'Slow down'), '!bot over and over is held to the chat limit')
        for k_ in ('bots_any', 'bots_from', 'bots_to', 'bots_below', 'bots_wait'):
            put_(k_, 0)
        b.close(); time.sleep(3); fresh()
        check([state()['bots'][k_] for k_ in ('start', 'down', 'up')] == [10, 3, 1], 'from level 10, down after 3 wins in a row, up one')
        put_('bots_adapt', 1); put_('bots_down', 2)
        lv = []
        for who in ('Ana', 'bot', 'Ana', 'bot', 'bot', 'Ana', 'bot', 'bot'):
            for r_ in (r1, r2):
                r_.drain()
            a.send('R'); until(lambda: match() & bots_, 4); time.sleep(.3)
            rob = r1 if 'Robo' in match() else r2
            t_ = rob.wait('A', timeout=2) or b''
            lv.append(int(t_.split(b'\n')[0][6:] or 0)); over('Ana' if who == 'Ana' else next(iter(match() & bots_)))
        a.send('R'); until(lambda: match() & bots_, 4); time.sleep(.3)
        lv.append(int(open(os.path.join(data, 'bots_people.txt')).read().split()[-2]))
        check(lv == [10, 10, 10, 10, 10, 9, 10, 10, 9], 'the level follows the player: %s' % lv)
        put_('bots_adapt', 0); put_('bots_down', 3); fresh()
        r1.drain()
        check(put_('bots_chars', '7,0,7,23') == 200 and state()['bots']['chars'] == '0,7,23', 'the characters are set')
        check((r1.wait('A') or b'').startswith(b'level=7\nchars=0,7,23\n\n'), 'and sent to the bots')
        every = ','.join(str(i_) for i_ in range(59) if i_ not in (24, 25, 26))
        check(put_('bots_chars', every) == 200 and state()['bots']['chars'] == every, 'every character that can be picked is accepted')
        check(put_('bots_chars', '99') != 200 and put_('bots_chars', '') == 200, 'an unknown one is refused')
        put_('bots_wait', 15)
        b = L.Client('Ben'); b.wait('W')
        w.act(a='set', key='bots_below', value=0); w.act(a='set', key='bots_upto', value=0)
        a.send('U'); time.sleep(.3)

        print('a full room')
        c = L.Client('Cal')
        check(c.wait('W') is not None, 'a person gets in when a bot can make room')
        check(sum(p['bot'] for p in state()['people']) == 1, 'one bot left for them')

        print('the learning')
        rb = r1 if not r1.closed else r2
        rb.drain()
        rb.send('A', 'm:0A:0:1:st_LP 4 60\nn:0A:1:attack 3 -20\nrubbish\nm:0A:0:1:st_LK 2 99999\nm:0A:0:1:st_HP nan 3\n!level=99\n')
        t = (rb.wait('A') or b'').decode()
        check('m:0A:0:1:st_LP 4 60' in t and 'n:0A:1:attack 3 -20' in t, 'what a bot learned is added and sent back')
        check('st_LK' not in t and 'st_HP' not in t and '!level' not in t, 'impossible figures and settings from a bot are not taken')
        rb.send('A', 'm:0A:0:1:st_LP 1 -10\n')
        check('m:0A:0:1:st_LP 5 50' in (rb.wait('A') or b'').decode(), 'more of the same is added up')
        a.send('A', 'm:0A:0:1:st_LP 100 100\n'); time.sleep(.3)
        cur = w.req('/api/bots/brain')[1].decode()
        check('st_LP 5 50' in cur, 'a person\'s game can\'t teach the bots; the page downloads the brain')

        def put(text, mode='replace', who=w):
            r = urllib.request.Request(who.base + '/api/bots/brain?mode=' + mode, data=text.encode(), method='POST', headers={'X-MVC2': '1', 'Content-Type': 'text/plain'})
            try:
                with who.op.open(r, timeout=20) as f:
                    return f.status
            except urllib.error.HTTPError as e:
                return e.code
            except OSError:
                return 0
        big = ''.join('m:%02X:%d:%d:move_%d 3 %d\n' % (c_, x, d, i, i) for c_ in range(56) for x in range(3) for d in range(5) for i in range(20))
        check(len(big) > 200000 and put('!guard=10\n' + big) == 200, 'a brain of %d KB is put in its place' % (len(big) // 1024))
        cur = w.req('/api/bots/brain')[1].decode()
        check('move_19 3 19' in cur and '!guard=10' in cur and 'st_LP' not in cur, 'it is the one in use')
        rb.drain(); time.sleep(.2)
        check(put('hello, this is no brain\n') == 400 and 'move_19' in w.req('/api/bots/brain')[1].decode(), 'a file that is no brain is refused, the old one stays')
        check(put('m:01:0:0:move_1 1 1\n', 'merge') == 200 and 'm:01:0:0:move_1 4 2' in w.req('/api/bots/brain')[1].decode(), 'a brain can be added to it')
        out_ = W.Web()
        check(put(big, who=out_) in (0, 401), 'someone not signed in can\'t send one')
        cp = w.json('/api/bots/copies')[1]['copies']
        check(cp, 'copies are kept')
        time.sleep(1.1)
        check(w.req('/api/bots/copy', {'name': '../lobby.ini'})[0] == 404, 'only a copy can be gone back to')
        check(w.req('/api/bots/copy', {'name': cp[-1]})[0] == 200 and 'st_LP 5 50' in w.req('/api/bots/brain')[1].decode(), 'going back to a copy works')
        time.sleep(1.1)
        check(w.req('/api/bots/reset', {})[0] == 200 and 'm:' not in w.req('/api/bots/brain')[1].decode(), 'forgetting works')

        print('moderators')
        w.act(a='acct_add', name='mod', password='mod-pass-12', stats=1)
        mo = W.Web(); mo.login('mod', 'mod-pass-12')
        check(mo.act(a='bot_add', name='Z')[0] != 200 and mo.act(a='set', key='bots', value=3)[0] != 200 and mo.req('/api/bots/brain')[0] == 403 and put('m:01:0:0:x 1 1\n', who=mo) in (0, 403), 'a moderator can\'t change the bots')
        check('bots' not in mo.json('/api/state')[1], 'nor see their list')
        check(w.act(a='set', key='bot_program', value='/bin/sh')[0] != 200, 'the program to start can\'t be set from the page')

        print('the version of the game')
        for c_ in (a, b, c, r1, r2):
            c_.close()
        time.sleep(3)
        r1 = bot(bs[0]); r1.wait('W')
        n = L.Client('New', build='99999999')
        check(n.wait('W') is not None, 'a person with another version gets into a room with only bots')
        time.sleep(.3)
        check(r1.closed, 'the bots of the old version leave')
        r1 = bot(bs[0]); r1.wait('E')
        check('another version' in blist()[0]['state'], 'the page says their game is another version')
        if os.name != 'nt':
            print('starting them')
            w.act(a='set', key='bots', value=2)
            time.sleep(3)
            lines = open(data + '/started').read().split('\n')[:-1]
            own = [x_ for x_ in blist() if not x_['away']]
            check(len(lines) == 2 and len(own) == 2 and lines[0].split()[0] == own[0]['id'] and lines[0].split()[3:] == ['1', '127.0.0.1:%d' % PORT], 'two bots\' games are started (%s)' % len(lines))
            alive = lambda: int(subprocess.run("ps -eo args | grep -c '^sleep 100[0]$'", shell=True, capture_output=True, text=True).stdout)
            check(alive() == 2, 'both run')
            w.act(a='set', key='bots', value=1); time.sleep(2)
            check(alive() == 1, 'one stops when the number goes down')
            w.act(a='bot_del', id=own[0]['id']); time.sleep(1.5)
            started = open(data + '/started').read().split('\n')[:-1]
            check(alive() == 1 and len(started) == 3 and started[2].split()[0] == own[1]['id'], 'removing it stops it; the other one takes its place')
        cmd('quit')
        srv.wait(10)
        if os.name != 'nt':
            check(alive() == 0, 'none outlives the server')
    finally:
        if srv.poll() is None:
            srv.kill()
        if failures:
            print(''.join(out[-25:]))
        shutil.rmtree(data, ignore_errors=True)
    print('%d failed' % len(failures) if failures else 'all passed')
    return 1 if failures else 0


if __name__ == '__main__':
    sys.exit(main())
