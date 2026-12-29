/* window.c - the window on Linux and Android, on the process's main thread: SDL events, and the newest finished frame
 * (render_gpu.c) on the screen's own clock. The game runs on a thread of its own, so the display never holds it up.
 * F11 or Alt+Enter: full screen. MVC2_WINDOW=<w>x<h>, MVC2_FULLSCREEN=0|1, MVC2_VSYNC=0|1. */
#include <windows.h>
#include <SDL3/SDL.h>
#ifdef __ANDROID__
#include <android/native_window.h>
#endif
#include <pthread.h>
#include <stdatomic.h>
#include "keyboard_sdl.h"
#include "keyboard.h"
#include "port.h"
#include "render_gpu.h"
#include "share.h"
#include "touch.h"
#include "../shaders/spirv.h"

volatile const WCHAR *xbox_fb_title_note;
static SDL_Window *s_win;
static SDL_GPUGraphicsPipeline *s_quad, *s_hole;
static SDL_GPUSampler *s_lin;
static char s_title[96] = "Marvel vs. Capcom 2";
static int (*s_guest)(void);
static Uint32 s_ev_wake, s_ev_done;
static atomic_int s_wake, s_loop;
static atomic_uint s_flips;

void xbox_FramebufferWindowStart(void) {}
void xbox_FramebufferWindowSet(uint32_t va, uint32_t pitch) { (void)va; (void)pitch; }
void xbox_FramebufferWindowSetAA(uint32_t sy) { (void)sy; }
void xbox_FramebufferWindowPresent(uint32_t va, uint32_t pitch) { (void)va; (void)pitch; }
void xbox_FramebufferWindowSetTitle(const uint16_t *name, int n) { (void)name; (void)n; }
void xbox_FramebufferWindowFrameStats(uint32_t d) { (void)d; s_flips++; }

void port_window_wake(void)
{
    SDL_Event e;
    if (!s_loop || atomic_exchange(&s_wake, 1)) return;
    memset(&e, 0, sizeof e);
    e.type = s_ev_wake;
    if (!SDL_PushEvent(&e)) s_wake = 0;
}

/* The next event, or none within ms. On Android SDL_WaitEventTimeout looks every millisecond, all through a game, and each
 * look wakes a core; this sleeps until an event is pushed. SDL tells a watcher just before the event is in the queue. */
#ifdef __ANDROID__
static SDL_Semaphore *s_ev_sem;
static bool SDLCALL ev_pushed(void *u, SDL_Event *e) { (void)u; (void)e; SDL_SignalSemaphore(s_ev_sem); return true; }
static bool next_event(SDL_Event *e, int ms)
{
    if (!s_ev_sem) {
        if (!(s_ev_sem = SDL_CreateSemaphore(0))) return SDL_WaitEventTimeout(e, ms);
        SDL_AddEventWatch(ev_pushed, NULL);
    }
    if (SDL_PollEvent(e)) return true;
    if (!SDL_WaitSemaphoreTimeout(s_ev_sem, ms)) return SDL_PollEvent(e);
    while (SDL_TryWaitSemaphore(s_ev_sem)) ;
    if (SDL_PollEvent(e)) return true;
    SDL_DelayNS(200000);
    return SDL_PollEvent(e);
}
#else
#define next_event SDL_WaitEventTimeout
#endif

static void *guest_thread(void *u)
{
    SDL_Event e;
    (void)u;
    s_guest();
    memset(&e, 0, sizeof e);
    e.type = s_ev_done;
    SDL_PushEvent(&e);
    return NULL;
}

static int quad_pipe(void)
{
    SDL_GPUGraphicsPipelineCreateInfo c;
    SDL_GPUColorTargetDescription ct;
    SDL_GPUSamplerCreateInfo sm;
    memset(&c, 0, sizeof c); memset(&ct, 0, sizeof ct); memset(&sm, 0, sizeof sm);
    c.vertex_shader = port_gpu_shader(spv_quad_vert, sizeof spv_quad_vert, 0, 0, 1);
    c.fragment_shader = port_gpu_shader(spv_quad_frag, sizeof spv_quad_frag, 1, 1, 1);
    c.primitive_type = SDL_GPU_PRIMITIVETYPE_TRIANGLESTRIP;
    c.rasterizer_state.enable_depth_clip = true;
    ct.format = SDL_GetGPUSwapchainTextureFormat(g_port_gpu, s_win);
    ct.blend_state.enable_blend = true;                     /* premultiplied */
    ct.blend_state.src_color_blendfactor = ct.blend_state.src_alpha_blendfactor = SDL_GPU_BLENDFACTOR_ONE;
    ct.blend_state.dst_color_blendfactor = ct.blend_state.dst_alpha_blendfactor = SDL_GPU_BLENDFACTOR_ONE_MINUS_SRC_ALPHA;
    c.target_info.color_target_descriptions = &ct; c.target_info.num_color_targets = 1;
    s_quad = SDL_CreateGPUGraphicsPipeline(g_port_gpu, &c);
    ct.blend_state.enable_blend = false;
    s_hole = SDL_CreateGPUGraphicsPipeline(g_port_gpu, &c);
    sm.min_filter = sm.mag_filter = SDL_GPU_FILTER_LINEAR;
    sm.address_mode_u = sm.address_mode_v = sm.address_mode_w = SDL_GPU_SAMPLERADDRESSMODE_CLAMP_TO_EDGE;
    s_lin = SDL_CreateGPUSampler(g_port_gpu, &sm);
    if (!s_quad || !s_lin) fprintf(stderr, "[WIN] picture shader: %s\n", SDL_GetError());
    return s_quad && s_lin;
}

static void quad(SDL_GPUCommandBuffer *cb, SDL_GPURenderPass *rp, SDL_GPUTexture *t, uint32_t tw, uint32_t th, SDL_FRect d, uint32_t W, uint32_t H, float alpha, int opaque, int smooth)
{
    struct { float dst[4], src[4]; } v = { { d.x / W * 2 - 1, 1 - d.y / H * 2, (d.x + d.w) / W * 2 - 1, 1 - (d.y + d.h) / H * 2 }, { 0, 0, 1, 1 } };
    struct { float size[2], ratio[2]; uint32_t mode; float alpha; uint32_t opaque, pad; } f = { { (float)tw, (float)th }, { tw / d.w, th / d.h }, 0, alpha, (uint32_t)opaque, 0 };
    SDL_GPUTextureSamplerBinding b = { t, s_lin };
    f.mode = f.ratio[0] < 0.999f || f.ratio[1] < 0.999f ? (smooth ? 0u : 1u) : f.ratio[0] > 1.001f || f.ratio[1] > 1.001f ? 2u : 0u;
    SDL_BindGPUFragmentSamplers(rp, 0, &b, 1);
    SDL_PushGPUVertexUniformData(cb, 0, &v, sizeof v);
    SDL_PushGPUFragmentUniformData(cb, 0, &f, sizeof f);
    SDL_DrawGPUPrimitives(rp, 4, 1, 0, 0);
}

static uint32_t s_shown;
static _Atomic int s_stretch, s_upscale = 1, s_vsync = 1, s_reserve, s_full;
static _Atomic int s_vsync_new, s_req_w, s_req_h, s_full_req = -1;
static SRWLOCK s_wl = SRWLOCK_INIT;
static uint32_t *s_border; static uint32_t s_border_w, s_border_h, s_border_v;
static char s_req_title[200]; static int s_title_new;
static Share *s_sh;                                          /* this is a game in a room's window: it has none of its own */
extern Share *port_ui_child(int *x, int *y, int *w, int *h);

