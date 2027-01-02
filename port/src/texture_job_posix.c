/* texture_job_posix.c - the F1 menu's downloads (the hi-res textures, the Spanish mod) on Linux and Android (texture_job.h), in the game's own process.
 * What installer/texture_download.c and texture_unpack.c do on Windows: the pack pinned at build time is downloaded into
 * data/Downloads/<SHA-256> (resumable), checked, unpacked beside data/texture_pack, checked against its pinned manifest and
 * swapped in; then the download is deleted. A texture_pack that is not this pack is kept as texture_pack.previous-<n>. The mod
 * goes into mods/Latino the same way (an old one: mods/.Latino.previous-<n>).
 * The transfer is libcurl's, loaded when needed, or the app's own on Android (port_http). */
#include <dlfcn.h>
#include <errno.h>
#include <pthread.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/stat.h>
#include <sys/statvfs.h>
#include <time.h>
#include <unistd.h>
#include "7z.h"
#include "7zAlloc.h"
#include "7zCrc.h"
#include "7zFile.h"
#include "Lzma2Dec.h"
#include "sha256.h"
#include "texture_job.h"
#include "texture_payload.h"
#include "mod_payload.h"

/* win_extra.h's; windows.h and the LZMA SDK name the same types differently */
const char *port_path(const char *path, char *out, size_t n);
int port_rmtree(const char *p);
int port_pack_ours(void);                      /* pack.c */
static uint64_t GetTickCount64(void) { struct timespec t; clock_gettime(CLOCK_MONOTONIC, &t); return (uint64_t)t.tv_sec * 1000u + (uint64_t)t.tv_nsec / 1000000u; }

enum { CHECKING, DOWNLOADING, VERIFYING, EXTRACTING, INSTALLING };
static pthread_mutex_t s_mx = PTHREAD_MUTEX_INITIALIZER;
static struct job {
    volatile int state, phase, stop;
    volatile uint64_t done, total;
    char err[256];
    uint64_t rt, rd; double rate;
} s_job[TJ_PACKS];
static const struct { const char *folder, *rev, *url, *sha, *manifest, *old; uint64_t bytes, extracted; } PACK[TJ_PACKS] = {
    { "texture_pack", TP_REVISION, TP_URL_A, TP_SHA256_A, TP_MANIFEST_SHA256_A, TP_OLD_MANIFEST_SHA256_A, TP_DOWNLOAD_BYTES, TP_EXTRACTED_BYTES },
    { MP_FOLDER, MP_REVISION, MP_URL, MP_SHA256, MP_MANIFEST_SHA256, MP_OLD_MANIFEST_SHA256, MP_DOWNLOAD_BYTES, MP_EXTRACTED_BYTES } };
static __thread struct job *J;                 /* the one this thread works on */
#define P (PACK[J - s_job])

static void phase(int p, uint64_t done, uint64_t total) { pthread_mutex_lock(&s_mx); J->phase = p; J->done = J->rd = done; J->total = total; J->rate = 0; J->rt = GetTickCount64(); pthread_mutex_unlock(&s_mx); }
static int fail(const char *why) { pthread_mutex_lock(&s_mx); if (!J->err[0]) snprintf(J->err, sizeof J->err, "%s", why); pthread_mutex_unlock(&s_mx); return 0; }

/* The file is size bytes (0: any) with this SHA-256. */
static int file_is(const char *path, uint64_t size, const char *want, int show)
{
    Sha s = SHA_START;
    struct stat st;
    char hex[65];
    uint8_t *b;
    size_t n;
    FILE *f;
    if (stat(path, &st) || (size && (uint64_t)st.st_size != size) || !(f = fopen(path, "rb"))) return 0;
    if (!(b = malloc(1 << 20))) { fclose(f); return 0; }
    if (show) phase(VERIFYING, 0, size);
    while (!J->stop && (n = fread(b, 1, 1 << 20, f)) > 0) { sha_add(&s, b, n); if (show) J->done += n; }
    n = (size_t)ferror(f);
    fclose(f); free(b);
    if (n || J->stop) return 0;
    sha_hex(&s, hex);
    return !strcasecmp(hex, want);
}

/* ---- the transfer ------------------------------------------------------------------------------- */

