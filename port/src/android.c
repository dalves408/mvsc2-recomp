/* android.c - Android's side of the port (port/android): the folder the app keeps its things in, a room's game as a
 * service's process, this app started again, downloads. */
#ifdef __ANDROID__
#include <windows.h>
#include <SDL3/SDL.h>
#include <SDL3/SDL_main.h>
#include <jni.h>
#include <android/native_window_jni.h>
#include <fcntl.h>
#include <poll.h>
#include <signal.h>
#include <stdlib.h>
#include <string.h>
#include "port.h"
#include "share.h"

extern char **environ;
extern int mvc2_port_main(int argc, char **argv);
static JavaVM *s_vm;
static jclass s_act, s_nat, s_rep, s_fil, s_str;
static char s_dir[1024];
int port_status_fd = -1;                /* a room's game: its number, and at the end its code, for the room (proc.c) */

JNIEXPORT jint JNI_OnLoad(JavaVM *vm, void *u)
{
    JNIEnv *e;
    (void)u;
    s_vm = vm;
    if ((*vm)->GetEnv(vm, (void **)&e, JNI_VERSION_1_6) != JNI_OK) return -1;
    s_act = (*e)->NewGlobalRef(e, (*e)->FindClass(e, "org/mvc2/recomp/GameActivity"));
    s_nat = (*e)->NewGlobalRef(e, (*e)->FindClass(e, "org/mvc2/recomp/Native"));
    s_rep = (*e)->NewGlobalRef(e, (*e)->FindClass(e, "org/mvc2/recomp/Report"));
    s_fil = (*e)->NewGlobalRef(e, (*e)->FindClass(e, "org/mvc2/recomp/Files"));
    s_str = (*e)->NewGlobalRef(e, (*e)->FindClass(e, "java/lang/String"));
    return JNI_VERSION_1_6;
}

/* The calling thread's; *mine: it was not one of Java's, and must leave again. */
static JNIEnv *env_get(int *mine)
{
    JNIEnv *e = NULL;
    *mine = 0;
    if ((*s_vm)->GetEnv(s_vm, (void **)&e, JNI_VERSION_1_6) == JNI_OK) return e;
    *mine = (*s_vm)->AttachCurrentThread(s_vm, &e, NULL) == JNI_OK;
    return *mine ? e : NULL;
}
static void env_done(JNIEnv *e, int mine)
{
    if ((*e)->ExceptionCheck(e)) { (*e)->ExceptionDescribe(e); (*e)->ExceptionClear(e); }
    if (mine) (*s_vm)->DetachCurrentThread(s_vm);
}
static jobjectArray strings(JNIEnv *e, char *const *v, int n)
{
    jobjectArray a = (*e)->NewObjectArray(e, n, s_str, NULL);
    int i;
    for (i = 0; a && i < n; i++) { jstring s = (*e)->NewStringUTF(e, v[i]); (*e)->SetObjectArrayElement(e, a, i, s); (*e)->DeleteLocalRef(e, s); }
    return a;
}
static char *utf(JNIEnv *e, jstring s) { const char *c = s ? (*e)->GetStringUTFChars(e, s, NULL) : NULL; char *r = strdup(c ? c : ""); if (c) (*e)->ReleaseStringUTFChars(e, s, c); return r; }

static void begin(JNIEnv *e, jstring base, jobjectArray env)
{
    char *b = utf(e, base);
    int i, n = env ? (*e)->GetArrayLength(e, env) : 0;
    snprintf(s_dir, sizeof s_dir, "%s", b);
    free(b);
    port_set_base(s_dir);
    chdir(s_dir);
    setenv("HOME", s_dir, 1);
    for (i = 0; i < n; i++) {
        jstring s = (jstring)(*e)->GetObjectArrayElement(e, env, i);
        char *t = utf(e, s), *q = strchr(t, '=');
        if (q) { *q = 0; setenv(t, q + 1, 1); }
        free(t); (*e)->DeleteLocalRef(e, s);
    }
#ifndef MVC2_RELEASE
    {   /* a developer's build: what it says, in a file */
        char p[1100], o[1110];
        int f;
        snprintf(p, sizeof p, "%s/%s", s_dir, port_status_fd >= 0 ? "game.log" : "out.log");
        snprintf(o, sizeof o, "%s.old", p); rename(p, o);       /* a crash's report, when the room has started the game again */
        if ((f = open(p, O_WRONLY | O_CREAT | O_TRUNC | O_APPEND, 0644)) >= 0) { dup2(f, 1); dup2(f, 2); close(f); }
    }
#endif
}

JNIEXPORT void JNICALL Java_org_mvc2_recomp_Native_setup(JNIEnv *e, jclass c, jstring base, jobjectArray env)
{
    (void)c;
    unsetenv("MVC2_SHARE");
    begin(e, base, env);
}