/* ---- what the menus set (video/gpu_present.h) ---- */
void gpu_present_set_vsync(int on) { s_vsync = on != 0; s_vsync_new = 1; port_window_wake(); }
void gpu_present_set_stretch(int on) { s_stretch = on != 0; port_window_wake(); }
void gpu_present_set_upscale(int on) { s_upscale = on != 0; port_window_wake(); }
void gpu_present_set_reserve_right(uint32_t px) { s_reserve = (int)px; port_window_wake(); }
void gpu_present_set_border(const uint32_t *px, uint32_t w, uint32_t h)
{
    uint32_t *c = NULL; size_t i, n = (size_t)w * h;
    if (px && n && w <= SH_LW && h <= SH_LH && (c = (uint32_t *)malloc(n * 4)) != NULL)
        for (i = 0; i < n; i++) {                            /* over black */
            uint32_t p = px[i], a = p >> 24;
            c[i] = 0xFF000000u | (p >> 16 & 255) * a / 255 << 16 | (p >> 8 & 255) * a / 255 << 8 | (p & 255) * a / 255;
        }
    AcquireSRWLockExclusive(&s_wl);
    free(s_border); s_border = c; s_border_w = c ? w : 0; s_border_h = c ? h : 0; s_border_v++;
    ReleaseSRWLockExclusive(&s_wl);
    port_window_wake();
}
int  xbox_fb_is_fullscreen(void) { return s_sh ? (int)s_sh->full : s_full; }
int  port_window_is_full(void) { return s_full; }
void port_window_fullscreen(int on) { s_full_req = on != 0; port_window_wake(); }
void (*xbox_fb_fullscreen_changed)(int fullscreen);
int  (*xbox_fb_key_hook)(unsigned vk, long lparam, int down);
void (*xbox_fb_tick_hook)(void);
void xbox_fb_toggle_fullscreen(void)
{
    if (s_sh) { ShEvent e; memset(&e, 0, sizeof e); e.type = SE_FULL; port_share_put(&s_sh->to_room, &e); port_share_wake(s_sh); }
    else if (port_ui_root()) PostMessageA(port_ui_root(), WM_APP + 0x46, 0, 0);
    else {
        port_window_fullscreen(!s_full);
        if (xbox_fb_fullscreen_changed) xbox_fb_fullscreen_changed(!s_full);
    }
}
void port_window_request(int w, int h, const char *title)    /* any thread: a size (0: as it is), a title */
{
    AcquireSRWLockExclusive(&s_wl);
    if (title) { snprintf(s_req_title, sizeof s_req_title, "%s", title); s_title_new = 1; }
    ReleaseSRWLockExclusive(&s_wl);
    if (w > 0 && h > 0) { s_req_w = w; s_req_h = h; }
    port_window_wake();
}
static _Atomic int s_flash, s_text_on;
/* ---- the phone's keyboard: what is above it is the window (port_ui_size), so the room lays itself out there ---- */
static _Atomic int s_kb_px;                                 /* its height; -1: this Android does not tell */
static int s_typing, s_kb;                                  /* a line is being typed; the height in use */
static int s_full_w, s_full_h;
static _Atomic int s_pic_w, s_pic_h;                         /* the pictures the window takes now */
void port_window_keyboard(int px) { s_kb_px = px; port_window_wake(); }
int port_window_typing(void) { return s_kb > 0; }
int port_window_tall(void) { return s_full_h > s_full_w; }
int port_window_strip(void) { return s_kb > 0 || !port_touch_controls() ? 0 : port_touch_strip(s_full_w, s_full_h); }
void port_window_flash(void) { s_flash = 1; port_window_wake(); }
void port_window_text_input(int on, int x, int y, int w, int h) { (void)x; (void)y; (void)w; (void)h; s_text_on = on ? 2 : 1; port_window_wake(); }

/* ---- pictures from memory: each kept on the card until it changes ---- */
typedef struct { uint32_t id, version, w, h, used; SDL_GPUTexture *t; } Tex;
static Tex s_tex[96];
static uint32_t s_now;
static SDL_GPUTexture *tex_of(SDL_GPUCopyPass *cp, uint32_t id, uint32_t version, uint32_t w, uint32_t h, const uint32_t *px)
{
    int i, k = -1; Tex *t;
    for (i = 0; i < 64; i++) if (s_tex[i].t && s_tex[i].id == id) { k = i; break; }
    if (k < 0) for (k = 0, i = 0; i < 64; i++) { if (!s_tex[i].t) { k = i; break; } if (s_tex[i].used < s_tex[k].used) k = i; }
    t = &s_tex[k];
    if (t->t && (t->id != id || t->w != w || t->h != h)) { SDL_ReleaseGPUTexture(g_port_gpu, t->t); t->t = NULL; }
    if (!t->t) {
        if (!(t->t = port_gpu_texture(w, h, SDL_GPU_TEXTUREFORMAT_B8G8R8A8_UNORM, SDL_GPU_TEXTUREUSAGE_SAMPLER, 1))) return NULL;
        t->id = id; t->w = w; t->h = h; t->version = version - 1;
    }
    if (t->version != version) {
        SDL_GPUTransferBufferCreateInfo ci; SDL_GPUTransferBuffer *tb; void *m; SDL_GPUTextureTransferInfo ti; SDL_GPUTextureRegion rg;
        memset(&ci, 0, sizeof ci); ci.usage = SDL_GPU_TRANSFERBUFFERUSAGE_UPLOAD; ci.size = w * h * 4;
        if ((tb = SDL_CreateGPUTransferBuffer(g_port_gpu, &ci)) != NULL) {
            if ((m = SDL_MapGPUTransferBuffer(g_port_gpu, tb, false)) != NULL) {
                memcpy(m, px, (size_t)w * h * 4); SDL_UnmapGPUTransferBuffer(g_port_gpu, tb);
                memset(&ti, 0, sizeof ti); memset(&rg, 0, sizeof rg);
                ti.transfer_buffer = tb; rg.texture = t->t; rg.w = w; rg.h = h; rg.d = 1;
                SDL_UploadToGPUTexture(cp, &ti, &rg, true);
                t->version = version;
            }
            SDL_ReleaseGPUTransferBuffer(g_port_gpu, tb);
        }
    }
    t->used = s_now;
    return t->t;
}