/* Gets url from byte `from` on and calls got() for each piece (0 stops it). 0 done, 1 broken off: try again, 2 cannot
 * work here (err says why). *status is set before the first piece. */
typedef int (*HttpGot)(void *user, const void *p, size_t n, int status);
int (*port_http)(const char *url, uint64_t from, HttpGot got, void *user, char *err, size_t en);     /* the app's (Android) */

typedef struct { void *curl; int (*info)(void *, int, ...); HttpGot got; void *user; } Cu;
static size_t curl_got(char *p, size_t a, size_t b, void *user)
{
    Cu *c = user;
    long code = 0;
    c->info(c->curl, 0x200002 /* RESPONSE_CODE */, &code);
    return c->got(c->user, p, a * b, (int)code) ? a * b : 0;
}
static int http_curl(const char *url, uint64_t from, HttpGot got, void *user, char *err, size_t en)
{
    static void *lib;
    void *(*init)(void); int (*set)(void *, int, ...); int (*go)(void *); void (*end)(void *); const char *(*text)(int);
    Cu c;
    long code = 0;
    int r;
    if (!lib && !(lib = dlopen("libcurl.so.4", RTLD_NOW)) && !(lib = dlopen("libcurl-gnutls.so.4", RTLD_NOW))) { snprintf(err, en, "This system has no libcurl: install it for the download."); return 2; }
    init = dlsym(lib, "curl_easy_init"); set = dlsym(lib, "curl_easy_setopt"); go = dlsym(lib, "curl_easy_perform"); end = dlsym(lib, "curl_easy_cleanup"); text = dlsym(lib, "curl_easy_strerror");
    c.info = dlsym(lib, "curl_easy_getinfo"); c.got = got; c.user = user;
    if (!init || !set || !go || !end || !c.info || !(c.curl = init())) { snprintf(err, en, "libcurl did not start."); return 2; }
    set(c.curl, 10002 /* URL */, url);
    set(c.curl, 10018 /* USERAGENT */, "MvC2Recomp/1.0");
    set(c.curl, 20011 /* WRITEFUNCTION */, curl_got);
    set(c.curl, 10001 /* WRITEDATA */, &c);
    set(c.curl, 99 /* NOSIGNAL */, 1L);
    set(c.curl, 52 /* FOLLOWLOCATION */, 1L);
    set(c.curl, 181 /* PROTOCOLS */, 2L /* HTTPS */); set(c.curl, 182 /* REDIR_PROTOCOLS */, 2L);
    set(c.curl, 45 /* FAILONERROR */, 1L);
    set(c.curl, 78 /* CONNECTTIMEOUT */, 15L);
    set(c.curl, 19 /* LOW_SPEED_LIMIT */, 100L); set(c.curl, 20 /* LOW_SPEED_TIME */, 20L);
    if (from) set(c.curl, 30116 /* RESUME_FROM_LARGE */, (int64_t)from);
    r = go(c.curl);
    c.info(c.curl, 0x200002, &code);
    if (r) { if (code >= 400) snprintf(err, en, "The server did not provide the download (status %ld). Try again later.", code); else snprintf(err, en, "%s", text ? text(r) : "The download broke off."); fprintf(stderr, "[DOWNLOAD] curl %d, status %ld\n", r, code); }
    end(c.curl);
    return r ? 1 : 0;
}

typedef struct { FILE *f; uint64_t from; int first, full; } Dl;
static int dl_got(void *user, const void *p, size_t n, int status)
{
    Dl *d = user;
    if (J->stop) return 0;
    if (!d->first) {
        d->first = 1;
        if (d->from && status != 206) {                 /* the whole file again: never append it to a part */
            fflush(d->f);
            if (ftruncate(fileno(d->f), 0)) return 0;
            rewind(d->f); phase(DOWNLOADING, 0, P.bytes);
        }
    }
    if (J->done + n > P.bytes) { fail("The server sent an unexpected download."); return 0; }
    if (fwrite(p, 1, n, d->f) != n) { fail("The download could not be written. Is the drive full?"); return 0; }
    J->done += n;
    return 1;
}

