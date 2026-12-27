/* render_gpu.c - the picture on Linux and Android: the NV2A back end (nv2a_backend.h) on SDL3's GPU API, Vulkan only.
 * What src/gpu_backend.c does with Direct3D 11, arranged for Vulkan and for phones: a frame's clears and draws are written
 * down as the game asks for them, and at the flip everything new is uploaded in one go and the list is played into as few
 * render passes as it needs. Textures are kept by address and content; a texture replaced within a frame is a new one, so
 * uploading first is safe. The finished frame is copied to one of three images for the window (window.c), which shows the
 * newest on its own thread and clock. */
#include <windows.h>
#include <SDL3/SDL.h>
#include <math.h>
#include "nv2a_backend.h"
#include "mvc2_icons.h"
#include "port.h"
#include "render_gpu.h"
#include "../shaders/spirv.h"

extern int mvc2_pack_count(void);

extern ptrdiff_t xbox_GetMemoryOffset(void);
extern volatile uint32_t g_nv2a_flip_va;

#define MAX_RT 8
#define MAX_DS 4
#define MAX_TEX 768
#define FMT SDL_GPU_TEXTUREFORMAT_B8G8R8A8_UNORM

typedef struct { uint32_t va, w, h, bpp, pitch, used, sampled; int dirty, shown_dirty;
                 SDL_GPUTexture *tex, *down; SDL_GPUTransferBuffer *rb; int pend; uint32_t pva, ppitch, pbpp; } Rt;
typedef struct { uint32_t va, w, h, used; SDL_GPUTexture *tex; } Ds;
typedef struct { uint32_t offset, w, h, color, pitch, used, vframe, redecodes, tw, th, from_pack, walk, pal; uint64_t hash, thash, sig; SDL_GPUTexture *tex; } TexEnt;
typedef struct { uint32_t key[13]; SDL_GPUGraphicsPipeline *p; } Pipe;
typedef struct { uint32_t key; SDL_GPUSampler *s; } Smp;
typedef struct { float tw, th; uint32_t textured, afunc; float aref; uint32_t flags, pad[2]; } FragU;
enum { C_CLEAR, C_DRAW, C_SEED, C_FILTER };
typedef struct {
    int kind;
    SDL_GPUTexture *rt, *ds;
    uint32_t w, h;                                  /* the target's size as the game sees it */
    int layer;                                      /* drawn into the sprite layer */
    uint32_t flags, argb, zst;                      /* clear */
    SDL_GPUGraphicsPipeline *pipe; SDL_GPUSampler *smp; SDL_GPUTexture *tex; FragU u; uint32_t first, count, bcolor, sref;
} Cmd;
typedef struct { SDL_GPUTexture *tex; uint32_t off, w, h, level; } Up;
typedef struct { SDL_GPUTexture *tex; uint32_t w, h, f; } Pool;

SDL_GPUDevice *g_port_gpu;
static SDL_GPUShader *s_vs, *s_fs;
static SDL_GPUTexture *s_white;
static SDL_GPUTextureFormat s_dsfmt;
static Rt s_rt[MAX_RT];
static Ds s_ds[MAX_DS];
static TexEnt s_tx[MAX_TEX];
static Pipe s_pipe[512]; static int s_npipe;
static Smp s_smp[48]; static int s_nsmp;
static Cmd *s_cmd; static uint32_t s_ncmd, s_ccmd;
static Nv2aVertex *s_v; static uint32_t s_nv, s_cv;
static uint8_t *s_ub; static uint32_t s_nub, s_cub;
static Up *s_up; static uint32_t s_nup, s_cup;
static Pool s_pool[512]; static int s_npool;
static SDL_GPUTexture *s_grave[4096]; static int s_ngrave;
static SDL_GPUBuffer *s_vb; static uint32_t s_vb_size;
static SDL_GPUTransferBuffer *s_tb; static uint32_t s_tb_size;
static SDL_GPUFence *s_rb_fence;
static void rb_finish(void);
static uint32_t s_frame, s_tick;
static float s_scale = 1.0f;                /* the picture's size over the game's own 640x480 */
#define SZ(n) ((uint32_t)((float)(n) * s_scale + 0.5f))
static int s_ready, s_noalpha, s_resets, s_verbose;
static volatile int s_want_scale = 1, s_want_hires = 1, s_want_sf, s_want_smooth, s_want_sharpen;
static int s_hires = 1;
/* The sprite layer (gpu_backend.c explains it): with the F1 sprite filter on, a run of character sprites goes to a clear
 * image of its own, one pixel to a sprite's pixel, which is filtered and laid over the picture when the run ends. */
#define SF_W 384u
#define SF_H 224u
static int s_sf, s_smooth, s_sharpen, s_sf_dirty;
static Rt *s_sf_rt;
static SDL_GPUTexture *s_sf_tex, *s_sf_ds;
static int s_from_pack;                             /* the texture get_tex gave last */
static uint32_t st_draws, st_tris, st_decodes, st_passes, st_skips;

/* ---- the device ------------------------------------------------------------------------------- */

/* The dedicated card on a laptop with two, unless MVC2_GPU=integrated; the other one if the first will not start. */
int port_gpu_open(SDL_Window *win)
{
    const char *want = getenv("MVC2_GPU");
    int low = want && (*want == 'i' || *want == 'I' || *want == 'l' || *want == 'L'), i;
    for (i = 0; i < 2; i++) {
        SDL_PropertiesID p = SDL_CreateProperties();
        SDL_SetStringProperty(p, SDL_PROP_GPU_DEVICE_CREATE_NAME_STRING, "vulkan");
        SDL_SetBooleanProperty(p, SDL_PROP_GPU_DEVICE_CREATE_SHADERS_SPIRV_BOOLEAN, true);
        SDL_SetBooleanProperty(p, SDL_PROP_GPU_DEVICE_CREATE_PREFERLOWPOWER_BOOLEAN, (i ? !low : low) != 0);
        SDL_SetBooleanProperty(p, SDL_PROP_GPU_DEVICE_CREATE_DEBUGMODE_BOOLEAN, getenv("MVC2_GPU_DEBUG") != NULL);
        SDL_SetBooleanProperty(p, SDL_PROP_GPU_DEVICE_CREATE_VERBOSE_BOOLEAN, false);
        /* not needed, and not every phone has them */
        SDL_SetBooleanProperty(p, SDL_PROP_GPU_DEVICE_CREATE_FEATURE_CLIP_DISTANCE_BOOLEAN, false);
        SDL_SetBooleanProperty(p, SDL_PROP_GPU_DEVICE_CREATE_FEATURE_DEPTH_CLAMPING_BOOLEAN, false);
        SDL_SetBooleanProperty(p, SDL_PROP_GPU_DEVICE_CREATE_FEATURE_INDIRECT_DRAW_FIRST_INSTANCE_BOOLEAN, false);
        SDL_SetBooleanProperty(p, SDL_PROP_GPU_DEVICE_CREATE_FEATURE_ANISOTROPY_BOOLEAN, false);
        g_port_gpu = SDL_CreateGPUDeviceWithProperties(p);
        SDL_DestroyProperties(p);
#ifdef __ANDROID__
        while (g_port_gpu && win && !SDL_WindowSupportsGPUPresentMode(g_port_gpu, win, SDL_GPU_PRESENTMODE_VSYNC) && !SDL_ClaimWindowForGPUDevice(g_port_gpu, win)) {
            if (!strstr(SDL_GetError(), "surface")) break;     /* the screen is off or locked: until the app is in front */
            SDL_PumpEvents();
            SDL_Delay(100);
        }
#endif
        if (g_port_gpu && (!win || SDL_WindowSupportsGPUPresentMode(g_port_gpu, win, SDL_GPU_PRESENTMODE_VSYNC) || SDL_ClaimWindowForGPUDevice(g_port_gpu, win))) {
            SDL_PropertiesID d = SDL_GetGPUDeviceProperties(g_port_gpu);
            fprintf(stderr, "[GPU] Vulkan on %s (%s %s)\n", SDL_GetStringProperty(d, SDL_PROP_GPU_DEVICE_NAME_STRING, "?"),
                    SDL_GetStringProperty(d, SDL_PROP_GPU_DEVICE_DRIVER_NAME_STRING, "?"),
                    SDL_GetStringProperty(d, SDL_PROP_GPU_DEVICE_DRIVER_INFO_STRING, ""));
            return 1;
        }
        fprintf(stderr, "[GPU] %s: %s\n", g_port_gpu ? "no picture on this card" : "no Vulkan device", SDL_GetError());
        if (g_port_gpu) SDL_DestroyGPUDevice(g_port_gpu);
        g_port_gpu = NULL;
    }
    return 0;
}