/* ---- one screen: the list of what is drawn, bottom first ---- */
typedef struct { SDL_GPUTexture *t; uint32_t w, h; SDL_FRect d; int opaque, smooth, hole; float alpha; SDL_Rect clip; } Item;
static Item s_it[80];
static int s_nit;
static void item(SDL_GPUTexture *t, uint32_t w, uint32_t h, float x, float y, float dw, float dh, int opaque, int smooth, const SDL_Rect *clip)
{
    Item *i;
    if (!t || s_nit >= 80 || clip->w <= 0 || clip->h <= 0) return;
    i = &s_it[s_nit++];
    i->t = t; i->w = w; i->h = h; i->d.x = x; i->d.y = y; i->d.w = dw; i->d.h = dh; i->opaque = opaque; i->smooth = smooth; i->hole = 0; i->alpha = 1.0f; i->clip = *clip;
}
static void item_border(SDL_GPUTexture *t, uint32_t w, uint32_t h, const SDL_Rect *a)      /* covers the area, centred */
{
    float k = SDL_max((float)a->w / (float)w, (float)a->h / (float)h), dw = w * k, dh = h * k;
    item(t, w, h, a->x + (a->w - dw) / 2, a->y + (a->h - dh) / 2, dw, dh, 1, 0, a);
}
_Atomic int port_picture_h;                                  /* the game's picture on the screen, for the render scale "Screen" */
static void item_frame(SDL_GPUTexture *t, uint32_t w, uint32_t h, const SDL_Rect *a, int stretch, int up)
{
    float dw = (float)a->w, dh = (float)a->h;                /* 4:3, centred, on whole pixels */
    if (!stretch) { dw = dh * 4.0f / 3.0f; if (dw > (float)a->w) { dw = (float)a->w; dh = dw * 3.0f / 4.0f; } }
    dw = SDL_floorf(dw + 0.5f); dh = SDL_floorf(dh + 0.5f);
    port_picture_h = (int)dh;
    item(t, w, h, a->x + SDL_floorf((a->w - dw) / 2), a->y + SDL_floorf((a->h - dh) / 2), dw, dh, 1, !up, a);
}
#define ID_GAME   0xF0000001u
#define ID_BORDER 0xF0000002u
#define ID_HOLE   0xF0000003u
static void game_items(SDL_GPUCopyPass *cp, Share *s, const SDL_Rect *a, uint32_t gen)     /* a room's game, in its place */
{
    ShLayer l[SH_LAYERS]; uint32_t n, q, i, k; SDL_Rect all = *a;
    if (s->direct && s->direct == s->surf) {                 /* it is on the layer below: any picture will do for a hole */
        static const uint32_t none;
        item(tex_of(cp, ID_HOLE, 1, 1, 1, &none), 1, 1, (float)a->x, (float)a->y, (float)a->w, (float)a->h, 0, 1, a);
        if (s_nit) s_it[s_nit - 1].hole = 1;
        return;
    }
    for (i = 0; i < 100; i++) {                              /* its list, read whole */
        q = s->lseq; if (q & 1) { SDL_DelayNS(20000); continue; }
        n = s->nl < SH_LAYERS ? s->nl : SH_LAYERS; memcpy(l, s->l, sizeof l);
        if (s->lseq == q) break;
    }
    if (i == 100) n = 0;
    for (i = 0; i < n; i++) if (l[i].id == ID_BORDER && !s->stretch) item_border(tex_of(cp, ID_BORDER ^ gen << 8, l[i].version, (uint32_t)l[i].w, (uint32_t)l[i].h, SH_LAYER(s, i, l[i].buf)), (uint32_t)l[i].w, (uint32_t)l[i].h, &all);
    do { k = s->latest; s->reading = k; } while (s->latest != k);
    if (k < 3 && s->f[k].w && s->f[k].w <= SH_FW && s->f[k].h <= SH_FH)
        item_frame(tex_of(cp, ID_GAME, s->frames + gen * 100000000u, s->f[k].w, s->f[k].h, SH_FRAME(s, k)), s->f[k].w, s->f[k].h, &all, (int)s->stretch, (int)s->upscale);
    s->reading = 3;
    for (i = 0; i < n; i++) if (l[i].id != ID_BORDER && !s->edit && l[i].w > 0 && l[i].h > 0 && l[i].w <= SH_LW && l[i].h <= SH_LH)
        item(tex_of(cp, l[i].id | 0x80000000u ^ gen << 16, l[i].version, (uint32_t)l[i].w, (uint32_t)l[i].h, SH_LAYER(s, i, l[i].buf)), (uint32_t)l[i].w, (uint32_t)l[i].h,
             (float)(a->x + l[i].x), (float)(a->y + l[i].y), (float)l[i].w, (float)l[i].h, l[i].opaque, 1, &all);
}
static void compose(SDL_GPUCopyPass *cp, uint32_t W, uint32_t H)
{
    PortLayer pl[32]; int n, i, gx, gy, gw, gh, fresh; uint32_t w, h; Share *g; SDL_GPUTexture *t;
    SDL_Rect all = { 0, 0, (int)W, (int)H }, a = all;
    static Share *last; static uint32_t gen;
    s_nit = 0; s_now++;
    if (s_sh) { a.x = s_sh->x; a.y = s_sh->y; a.w = (int)s_sh->w; a.h = (int)s_sh->h; }     /* a room's game, on its layer */
    else { a.w -= s_reserve; if (a.w < 1) a.w = 1; }
    if (!port_ui_root()) {
        AcquireSRWLockExclusive(&s_wl);
        if (s_border && !s_stretch) item_border(tex_of(cp, ID_BORDER, s_border_v, s_border_w, s_border_h, s_border), s_border_w, s_border_h, &a);
        ReleaseSRWLockExclusive(&s_wl);
        if ((t = port_frame_take(&w, &h, &fresh)) != NULL) item_frame(t, w, h, &a, s_stretch, s_upscale);
    }
    port_ui_lock();
    g = port_ui_child(&gx, &gy, &gw, &gh);
    if (g && g != last) { last = g; gen++; }
    n = port_ui_layers(pl, 32);
    if (port_touch_editing() && !port_ui_root()) n = 0;      /* the controls are being arranged: no menu over the game */
    for (i = 0; i < n; i++) {
        item(tex_of(cp, pl[i].id, pl[i].version, (uint32_t)pl[i].w, (uint32_t)pl[i].h, pl[i].px), (uint32_t)pl[i].w, (uint32_t)pl[i].h,
             (float)(pl[i].x + (s_sh ? a.x : 0)), (float)(pl[i].y + (s_sh ? a.y : 0)), (float)pl[i].w, (float)pl[i].h, pl[i].opaque, 1, s_sh ? &a : &all);
        if (g && i == (port_menu_open() ? n - 1 : 0)) {      /* over the room's own picture, under its panel and banner; its menu over the banner */
            SDL_Rect r = { gx, gy, gw, gh };
            if (r.x + r.w > all.w) r.w = all.w - r.x;
            if (r.y + r.h > all.h) r.h = all.h - r.y;
            if (r.w > 0 && r.h > 0) game_items(cp, g, &r, gen & 63);
        }
    }
    port_ui_unlock();
    if (s_sh) return;
#ifdef __ANDROID__
    if (g) { g->x = gx; g->y = gy; }
    if (s_kb > 0) return;                                    /* typing: no controls */
#endif
    {   /* the touch controls, over the game's part */
        SDL_Rect r = a; TouchPic p[TOUCH_PICS];
        if (port_ui_root()) { static SDL_Rect had; if (g) { had.x = gx; had.y = gy; had.w = gw; had.h = gh; } if (had.w > 0) r = had; }
        i = port_touch_controls() ? port_touch_strip((int)W, (int)H) : 0;
        if (i) { r.x = 0; r.y = (int)H - i; r.w = (int)W; r.h = i; }     /* held upright: under everything */
        n = port_touch_pics(p, r.x, r.y, r.w, r.h, i != 0, (int)W, (int)H);
        for (i = 0; i < n; i++) { int k = s_nit; item(tex_of(cp, 0xE0000000u + (uint32_t)p[i].id, p[i].version, (uint32_t)p[i].w, (uint32_t)p[i].h, p[i].px), (uint32_t)p[i].w, (uint32_t)p[i].h, (float)p[i].x, (float)p[i].y, (float)(p[i].dw ? p[i].dw : p[i].w), (float)(p[i].dh ? p[i].dh : p[i].h), 0, 1, &all); if (s_nit > k) s_it[k].alpha = p[i].a; }
    }
}
static void draw_items(SDL_GPUCommandBuffer *cb, SDL_GPUTexture *to, uint32_t W, uint32_t H)
{
    SDL_GPUColorTargetInfo ct; SDL_GPURenderPass *rp; int i;
    memset(&ct, 0, sizeof ct);
    ct.texture = to; ct.load_op = SDL_GPU_LOADOP_CLEAR; ct.store_op = SDL_GPU_STOREOP_STORE; ct.clear_color.a = 1.0f;
    rp = SDL_BeginGPURenderPass(cb, &ct, 1, NULL);
    SDL_BindGPUGraphicsPipeline(rp, s_quad);
    for (i = 0; i < s_nit; i++) {
        SDL_Rect c = s_it[i].clip;
        if (s_it[i].hole != (i && s_it[i - 1].hole)) SDL_BindGPUGraphicsPipeline(rp, s_it[i].hole ? s_hole : s_quad);
        if (c.x < 0) { c.w += c.x; c.x = 0; }
        if (c.y < 0) { c.h += c.y; c.y = 0; }
        if (c.w <= 0 || c.h <= 0) continue;
        SDL_SetGPUScissor(rp, &c);
        quad(cb, rp, s_it[i].t, s_it[i].w, s_it[i].h, s_it[i].d, W, H, s_it[i].hole ? 0.0f : s_it[i].alpha, s_it[i].opaque, s_it[i].smooth);
    }
    SDL_EndGPURenderPass(rp);
}
static pthread_mutex_t s_pm = PTHREAD_MUTEX_INITIALIZER;       /* one thread shows a picture at a time */
#ifdef __ANDROID__
/* Android gave the window a new surface (back from another app): the pictures have to go there. SDL moves over only when the
 * driver calls the old one lost, and some take pictures for it for good: a black screen with the game running. So always. */
static _Atomic int s_fresh; static int s_none;                 /* a new surface; pictures in a row that found no way to the screen */
void port_window_fresh(void) { s_fresh = 1; port_window_wake(); }
static int screen_there(void) { return SDL_GetPointerProperty(SDL_GetWindowProperties(s_win), SDL_PROP_WINDOW_ANDROID_WINDOW_POINTER, NULL) != NULL; }
#endif
static void present_locked(void)
{
    SDL_GPUCommandBuffer *cb;
    SDL_GPUTexture *sc = NULL;
    SDL_GPUCopyPass *cp;
    Uint32 W = 0, H = 0;
#ifdef __ANDROID__      /* back in front, but not on the screen yet: SDL would fail to make its surface and then destroy the old one twice */
    if (!s_sh && (s_fresh || !screen_there())) return;
#endif
    if (!(cb = SDL_AcquireGPUCommandBuffer(g_port_gpu))) return;
    if (!SDL_WaitAndAcquireGPUSwapchainTexture(cb, s_win, &sc, &W, &H) || !sc) {   /* minimised */
        SDL_SubmitGPUCommandBuffer(cb);
#ifdef __ANDROID__
        s_none++;
#endif
        return;
    }
#ifdef __ANDROID__
    s_none = 0;
#endif
    s_pic_w = (int)W; s_pic_h = (int)H;
    cp = SDL_BeginGPUCopyPass(cb);
    compose(cp, W, H);
    SDL_EndGPUCopyPass(cp);
    draw_items(cb, sc, W, H);
    SDL_SubmitGPUCommandBuffer(cb);
    s_shown++;
}

