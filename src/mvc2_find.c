/* mvc2_find.c -- looks for lobby rooms (lobby/mvc2_lobby.c) on this PC's networks, for the F1 menu's Network tab.
 *
 * A room answers "MVQ1" + a 4-byte nonce on its UDP port (7400 unless told otherwise) with "MVQR", the nonce, and
 * name=, players=, max=, port= lines. The search asks:
 *   - this PC (127.0.0.1);
 *   - each network adapter's broadcast address, and on a network of up to 1024 addresses (a home LAN, ZeroTier's
 *     usual /24) every address on it, since a broadcast does not reach every server;
 *   - on a bigger one (a VPN: Tailscale's and NetBird's 100.64.0.0/10, Hamachi's 25/8, Radmin's 26/8) the PCs this one
 *     already knows there (the neighbour table), and the lists of Tailscale (tailscale status --json) and NetBird
 *     (netbird status --json) when installed. ZeroTier, Hamachi, Radmin and SoftEther also pass the broadcasts.
 * A server heard on several of this PC's networks is listed once (its reply's id=), at the address others can use
 * too. Twice, 700 ms apart, then it listens until 2.2 s have passed. One search at a time, on its own thread.
 *
 * The public server is asked too. Its address is built in scrambled (CMakeLists.txt, generated/mvc2_pubsrv.h) and is
 * never shown or logged: everywhere else it is the name the server gives itself (its lobby.ini name=, remembered in
 * settings.ini [lobby] public_name; "public" until it has answered once): the room list, the address line,
 * settings.ini, --lobby, the logs. mvc2_public_resolve turns that name, or the word "public", into the address only
 * where a socket needs it (mvc2_room.c connect_to,
 * mvc2_netplay.c lob_init). MVC2_PUBLIC_SERVER in the environment stands in for it (a test server), "off" for none.
 * When it answers it is listed first, so the F1 menu's address line gets it when nothing else was typed.
 */
#include <winsock2.h>
#include <ws2tcpip.h>
#include <iphlpapi.h>
#include <windows.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#pragma comment(lib, "iphlpapi.lib")
#pragma comment(lib, "ws2_32.lib")

#define FIND_MAX    16
#define TARGET_MAX  6000

typedef struct { char addr[64], name[64], id[24]; int players, max, rank, pub; } Found;   /* name: a room's, up to 63 */

static CRITICAL_SECTION s_cs;
static volatile LONG s_init, s_state;          /* 0 never, 1 searching, 2 done */
static Found s_found[FIND_MAX];
static int s_nfound;
static uint32_t s_targets[TARGET_MAX];         /* IPv4, network order */
static int s_ntargets;
static int s_port = 7400;
static struct sockaddr_in s_pub_to;            /* the public server, looked up at the search's start (0: none) */

#ifdef MVC2_HAVE_PUBSRV
#include "mvc2_pubsrv.h"
#endif
#define PUBLIC_WORD "public"         /* the public server before it has told its name, and always understood */

/* The public server's name as it last gave it (settings.ini [lobby] public_name), read once. */
static SRWLOCK s_pub_lock = SRWLOCK_INIT;
static char s_pub_name[64];
static int s_pub_name_read;
static void ini_file(char *out, size_t n)
{
    extern const char *mvc2_data_dir(void);
    snprintf(out, n, "%s\\settings.ini", mvc2_data_dir());
}
static void pub_name(char *out, size_t n)
{
    AcquireSRWLockExclusive(&s_pub_lock);
    if (!s_pub_name_read) {
        char ini[MAX_PATH];
        ini_file(ini, sizeof ini);
        GetPrivateProfileStringA("lobby", "public_name", "", s_pub_name, sizeof s_pub_name, ini);
        s_pub_name_read = 1;
    }
    snprintf(out, n, "%s", s_pub_name[0] ? s_pub_name : PUBLIC_WORD);
    ReleaseSRWLockExclusive(&s_pub_lock);
}
/* The public server answered with this name: remembered, and a saved address that named it before follows it. */
static void pub_name_heard(const char *name)
{
    char old[64], ini[MAX_PATH], saved[64];
    if (!name[0] || strlen(name) >= sizeof s_pub_name) return;
    pub_name(old, sizeof old);
    if (!strcmp(old, name)) return;
    AcquireSRWLockExclusive(&s_pub_lock);
    snprintf(s_pub_name, sizeof s_pub_name, "%s", name);
    ReleaseSRWLockExclusive(&s_pub_lock);
    ini_file(ini, sizeof ini);
    WritePrivateProfileStringA("lobby", "public_name", name, ini);
    GetPrivateProfileStringA("lobby", "server", "", saved, sizeof saved, ini);
    if (!_stricmp(saved, old) || !_stricmp(saved, PUBLIC_WORD)) WritePrivateProfileStringA("lobby", "server", name, ini);
}

