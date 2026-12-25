/* mvc2_math.h - the game's math, the same to the last bit on every PC, system and processor.
 *
 * Online, both players' games and the spectators' run the same frames and must come out the same (mvc2_netplay.c). Plain
 * arithmetic and sqrt do: IEEE 754 rounds them one way only. The C library's sin, cos, tan, atan2 and log2 do not: of
 * 200,000 angles like the game's, Windows and Linux gave another last bit for about 6,000, and so did Windows itself on
 * a CPU without FMA against one with it. CORE-MATH (third_party/core_math) rounds correctly, so there is one answer
 * everywhere. It is also closer to the console: the x87's own fsin has 64 bits of precision, and rounded to a double it
 * is the correctly rounded value nearly always (11 of 23,899 off, 548 with Windows' library).
 *
 * Forced into every file of generated code and into recomp_manual.c (CMakeLists.txt), so the x87 helpers of
 * recomp_types.h use these too. The renderer, the sound and the menus keep the C library's: they are not in the match. */
#ifndef MVC2_MATH_H
#define MVC2_MATH_H
#include <math.h>
#ifdef __cplusplus
extern "C" {
#endif
double cr_sin(double x);
double cr_cos(double x);
double cr_tan(double x);
double cr_atan2(double y, double x);
double cr_log2(double x);
#ifdef __cplusplus
}
#endif
#define sin(x)      cr_sin(x)
#define cos(x)      cr_cos(x)
#define tan(x)      cr_tan(x)
#define atan2(y, x) cr_atan2(y, x)
#define log2(x)     cr_log2(x)
/* No a * b + c in one step (FMA): it rounds once instead of twice, and only some processors have it. */
#if defined(_MSC_VER) && !defined(__clang__)
#pragma fp_contract(off)
#else
#pragma STDC FP_CONTRACT OFF
#endif
#endif