static void present(void) { pthread_mutex_lock(&s_pm); present_locked(); pthread_mutex_unlock(&s_pm); }

/* A new frame of the game, on the graphics thread. On Android that thread shows it itself: a phone's frame rate manager
 * (MediaTek's FPSGO) sets the cores' speed by the work of the thread that shows the pictures, and the window's does next
 * to none, so a fight ran at half the clock. The window's thread still shows what changes while no frames come. */
static int s_here = -1;
static _Atomic Uint64 s_here_at;
static _Atomic int s_bg;
static int here_lately(void) { return s_here > 0 && s_here_at && SDL_GetTicks() - s_here_at < 100; }
#ifdef __ANDROID__
/* A room's game and its layer (share.h, layer_android.c). A surface comes with a number, and the game leaves it alone once
 * the room has another number or none: drawing on one that is gone can wait for ever. */
extern ANativeWindow *port_layer_window;
static void apply_present(int say);
static ANativeWindow *_Atomic s_nw_new; static _Atomic uint32_t s_nw_num;
static uint32_t s_layer, s_layer_try;                        /* the one it shows on, the one it has */
static int s_layer_bad;
static Uint64 s_layer_at;
void port_window_surface(ANativeWindow *w, uint32_t n) { s_nw_num = n; if ((w = atomic_exchange(&s_nw_new, w)) != NULL) ANativeWindow_release(w); }
static void layer_tick(void)                                  /* on the thread that made s_win */
{
    ANativeWindow *w;
    if (!s_win || s_here == 0) return;
    pthread_mutex_lock(&s_pm);
    if (s_layer && (s_layer != s_sh->surf && !s_sh->hold || s_nw_new || s_layer_bad > 30)) {
        if (s_layer_bad > 30) { fprintf(stderr, "[WIN] no pictures on layer %u: %s\n", s_layer, SDL_GetError()); s_layer_try = 0; }
        s_layer = 0; s_layer_bad = 0; s_sh->direct = 0;
        SDL_ReleaseWindowFromGPUDevice(g_port_gpu, s_win);
        port_share_wake(s_sh);
    }
    if ((w = atomic_exchange(&s_nw_new, NULL)) != NULL) {
        if (port_layer_window) ANativeWindow_release(port_layer_window);
        port_layer_window = w; s_layer_try = s_nw_num; s_layer_at = 0;
    }
    if (!s_layer && s_layer_try && s_layer_try == s_sh->surf && !s_sh->hold && SDL_GetTicks() >= s_layer_at) {
        s_layer_at = SDL_GetTicks() + 300;                    /* the game before this one may still have it */
        SDL_SetWindowSize(s_win, ANativeWindow_getWidth(port_layer_window), ANativeWindow_getHeight(port_layer_window));
        if (!SDL_ClaimWindowForGPUDevice(g_port_gpu, s_win)) fprintf(stderr, "[WIN] layer %u: %s\n", s_layer_try, SDL_GetError());
        else if (!s_quad && !quad_pipe()) { SDL_ReleaseWindowFromGPUDevice(g_port_gpu, s_win); s_here = 0; }
        else { apply_present(1); s_layer = s_layer_try; }
    }
    pthread_mutex_unlock(&s_pm);
}
static int layer_present(void)                                /* 0: through the shared memory */
{
    int r = 0;
    if (!s_win || s_here == 0) return 0;
    pthread_mutex_lock(&s_pm);
    s_sh->busy = 1;                                           /* first this, then the look: the room does it the other way round */
    if (s_sh->hold) r = 1;
    else if (s_layer && s_layer == s_sh->surf) {
        uint32_t n = s_shown;
        s_here_at = SDL_GetTicks();
        present_locked();
        if (n == s_shown) s_layer_bad++;
        else { s_layer_bad = 0; r = 1; if (s_sh->direct != s_layer) { s_sh->latest = 3; s_sh->direct = s_layer; port_share_wake(s_sh); } }
    }
    s_sh->busy = 0;
    pthread_mutex_unlock(&s_pm);
    return r;
}
/* The room's side: its layer's number, and whether the game must keep off. */
static _Atomic uint32_t s_surf;
static void layer_wait(Share *s) { int i; for (i = 0; s && s->direct && s->busy && i < 100; i++) SDL_Delay(5); }
static void layer_tell(void) { Share *s = port_share_room(); int v; if (!s) return; do { v = s_bg; s->hold = (uint32_t)v; s->surf = s_surf; } while (v != s_bg); }
void port_window_layer(uint32_t n)
{
    Share *s = port_share_room();
    s_surf = n;
    if (s) { s->surf = n; if (!n) layer_wait(s); }
    port_window_wake();
}
#endif
void port_window_frame(void)
{
#ifdef __ANDROID__
    if (s_sh) { if (!layer_present()) port_window_wake(); return; }
    if (s_here < 0) { const char *e = getenv("MVC2_PRESENT_HERE"); s_here = !(e && *e == '0'); }
    if (s_here && s_loop) {
        pthread_mutex_lock(&s_pm);
        if (!s_bg) { s_here_at = SDL_GetTicks(); present_locked(); }
        pthread_mutex_unlock(&s_pm);
        return;
    }
#endif
    port_window_wake();
}

/* Android is about to take the window's surface (GameActivity.onPause): the graphics thread's last picture is out first,
 * and it shows none until the window is back. On a surface that is gone it waited for ever. */
void port_window_pausing(void)
{
    int i;
    s_bg = 1;
#ifdef __ANDROID__
    { Share *s = port_share_room(); if (s) { s->hold = 1; layer_wait(s); } }
#endif
    for (i = 0; i < 100 && pthread_mutex_trylock(&s_pm); i++) SDL_Delay(5);
    if (i < 100) pthread_mutex_unlock(&s_pm);
}

/* A picture on the card into memory (waits for the card). */
static int read_back(SDL_GPUTexture *t, uint32_t w, uint32_t h, void *out)
{
    static SDL_GPUTransferBuffer *tb; static uint32_t cap;
    SDL_GPUCommandBuffer *cb; SDL_GPUCopyPass *cp; SDL_GPUTextureRegion rg; SDL_GPUTextureTransferInfo ti; SDL_GPUFence *f; void *m;
    if (cap < w * h * 4) {
        if (tb) SDL_ReleaseGPUTransferBuffer(g_port_gpu, tb);
        tb = port_download_buffer(g_port_gpu, w * h * 4); cap = tb ? w * h * 4 : 0;
    }
    if (!tb || !(cb = SDL_AcquireGPUCommandBuffer(g_port_gpu))) return 0;
    cp = SDL_BeginGPUCopyPass(cb);
    memset(&rg, 0, sizeof rg); memset(&ti, 0, sizeof ti);
    rg.texture = t; rg.w = w; rg.h = h; rg.d = 1; ti.transfer_buffer = tb;
    SDL_DownloadFromGPUTexture(cp, &rg, &ti);
    SDL_EndGPUCopyPass(cp);
    if (!(f = SDL_SubmitGPUCommandBufferAndAcquireFence(cb))) return 0;
    SDL_WaitForGPUFences(g_port_gpu, true, &f, 1);
    SDL_ReleaseGPUFence(g_port_gpu, f);
    if (!(m = SDL_MapGPUTransferBuffer(g_port_gpu, tb, false))) return 0;
    port_download_ready(m, w * h * 4);
    memcpy(out, m, (size_t)w * h * 4);
    SDL_UnmapGPUTransferBuffer(g_port_gpu, tb);
    return 1;
}