JNIEXPORT void JNICALL Java_org_mvc2_recomp_Native_pausing(JNIEnv *e, jclass c)
{
    extern void port_window_pausing(void);
    (void)e; (void)c;
    port_window_pausing();
}

JNIEXPORT void JNICALL Java_org_mvc2_recomp_Native_fresh(JNIEnv *e, jclass c)
{
    extern void port_window_fresh(void);
    (void)e; (void)c;
    port_window_fresh();
}

JNIEXPORT void JNICALL Java_org_mvc2_recomp_Native_keyboard(JNIEnv *e, jclass c, jint px)
{
    extern void port_window_keyboard(int px);
    (void)e; (void)c;
    port_window_keyboard((int)px);
}
JNIEXPORT void JNICALL Java_org_mvc2_recomp_Native_layer(JNIEnv *e, jclass c, jint n)
{
    extern void port_window_layer(uint32_t n);
    (void)e; (void)c;
    port_window_layer((uint32_t)n);
}
JNIEXPORT void JNICALL Java_org_mvc2_recomp_Native_surface(JNIEnv *e, jclass c, jobject s, jint n)
{
    extern void port_window_surface(ANativeWindow *w, uint32_t n);
    ANativeWindow *w = s ? ANativeWindow_fromSurface(e, s) : NULL;
    (void)c;
    if (w) port_window_surface(w, (uint32_t)n);
}

JNIEXPORT int SDL_main(int argc, char **argv) { return mvc2_port_main(argc, argv); }

/* fds: the room's pipe to read, the one to write, the shared memory, the status. */
JNIEXPORT void JNICALL Java_org_mvc2_recomp_Native_runGame(JNIEnv *e, jclass c, jstring base, jobjectArray args, jobjectArray env, jintArray fds)
{
    static char *argv[64];
    static char pipes[40];
    char t[16];
    jint f[4] = { -1, -1, -1, -1 };
    int i, n = (*e)->GetArrayLength(e, args);
    (void)c;
    (*e)->GetIntArrayRegion(e, fds, 0, 4, f);
    port_status_fd = f[3];
    if (write(port_status_fd, &(int){ (int)getpid() }, 4) != 4) _exit(1);
    begin(e, base, env);
    snprintf(t, sizeof t, "%d", f[2]);
    setenv("MVC2_SHARE", t, 1);
    for (i = 0; i < n && i < 63; i++) argv[i] = utf(e, (jstring)(*e)->GetObjectArrayElement(e, args, i));
    snprintf(pipes, sizeof pipes, "%d,%d,1", f[0], f[1]);
    for (i = 1; argv[i] && argv[i + 1]; i++) if (!strcmp(argv[i], "--lobby-child")) argv[i + 1] = pipes;
    SDL_SetMainReady();
    mvc2_port_main(n, argv);
    TerminateProcess(GetCurrentProcess(), 0);
}

static char **own_env(int *n)
{
    int i, k = 0;
    char **v;
    for (i = 0; environ[i]; i++) {}
    v = (char **)calloc((size_t)i + 1, sizeof *v);
    for (i = 0; environ[i]; i++) if ((!strncmp(environ[i], "MVC2_", 5) && strncmp(environ[i], "MVC2_SHARE=", 11)) || !strncmp(environ[i], "RECOMP_", 7) || !strncmp(environ[i], "LOCALAPPDATA=", 13)) v[k++] = environ[i];
    *n = k;
    return v;
}

/* A room's game: its process number, once it has told it; 0: it did not start. *st: where its end shows. */
int port_android_game(char *const *argv, int argc, int rd, int wr, int share, int *st)
{
    int p[2], mine, ne, ok = 0, pid = 0;
    char **ev = own_env(&ne);
    JNIEnv *e;
    if (pipe2(p, O_CLOEXEC)) { free(ev); return 0; }
    if ((e = env_get(&mine)) != NULL) {
        jint f[4] = { rd, wr, share, p[1] };
        jintArray a = (*e)->NewIntArray(e, 4);
        (*e)->SetIntArrayRegion(e, a, 0, 4, f);
        ok = (*e)->CallStaticBooleanMethod(e, s_act, (*e)->GetStaticMethodID(e, s_act, "game", "([Ljava/lang/String;[Ljava/lang/String;[I)Z"), strings(e, argv, argc), strings(e, ev, ne), a);
        env_done(e, mine);
    }
    free(ev);
    close(p[1]);
    if (ok) {
        struct pollfd q = { p[0], POLLIN, 0 };
        if (poll(&q, 1, 15000) != 1 || read(p[0], &pid, 4) != 4) pid = 0;
    }
    if (!pid) { fprintf(stderr, "[ANDROID] the game's process did not start\n"); close(p[0]); return 0; }
    *st = p[0];
    return pid;
}

