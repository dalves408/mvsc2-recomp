/* What this game's own files use of Windows beyond the toolkit's win32_compat.h (port/src/win_extra.c). */
#ifndef MVC2_WIN_EXTRA_H
#define MVC2_WIN_EXTRA_H
#include <stdint.h>
#include <stddef.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <unistd.h>
#include <sched.h>
#include <errno.h>
#include <sys/types.h>
#include <sys/socket.h>
#include <sys/select.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <arpa/inet.h>
#include <netdb.h>
#ifdef __cplusplus
extern "C" {
#endif
#ifndef MAX_PATH
#define MAX_PATH 260
#endif
#define _stricmp   strcasecmp
#define _strnicmp  strncasecmp
#define _snprintf  snprintf
#define _strdup    strdup
#define _atoi64(s) strtoll((s), NULL, 10)
#define YieldProcessor() sched_yield()
/* No structured exceptions: the guarded reads are of memory that is mapped when the game runs right. */
#define __try       if (1)
#define __except(x) else
#ifndef EXCEPTION_EXECUTE_HANDLER
#define EXCEPTION_EXECUTE_HANDLER 1
#endif

/* ---- files: names may have backslashes ---- */
FILE *port_fopen(const char *path, const char *mode);
const char *port_path(const char *path, char *out, size_t n);   /* '/' for '\', and the case the disk has */
#define fopen(p, m) port_fopen((p), (m))
#define INVALID_FILE_ATTRIBUTES   0xFFFFFFFFu
#ifndef FILE_ATTRIBUTE_DIRECTORY
#define FILE_ATTRIBUTE_DIRECTORY  0x10u
#endif
#define MOVEFILE_REPLACE_EXISTING 1u
#ifndef FILE_FLAG_SEQUENTIAL_SCAN
#define FILE_FLAG_SEQUENTIAL_SCAN 0u
#endif
DWORD GetFileAttributesA(LPCSTR p);
DWORD GetFileAttributesW(LPCWSTR p);
BOOL  CreateDirectoryA(LPCSTR p, void *sa);
BOOL  CreateDirectoryW(LPCWSTR p, void *sa);
BOOL  DeleteFileA(LPCSTR p);
BOOL  DeleteFileW(LPCWSTR p);
BOOL  MoveFileExA(LPCSTR a, LPCSTR b, DWORD f);
BOOL  MoveFileExW(LPCWSTR a, LPCWSTR b, DWORD f);
BOOL  port_rmtree(LPCSTR p);
typedef struct { DWORD dwFileAttributes; FILETIME ftLastWriteTime; DWORD nFileSizeHigh, nFileSizeLow; CHAR cFileName[MAX_PATH]; } WIN32_FIND_DATAA;
typedef struct { DWORD dwFileAttributes; FILETIME ftLastWriteTime; DWORD nFileSizeHigh, nFileSizeLow; WCHAR cFileName[MAX_PATH]; } WIN32_FIND_DATAW;
HANDLE FindFirstFileA(LPCSTR pattern, WIN32_FIND_DATAA *fd);
BOOL   FindNextFileA(HANDLE h, WIN32_FIND_DATAA *fd);
HANDLE FindFirstFileW(LPCWSTR pattern, WIN32_FIND_DATAW *fd);
BOOL   FindNextFileW(HANDLE h, WIN32_FIND_DATAW *fd);
BOOL   FindClose(HANDLE h);

/* ---- the process and its environment ---- */
extern int    __argc;
extern char **__argv;
int   _putenv_s(const char *name, const char *value);           /* an empty value removes it, as on Windows */
DWORD GetEnvironmentVariableA(LPCSTR name, LPSTR out, DWORD n);
BOOL  SetEnvironmentVariableA(LPCSTR name, LPCSTR value);       /* NULL removes it */
DWORD GetModuleFileNameA(HMODULE m, LPSTR out, DWORD n);
DWORD GetModuleFileNameW(HMODULE m, LPWSTR out, DWORD n);
void  port_set_base(const char *dir);                           /* Android: the app's folder in place of the program's */
DWORD GetPrivateProfileStringA(LPCSTR sec, LPCSTR key, LPCSTR def, LPSTR out, DWORD n, LPCSTR file);
DWORD GetPrivateProfileStringW(LPCWSTR sec, LPCWSTR key, LPCWSTR def, LPWSTR out, DWORD n, LPCWSTR file);
UINT  GetPrivateProfileIntA(LPCSTR sec, LPCSTR key, int def, LPCSTR file);
BOOL  WritePrivateProfileStringA(LPCSTR sec, LPCSTR key, LPCSTR val, LPCSTR file);

typedef struct { DWORD dwNumberOfProcessors, dwPageSize; } SYSTEM_INFO;
static inline void GetSystemInfo(SYSTEM_INFO *si) { si->dwNumberOfProcessors = (DWORD)sysconf(_SC_NPROCESSORS_ONLN); si->dwPageSize = (DWORD)sysconf(_SC_PAGESIZE); }

/* ---- 16-bit text (WCHAR), as Windows has it; wide literals need -fshort-wchar ---- */
int    port_wcsicmp(const WCHAR *a, const WCHAR *b);
int    port_snwprintf(WCHAR *out, size_t n, const WCHAR *fmt, ...);   /* %s wide, %S and %hs 8-bit, the numbers */
double port_wtof(const WCHAR *s);
#define _wcsicmp   port_wcsicmp
#define _snwprintf port_snwprintf
#define _wtof      port_wtof
size_t port_w2a(const WCHAR *w, char *out, size_t n);
size_t port_a2w(const char *a, WCHAR *out, size_t n);

/* ---- Winsock's names for BSD sockets ---- */
typedef int SOCKET;
#define INVALID_SOCKET (-1)
#define SOCKET_ERROR   (-1)
typedef struct { int unused; } WSADATA;
#ifndef MAKEWORD
#define MAKEWORD(a, b) ((a) | (b) << 8)
#endif
#define WSAStartup(v, d) ((void)(d), 0)
#define WSACleanup()     0
#define closesocket      close
int  port_ioctlsocket(int s, long cmd, u_long *v);
#define ioctlsocket      port_ioctlsocket
#ifndef FIONBIO
#define FIONBIO 0x5421
#endif
#define WSAGetLastError() errno
#define WSAEWOULDBLOCK   EWOULDBLOCK
#define WSAECONNRESET    ECONNRESET
#define WSAEINTR         EINTR
#ifndef SD_BOTH
#define SD_BOTH SHUT_RDWR
#define SD_SEND SHUT_WR
#endif
#ifndef SIO_UDP_CONNRESET
#define SIO_UDP_CONNRESET 0
#endif
#ifdef __cplusplus
}
#endif
#endif