/* The frame a fight was decided on, small, for the room's winner's screen (gpu_backend.c on Windows). */
#define GRAB_W 400
#define GRAB_H 300
static _Atomic int s_grab_want, s_grab_have;
static uint32_t s_grab[GRAB_W * GRAB_H];
static SRWLOCK s_gl = SRWLOCK_INIT;
void mvc2_frame_grab_request(void) { s_grab_want = 1; }
int mvc2_frame_grab_get(uint32_t *out, int *w, int *h)
{
    int got;
    AcquireSRWLockShared(&s_gl); got = s_grab_have; if (got) memcpy(out, s_grab, sizeof s_grab); ReleaseSRWLockShared(&s_gl);
    *w = GRAB_W; *h = GRAB_H;
    return got;
}
static void grab(const uint32_t *px, uint32_t w, uint32_t h)
{
    uint32_t x, y;
    if (!s_grab_want || w < GRAB_W / 2 || h < GRAB_H / 2) return;
    s_grab_want = 0;
    AcquireSRWLockExclusive(&s_gl);
    for (y = 0; y < GRAB_H; y++) for (x = 0; x < GRAB_W; x++) {
        uint32_t y0 = y * h / GRAB_H, y1 = (y + 1) * h / GRAB_H, x0 = x * w / GRAB_W, x1 = (x + 1) * w / GRAB_W, u, v, n = 0, r = 0, g = 0, b = 0;
        if (y1 <= y0) y1 = y0 + 1;
        if (x1 <= x0) x1 = x0 + 1;
        for (v = y0; v < y1; v++) for (u = x0; u < x1; u++) { uint32_t c = px[v * w + u]; b += c & 255; g += c >> 8 & 255; r += c >> 16 & 255; n++; }
        s_grab[y * GRAB_W + x] = b / n | (g / n) << 8 | (r / n) << 16;
    }
    s_grab_have = 1;
    ReleaseSRWLockExclusive(&s_gl);
}

/* A game in a room: its newest frame and its menus' pictures into the shared memory. */
static void share_out(int layers)
{
    static struct { uint32_t id, version, buf; int w, h; } had[SH_LAYERS];
    static uint32_t bver = ~0u;
    SDL_GPUTexture *t; uint32_t w, h; int fresh, any = 0;
#ifdef __ANDROID__
    static int stale;
    if (s_layer || s_sh->direct || s_sh->hold) {                        /* it shows its pictures itself, or nobody looks */
        stale = 1;
        if (layers && s_sh->direct && !here_lately()) layer_present();
        if (s_grab_want) {
            uint32_t *px;
            pthread_mutex_lock(&s_pm);
            if ((t = port_frame_take(&w, &h, &fresh)) != NULL && (px = (uint32_t *)malloc((size_t)w * h * 4)) != NULL) { if (read_back(t, w, h, px)) grab(px, w, h); free(px); }
            pthread_mutex_unlock(&s_pm);
        }
        return;
    }
    if (stale) { stale = 0; layers = 1; }
#endif
    t = port_frame_take(&w, &h, &fresh);
    if (t && fresh && w <= SH_FW && h <= SH_FH) {
        uint32_t k = 0, l = s_sh->latest, r = s_sh->reading;
        while (k == l || k == r) k++;
        if (k < 3 && read_back(t, w, h, SH_FRAME(s_sh, k))) {
            s_sh->f[k].w = w; s_sh->f[k].h = h; s_sh->frames++; s_sh->latest = k; any = 1; s_shown++;
            grab(SH_FRAME(s_sh, k), w, h);
        }
    }
    if ((int)s_sh->stretch != s_stretch || (int)s_sh->upscale != s_upscale) { s_sh->stretch = (uint32_t)s_stretch; s_sh->upscale = (uint32_t)s_upscale; any = 1; }
    if (layers || bver != s_border_v) {
        PortLayer pl[32]; int n, i, m = 0; ShLayer out[SH_LAYERS];
        port_ui_lock(); AcquireSRWLockExclusive(&s_wl);
        memset(out, 0, sizeof out);
        n = port_ui_layers(pl + 1, 31);
        memset(&pl[0], 0, sizeof pl[0]);
        pl[0].id = ID_BORDER; pl[0].version = bver = s_border_v; pl[0].w = (int)s_border_w; pl[0].h = (int)s_border_h; pl[0].px = s_border; pl[0].opaque = 1;
        for (i = s_border ? 0 : 1; i <= n && m < SH_LAYERS; i++) {
            if (pl[i].w > SH_LW || pl[i].h > SH_LH) continue;
            if (had[m].id != pl[i].id || had[m].version != pl[i].version || had[m].w != pl[i].w || had[m].h != pl[i].h) {
                had[m].buf ^= 1;
                memcpy(SH_LAYER(s_sh, m, had[m].buf), pl[i].px, (size_t)pl[i].w * pl[i].h * 4);
                had[m].id = pl[i].id; had[m].version = pl[i].version; had[m].w = pl[i].w; had[m].h = pl[i].h;
            }
            out[m].x = pl[i].x; out[m].y = pl[i].y; out[m].w = pl[i].w; out[m].h = pl[i].h; out[m].opaque = pl[i].opaque;
            out[m].id = pl[i].id; out[m].version = pl[i].version; out[m].buf = had[m].buf;
            m++;
        }
        ReleaseSRWLockExclusive(&s_wl); port_ui_unlock();
        s_sh->lseq++; memcpy(s_sh->l, out, sizeof out); s_sh->nl = (uint32_t)m; s_sh->lseq++;
        any = 1;
    }
    if (any) port_share_wake(s_sh);
}

/* MVC2_SHOT=<file.bmp>:<seconds> (tests): the frame the window shows, once */
static void shot(void)
{
    static const char *e; static int done; static char path[1024]; static Uint64 at; static unsigned n;
    const char *c; int W, H; SDL_GPUTexture *to; SDL_GPUCommandBuffer *cb; SDL_GPUCopyPass *cp; uint32_t *px;
    if (done) return;
    if (!e) {
        if (!(e = getenv("MVC2_SHOT")) || !(c = strrchr(e, ':'))) { done = 1; return; }
        snprintf(path, sizeof path, "%.*s", (int)(c - e), e); at = (Uint64)atoi(c + 1) * 1000;
    }
    if (SDL_GetTicks() < at * (n + 1) || !s_win) return;
    SDL_GetWindowSizeInPixels(s_win, &W, &H);
    to = port_gpu_texture((uint32_t)W, (uint32_t)H, SDL_GetGPUSwapchainTextureFormat(g_port_gpu, s_win), SDL_GPU_TEXTUREUSAGE_COLOR_TARGET | SDL_GPU_TEXTUREUSAGE_SAMPLER, 1);
    px = (uint32_t *)malloc((size_t)W * H * 4); cb = SDL_AcquireGPUCommandBuffer(g_port_gpu);
    if (!to || !px || !cb) return;
    cp = SDL_BeginGPUCopyPass(cb); compose(cp, (uint32_t)W, (uint32_t)H); SDL_EndGPUCopyPass(cp);
    draw_items(cb, to, (uint32_t)W, (uint32_t)H);
    SDL_SubmitGPUCommandBuffer(cb);
    if (read_back(to, (uint32_t)W, (uint32_t)H, px)) {
        int bgr = SDL_GetGPUSwapchainTextureFormat(g_port_gpu, s_win) == SDL_GPU_TEXTUREFORMAT_B8G8R8A8_UNORM;
        SDL_Surface *s = SDL_CreateSurfaceFrom(W, H, bgr ? SDL_PIXELFORMAT_XRGB8888 : SDL_PIXELFORMAT_XBGR8888, px, W * 4);
        char p[1100];
        snprintf(p, sizeof p, "%s_%02u.bmp", path, n);
        SDL_SaveBMP(s, p); SDL_DestroySurface(s);
    }
    n++;
    SDL_ReleaseGPUTexture(g_port_gpu, to); free(px);
}

/* MVC2_KEYS=<ms>:<key>,... (tests): keys pressed for 80 ms each, by SDL's names, at those times; "@x;y" is a click. */
static void script_keys(void)
{
    static const char *p; static int on = -1; static Uint64 at, up; static SDL_Event last; char name[40]; long ms; int n;
    if (on < 0) { p = getenv("MVC2_KEYS"); on = p != NULL; }
    if (up && SDL_GetTicks() >= up) { up = 0; last.type = last.type == SDL_EVENT_KEY_DOWN ? SDL_EVENT_KEY_UP : SDL_EVENT_MOUSE_BUTTON_UP; SDL_PushEvent(&last); }
    if (!on || up || !*p) return;
    if (sscanf(p, "%ld:%39[^,]%n", &ms, name, &n) != 2) { on = 0; return; }
    at = (Uint64)ms;
    if (SDL_GetTicks() < at) return;
    p += n; if (*p == ',') p++;
    memset(&last, 0, sizeof last);
    if (name[0] == '@') {
        float x = 0, y = 0; sscanf(name + 1, "%f;%f", &x, &y);
        last.type = SDL_EVENT_MOUSE_MOTION; last.motion.x = x; last.motion.y = y; SDL_PushEvent(&last);
        memset(&last, 0, sizeof last); last.type = SDL_EVENT_MOUSE_BUTTON_DOWN; last.button.button = 1; last.button.x = x; last.button.y = y;
    } else {
        last.type = SDL_EVENT_KEY_DOWN; last.key.key = SDL_GetKeyFromName(name); last.key.scancode = SDL_GetScancodeFromKey(last.key.key, &last.key.mod);
        if (!strcmp(name, "Enter")) last.key.key = SDLK_RETURN;
    }
    SDL_PushEvent(&last); up = SDL_GetTicks() + 80;
}