/* This app again, with these arguments, when this process has ended. */
int port_android_again(char *const *argv, int argc)
{
    int mine, ne, ok = 0;
    char **ev = own_env(&ne);
    JNIEnv *e = env_get(&mine);
    if (e) {
        ok = (*e)->CallStaticBooleanMethod(e, s_act, (*e)->GetStaticMethodID(e, s_act, "again", "([Ljava/lang/String;[Ljava/lang/String;)Z"), strings(e, argv + 1, argc - 1), strings(e, ev, ne));
        env_done(e, mine);
    }
    free(ev);
    return ok;
}

/* The chat box was opened: the keyboard learns which kind of text it takes. */
void port_android_typing(void)
{
    int mine;
    JNIEnv *e = env_get(&mine);
    if (!e) return;
    (*e)->CallStaticVoidMethod(e, s_act, (*e)->GetStaticMethodID(e, s_act, "typing", "()V"));
    env_done(e, mine);
}

/* The keyboard brings the system's bars along: away with them again. */
void port_android_immersive(void)
{
    int mine;
    JNIEnv *e = env_get(&mine);
    if (!e) return;
    (*e)->CallStaticVoidMethod(e, s_act, (*e)->GetStaticMethodID(e, s_act, "immersive", "()V"));
    env_done(e, mine);
}

/* The menu's "Screen rotation": 0 sideways only, 1 as the player holds it once it was held sideways, 2 at once. */
void port_android_turn(int how)
{
    int mine;
    JNIEnv *e = env_get(&mine);
    if (!e) return;
    (*e)->CallStaticVoidMethod(e, s_act, (*e)->GetStaticMethodID(e, s_act, "turn", "(I)V"), (jint)how);
    env_done(e, mine);
}

/* The menu's "Open music folder" and "Open border folder": in Android's Files app (Files.java). */
void port_android_folder(const char *top)
{
    int mine;
    JNIEnv *e = env_get(&mine);
    if (!e) return;
    (*e)->CallStaticBooleanMethod(e, s_fil, (*e)->GetStaticMethodID(e, s_fil, "open", "(Ljava/lang/String;)Z"), (*e)->NewStringUTF(e, top));
    env_done(e, mine);
}

/* The menu's "Report a problem": the logs in one file, on Android's share screen (Report.java). */
void port_android_report(void)
{
    extern void mvc2_diag_flush(void);
    int mine;
    JNIEnv *e;
    fprintf(stderr, "[REPORT] the player asked for a problem report\n");
    mvc2_diag_flush();
    if (!(e = env_get(&mine))) return;
    (*e)->CallStaticVoidMethod(e, s_rep, (*e)->GetStaticMethodID(e, s_rep, "send", "()V"));
    env_done(e, mine);
}

void port_fatal(const char *text)
{
    int mine;
    JNIEnv *e;
    fprintf(stderr, "%s\n", text); fflush(stderr);
    if (!s_vm || !(e = env_get(&mine))) return;
    (*e)->CallStaticVoidMethod(e, s_act, (*e)->GetStaticMethodID(e, s_act, "say", "(Ljava/lang/String;)V"), (*e)->NewStringUTF(e, text));
    env_done(e, mine);
    SDL_Delay(3500);
}

/* ---- the texture pack's download (texture_job_posix.c) ---- */
typedef int (*HttpGot)(void *user, const void *p, size_t n, int status);
extern int (*port_http)(const char *url, uint64_t from, HttpGot got, void *user, char *err, size_t en);
typedef struct { HttpGot got; void *user; } Get;
JNIEXPORT jboolean JNICALL Java_org_mvc2_recomp_Native_httpGot(JNIEnv *e, jclass c, jlong user, jbyteArray p, jint n, jint status)
{
    Get *g = (Get *)(uintptr_t)user;
    jbyte *b = (*e)->GetByteArrayElements(e, p, NULL);
    int ok = b && g->got(g->user, b, (size_t)n, status);
    (void)c;
    if (b) (*e)->ReleaseByteArrayElements(e, p, b, JNI_ABORT);
    return (jboolean)(ok != 0);
}
static int http_java(const char *url, uint64_t from, HttpGot got, void *user, char *err, size_t en)
{
    Get g = { got, user };
    int mine, r = 1;
    JNIEnv *e = env_get(&mine);
    if (!e) { snprintf(err, en, "The download did not start."); return 2; }
    r = (*e)->CallStaticIntMethod(e, s_nat, (*e)->GetStaticMethodID(e, s_nat, "http", "(Ljava/lang/String;JJ)I"), (*e)->NewStringUTF(e, url), (jlong)from, (jlong)(uintptr_t)&g);
    env_done(e, mine);
    return r;
}
__attribute__((constructor)) static void hook(void) { port_http = http_java; }
#endif