SDL_GPUShader *port_gpu_shader(const uint32_t *code, size_t size, int frag, int samplers, int uniforms)
{
    SDL_GPUShaderCreateInfo c;
    SDL_GPUShader *s;
    memset(&c, 0, sizeof c);
    c.code = (const Uint8 *)code; c.code_size = size; c.entrypoint = "main"; c.format = SDL_GPU_SHADERFORMAT_SPIRV;
    c.stage = frag ? SDL_GPU_SHADERSTAGE_FRAGMENT : SDL_GPU_SHADERSTAGE_VERTEX;
    c.num_samplers = (Uint32)samplers; c.num_uniform_buffers = (Uint32)uniforms;
    if (!(s = SDL_CreateGPUShader(g_port_gpu, &c))) fprintf(stderr, "[GPU] shader: %s\n", SDL_GetError());
    return s;
}

SDL_GPUTexture *port_gpu_texture(uint32_t w, uint32_t h, SDL_GPUTextureFormat f, SDL_GPUTextureUsageFlags use, uint32_t levels)
{
    SDL_GPUTextureCreateInfo c;
    SDL_GPUTexture *t;
    memset(&c, 0, sizeof c);
    c.type = SDL_GPU_TEXTURETYPE_2D; c.format = f; c.usage = use; c.width = w; c.height = h; c.layer_count_or_depth = 1; c.num_levels = levels;
    if (!(t = SDL_CreateGPUTexture(g_port_gpu, &c))) fprintf(stderr, "[GPU] texture %ux%u: %s\n", w, h, SDL_GetError());
    return t;
}

static void *grow(void *p, uint32_t *cap, uint32_t need, size_t each)
{
    uint32_t c = *cap ? *cap : 256;
    void *q;
    if (need <= *cap) return p;
    while (c < need) c *= 2;
    if (!(q = realloc(p, c * each))) { fprintf(stderr, "[GPU] out of memory\n"); fflush(stderr); abort(); }
    *cap = c;
    return q;
}

static void upload(SDL_GPUTexture *t, uint32_t w, uint32_t h, uint32_t level, const void *px, uint32_t bytes)
{
    s_nub = (s_nub + 15u) & ~15u;
    s_ub = grow(s_ub, &s_cub, s_nub + bytes, 1);
    memcpy(s_ub + s_nub, px, bytes);
    s_up = grow(s_up, &s_cup, s_nup + 1, sizeof *s_up);
    s_up[s_nup++] = (Up){ t, s_nub, w, h, level };
    s_nub += bytes;
}

static void bury(SDL_GPUTexture *t) { if (t) { if (s_ngrave == 4096) { SDL_ReleaseGPUTexture(g_port_gpu, t); return; } s_grave[s_ngrave++] = t; } }

static int gpu_init(void)
{
    uint32_t white = 0xFFFFFFFFu;
    static int tried;
    if (s_ready || tried) return s_ready;
    tried = 1;
    if (!g_port_gpu) return 0;
    s_verbose = getenv("RECOMP_GPU_STATS") != NULL;
    s_vs = port_gpu_shader(spv_game_vert, sizeof spv_game_vert, 0, 0, 1);
    s_fs = port_gpu_shader(spv_game_frag, sizeof spv_game_frag, 1, 1, 1);
    s_dsfmt = SDL_GPUTextureSupportsFormat(g_port_gpu, SDL_GPU_TEXTUREFORMAT_D24_UNORM_S8_UINT, SDL_GPU_TEXTURETYPE_2D, SDL_GPU_TEXTUREUSAGE_DEPTH_STENCIL_TARGET)
              ? SDL_GPU_TEXTUREFORMAT_D24_UNORM_S8_UINT : SDL_GPU_TEXTUREFORMAT_D32_FLOAT_S8_UINT;
    s_white = port_gpu_texture(1, 1, FMT, SDL_GPU_TEXTUREUSAGE_SAMPLER, 1);
    if (!s_vs || !s_fs || !s_white) return 0;
    upload(s_white, 1, 1, 0, &white, 4);
    fprintf(stderr, "[GPU] renderer up, depth %s\n", s_dsfmt == SDL_GPU_TEXTUREFORMAT_D24_UNORM_S8_UINT ? "24 bits" : "32 bits");
    return s_ready = 1;
}

/* ---- targets ----------------------------------------------------------------------------------- */

static int range_ok(uint32_t va, uint32_t n)
{
    static const uint32_t base[3] = { 0x00000000u, 0x80000000u, 0xF0000000u };
    int i;
    for (i = 0; i < 3; i++) if (va - base[i] < 0x04000000u && n <= 0x04000000u - (va - base[i])) return 1;
    return 0;
}

static Cmd *cmd_new(int kind) { Cmd *c; s_cmd = grow(s_cmd, &s_ccmd, s_ncmd + 1, sizeof *s_cmd); c = &s_cmd[s_ncmd++]; memset(c, 0, sizeof *c); c->kind = kind; return c; }

static void rt_release(Rt *r)
{
    bury(r->tex); bury(r->down);
    rb_finish();            /* the copy may still be reading it */
    if (r->rb) SDL_ReleaseGPUTransferBuffer(g_port_gpu, r->rb);
    memset(r, 0, sizeof *r);
}

/* After a change of size a target starts from what the game last saw: some are drawn once and used for long. */
static void rt_seed(Rt *rt, const Nv2aSurface *s)
{
    const uint8_t *mem = (const uint8_t *)xbox_GetMemoryOffset();
    uint32_t bpp = s->bytes_per_pixel, x, y, *px;
    SDL_GPUTexture *t;
    Cmd *c;
    if ((bpp != 4 && bpp != 2) || s->pitch < s->width * bpp || !range_ok(s->color_va, s->pitch * s->height)) return;
    if (!(px = malloc((size_t)s->width * s->height * 4))) return;
    for (y = 0; y < s->height; y++) {
        const uint8_t *row = mem + s->color_va + (size_t)y * s->pitch;
        if (bpp == 4) memcpy(px + (size_t)y * s->width, row, (size_t)s->width * 4);
        else for (x = 0; x < s->width; x++) {
            uint32_t v = ((const uint16_t *)row)[x];
            px[(size_t)y * s->width + x] = 0xFF000000u | (((v >> 11) & 31) * 255 / 31) << 16 | (((v >> 5) & 63) * 255 / 63) << 8 | ((v & 31) * 255 / 31);
        }
    }
    if ((t = port_gpu_texture(s->width, s->height, FMT, SDL_GPU_TEXTUREUSAGE_SAMPLER, 1)) != NULL) {
        upload(t, s->width, s->height, 0, px, s->width * s->height * 4);
        c = cmd_new(C_SEED); c->rt = rt->tex; c->tex = t; c->w = s->width; c->h = s->height;
        bury(t);
    }
    free(px);
}

static Rt *get_rt(const Nv2aSurface *s)
{
    int i, f = -1, lru = 0;
    Rt *r;
    for (i = 0; i < MAX_RT; i++) {
        r = &s_rt[i];
        if (r->tex && r->va == s->color_va && r->w == s->width && r->h == s->height) { r->used = s_tick; r->pitch = s->pitch; r->bpp = s->bytes_per_pixel; return r; }
        if (!r->tex && f < 0) f = i;
        if (r->tex && r->used < s_rt[lru].used) lru = i;
    }
    if (f < 0) { f = lru; rt_release(&s_rt[f]); }
    r = &s_rt[f];
    if (!s->width || !s->height || s->width > 4096 || s->height > 4096) return NULL;
    r->tex = port_gpu_texture(SZ(s->width), SZ(s->height), FMT, SDL_GPU_TEXTUREUSAGE_SAMPLER | SDL_GPU_TEXTUREUSAGE_COLOR_TARGET, 1);
    if (!r->tex) return NULL;
    if (s_scale > 1) r->down = port_gpu_texture(s->width, s->height, FMT, SDL_GPU_TEXTUREUSAGE_SAMPLER | SDL_GPU_TEXTUREUSAGE_COLOR_TARGET, 1);
    r->va = s->color_va; r->w = s->width; r->h = s->height; r->pitch = s->pitch; r->bpp = s->bytes_per_pixel; r->used = s_tick;
    if (s_resets) rt_seed(r, s);
    else { Cmd *c = cmd_new(C_CLEAR); c->rt = r->tex; c->w = r->w; c->h = r->h; c->flags = 0xF0; }     /* new images hold rubbish */
    if (s_verbose) fprintf(stderr, "[GPU] target %08X %ux%u bpp %u\n", r->va, r->w, r->h, r->bpp);
    return r;
}