static int setting(const char *env, int dflt) { const char *e = getenv(env); return e && *e ? atoi(e) != 0 : dflt; }

static int vk_of(SDL_Keycode k)
{
    int v = xbox_InputSdlKeyToVk((int)k);
    if (v) return v;
    if (k >= SDLK_F1 && k <= SDLK_F12) return VK_F1 + (int)(k - SDLK_F1);
    switch (k) { case SDLK_BACKSPACE: return VK_BACK; case SDLK_RETURN: case SDLK_KP_ENTER: return VK_RETURN; case SDLK_LALT: case SDLK_RALT: return VK_MENU; }
    return 0;
}
static int is_text(SDL_Keycode k, SDL_Keymod m) { return k >= 32 && k < 127 && !(m & (SDL_KMOD_CTRL | SDL_KMOD_ALT | SDL_KMOD_GUI)); }
static void apply_present(int say)
{   /* the newest frame at each refresh; without waiting only when asked */
    SDL_GPUPresentMode m = SDL_GPU_PRESENTMODE_VSYNC;
    if (!s_vsync && SDL_WindowSupportsGPUPresentMode(g_port_gpu, s_win, SDL_GPU_PRESENTMODE_IMMEDIATE)) m = SDL_GPU_PRESENTMODE_IMMEDIATE;
    else if (SDL_WindowSupportsGPUPresentMode(g_port_gpu, s_win, SDL_GPU_PRESENTMODE_MAILBOX)) m = SDL_GPU_PRESENTMODE_MAILBOX;
    SDL_SetGPUSwapchainParameters(g_port_gpu, s_win, SDL_GPU_SWAPCHAINCOMPOSITION_SDR, m);
    if (say) fprintf(stderr, "[WIN] %s, %s video, present %s\n", SDL_GetPlatform(), SDL_GetCurrentVideoDriver(),
                     m == SDL_GPU_PRESENTMODE_VSYNC ? "vsync" : m == SDL_GPU_PRESENTMODE_MAILBOX ? "mailbox" : "immediate");
}
static void on_finger(const SDL_Event *e);
static void on_event(const SDL_Event *e)                     /* a window's own event: the menus first, then the game */
{
    int took = 0;
    float d = s_win ? SDL_GetWindowPixelDensity(s_win) : 1.0f;
    switch (e->type) {
    case SDL_EVENT_KEY_DOWN: case SDL_EVENT_KEY_UP: {
        int down = e->type == SDL_EVENT_KEY_DOWN, vk = vk_of(e->key.key);
        SDL_Keycode ch = SDL_GetKeyFromScancode(e->key.scancode, e->key.mod, false);
        char t[2] = { 0, 0 };
        long l = (long)(e->key.raw & 0xFF) << 16 | (e->key.repeat || !down ? 1L << 30 : 0) | (e->key.mod & SDL_KMOD_ALT ? 1L << 29 : 0) | (down ? 0 : 1L << 31);
#ifdef __ANDROID__                                        /* a phone's keyboard sends its text apart */
        if (SDL_TextInputActive(s_win)) ch = 0;
#endif
        if (is_text(ch, e->key.mod)) t[0] = (char)ch;
        if (e->key.key == SDLK_AC_BACK) vk = VK_F1;
        if (!s_sh && port_touch_editing()) { if (down && (vk == VK_F1 || vk == VK_ESCAPE || vk == VK_RETURN)) port_touch_edit_done(); return; }
        if (vk) took = port_ui_key((unsigned)vk, l, down, down ? t : NULL);
        break; }
#ifdef __ANDROID__
    case SDL_EVENT_TEXT_INPUT: {
        const char *p;
        for (p = e->text.text; *p; p++) if (*p >= 32 && *p < 127) { char c[2] = { *p, 0 }; port_ui_key(0xE7 /* VK_PACKET */, 1, 1, c); port_ui_key(0xE7, 1, 0, NULL); }
        return; }
#endif
    case SDL_EVENT_FINGER_DOWN: case SDL_EVENT_FINGER_UP: case SDL_EVENT_FINGER_MOTION: case SDL_EVENT_FINGER_CANCELED: on_finger(e); return;
    case SDL_EVENT_MOUSE_MOTION: took = port_ui_mouse((int)(e->motion.x * d), (int)(e->motion.y * d), 0, 0, 0); break;
    case SDL_EVENT_MOUSE_BUTTON_DOWN: case SDL_EVENT_MOUSE_BUTTON_UP:
        took = port_ui_mouse((int)(e->button.x * d), (int)(e->button.y * d), e->button.button, e->type == SDL_EVENT_MOUSE_BUTTON_DOWN, 0); break;
    case SDL_EVENT_MOUSE_WHEEL: took = port_ui_mouse((int)(e->wheel.mouse_x * d), (int)(e->wheel.mouse_y * d), 0, 0, e->wheel.y > 0 ? 1 : -1); break;
    }
    if (!took || e->type == SDL_EVENT_KEY_UP || e->type == SDL_EVENT_MOUSE_BUTTON_UP) xbox_InputSdlEvent(e);
}

/* ---- in the background (Android): SDL stops the window's thread and the sound; an offline game waits too ---- */
int port_window_background(void) { return s_bg; }
void port_background_wait(void)
{
    extern int mvc2_net_session(void);
    while (s_bg && !mvc2_net_session()) SDL_Delay(20);
}
static bool SDLCALL life(void *u, SDL_Event *e)
{
    (void)u;
    if (e->type == SDL_EVENT_WILL_ENTER_BACKGROUND) s_bg = 1;
    if (e->type == SDL_EVENT_DID_ENTER_FOREGROUND) { s_bg = 0; port_window_wake(); }
    return true;
}

/* ---- the touch screen: the controls (touch.c) first, then it is the mouse ---- */
static void press_key(int vk) { SDL_Event k; memset(&k, 0, sizeof k); k.type = SDL_EVENT_KEY_DOWN; k.key.key = SDLK_F1 + (SDL_Keycode)(vk - VK_F1); k.key.scancode = (SDL_Scancode)(SDL_SCANCODE_F1 + (vk - VK_F1)); on_event(&k); k.type = SDL_EVENT_KEY_UP; on_event(&k); }
static void on_finger(const SDL_Event *e)
{
    static SDL_FingerID mouse; static int held;
    int W, H, x, y, r, t = e->type == SDL_EVENT_FINGER_DOWN ? 1 : e->type == SDL_EVENT_FINGER_MOTION ? 0 : -1;
    SDL_GetWindowSizeInPixels(s_win, &W, &H);
    x = (int)(e->tfinger.x * (float)W); y = (int)(e->tfinger.y * (float)H);
    r = s_kb > 0 && t > 0 ? 0 : port_touch_finger(e->tfinger.fingerID, x, y, t);
    if (r == 2) press_key(VK_F1);
    if (r == 3) press_key(VK_F2);
    if (r && t < 0 && held && mouse == e->tfinger.fingerID) { held = 0; port_ui_mouse(x, y, 1, 0, 0); }     /* its touch opened the controls' editor */
    if (r) return;
    if (t > 0 && !held) { held = 1; mouse = e->tfinger.fingerID; port_ui_mouse(x, y, 0, 0, 0); port_ui_mouse(x, y, 1, 1, 0); }
    else if (held && mouse == e->tfinger.fingerID) { if (t < 0) { held = 0; port_ui_mouse(x, y, 1, 0, 0); } else port_ui_mouse(x, y, 0, 0, 0); }
}

#ifndef __ANDROID__
/* The pads are the game's only while its window is in front (a desktop that never tells of the focus: always). */
extern volatile int mvc2_pad_behind;
static int in_front(void) { static volatile int had; int f = (SDL_GetWindowFlags(s_win) & SDL_WINDOW_INPUT_FOCUS) != 0; if (f) had = 1; mvc2_pad_behind = !f && had; return f || !had; }
#endif

/* The room's window hands its pads to the game in it. */
static void *pads_thread(void *u)
{
    (void)u;
    for (;;) { Share *s = port_share_room(); if (s) sdl3pad_publish(&s->pads); SDL_DelayNS(s ? 2000000 : 50000000); }
    return NULL;
}