/* The public server's real address into out; 0 if there is none. */
static int public_addr(char *out, size_t n)
{
    const char *v = getenv("MVC2_PUBLIC_SERVER");
    if (v) { if (!*v || !_stricmp(v, "off")) return 0; snprintf(out, n, "%s", v); return 1; }
#ifdef MVC2_HAVE_PUBSRV
    {
        size_t i;
        if (n <= MVC2_PUBSRV_LEN) return 0;
        for (i = 0; i < MVC2_PUBSRV_LEN; i++) out[i] = (char)(MVC2_PUBSRV_E[i] ^ MVC2_PUBSRV_K[i] ^ ((i * 37 + 11) & 255));
        out[i] = 0;
        return 1;
    }
#else
    (void)out; (void)n;
    return 0;
#endif
}

/* The public server as the player sees it: its name, or "" when this build has none. */
const char *mvc2_public_server(void)
{
    static char name[64];
    char a[64];
    int ok = public_addr(a, sizeof a);
    SecureZeroMemory(a, sizeof a);
    if (!ok) return "";
    pub_name(name, sizeof name);
    return name;
}

/* An address as typed into the one a socket uses: the public server's name or "public" (any case, maybe with :port)
 * becomes its address; anything else is copied. Never log what it gives for those. */
static size_t names_public(const char *addr, const char *name)   /* the length of name if addr is it (maybe :port) */
{
    size_t k = strlen(name);
    return !_strnicmp(addr, name, k) && (addr[k] == 0 || addr[k] == ':') ? k : 0;
}
void mvc2_public_resolve(const char *addr, char *out, size_t n)
{
    char name[64];
    size_t k;
    pub_name(name, sizeof name);
    k = names_public(addr, name);
    if (!k) k = names_public(addr, PUBLIC_WORD);
    if (k && public_addr(out, n)) {
        if (addr[k] == ':' && !strchr(out, ':')) snprintf(out + strlen(out), n - strlen(out), "%s", addr + k);
        return;
    }
    snprintf(out, n, "%s", addr);
}

/* Looks the public server up (IPv4) into s_pub_to; 0 if there is none or it has no address. */
static int public_lookup(void)
{
    char p[64], host[64], port[8] = "7400";
    const char *c;
    struct addrinfo hints, *res = NULL;
    int ok;
    memset(&s_pub_to, 0, sizeof s_pub_to);
    if (!public_addr(p, sizeof p)) return 0;
    c = strrchr(p, ':');
    if (c && c != p && !strchr(c + 1, ']')) {
        snprintf(host, sizeof host, "%.*s", (int)(c - p), p);
        snprintf(port, sizeof port, "%s", c + 1);
    } else snprintf(host, sizeof host, "%s", p);
    memset(&hints, 0, sizeof hints);
    hints.ai_family = AF_INET;
    hints.ai_socktype = SOCK_DGRAM;
    ok = !getaddrinfo(host, port, &hints, &res) && res;
    if (ok) { memcpy(&s_pub_to, res->ai_addr, sizeof s_pub_to); freeaddrinfo(res); }
    else fprintf(stderr, "[FIND] the public server cannot be looked up (no internet?)\n");
    SecureZeroMemory(p, sizeof p); SecureZeroMemory(host, sizeof host);
    return ok;
}