static Ds *get_ds(const Nv2aSurface *s, uint32_t va, Rt *rt)
{
    int i, k = -1;
    Cmd *c;
    if (!va) return NULL;
    for (i = 0; i < MAX_DS; i++) if (s_ds[i].tex && s_ds[i].va == va && s_ds[i].w == s->width && s_ds[i].h == s->height) { s_ds[i].used = s_tick; return &s_ds[i]; }
    for (i = 0; i < MAX_DS; i++) { if (!s_ds[i].tex) { k = i; break; } if (k < 0 || s_ds[i].used < s_ds[k].used) k = i; }
    bury(s_ds[k].tex);
    s_ds[k].tex = port_gpu_texture(SZ(s->width), SZ(s->height), s_dsfmt, SDL_GPU_TEXTUREUSAGE_DEPTH_STENCIL_TARGET, 1);
    if (!s_ds[k].tex) return NULL;
    s_ds[k].va = va; s_ds[k].w = s->width; s_ds[k].h = s->height; s_ds[k].used = s_tick;
    c = cmd_new(C_CLEAR); c->rt = rt->tex; c->ds = s_ds[k].tex; c->w = s->width; c->h = s->height; c->flags = 3; c->zst = 0;
    return &s_ds[k];
}

/* ---- states ------------------------------------------------------------------------------------ */

static SDL_GPUBlendFactor bfac(uint32_t f, int a)
{
    switch (f) {
    case 0: return SDL_GPU_BLENDFACTOR_ZERO;
    case 0x300: return a ? SDL_GPU_BLENDFACTOR_SRC_ALPHA : SDL_GPU_BLENDFACTOR_SRC_COLOR;
    case 0x301: return a ? SDL_GPU_BLENDFACTOR_ONE_MINUS_SRC_ALPHA : SDL_GPU_BLENDFACTOR_ONE_MINUS_SRC_COLOR;
    case 0x302: return SDL_GPU_BLENDFACTOR_SRC_ALPHA;
    case 0x303: return SDL_GPU_BLENDFACTOR_ONE_MINUS_SRC_ALPHA;
    case 0x304: return SDL_GPU_BLENDFACTOR_DST_ALPHA;
    case 0x305: return SDL_GPU_BLENDFACTOR_ONE_MINUS_DST_ALPHA;
    case 0x306: return a ? SDL_GPU_BLENDFACTOR_DST_ALPHA : SDL_GPU_BLENDFACTOR_DST_COLOR;
    case 0x307: return a ? SDL_GPU_BLENDFACTOR_ONE_MINUS_DST_ALPHA : SDL_GPU_BLENDFACTOR_ONE_MINUS_DST_COLOR;
    case 0x308: return SDL_GPU_BLENDFACTOR_SRC_ALPHA_SATURATE;
    case 0x8001: case 0x8003: return SDL_GPU_BLENDFACTOR_CONSTANT_COLOR;
    case 0x8002: case 0x8004: return SDL_GPU_BLENDFACTOR_ONE_MINUS_CONSTANT_COLOR;
    }
    return SDL_GPU_BLENDFACTOR_ONE;
}
static SDL_GPUBlendOp bop(uint32_t e)
{
    return e == 0x8007 ? SDL_GPU_BLENDOP_MIN : e == 0x8008 ? SDL_GPU_BLENDOP_MAX : e == 0x800A ? SDL_GPU_BLENDOP_SUBTRACT
         : e == 0x800B ? SDL_GPU_BLENDOP_REVERSE_SUBTRACT : SDL_GPU_BLENDOP_ADD;
}
static SDL_GPUCompareOp cmpf(uint32_t f)
{
    static const SDL_GPUCompareOp t[8] = { SDL_GPU_COMPAREOP_NEVER, SDL_GPU_COMPAREOP_LESS, SDL_GPU_COMPAREOP_EQUAL, SDL_GPU_COMPAREOP_LESS_OR_EQUAL,
        SDL_GPU_COMPAREOP_GREATER, SDL_GPU_COMPAREOP_NOT_EQUAL, SDL_GPU_COMPAREOP_GREATER_OR_EQUAL, SDL_GPU_COMPAREOP_ALWAYS };
    return f >= 0x200 && f <= 0x207 ? t[f - 0x200] : SDL_GPU_COMPAREOP_ALWAYS;
}
static SDL_GPUStencilOp sop(uint32_t o)
{
    switch (o) {
    case 0: return SDL_GPU_STENCILOP_ZERO;
    case 0x1E01: return SDL_GPU_STENCILOP_REPLACE;
    case 0x1E02: return SDL_GPU_STENCILOP_INCREMENT_AND_CLAMP;
    case 0x1E03: return SDL_GPU_STENCILOP_DECREMENT_AND_CLAMP;
    case 0x150A: return SDL_GPU_STENCILOP_INVERT;
    case 0x8507: return SDL_GPU_STENCILOP_INCREMENT_AND_WRAP;
    case 0x8508: return SDL_GPU_STENCILOP_DECREMENT_AND_WRAP;
    }
    return SDL_GPU_STENCILOP_KEEP;
}

static SDL_GPUGraphicsPipeline *get_pipe(const Nv2aRenderState *r, int have_ds, int layer)
{
    uint32_t k[13];
    int i, be = r->blend_enable != 0, de = have_ds && r->depth_test_enable, se = have_ds && r->stencil_enable;
    SDL_GPUGraphicsPipelineCreateInfo c;
    SDL_GPUVertexBufferDescription vb;
    SDL_GPUVertexAttribute at[3];
    SDL_GPUColorTargetDescription ct;
    SDL_GPUStencilOpState so;
    memset(k, 0, sizeof k);
    k[0] = (uint32_t)(be | de << 1 | se << 2 | (have_ds != 0) << 3 | (de && r->depth_write) << 4 | (layer != 0) << 5);
    k[1] = ((r->color_mask & 0x10000) ? 1u : 0) | ((r->color_mask & 0x100) ? 2u : 0) | ((r->color_mask & 1) ? 4u : 0) | ((r->color_mask & 0x1000000) ? 8u : 0);
    if (be) { k[2] = r->blend_src; k[3] = r->blend_dst; k[4] = r->blend_eq; }
    if (de) k[5] = r->depth_func;
    if (se) { k[6] = r->stencil_func; k[7] = r->stencil_func_mask & 255; k[8] = r->stencil_write_mask & 255; k[9] = r->stencil_fail; k[10] = r->stencil_zfail; k[11] = r->stencil_zpass; }
    for (i = 0; i < s_npipe; i++) if (!memcmp(s_pipe[i].key, k, sizeof k)) return s_pipe[i].p;
    if (s_npipe == 512) return s_pipe[0].p;
    memset(&c, 0, sizeof c); memset(at, 0, sizeof at); memset(&vb, 0, sizeof vb); memset(&ct, 0, sizeof ct); memset(&so, 0, sizeof so);
    vb.pitch = sizeof(Nv2aVertex); vb.input_rate = SDL_GPU_VERTEXINPUTRATE_VERTEX;
    at[0].location = 0; at[0].format = SDL_GPU_VERTEXELEMENTFORMAT_FLOAT4; at[0].offset = 0;
    at[1].location = 1; at[1].format = SDL_GPU_VERTEXELEMENTFORMAT_UBYTE4_NORM; at[1].offset = 16;
    at[2].location = 2; at[2].format = SDL_GPU_VERTEXELEMENTFORMAT_FLOAT2; at[2].offset = 20;
    c.vertex_shader = s_vs; c.fragment_shader = s_fs;
    c.vertex_input_state.vertex_buffer_descriptions = &vb; c.vertex_input_state.num_vertex_buffers = 1;
    c.vertex_input_state.vertex_attributes = at; c.vertex_input_state.num_vertex_attributes = 3;
    c.primitive_type = SDL_GPU_PRIMITIVETYPE_TRIANGLELIST;
    c.rasterizer_state.fill_mode = SDL_GPU_FILLMODE_FILL; c.rasterizer_state.cull_mode = SDL_GPU_CULLMODE_NONE; c.rasterizer_state.enable_depth_clip = true;
    if (have_ds) {
        so.fail_op = sop(r->stencil_fail); so.depth_fail_op = sop(r->stencil_zfail); so.pass_op = sop(r->stencil_zpass); so.compare_op = cmpf(r->stencil_func);
        if (!se) { so.fail_op = so.depth_fail_op = so.pass_op = SDL_GPU_STENCILOP_KEEP; so.compare_op = SDL_GPU_COMPAREOP_ALWAYS; }
        c.depth_stencil_state.front_stencil_state = c.depth_stencil_state.back_stencil_state = so;
        c.depth_stencil_state.enable_stencil_test = se != 0; c.depth_stencil_state.compare_mask = (Uint8)k[7]; c.depth_stencil_state.write_mask = (Uint8)k[8];
        c.depth_stencil_state.enable_depth_test = de != 0; c.depth_stencil_state.enable_depth_write = de && r->depth_write;
        c.depth_stencil_state.compare_op = de ? cmpf(r->depth_func) : SDL_GPU_COMPAREOP_ALWAYS;
        c.target_info.has_depth_stencil_target = true; c.target_info.depth_stencil_format = s_dsfmt;
    }
    ct.format = FMT;
    ct.blend_state.enable_blend = be != 0;
    ct.blend_state.src_color_blendfactor = be ? bfac(r->blend_src, 0) : SDL_GPU_BLENDFACTOR_ONE;
    ct.blend_state.dst_color_blendfactor = be ? bfac(r->blend_dst, 0) : SDL_GPU_BLENDFACTOR_ZERO;
    ct.blend_state.src_alpha_blendfactor = be ? bfac(r->blend_src, 1) : SDL_GPU_BLENDFACTOR_ONE;
    ct.blend_state.dst_alpha_blendfactor = be ? bfac(r->blend_dst, 1) : SDL_GPU_BLENDFACTOR_ZERO;
    if (layer) { ct.blend_state.src_alpha_blendfactor = SDL_GPU_BLENDFACTOR_ONE; ct.blend_state.dst_alpha_blendfactor = SDL_GPU_BLENDFACTOR_ONE_MINUS_SRC_ALPHA; }
    ct.blend_state.color_blend_op = ct.blend_state.alpha_blend_op = be ? bop(r->blend_eq) : SDL_GPU_BLENDOP_ADD;
    ct.blend_state.enable_color_write_mask = true;
    ct.blend_state.color_write_mask = (SDL_GPUColorComponentFlags)(((k[1] & 1) ? SDL_GPU_COLORCOMPONENT_R : 0) | ((k[1] & 2) ? SDL_GPU_COLORCOMPONENT_G : 0)
                                      | ((k[1] & 4) ? SDL_GPU_COLORCOMPONENT_B : 0) | ((k[1] & 8) ? SDL_GPU_COLORCOMPONENT_A : 0));
    c.target_info.color_target_descriptions = &ct; c.target_info.num_color_targets = 1;
    memcpy(s_pipe[s_npipe].key, k, sizeof k);
    if (!(s_pipe[s_npipe].p = SDL_CreateGPUGraphicsPipeline(g_port_gpu, &c))) fprintf(stderr, "[GPU] pipeline: %s\n", SDL_GetError());
    return s_pipe[s_npipe++].p;
}

