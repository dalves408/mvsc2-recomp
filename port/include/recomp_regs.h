/* The recompiled game's registers on 64-bit Android, included before everything else (port/CMakeLists.txt).
 *
 * Elsewhere each register is a thread-local variable. An Android app is a library that is loaded late, and there every
 * use of a thread-local variable calls the dynamic linker (tlsdesc_resolver_dynamic): a fifth to a third of the game
 * thread's time. Here the registers are one structure per thread, whose address is kept in the slot Android's C library
 * leaves to apps (TLS_SLOT_APP, number 2, since Android 10, our oldest). Reading it is two instructions, and the compiler
 * does it once a function: the assembly below names no memory, so it counts as a value that never changes, which holds
 * from the moment a thread has its structure.
 *
 * RECOMP_REGS_READY: the generated code, which only runs on threads whose registers have been set up by the runtime. */
#ifndef PORT_RECOMP_REGS_H
#define PORT_RECOMP_REGS_H
#if defined(__ANDROID__) && defined(__aarch64__) && !defined(__ASSEMBLER__)
#include <stdint.h>
#define RECOMP_REGS_SLOT 1
#ifdef __cplusplus
extern "C" {
#endif
#ifndef RECOMP_MMX_DEFINED
#define RECOMP_MMX_DEFINED
typedef union RecompMmx {
    int8_t   b[8];
    uint8_t  ub[8];
    int16_t  w[4];
    uint16_t uw[4];
    int32_t  d[2];
    uint32_t ud[2];
    uint64_t q;
} RecompMmx;
#endif
#ifndef RECOMP_XMM_DEFINED
#define RECOMP_XMM_DEFINED
typedef union RecompXmm {
    float    f[4];
    double   d[2];
    uint32_t u[4];
    int32_t  i[4];
    uint64_t q[2];
} RecompXmm;
#endif
/* r_: the generated code has macros named eax, esp and so on. */
typedef struct RecompRegs {
    uint32_t r_eax, r_ecx, r_edx, r_esp, r_ebx, r_esi, r_edi, r_ebp, r_seh_ebp, r_fs_base, r_eflags, r_mxcsr;
    int r_df, r_fp_top, r_fp_cmp;
    uint16_t r_fp_control_word, r_fp_cc;
    double r_fp_stack[8];
    RecompXmm r_xmm[8];
    RecompMmx r_mm[8];
} RecompRegs;
RecompRegs *recomp_regs_init(void);     /* this thread's, made on first use (port/src/regs_android.c) */
static inline __attribute__((always_inline)) RecompRegs *recomp_regs(void)
{
    RecompRegs *r;
    __asm__("mrs %0, tpidr_el0\n\tldr %0, [%0, #16]" : "=r"(r));
#ifndef RECOMP_REGS_READY
    if (__builtin_expect(!r, 0)) r = recomp_regs_init();
#endif
    return r;
}
#ifdef __cplusplus
}
#endif
#define g_eax (recomp_regs()->r_eax)
#define g_ecx (recomp_regs()->r_ecx)
#define g_edx (recomp_regs()->r_edx)
#define g_esp (recomp_regs()->r_esp)
#define g_ebx (recomp_regs()->r_ebx)
#define g_esi (recomp_regs()->r_esi)
#define g_edi (recomp_regs()->r_edi)
#define g_ebp (recomp_regs()->r_ebp)
#define g_seh_ebp (recomp_regs()->r_seh_ebp)
#define g_fs_base (recomp_regs()->r_fs_base)
#define g_eflags (recomp_regs()->r_eflags)
#define g_mxcsr (recomp_regs()->r_mxcsr)
#define g_df (recomp_regs()->r_df)
#define g_fp_top (recomp_regs()->r_fp_top)
#define g_fp_cmp (recomp_regs()->r_fp_cmp)
#define g_fp_control_word (recomp_regs()->r_fp_control_word)
#define g_fp_cc (recomp_regs()->r_fp_cc)
#define g_fp_stack (recomp_regs()->r_fp_stack)
#define g_xmm0 (recomp_regs()->r_xmm[0])
#define g_xmm1 (recomp_regs()->r_xmm[1])
#define g_xmm2 (recomp_regs()->r_xmm[2])
#define g_xmm3 (recomp_regs()->r_xmm[3])
#define g_xmm4 (recomp_regs()->r_xmm[4])
#define g_xmm5 (recomp_regs()->r_xmm[5])
#define g_xmm6 (recomp_regs()->r_xmm[6])
#define g_xmm7 (recomp_regs()->r_xmm[7])
#define g_mm0 (recomp_regs()->r_mm[0])
#define g_mm1 (recomp_regs()->r_mm[1])
#define g_mm2 (recomp_regs()->r_mm[2])
#define g_mm3 (recomp_regs()->r_mm[3])
#define g_mm4 (recomp_regs()->r_mm[4])
#define g_mm5 (recomp_regs()->r_mm[5])
#define g_mm6 (recomp_regs()->r_mm[6])
#define g_mm7 (recomp_regs()->r_mm[7])
#endif
#endif
