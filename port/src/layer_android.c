/* layer_android.c - a room's game shows its own pictures on Android: GameActivity keeps a layer under its window for it
 * and sends its surface over. SDL has no Android window in a service's process, so the game uses SDL's offscreen driver
 * with this file as its Vulkan library: Android's own, but a "headless surface" is that layer's.
 *
 * And faster reading of the card's pictures, in every process: many Mali chips have memory that is either coherent and not
 * cached (reading it was half a core in a fight) or cached and not coherent, and SDL only takes coherent. So SDL is told
 * that the cached kind is coherent, but only the buffers made by port_download_buffer may go there, which the processor
 * never writes, and port_download_ready does what coherent memory would have done. */
#ifdef __ANDROID__
#define VK_USE_PLATFORM_ANDROID_KHR
#include <vulkan/vulkan.h>
#include <SDL3/SDL.h>
#include "render_gpu.h"
#include <android/native_window.h>
#include <dlfcn.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#define API __attribute__((visibility("default"))) VKAPI_ATTR

ANativeWindow *port_layer_window;                               /* what the next surface is made of (window.c) */
int port_layer_on;                                              /* SDL runs offscreen (window.c) */

static PFN_vkGetInstanceProcAddr real(void)
{
    static PFN_vkGetInstanceProcAddr f;
    void *h;
    if (!f && (h = dlopen("libvulkan.so", RTLD_NOW)) != NULL) f = (PFN_vkGetInstanceProcAddr)dlsym(h, "vkGetInstanceProcAddr");
    return f;
}
static VKAPI_ATTR VkResult VKAPI_CALL extensions(const char *layer, uint32_t *n, VkExtensionProperties *p)
{
    VkResult r = ((PFN_vkEnumerateInstanceExtensionProperties)real()(NULL, "vkEnumerateInstanceExtensionProperties"))(layer, n, p);
    uint32_t i;
    for (i = 0; port_layer_on && p && r >= 0 && i < *n; i++)
        if (!strcmp(p[i].extensionName, VK_KHR_ANDROID_SURFACE_EXTENSION_NAME)) strcpy(p[i].extensionName, VK_EXT_HEADLESS_SURFACE_EXTENSION_NAME);
    return r;
}
static VKAPI_ATTR VkResult VKAPI_CALL instance(const VkInstanceCreateInfo *ci, const VkAllocationCallbacks *a, VkInstance *out)
{
    VkInstanceCreateInfo c = *ci;
    const char **e = (const char **)calloc(c.enabledExtensionCount + 1, sizeof *e);
    VkResult r;
    uint32_t i;
    if (!e) return VK_ERROR_OUT_OF_HOST_MEMORY;
    for (i = 0; i < c.enabledExtensionCount; i++)
        e[i] = strcmp(ci->ppEnabledExtensionNames[i], VK_EXT_HEADLESS_SURFACE_EXTENSION_NAME) ? ci->ppEnabledExtensionNames[i] : VK_KHR_ANDROID_SURFACE_EXTENSION_NAME;
    c.ppEnabledExtensionNames = e;
    r = ((PFN_vkCreateInstance)real()(NULL, "vkCreateInstance"))(&c, a, out);
    free(e);
    return r;
}
static VKAPI_ATTR VkResult VKAPI_CALL surface(VkInstance in, const VkHeadlessSurfaceCreateInfoEXT *ci, const VkAllocationCallbacks *a, VkSurfaceKHR *out)
{
    VkAndroidSurfaceCreateInfoKHR c = { VK_STRUCTURE_TYPE_ANDROID_SURFACE_CREATE_INFO_KHR };
    PFN_vkCreateAndroidSurfaceKHR f = (PFN_vkCreateAndroidSurfaceKHR)real()(in, "vkCreateAndroidSurfaceKHR");
    (void)ci;
    if (!f || !port_layer_window) return VK_ERROR_INITIALIZATION_FAILED;
    c.window = port_layer_window;
    return f(in, &c, a, out);
}

/* ---- memory for reading back ---- */
static int s_ctype = -1;                                        /* the cached memory type SDL is told is coherent; -1: none */
static _Thread_local int t_down;                                /* port_download_buffer is making a buffer */
static struct { VkDeviceMemory m; VkDeviceSize size; uint8_t *p; } s_cm[16];
static SDL_SpinLock s_cl;
static VkDevice s_dev;
static PFN_vkGetDeviceProcAddr s_gdpa;
static PFN_vkGetPhysicalDeviceMemoryProperties s_props;
static PFN_vkGetBufferMemoryRequirements s_req;
static PFN_vkAllocateMemory s_alloc;
static PFN_vkMapMemory s_map;
static PFN_vkFreeMemory s_free;
static PFN_vkInvalidateMappedMemoryRanges s_inval;