static SDL_GPUSampler *get_sampler(uint32_t filter, uint32_t au, uint32_t av)
{
    static const SDL_GPUSamplerAddressMode am[6] = { SDL_GPU_SAMPLERADDRESSMODE_REPEAT, SDL_GPU_SAMPLERADDRESSMODE_REPEAT, SDL_GPU_SAMPLERADDRESSMODE_MIRRORED_REPEAT,
        SDL_GPU_SAMPLERADDRESSMODE_CLAMP_TO_EDGE, SDL_GPU_SAMPLERADDRESSMODE_CLAMP_TO_EDGE, SDL_GPU_SAMPLERADDRESSMODE_CLAMP_TO_EDGE };
    int minp = ((filter >> 16) & 0xFF) == 1, magp = ((filter >> 24) & 0xF) == 1, i;
    uint32_t key = 1u | (uint32_t)minp << 1 | (uint32_t)magp << 2 | (au > 5 ? 0 : au) << 4 | (av > 5 ? 0 : av) << 8;
    SDL_GPUSamplerCreateInfo c;
    for (i = 0; i < s_nsmp; i++) if (s_smp[i].key == key) return s_smp[i].s;
    if (s_nsmp == 48) return s_smp[0].s;
    memset(&c, 0, sizeof c);
    c.min_filter = minp ? SDL_GPU_FILTER_NEAREST : SDL_GPU_FILTER_LINEAR; c.mag_filter = magp ? SDL_GPU_FILTER_NEAREST : SDL_GPU_FILTER_LINEAR;
    c.mipmap_mode = minp != magp ? SDL_GPU_SAMPLERMIPMAPMODE_LINEAR : SDL_GPU_SAMPLERMIPMAPMODE_NEAREST;
    c.address_mode_u = am[au > 5 ? 0 : au]; c.address_mode_v = am[av > 5 ? 0 : av]; c.address_mode_w = SDL_GPU_SAMPLERADDRESSMODE_CLAMP_TO_EDGE;
    c.max_lod = 1000.0f;
    s_smp[s_nsmp].key = key; s_smp[s_nsmp].s = SDL_CreateGPUSampler(g_port_gpu, &c);
    return s_smp[s_nsmp++].s;
}

/* ---- textures (the cache's rules are gpu_backend.c's) -------------------------------------------- */

static uint32_t tex_bytes(const Nv2aTexture *t)
{
    uint32_t px = t->width * t->height;
    switch (t->color) {
    case 0x0C: return px / 2 < 8 ? 8 : px / 2;
    case 0x0E: case 0x0F: return px < 16 ? 16 : px;
    case 0x00: case 0x01: case 0x0B: case 0x19: return px;
    case 0x02: case 0x03: case 0x04: case 0x05: case 0x10: case 0x11: case 0x1A: case 0x1B: return px * 2;
    }
    return px * 4;
}
#define KH 0x9E3779B97F4A7C15ull
static inline uint64_t rd64(const uint8_t *p) { uint64_t v; memcpy(&v, p, 8); return v; }
static uint64_t hash_bytes(const uint8_t *p, uint32_t n)
{
    uint64_t a = 0x243F6A8885A308D3ull, b = 0x13198A2E03707344ull, c = 0xA4093822299F31D0ull, d = 0x082EFA98EC4E6C89ull;
    uint32_t i, q = n / 32;
    for (i = 0; i < q; i++) {
        const uint8_t *w = p + (size_t)i * 32;
        a = (a ^ rd64(w)) * KH; a ^= a >> 29; b = (b ^ rd64(w + 8)) * KH; b ^= b >> 29;
        c = (c ^ rd64(w + 16)) * KH; c ^= c >> 29; d = (d ^ rd64(w + 24)) * KH; d ^= d >> 29;
    }
    for (i = q * 32; i < n; i++) { a = (a ^ p[i]) * KH; a ^= a >> 29; }
    a ^= (b << 17) | (b >> 47); a *= KH; a ^= (c << 31) | (c >> 33); a *= KH; a ^= (d << 7) | (d >> 57); a *= KH;
    return a ^ (a >> 32);
}
static uint64_t sample_sig(const uint8_t *p, uint32_t n)
{
    uint32_t nw = n / 8, ns, step, i;
    uint64_t a = 0x452821E638D01377ull;
    if (n <= 32768) return hash_bytes(p, n);
    ns = n / 1024; if (ns < 64) ns = 64; if (ns > 512) ns = 512;
    step = nw / ns;
    for (i = 0; i < ns; i++) { a = (a ^ rd64(p + (size_t)i * step * 8)) * KH; a ^= a >> 29; }
    a = (a ^ rd64(p + (size_t)(nw - 1) * 8)) * KH;
    return a ^ (a >> 29);
}

static int tex_ok(const Nv2aTexture *t)
{
    return t->width && t->width <= 4096 && t->height && t->height <= 4096 && range_ok(t->offset, tex_bytes(t)) && (t->color != 0x0B || !t->palette || range_ok(t->palette, 1024));
}

static SDL_GPUTexture *pool_take(uint32_t w, uint32_t h)
{
    int i;
    for (i = 0; i < s_npool; i++)
        if (s_pool[i].w == w && s_pool[i].h == h && s_pool[i].f != s_frame) { SDL_GPUTexture *t = s_pool[i].tex; s_pool[i] = s_pool[--s_npool]; return t; }
    return port_gpu_texture(w, h, FMT, SDL_GPU_TEXTUREUSAGE_SAMPLER, 1);
}
static void tex_drop(TexEnt *e)
{
    if (!e->tex) return;
    if (!e->from_pack && s_npool < 512) s_pool[s_npool++] = (Pool){ e->tex, e->w, e->h, s_frame };      /* used again next frame at the earliest */
    else bury(e->tex);
    e->tex = NULL;
}