static int download(const char *part)
{
    char why[200] = "";
    int i, r = 1;
    for (i = 0; i < 4 && !J->stop && !J->err[0]; i++) {
        struct stat st;
        Dl d = { 0 };
        if (!stat(part, &st)) { if ((uint64_t)st.st_size < P.bytes) d.from = (uint64_t)st.st_size; else unlink(part); }
        if (!(d.f = fopen(part, d.from ? "r+b" : "wb")) || fseeko(d.f, (off_t)d.from, SEEK_SET)) { if (d.f) fclose(d.f); return fail("The download could not be written. Is the drive full?"); }
        phase(DOWNLOADING, d.from, P.bytes);
        r = (port_http ? port_http : http_curl)(P.url, d.from, dl_got, &d, why, sizeof why);
        if (fclose(d.f)) return fail("The download could not be written. Is the drive full?");
        if (!r && J->done == P.bytes) return 1;
        if (r == 2) break;
        for (r = 0; r < 10 << i && !J->stop; r++) usleep(100000);
    }
    return J->stop ? 0 : fail(why[0] ? why : "The download broke off. Start it again to resume it.");
}

/* ---- the 7z archive, unpacked as a stream (installer/texture_unpack.c) ----------------------------- */

static const ISzAlloc g_alloc = { SzAlloc, SzFree }, g_tmp = { SzAllocTemp, SzFreeTemp };
#define IN_BUF  (1u << 20)
#define OUT_BUF (4u << 20)

/* A name from the archive, made a path under dest, its folders made; 0 if it could leave dest. */
static int out_path(const CSzArEx *db, UInt32 i, const char *dest, char *out, size_t n)
{
    UInt16 name[512];
    char *p, *seg;
    size_t k = strlen(dest), j;
    if (SzArEx_GetFileNameUtf16(db, i, NULL) > 512 || k + 514 > n) return 0;
    SzArEx_GetFileNameUtf16(db, i, name);
    memcpy(out, dest, k); out[k] = '/';
    seg = p = out + k + 1;
    for (j = 0; name[j]; j++) { if (name[j] < 32 || name[j] > 126 || name[j] == ':' || name[j] == '\\') return 0; *p++ = (char)name[j]; }
    *p = 0;
    if (!*seg || *seg == '/') return 0;
    for (p = seg; p; p = strchr(p, '/') ? strchr(p, '/') + 1 : NULL) if (p[0] == '.' && (p[1] == '.' || p[1] == '/' || !p[1])) return 0;
    for (p = strchr(seg, '/'); p; p = strchr(p + 1, '/')) { *p = 0; mkdir(out, 0755); *p = '/'; }
    return 1;
}

