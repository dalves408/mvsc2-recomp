/* A thread's copy of the game's registers (recomp_regs.h). */
#include "recomp_regs.h"
#ifdef RECOMP_REGS_SLOT
#include "kernel/xbox_memory_layout.h"
RecompRegs *recomp_regs_init(void)
{
    /* As xbox_memory_layout.c starts them; the storage goes with the thread. */
    static __thread RecompRegs regs = { .r_fs_base = XBOX_TIB_MAIN, .r_eflags = 0x202u, .r_mxcsr = 0x1F80u, .r_fp_control_word = 0x037Fu, .r_fp_cc = 0x4000u };
    RecompRegs *r = &regs;
    void **tp;
    __asm__("mrs %0, tpidr_el0" : "=r"(tp));
    *(RecompRegs *volatile *)&tp[2] = r;
    return r;
}
#endif