static void add_target(uint32_t ip)
{
    int i;
    if (!ip) return;
    for (i = 0; i < s_ntargets; i++) if (s_targets[i] == ip) return;
    if (s_ntargets < TARGET_MAX) s_targets[s_ntargets++] = ip;
}

/* A VPN's own command line tool (in Program Files) run with args: its output, or NULL (free it). */
static char *vpn_cli(const char *rel, const char *args)
{
    char exe[MAX_PATH], cmd[MAX_PATH + 40];
    const char *pf = getenv("ProgramFiles");
    SECURITY_ATTRIBUTES sa = { sizeof sa, NULL, TRUE };
    HANDLE rd = NULL, wr = NULL;
    STARTUPINFOA si;
    PROCESS_INFORMATION pi;
    char *buf;
    size_t n = 0, cap = 1 << 20;
    DWORD t0 = GetTickCount(), got;
#ifdef _WIN32
    snprintf(exe, sizeof exe, "%s\\%s", pf ? pf : "C:\\Program Files", rel);
#else
    (void)pf;
    snprintf(exe, sizeof exe, "/usr/bin/%s", rel[0] == 'T' ? "tailscale" : "netbird");
#endif
    if (GetFileAttributesA(exe) == INVALID_FILE_ATTRIBUTES) return NULL;
    if (!CreatePipe(&rd, &wr, &sa, 0)) return NULL;
    SetHandleInformation(rd, HANDLE_FLAG_INHERIT, 0);
    memset(&si, 0, sizeof si);
    si.cb = sizeof si;
    si.dwFlags = STARTF_USESTDHANDLES;
    si.hStdOutput = wr; si.hStdError = NULL; si.hStdInput = NULL;
    snprintf(cmd, sizeof cmd, "\"%s\" %s", exe, args);
    if (!CreateProcessA(exe, cmd, NULL, NULL, TRUE, CREATE_NO_WINDOW, NULL, NULL, &si, &pi)) { CloseHandle(rd); CloseHandle(wr); return NULL; }
    CloseHandle(wr);
    buf = (char *)malloc(cap + 1);
    while (buf && GetTickCount() - t0 < 3000) {
        DWORD avail = 0;
        if (!PeekNamedPipe(rd, NULL, 0, NULL, &avail, NULL)) break;      /* closed: it has finished */
        if (!avail) { if (WaitForSingleObject(pi.hProcess, 20) == WAIT_OBJECT_0 && !PeekNamedPipe(rd, NULL, 0, NULL, &avail, NULL)) break; continue; }
        if (avail > cap - n) avail = (DWORD)(cap - n);
        if (!avail || !ReadFile(rd, buf + n, avail, &got, NULL) || !got) break;
        n += got;
    }
    TerminateProcess(pi.hProcess, 0);                  /* finished by now, or stuck */
    CloseHandle(pi.hProcess); CloseHandle(pi.hThread); CloseHandle(rd);
    if (buf) buf[n] = 0;
    return buf;
}

/* "a.b.c.d" (maybe "/nn" after it) at s, just after a quote: as a target. */
static int add_quoted_ip(const char *s)
{
    unsigned a, b, c, d;
    char tail;
    if (sscanf(s, "%u.%u.%u.%u%c", &a, &b, &c, &d, &tail) == 5 && (tail == '"' || tail == '/') && a < 256 && b < 256 && c < 256 && d < 256) {
        add_target(htonl((a << 24) | (b << 16) | (c << 8) | d));
        return 1;
    }
    return 0;
}

/* The VPNs that pass no broadcasts and whose networks are too big to ask every address: the PCs their tools list.
 * Tailscale: the IPv4 address of each "TailscaleIPs" list in `tailscale status --json`; NetBird: each "netbirdIp" in
 * `netbird status --json`. (ZeroTier, Hamachi, Radmin and SoftEther pass broadcasts, and small networks are asked
 * address by address.) */
