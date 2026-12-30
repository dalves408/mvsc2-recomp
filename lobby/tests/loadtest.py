"""Load test for the lobby server (docs/LOBBY.md): many fake people, no game.

    python lobby/tests/loadtest.py --server <mvc2_lobby(.exe)> [--port 7498] [--steps 16,50,200,500,1000] [--secs 20]
    python lobby/tests/loadtest.py --connect <host:port> ...      (a server already running, with test_unlimited=1)

Two fake players start a match; the host sends inputs like a game does (60 frames a second, in batches of 6). Fake
spectators join step by step; each checks that every frame arrives, in order and unchanged, and measures how long
after the host sent it. Five of them chat once a second each, and everyone measures how long the messages take. For
each step it prints the spectator delay, the chat delay, lost frames, the bandwidth the server sends, and (for a
server it started) the server's CPU and memory.
"""
import argparse, asyncio, os, shutil, statistics, struct, subprocess, sys, tempfile, time
import wait_up

ap = argparse.ArgumentParser()
ap.add_argument('--server')
ap.add_argument('--connect')
ap.add_argument('--port', type=int, default=7498)
ap.add_argument('--steps', default='16,50,200,500,1000')
ap.add_argument('--secs', type=float, default=20)
ap.add_argument('--chatters', type=int, default=5)
args = ap.parse_args()

BUILD = 'aa11bb22'
FB = 4                      # bytes a frame (two pads)
BATCH = 6                   # frames a batch: 10 batches a second
now = time.perf_counter


def frame_bytes(f):
    return bytes(((f * 7 + j) & 0xFF) for j in range(FB))


class Stats:
    def reset(self):
        self.lag = []
        self.chat = []
        self.lost = 0
        self.bad = 0
        self.bytes = 0
        self.t0 = now()


st = Stats()
st.reset()
sent_at = {}                # first frame of a batch -> when the host sent it
nclients = 0


class Person:
    def __init__(self, name, role='spec'):
        global nclients
        nclients += 1
        self.name = name
        self.role = role
        self.install = '%032x' % (0xF00D000000 + nclients)
        self.next = 0           # the next frame expected
        self.match = None
        self.go = asyncio.Event()

    async def start(self, host, port):
        self.r, self.w = await asyncio.open_connection(host, port)
        self.send('H', 'proto=1\nbuild=%s\nid=%s\nname=%s\nport=7000' % (BUILD, self.install, self.name))
        asyncio.ensure_future(self.reader())

    def send(self, t, p=b''):
        if isinstance(p, str):
            p = p.encode()
        self.w.write(struct.pack('<I', len(p) + 1) + t.encode() + p)

    async def reader(self):
        try:
            while True:
                h = await self.r.readexactly(4)
                n = struct.unpack('<I', h)[0]
                d = await self.r.readexactly(n)
                st.bytes += n + 4
                t, p = chr(d[0]), d[1:]
                if t == 'P':
                    self.send('P', p)
                elif t == 'G':
                    kv = dict(l.split('=', 1) for l in p.decode().split('\n') if '=' in l)
                    self.match = int(kv['match'])
                    self.go.set()
                elif t == 'I':
                    self.on_inputs(p)
                elif t == 'C' and self.role == 'spec':
                    i = p.find(b'text=t=')
                    if i >= 0:
                        st.chat.append(now() - float(p[i + 7:].split(b' ')[0]))
                elif t in 'EK':
                    print('  %s refused or kicked: %s' % (self.name, p.decode(errors='replace')))
                    return
        except (asyncio.IncompleteReadError, ConnectionError, OSError):
            pass

    def on_inputs(self, p):
        match, first, cnt, fb = struct.unpack('<IIHH', p[:12])
        if first > self.next:
            st.lost += first - self.next
        elif first < self.next:
            return
        for i in range(cnt):
            f = first + i
            if p[12 + i * fb:12 + i * fb + fb] != frame_bytes(f):
                st.bad += 1
        self.next = first + cnt
        t = sent_at.get(first)
        if t is not None and cnt <= BATCH:      # a live batch (catch-up batches are bigger)
            st.lag.append(now() - t)


async def host_loop(host):
    f = 0
    t = now()
    while True:
        data = b''.join(frame_bytes(f + i) for i in range(BATCH))
        sent_at[f] = now()
        host.send('I', struct.pack('<IIHH', host.match, f, BATCH, FB) + data)
        f += BATCH
        t += BATCH / 60.0
        await asyncio.sleep(max(0, t - now()))


async def chat_loop(p, k):
    await asyncio.sleep(k * 0.2)
    while True:
        p.send('C', 't=%f from %s' % (now(), p.name))
        await asyncio.sleep(1.0)


def pct(a, q):
    if not a:
        return float('nan')
    a = sorted(a)
    return a[min(len(a) - 1, int(q * len(a)))]


async def main():
    srv = None
    data = None
    proc = None
    if args.server:
        data = tempfile.mkdtemp(prefix='mvc2lobby_load_')
        srv = subprocess.Popen([args.server, '--data', data, '--port', str(args.port)], stdin=subprocess.PIPE,
                               stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL, text=True)
        wait_up.port(args.port)
        srv.stdin.write('set test_unlimited 1\n')
        srv.stdin.flush()
        try:
            import psutil
            proc = psutil.Process(srv.pid)
            proc.cpu_percent(None)
        except Exception:
            proc = None
        host, port = '127.0.0.1', args.port
    else:
        host, port = args.connect.rsplit(':', 1)
        port = int(port)
    try:
        p1, p2 = Person('P1', 'player'), Person('P2', 'player')
        await p1.start(host, port)
        await p2.start(host, port)
        await asyncio.sleep(0.2)
        p1.send('R')
        await asyncio.sleep(0.1)
        p2.send('R')
        await asyncio.wait_for(p1.go.wait(), 5)
        asyncio.ensure_future(host_loop(p1))
        specs = []
        print('%7s %12s %12s %12s %6s %6s %10s %8s %9s' % ('people', 'spec p50 ms', 'spec p99 ms', 'chat p99 ms', 'lost',
                                                           'bad', 'out KB/s', 'srv CPU', 'srv MB'))
        for n in [int(x) for x in args.steps.split(',')]:
            while len(specs) < n:
                s = Person('S%d' % len(specs))
                await s.start(host, port)
                specs.append(s)
                if len(specs) <= args.chatters:
                    asyncio.ensure_future(chat_loop(s, len(specs)))
                if len(specs) % 50 == 0:
                    await asyncio.sleep(0.05)
            await asyncio.sleep(3)                  # settle: joins done, catch-up sent
            st.reset()
            if proc:
                proc.cpu_percent(None)
            await asyncio.sleep(args.secs)
            dt = now() - st.t0
            cpu = proc.cpu_percent(None) if proc else float('nan')
            mem = proc.memory_info().rss / 1e6 if proc else float('nan')
            behind = sum(1 for s in specs if s.next < max(sent_at) - 60)
            print('%7d %12.1f %12.1f %12.1f %6d %6d %10.0f %7.1f%% %9.1f%s' % (
                n + 2, pct(st.lag, .5) * 1e3, pct(st.lag, .99) * 1e3, pct(st.chat, .99) * 1e3, st.lost, st.bad,
                st.bytes / dt / 1024, cpu, mem, ('  (%d spectators over 1 s behind)' % behind) if behind else ''))
            sys.stdout.flush()
    finally:
        if srv:
            try:
                srv.stdin.write('quit\n')
                srv.stdin.flush()
                srv.wait(timeout=5)
            except Exception:
                srv.kill()
            shutil.rmtree(data, ignore_errors=True)


asyncio.run(main())
