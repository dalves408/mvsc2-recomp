/* port_proc.h - other processes, pipes and this PC's networks, as the room and the menus use them (port/src/proc.c). */
#ifndef MVC2_PORT_PROC_H
#define MVC2_PORT_PROC_H
#ifdef __cplusplus
extern "C" {
#endif
typedef struct { DWORD nLength; void *lpSecurityDescriptor; BOOL bInheritHandle; } SECURITY_ATTRIBUTES;
typedef struct { HANDLE hProcess, hThread; DWORD dwProcessId, dwThreadId; } PROCESS_INFORMATION;
typedef struct { DWORD cb, dwFlags; WORD wShowWindow; HANDLE hStdInput, hStdOutput, hStdError; } STARTUPINFOA, STARTUPINFOW;
typedef void *LPPROC_THREAD_ATTRIBUTE_LIST;
typedef struct { STARTUPINFOW StartupInfo; LPPROC_THREAD_ATTRIBUTE_LIST lpAttributeList; } STARTUPINFOEXW;
typedef struct { struct { DWORD LimitFlags; } BasicLimitInformation; } JOBOBJECT_EXTENDED_LIMIT_INFORMATION;
#define STARTF_USESTDHANDLES 0x100u
#define STARTF_USESHOWWINDOW 1u
#define HANDLE_FLAG_INHERIT 1u
#define EXTENDED_STARTUPINFO_PRESENT 0x80000u
#ifndef CREATE_SUSPENDED
#define CREATE_SUSPENDED 4u
#endif
#define CREATE_NO_WINDOW 0x08000000u
#define BELOW_NORMAL_PRIORITY_CLASS 0x4000u
#define PROC_THREAD_ATTRIBUTE_HANDLE_LIST 0x20002u
#define JobObjectExtendedLimitInformation 9
#define JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE 0x2000u
#ifndef SYNCHRONIZE
#define SYNCHRONIZE 0x100000u
#endif
#define STD_INPUT_HANDLE  ((DWORD)-10)
#define STD_OUTPUT_HANDLE ((DWORD)-11)
#define STD_ERROR_HANDLE  ((DWORD)-12)
#define FILE_TYPE_DISK 1u
#define FILE_TYPE_PIPE 3u
BOOL  CreatePipe(HANDLE *rd, HANDLE *wr, SECURITY_ATTRIBUTES *sa, DWORD size);
BOOL  PeekNamedPipe(HANDLE h, void *buf, DWORD n, DWORD *got, DWORD *avail, DWORD *left);
BOOL  CreateProcessW(LPCWSTR exe, LPWSTR cmd, void *a, void *b, BOOL inherit, DWORD flags, void *env, LPCWSTR dir, STARTUPINFOW *si, PROCESS_INFORMATION *pi);
BOOL  CreateProcessA(LPCSTR exe, LPSTR cmd, void *a, void *b, BOOL inherit, DWORD flags, void *env, LPCSTR dir, STARTUPINFOA *si, PROCESS_INFORMATION *pi);
BOOL  GetExitCodeProcess(HANDLE h, DWORD *code);
BOOL  port_terminate_process(HANDLE h, UINT code);
#define TerminateProcess port_terminate_process
HANDLE OpenProcess(DWORD access, BOOL inherit, DWORD pid);
HANDLE CreateJobObjectA(void *sa, LPCSTR name);
BOOL  TerminateJobObject(HANDLE job, UINT code);
static inline BOOL SetInformationJobObject(HANDLE j, int k, void *p, DWORD n) { (void)j; (void)k; (void)p; (void)n; return TRUE; }
static inline BOOL AssignProcessToJobObject(HANDLE j, HANDLE p) { (void)j; (void)p; return TRUE; }
static inline BOOL SetHandleInformation(HANDLE h, DWORD m, DWORD f) { (void)h; (void)m; (void)f; return TRUE; }
static inline BOOL GetHandleInformation(HANDLE h, DWORD *f) { (void)h; *f = HANDLE_FLAG_INHERIT; return TRUE; }
static inline BOOL InitializeProcThreadAttributeList(void *l, DWORD n, DWORD f, SIZE_T *sz) { (void)n; (void)f; *sz = 16; return l != NULL; }
static inline BOOL UpdateProcThreadAttribute(void *l, DWORD f, DWORD_PTR a, void *v, SIZE_T n, void *p, SIZE_T *r) { (void)l; (void)f; (void)a; (void)v; (void)n; (void)p; (void)r; return TRUE; }
static inline void DeleteProcThreadAttributeList(void *l) { (void)l; }
HANDLE GetStdHandle(DWORD which);
static inline DWORD GetFileType(HANDLE h) { (void)h; return FILE_TYPE_DISK; }      /* a game started here always writes where this one does */
LPWSTR  GetCommandLineW(void);
LPSTR   GetCommandLineA(void);
LPWSTR *CommandLineToArgvW(LPCWSTR cmd, int *argc);
static inline void *LocalFree(void *p) { free(p); return NULL; }
void port_child_args(int argc, char **argv);                    /* the handles a game was started with, as this process has them */

/* ---- wide text ---- */
size_t   port_wcslen(const WCHAR *s);
WCHAR   *port_wcsncat(WCHAR *d, const WCHAR *s, size_t n);
WCHAR   *port_wcsrchr(const WCHAR *s, WCHAR c);
int      port_fprintf(FILE *f, const char *fmt, ...);           /* %ls: the game's 16-bit text */
#undef wcslen
#undef wcsncat
#undef wcsrchr
#define wcslen  port_wcslen
#define wcsncat port_wcsncat
#define wcsrchr port_wcsrchr
#define fprintf port_fprintf

/* ---- random numbers ---- */
typedef int HCRYPTPROV;
#define PROV_RSA_FULL 1
#define CRYPT_VERIFYCONTEXT 0xF0000000u
#define BCRYPT_USE_SYSTEM_PREFERRED_RNG 2
BOOL port_random(void *p, size_t n);
#define CryptAcquireContextA(p, a, b, c, d) (*(p) = 1, TRUE)
#define CryptGenRandom(p, n, b) port_random((b), (n))
#define CryptReleaseContext(p, f) ((void)(p))
#define BCryptGenRandom(a, p, n, f) ((void)port_random((p), (n)), 0)

/* ---- networks ---- */
#ifndef NO_ERROR
#define NO_ERROR 0
#endif
#ifndef ERROR_BUFFER_OVERFLOW
#define ERROR_BUFFER_OVERFLOW 111
#endif
#define GAA_FLAG_SKIP_ANYCAST 2
#define GAA_FLAG_SKIP_MULTICAST 4
#define GAA_FLAG_SKIP_DNS_SERVER 8
#define IfOperStatusUp 1
#define IF_TYPE_SOFTWARE_LOOPBACK 24
#define NlnsUnreachable 0
#define NlnsIncomplete 1
#define NlnsReachable 5
typedef struct IP_ADAPTER_UNICAST_ADDRESS { struct IP_ADAPTER_UNICAST_ADDRESS *Next; struct { struct sockaddr *lpSockaddr; } Address; BYTE OnLinkPrefixLength; struct sockaddr_in in; } IP_ADAPTER_UNICAST_ADDRESS;
typedef struct IP_ADAPTER_ADDRESSES { struct IP_ADAPTER_ADDRESSES *Next; WCHAR *FriendlyName; IP_ADAPTER_UNICAST_ADDRESS *FirstUnicastAddress; int OperStatus, IfType; IP_ADAPTER_UNICAST_ADDRESS one; WCHAR name[24]; } IP_ADAPTER_ADDRESSES;
typedef struct { struct { struct sockaddr_in Ipv4; } Address; int State; } MIB_IPNET_ROW2;
typedef struct { ULONG NumEntries; MIB_IPNET_ROW2 Table[1]; } MIB_IPNET_TABLE2;
ULONG GetAdaptersAddresses(ULONG family, ULONG flags, void *r, IP_ADAPTER_ADDRESSES *out, ULONG *size);
ULONG GetIpNetTable2(int family, MIB_IPNET_TABLE2 **out);
static inline void FreeMibTable(void *p) { free(p); }
#ifndef SO_EXCLUSIVEADDRUSE
#define SO_EXCLUSIVEADDRUSE 0x7FFF0001                          /* a port is always exclusive here */
#endif
int port_setsockopt(int s, int level, int opt, const void *v, socklen_t n);   /* time-outs in milliseconds, as Winsock has them */
#define setsockopt port_setsockopt
#ifdef __cplusplus
}
#endif
#endif