static void vpn_peers(void)
{
    char *buf = vpn_cli("Tailscale\\tailscale.exe", "status --json");
    if (buf) {
        const char *p = buf;
        int k = 0;
        while ((p = strstr(p, "\"TailscaleIPs\"")) != NULL) {
            const char *e = strchr(p, ']');
            const char *q = strchr(p, '[');
            p += 14;
            if (!q || !e || q > e) continue;
            while (q < e) {                            /* the list's IPv4 address (the other is IPv6) */
                const char *s = strchr(q, '"');
                if (!s || s > e) break;
                if (add_quoted_ip(s + 1)) { k++; break; }
                q = strchr(s + 1, '"');
                if (!q) break;
                q++;
            }
        }
        fprintf(stderr, "[FIND] Tailscale lists %d PCs\n", k);
        free(buf);
    }
    if ((buf = vpn_cli("Netbird\\netbird.exe", "status --json")) != NULL) {
        const char *p = buf;
        int k = 0;
        while ((p = strstr(p, "\"netbirdIp\"")) != NULL) {
            const char *s = strchr(p + 11, '"');
            p += 11;
            if (s && add_quoted_ip(s + 1)) k++;
        }
        fprintf(stderr, "[FIND] NetBird lists %d PCs\n", k);
        free(buf);
    }
}

/* Who to ask: see the top. bcast gets the broadcast addresses. */
static int make_targets(uint32_t *bcast, int bmax)
{
    ULONG sz = 32 * 1024;
    IP_ADAPTER_ADDRESSES *aa = NULL, *a;
    int nb = 0, big = 0, i;
    s_ntargets = 0;
    add_target(htonl(0x7F000001));
    for (i = 0; i < 3; i++) {
        ULONG r;
        aa = (IP_ADAPTER_ADDRESSES *)malloc(sz);
        if (!aa) return 0;
        r = GetAdaptersAddresses(AF_INET, GAA_FLAG_SKIP_ANYCAST | GAA_FLAG_SKIP_MULTICAST | GAA_FLAG_SKIP_DNS_SERVER, NULL, aa, &sz);
        if (r == NO_ERROR) break;
        free(aa); aa = NULL;
        if (r != ERROR_BUFFER_OVERFLOW) return 0;
    }
    if (!aa) return 0;
    for (a = aa; a; a = a->Next) {
        IP_ADAPTER_UNICAST_ADDRESS *u;
        if (a->OperStatus != IfOperStatusUp || a->IfType == IF_TYPE_SOFTWARE_LOOPBACK) continue;
        for (u = a->FirstUnicastAddress; u; u = u->Next) {
            uint32_t ip, mask, net, h, hosts;
            int pl = u->OnLinkPrefixLength;
            if (u->Address.lpSockaddr->sa_family != AF_INET || pl < 1 || pl > 32) continue;
            ip = ntohl(((struct sockaddr_in *)u->Address.lpSockaddr)->sin_addr.s_addr);
            if ((ip >> 16) == 0xA9FE) continue;        /* 169.254: no network there */
            mask = pl == 32 ? 0xFFFFFFFFu : ~((1u << (32 - pl)) - 1);
            net = ip & mask;
            hosts = ~mask;
            if (pl <= 30 && nb < bmax) bcast[nb++] = htonl(net | hosts);
            if (pl >= 22) {
                for (h = 1; h < hosts; h++) if ((net | h) != ip) add_target(htonl(net | h));
            } else big = 1;
            fprintf(stderr, "[FIND] %ls: %u.%u.%u.%u/%d%s\n", a->FriendlyName, ip >> 24, ip >> 16 & 255, ip >> 8 & 255, ip & 255, pl,
                    pl >= 22 ? "" : " (too big to ask every address: known PCs only)");
        }
    }
    free(aa);
    if (big) {                                         /* the PCs this one has talked to on the big networks */
        MIB_IPNET_TABLE2 *t = NULL;
        if (GetIpNetTable2(AF_INET, &t) == NO_ERROR && t) {
            ULONG k;
            for (k = 0; k < t->NumEntries; k++) {
                MIB_IPNET_ROW2 *r = &t->Table[k];
                uint32_t ip = ntohl(r->Address.Ipv4.sin_addr.s_addr);
                if (r->State == NlnsUnreachable || r->State == NlnsIncomplete) continue;
                if ((ip >> 28) == 0xE || ip == 0xFFFFFFFFu || (ip & 255) == 255) continue;   /* multicast, broadcast */
                add_target(r->Address.Ipv4.sin_addr.s_addr);
            }
            FreeMibTable(t);
        }
    }
    vpn_peers();
    return nb;
}