static int unpack_folder(const CSzArEx *db, UInt32 f, FILE *arc, const char *dest, Byte *in, Byte *out)
{
    const CSzAr *p = &db->db;
    const Byte *data = p->CodersData + p->FoCodersOffsets[f];
    UInt32 file = db->FolderToFile[f], end = db->FolderToFile[f + 1], crc = 0;
    UInt64 pack = p->PackPositions[p->FoStartPackStreamIndex[f] + 1] - p->PackPositions[p->FoStartPackStreamIndex[f]], left = SzAr_GetFolderUnpackSize(p, f), fleft = 0;
    SizeT ip = 0, il = 0;
    CSzData sd;
    CSzFolder fo;
    CLzma2Dec dec;
    FILE *o = NULL;
    char path[1200];
    int ok = 0;
    sd.Data = data; sd.Size = p->FoCodersOffsets[f + 1] - p->FoCodersOffsets[f];
    if (SzGetNextFolderItem(&fo, &sd) != SZ_OK || fo.NumCoders != 1 || fo.NumPackStreams != 1 || fo.Coders[0].MethodID != 0x21 || fo.Coders[0].PropsSize != 1)
        return fail("The pack uses a compression this program does not read.");
    if (fseeko(arc, (off_t)(db->dataPos + p->PackPositions[p->FoStartPackStreamIndex[f]]), SEEK_SET)) return fail("The archive could not be read.");
    Lzma2Dec_Construct(&dec);
    if (Lzma2Dec_Allocate(&dec, data[fo.Coders[0].PropsOffset], &g_alloc) != SZ_OK) return fail("Not enough memory to unpack the pack.");
    Lzma2Dec_Init(&dec);
    while (left || file < end) {
        SizeT ol = OUT_BUF, used, at = 0;
        ELzmaStatus st;
        if (J->stop) goto out;
        if (ip == il && pack) {
            il = fread(in, 1, (size_t)(pack < IN_BUF ? pack : IN_BUF), arc); ip = 0; pack -= il;
            if (!il) { fail("The archive could not be read."); goto out; }
        }
        if (ol > left) ol = (SizeT)left;
        used = il - ip;
        if (left && Lzma2Dec_DecodeToBuf(&dec, out, &ol, in + ip, &used, LZMA_FINISH_ANY, &st) != SZ_OK) { fail("The archive is damaged."); goto out; }
        if (!left) used = 0;
        if (left && !ol && !used && ip == il && !pack) { fail("The archive is cut short."); goto out; }
        ip += used; left -= ol;
        while (at < ol || (!left && file < end)) {
            size_t k;
            if (!o) {
                if (file >= end) { fail("The pack holds more data than its files."); goto out; }
                if (!out_path(db, file, dest, path, sizeof path)) { fail("The pack holds an unsafe file name."); goto out; }
                if (SzArEx_IsDir(db, file)) { mkdir(path, 0755); file++; continue; }
                if (!(o = fopen(path, "wb"))) { fail("A file could not be written."); goto out; }
                fleft = SzArEx_GetFileSize(db, file); crc = CRC_INIT_VAL;
            }
            k = (size_t)(fleft < ol - at ? fleft : ol - at);
            if (k && fwrite(out + at, 1, k, o) != k) { fail("A file could not be written. Is the drive full?"); goto out; }
            crc = CrcUpdate(crc, out + at, k); at += k; fleft -= k; J->done += k;
            if (!fleft) {
                int bad = fclose(o);
                o = NULL;
                if (bad || (SzBitWithVals_Check(&db->CRCs, file) && CRC_GET_DIGEST(crc) != db->CRCs.Vals[file])) { fail("A file failed its check while unpacking."); goto out; }
                file++;
            } else if (!left && at >= ol) { fail("The archive is cut short."); goto out; }
        }
    }
    ok = 1;
out:
    if (o) fclose(o);
    Lzma2Dec_Free(&dec, &g_alloc);
    return ok;
}

static int unpack(const char *archive, const char *dest)
{
    CFileInStream in;
    CLookToRead2 look;
    CSzArEx db;
    FILE *arc = fopen(archive, "rb");
    Byte *ib = malloc(IN_BUF), *ob = malloc(OUT_BUF);
    char path[1200];
    UInt32 f, i;
    int ok = 0;
    if (!arc || !ib || !ob || InFile_Open(&in.file, archive)) { if (arc) fclose(arc); free(ib); free(ob); return fail("The archive could not be opened."); }
    CrcGenerateTable();
    FileInStream_CreateVTable(&in);
    LookToRead2_CreateVTable(&look, False);
    look.buf = ISzAlloc_Alloc(&g_alloc, 1 << 18); look.bufSize = 1 << 18; look.realStream = &in.vt;
    LookToRead2_INIT(&look);
    SzArEx_Init(&db);
    if (!look.buf || SzArEx_Open(&db, &look.vt, &g_alloc, &g_tmp) != SZ_OK) { fail("The archive is damaged."); goto out; }
    for (f = 0; f < db.db.NumFolders; f++) if (!unpack_folder(&db, f, arc, dest, ib, ob)) goto out;
    for (i = 0; i < db.NumFiles; i++) if (db.FileToFolder[i] == (UInt32)-1) {       /* folders and empty files */
        if (!out_path(&db, i, dest, path, sizeof path)) { fail("The pack holds an unsafe file name."); goto out; }
        if (SzArEx_IsDir(&db, i)) mkdir(path, 0755); else { FILE *o = fopen(path, "wb"); if (o) fclose(o); }
    }
    ok = 1;
out:
    SzArEx_Free(&db, &g_alloc);
    ISzAlloc_Free(&g_alloc, look.buf);
    File_Close(&in.file);
    fclose(arc); free(ib); free(ob);
    return ok;
}

/* ---- the job --------------------------------------------------------------------------------------- */

static int current(const char *dir) { char p[1200]; snprintf(p, sizeof p, "%s/manifest.txt", dir); return file_is(p, 0, P.manifest, 0); }