static VKAPI_ATTR void VKAPI_CALL props(VkPhysicalDevice d, VkPhysicalDeviceMemoryProperties *p)
{
    const VkMemoryPropertyFlags co = VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT, ca = VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_CACHED_BIT;
    uint32_t i;
    int t = -1;
    s_props(d, p);
    for (i = 0; i < p->memoryTypeCount; i++) {
        VkMemoryPropertyFlags f = p->memoryTypes[i].propertyFlags;
        if ((f & co) == co && (f & ca) == ca) { s_ctype = -1; return; }        /* both at once: SDL finds it itself */
        if ((f & ca) == ca && t < 0) t = (int)i;
    }
    s_ctype = getenv("MVC2_NO_CACHED") ? -1 : t;
    if (s_ctype >= 0) p->memoryTypes[t].propertyFlags |= VK_MEMORY_PROPERTY_HOST_COHERENT_BIT;
}
static VKAPI_ATTR void VKAPI_CALL requirements(VkDevice d, VkBuffer b, VkMemoryRequirements *r)
{
    s_req(d, b, r);
    if (s_ctype >= 0 && !t_down && (r->memoryTypeBits & ~(1u << s_ctype))) r->memoryTypeBits &= ~(1u << s_ctype);
}
static VKAPI_ATTR VkResult VKAPI_CALL allocate(VkDevice d, const VkMemoryAllocateInfo *ai, const VkAllocationCallbacks *a, VkDeviceMemory *m)
{
    VkResult r = s_alloc(d, ai, a, m);
    int i;
    if (r || s_ctype < 0 || ai->memoryTypeIndex != (uint32_t)s_ctype) return r;
    SDL_LockSpinlock(&s_cl);
    for (i = 0; i < 16 && s_cm[i].m; i++) ;
    if (i < 16) { s_cm[i].m = *m; s_cm[i].size = ai->allocationSize; s_cm[i].p = NULL; }
    SDL_UnlockSpinlock(&s_cl);
    if (i < 16) return r;
    s_free(d, *m, a); *m = VK_NULL_HANDLE;                      /* no room to remember it: SDL takes another kind */
    return VK_ERROR_OUT_OF_DEVICE_MEMORY;
}
static VKAPI_ATTR VkResult VKAPI_CALL map(VkDevice d, VkDeviceMemory m, VkDeviceSize off, VkDeviceSize n, VkMemoryMapFlags f, void **p)
{
    VkResult r = s_map(d, m, off, n, f, p);
    int i;
    SDL_LockSpinlock(&s_cl);
    for (i = 0; !r && i < 16; i++) if (s_cm[i].m == m) { s_cm[i].p = (uint8_t *)*p - off; s_dev = d; }
    SDL_UnlockSpinlock(&s_cl);
    return r;
}
static VKAPI_ATTR void VKAPI_CALL release(VkDevice d, VkDeviceMemory m, const VkAllocationCallbacks *a)
{
    int i;
    SDL_LockSpinlock(&s_cl);
    for (i = 0; m && i < 16; i++) if (s_cm[i].m == m) memset(&s_cm[i], 0, sizeof s_cm[i]);
    SDL_UnlockSpinlock(&s_cl);
    s_free(d, m, a);
}
static VKAPI_ATTR PFN_vkVoidFunction VKAPI_CALL device_proc(VkDevice d, const char *name)
{
    PFN_vkVoidFunction f = s_gdpa(d, name);
    if (!f) return f;
    if (!strcmp(name, "vkGetBufferMemoryRequirements")) { s_req = (PFN_vkGetBufferMemoryRequirements)f; return (PFN_vkVoidFunction)requirements; }
    if (!strcmp(name, "vkAllocateMemory")) {
        s_alloc = (PFN_vkAllocateMemory)f;
        s_inval = (PFN_vkInvalidateMappedMemoryRanges)s_gdpa(d, "vkInvalidateMappedMemoryRanges");
        return (PFN_vkVoidFunction)allocate;
    }
    if (!strcmp(name, "vkMapMemory")) { s_map = (PFN_vkMapMemory)f; return (PFN_vkVoidFunction)map; }
    if (!strcmp(name, "vkFreeMemory")) { s_free = (PFN_vkFreeMemory)f; return (PFN_vkVoidFunction)release; }
    return f;
}