static void parse_reply(const char *t, const struct sockaddr_in *from)
{
    Found f;
    const char *p;
    int i, port = s_port;
    uint32_t ip = ntohl(from->sin_addr.s_addr);
    memset(&f, 0, sizeof f);
    for (p = t; *p; ) {
        const char *e = strchr(p, '\n');
        size_t len = e ? (size_t)(e - p) : strlen(p);
        char line[128];
        if (len >= sizeof line) len = sizeof line - 1;
        memcpy(line, p, len); line[len] = 0;
        if (!strncmp(line, "name=", 5)) snprintf(f.name, sizeof f.name, "%s", line + 5);
        else if (!strncmp(line, "players=", 8)) f.players = atoi(line + 8);
        else if (!strncmp(line, "max=", 4)) f.max = atoi(line + 4);
        else if (!strncmp(line, "port=", 5)) port = atoi(line + 5);
        else if (!strncmp(line, "id=", 3)) snprintf(f.id, sizeof f.id, "%s", line + 3);
        p = e ? e + 1 : p + len;
    }
    if (port == 7400) snprintf(f.addr, sizeof f.addr, "%u.%u.%u.%u", ip >> 24, ip >> 16 & 255, ip >> 8 & 255, ip & 255);
    else snprintf(f.addr, sizeof f.addr, "%u.%u.%u.%u:%d", ip >> 24, ip >> 16 & 255, ip >> 8 & 255, ip & 255, port);
    if (!f.name[0]) snprintf(f.name, sizeof f.name, "MvC2 room");
    if (s_pub_to.sin_family && from->sin_addr.s_addr == s_pub_to.sin_addr.s_addr && from->sin_port == s_pub_to.sin_port) {
        pub_name_heard(f.name);
        snprintf(f.addr, sizeof f.addr, "%s", f.name);     /* its name, never its address */
        f.pub = 1;
    }
    /* The address to keep when one server answers on several (this PC's LAN, VPN and virtual adapters): a home
     * network's first, then a VPN's or a public one, then 172.16/12 (Hyper-V's and WSL's switches), this PC last. */
    {
        uint32_t a = ip >> 24, b = ip >> 16 & 255;
        f.rank = f.pub ? 4 : a == 127 ? 0 : (a == 172 && b >= 16 && b < 32) ? 1 : (a == 192 && b == 168) || a == 10 ? 3 : 2;
    }
    EnterCriticalSection(&s_cs);
    for (i = 0; i < s_nfound; i++) {
        Found *o = &s_found[i];
        int same = !strcmp(o->addr, f.addr)
                || (f.id[0] && !strcmp(o->id, f.id))
                || (!f.id[0] && !o->id[0] && (o->rank == 0) != (f.rank == 0) && !strcmp(o->name, f.name) && o->players == f.players);
        if (same) { if (f.rank > o->rank) *o = f; break; }
    }
    if (i == s_nfound && s_nfound < FIND_MAX) s_found[s_nfound++] = f;
    for (i = 1; i < s_nfound; i++)                  /* the public server first */
        if (s_found[i].pub && !s_found[0].pub) { Found t = s_found[0]; s_found[0] = s_found[i]; s_found[i] = t; }
    LeaveCriticalSection(&s_cs);
}