/* The folder a pack's own folder goes into: the textures' is the data folder (on the SD card, with the game files), the mod's the mods folder. */
static void home_of(int pack, char *out, size_t n)
{
    extern const char *mvc2_data_dir(void), *port_storage_big(void);
    extern void mvc2_mods_path(char *out, size_t n);
    char m[600];
    if (pack == TJ_MOD) { mvc2_mods_path(m, sizeof m); port_path(m, out, n); }
    else port_path(port_storage_big()[0] ? port_storage_big() : mvc2_data_dir(), out, n);
}
static int install(void)
{
    extern const char *mvc2_data_dir(void), *port_storage_big(void);
    int mod = J == &s_job[TJ_MOD];
    char data[600], home[600], pack[700], cache[800], part[900], bin[900], stage[700], staged[800], old[800];
    struct statvfs vf;
    struct stat st;
    int had, known = 0;
    port_path(port_storage_big()[0] ? port_storage_big() : mvc2_data_dir(), data, sizeof data);       /* the SD card, with the game files */
    home_of(mod ? TJ_MOD : TJ_TEXTURES, home, sizeof home); mkdir(home, 0755);
    snprintf(pack, sizeof pack, "%s/%s", home, P.folder);
    if (current(pack)) return 1;
    snprintf(cache, sizeof cache, "%s/Downloads", data); mkdir(cache, 0755);
    snprintf(cache, sizeof cache, "%s/Downloads/%s", data, P.sha); mkdir(cache, 0755);
    snprintf(part, sizeof part, "%s/texture.bin.part", cache); snprintf(bin, sizeof bin, "%s/texture.bin", cache);
    if (!statvfs(data, &vf) && (uint64_t)vf.f_bavail * vf.f_frsize < P.bytes + P.extracted + (64u << 20) && stat(bin, &st)) { char t[120]; snprintf(t, sizeof t, "Not enough free space: this needs about %d MB while it installs.", (int)((P.bytes + P.extracted) / 1000000) + 1); return fail(t); }
    if (!file_is(bin, P.bytes, P.sha, 1)) {
        if (J->stop) return 0;
        unlink(bin);
        if (!file_is(part, P.bytes, P.sha, 1)) {
            if (J->stop || !download(part)) return 0;
            if (!file_is(part, P.bytes, P.sha, 1)) {
                if (J->stop) return 0;
                unlink(part);
                return fail("The download failed its check. Start it again for a fresh download.");
            }
        }
        if (rename(part, bin)) return fail("The download could not be written.");
    }
    snprintf(stage, sizeof stage, "%s/.%s-stage", home, mod ? "mod" : "texture"); snprintf(staged, sizeof staged, "%s/%s", stage, P.folder);
    port_rmtree(stage);
    if (mkdir(stage, 0755)) return fail("The folder could not be written to.");
    phase(EXTRACTING, 0, P.extracted);
    if (!unpack(bin, stage)) { port_rmtree(stage); return 0; }
    phase(INSTALLING, 0, 0);
    if (!current(staged)) { port_rmtree(stage); return J->stop ? 0 : fail("The unpacked files failed their check."); }
    had = !stat(pack, &st);
    if (had) {
        snprintf(part, sizeof part, "%s/manifest.txt", pack); known = file_is(part, 0, P.old, 0);       /* revision 1, as it was installed; anything else is kept */
        snprintf(old, sizeof old, "%s/%s%s.previous-%d", home, mod ? "." : "", P.folder, (int)getpid());      /* the dot: not one of the mods in the menu */
        if (rename(pack, old)) { port_rmtree(stage); return fail("The old folder could not be moved."); }
    }
    if (rename(staged, pack)) { if (had) rename(old, pack); port_rmtree(stage); return fail("The new files could not be moved into place."); }
    port_rmtree(stage);
    if (had && known) port_rmtree(old);
    unlink(bin); rmdir(cache);
    return 1;
}

static void *job(void *u)
{
    int ok;
    J = (struct job *)u;
    ok = install();
    fprintf(stderr, "[%s] %s%s\n", J == &s_job[TJ_MOD] ? "MOD" : "TEXTURES", ok ? "installed" : J->stop && !J->err[0] ? "stopped" : "failed: ", ok ? "" : J->err);
    J->state = ok ? TJ_DONE : J->stop && !J->err[0] ? TJ_STOPPED : TJ_FAILED;
    return NULL;
}