/* Android: the way the player holds it (the start is sideways: GameActivity.turn), or sideways only (the menu's "Screen rotation").
 * The app with the window turns it. */
static _Atomic int s_turn = -1;
static void turn_ini(char *o, size_t n) { extern const char *mvc2_data_dir(void); snprintf(o, n, "%s\\settings.ini", mvc2_data_dir()); }
int port_turn_setting(void) { if (s_turn < 0) { char p[MAX_PATH]; turn_ini(p, sizeof p); s_turn = GetPrivateProfileIntA("video", "rotation", 1, p) != 0; } return s_turn; }
void port_turn_set(int any) { char p[MAX_PATH]; s_turn = any != 0; turn_ini(p, sizeof p); WritePrivateProfileStringA("video", "rotation", any ? "1" : "0", p); port_window_wake(); }
#ifdef __ANDROID__
static void turn_tick(void)
{
    extern void port_android_turn(int how);
    static int now = -1; Share *s = port_share_room(); uint32_t v = s ? s->turn : 0;
    if (v) s_turn = (int)v - 1;
    if (port_turn_setting() != now) { port_android_turn(!s_turn ? 0 : now < 0 ? 1 : 2); now = s_turn; }
}
#endif

#ifdef __ANDROID__
static void fresh_tick(void)                                 /* on the window's thread */
{
    static Uint64 at; static int first = 1;
    if (s_bg || !screen_there()) return;
    if (!s_fresh && s_none < 60) return;
    if (SDL_GetTicks() - at < 500 && at) return;
    if (first && s_fresh) { first = 0; if (!s_shown) { s_fresh = 0; return; } }        /* the start's own surface */
    at = SDL_GetTicks();
    pthread_mutex_lock(&s_pm);
    fprintf(stderr, "[WIN] %s: the picture moves to the screen's surface\n", s_fresh ? "a new surface" : "no pictures for a while");
    SDL_ReleaseWindowFromGPUDevice(g_port_gpu, s_win);
    if (SDL_ClaimWindowForGPUDevice(g_port_gpu, s_win)) { s_fresh = 0; apply_present(1); } else fprintf(stderr, "[WIN] %s\n", SDL_GetError());
    s_none = 0;
    pthread_mutex_unlock(&s_pm);
    port_window_wake();
}
#endif

/* A game in a room's window (share.h): no window; its size, keys and mouse come from the room. */
static int child_main(int (*guest)(void))
{
    pthread_attr_t a; pthread_t th; SDL_Event e; int run = 1, layers; Uint64 t0 = 0; unsigned f0 = 0;
    SDL_SetHint(SDL_HINT_NO_SIGNAL_HANDLERS, "1");
    SDL_SetHint(SDL_HINT_JOYSTICK_ALLOW_BACKGROUND_EVENTS, "1");
    SDL_SetAppMetadata("Marvel vs. Capcom 2", NULL, "mvc2_recomp");
#ifdef __ANDROID__
    { const char *v = getenv("MVC2_PRESENT_HERE"); s_here = !(v && *v == '0'); }
    if (s_here) { { extern int port_layer_on; port_layer_on = 1; } SDL_SetHint(SDL_HINT_VIDEO_DRIVER, "offscreen"); }
    SDL_SetHint(SDL_HINT_VULKAN_LIBRARY, "libmain.so");       /* layer_android.c */
#endif
    if (!SDL_Init(SDL_INIT_VIDEO) || !port_gpu_open(NULL)) { port_fatal("The game needs a graphics card with a Vulkan driver."); return 1; }
#ifdef __ANDROID__
    if (s_here && !(s_win = SDL_CreateWindow(s_title, 640, 480, SDL_WINDOW_VULKAN | SDL_WINDOW_RESIZABLE))) fprintf(stderr, "[WIN] no layer: %s\n", SDL_GetError());
    SDL_SetGPUAllowedFramesInFlight(g_port_gpu, 2);
#endif
    port_gpu_install();
    s_ev_wake = SDL_RegisterEvents(2); s_ev_done = s_ev_wake + 1;
    s_loop = 1;
    s_guest = guest;
    pthread_attr_init(&a); pthread_attr_setstacksize(&a, 64u << 20);
    if (pthread_create(&th, &a, guest_thread, NULL)) return 1;
    pthread_detach(th);
    port_ui_size((int)s_sh->w, (int)s_sh->h, 1);
#ifdef __ANDROID__
    sdl3pad_use_remote(&s_sh->pads);
#endif
    s_sh->hello = 1; port_share_wake(s_sh);
    while (run) {
        ShEvent s;
        if (next_event(&e, 10)) do {
            if (e.type == s_ev_wake) s_wake = 0;
            else if (e.type == s_ev_done) run = 0;
        } while (SDL_PollEvent(&e));
        port_ui_size((int)s_sh->w, (int)s_sh->h, (int)s_sh->visible);
        while (port_share_get(&s_sh->to_game, &s)) switch (s.type) {
            case SE_KEY: if (!port_ui_key(s.a, (long)(int32_t)s.b, (int)s.c, s.c ? s.text : NULL) || !s.c) xbox_InputKeySet((int)s.a, (int)s.c); break;
            case SE_MOUSE: { int x = (int)(int16_t)(s.a & 0xFFFF), y = (int)(int16_t)(s.a >> 16); if (s.b & 0x100) port_ui_mouse(x, y, 0, 0, (int)(s.b & 0xFF) - 64); else port_ui_mouse(x, y, (int)s.b, (int)s.c, 0); break; }
            case SE_CLEAR: xbox_InputKeysClear(); break;
            case SE_CLOSE: run = 0; break;
        }
        if (xbox_fb_tick_hook) xbox_fb_tick_hook();
        layers = port_ui_tick();
#ifdef __ANDROID__
        layer_tick();
#endif
        { extern int mvc2_overlay_shown(void); uint32_t m = mvc2_overlay_shown() != 0; if (s_sh->menu != m) { s_sh->menu = m; layers = 1; } m = (uint32_t)port_touch_setting() + 1; if (s_sh->controls != m) { s_sh->controls = m; layers = 1; } }
        { static uint32_t ed; uint32_t m = s_sh->edit; if (ed != m) { ed = m; layers = 1; } s_sh->turn = (uint32_t)port_turn_setting() + 1; }
        share_out(layers);
        if (SDL_GetTicks() - t0 >= 1000) {
            Uint64 t = SDL_GetTicks(); unsigned f = s_flips; char note[120] = "";
            if (xbox_fb_title_note && xbox_fb_title_note[0]) port_w2a((const WCHAR *)xbox_fb_title_note, note, sizeof note);
            snprintf(s_sh->title, sizeof s_sh->title, "%s | %.0f fps%s%s", s_title, t0 ? (f - f0) * 1000.0 / (double)(t - t0) : 0.0, note[0] ? " - " : "", note);
            t0 = t; f0 = f;
        }
    }
    fflush(stderr);
    _exit(0);
}