static DWORD WINAPI find_thread(LPVOID unused)
{
    SOCKET s;
    uint32_t bc[32];
    int nb, i, round, yes = 1;
    uint8_t q[8];
    DWORD t0, nonce = GetTickCount() ^ (GetCurrentProcessId() << 16);
    (void)unused;
    nb = make_targets(bc, 32);
    public_lookup();
    memcpy(q, "MVQ1", 4);
    memcpy(q + 4, &nonce, 4);
    s = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
    if (s == INVALID_SOCKET) { InterlockedExchange(&s_state, 2); return 0; }
    setsockopt(s, SOL_SOCKET, SO_BROADCAST, (const char *)&yes, sizeof yes);
    {
        u_long nbio = 1;
        ioctlsocket(s, FIONBIO, &nbio);
    }
    fprintf(stderr, "[FIND] looking for rooms on port %d: %d addresses, %d broadcasts\n", s_port, s_ntargets, nb);
    t0 = GetTickCount();
    for (round = 0; round < 2; round++) {
        struct sockaddr_in to;
        DWORD until = t0 + (round ? 2200 : 700);
        memset(&to, 0, sizeof to);
        to.sin_family = AF_INET;
        to.sin_port = htons((u_short)s_port);
        to.sin_addr.s_addr = INADDR_BROADCAST;
        sendto(s, (const char *)q, 8, 0, (struct sockaddr *)&to, sizeof to);
        for (i = 0; i < nb; i++) { to.sin_addr.s_addr = bc[i]; sendto(s, (const char *)q, 8, 0, (struct sockaddr *)&to, sizeof to); }
        if (s_pub_to.sin_family) sendto(s, (const char *)q, 8, 0, (struct sockaddr *)&s_pub_to, sizeof s_pub_to);
        for (i = 0; i < s_ntargets; i++) {
            to.sin_addr.s_addr = s_targets[i];
            sendto(s, (const char *)q, 8, 0, (struct sockaddr *)&to, sizeof to);
            if ((i & 127) == 127) Sleep(2);            /* a /22 is a thousand: spread them a little */
        }
        while ((int)(until - GetTickCount()) > 0) {
            char b[512];
            struct sockaddr_in from;
            int fl = sizeof from, n = recvfrom(s, b, sizeof b - 1, 0, (struct sockaddr *)&from, &fl);
            if (n < 0) { Sleep(10); continue; }
            if (n < 8 || memcmp(b, "MVQR", 4) || memcmp(b + 4, &nonce, 4)) continue;
            b[n] = 0;
            parse_reply(b + 8, &from);
        }
    }
    closesocket(s);
    fprintf(stderr, "[FIND] %d room%s found\n", s_nfound, s_nfound == 1 ? "" : "s");
    InterlockedExchange(&s_state, 2);
    return 0;
}

/* Starts a search (port: the rooms' UDP port, 0 for 7400); one at a time. */
void mvc2_find_start(int port)
{
    HANDLE th;
    if (InterlockedCompareExchange(&s_init, 1, 0) == 0) {
        WSADATA w;
        WSAStartup(MAKEWORD(2, 2), &w);
        InitializeCriticalSection(&s_cs);
    }
    if (s_state == 1) return;
    s_port = port > 0 && port < 65536 ? port : 7400;
    EnterCriticalSection(&s_cs);
    s_nfound = 0;
    LeaveCriticalSection(&s_cs);
    InterlockedExchange(&s_state, 1);
    th = CreateThread(NULL, 0, find_thread, NULL, 0, NULL);
    if (th) CloseHandle(th); else InterlockedExchange(&s_state, 2);
}

int mvc2_find_state(void) { return (int)s_state; }

int mvc2_find_count(void)
{
    int n;
    if (!s_init) return 0;
    EnterCriticalSection(&s_cs);
    n = s_nfound;
    LeaveCriticalSection(&s_cs);
    return n;
}

/* Room i: its address (as --lobby takes it) and a line about it. */
int mvc2_find_get(int i, char *addr, size_t an, char *desc, size_t dn)
{
    int ok = 0;
    if (!s_init) return 0;
    EnterCriticalSection(&s_cs);
    if (i >= 0 && i < s_nfound) {
        Found *f = &s_found[i];
        if (addr) snprintf(addr, an, "%s", f->addr);
        if (desc) {
            if (f->max > 0) snprintf(desc, dn, "%s (%d/%d)", f->name, f->players, f->max);
            else snprintf(desc, dn, "%s (%d)", f->name, f->players);
        }
        ok = 1;
    }
    LeaveCriticalSection(&s_cs);
    return ok;
}
