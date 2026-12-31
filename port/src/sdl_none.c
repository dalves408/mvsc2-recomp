/* sdl_none.c - in SDL's place in the bot-only game (port/CMakeLists.txt, MVC2_BOT_ONLY): a room's bot has no window, sound
 * or pads, so everything but the clock answers "nothing there". No SDL library is needed, and the program can be static. */
#include <errno.h>
#include <stdint.h>
#include <stdlib.h>
#include <sys/stat.h>
#include <time.h>

uint64_t SDL_GetTicksNS(void)
{
    static uint64_t first;
    struct timespec t;
    uint64_t n;
    clock_gettime(CLOCK_MONOTONIC, &t);
    n = (uint64_t)t.tv_sec * 1000000000u + (uint64_t)t.tv_nsec;
    if (!first) first = n - 1000000u;
    return n - first;
}
uint64_t SDL_GetTicks(void) { return SDL_GetTicksNS() / 1000000u; }
void SDL_DelayNS(uint64_t ns)
{
    struct timespec t = { (time_t)(ns / 1000000000u), (long)(ns % 1000000000u) };
    while (nanosleep(&t, &t) && errno == EINTR) {}
}
void SDL_Delay(uint32_t ms) { SDL_DelayNS((uint64_t)ms * 1000000u); }
const char *SDL_GetError(void) { return "no SDL in the bot-only game"; }
const char *SDL_GetPlatform(void) { return "Linux"; }
void SDL_free(void *p) { free(p); }
float SDL_floorf(float x) { return __builtin_floorf(x); }
_Bool SDL_CreateDirectory(const char *p) { return !mkdir(p, 0755) || errno == EEXIST; }

/* The graphics thread reads the game's commands (their fences and counters are the game's), but draws nothing: that file is
 * compiled with the switch the netplay uses for the frames it runs again under another name (port/CMakeLists.txt), and here
 * it is always on. The netplay's own switch then does nothing. The sound chip's voices run, unmixed. */
volatile int xbox_nv2a_skip_draws;
extern volatile int port_bot_skip_draws, xbox_apu_no_mix;
__attribute__((constructor)) static void bot_only(void) { port_bot_skip_draws = 1; xbox_apu_no_mix = 1; }

/* The graphics thread's Sleep: between two looks for commands it only yields, dozens of times a frame. With nothing to draw
 * it need not be that quick. */
void port_bot_sleep(uint32_t ms) { SDL_DelayNS(ms ? (uint64_t)ms * 1000000u : 100000u); }

