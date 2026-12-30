"""Tests of how the lobby server tells why a match's two games are not connected (lobby_net.c): fake clients, no game.

    python lobby/tests/test_net.py <path to mvc2_lobby(.exe)> [port]
"""
import os, shutil, socket, struct, subprocess, sys, tempfile, threading, time
import wait_up

from test_lobby import BUILD, Client, EXE, PORT, check, failures, kv


def net_matches(cmd, out):
    """Matches whose two games do not get connected: the reason, in the log, the chat and usage.txt."""
    print('UDP: why two games are not connected')
    srv_addr = ('127.0.0.1', PORT)

    def match(names, p1, p2, secs, extra=None, ver=''):
        """p1, p2: what each game does: 'no' UDP, 'yes' (registers), 'hello' (registers and sends to the relay)."""
        cs = []
        for i, n in enumerate(names):
            c = Client(n, hello=False)
            c.send('H', 'proto=1\nbuild=%s\nid=%s\nname=%s\nport=7000%s' % (BUILD, c.install, n, ver))
            c.tok = kv(c.wait('W') or b'').get('token', '')
            c.send('R')
            c.wait('L', lambda p, i=i: True)
            time.sleep(0.2)
            cs.append(c)
        g = kv(cs[0].wait('G') or b'')
        us = [socket.socket(socket.AF_INET, socket.SOCK_DGRAM) for _ in cs]
        m, t0, sent = int(g.get('match', 0)), time.time(), False
        while time.time() - t0 < secs:
            for c, u, how in zip(cs, us, (p1, p2)):
                if how != 'no':
                    u.sendto(b'MVP1' + c.tok.encode() + struct.pack('<I', m), srv_addr)
                if how == 'hello' and time.time() - t0 > 1:
                    u.sendto(b'h' * 328, srv_addr)
            if extra and not sent:
                sent = True
                for i, text in extra:
                    cs[i].send('S', 'match=%d\n%s' % (m, text))
            time.sleep(0.25)
        return cs, us, m

    def over(cs, us, m):
        for u in us:
            u.close()
        cmd('void')
        for c in cs:
            c.close()
        time.sleep(0.4)
        return [l for l in list(out) if 'match %d:' % m in l]

    cmd('set resume_secs 1')
    cs, us, m = match(['Host', 'Joiner'], 'yes', 'hello', 17)
    said = [cs[0].wait('C', lambda p: b'not connected yet' in p, timeout=1), cs[1].wait('C', lambda p: b'not connected yet' in p, timeout=1)]
    ls = over(cs, us, m)
    why = "Host's game was running but nothing from Joiner's seems to reach it"
    check(any('still not connected after 1' in l and why in l for l in ls), 'after 15 s the log says who is not reached')
    check(all(s and why.encode() in s for s in said), 'and both players are told')
    check(any('never connected: ' + why in l for l in ls), 'and the end of the match says it')
    check(any('player 1, Host (version 1.1.2 or older): reached this server' in l and '0 packets relayed' in l for l in ls) and
          any('player 2, Joiner' in l and '0 packets relayed' not in l for l in ls), 'each player has a line: registered, relayed')

    time.sleep(1.5)
    cs, us, m = match(['H2', 'J2'], 'yes', 'hello', 7, [(0, 'net=waiting\naddr=0'), (1, 'net=waiting\naddr=1')], '\nver=9.8.7\nsys=Windows')
    ls = over(cs, us, m)
    check(any("the server's UDP answers never reached H2's game" in l for l in ls), "a game's own report makes the reason certain")
    check(any('H2 (version 9.8.7, Windows)' in l and 'it reported waiting' in l for l in ls) and any('H2 joined' in l and 'version 9.8.7, Windows' in l for l in list(out)),
          'the version and the system are in the log')

    time.sleep(1.5)
    cs, us, m = match(['H3', 'J3'], 'yes', 'hello', 7, [(0, 'net=waiting\naddr=1\nrefused=settings')])
    check(any("H3's game refused J3's: different game settings" in l for l in over(cs, us, m)), 'a refusal is told apart')

    time.sleep(1.5)
    cs, us, m = match(['H4', 'J4'], 'yes', 'no', 5)
    check(any("J4's game never reached the server over UDP" in l for l in over(cs, us, m)), 'a game that never registers is named')

    time.sleep(1.5)
    cs, us, m = match(['H5', 'J5'], 'hello', 'hello', 6)
    time.sleep(4)                            # connected: both stop registering
    ls = over(cs, us, m)
    check(any('connected through this server' in l for l in ls) and not any('never connected' in l for l in ls), 'a relayed match is said to be connected')
    time.sleep(1.5)
    cs, us, m = match(['H6', 'J6'], 'yes', 'yes', 2)
    time.sleep(4)
    ls = over(cs, us, m)
    check(any('connected directly' in l for l in ls) and not any('never connected' in l for l in ls), 'and a direct one')

    time.sleep(1.5)
    five = 'ping=%d\nptop=%d\nloss=%d\ndelay=%d\nauto=1\nlate=12\nltop=5\nrb=20\nredone=50\nheld=%d\nframes=300\nfps=%d\nslow=%d\nslowrb=9\nredo=5'
    cs, us, m = match(['Near', 'Far'], 'hello', 'hello', 3, [(0, 'state=running'), (1, 'state=running'),
                      (0, five % (240, 260, 5, 40, 30, 590, 1)), (1, five % (244, 700, 31, 41, 0, 480, 44)),
                      (0, 'pad=chat'), (1, five % (244, 99999999, 31, 41, 0, 480, 44))])
    room = cs[0].wait('L', lambda p: b'mnet=' in p, timeout=3)
    check(room and kv(room).get('mnet') == '244 31 40 41', 'the room is told how the connection is (%r)' % (room and kv(room).get('mnet')))
    time.sleep(1.2)
    cs[0].send('S', 'match=%d\npad=game' % m)
    time.sleep(0.4)
    ls = over(cs, us, m)
    check(any("Near: ping 240 ms (most 260), lost 0.5%, input delay 4.0, the other's input 1.2 frames late, 240 rollbacks a minute, waited 9% of the time, 59.0 fps" in l for l in ls),
          'the end of the match says how it was for each')
    check(any("what made it lag: Far's PC was too slow for 44% of its frames; the two are far apart (244 ms); the connection was unsteady (up to 9999 ms); 3.1% of the packets were lost" in l for l in ls),
          'and what made it lag')
    check(any("Near's buttons do nothing in the game: the chat box is open" in l for l in ls) and any("Near's buttons did nothing in the game for " in l for l in ls),
          'buttons that do nothing are in the log, with the reason')


