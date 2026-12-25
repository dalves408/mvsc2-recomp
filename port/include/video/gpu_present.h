/* The picture's settings, in the window (port/src/window.c); on Windows the toolkit's video/gpu_present.h. */
#ifndef PORT_GPU_PRESENT_H
#define PORT_GPU_PRESENT_H
#include <stdint.h>
void gpu_present_set_vsync(int on);
void gpu_present_set_stretch(int on);
void gpu_present_set_upscale(int on);
void gpu_present_set_border(const uint32_t *bgra, uint32_t w, uint32_t h);
void gpu_present_set_reserve_right(uint32_t px);
#endif