extern unsigned g_pb_walks;             /* nv2a_pb_scan.c */
static SDL_GPUTexture *get_tex(const Nv2aTexture *t, Rt *cur)
{
    const uint8_t *mem = (const uint8_t *)xbox_GetMemoryOffset();
    static uint16_t idx[256];
    uint32_t n, k;
    uint64_t th, h, ph = 0;
    int i, f = -1, lru = 0;
    TexEnt *e = NULL;
    uint32_t *argb;
    if (!tex_ok(t)) return s_white;
    s_from_pack = 0;
    s_noalpha = t->color == 0x1E || t->color == 0x1F || t->color == 0x07;
    for (i = 0; i < MAX_RT; i++)
        if (s_rt[i].tex && s_rt[i].va == t->offset && s_rt[i].w == t->width && s_rt[i].h == t->height) {
            if (&s_rt[i] == cur) return s_white;                    /* drawing into it: nothing to read */
            s_rt[i].sampled = s_frame + 1;
            return s_rt[i].tex;
        }
    n = tex_bytes(t);
    k = ((t->offset >> 4) * 2654435761u ^ t->width * 40503u ^ t->height * 9973u ^ t->color) >> 8 & 255;
#define SAME(c) ((c)->tex && (c)->offset == t->offset && (c)->w == t->width && (c)->h == t->height && (c)->color == t->color && (c)->pitch == t->pitch)
    if (SAME(&s_tx[idx[k]])) e = &s_tx[idx[k]];
    else for (i = 0; i < MAX_TEX; i++) {
        if (SAME(&s_tx[i])) { e = &s_tx[i]; idx[k] = (uint16_t)i; break; }
        if (!s_tx[i].tex) { if (f < 0) f = i; } else if (s_tx[i].used < s_tx[lru].used) lru = i;
    }
    /* Checked for an earlier draw of the same stretch of commands: the game cannot have changed it since, as it would be
     * changing what the console's card had still to draw. The check reads much of the picture, for every draw. */
    if (e && e->walk == g_pb_walks && e->pal == t->palette && e->vframe == s_frame + 1) {
        e->used = s_tick; s_from_pack = (int)e->from_pack; return e->tex;
    }
    if (t->color == 0x0B && t->palette) ph = hash_bytes(mem + t->palette, 1024) * 31u;
    if (e && e->vframe == s_frame + 1 && sample_sig(mem + t->offset, n) == e->sig && (e->thash ^ ph) == e->hash) { e->used = s_tick; e->walk = g_pb_walks; e->pal = t->palette; s_from_pack = (int)e->from_pack; return e->tex; }
    th = hash_bytes(mem + t->offset, n); h = th ^ ph;
    if (e) {
        e->used = s_tick;
        if (e->hash == h) { e->thash = th; e->walk = g_pb_walks; e->pal = t->palette; e->sig = sample_sig(mem + t->offset, n); e->vframe = s_frame + 1; s_from_pack = (int)e->from_pack; return e->tex; }
        e->redecodes++;
        tex_drop(e);
    } else {
        if (f < 0) { f = lru; tex_drop(&s_tx[f]); }
        e = &s_tx[f]; idx[k] = (uint16_t)f; e->redecodes = 0;
    }
    if (!(argb = malloc((size_t)t->width * t->height * 4))) return s_white;
    if (!nv2a_backend_decode_texture(t, argb)) { fprintf(stderr, "[GPU] texture format %02X %ux%u not known\n", t->color, t->width, t->height); free(argb); return s_white; }
    e->from_pack = 0;
    /* A slot rewritten this often is a sprite sheet, which no pack can hold: not worth hashing every version. */
    port_pack_take_rescan();
    if (s_hires && e->redecodes < 64 && mvc2_pack_count() && (e->tex = port_pack_texture(argb, t->width, t->height, upload)) != NULL) e->from_pack = 1;
    else {
        if (!(e->tex = pool_take(t->width, t->height))) { free(argb); return s_white; }
        upload(e->tex, t->width, t->height, 0, argb, t->width * t->height * 4);
    }
    s_from_pack = (int)e->from_pack;
    free(argb);
    st_decodes++;
    e->offset = t->offset; e->w = t->width; e->h = t->height; e->color = t->color; e->pitch = t->pitch; e->hash = h; e->thash = th; e->used = s_tick;
    e->sig = sample_sig(mem + t->offset, n); e->vframe = s_frame + 1; e->walk = g_pb_walks; e->pal = t->palette;
    return e->tex;
}

/* The icons of the pad in use, for a draw of the game's button icons (mvc2_icons.c). */
static SDL_GPUTexture *icons_tex(const Nv2aBatch *b, float *du, float *dv, float *k)
{
    static SDL_GPUTexture *tex;
    static unsigned had;
    unsigned serial = 0;
    const uint32_t *px = mvc2_icons_for(b, (const uint8_t *)xbox_GetMemoryOffset(), s_frame, &serial, du, dv, k);
    if (!px) return NULL;
    if (!tex || had != serial) {
        bury(tex);
        if (!(tex = pool_take(ICONS_W, ICONS_H))) return NULL;
        upload(tex, ICONS_W, ICONS_H, 0, px, ICONS_W * ICONS_H * 4);
        had = serial;
    }
    return tex;
}

/* ---- what the game asks for --------------------------------------------------------------------- */

static void play(int flip);

/* Is this batch drawn at the sprite scale? A sheet also holds bar and effect parts drawn at other sizes, which would lose
 * detail in the layer: they stay on the picture. */
static int sf_at_sprite_scale(const Nv2aBatch *b)
{
    uint32_t i, j, n = b->count < 6 ? b->count : 6;
    int seen = 0;
    for (i = 0; i < n; i++)
        for (j = i + 1; j < n; j++) {
            float dx = fabsf(b->vertices[i].x - b->vertices[j].x), dy = fabsf(b->vertices[i].y - b->vertices[j].y);
            float du = fabsf(b->vertices[i].u - b->vertices[j].u), dv = fabsf(b->vertices[i].v - b->vertices[j].v);
            if (du > 1.0f && dx > 1.0f) { float r = dx / du; if (r < 1.60f || r > 1.73f) return 0; seen = 1; }
            if (dv > 1.0f && dy > 1.0f) { float r = dy / dv; if (r < 2.07f || r > 2.21f) return 0; seen = 1; }
        }
    return seen;
}

static int sf_layer_ready(void)
{
    if (!s_sf_tex) s_sf_tex = port_gpu_texture(SF_W, SF_H, FMT, SDL_GPU_TEXTUREUSAGE_SAMPLER | SDL_GPU_TEXTUREUSAGE_COLOR_TARGET, 1);
    if (!s_sf_ds) s_sf_ds = port_gpu_texture(SF_W, SF_H, s_dsfmt, SDL_GPU_TEXTUREUSAGE_DEPTH_STENCIL_TARGET, 1);
    return s_sf_tex && s_sf_ds;
}

/* The run of sprites is over: the layer, filtered, over the target it belongs to. */
static void sf_flush(void)
{
    Cmd *c;
    if (!s_sf_dirty) return;
    s_sf_dirty = 0;
    if (!s_sf_rt || !s_sf_rt->tex) return;
    c = cmd_new(C_FILTER);
    c->rt = s_sf_rt->tex; c->w = s_sf_rt->w; c->h = s_sf_rt->h;
}

static void g_clear(const Nv2aSurface *s, const Nv2aRenderState *rs, uint32_t flags, uint32_t argb, uint32_t zst)
{
    Rt *rt;
    Ds *ds = NULL;
    Cmd *c;
    if (!gpu_init()) return;
    sf_flush();
    if (!(rt = get_rt(s))) return;
    if (flags & 3) ds = get_ds(s, rs->zeta_va, rt);
    if (flags & 0xF0) rt->dirty = rt->shown_dirty = 1;
    if (!ds) flags &= ~3u;
    if (!(flags & 0xF3)) return;
    c = cmd_new(C_CLEAR);
    c->rt = rt->tex; c->ds = ds ? ds->tex : NULL; c->w = rt->w; c->h = rt->h; c->flags = flags; c->argb = argb; c->zst = zst;
}

/* MVC2_DRAW_HASH=1: a line per frame with a hash of the shapes drawn and one of the pictures on them as they were when
 * drawn. Two runs of the same match, one with the game waiting for each draw (RECOMP_FLIP_DRAIN=2), show whether the game
 * changed a picture before it was drawn: the same shapes with other pictures. */
static int s_dh = -1;
static uint64_t s_dh_v, s_dh_t[3];      /* shapes; paletted pictures, others, palettes */
static static uint32_t s_dh_n;
static void draw_hash(const Nv2aBatch *b)
{
    const uint8_t *mem = (const uint8_t *)xbox_GetMemoryOffset();
    const Nv2aTexture *t = b->texture;
    s_dh_v = (s_dh_v ^ hash_bytes((const uint8_t *)b->vertices, b->count * (uint32_t)sizeof *b->vertices)) * KH; s_dh_v ^= s_dh_v >> 29;
    if (t && tex_ok(t)) {
        uint64_t *h = &s_dh_t[t->color == 0x0B ? 0 : 1], x = hash_bytes(mem + t->offset, tex_bytes(t));
        int i;
        for (i = 0; i < MAX_RT; i++) if (s_rt[i].tex && s_rt[i].va == t->offset) return;       /* a picture of ours, not the game's */
        if (t->color == 0x0B && t->width <= 512 && t->height <= 512) {      /* only what is drawn: the rest of a sheet is left over */
            static uint32_t px[512 * 512];
            uint32_t k;
            x = 0;
            if (nv2a_backend_decode_texture(t, px)) for (k = 0; k + 2 < b->count; k += 3) {
                const Nv2aVertex *v = &b->vertices[k];
                float u0 = fminf(v[0].u, fminf(v[1].u, v[2].u)), u1 = fmaxf(v[0].u, fmaxf(v[1].u, v[2].u));
                float v0 = fminf(v[0].v, fminf(v[1].v, v[2].v)), v1 = fmaxf(v[0].v, fmaxf(v[1].v, v[2].v));
                int xa = (int)ceilf(fmaxf(u0, 0.0f)), xb = (int)floorf(fminf(u1, (float)t->width)), ya = (int)ceilf(fmaxf(v0, 0.0f)), yb = (int)floorf(fminf(v1, (float)t->height)), y;
                for (y = ya; y < yb && xb > xa; y++) { x = (x ^ hash_bytes((const uint8_t *)(px + (size_t)y * t->width + xa), (uint32_t)(xb - xa) * 4)) * KH; x ^= x >> 29; }
            }
        }
        *h = (*h ^ x) * KH; *h ^= *h >> 29;
        if (t->color == 0x0B && t->palette) { s_dh_t[2] = (s_dh_t[2] ^ hash_bytes(mem + t->palette, 1024)) * KH; s_dh_t[2] ^= s_dh_t[2] >> 29; }
    }
    s_dh_n++;
}

