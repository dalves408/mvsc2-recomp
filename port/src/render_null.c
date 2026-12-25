/* render_null.c - no picture, for tests and machines without a graphics card: RECOMP_HEADLESS=1. */
#include <windows.h>
#include "nv2a_backend.h"
#include "port.h"
static volatile uint32_t s_frames;
static void nclear(const Nv2aSurface *s, const Nv2aRenderState *rs, uint32_t f, uint32_t c, uint32_t z) { (void)s; (void)rs; (void)f; (void)c; (void)z; }
static void ndraw(const Nv2aSurface *s, const Nv2aBatch *b) { (void)s; (void)b; }
static void nflip(void) { s_frames++; }
static const Nv2aBackend k_null = { nclear, ndraw, nflip };
void port_renderer_install(void) { nv2a_backend_register(&k_null); }
uint32_t mvc2_gpu_flips(void) { extern uint32_t port_gpu_flips(void); return s_frames + port_gpu_flips(); }