void tj_start(int pack)
{
    pthread_t t;
    J = &s_job[pack];
    if (J->state == TJ_RUNNING) return;
    J->err[0] = 0; J->stop = 0;
    if (pack == TJ_TEXTURES && !port_pack_ours()) { fail("This device's graphics cannot show the hi-res textures."); J->state = TJ_FAILED; return; }
    phase(CHECKING, 0, 0);
    J->state = TJ_RUNNING;
    if (pthread_create(&t, NULL, job, J)) { fail("The download could not be started."); J->state = TJ_FAILED; return; }
    pthread_detach(t);
}
void tj_stop(int pack) { if (s_job[pack].state == TJ_RUNNING) s_job[pack].stop = 1; }
int  tj_state(int pack) { return s_job[pack].state; }
/* The revision installed; asked for at every picture the menu draws, so read again only now and then. */
static int installed(int pack)
{
    static int rev[TJ_PACKS];
    static uint64_t at[TJ_PACKS];
    char p[800];
    if (at[pack] && GetTickCount64() - at[pack] < 2000) return rev[pack];
    at[pack] = GetTickCount64() | 1;
    home_of(pack, p, 600); strcat(p, "/"); strcat(p, PACK[pack].folder); strcat(p, "/README.txt");
    return rev[pack] = tj_revision(p);
}
int  tj_there(int pack) { return s_job[pack].state == TJ_DONE || installed(pack) > 0; }
int  tj_update(int pack) { return s_job[pack].state != TJ_DONE && installed(pack) > 0 && installed(pack) < atoi(PACK[pack].rev); }
int  tj_mb(int pack) { return (int)((PACK[pack].bytes + 500000) / 1000000); }

int tj_permille(int pack)
{
    struct job *J = &s_job[pack];
    uint64_t d = J->done, t = J->total;
    if (J->state != TJ_RUNNING || !t || J->phase == CHECKING || J->phase == INSTALLING) return -1;
    return (int)(d >= t ? 1000 : d * 1000 / t);
}
void tj_short(int pack, char *out, size_t n)
{
    struct job *J = &s_job[pack];
    static const char *const W[] = { "Downloading", "Downloading", "Checking", "Unpacking", "Installing" };
    int pm = tj_permille(pack);
    if (pm >= 0) snprintf(out, n, "%s %d%%", W[J->phase], pm / 10); else snprintf(out, n, "%s", W[J->phase]);
}
void tj_text(int pack, char *out, size_t n)
{
    struct job *J = &s_job[pack];
    pthread_mutex_lock(&s_mx);
    if (J->state == TJ_IDLE) snprintf(out, n, "Not installed");
    else if (J->state == TJ_DONE) snprintf(out, n, "Installed");
    else if (J->state == TJ_STOPPED) snprintf(out, n, "Stopped. Start it again to resume the download.");
    else if (J->state == TJ_FAILED) snprintf(out, n, "Failed: %s", J->err[0] ? J->err : "unknown error");
    else {
        uint64_t d = J->done, t = J->total, now = GetTickCount64();
        double pct = t ? (double)(d > t ? t : d) * 100.0 / (double)t : 0.0;
        if (now - J->rt >= 1000) { double r = (double)(d > J->rd ? d - J->rd : 0) * 1000.0 / (double)(now - J->rt); J->rate = J->rate ? J->rate * 0.6 + r * 0.4 : r; J->rt = now; J->rd = d; }
        if (J->phase == DOWNLOADING && J->rate > 0) snprintf(out, n, "Downloading %.0f%% (%.0f / %.0f MB, %.1f MB/s)", pct, d / 1e6, t / 1e6, J->rate / 1e6);
        else if (J->phase == DOWNLOADING) snprintf(out, n, "Downloading %.0f%% (%.0f / %.0f MB)", pct, d / 1e6, t / 1e6);
        else if (J->phase == VERIFYING) snprintf(out, n, "Checking the download %.0f%%", pct);
        else if (J->phase == EXTRACTING) snprintf(out, n, "Unpacking %.0f%%", pct);
        else snprintf(out, n, J->phase == INSTALLING ? "Installing" : "Starting");
    }
    pthread_mutex_unlock(&s_mx);
}