def usage(folder):
    try:
        us_ = [l.rstrip('\n').split('\t') for l in open(os.path.join(folder, 'usage.txt'), encoding='utf-8') if l.startswith('M\t')]
    except OSError:
        us_ = []
    got = {l[3]: l[16:18] for l in us_ if len(l) >= 18}
    check(got.get('Host') == ['0', '6'] and got.get('H5', ['', ''])[0] == '2' and got.get('H6') == ['1', '0'], 'usage.txt keeps the link and the reason (%r)' % got)
    q = {l[3]: l[18:20] for l in us_ if len(l) >= 20}
    check(q.get('Near') == ['240,260,5,40,12,240,9,590,1', '244,9999,31,41,12,240,0,480,44'] and q.get('H6') == ['', ''], 'and how the connection was for each (%r)' % q.get('Near'))


def main():
    data = tempfile.mkdtemp(prefix='mvc2net_')
    with open(os.path.join(data, 'lobby.ini'), 'w') as f:
        f.write('winner_secs=0\nport=%d\n' % PORT)
    srv = subprocess.Popen([EXE, '--data', data, '--port', str(PORT)], stdin=subprocess.PIPE, stdout=subprocess.PIPE,
                           stderr=subprocess.STDOUT, text=True, bufsize=1)
    out = []
    threading.Thread(target=lambda: [out.append(l) for l in srv.stdout], daemon=True).start()

    def cmd(line):
        srv.stdin.write(line + '\n')
        srv.stdin.flush()
        time.sleep(0.3)

    wait_up.line(out, ' on port ')
    try:
        net_matches(cmd, out)
        cmd('quit')
        srv.wait(timeout=5)
        usage(data)
    finally:
        if srv.poll() is None:
            srv.kill()
        shutil.rmtree(data, ignore_errors=True)
    print('\n%d failed' % len(failures) if failures else '\nall passed')
    if failures:
        print(''.join(out[-60:]))
    sys.exit(1 if failures else 0)


if __name__ == '__main__':
    main()