int port_window_main(int (*guest)(void))
{
    pthread_attr_t a;
    pthread_t th;
    SDL_Event e;
    int w = 1280, h = 960, run = 1, redraw = 1, full = 0;
    const char *v = getenv("MVC2_WINDOW");
    Uint64 t0 = 0;
    unsigned f0 = 0, p0 = 0;

    if ((s_sh = port_share_game()) != NULL) return child_main(guest);
    SDL_SetHint(SDL_HINT_NO_SIGNAL_HANDLERS, "1");
    SDL_SetHint(SDL_HINT_TOUCH_MOUSE_EVENTS, "0");
    SDL_SetHint(SDL_HINT_ANDROID_TRAP_BACK_BUTTON, "1");
#ifdef __ANDROID__
    SDL_SetHint(SDL_HINT_VULKAN_LIBRARY, "libmain.so");       /* layer_android.c */
#endif
    SDL_SetAppMetadata("Marvel vs. Capcom 2", NULL, "mvc2_recomp");
    if (!SDL_Init(SDL_INIT_VIDEO)) { fprintf(stderr, "[WIN] %s\n", SDL_GetError()); port_fatal("The game could not open a window."); return 1; }
    if (v) sscanf(v, "%dx%d", &w, &h);
    else {      /* a window that fits the screen */
        const SDL_DisplayMode *m = SDL_GetDesktopDisplayMode(SDL_GetPrimaryDisplay());
        if (m && m->h < 1080) { h = m->h * 3 / 4; w = h * 4 / 3; }
    }
    s_win = SDL_CreateWindow(s_title, w, h, SDL_WINDOW_VULKAN | SDL_WINDOW_RESIZABLE | SDL_WINDOW_HIGH_PIXEL_DENSITY
#ifdef __ANDROID__
                             | SDL_WINDOW_FULLSCREEN
#endif
                             );
    if (!s_win || !port_gpu_open(s_win) || !quad_pipe()) {
        port_fatal("The game needs a graphics card with a Vulkan driver.");
        return 1;
    }
#if !defined(__ANDROID__) && defined(MVC2_RELEASE)
    sdl3pad_set_focus_check(in_front);
#endif
    { extern const uint32_t *port_badge_px(int *, int *); int bw, bh; const uint32_t *px = port_badge_px(&bw, &bh); SDL_Surface *ic = SDL_CreateSurfaceFrom(bw, bh, SDL_PIXELFORMAT_ARGB8888, (void *)px, bw * 4); if (ic) { SDL_SetWindowIcon(s_win, ic); SDL_DestroySurface(ic); } }
    if (setting("MVC2_FULLSCREEN", 0)) SDL_SetWindowFullscreen(s_win, true);
    if (getenv("MVC2_VSYNC")) s_vsync = setting("MVC2_VSYNC", 1);
    apply_present(1);
    SDL_SetGPUAllowedFramesInFlight(g_port_gpu, 2);
    SDL_DisableScreenSaver();
    SDL_GetWindowSizeInPixels(s_win, &w, &h);
    s_full_w = w; s_full_h = h;
    port_ui_size(w, h, 1);
    port_gpu_install();
    s_ev_wake = SDL_RegisterEvents(2); s_ev_done = s_ev_wake + 1;
    xbox_InputSdlInit();
    s_loop = 1;
    s_guest = guest;
    pthread_attr_init(&a);
    pthread_attr_setstacksize(&a, 64u << 20);
    if (pthread_create(&th, &a, guest_thread, NULL)) { port_fatal("The game could not start."); return 1; }
    pthread_detach(th);
    SDL_AddEventWatch(life, NULL);
#ifdef __ANDROID__
    if (!pthread_create(&th, NULL, pads_thread, NULL)) pthread_detach(th);
#endif
    while (run) {
        if (port_touch_tick()) redraw = 1;
#ifdef __ANDROID__
        turn_tick();
        fresh_tick();
#endif
        if (next_event(&e, 10)) do {
            if (e.type == s_ev_wake) { s_wake = 0; redraw = 1; continue; }
            if (e.type == s_ev_done) { run = 0; break; }
            if (e.type == SDL_EVENT_QUIT) { if (port_ui_root()) { PostMessageA(port_ui_root(), WM_CLOSE, 0, 0); continue; } run = 0; break; }
            if (e.type == SDL_EVENT_KEY_DOWN && !e.key.repeat && (e.key.key == SDLK_F11 || (e.key.key == SDLK_RETURN && (e.key.mod & SDL_KMOD_ALT)))) {
                xbox_fb_toggle_fullscreen();
                continue;
            }
            if (e.type >= SDL_EVENT_WINDOW_FIRST && e.type <= SDL_EVENT_WINDOW_LAST) redraw = 1;
            on_event(&e);
        } while (SDL_PollEvent(&e));
        if (!run) break;
        /* what other threads asked of the window */
        if (s_full_req >= 0) { SDL_SetWindowFullscreen(s_win, s_full_req != 0); s_full_req = -1; }
        if (s_req_w > 0) { float d = SDL_GetWindowPixelDensity(s_win); SDL_SetWindowSize(s_win, (int)(s_req_w / d), (int)(s_req_h / d)); SDL_SetWindowPosition(s_win, SDL_WINDOWPOS_CENTERED, SDL_WINDOWPOS_CENTERED); s_req_w = 0; }
        if (s_title_new) { AcquireSRWLockExclusive(&s_wl); SDL_SetWindowTitle(s_win, s_req_title); s_title_new = 0; ReleaseSRWLockExclusive(&s_wl); }
        if (s_vsync_new) { s_vsync_new = 0; pthread_mutex_lock(&s_pm); apply_present(1); pthread_mutex_unlock(&s_pm); }
        if (s_flash) { s_flash = 0; if (!(SDL_GetWindowFlags(s_win) & SDL_WINDOW_INPUT_FOCUS)) SDL_FlashWindow(s_win, SDL_FLASH_UNTIL_FOCUSED); }
#ifdef __ANDROID__
        if (s_text_on == 2) {                                 /* plain letters: no suggestions, which change what was typed */
            SDL_PropertiesID p = SDL_CreateProperties();
            SDL_SetNumberProperty(p, SDL_PROP_TEXTINPUT_ANDROID_INPUTTYPE_NUMBER, 0x80091);
            extern void port_android_typing(void);
            SDL_StartTextInputWithProperties(s_win, p);
            port_android_typing();
            SDL_DestroyProperties(p);
            s_typing = 1; redraw = 1;
        } else if (s_text_on) { s_typing = 0; extern void port_android_immersive(void); SDL_StopTextInput(s_win); port_android_immersive(); redraw = 1; }
#endif
        s_text_on = 0;
        full = (SDL_GetWindowFlags(s_win) & SDL_WINDOW_FULLSCREEN) != 0;
        s_full = full;
        SDL_GetWindowSizeInPixels(s_win, &w, &h);
        s_full_w = w; s_full_h = h;
#ifdef __ANDROID__
        {   /* the keyboard: how much it covers, and whether the player put it away */
            extern void port_ui_blur(void);
            static Uint64 gone; static int up;
            int k = s_typing ? s_kb_px : 0;
            if (k < 0) k = SDL_TextInputActive(s_win) ? h * (h > w ? 44 : 58) / 100 : 0;
            if (k > h * 3 / 4) k = h * 3 / 4;
            if (!s_typing) up = 0, gone = 0;
            else if (k > 0 && SDL_TextInputActive(s_win)) up = 1, gone = 0;
            else if (up || !SDL_TextInputActive(s_win)) { if (!gone) gone = SDL_GetTicks(); else if (SDL_GetTicks() - gone > 250) { gone = 0; up = 0; port_ui_blur(); } }
            if (k != s_kb) { s_kb = k; redraw = 1; }
            h -= k;
        }
        {   /* turned while a picture was on its way (at the start, mostly): SDL kept the old size, and Android stretched it */
            static Uint64 odd;
            if (!s_pic_w || (s_pic_w == s_full_w && s_pic_h == s_full_h) || s_bg) odd = 0;
            else if (!odd) odd = SDL_GetTicks();
            else if (SDL_GetTicks() - odd > 200) {
                odd = 0; redraw = 1;
                fprintf(stderr, "[WIN] pictures of %dx%d for a window of %dx%d: made anew\n", s_pic_w, s_pic_h, s_full_w, s_full_h);
                pthread_mutex_lock(&s_pm); apply_present(0); pthread_mutex_unlock(&s_pm);
            }
        }
#endif
        port_ui_size(w, h, !(SDL_GetWindowFlags(s_win) & SDL_WINDOW_MINIMIZED));
        if (xbox_fb_tick_hook) xbox_fb_tick_hook();
        if (port_ui_tick()) redraw = 1;
#ifdef __ANDROID__
        layer_tell();
#endif
        if (redraw && !here_lately()) { redraw = 0; present(); }
        pthread_mutex_lock(&s_pm); shot(); pthread_mutex_unlock(&s_pm); script_keys();
        if (SDL_GetTicks() - t0 >= 1000) {
            Uint64 t = SDL_GetTicks();
            unsigned f = s_flips;
            static int st = -1;
            if (st < 0) st = getenv("RECOMP_GPU_STATS") != NULL;
            if (t0 && !port_ui_root()) {
                char b[300], note[120] = "";
                size_t n;
                if (xbox_fb_title_note && xbox_fb_title_note[0]) port_w2a((const WCHAR *)xbox_fb_title_note, note, sizeof note);
                n = (size_t)snprintf(b, sizeof b, "%s", s_title);
                if (st) n += (size_t)snprintf(b + n, sizeof b - n, " | %.0f frames a second, %.0f shown", (f - f0) * 1000.0 / (double)(t - t0), (s_shown - p0) * 1000.0 / (double)(t - t0));
                if (note[0]) snprintf(b + n, sizeof b - n, " - %s", note);
                if (strcmp(b, SDL_GetWindowTitle(s_win))) SDL_SetWindowTitle(s_win, b);
            }
            t0 = t; f0 = f; p0 = s_shown;
        }
    }
    fflush(stderr);
    SDL_HideWindow(s_win);
    _exit(0);                                                /* the game's threads cannot be stopped half way */
}