#define NONE(f) long f() { return 0; }
NONE(SDL_AcquireGPUCommandBuffer) NONE(SDL_AddEventWatch) NONE(SDL_BeginGPUCopyPass) NONE(SDL_BeginGPURenderPass)
NONE(SDL_BindGPUFragmentSamplers) NONE(SDL_BindGPUGraphicsPipeline) NONE(SDL_BindGPUVertexBuffers)
NONE(SDL_BlitGPUTexture) NONE(SDL_ClaimWindowForGPUDevice) NONE(SDL_CloseGamepad) NONE(SDL_CloseIO)
NONE(SDL_CreateGPUBuffer) NONE(SDL_CreateGPUDeviceWithProperties) NONE(SDL_CreateGPUGraphicsPipeline)
NONE(SDL_CreateGPUSampler) NONE(SDL_CreateGPUShader) NONE(SDL_CreateGPUTexture) NONE(SDL_CreateGPUTransferBuffer)
NONE(SDL_CreateProperties) NONE(SDL_CreateSemaphore) NONE(SDL_CreateSurfaceFrom) NONE(SDL_CreateThreadRuntime)
NONE(SDL_CreateWindow) NONE(SDL_DestroyAudioStream) NONE(SDL_DestroyGPUDevice) NONE(SDL_DestroyProperties)
NONE(SDL_DestroySurface) NONE(SDL_DetachThread) NONE(SDL_DisableScreenSaver) NONE(SDL_DownloadFromGPUTexture)
NONE(SDL_DrawGPUPrimitives) NONE(SDL_EndGPUCopyPass) NONE(SDL_EndGPURenderPass) NONE(SDL_FlashWindow)
NONE(SDL_GPUTextureSupportsFormat) NONE(SDL_GamepadConnected) NONE(SDL_GetAudioDeviceFormat)
NONE(SDL_GetAudioStreamDevice) NONE(SDL_GetAudioStreamQueued) NONE(SDL_GetBooleanProperty)
NONE(SDL_GetCurrentAudioDriver) NONE(SDL_GetCurrentDisplayMode) NONE(SDL_GetCurrentVideoDriver)
NONE(SDL_GetDesktopDisplayMode) NONE(SDL_GetGPUDeviceProperties) NONE(SDL_GetGPUSwapchainTextureFormat)
NONE(SDL_GetGamepadAxis) NONE(SDL_GetGamepadButton) NONE(SDL_GetGamepadID) NONE(SDL_GetGamepadName)
NONE(SDL_GetGamepadProperties) NONE(SDL_GetGamepadStringForType) NONE(SDL_GetGamepadType) NONE(SDL_GetGamepads)
NONE(SDL_GetIOSize) NONE(SDL_GetKeyFromName) NONE(SDL_GetKeyFromScancode) NONE(SDL_GetPathInfo)
NONE(SDL_GetPrimaryDisplay) NONE(SDL_GetScancodeFromKey) NONE(SDL_GetStringProperty) NONE(SDL_GetTouchDevices)
NONE(SDL_GetVersion) NONE(SDL_GetWindowFlags) NONE(SDL_GetWindowPixelDensity) NONE(SDL_GetWindowSizeInPixels)
NONE(SDL_GetWindowTitle) NONE(SDL_HideCursor) NONE(SDL_HideWindow) NONE(SDL_IOFromFile) NONE(SDL_Init)
NONE(SDL_InitSubSystem) NONE(SDL_MapGPUTransferBuffer) NONE(SDL_OpenAudioDeviceStream) NONE(SDL_OpenGamepad)
NONE(SDL_PollEvent) NONE(SDL_PushEvent) NONE(SDL_PushGPUFragmentUniformData) NONE(SDL_PushGPUVertexUniformData)
NONE(SDL_PutAudioStreamData) NONE(SDL_QuitSubSystem) NONE(SDL_ReadIO) NONE(SDL_RegisterEvents)
NONE(SDL_ReleaseGPUBuffer) NONE(SDL_ReleaseGPUFence) NONE(SDL_ReleaseGPUShader) NONE(SDL_ReleaseGPUTexture)
NONE(SDL_ReleaseGPUTransferBuffer) NONE(SDL_ResumeAudioStreamDevice) NONE(SDL_RumbleGamepad) NONE(SDL_SaveBMP)
NONE(SDL_SeekIO) NONE(SDL_SetAppMetadata) NONE(SDL_SetAudioStreamGain) NONE(SDL_SetBooleanProperty)
NONE(SDL_SetGPUAllowedFramesInFlight) NONE(SDL_SetGPUBlendConstants) NONE(SDL_SetGPUScissor)
NONE(SDL_SetGPUStencilReference) NONE(SDL_SetGPUSwapchainParameters) NONE(SDL_SetGPUViewport)
NONE(SDL_SetGamepadEventsEnabled) NONE(SDL_SetGamepadPlayerIndex) NONE(SDL_SetHint) NONE(SDL_SetJoystickEventsEnabled)
NONE(SDL_SetStringProperty) NONE(SDL_SetWindowFullscreen) NONE(SDL_SetWindowIcon) NONE(SDL_SetWindowPosition)
NONE(SDL_SetWindowSize) NONE(SDL_SetWindowTitle) NONE(SDL_ShowCursor) NONE(SDL_ShowOpenFileDialog)
NONE(SDL_SignalSemaphore) NONE(SDL_SubmitGPUCommandBuffer) NONE(SDL_SubmitGPUCommandBufferAndAcquireFence)
NONE(SDL_UnmapGPUTransferBuffer) NONE(SDL_UpdateGamepads) NONE(SDL_UploadToGPUBuffer) NONE(SDL_UploadToGPUTexture)
NONE(SDL_WaitAndAcquireGPUSwapchainTexture) NONE(SDL_WaitEventTimeout) NONE(SDL_WaitForGPUFences)
NONE(SDL_TryWaitSemaphore) NONE(SDL_GetNumLogicalCPUCores) NONE(SDL_WaitSemaphore) NONE(SDL_WasInit) NONE(SDL_WindowSupportsGPUPresentMode)