static void g_draw(const Nv2aSurface *s, const Nv2aBatch *b)
{
    const Nv2aRenderState *r = b->state;
    Rt *rt;
    Ds *ds;
    Cmd *c;
    Nv2aVertex *d;
    SDL_GPUTexture *tex = s_white, *itex;
    float du = 0.0f, dv = 0.0f, dk = 1.0f;
    SDL_GPUSampler *smp;
    SDL_GPUGraphicsPipeline *pipe;
    uint32_t i, first = s_nv, kept = 0;
    int layer = 0;
    FragU u;
    if (!b->count || !gpu_init() || !(rt = get_rt(s))) return;
    if (s_dh < 0) s_dh = getenv("MVC2_DRAW_HASH") != NULL;
    if (s_dh) draw_hash(b);
    ds = get_ds(s, r->zeta_va, rt);
    s_v = grow(s_v, &s_cv, s_nv + b->count, sizeof *s_v);
    d = s_v + s_nv;
    for (i = 0; i + 2 < b->count; i += 3) {
        const Nv2aVertex *v = &b->vertices[i];
        float area;
        if (!(v[0].rhw > 0 && v[1].rhw > 0 && v[2].rhw > 0)) continue;
        area = (v[1].x - v[0].x) * (v[2].y - v[0].y) - (v[1].y - v[0].y) * (v[2].x - v[0].x);
        if (!(fabsf(area) > 0.0f) || !isfinite(area)) continue;
        if (r->cull_enable) {
            int front = r->front_face == 0x901 ? area < 0.0f : area > 0.0f;
            if ((r->cull_face == 0x405 && !front) || (r->cull_face == 0x404 && front) || r->cull_face == 0x408) continue;
        }
        d[kept] = v[0]; d[kept + 1] = v[1]; d[kept + 2] = v[2];
        kept += 3;
    }
    if (!kept) return;
    memset(&u, 0, sizeof u);
    u.afunc = r->alpha_test_enable ? r->alpha_func : 0x207; u.aref = (float)(r->alpha_ref & 0xFF); u.tw = u.th = 1.0f;
    if (b->texture) {
        tex = get_tex(b->texture, rt);
        smp = get_sampler(b->texture->filter, b->texture->addr_u, b->texture->addr_v);
        u.textured = tex != s_white;
        u.flags = (s_noalpha ? 1u : 0u) | ((b->texture->use_mask & 1) ? 0u : 2u) | ((b->texture->use_mask & 2) ? 0u : 4u);
        u.tw = (float)b->texture->width; u.th = (float)b->texture->height;
        if (b->texture->color == 0x0B && b->texture->width >= 256 && (itex = icons_tex(b, &du, &dv, &dk)) != NULL) {
            tex = itex;
            u.tw = ICONS_TW; u.th = ICONS_TH;
            for (i = 0; i < kept; i++) { d[i].u = (d[i].u - du) * dk; d[i].v = (d[i].v - dv) * dk; }
            smp = get_sampler(b->texture->filter, 3, 3);
        }
    } else smp = get_sampler(0, 3, 3);
    /* Character sprites: the 128x128 sheets the game rewrites as it goes, alpha-blended onto a full-screen target. */
    if (s_sf && b->texture && b->texture->color == 0x0B && b->texture->width == 128 && b->texture->height == 128
        && r->blend_enable && r->blend_src == 0x302 && r->blend_dst == 0x303 && s->width >= 512
        && tex != s_white && !s_from_pack && sf_at_sprite_scale(b) && sf_layer_ready()) {
        if (!s_sf_dirty || s_sf_rt != rt) {
            sf_flush();
            c = cmd_new(C_CLEAR); c->rt = s_sf_tex; c->ds = s_sf_ds; c->w = SF_W; c->h = SF_H; c->flags = 0xF3; c->argb = 0; c->zst = 0xFFFFFF00u;
            s_sf_rt = rt; s_sf_dirty = 1;
        }
        layer = 1;
        smp = get_sampler(1u << 16 | 1u << 24, b->texture->addr_u, b->texture->addr_v);
    } else sf_flush();
    if (!(pipe = get_pipe(r, layer || ds != NULL, layer)) || !smp || !tex) return;
    s_nv += kept;
    rt->dirty = rt->shown_dirty = 1;
    st_draws++; st_tris += kept / 3;
    if (s_ncmd) {       /* the same again: one draw */
        c = &s_cmd[s_ncmd - 1];
        if (c->kind == C_DRAW && c->rt == (layer ? s_sf_tex : rt->tex) && c->ds == (layer ? s_sf_ds : ds ? ds->tex : NULL) && c->pipe == pipe && c->smp == smp && c->tex == tex
            && c->first + c->count == first && c->bcolor == r->blend_color && c->sref == (r->stencil_ref & 255) && !memcmp(&c->u, &u, sizeof u)) { c->count += kept; return; }
    }
    c = cmd_new(C_DRAW);
    c->rt = layer ? s_sf_tex : rt->tex; c->ds = layer ? s_sf_ds : ds ? ds->tex : NULL; c->w = rt->w; c->h = rt->h; c->layer = layer; c->pipe = pipe; c->smp = smp; c->tex = tex; c->u = u;
    c->first = first; c->count = kept; c->bcolor = r->blend_color; c->sref = r->stencil_ref & 255;
    if (s_ncmd > 20000 || s_nv > 1500000) play(0);
}

/* ---- the list, played ---------------------------------------------------------------------------- */

static int buffers_ready(uint32_t vbytes, uint32_t tbytes)
{
    if (vbytes > s_vb_size) {
        SDL_GPUBufferCreateInfo c;
        if (s_vb) SDL_ReleaseGPUBuffer(g_port_gpu, s_vb);
        memset(&c, 0, sizeof c); c.usage = SDL_GPU_BUFFERUSAGE_VERTEX; c.size = s_vb_size = (vbytes + vbytes / 2 + 0xFFFFFu) & ~0xFFFFFu;
        if (!(s_vb = SDL_CreateGPUBuffer(g_port_gpu, &c))) { s_vb_size = 0; return 0; }
    }
    if (tbytes > s_tb_size) {
        SDL_GPUTransferBufferCreateInfo c;
        if (s_tb) SDL_ReleaseGPUTransferBuffer(g_port_gpu, s_tb);
        memset(&c, 0, sizeof c); c.usage = SDL_GPU_TRANSFERBUFFERUSAGE_UPLOAD; c.size = s_tb_size = (tbytes + tbytes / 2 + 0xFFFFFu) & ~0xFFFFFu;
        if (!(s_tb = SDL_CreateGPUTransferBuffer(g_port_gpu, &c))) { s_tb_size = 0; return 0; }
    }
    return 1;
}

static void blit(SDL_GPUCommandBuffer *cb, SDL_GPUTexture *src, uint32_t sw, uint32_t sh, SDL_GPUTexture *dst, uint32_t dw, uint32_t dh)
{
    SDL_GPUBlitInfo b;
    memset(&b, 0, sizeof b);
    b.source.texture = src; b.source.w = sw; b.source.h = sh; b.destination.texture = dst; b.destination.w = dw; b.destination.h = dh;
    b.load_op = SDL_GPU_LOADOP_DONT_CARE; b.filter = SDL_GPU_FILTER_LINEAR;
    SDL_BlitGPUTexture(cb, &b);
}

/* The picture the game may read, into its memory. On a thread of its own (rb_start): the memory it comes from is slow to
 * read, and it was a quarter of the graphics thread's work in a fight on a phone. rb_finish waits for it at the next flip. */