SDL_GPUTransferBuffer *port_download_buffer(SDL_GPUDevice *g, uint32_t size)
{
    SDL_GPUTransferBufferCreateInfo c;
    SDL_GPUTransferBuffer *b;
    memset(&c, 0, sizeof c); c.usage = SDL_GPU_TRANSFERBUFFERUSAGE_DOWNLOAD; c.size = size;
    t_down = 1; b = SDL_CreateGPUTransferBuffer(g, &c); t_down = 0;
    return b;
}
/* After the copy's fence, before p is read: what the processor's cache still has of it is old. */
void port_download_ready(const void *p, uint32_t size)
{
    VkMappedMemoryRange r = { VK_STRUCTURE_TYPE_MAPPED_MEMORY_RANGE };
    int i;
    if (s_ctype < 0 || !s_inval) return;
    SDL_LockSpinlock(&s_cl);
    for (i = 0; i < 16; i++) if (s_cm[i].p && (const uint8_t *)p >= s_cm[i].p && (const uint8_t *)p < s_cm[i].p + s_cm[i].size) {
        VkDeviceSize a = (VkDeviceSize)((const uint8_t *)p - s_cm[i].p), e = (a + size + 255) & ~(VkDeviceSize)255;     /* 256: the most a card may ask for */
        r.memory = s_cm[i].m; r.offset = a & ~(VkDeviceSize)255; r.size = e < s_cm[i].size ? e - r.offset : VK_WHOLE_SIZE;
        break;
    }
    SDL_UnlockSpinlock(&s_cl);
    if (r.memory) s_inval(s_dev, 1, &r);
}

API PFN_vkVoidFunction VKAPI_CALL vkGetInstanceProcAddr(VkInstance in, const char *name)
{
    if (!real()) return NULL;
    if (!strcmp(name, "vkGetInstanceProcAddr")) return (PFN_vkVoidFunction)vkGetInstanceProcAddr;
    if (!strcmp(name, "vkEnumerateInstanceExtensionProperties")) return (PFN_vkVoidFunction)extensions;
    if (!strcmp(name, "vkCreateInstance")) return (PFN_vkVoidFunction)instance;
    if (!strcmp(name, "vkCreateHeadlessSurfaceEXT")) return (PFN_vkVoidFunction)surface;
    if (!strcmp(name, "vkGetPhysicalDeviceMemoryProperties") && (s_props = (PFN_vkGetPhysicalDeviceMemoryProperties)real()(in, name)) != NULL) return (PFN_vkVoidFunction)props;
    if (!strcmp(name, "vkGetDeviceProcAddr") && (s_gdpa = (PFN_vkGetDeviceProcAddr)real()(in, name)) != NULL) return (PFN_vkVoidFunction)device_proc;
    return real()(in, name);
}
/* Phones from before Android 8 split system and vendor, and custom ROMs for them (a Moto G5 Plus on Android 11): the system's Vulkan
 * loader asks for vulkan.<board>.so by its name alone, and the linker does not look into /vendor/lib64/hw there. So no device is found,
 * though the driver is fine. Once it is open by its full path, in the loader's own namespace, the loader finds it. It looks only once:
 * so this comes before the first Vulkan call. Does nothing on other phones (ro.treble.enabled=true). */
#include <sys/system_properties.h>
void port_android_driver(void)
{
    static const char *const names[] = { "ro.hardware.vulkan", "ro.product.board", "ro.board.platform", "ro.arch" };
    void *(*open_in)(const char *, int, const void *); void *dl, *vk; const void *caller; unsigned i; char v[PROP_VALUE_MAX] = "", path[PROP_VALUE_MAX + 40];
    __system_property_get("ro.treble.enabled", v);
    if (!strcmp(v, "true")) return;
    dl = dlopen("libdl.so", RTLD_NOW); vk = dlopen("libvulkan.so", RTLD_NOW);
    open_in = dl ? (void *(*)(const char *, int, const void *))dlsym(dl, "__loader_dlopen") : NULL;
    caller = vk ? dlsym(vk, "vkCreateInstance") : NULL;
    for (i = 0; open_in && caller && i < sizeof names / sizeof *names; i++) {
        v[0] = 0;
        if (__system_property_get(names[i], v) <= 0 || strchr(v, '/')) continue;
        snprintf(path, sizeof path, "/vendor/lib64/hw/vulkan.%s.so", v);
        if (open_in(path, RTLD_NOW | RTLD_LOCAL, caller)) { fprintf(stderr, "[GPU] old Android layout: %s opened first\n", path); return; }
    }
    fprintf(stderr, "[GPU] old Android layout: no driver could be opened first\n");
}
#endif
