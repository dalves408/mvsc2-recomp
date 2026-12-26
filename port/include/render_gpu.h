/* render_gpu.h - the renderer (render_gpu.c) and the window (window.c). */
#ifndef MVC2_RENDER_GPU_H
#define MVC2_RENDER_GPU_H
#include <SDL3/SDL.h>
#include <stdint.h>
extern SDL_GPUDevice *g_port_gpu;
/* Buffers the card's pictures are read back through; call _ready after the copy's fence, before reading (layer_android.c). */
#ifdef __ANDROID__
SDL_GPUTransferBuffer *port_download_buffer(SDL_GPUDevice *g, uint32_t size);
void port_download_ready(const void *p, uint32_t size);
#else
static inline SDL_GPUTransferBuffer *port_download_buffer(SDL_GPUDevice *g, uint32_t size)
{
    SDL_GPUTransferBufferCreateInfo c = { SDL_GPU_TRANSFERBUFFERUSAGE_DOWNLOAD, size, 0 };
    return SDL_CreateGPUTransferBuffer(g, &c);
}
static inline void port_download_ready(const void *p, uint32_t size) { (void)p; (void)size; }
#endif
int  port_gpu_open(SDL_Window *win);                       /* main thread */
void port_gpu_install(void);
uint32_t port_gpu_flips(void);
SDL_GPUShader  *port_gpu_shader(const uint32_t *code, size_t size, int frag, int samplers, int uniforms);
SDL_GPUTexture *port_gpu_texture(uint32_t w, uint32_t h, SDL_GPUTextureFormat f, SDL_GPUTextureUsageFlags use, uint32_t levels);
SDL_GPUTexture *port_frame_take(uint32_t *w, uint32_t *h, int *fresh);
typedef void (*PortUpload)(SDL_GPUTexture *t, uint32_t w, uint32_t h, uint32_t level, const void *px, uint32_t bytes);
SDL_GPUTexture *port_pack_texture(const uint32_t *argb, uint32_t w, uint32_t h, PortUpload up);     /* pack.c: the hi-res picture for this one, or NULL */
void port_pack_take_rescan(void);
void port_sprite_filter(SDL_GPUCommandBuffer *cb, SDL_GPUTexture *layer, uint32_t w, uint32_t h, SDL_GPUTexture *dst, uint32_t dw, uint32_t dh,
                        int filter, int smooth, int sharpen);
void port_window_wake(void);                               /* any thread: a new frame, or something over it changed */
void port_window_frame(void);                              /* the graphics thread: a new frame of the game */
int  port_window_main(int (*guest)(void));                 /* opens the window, runs the game on its own thread, never returns while it plays */
#endif