static void rb_copy(void)
{
    uint8_t *mem = (uint8_t *)xbox_GetMemoryOffset();
    uint32_t x, y;
    int i;
    if (!s_rb_fence) return;
    SDL_WaitForGPUFences(g_port_gpu, true, &s_rb_fence, 1);
    SDL_ReleaseGPUFence(g_port_gpu, s_rb_fence);
    s_rb_fence = NULL;
    for (i = 0; i < MAX_RT; i++) {
        Rt *r = &s_rt[i];
        const uint32_t *px;
        if (!r->pend || !r->rb) continue;
        r->pend = 0;
        if (!range_ok(r->pva, r->ppitch * r->h) || !(px = SDL_MapGPUTransferBuffer(g_port_gpu, r->rb, false))) continue;
        port_download_ready(px, r->w * r->h * 4);
        for (y = 0; y < r->h; y++, px += r->w) {
            uint8_t *d = mem + r->pva + (size_t)y * r->ppitch;
            if (r->pbpp == 4 && r->ppitch >= r->w * 4) memcpy(d, px, (size_t)r->w * 4);
            else if (r->pbpp == 2 && r->ppitch >= r->w * 2)
                for (x = 0; x < r->w; x++) ((uint16_t *)d)[x] = (uint16_t)(((px[x] >> 8) & 0xF800) | ((px[x] >> 5) & 0x07E0) | ((px[x] >> 3) & 0x001F));
        }
        SDL_UnmapGPUTransferBuffer(g_port_gpu, r->rb);
    }
}

static SDL_Semaphore *s_rb_go, *s_rb_done;
static int s_rb_busy;
static int SDLCALL rb_thread(void *u)
{
    (void)u;
    for (;;) { SDL_WaitSemaphore(s_rb_go); rb_copy(); SDL_SignalSemaphore(s_rb_done); }
    return 0;
}
static void rb_start(void)
{
    static int state;       /* 1: the thread is there; -1: it could not be made, and rb_finish copies itself */
    if (!state) {
        SDL_Thread *t = NULL;
        s_rb_go = SDL_CreateSemaphore(0); s_rb_done = SDL_CreateSemaphore(0);
        if (s_rb_go && s_rb_done && (t = SDL_CreateThread(rb_thread, "readback", NULL)) != NULL) SDL_DetachThread(t);
        state = t ? 1 : -1;
    }
    if (state > 0) { s_rb_busy = 1; SDL_SignalSemaphore(s_rb_go); }
}
static void rb_finish(void)
{
    if (s_rb_busy) { SDL_WaitSemaphore(s_rb_done); s_rb_busy = 0; }
    else rb_copy();
}

/* the images for the window: one being filled, one ready, one being shown */
static struct { SDL_GPUTexture *tex; uint32_t w, h; } s_img[3];
static int s_iback = 0, s_iready = 1, s_ifront = 2, s_inew;
static SRWLOCK s_ilock = SRWLOCK_INIT;

/* window.c, before it draws: the newest finished frame, or NULL before the first. The image stays untouched until the next call. */
SDL_GPUTexture *port_frame_take(uint32_t *w, uint32_t *h, int *fresh)
{
    SDL_GPUTexture *t;
    AcquireSRWLockExclusive(&s_ilock);
    *fresh = s_inew;
    if (s_inew) { int x = s_ifront; s_ifront = s_iready; s_iready = x; s_inew = 0; }
    t = s_img[s_ifront].tex; *w = s_img[s_ifront].w; *h = s_img[s_ifront].h;
    ReleaseSRWLockExclusive(&s_ilock);
    return t;
}

static void play(int flip)
{
    SDL_GPUCommandBuffer *cb;
    SDL_GPURenderPass *rp = NULL;
    SDL_GPUTexture *prt = NULL, *pds = NULL;
    SDL_GPUGraphicsPipeline *pp = NULL;
    SDL_GPUTexture *pt = NULL; SDL_GPUSampler *ps = NULL;
    uint32_t vbytes = s_nv * (uint32_t)sizeof(Nv2aVertex), i, pbc = 0, psr = 0xFFFFFFFFu, cf = 0, cargb = 0, czst = 0, voff = (s_nub + 15u) & ~15u;
    FragU pu;
    Rt *show = NULL;
    int nrb = 0, j, published = 0;

    if (s_ngrave > 3000 || !(cb = SDL_AcquireGPUCommandBuffer(g_port_gpu))) { if (!s_ngrave) return; cb = SDL_AcquireGPUCommandBuffer(g_port_gpu); if (!cb) return; }
    if ((vbytes || s_nup) && buffers_ready(vbytes, voff + vbytes)) {
        uint8_t *m = SDL_MapGPUTransferBuffer(g_port_gpu, s_tb, true);
        if (m) {
            SDL_GPUCopyPass *cp;
            memcpy(m, s_ub, s_nub);
            memcpy(m + voff, s_v, vbytes);
            SDL_UnmapGPUTransferBuffer(g_port_gpu, s_tb);
            cp = SDL_BeginGPUCopyPass(cb);
            for (i = 0; i < s_nup; i++) {
                SDL_GPUTextureTransferInfo si; SDL_GPUTextureRegion r;
                memset(&si, 0, sizeof si); memset(&r, 0, sizeof r);
                si.transfer_buffer = s_tb; si.offset = s_up[i].off;
                r.texture = s_up[i].tex; r.mip_level = s_up[i].level; r.w = s_up[i].w; r.h = s_up[i].h; r.d = 1;
                SDL_UploadToGPUTexture(cp, &si, &r, false);
            }
            if (vbytes) {
                SDL_GPUTransferBufferLocation l = { s_tb, voff }; SDL_GPUBufferRegion r = { s_vb, 0, vbytes };
                SDL_UploadToGPUBuffer(cp, &l, &r, true);
            }
            SDL_EndGPUCopyPass(cp);
        }
    }
    for (i = 0; i <= s_ncmd; i++) {
        Cmd *c = i < s_ncmd ? &s_cmd[i] : NULL;
        int clr = c && c->kind == C_CLEAR;
        if (clr && cf && !rp && c->rt == prt && (!c->ds || !pds || c->ds == pds)) {      /* clears before the first draw: one */
            if (c->ds) pds = c->ds;
            if (c->flags & 0xF0) cargb = c->argb;
            if (c->flags & 3) czst = (c->flags & 3) == 3 || !(cf & 3) ? c->zst : (c->flags & 1) ? (c->zst & ~255u) | (czst & 255u) : (czst & ~255u) | (c->zst & 255u);
            cf |= c->flags;
            continue;
        }
        if (!rp && cf && c && c->kind == C_DRAW && c->rt == prt && c->ds && !pds) pds = c->ds;
        if (!rp && cf && (!c || clr || c->kind == C_SEED || c->kind == C_FILTER || c->rt != prt || c->ds != pds)) goto pass_open;     /* a clear nobody drew after */
        if (rp && (!c || clr || c->kind == C_SEED || c->kind == C_FILTER || c->rt != prt || c->ds != pds)) { SDL_EndGPURenderPass(rp); rp = NULL; prt = pds = NULL; }
        if (!c) break;
        if (c->kind == C_SEED) { blit(cb, c->tex, c->w, c->h, c->rt, SZ(c->w), SZ(c->h)); continue; }
        if (c->kind == C_FILTER) {
            port_sprite_filter(cb, s_sf_tex, SF_W, SF_H, c->rt, SZ(c->w), SZ(c->h), s_sf, s_smooth, s_sharpen);
            continue;
        }
        if (clr) { prt = c->rt; pds = c->ds; cf = c->flags; cargb = c->argb; czst = c->zst; continue; }
        if (!rp) {
            if (!cf) { prt = c->rt; pds = c->ds; }
pass_open:
            {
                SDL_GPUColorTargetInfo ct; SDL_GPUDepthStencilTargetInfo dt;
                memset(&ct, 0, sizeof ct); memset(&dt, 0, sizeof dt);
                ct.texture = prt; ct.store_op = SDL_GPU_STOREOP_STORE; ct.load_op = (cf & 0xF0) ? SDL_GPU_LOADOP_CLEAR : SDL_GPU_LOADOP_LOAD;
                ct.clear_color = (SDL_FColor){ ((cargb >> 16) & 255) / 255.0f, ((cargb >> 8) & 255) / 255.0f, (cargb & 255) / 255.0f, (cargb >> 24) / 255.0f };
                dt.texture = pds; dt.clear_depth = (float)(czst >> 8) / 16777215.0f; dt.clear_stencil = (Uint8)czst;
                dt.load_op = (cf & 1) ? SDL_GPU_LOADOP_CLEAR : SDL_GPU_LOADOP_LOAD; dt.store_op = SDL_GPU_STOREOP_STORE;
                dt.stencil_load_op = (cf & 2) ? SDL_GPU_LOADOP_CLEAR : SDL_GPU_LOADOP_LOAD; dt.stencil_store_op = SDL_GPU_STOREOP_STORE;
                rp = SDL_BeginGPURenderPass(cb, &ct, 1, pds ? &dt : NULL);
                st_passes++;
                cf = 0; pp = NULL; pt = NULL; ps = NULL; psr = 0xFFFFFFFFu; pbc = ~0u; memset(&pu, 0xFF, sizeof pu);
                if (!c || c->kind != C_DRAW || c->rt != prt || c->ds != pds) { SDL_EndGPURenderPass(rp); rp = NULL; prt = pds = NULL; if (!c) break; i--; continue; }
                {
                    SDL_GPUBufferBinding bb = { s_vb, 0 };
                    float su[4] = { (float)c->w, (float)c->h, 0, 0 };
                    /* half a pixel right and down, as gpu_backend.c: the NV2A's pixel centres are on whole numbers */
                    SDL_GPUViewport vp = { 0.5f * (float)s_scale, 0.5f * (float)s_scale, (float)(SZ(c->w)), (float)(SZ(c->h)), 0.0f, 1.0f };
                    SDL_Rect sc = { 0, 0, (int)(SZ(c->w)), (int)(SZ(c->h)) };
                    if (c->layer) {
                        vp.x = 0.5f * (float)SF_W / (float)c->w; vp.y = 0.5f * (float)SF_H / (float)c->h; vp.w = (float)SF_W; vp.h = (float)SF_H;
                        sc.w = (int)SF_W; sc.h = (int)SF_H;
                    }
                    SDL_BindGPUVertexBuffers(rp, 0, &bb, 1);
                    SDL_PushGPUVertexUniformData(cb, 0, su, sizeof su);
                    SDL_SetGPUViewport(rp, &vp);
                    SDL_SetGPUScissor(rp, &sc);
                }
            }
        }
        if (c->pipe != pp) { SDL_BindGPUGraphicsPipeline(rp, c->pipe); pp = c->pipe; }
        if (c->bcolor != pbc) {
            SDL_FColor f = { ((c->bcolor >> 16) & 255) / 255.0f, ((c->bcolor >> 8) & 255) / 255.0f, (c->bcolor & 255) / 255.0f, (c->bcolor >> 24) / 255.0f };
            SDL_SetGPUBlendConstants(rp, f); pbc = c->bcolor;
        }
        if (c->sref != psr) { SDL_SetGPUStencilReference(rp, (Uint8)c->sref); psr = c->sref; }
        if (c->tex != pt || c->smp != ps) { SDL_GPUTextureSamplerBinding sb = { c->tex, c->smp }; SDL_BindGPUFragmentSamplers(rp, 0, &sb, 1); pt = c->tex; ps = c->smp; }
        if (memcmp(&pu, &c->u, sizeof pu)) { SDL_PushGPUFragmentUniformData(cb, 0, &c->u, sizeof c->u); pu = c->u; }
        SDL_DrawGPUPrimitives(rp, c->count, 1, c->first, 0);
    }
    if (flip) {
        for (j = 0; j < MAX_RT; j++) if (s_rt[j].tex && s_rt[j].va == g_nv2a_flip_va) { show = &s_rt[j]; break; }
        if (show && show->shown_dirty) {
            uint32_t w = SZ(show->w), h = SZ(show->h);
            if (s_img[s_iback].w != w || s_img[s_iback].h != h) {
                if (s_img[s_iback].tex) SDL_ReleaseGPUTexture(g_port_gpu, s_img[s_iback].tex);
                s_img[s_iback].tex = port_gpu_texture(w, h, FMT, SDL_GPU_TEXTUREUSAGE_SAMPLER | SDL_GPU_TEXTUREUSAGE_COLOR_TARGET, 1);
                s_img[s_iback].w = s_img[s_iback].tex ? w : 0; s_img[s_iback].h = h;
            }
            if (s_img[s_iback].tex) { blit(cb, show->tex, w, h, s_img[s_iback].tex, w, h); published = 1; }
            show->shown_dirty = 0;
        }
        for (j = 0; j < MAX_RT; j++) {                  /* what the game may read: written to its memory at the next flip */
            Rt *r = &s_rt[j];
            if (!r->tex || !r->dirty) continue;
            r->dirty = 0;
            if (r->sampled + 2 >= s_frame) continue;
            if (!r->rb && !(r->rb = port_download_buffer(g_port_gpu, r->w * r->h * 4))) continue;
            if (r->down) blit(cb, r->tex, SZ(r->w), SZ(r->h), r->down, r->w, r->h);
            r->pend = 1; r->pva = r->va; r->ppitch = r->pitch; r->pbpp = r->bpp; nrb++;
        }
        if (nrb) {
            SDL_GPUCopyPass *cp = SDL_BeginGPUCopyPass(cb);
            for (j = 0; j < MAX_RT; j++) {
                SDL_GPUTextureRegion rg; SDL_GPUTextureTransferInfo ti;
                if (!s_rt[j].pend) continue;
                memset(&rg, 0, sizeof rg); memset(&ti, 0, sizeof ti);
                rg.texture = s_rt[j].down ? s_rt[j].down : s_rt[j].tex; rg.w = s_rt[j].w; rg.h = s_rt[j].h; rg.d = 1; ti.transfer_buffer = s_rt[j].rb;
                SDL_DownloadFromGPUTexture(cp, &rg, &ti);
            }
            SDL_EndGPUCopyPass(cp);
        }
    }
    if (nrb) { s_rb_fence = SDL_SubmitGPUCommandBufferAndAcquireFence(cb); rb_start(); }
    else SDL_SubmitGPUCommandBuffer(cb);
    if (published) {
        int x;
        AcquireSRWLockExclusive(&s_ilock);
        x = s_iready; s_iready = s_iback; s_iback = x; s_inew = 1;
        ReleaseSRWLockExclusive(&s_ilock);
        port_window_frame();
    }
    for (j = 0; j < s_ngrave; j++) SDL_ReleaseGPUTexture(g_port_gpu, s_grave[j]);
    s_ngrave = 0; s_ncmd = s_nv = s_nub = s_nup = 0;
}

