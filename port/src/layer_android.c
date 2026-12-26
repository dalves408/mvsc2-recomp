/* layer_android.c - a room's game shows its own pictures on Android: GameActivity keeps a layer under its window for it
 * and sends its surface over. SDL has no Android window in a service's process, so the game uses SDL's offscreen driver
 * with this file as its Vulkan library: Android's own, but a "headless surface" is that layer's. */
#ifdef __ANDROID__
#define VK_USE_PLATFORM_ANDROID_KHR
#include <vulkan/vulkan.h>
#include <android/native_window.h>
#include <dlfcn.h>
#include <stdlib.h>
#include <string.h>
#define API __attribute__((visibility("default"))) VKAPI_ATTR

ANativeWindow *port_layer_window;                               /* what the next surface is made of (window.c) */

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
    for (i = 0; p && r >= 0 && i < *n; i++)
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
API PFN_vkVoidFunction VKAPI_CALL vkGetInstanceProcAddr(VkInstance in, const char *name)
{
    if (!real()) return NULL;
    if (!strcmp(name, "vkGetInstanceProcAddr")) return (PFN_vkVoidFunction)vkGetInstanceProcAddr;
    if (!strcmp(name, "vkEnumerateInstanceExtensionProperties")) return (PFN_vkVoidFunction)extensions;
    if (!strcmp(name, "vkCreateInstance")) return (PFN_vkVoidFunction)instance;
    if (!strcmp(name, "vkCreateHeadlessSurfaceEXT")) return (PFN_vkVoidFunction)surface;
    return real()(in, name);
}
#endif
