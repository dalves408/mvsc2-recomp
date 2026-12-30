"""Tests for the server's updater (lobby_update.c): a stand-in for GitHub, and as the new version this program itself with
another version number in it.

    python lobby/tests/test_update.py <path to mvc2_server_cli.exe | mvc2_lobby> [lobby port] [web port]
"""
import hashlib, http.server, io, json, os, platform, shutil, subprocess, sys, tempfile, threading, time, zipfile
import wait_up
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
EXE = sys.argv[1]
PORT = int(sys.argv[2]) if len(sys.argv) > 2 else 7467
WEB = int(sys.argv[3]) if len(sys.argv) > 3 else 7466
sys.argv = [sys.argv[0], EXE, str(PORT), str(WEB)]
import test_web as W
W.WEB = WEB
check, failures = W.check, W.failures
NT = os.name == 'nt'
NEW = b'9.9.9'


def main():
    have = subprocess.run([EXE, '--version'], capture_output=True, text=True).stdout.split()[1]
    check(len(have) == 5, 'the program says its version (%s)' % have)
    raw = open(EXE, 'rb').read()
    new = raw.replace(have.encode(), NEW).replace('.'.join(have.split('.')).encode('utf-16le'), NEW.decode().encode('utf-16le'))
    if os.environ.get('NEW_FILE'):                       # an AppImage is packed: its 9.9.9 is made beforehand
        new = open(os.environ['NEW_FILE'], 'rb').read()
    root = tempfile.mkdtemp(prefix='mvc2upd_')
    prog = os.path.join(root, 'prog')
    os.mkdir(prog)
    exe = os.path.join(prog, 'mvc2_server_cli.exe' if NT else 'MvC2 Server.AppImage')
    shutil.copy(EXE, exe)
    if NT:
        b = io.BytesIO()
        with zipfile.ZipFile(b, 'w', zipfile.ZIP_DEFLATED) as z:
            z.writestr('mvc2_recomp.exe', b'the game')
            z.writestr('mvc2_server.exe', new)
            z.writestr('mvc2_server_cli.exe', new)
        name, blob = 'MvC2-v9.9.9-Windows-x64.zip', b.getvalue()
    else:
        name, blob = 'MvC2-Server-%s.AppImage' % platform.machine(), new
    rel = {'tag': 'v' + have, 'digest': hashlib.sha256(blob).hexdigest(), 'blob': blob, 'asked': []}

    class H(http.server.BaseHTTPRequestHandler):
        def log_message(self, *a):
            pass

        def do_GET(self):
            rel['asked'].append((self.path, dict(self.headers)))
            if self.path.endswith('/releases/latest'):
                body = json.dumps({'url': 'x', 'tag_name': rel['tag'], 'name': 'The release', 'assets': [
                    {'url': 'x', 'name': 'other.zip', 'uploader': {'login': 'someone'}, 'size': 3, 'digest': 'sha256:' + '0' * 64, 'browser_download_url': 'http://x/other.zip'},
                    {'url': 'x', 'name': name, 'uploader': {'login': 'someone'}, 'size': len(blob), 'digest': 'sha256:' + rel['digest'], 'browser_download_url': 'http://x/' + name}]}).encode()
            elif self.path.endswith('/releases/download/v9.9.9/' + name):
                body = rel['blob']
            else:
                self.send_error(404)
                return
            self.send_response(200)
            self.send_header('Content-Length', str(len(body)))
            self.end_headers()
            self.wfile.write(body)
    gh = http.server.ThreadingHTTPServer(('127.0.0.1', 0), H)
    threading.Thread(target=gh.serve_forever, daemon=True).start()
    env = dict(os.environ, MVC2_LOBBY_ADMIN_PASSWORD=W.PW, MVC2_LOBBY_WEB_PORT=str(WEB), MVC2_LOBBY_UPDATE_URL='http://127.0.0.1:%d' % gh.server_port)
    if not NT:
        env['APPIMAGE'] = exe
    log = open(os.path.join(root, 'log'), 'w')
    srv = subprocess.Popen([exe, '--data', os.path.join(root, 'data'), '--port', str(PORT)] + ([] if NT else ['-cli']), stdin=subprocess.PIPE, stdout=log, stderr=subprocess.STDOUT, env=env)
    wait_up.port(WEB)
    w = W.Web()
    try:
        check(w.login('operator', W.PW) == 200, 'the operator signs in')

        def upd(until=None, timeout=25):
            end = time.time() + timeout
            while True:
                try:
                    u = w.json('/api/state')[1]['update']
                    if until is None or until(u):
                        return u
                except (OSError, TypeError, KeyError):
                    u = {}
                if time.time() > end:
                    return u
                time.sleep(0.2)
        settled = lambda u: u['state'] in ('newest', 'newer', 'failed')
        check(upd()['version'] == have and not upd()['newer'], 'the page has the version')
        check(w.act(a='upd_go')[0] != 200, 'nothing to update to yet')
        w.act(a='upd_check')
        u = upd(settled)
        check(u['state'] == 'newest' and not u['newer'], 'the same version on GitHub: nothing newer')
        q = rel['asked'][0]
        check(q[1].get('User-Agent') == 'mvc2-server' and '?' not in q[0], 'the request says nothing about this server')
        rel['tag'] = 'v9.9.9'
        w.act(a='upd_check')
        time.sleep(.3)
        u = upd(settled)
        check(u['state'] == 'newer' and u['latest'] == '9.9.9' and u['newer'], 'a newer version is seen')
        w.act(a='acct_add', name='mod', password='mod-pass-12', stats=1)
        mo = W.Web(); mo.login('mod', 'mod-pass-12')
        check(mo.act(a='upd_go')[0] != 200 and 'update' not in mo.json('/api/state')[1], 'only the operator updates')

        print('downloads that must not be used')
        before = open(exe, 'rb').read()
        rel['blob'] = blob[:-10] + b'0123456789'
        w.act(a='upd_go'); time.sleep(.3)
        u = upd(settled)
        check(u['state'] == 'failed' and 'SHA-256' in u['error'], 'a file that is not the one listed is refused')
        rel['blob'] = blob[:1000]
        w.act(a='upd_go'); time.sleep(.3)
        u = upd(settled)
        check(u['state'] == 'failed', 'a file cut short is refused')
        check(open(exe, 'rb').read() == before and os.listdir(prog) == [os.path.basename(exe)], 'nothing was changed')
        if not NT:
            bad = b'#!/bin/sh\nexit 1\n'
            good = rel['digest']
            rel['blob'], rel['digest'] = bad, hashlib.sha256(bad).hexdigest()
            w.act(a='upd_check'); time.sleep(.3); upd(settled)
            w.act(a='upd_go'); time.sleep(.3)
            u = upd(settled)
            check(u['state'] == 'failed' and 'does not start' in u['error'] and open(exe, 'rb').read() == before, 'a version that does not start here is not put in')
            rel['digest'] = good
            w.act(a='upd_check'); time.sleep(.3); upd(settled)

        print('the update')
        rel['blob'] = blob
        r = w.act(a='upd_go')
        check(r[0] == 200, 'it starts')
        u = upd(lambda u: u.get('version') == '9.9.9')
        check(u.get('version') == '9.9.9', 'the server is back as the new version, the page still signed in')
        check(open(exe, 'rb').read() == new and open(exe + '.old', 'rb').read() == before, 'the program is the new one, the old one is kept beside it')
        left = [f for f in os.listdir(os.path.join(root, 'data')) if f.startswith('update')]
        check(not left, 'no download is left over %s' % left)
        check('updated the server from %s to 9.9.9' % have in open(os.path.join(root, 'data', 'actions.log')).read(), 'the action log says so')
        if not NT:
            check(srv.poll() is None, 'it is still the same process, as a service manager wants')
    finally:
        if failures:
            log.flush()
            print(open(os.path.join(root, 'log')).read()[-2500:])
        if NT:
            subprocess.run(['powershell', '-NoProfile', '-Command', "Get-Process mvc2_server_cli -ErrorAction SilentlyContinue | Where-Object { $_.Path -eq '%s' } | Stop-Process -Force" % exe])
        if srv.poll() is None:
            srv.kill()
        srv.wait()
        log.close()
        time.sleep(.5)
        shutil.rmtree(root, ignore_errors=True)
    print('%d failed' % len(failures) if failures else 'all passed')
    return 1 if failures else 0


if __name__ == '__main__':
    sys.exit(main())