static void g_flip(void)
{
    static uint64_t last; static uint32_t lf;
    int i;
    float want = s_scale;
    if (!s_ready) return;
    s_frame++; s_tick++;
    if (s_dh > 0) { fprintf(stderr, "[DH] %u %u %016llX %016llX %016llX %016llX\n", s_frame, s_dh_n, (unsigned long long)s_dh_v, (unsigned long long)s_dh_t[0], (unsigned long long)s_dh_t[1], (unsigned long long)s_dh_t[2]); s_dh_v = 0; memset(s_dh_t, 0, sizeof s_dh_t); s_dh_n = 0; }
    rb_finish();
    sf_flush();
    play(1);
    s_sf = s_want_sf; s_smooth = s_want_smooth; s_sharpen = s_want_sharpen;
    if (s_hires != s_want_hires) {                  /* every texture is looked up in the pack again */
        s_hires = s_want_hires;
        for (i = 0; i < MAX_TEX; i++) { tex_drop(&s_tx[i]); memset(&s_tx[i], 0, sizeof s_tx[i]); }
    }
    for (i = 0; i < s_npool; i++) if (s_pool[i].f + 300 < s_frame) { SDL_ReleaseGPUTexture(g_port_gpu, s_pool[i].tex); s_pool[i--] = s_pool[--s_npool]; }
    { extern void mvc2_overlay_flip_wait(void); mvc2_overlay_flip_wait(); }
    { extern void port_background_wait(void); port_background_wait(); }
    {   /* 4, "Screen": as many lines as the picture has on the screen, so nothing is drawn that is not shown. A size that
         * is still changing (the room's panel, the screen turned) waits until it has settled. */
        static int had, still;
        extern _Atomic int port_picture_h;
        int h = port_picture_h;
        still = h == had ? still + 1 : 0; had = h;
        if (s_want_scale != 4) want = (float)s_want_scale;
        else if (h > 0 && still >= 20) want = SDL_clamp((float)h / 480.0f, 1.0f, 4.5f);
    }
    if (want != s_scale && want >= 1.0f) {
        for (i = 0; i < MAX_RT; i++) rt_release(&s_rt[i]);
        for (i = 0; i < MAX_DS; i++) { bury(s_ds[i].tex); memset(&s_ds[i], 0, sizeof s_ds[i]); }
        s_scale = want; s_resets++;
        fprintf(stderr, "[GPU] render scale %.2fx\n", s_scale);
    }
    if (s_verbose && SDL_GetTicks() - last >= 2000) {
        uint64_t t = SDL_GetTicks();
        fprintf(stderr, "[GPU] frame %u, %.1f a second; a frame: %u draws, %u triangles, %u passes, %u new textures; %d pipelines\n", s_frame,
                last ? (s_frame - lf) * 1000.0 / (double)(t - last) : 0.0, st_draws / (s_frame - lf), st_tris / (s_frame - lf), st_passes / (s_frame - lf), st_decodes / (s_frame - lf), s_npipe);
        st_draws = st_tris = st_passes = st_decodes = 0; last = t; lf = s_frame;
    }
}

void mvc2_video_request(int scale, int hires, int sprite_filter, int smooth, int sharpen)
{
    s_want_scale = scale; s_want_hires = hires; s_want_sf = sprite_filter; s_want_smooth = smooth; s_want_sharpen = sharpen;
}

static const Nv2aBackend k_gpu = { g_clear, g_draw, g_flip };
void port_gpu_install(void) { nv2a_backend_register(&k_gpu); }
uint32_t port_gpu_flips(void) { return s_frame; }
