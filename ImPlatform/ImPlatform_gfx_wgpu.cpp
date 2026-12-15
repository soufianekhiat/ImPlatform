// dear imgui: Graphics API Abstraction - WebGPU Backend
// This handles WebGPU device creation, rendering, and presentation
//
// Supports Dawn, wgpu-native and WGVK via IMGUI_IMPL_WEBGPU_BACKEND_DAWN / _WGPU / _WGVK defines,
// and Emscripten via the Dawn-based '--use-port=emdawnwebgpu' port (Emscripten 4.0.10+, requires -sASYNCIFY).
// Platform surface creation: GLFW, SDL2, SDL3, Win32 (native) and HTML canvas (Emscripten).
// Device and surface setup follow imgui/examples/example_glfw_wgpu, example_sdl2_wgpu and example_sdl3_wgpu.

#include "ImPlatform_Internal.h"

#ifdef IM_GFX_WGPU

#include "../imgui/imgui.h"
#include "../imgui/backends/imgui_impl_wgpu.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <ctype.h>
#include <stdint.h>

// Platform-specific includes for surface creation
#if defined(IM_CURRENT_PLATFORM) && (IM_CURRENT_PLATFORM == IM_PLATFORM_GLFW)
    #include <GLFW/glfw3.h>
    #ifndef __EMSCRIPTEN__
        #if defined(_WIN32)
            #undef APIENTRY
            #define GLFW_EXPOSE_NATIVE_WIN32        // for glfwGetWin32Window()
        #elif defined(__APPLE__)
            #define GLFW_EXPOSE_NATIVE_COCOA        // for glfwGetCocoaWindow()
        #elif defined(__linux__) || defined(__FreeBSD__) || defined(__OpenBSD__) || defined(__NetBSD__) || defined(__DragonFly__)
            #define GLFW_EXPOSE_NATIVE_X11          // for glfwGetX11Display(), glfwGetX11Window()
            #if defined(__has_include) && __has_include(<wayland-client.h>)
                #define GLFW_EXPOSE_NATIVE_WAYLAND  // for glfwGetWaylandDisplay(), glfwGetWaylandWindow()
            #endif
        #endif
        #include <GLFW/glfw3native.h>
        #undef Status                               // X11 headers are leaking this, also used in Dawn API
    #endif
#endif

#if defined(IM_CURRENT_PLATFORM) && (IM_CURRENT_PLATFORM == IM_PLATFORM_SDL2)
    #include <SDL.h>
    #ifndef __EMSCRIPTEN__
        #include <SDL_syswm.h>
    #endif
#endif

#if defined(IM_CURRENT_PLATFORM) && (IM_CURRENT_PLATFORM == IM_PLATFORM_SDL3)
    #include <SDL3/SDL.h>
#endif

#ifdef __EMSCRIPTEN__
    #include <emscripten.h>
    #include <emscripten/html5.h>
#endif

// String view helper (WebGPU API uses WGPUStringView instead of const char*)
static inline WGPUStringView ImPlatform_WGPU_Str(const char* s) { WGPUStringView sv; sv.data = s; sv.length = WGPU_STRLEN; return sv; }
#define WGPU_STR(s) ImPlatform_WGPU_Str(s)

#ifndef WGPU_DEPTH_SLICE_UNDEFINED
#define WGPU_DEPTH_SLICE_UNDEFINED 0xffffffffu
#endif

// Global state
static ImPlatform_GfxData_WebGPU g_GfxData = {};
unsigned int g_ImPlatform_BackbufferW = 0;
unsigned int g_ImPlatform_BackbufferH = 0;

// Uniform block API state
static ImPlatform_ShaderProgram g_CurrentUniformBlockProgram = nullptr;
static void* g_UniformBlockData = nullptr;
static size_t g_UniformBlockSize = 0;

// Current draw data for custom shader rendering
static ImDrawData* g_CurrentDrawData = nullptr;

// Set when the surface reported an unrecoverable status (upstream examples abort())
static bool g_SurfaceLost = false;

// Default sampler for custom shader bind groups (created on first use)
static WGPUSampler g_DefaultSampler = nullptr;

// Custom shader program whose bind group 0 is set on the current render pass (ImPlatform_SetShaderTexture rebinds it)
struct ImPlatform_ShaderProgramData_WebGPU;
static ImPlatform_ShaderProgramData_WebGPU* g_BoundProgram = nullptr;
static void ImPlatform_WGPU_BindProgram(ImPlatform_ShaderProgramData_WebGPU* program_data, ImDrawData* draw_data, WGPUTextureView texture);
static WGPURenderPipeline ImPlatform_WGPU_LayoutPipeline(ImPlatform_ShaderProgramData_WebGPU* program_data, const ImPlatform_VertexBufferDesc* vertices,
                                                         unsigned int topology);

// b1 of ImPlatform_PushShaderConstants, until ImPlatform_PopShaderConstants
static ImVector<char> g_PushedConstants;
static bool g_PushedConstantsActive = false;

// Active render-to-texture state
static WGPUCommandEncoder     g_RTEncoder = nullptr;
static WGPURenderPassEncoder  g_RTPass    = nullptr;

// ============================================================================
// Texture Resource Tracking
// ============================================================================

struct ImPlatform_TextureTracking_WebGPU
{
    WGPUTexture texture;
    WGPUTextureView textureView;
    WGPUSampler sampler;
    unsigned int width;
    unsigned int height;
    ImPlatform_PixelFormat format;
    ImPlatform_TextureTracking_WebGPU* next;
};

static ImPlatform_TextureTracking_WebGPU* g_TextureTrackingHead = nullptr;

static void ImPlatform_TrackTexture(WGPUTexture texture, WGPUTextureView view, WGPUSampler sampler,
                                     unsigned int width, unsigned int height, ImPlatform_PixelFormat format)
{
    ImPlatform_TextureTracking_WebGPU* entry = new ImPlatform_TextureTracking_WebGPU();
    entry->texture = texture;
    entry->textureView = view;
    entry->sampler = sampler;
    entry->width = width;
    entry->height = height;
    entry->format = format;
    entry->next = g_TextureTrackingHead;
    g_TextureTrackingHead = entry;
}

static ImPlatform_TextureTracking_WebGPU* ImPlatform_FindTrackedTexture(WGPUTextureView view)
{
    for (ImPlatform_TextureTracking_WebGPU* entry = g_TextureTrackingHead; entry; entry = entry->next)
    {
        if (entry->textureView == view)
            return entry;
    }
    return nullptr;
}

static void ImPlatform_UntrackTexture(WGPUTextureView view)
{
    ImPlatform_TextureTracking_WebGPU** prev = &g_TextureTrackingHead;
    for (ImPlatform_TextureTracking_WebGPU* entry = g_TextureTrackingHead; entry; entry = entry->next)
    {
        if (entry->textureView == view)
        {
            *prev = entry->next;
            delete entry;
            return;
        }
        prev = &entry->next;
    }
}

static void ImPlatform_ReleaseAllTrackedTextures()
{
    ImPlatform_TextureTracking_WebGPU* entry = g_TextureTrackingHead;
    while (entry)
    {
        ImPlatform_TextureTracking_WebGPU* next = entry->next;
        if (entry->sampler) wgpuSamplerRelease(entry->sampler);
        if (entry->textureView) wgpuTextureViewRelease(entry->textureView);
        if (entry->texture) wgpuTextureRelease(entry->texture);
        delete entry;
        entry = next;
    }
    g_TextureTrackingHead = nullptr;
}

// ============================================================================
// Internal API - Get WebGPU gfx data
// ============================================================================

ImPlatform_GfxData_WebGPU* ImPlatform_Gfx_GetData_WebGPU(void)
{
    return &g_GfxData;
}

// ============================================================================
// Surface Management
// ============================================================================

static WGPUPresentMode g_PresentMode = WGPUPresentMode_Fifo;    // ImPlatform_SetVSync

static void ImPlatform_ConfigureSurface(unsigned int width, unsigned int height)
{
    g_GfxData.uSurfaceWidth = width;
    g_GfxData.uSurfaceHeight = height;
    g_ImPlatform_BackbufferW = width;
    g_ImPlatform_BackbufferH = height;

    WGPUSurfaceConfiguration config = {};
    config.device = g_GfxData.device;
    config.format = g_GfxData.swapChainFormat;
    config.usage = WGPUTextureUsage_RenderAttachment;
    config.width = width;
    config.height = height;
    config.presentMode = g_PresentMode;
    config.alphaMode = WGPUCompositeAlphaMode_Auto;
    wgpuSurfaceConfigure(g_GfxData.surface, &config);
}

// Off: immediate or mailbox where the surface has one (browsers have FIFO only: false there).
IMPLATFORM_API bool ImPlatform_SetVSync(bool vsync)
{
    if (!g_GfxData.surface || !g_GfxData.device)
        return false;
    WGPUPresentMode mode = WGPUPresentMode_Fifo;
    if (!vsync)
    {
        WGPUSurfaceCapabilities caps = {};
        wgpuSurfaceGetCapabilities(g_GfxData.surface, g_GfxData.adapter, &caps);
        for (size_t i = 0; i < caps.presentModeCount; i++)
            if (caps.presentModes[i] == WGPUPresentMode_Immediate || (caps.presentModes[i] == WGPUPresentMode_Mailbox && mode == WGPUPresentMode_Fifo))
                mode = caps.presentModes[i];
        wgpuSurfaceCapabilitiesFreeMembers(caps);
        if (mode == WGPUPresentMode_Fifo)
            return false;
    }
    if (mode != g_PresentMode)
    {
        g_PresentMode = mode;
        ImPlatform_ConfigureSurface(g_GfxData.uSurfaceWidth, g_GfxData.uSurfaceHeight);
    }
    return true;
}

// Current framebuffer size of the application window, in pixels
static void ImPlatform_GetFramebufferSize(unsigned int* out_width, unsigned int* out_height)
{
    int w = 0, h = 0;
#if defined(IM_CURRENT_PLATFORM) && (IM_CURRENT_PLATFORM == IM_PLATFORM_GLFW)
    glfwGetFramebufferSize(ImPlatform_App_GetGLFWWindow(), &w, &h);
#elif defined(IM_CURRENT_PLATFORM) && (IM_CURRENT_PLATFORM == IM_PLATFORM_WIN32)
    RECT rect;
    ::GetClientRect(ImPlatform_App_GetHWND(), &rect);
    w = (int)(rect.right - rect.left);
    h = (int)(rect.bottom - rect.top);
#elif defined(IM_CURRENT_PLATFORM) && (IM_CURRENT_PLATFORM == IM_PLATFORM_SDL2)
    SDL_GetWindowSizeInPixels(ImPlatform_App_GetSDL2Window(), &w, &h);
#elif defined(IM_CURRENT_PLATFORM) && (IM_CURRENT_PLATFORM == IM_PLATFORM_SDL3)
    SDL_GetWindowSizeInPixels(ImPlatform_App_GetSDL3Window(), &w, &h);
#endif
    *out_width = (unsigned int)(w > 0 ? w : 0);
    *out_height = (unsigned int)(h > 0 ? h : 0);
}

// ============================================================================
// Internal API - Create WebGPU device
// ============================================================================

static void ImPlatform_WGPU_UncapturedErrorCallback(WGPUDevice const*, WGPUErrorType error_type, WGPUStringView message, void*, void*)
{
    fprintf(stderr, "WebGPU %s error: %.*s\n", ImGui_ImplWGPU_GetErrorTypeName(error_type), (int)message.length, message.data);
}

// A device lost while in use (not destroyed by us) is replaced on the web (ImPlatform_GfxCheck): Lost, then the new
// adapter and device requested (Pending), then there (Ready), then in use again (None).
enum ImPlatform_WGPU_Recovery { ImPlatform_WGPU_Recovery_None, ImPlatform_WGPU_Recovery_Lost, ImPlatform_WGPU_Recovery_Pending, ImPlatform_WGPU_Recovery_Ready };
static ImPlatform_WGPU_Recovery g_Recovery = ImPlatform_WGPU_Recovery_None;

static void ImPlatform_WGPU_DeviceLostCallback(WGPUDevice const*, WGPUDeviceLostReason reason, WGPUStringView message, void*, void*)
{
    if (reason == WGPUDeviceLostReason_Destroyed || reason == WGPUDeviceLostReason_CallbackCancelled)
        return;
    fprintf(stderr, "WebGPU device lost (%s): %.*s\n", ImGui_ImplWGPU_GetDeviceLostReasonName(reason), (int)message.length, message.data);
    if (reason == WGPUDeviceLostReason_Unknown)
        g_Recovery = ImPlatform_WGPU_Recovery_Lost;
}

// Callbacks may only fire from wgpuInstanceWaitAny() on native, the browser resolves requests from its event loop.
#ifdef __EMSCRIPTEN__
static const WGPUCallbackMode k_ImPlatform_WGPURequestCallbackMode = WGPUCallbackMode_AllowSpontaneous;
#else
static const WGPUCallbackMode k_ImPlatform_WGPURequestCallbackMode = WGPUCallbackMode_WaitAnyOnly;
#endif

// Wait for an asynchronous adapter/device request to complete
static void ImPlatform_WGPU_WaitRequest(WGPUInstance instance, WGPUFuture future, const bool* done)
{
#if defined(__EMSCRIPTEN__)
    // Yield to the browser event loop so JS promises can resolve (requires -sASYNCIFY)
    IM_UNUSED(instance); IM_UNUSED(future);
    while (!*done)
        emscripten_sleep(0);
#elif defined(IMGUI_IMPL_WEBGPU_BACKEND_WGPU)
    // wgpu-native resolves requests synchronously (and doesn't implement wgpuInstanceWaitAny)
    IM_UNUSED(instance); IM_UNUSED(future); IM_UNUSED(done);
#else
    IM_UNUSED(done);
    WGPUFutureWaitInfo wait_info = { future, false };
    wgpuInstanceWaitAny(instance, 1, &wait_info, UINT64_MAX);
#endif
}

struct ImPlatform_WGPU_AdapterRequest { WGPUAdapter adapter; bool done; };
struct ImPlatform_WGPU_DeviceRequest  { WGPUDevice device; bool done; };

static WGPUFuture ImPlatform_WGPU_StartRequestAdapter(WGPUInstance instance, WGPUSurface compatible_surface, WGPURequestAdapterCallback callback, void* userdata)
{
    WGPURequestAdapterOptions adapter_options = {};
    adapter_options.compatibleSurface = compatible_surface;
    adapter_options.powerPreference = WGPUPowerPreference_HighPerformance;

    WGPURequestAdapterCallbackInfo callback_info = {};
    callback_info.mode = k_ImPlatform_WGPURequestCallbackMode;
    callback_info.callback = callback;
    callback_info.userdata1 = userdata;
    return wgpuInstanceRequestAdapter(instance, &adapter_options, callback_info);
}

static WGPUFuture ImPlatform_WGPU_StartRequestDevice(WGPUAdapter adapter, WGPURequestDeviceCallback callback, void* userdata)
{
    WGPUDeviceDescriptor device_desc = {};
    device_desc.label = WGPU_STR("ImPlatform Device");
    device_desc.uncapturedErrorCallbackInfo.callback = ImPlatform_WGPU_UncapturedErrorCallback;
    device_desc.deviceLostCallbackInfo.mode = WGPUCallbackMode_AllowSpontaneous;
    device_desc.deviceLostCallbackInfo.callback = ImPlatform_WGPU_DeviceLostCallback;

    WGPURequestDeviceCallbackInfo callback_info = {};
    callback_info.mode = k_ImPlatform_WGPURequestCallbackMode;
    callback_info.callback = callback;
    callback_info.userdata1 = userdata;
    return wgpuAdapterRequestDevice(adapter, &device_desc, callback_info);
}

static WGPUAdapter ImPlatform_WGPU_RequestAdapter(WGPUInstance instance, WGPUSurface compatible_surface)
{
    ImPlatform_WGPU_AdapterRequest request = { nullptr, false };
    WGPUFuture future = ImPlatform_WGPU_StartRequestAdapter(instance, compatible_surface,
        [](WGPURequestAdapterStatus status, WGPUAdapter adapter, WGPUStringView message, void* userdata1, void*)
        {
            ImPlatform_WGPU_AdapterRequest* req = (ImPlatform_WGPU_AdapterRequest*)userdata1;
            if (status == WGPURequestAdapterStatus_Success)
                req->adapter = adapter;
            else
                fprintf(stderr, "WebGPU: Failed to get adapter: %.*s\n", (int)message.length, message.data);
            req->done = true;
        }, &request);
    ImPlatform_WGPU_WaitRequest(instance, future, &request.done);
    return request.adapter;
}

static WGPUDevice ImPlatform_WGPU_RequestDevice(WGPUInstance instance, WGPUAdapter adapter)
{
    ImPlatform_WGPU_DeviceRequest request = { nullptr, false };
    WGPUFuture future = ImPlatform_WGPU_StartRequestDevice(adapter,
        [](WGPURequestDeviceStatus status, WGPUDevice device, WGPUStringView message, void* userdata1, void*)
        {
            ImPlatform_WGPU_DeviceRequest* req = (ImPlatform_WGPU_DeviceRequest*)userdata1;
            if (status == WGPURequestDeviceStatus_Success)
                req->device = device;
            else
                fprintf(stderr, "WebGPU: Failed to get device: %.*s\n", (int)message.length, message.data);
            req->done = true;
        }, &request);
    ImPlatform_WGPU_WaitRequest(instance, future, &request.done);
    return request.device;
}

// Create a WGPUSurface for the application window
static WGPUSurface ImPlatform_WGPU_CreateSurface(WGPUInstance instance, void* pWindow)
{
#if defined(__EMSCRIPTEN__)
    // Emscripten: surface from HTML canvas element
    IM_UNUSED(pWindow);
    WGPUEmscriptenSurfaceSourceCanvasHTMLSelector canvas_desc = {};
    canvas_desc.chain.sType = WGPUSType_EmscriptenSurfaceSourceCanvasHTMLSelector;
    canvas_desc.selector = WGPU_STR("#canvas");

    WGPUSurfaceDescriptor surface_desc = {};
    surface_desc.nextInChain = &canvas_desc.chain;
    return wgpuInstanceCreateSurface(instance, &surface_desc);
#else
    ImGui_ImplWGPU_CreateSurfaceInfo create_info = {};
    create_info.Instance = instance;

  #if defined(IM_CURRENT_PLATFORM) && (IM_CURRENT_PLATFORM == IM_PLATFORM_GLFW)
    GLFWwindow* window = (GLFWwindow*)pWindow;
    #if defined(GLFW_EXPOSE_NATIVE_COCOA)
    create_info.System = "cocoa";
    create_info.RawWindow = (void*)glfwGetCocoaWindow(window);
    return ImGui_ImplWGPU_CreateWGPUSurfaceHelper(&create_info);
    #elif defined(GLFW_EXPOSE_NATIVE_WIN32)
    create_info.System = "win32";
    create_info.RawWindow = (void*)glfwGetWin32Window(window);
    create_info.RawInstance = (void*)::GetModuleHandle(nullptr);
    return ImGui_ImplWGPU_CreateWGPUSurfaceHelper(&create_info);
    #elif defined(GLFW_EXPOSE_NATIVE_X11)
      #if defined(GLFW_EXPOSE_NATIVE_WAYLAND) && (GLFW_VERSION_MAJOR > 3 || (GLFW_VERSION_MAJOR == 3 && GLFW_VERSION_MINOR >= 4))
    if (glfwGetPlatform() == GLFW_PLATFORM_WAYLAND)
    {
        create_info.System = "wayland";
        create_info.RawDisplay = (void*)glfwGetWaylandDisplay();
        create_info.RawSurface = (void*)glfwGetWaylandWindow(window);
        return ImGui_ImplWGPU_CreateWGPUSurfaceHelper(&create_info);
    }
      #endif
    create_info.System = "x11";
    create_info.RawWindow = (void*)glfwGetX11Window(window);
    create_info.RawDisplay = (void*)glfwGetX11Display();
    return ImGui_ImplWGPU_CreateWGPUSurfaceHelper(&create_info);
    #else
    IM_UNUSED(window);
    return nullptr;
    #endif

  #elif defined(IM_CURRENT_PLATFORM) && (IM_CURRENT_PLATFORM == IM_PLATFORM_WIN32)
    create_info.System = "win32";
    create_info.RawWindow = pWindow;
    create_info.RawInstance = (void*)::GetModuleHandle(nullptr);
    return ImGui_ImplWGPU_CreateWGPUSurfaceHelper(&create_info);

  #elif defined(IM_CURRENT_PLATFORM) && (IM_CURRENT_PLATFORM == IM_PLATFORM_SDL2)
    SDL_SysWMinfo wm_info;
    SDL_VERSION(&wm_info.version);
    if (!SDL_GetWindowWMInfo((SDL_Window*)pWindow, &wm_info))
        return nullptr;
    #if defined(SDL_VIDEO_DRIVER_COCOA)
    create_info.System = "cocoa";
    create_info.RawWindow = (void*)wm_info.info.cocoa.window;
    return ImGui_ImplWGPU_CreateWGPUSurfaceHelper(&create_info);
    #elif defined(SDL_VIDEO_DRIVER_WAYLAND) || defined(SDL_VIDEO_DRIVER_X11)
    const char* sdl_driver = SDL_GetCurrentVideoDriver();
    if (sdl_driver && strcmp(sdl_driver, "wayland") == 0)
    {
        create_info.System = "wayland";
        create_info.RawDisplay = (void*)wm_info.info.wl.display;
        create_info.RawSurface = (void*)wm_info.info.wl.surface;
        return ImGui_ImplWGPU_CreateWGPUSurfaceHelper(&create_info);
    }
    create_info.System = "x11";
    create_info.RawWindow = (void*)wm_info.info.x11.window;
    create_info.RawDisplay = (void*)wm_info.info.x11.display;
    return ImGui_ImplWGPU_CreateWGPUSurfaceHelper(&create_info);
    #elif defined(SDL_VIDEO_DRIVER_WINDOWS)
    create_info.System = "win32";
    create_info.RawWindow = (void*)wm_info.info.win.window;
    create_info.RawInstance = (void*)wm_info.info.win.hinstance;
    return ImGui_ImplWGPU_CreateWGPUSurfaceHelper(&create_info);
    #else
    return nullptr;
    #endif

  #elif defined(IM_CURRENT_PLATFORM) && (IM_CURRENT_PLATFORM == IM_PLATFORM_SDL3)
    SDL_PropertiesID properties = SDL_GetWindowProperties((SDL_Window*)pWindow);
    #if defined(SDL_PLATFORM_MACOS)
    create_info.System = "cocoa";
    create_info.RawWindow = (void*)SDL_GetPointerProperty(properties, SDL_PROP_WINDOW_COCOA_WINDOW_POINTER, nullptr);
    return ImGui_ImplWGPU_CreateWGPUSurfaceHelper(&create_info);
    #elif defined(SDL_PLATFORM_LINUX)
    if (SDL_strcmp(SDL_GetCurrentVideoDriver(), "wayland") == 0)
    {
        create_info.System = "wayland";
        create_info.RawDisplay = (void*)SDL_GetPointerProperty(properties, SDL_PROP_WINDOW_WAYLAND_DISPLAY_POINTER, nullptr);
        create_info.RawSurface = (void*)SDL_GetPointerProperty(properties, SDL_PROP_WINDOW_WAYLAND_SURFACE_POINTER, nullptr);
        return ImGui_ImplWGPU_CreateWGPUSurfaceHelper(&create_info);
    }
    create_info.System = "x11";
    create_info.RawWindow = (void*)(intptr_t)SDL_GetNumberProperty(properties, SDL_PROP_WINDOW_X11_WINDOW_NUMBER, 0);
    create_info.RawDisplay = (void*)SDL_GetPointerProperty(properties, SDL_PROP_WINDOW_X11_DISPLAY_POINTER, nullptr);
    return ImGui_ImplWGPU_CreateWGPUSurfaceHelper(&create_info);
    #elif defined(SDL_PLATFORM_WIN32)
    create_info.System = "win32";
    create_info.RawWindow = (void*)SDL_GetPointerProperty(properties, SDL_PROP_WINDOW_WIN32_HWND_POINTER, nullptr);
    create_info.RawInstance = (void*)::GetModuleHandle(nullptr);
    return ImGui_ImplWGPU_CreateWGPUSurfaceHelper(&create_info);
    #else
    return nullptr;
    #endif

  #else
    IM_UNUSED(pWindow);
    return nullptr;
  #endif
#endif // __EMSCRIPTEN__
}

bool ImPlatform_Gfx_CreateDevice_WebGPU(void* pWindow, ImPlatform_GfxData_WebGPU* pData)
{
    // 1. Create WGPUInstance
    WGPUInstanceDescriptor instance_desc = {};
#ifndef __EMSCRIPTEN__
    static const WGPUInstanceFeatureName timed_wait_any = WGPUInstanceFeatureName_TimedWaitAny;
    instance_desc.requiredFeatureCount = 1;
    instance_desc.requiredFeatures = &timed_wait_any;
#endif
    pData->instance = wgpuCreateInstance(&instance_desc);
    if (!pData->instance)
    {
        fprintf(stderr, "WebGPU: Failed to create instance\n");
        return false;
    }

#if defined(IMGUI_IMPL_WEBGPU_BACKEND_WGPU) && !defined(__EMSCRIPTEN__)
    wgpuSetLogCallback([](WGPULogLevel level, WGPUStringView msg, void*) { fprintf(stderr, "WebGPU %s: %.*s\n", ImGui_ImplWGPU_GetLogLevelName(level), (int)msg.length, msg.data); }, nullptr);
    wgpuSetLogLevel(WGPULogLevel_Warn);
#endif

    // 2. Create surface from platform window
    pData->surface = ImPlatform_WGPU_CreateSurface(pData->instance, pWindow);
    if (!pData->surface)
    {
        fprintf(stderr, "WebGPU: Failed to create surface\n");
        return false;
    }

    // 3. Request adapter and device
    pData->adapter = ImPlatform_WGPU_RequestAdapter(pData->instance, pData->surface);
    if (!pData->adapter)
    {
        fprintf(stderr, "WebGPU: No suitable adapter found\n");
        return false;
    }

    pData->device = ImPlatform_WGPU_RequestDevice(pData->instance, pData->adapter);
    if (!pData->device)
    {
        fprintf(stderr, "WebGPU: Failed to create device\n");
        return false;
    }

    // 4. Get queue
    pData->queue = wgpuDeviceGetQueue(pData->device);

    // 5. Select surface format from the surface capabilities, in the order of Dear ImGui's examples: a non-sRGB 8-bit
    // format first (Dear ImGui colors are authored in gamma space), then an sRGB one, then whatever comes first.
    WGPUSurfaceCapabilities surface_capabilities = {};
    wgpuSurfaceGetCapabilities(pData->surface, pData->adapter, &surface_capabilities);
    const WGPUTextureFormat preferred[] = { WGPUTextureFormat_BGRA8Unorm, WGPUTextureFormat_RGBA8Unorm, WGPUTextureFormat_BGRA8UnormSrgb, WGPUTextureFormat_RGBA8UnormSrgb };
    pData->swapChainFormat = (surface_capabilities.formatCount > 0) ? surface_capabilities.formats[0] : WGPUTextureFormat_BGRA8Unorm;
    for (int p = IM_COUNTOF(preferred) - 1; p >= 0; p--)        // The last match stays: the first available of the list
        for (size_t n = 0; n < surface_capabilities.formatCount; n++)
            if (surface_capabilities.formats[n] == preferred[p])
                pData->swapChainFormat = preferred[p];
    wgpuSurfaceCapabilitiesFreeMembers(surface_capabilities);

    return true;
}

// Internal API - Cleanup WebGPU device
void ImPlatform_Gfx_CleanupDevice_WebGPU(ImPlatform_GfxData_WebGPU* pData)
{
    ImPlatform_ReleaseAllTrackedTextures();

    if (pData->surfaceTexture.texture)
    {
        wgpuTextureRelease(pData->surfaceTexture.texture);
        pData->surfaceTexture.texture = nullptr;
    }

    if (pData->surface)
    {
        if (pData->device)
            wgpuSurfaceUnconfigure(pData->surface);
        wgpuSurfaceRelease(pData->surface);
        pData->surface = nullptr;
    }

    if (pData->queue)
    {
        wgpuQueueRelease(pData->queue);
        pData->queue = nullptr;
    }

    if (pData->device)
    {
        wgpuDeviceRelease(pData->device);
        pData->device = nullptr;
    }

    if (pData->adapter)
    {
        wgpuAdapterRelease(pData->adapter);
        pData->adapter = nullptr;
    }

    if (pData->instance)
    {
        wgpuInstanceRelease(pData->instance);
        pData->instance = nullptr;
    }
}

// ============================================================================
// ImPlatform API - Core Functions
// ============================================================================

// ImPlatform API - InitGfxAPI
IMPLATFORM_API bool ImPlatform_InitGfxAPI(void)
{
    void* pWindow = nullptr;
#if defined(IM_CURRENT_PLATFORM) && (IM_CURRENT_PLATFORM == IM_PLATFORM_GLFW)
    pWindow = ImPlatform_App_GetGLFWWindow();
#elif defined(IM_CURRENT_PLATFORM) && (IM_CURRENT_PLATFORM == IM_PLATFORM_WIN32)
    pWindow = ImPlatform_App_GetHWND();
#elif defined(IM_CURRENT_PLATFORM) && (IM_CURRENT_PLATFORM == IM_PLATFORM_SDL2)
    pWindow = ImPlatform_App_GetSDL2Window();
#elif defined(IM_CURRENT_PLATFORM) && (IM_CURRENT_PLATFORM == IM_PLATFORM_SDL3)
    pWindow = ImPlatform_App_GetSDL3Window();
#endif

    if (!pWindow)
        return false;

    if (!ImPlatform_Gfx_CreateDevice_WebGPU(pWindow, &g_GfxData))
    {
        ImPlatform_Gfx_CleanupDevice_WebGPU(&g_GfxData);
        return false;
    }

    // Configure the surface
    unsigned int width = 0, height = 0;
    ImPlatform_GetFramebufferSize(&width, &height);
    if (width > 0 && height > 0)
        ImPlatform_ConfigureSurface(width, height);

    return true;
}

// ImPlatform API - InitGfx
IMPLATFORM_API bool ImPlatform_InitGfx(void)
{
    ImGui_ImplWGPU_InitInfo init_info;
    init_info.Device = g_GfxData.device;
    init_info.NumFramesInFlight = 3;
    init_info.RenderTargetFormat = g_GfxData.swapChainFormat;
    init_info.DepthStencilFormat = WGPUTextureFormat_Undefined;

    if (!ImGui_ImplWGPU_Init(&init_info))
        return false;

    return true;
}

#ifdef __EMSCRIPTEN__
// The browser lost the device (its GPU process restarted, a driver reset, a page long in the background): a new device
// on the same canvas, and Dear ImGui's renderer on it (its textures are made again by Dear ImGui). What the application
// made through ImPlatform (textures, shaders, programs) belonged to the old device and draws nothing: it is not released
// here, the application's handles stay valid to destroy. The requests are not waited for (a wait inside a frame would
// need Asyncify to resume the browser's main loop callback, which it cannot): they complete from the browser's event
// loop and the frames are skipped meanwhile; a failure is tried again a second later.
static double g_RecoveryRetryTime = 0.0;

static void ImPlatform_WGPU_OnRecoveryDevice(WGPURequestDeviceStatus status, WGPUDevice device, WGPUStringView message, void*, void*)
{
    if (status == WGPURequestDeviceStatus_Success)
    {
        g_GfxData.device = device;
        g_Recovery = ImPlatform_WGPU_Recovery_Ready;
        return;
    }
    fprintf(stderr, "WebGPU: Failed to get device: %.*s\n", (int)message.length, message.data);
    g_Recovery = ImPlatform_WGPU_Recovery_Lost;
}

static void ImPlatform_WGPU_OnRecoveryAdapter(WGPURequestAdapterStatus status, WGPUAdapter adapter, WGPUStringView message, void*, void*)
{
    if (status == WGPURequestAdapterStatus_Success)
    {
        g_GfxData.adapter = adapter;
        ImPlatform_WGPU_StartRequestDevice(adapter, ImPlatform_WGPU_OnRecoveryDevice, nullptr);
        return;
    }
    fprintf(stderr, "WebGPU: Failed to get adapter: %.*s\n", (int)message.length, message.data);
    g_Recovery = ImPlatform_WGPU_Recovery_Lost;
}

// False while there is no device to draw with.
static bool ImPlatform_WGPU_Recover()
{
    if (g_Recovery == ImPlatform_WGPU_Recovery_Lost && emscripten_get_now() >= g_RecoveryRetryTime)
    {
        if (ImGui::GetCurrentContext() && ImGui::GetIO().BackendRendererUserData)
            ImGui_ImplWGPU_Shutdown();
        ImPlatform_ShutdownGfxAPI();
        if (g_GfxData.queue)   { wgpuQueueRelease(g_GfxData.queue);     g_GfxData.queue = nullptr; }
        if (g_GfxData.device)  { wgpuDeviceRelease(g_GfxData.device);   g_GfxData.device = nullptr; }
        if (g_GfxData.adapter) { wgpuAdapterRelease(g_GfxData.adapter); g_GfxData.adapter = nullptr; }
        g_Recovery = ImPlatform_WGPU_Recovery_Pending;
        g_RecoveryRetryTime = emscripten_get_now() + 1000.0;
        ImPlatform_WGPU_StartRequestAdapter(g_GfxData.instance, g_GfxData.surface, ImPlatform_WGPU_OnRecoveryAdapter, nullptr);
    }
    if (g_Recovery == ImPlatform_WGPU_Recovery_Ready)
    {
        g_GfxData.queue = wgpuDeviceGetQueue(g_GfxData.device);
        g_GfxData.uSurfaceWidth = g_GfxData.uSurfaceHeight = 0;     // Configured for the new device below.
        g_SurfaceLost = false;
        g_Recovery = ImPlatform_InitGfx() ? ImPlatform_WGPU_Recovery_None : ImPlatform_WGPU_Recovery_Lost;
    }
    return g_Recovery == ImPlatform_WGPU_Recovery_None;
}
#endif

// ImPlatform API - GfxCheck
// Handles surface resize and acquires the surface texture used for this frame.
IMPLATFORM_API bool ImPlatform_GfxCheck(void)
{
#ifdef __EMSCRIPTEN__
    if (g_Recovery != ImPlatform_WGPU_Recovery_None && !ImPlatform_WGPU_Recover())
        return false;
#endif

    // Release a texture acquired by a previous check which didn't reach presentation
    if (g_GfxData.surfaceTexture.texture)
    {
        wgpuTextureRelease(g_GfxData.surfaceTexture.texture);
        g_GfxData.surfaceTexture.texture = nullptr;
    }

    // React to changes in screen size
    unsigned int width = 0, height = 0;
    ImPlatform_GetFramebufferSize(&width, &height);

    // Skip rendering if minimized
    if (width == 0 || height == 0)
        return false;

    if (width != g_GfxData.uSurfaceWidth || height != g_GfxData.uSurfaceHeight)
        ImPlatform_ConfigureSurface(width, height);

    if (g_SurfaceLost)
        return false;

    // Check surface status for error. If texture is not optimal, try to reconfigure the surface.
    WGPUSurfaceTexture surface_texture = {};
    wgpuSurfaceGetCurrentTexture(g_GfxData.surface, &surface_texture);
    if (ImGui_ImplWGPU_IsSurfaceStatusError(surface_texture.status))
    {
        fprintf(stderr, "WebGPU: Unrecoverable surface texture status=%#.8x, rendering stopped\n", (unsigned int)surface_texture.status);
        if (surface_texture.texture)
            wgpuTextureRelease(surface_texture.texture);
        g_SurfaceLost = true;
        return false;
    }
    if (ImGui_ImplWGPU_IsSurfaceStatusSubOptimal(surface_texture.status))
    {
        if (surface_texture.texture)
            wgpuTextureRelease(surface_texture.texture);
        ImPlatform_ConfigureSurface(width, height);
        return false;
    }

    g_GfxData.surfaceTexture = surface_texture;
    return true;
}

// ImPlatform API - GfxAPINewFrame
IMPLATFORM_API void ImPlatform_GfxAPINewFrame(void)
{
    ImGui_ImplWGPU_NewFrame();
}

// ImPlatform API - GfxAPIClear
IMPLATFORM_API bool ImPlatform_GfxAPIClear(ImVec4 const vClearColor)
{
    // Clear is handled as part of the render pass in GfxAPIRender
    (void)vClearColor;
    return true;
}

// ImPlatform API - GfxAPIRender
static void ImPlatform_RunRenderPass();

IMPLATFORM_API bool ImPlatform_GfxAPIRender(ImVec4 const vClearColor)
{
    if (!g_GfxData.surfaceTexture.texture)
        return false;
    ImPlatform_RunRenderPass();     // Queued by ImPlatform_QueueRenderPass(): submitted before the frame.

    WGPUTextureViewDescriptor view_desc = {};
    view_desc.format = g_GfxData.swapChainFormat;
    view_desc.dimension = WGPUTextureViewDimension_2D;
    view_desc.mipLevelCount = WGPU_MIP_LEVEL_COUNT_UNDEFINED;
    view_desc.arrayLayerCount = WGPU_ARRAY_LAYER_COUNT_UNDEFINED;
    view_desc.aspect = WGPUTextureAspect_All;
    WGPUTextureView backbuffer = wgpuTextureCreateView(g_GfxData.surfaceTexture.texture, &view_desc);
    if (!backbuffer)
        return false;

    // Create command encoder
    WGPUCommandEncoderDescriptor enc_desc = {};
    WGPUCommandEncoder encoder = wgpuDeviceCreateCommandEncoder(g_GfxData.device, &enc_desc);

    // Begin render pass with clear
    WGPURenderPassColorAttachment color_attachment = {};
    color_attachment.view = backbuffer;
    color_attachment.depthSlice = WGPU_DEPTH_SLICE_UNDEFINED;
    color_attachment.loadOp = WGPULoadOp_Clear;
    color_attachment.storeOp = WGPUStoreOp_Store;
    color_attachment.clearValue.r = vClearColor.x * vClearColor.w;
    color_attachment.clearValue.g = vClearColor.y * vClearColor.w;
    color_attachment.clearValue.b = vClearColor.z * vClearColor.w;
    color_attachment.clearValue.a = vClearColor.w;

    WGPURenderPassDescriptor render_pass_desc = {};
    render_pass_desc.colorAttachmentCount = 1;
    render_pass_desc.colorAttachments = &color_attachment;
    render_pass_desc.depthStencilAttachment = nullptr;

    WGPURenderPassEncoder pass = wgpuCommandEncoderBeginRenderPass(encoder, &render_pass_desc);

    // Render ImGui
    ImDrawData* draw_data = ImGui::GetDrawData();
    g_CurrentDrawData = draw_data;
    g_BoundProgram = nullptr;
    ImGui_ImplWGPU_RenderDrawData(draw_data, pass);

    wgpuRenderPassEncoderEnd(pass);

    // Submit commands
    WGPUCommandBufferDescriptor cmd_desc = {};
    WGPUCommandBuffer cmd = wgpuCommandEncoderFinish(encoder, &cmd_desc);
    wgpuQueueSubmit(g_GfxData.queue, 1, &cmd);

    // Cleanup per-frame resources
    wgpuCommandBufferRelease(cmd);
    wgpuRenderPassEncoderRelease(pass);
    wgpuCommandEncoderRelease(encoder);
    wgpuTextureViewRelease(backbuffer);

    return true;
}

// ImPlatform API - GfxViewportPre
#ifdef IMGUI_HAS_VIEWPORT
IMPLATFORM_API void ImPlatform_GfxViewportPre(void)
{
    if (ImGui::GetIO().ConfigFlags & ImGuiConfigFlags_ViewportsEnable)
    {
        ImGui::UpdatePlatformWindows();
    }
}

// ImPlatform API - GfxViewportPost
IMPLATFORM_API void ImPlatform_GfxViewportPost(void)
{
    if (ImGui::GetIO().ConfigFlags & ImGuiConfigFlags_ViewportsEnable)
    {
        ImGui::RenderPlatformWindowsDefault();
    }
}
#endif

// ImPlatform API - GfxAPISwapBuffer
IMPLATFORM_API bool ImPlatform_GfxAPISwapBuffer(void)
{
    if (!g_GfxData.surfaceTexture.texture)
        return false;

#ifndef __EMSCRIPTEN__
    wgpuSurfacePresent(g_GfxData.surface);
  #if defined(IMGUI_IMPL_WEBGPU_BACKEND_DAWN)
    // Tick needs to be called in Dawn to display validation errors
    wgpuDeviceTick(g_GfxData.device);
  #endif
#endif
    wgpuTextureRelease(g_GfxData.surfaceTexture.texture);
    g_GfxData.surfaceTexture.texture = nullptr;
    return true;
}

// ImPlatform API - ShutdownGfxAPI
static void ImPlatform_WGPU_ReleaseStreamBuffers();
IMPLATFORM_API void ImPlatform_ShutdownGfxAPI(void)
{
    ImPlatform_WGPU_ReleaseStreamBuffers();
    if (g_DefaultSampler)
    {
        wgpuSamplerRelease(g_DefaultSampler);
        g_DefaultSampler = nullptr;
    }
}

// ImPlatform API - ShutdownWindow
IMPLATFORM_API void ImPlatform_ShutdownWindow(void)
{
    ImGui_ImplWGPU_Shutdown();
    ImPlatform_Gfx_CleanupDevice_WebGPU(&g_GfxData);
}

// ============================================================================
// Texture Creation API - WebGPU Implementation
// ============================================================================

// Helper to get WebGPU format from ImPlatform format
static WGPUTextureFormat ImPlatform_GetWebGPUFormat(ImPlatform_PixelFormat format, int* out_bytes_per_pixel)
{
    switch (format)
    {
    case ImPlatform_PixelFormat_R8:
        *out_bytes_per_pixel = 1;
        return WGPUTextureFormat_R8Unorm;
    case ImPlatform_PixelFormat_RG8:
        *out_bytes_per_pixel = 2;
        return WGPUTextureFormat_RG8Unorm;
    case ImPlatform_PixelFormat_RGB8:
        // WebGPU doesn't have RGB8, use RGBA8
        *out_bytes_per_pixel = 4;
        return WGPUTextureFormat_RGBA8Unorm;
    case ImPlatform_PixelFormat_RGBA8:
        *out_bytes_per_pixel = 4;
        return WGPUTextureFormat_RGBA8Unorm;
    case ImPlatform_PixelFormat_R16:
        *out_bytes_per_pixel = 2;
        return WGPUTextureFormat_R16Unorm;
    case ImPlatform_PixelFormat_RG16:
        *out_bytes_per_pixel = 4;
        return WGPUTextureFormat_RG16Unorm;
    case ImPlatform_PixelFormat_RGBA16:
        *out_bytes_per_pixel = 8;
        return WGPUTextureFormat_RGBA16Unorm;
    case ImPlatform_PixelFormat_R32F:
        *out_bytes_per_pixel = 4;
        return WGPUTextureFormat_R32Float;
    case ImPlatform_PixelFormat_RG32F:
        *out_bytes_per_pixel = 8;
        return WGPUTextureFormat_RG32Float;
    case ImPlatform_PixelFormat_RGBA32F:
        *out_bytes_per_pixel = 16;
        return WGPUTextureFormat_RGBA32Float;
#if IMPLATFORM_GFX_SUPPORT_BGRA_FORMATS
    case ImPlatform_PixelFormat_BGRA8:
        *out_bytes_per_pixel = 4;
        return WGPUTextureFormat_BGRA8Unorm;
#endif
#if IMPLATFORM_GFX_SUPPORT_HALF_FLOAT_FORMATS
    case ImPlatform_PixelFormat_R16F:
        *out_bytes_per_pixel = 2;
        return WGPUTextureFormat_R16Float;
    case ImPlatform_PixelFormat_RG16F:
        *out_bytes_per_pixel = 4;
        return WGPUTextureFormat_RG16Float;
    case ImPlatform_PixelFormat_RGBA16F:
        *out_bytes_per_pixel = 8;
        return WGPUTextureFormat_RGBA16Float;
#endif
    // No IMPLATFORM_GFX_SUPPORT_RGB_EXTENDED — WebGPU has no 3-channel texture formats
#if IMPLATFORM_GFX_SUPPORT_SRGB_FORMATS
    case ImPlatform_PixelFormat_RGB8_SRGB:
        // WebGPU has no 3-channel sRGB — use RGBA8 sRGB
        *out_bytes_per_pixel = 4;
        return WGPUTextureFormat_RGBA8UnormSrgb;
    case ImPlatform_PixelFormat_RGBA8_SRGB:
        *out_bytes_per_pixel = 4;
        return WGPUTextureFormat_RGBA8UnormSrgb;
#endif
#if IMPLATFORM_GFX_SUPPORT_PACKED_FORMATS
    case ImPlatform_PixelFormat_RGB10A2:
        *out_bytes_per_pixel = 4;
        return WGPUTextureFormat_RGB10A2Unorm;
#endif
#if IMPLATFORM_GFX_SUPPORT_DEPTH_FORMATS
    case ImPlatform_PixelFormat_D16:
        *out_bytes_per_pixel = 2;
        return WGPUTextureFormat_Depth16Unorm;
    case ImPlatform_PixelFormat_D32F:
        *out_bytes_per_pixel = 4;
        return WGPUTextureFormat_Depth32Float;
    case ImPlatform_PixelFormat_D24S8:
        *out_bytes_per_pixel = 4;
        return WGPUTextureFormat_Depth24PlusStencil8;
    case ImPlatform_PixelFormat_D32FS8:
        *out_bytes_per_pixel = 8;
        return WGPUTextureFormat_Depth32FloatStencil8;
#endif
#if IMPLATFORM_GFX_SUPPORT_INTEGER_FORMATS
    case ImPlatform_PixelFormat_R8UI:
        *out_bytes_per_pixel = 1;
        return WGPUTextureFormat_R8Uint;
    case ImPlatform_PixelFormat_R8I:
        *out_bytes_per_pixel = 1;
        return WGPUTextureFormat_R8Sint;
    case ImPlatform_PixelFormat_R16UI:
        *out_bytes_per_pixel = 2;
        return WGPUTextureFormat_R16Uint;
    case ImPlatform_PixelFormat_R16I:
        *out_bytes_per_pixel = 2;
        return WGPUTextureFormat_R16Sint;
    case ImPlatform_PixelFormat_R32UI:
        *out_bytes_per_pixel = 4;
        return WGPUTextureFormat_R32Uint;
    case ImPlatform_PixelFormat_R32I:
        *out_bytes_per_pixel = 4;
        return WGPUTextureFormat_R32Sint;
#endif
    default:
        *out_bytes_per_pixel = 4;
        return WGPUTextureFormat_RGBA8Unorm;
    }
}

IMPLATFORM_API ImPlatform_TextureDesc ImPlatform_TextureDesc_Default(unsigned int width, unsigned int height)
{
    ImPlatform_TextureDesc desc;
    desc.width = width;
    desc.height = height;
    desc.format = ImPlatform_PixelFormat_RGBA8;
    desc.min_filter = ImPlatform_TextureFilter_Linear;
    desc.mag_filter = ImPlatform_TextureFilter_Linear;
    desc.wrap_u = ImPlatform_TextureWrap_Clamp;
    desc.wrap_v = ImPlatform_TextureWrap_Clamp;
    return desc;
}

IMPLATFORM_API ImPlatform_TextureDesc3D ImPlatform_TextureDesc3D_Default(unsigned int w, unsigned int h, unsigned int d)
{
    ImPlatform_TextureDesc3D x; x.width = w; x.height = h; x.depth = d;
    x.format = ImPlatform_PixelFormat_RGBA8;
    x.min_filter = ImPlatform_TextureFilter_Linear; x.mag_filter = ImPlatform_TextureFilter_Linear;
    x.wrap_u = x.wrap_v = x.wrap_w = ImPlatform_TextureWrap_Clamp;
    return x;
}
IMPLATFORM_API bool ImPlatform_SupportsTexture3D(void) { return g_GfxData.device != NULL; }

// A 3D texture view (ImTextureID like the 2D ones); a shader declaring it texture_3d gets a 3D slot in its bind group
// layout (ImPlatform_WGPU_FindTextures3D). RGB8 has no WebGPU format and is refused.
IMPLATFORM_API ImTextureID ImPlatform_CreateTexture3D(const void* voxel_data, const ImPlatform_TextureDesc3D* desc)
{
    if (!desc || !voxel_data || !g_GfxData.device || desc->format == ImPlatform_PixelFormat_RGB8)
        return NULL;
    int bytes_per_pixel;
    WGPUTextureFormat format = ImPlatform_GetWebGPUFormat(desc->format, &bytes_per_pixel);
    WGPUTextureDescriptor tex_desc = {};
    tex_desc.label = WGPU_STR("ImPlatform Texture3D");
    tex_desc.dimension = WGPUTextureDimension_3D;
    tex_desc.size.width = desc->width;
    tex_desc.size.height = desc->height;
    tex_desc.size.depthOrArrayLayers = desc->depth;
    tex_desc.mipLevelCount = 1;
    tex_desc.sampleCount = 1;
    tex_desc.format = format;
    tex_desc.usage = WGPUTextureUsage_TextureBinding | WGPUTextureUsage_CopyDst;
    WGPUTexture texture = wgpuDeviceCreateTexture(g_GfxData.device, &tex_desc);
    if (!texture)
        return NULL;
    WGPUTexelCopyTextureInfo dst = {};
    dst.texture = texture;
    dst.aspect = WGPUTextureAspect_All;
    WGPUTexelCopyBufferLayout layout = {};
    layout.bytesPerRow = desc->width * bytes_per_pixel;
    layout.rowsPerImage = desc->height;
    wgpuQueueWriteTexture(g_GfxData.queue, &dst, voxel_data, (size_t)desc->width * desc->height * desc->depth * bytes_per_pixel,
                          &layout, &tex_desc.size);
    WGPUTextureViewDescriptor view_desc = {};
    view_desc.format = format;
    view_desc.dimension = WGPUTextureViewDimension_3D;
    view_desc.mipLevelCount = 1;
    view_desc.arrayLayerCount = 1;
    view_desc.aspect = WGPUTextureAspect_All;
    WGPUTextureView view = wgpuTextureCreateView(texture, &view_desc);
    if (!view)
    {
        wgpuTextureRelease(texture);
        return NULL;
    }
    ImPlatform_TrackTexture(texture, view, NULL, desc->width, desc->height, desc->format);
    return (ImTextureID)view;
}

IMPLATFORM_API ImTextureID ImPlatform_CreateTexture(const void* pixel_data, const ImPlatform_TextureDesc* desc)
{
    if (!desc || !pixel_data || !g_GfxData.device)
        return NULL;

    int bytes_per_pixel;
    WGPUTextureFormat format = ImPlatform_GetWebGPUFormat(desc->format, &bytes_per_pixel);

    // Handle RGB8 → RGBA8 conversion
    const void* upload_data = pixel_data;
    unsigned char* converted_data = nullptr;

    if (desc->format == ImPlatform_PixelFormat_RGB8)
    {
        size_t pixel_count = (size_t)desc->width * desc->height;
        converted_data = (unsigned char*)malloc(pixel_count * 4);
        const unsigned char* src = (const unsigned char*)pixel_data;
        for (size_t i = 0; i < pixel_count; i++)
        {
            converted_data[i * 4 + 0] = src[i * 3 + 0];
            converted_data[i * 4 + 1] = src[i * 3 + 1];
            converted_data[i * 4 + 2] = src[i * 3 + 2];
            converted_data[i * 4 + 3] = 255;
        }
        upload_data = converted_data;
    }

    // Create texture
    WGPUTextureDescriptor tex_desc = {};
    tex_desc.label = WGPU_STR("ImPlatform Texture");
    tex_desc.dimension = WGPUTextureDimension_2D;
    tex_desc.size.width = desc->width;
    tex_desc.size.height = desc->height;
    tex_desc.size.depthOrArrayLayers = 1;
    tex_desc.mipLevelCount = 1;
    tex_desc.sampleCount = 1;
    tex_desc.format = format;
    tex_desc.usage = WGPUTextureUsage_TextureBinding | WGPUTextureUsage_CopyDst;

    WGPUTexture texture = wgpuDeviceCreateTexture(g_GfxData.device, &tex_desc);
    if (!texture)
    {
        free(converted_data);
        return NULL;
    }

    // Upload texture data
    WGPUTexelCopyTextureInfo dst = {};
    dst.texture = texture;
    dst.mipLevel = 0;
    dst.origin = {0, 0, 0};
    dst.aspect = WGPUTextureAspect_All;

    WGPUTexelCopyBufferLayout layout = {};
    layout.offset = 0;
    layout.bytesPerRow = desc->width * bytes_per_pixel;
    layout.rowsPerImage = desc->height;

    WGPUExtent3D writeSize = {};
    writeSize.width = desc->width;
    writeSize.height = desc->height;
    writeSize.depthOrArrayLayers = 1;

    size_t data_size = (size_t)desc->width * desc->height * bytes_per_pixel;
    wgpuQueueWriteTexture(g_GfxData.queue, &dst, upload_data, data_size, &layout, &writeSize);

    free(converted_data);

    // Create texture view
    WGPUTextureViewDescriptor view_desc = {};
    view_desc.format = format;
    view_desc.dimension = WGPUTextureViewDimension_2D;
    view_desc.baseMipLevel = 0;
    view_desc.mipLevelCount = 1;
    view_desc.baseArrayLayer = 0;
    view_desc.arrayLayerCount = 1;
    view_desc.aspect = WGPUTextureAspect_All;

    WGPUTextureView texture_view = wgpuTextureCreateView(texture, &view_desc);
    if (!texture_view)
    {
        wgpuTextureRelease(texture);
        return NULL;
    }

    // Create sampler
    WGPUSamplerDescriptor sampler_desc = {};
    sampler_desc.addressModeU = WGPUAddressMode_ClampToEdge;
    sampler_desc.addressModeV = WGPUAddressMode_ClampToEdge;
    sampler_desc.addressModeW = WGPUAddressMode_ClampToEdge;
    sampler_desc.magFilter = (desc->mag_filter == ImPlatform_TextureFilter_Nearest) ? WGPUFilterMode_Nearest : WGPUFilterMode_Linear;
    sampler_desc.minFilter = (desc->min_filter == ImPlatform_TextureFilter_Nearest) ? WGPUFilterMode_Nearest : WGPUFilterMode_Linear;
    sampler_desc.mipmapFilter = WGPUMipmapFilterMode_Linear;
    sampler_desc.lodMinClamp = 0.0f;
    sampler_desc.lodMaxClamp = 1000.0f;
    sampler_desc.compare = WGPUCompareFunction_Undefined;
    sampler_desc.maxAnisotropy = 1;

    if (desc->wrap_u == ImPlatform_TextureWrap_Repeat)
        sampler_desc.addressModeU = WGPUAddressMode_Repeat;
    else if (desc->wrap_u == ImPlatform_TextureWrap_Mirror)
        sampler_desc.addressModeU = WGPUAddressMode_MirrorRepeat;

    if (desc->wrap_v == ImPlatform_TextureWrap_Repeat)
        sampler_desc.addressModeV = WGPUAddressMode_Repeat;
    else if (desc->wrap_v == ImPlatform_TextureWrap_Mirror)
        sampler_desc.addressModeV = WGPUAddressMode_MirrorRepeat;

    WGPUSampler sampler = wgpuDeviceCreateSampler(g_GfxData.device, &sampler_desc);
    if (!sampler)
    {
        wgpuTextureViewRelease(texture_view);
        wgpuTextureRelease(texture);
        return NULL;
    }

    // Track for proper cleanup
    ImPlatform_TrackTexture(texture, texture_view, sampler, desc->width, desc->height, desc->format);

    return (ImTextureID)texture_view;
}

IMPLATFORM_API bool ImPlatform_UpdateTexture(ImTextureID texture_id, const void* pixel_data,
                                              unsigned int x, unsigned int y,
                                              unsigned int width, unsigned int height)
{
    if (!texture_id || !pixel_data || !g_GfxData.queue)
        return false;

    WGPUTextureView view = (WGPUTextureView)texture_id;
    ImPlatform_TextureTracking_WebGPU* tracking = ImPlatform_FindTrackedTexture(view);
    if (!tracking)
        return false;

    int bytes_per_pixel;
    ImPlatform_GetWebGPUFormat(tracking->format, &bytes_per_pixel);

    // Handle RGB8 → RGBA8 conversion
    const void* upload_data = pixel_data;
    unsigned char* converted_data = nullptr;

    if (tracking->format == ImPlatform_PixelFormat_RGB8)
    {
        size_t pixel_count = (size_t)width * height;
        converted_data = (unsigned char*)malloc(pixel_count * 4);
        const unsigned char* src = (const unsigned char*)pixel_data;
        for (size_t i = 0; i < pixel_count; i++)
        {
            converted_data[i * 4 + 0] = src[i * 3 + 0];
            converted_data[i * 4 + 1] = src[i * 3 + 1];
            converted_data[i * 4 + 2] = src[i * 3 + 2];
            converted_data[i * 4 + 3] = 255;
        }
        upload_data = converted_data;
    }

    WGPUTexelCopyTextureInfo dst = {};
    dst.texture = tracking->texture;
    dst.mipLevel = 0;
    dst.origin = {x, y, 0};
    dst.aspect = WGPUTextureAspect_All;

    WGPUTexelCopyBufferLayout layout = {};
    layout.offset = 0;
    layout.bytesPerRow = width * bytes_per_pixel;
    layout.rowsPerImage = height;

    WGPUExtent3D writeSize = {};
    writeSize.width = width;
    writeSize.height = height;
    writeSize.depthOrArrayLayers = 1;

    size_t data_size = (size_t)width * height * bytes_per_pixel;
    wgpuQueueWriteTexture(g_GfxData.queue, &dst, upload_data, data_size, &layout, &writeSize);

    free(converted_data);
    return true;
}

// Render passes: their own command buffer, submitted before the frame's (the ImGui backend writes its projection into
// one uniform buffer through the queue, so each render needs its own submission). Targets have the swapchain's format
// (the ImGui pipeline's).
static ImTextureID g_PassTarget = 0;
static ImDrawData* g_PassDrawData = NULL;
static bool        g_PassClear = false;

static ImPlatform_TextureTracking_WebGPU* ImPlatform_FindRenderTexture_WebGPU(ImTextureID texture)
{
    for (ImPlatform_TextureTracking_WebGPU* e = g_TextureTrackingHead; e; e = e->next)
        if ((ImTextureID)(intptr_t)e->textureView == texture)
            return (wgpuTextureGetUsage(e->texture) & WGPUTextureUsage_RenderAttachment) ? e : NULL;
    return NULL;
}

IMPLATFORM_API ImPlatform_PixelFormat ImPlatform_GetRenderPassFormat(void)
{
    return g_GfxData.swapChainFormat == WGPUTextureFormat_BGRA8Unorm ? ImPlatform_PixelFormat_BGRA8 : ImPlatform_PixelFormat_RGBA8;
}

IMPLATFORM_API bool ImPlatform_QueueRenderPass(ImTextureID target, ImDrawData* draw_data, bool clear)
{
    ImPlatform_TextureTracking_WebGPU* entry = ImPlatform_FindRenderTexture_WebGPU(target);
    if (!entry || !draw_data || wgpuTextureGetFormat(entry->texture) != g_GfxData.swapChainFormat)
        return false;
    g_PassTarget = target;
    g_PassDrawData = draw_data;
    g_PassClear = clear;
    return true;
}

static void ImPlatform_RunRenderPass()
{
    ImDrawData* draw_data = g_PassDrawData;
    g_PassDrawData = NULL;
    ImPlatform_TextureTracking_WebGPU* entry = draw_data ? ImPlatform_FindRenderTexture_WebGPU(g_PassTarget) : NULL;
    if (!draw_data)
        return;
    ImVector<ImVec4> clear_rects;
    ImPlatform_TakePassClearRects(entry ? wgpuTextureGetWidth(entry->texture) : 0, entry ? wgpuTextureGetHeight(entry->texture) : 0, &clear_rects);
    if (!entry)     // Destroyed since it was queued.
        return;
    const uint32_t tile = IMPLATFORM_PASS_CLEAR_TILE;
    for (const ImVec4& r : clear_rects)     // Zeros written in tiles, on the queue before the pass is submitted.
        for (uint32_t y = (uint32_t)r.y; y < (uint32_t)r.w; y += tile)
            for (uint32_t x = (uint32_t)r.x; x < (uint32_t)r.z; x += tile)
            {
                WGPUTexelCopyTextureInfo dst = {};
                dst.texture = entry->texture;
                dst.origin = { x, y, 0 };
                dst.aspect = WGPUTextureAspect_All;
                WGPUTexelCopyBufferLayout layout = {};
                layout.bytesPerRow = tile * 4;
                layout.rowsPerImage = tile;
                const WGPUExtent3D size = { x + tile < (uint32_t)r.z ? tile : (uint32_t)r.z - x, y + tile < (uint32_t)r.w ? tile : (uint32_t)r.w - y, 1 };
                wgpuQueueWriteTexture(g_GfxData.queue, &dst, ImPlatform_PassClearZeros(), (size_t)tile * tile * 4, &layout, &size);
            }
    if (draw_data->Textures == NULL)
        draw_data->Textures = &ImGui::GetPlatformIO().Textures;     // The frame's texture updates, before they are drawn.
    WGPUCommandEncoderDescriptor enc_desc = {};
    WGPUCommandEncoder encoder = wgpuDeviceCreateCommandEncoder(g_GfxData.device, &enc_desc);
    WGPURenderPassColorAttachment color_attachment = {};
    color_attachment.view = entry->textureView;
    color_attachment.depthSlice = WGPU_DEPTH_SLICE_UNDEFINED;
    color_attachment.loadOp = g_PassClear ? WGPULoadOp_Clear : WGPULoadOp_Load;
    color_attachment.storeOp = WGPUStoreOp_Store;
    WGPURenderPassDescriptor render_pass_desc = {};
    render_pass_desc.colorAttachmentCount = 1;
    render_pass_desc.colorAttachments = &color_attachment;
    WGPURenderPassEncoder pass = wgpuCommandEncoderBeginRenderPass(encoder, &render_pass_desc);
    ImDrawData* saved_draw_data = g_CurrentDrawData;
    g_CurrentDrawData = draw_data;
    g_BoundProgram = nullptr;
    ImGui_ImplWGPU_RenderDrawData(draw_data, pass);     // Its viewport and projection come from the draw data.
    g_CurrentDrawData = saved_draw_data;
    wgpuRenderPassEncoderEnd(pass);
    WGPUCommandBufferDescriptor cmd_desc = {};
    WGPUCommandBuffer cmd = wgpuCommandEncoderFinish(encoder, &cmd_desc);
    wgpuQueueSubmit(g_GfxData.queue, 1, &cmd);
    wgpuCommandBufferRelease(cmd);
    wgpuRenderPassEncoderRelease(pass);
    wgpuCommandEncoderRelease(encoder);
}

// Premultiplied alpha: ImGui's pipeline with premultiplied blending (ONE, ONE_MINUS_SRC_ALPHA). Its bind group layouts
// are created from the same descriptors as the backend's (group-equivalent), so the bind groups the backend sets per
// draw still apply. ImGui's shaders: texel times the (premultiplied) vertex color.
static WGPURenderPipeline g_PremultipliedPipeline = NULL;

static WGPURenderPipeline ImPlatform_PremultipliedPipeline()
{
    if (g_PremultipliedPipeline || !g_GfxData.device)
        return g_PremultipliedPipeline;
    static const char* vs_source = R"(
struct VertexInput { @location(0) position: vec2<f32>, @location(1) uv: vec2<f32>, @location(2) color: vec4<f32>, };
struct VertexOutput { @builtin(position) position: vec4<f32>, @location(0) color: vec4<f32>, @location(1) uv: vec2<f32>, };
struct Uniforms { mvp: mat4x4<f32>, gamma: f32, };
@group(0) @binding(0) var<uniform> uniforms: Uniforms;
@vertex
fn main(in: VertexInput) -> VertexOutput {
    var out: VertexOutput;
    out.position = uniforms.mvp * vec4<f32>(in.position, 0.0, 1.0);
    out.color = in.color;
    out.uv = in.uv;
    return out;
}
)";
    static const char* fs_source = R"(
struct VertexOutput { @builtin(position) position: vec4<f32>, @location(0) color: vec4<f32>, @location(1) uv: vec2<f32>, };
struct Uniforms { mvp: mat4x4<f32>, gamma: f32, };
@group(0) @binding(0) var<uniform> uniforms: Uniforms;
@group(0) @binding(1) var s: sampler;
@group(1) @binding(0) var t: texture_2d<f32>;
@fragment
fn main(in: VertexOutput) -> @location(0) vec4<f32> {
    let texel = textureSample(t, s, in.uv);
    let c = texel * in.color;
    return vec4<f32>(pow(c.rgb, vec3<f32>(uniforms.gamma)), c.a);
}
)";
    WGPUShaderSourceWGSL vs_wgsl = {};
    vs_wgsl.chain.sType = WGPUSType_ShaderSourceWGSL;
    vs_wgsl.code = WGPU_STR(vs_source);
    WGPUShaderModuleDescriptor vs_desc = {};
    vs_desc.nextInChain = &vs_wgsl.chain;
    WGPUShaderSourceWGSL fs_wgsl = {};
    fs_wgsl.chain.sType = WGPUSType_ShaderSourceWGSL;
    fs_wgsl.code = WGPU_STR(fs_source);
    WGPUShaderModuleDescriptor fs_desc = {};
    fs_desc.nextInChain = &fs_wgsl.chain;
    WGPUShaderModule vs = wgpuDeviceCreateShaderModule(g_GfxData.device, &vs_desc);
    WGPUShaderModule fs = wgpuDeviceCreateShaderModule(g_GfxData.device, &fs_desc);

    WGPUBindGroupLayoutEntry common_entries[2] = {};
    common_entries[0].binding = 0;
    common_entries[0].visibility = WGPUShaderStage_Vertex | WGPUShaderStage_Fragment;
    common_entries[0].buffer.type = WGPUBufferBindingType_Uniform;
    common_entries[1].binding = 1;
    common_entries[1].visibility = WGPUShaderStage_Fragment;
    common_entries[1].sampler.type = WGPUSamplerBindingType_Filtering;
    WGPUBindGroupLayoutEntry image_entries[1] = {};
    image_entries[0].binding = 0;
    image_entries[0].visibility = WGPUShaderStage_Fragment;
    image_entries[0].texture.sampleType = WGPUTextureSampleType_Float;
    image_entries[0].texture.viewDimension = WGPUTextureViewDimension_2D;
    WGPUBindGroupLayoutDescriptor common_desc = {};
    common_desc.entryCount = 2;
    common_desc.entries = common_entries;
    WGPUBindGroupLayoutDescriptor image_desc = {};
    image_desc.entryCount = 1;
    image_desc.entries = image_entries;
    WGPUBindGroupLayout layouts[2] = { wgpuDeviceCreateBindGroupLayout(g_GfxData.device, &common_desc), wgpuDeviceCreateBindGroupLayout(g_GfxData.device, &image_desc) };
    WGPUPipelineLayoutDescriptor layout_desc = {};
    layout_desc.bindGroupLayoutCount = 2;
    layout_desc.bindGroupLayouts = layouts;
    WGPUPipelineLayout layout = wgpuDeviceCreatePipelineLayout(g_GfxData.device, &layout_desc);

    WGPUVertexAttribute attributes[] =
    {
        { nullptr, WGPUVertexFormat_Float32x2, (uint64_t)offsetof(ImDrawVert, pos), 0 },
        { nullptr, WGPUVertexFormat_Float32x2, (uint64_t)offsetof(ImDrawVert, uv),  1 },
        { nullptr, WGPUVertexFormat_Unorm8x4,  (uint64_t)offsetof(ImDrawVert, col), 2 },
    };
    WGPUVertexBufferLayout buffer_layout = {};
    buffer_layout.arrayStride = sizeof(ImDrawVert);
    buffer_layout.stepMode = WGPUVertexStepMode_Vertex;
    buffer_layout.attributeCount = 3;
    buffer_layout.attributes = attributes;
    WGPUBlendState blend = {};
    blend.color.operation = blend.alpha.operation = WGPUBlendOperation_Add;
    blend.color.srcFactor = blend.alpha.srcFactor = WGPUBlendFactor_One;
    blend.color.dstFactor = blend.alpha.dstFactor = WGPUBlendFactor_OneMinusSrcAlpha;
    WGPUColorTargetState color_state = {};
    color_state.format = g_GfxData.swapChainFormat;
    color_state.blend = &blend;
    color_state.writeMask = WGPUColorWriteMask_All;
    WGPUFragmentState fragment = {};
    fragment.module = fs;
    fragment.entryPoint = WGPU_STR("main");
    fragment.targetCount = 1;
    fragment.targets = &color_state;
    WGPURenderPipelineDescriptor desc = {};
    desc.layout = layout;
    desc.vertex.module = vs;
    desc.vertex.entryPoint = WGPU_STR("main");
    desc.vertex.bufferCount = 1;
    desc.vertex.buffers = &buffer_layout;
    desc.primitive.topology = WGPUPrimitiveTopology_TriangleList;
    desc.primitive.frontFace = WGPUFrontFace_CW;
    desc.primitive.cullMode = WGPUCullMode_None;
    desc.multisample.count = 1;
    desc.multisample.mask = UINT32_MAX;
    desc.fragment = &fragment;
    g_PremultipliedPipeline = wgpuDeviceCreateRenderPipeline(g_GfxData.device, &desc);
    wgpuPipelineLayoutRelease(layout);
    wgpuBindGroupLayoutRelease(layouts[0]);
    wgpuBindGroupLayoutRelease(layouts[1]);
    wgpuShaderModuleRelease(vs);
    wgpuShaderModuleRelease(fs);
    return g_PremultipliedPipeline;
}

IMPLATFORM_API void ImPlatform_PushPremultipliedAlpha(ImDrawList* draw)
{
    if (!ImPlatform_PremultipliedPipeline())
        return;
    ImDrawList* list = draw ? draw : ImGui::GetWindowDrawList();
    ImPlatform_ScopePush(list, -1);
    list->AddCallback([](const ImDrawList*, const ImDrawCmd*)
    {
        ImGui_ImplWGPU_RenderState* rs = (ImGui_ImplWGPU_RenderState*)ImGui::GetPlatformIO().Renderer_RenderState;
        if (rs && rs->RenderPassEncoder)
            wgpuRenderPassEncoderSetPipeline(rs->RenderPassEncoder, g_PremultipliedPipeline);
    }, NULL);
}

IMPLATFORM_API void ImPlatform_PopPremultipliedAlpha(ImDrawList* draw)
{
    if (!g_PremultipliedPipeline)
        return;
    ImDrawList* list = draw ? draw : ImGui::GetWindowDrawList();
    ImPlatform_ScopePop(list, false);
    list->AddCallback(ImGui::GetPlatformIO().DrawCallback_ResetRenderState, NULL);
}

IMPLATFORM_API ImTextureID ImPlatform_CreateRenderTexture(const ImPlatform_TextureDesc* desc)
{
    if (!desc || !g_GfxData.device)
        return NULL;

    int bytes_per_pixel;
    WGPUTextureFormat format = ImPlatform_GetWebGPUFormat(desc->format, &bytes_per_pixel);

    WGPUTextureDescriptor tex_desc = {};
    tex_desc.label                    = WGPU_STR("ImPlatform RenderTexture");
    tex_desc.dimension                = WGPUTextureDimension_2D;
    tex_desc.size.width               = desc->width;
    tex_desc.size.height              = desc->height;
    tex_desc.size.depthOrArrayLayers  = 1;
    tex_desc.mipLevelCount            = 1;
    tex_desc.sampleCount              = 1;
    tex_desc.format                   = format;
    tex_desc.usage                    = WGPUTextureUsage_TextureBinding | WGPUTextureUsage_RenderAttachment | WGPUTextureUsage_CopyDst;   // CopyDst: the pass clear rectangles.

    WGPUTexture texture = wgpuDeviceCreateTexture(g_GfxData.device, &tex_desc);
    if (!texture)
        return NULL;

    WGPUTextureViewDescriptor view_desc = {};
    view_desc.format          = format;
    view_desc.dimension       = WGPUTextureViewDimension_2D;
    view_desc.mipLevelCount   = 1;
    view_desc.arrayLayerCount = 1;
    view_desc.aspect          = WGPUTextureAspect_All;

    WGPUTextureView texture_view = wgpuTextureCreateView(texture, &view_desc);
    if (!texture_view)
    {
        wgpuTextureRelease(texture);
        return NULL;
    }

    WGPUSamplerDescriptor sampler_desc = {};
    sampler_desc.addressModeU = WGPUAddressMode_ClampToEdge;
    sampler_desc.addressModeV = WGPUAddressMode_ClampToEdge;
    sampler_desc.addressModeW = WGPUAddressMode_ClampToEdge;
    sampler_desc.magFilter    = WGPUFilterMode_Linear;
    sampler_desc.minFilter    = WGPUFilterMode_Linear;
    sampler_desc.mipmapFilter = WGPUMipmapFilterMode_Linear;
    sampler_desc.lodMaxClamp  = 1000.0f;
    sampler_desc.maxAnisotropy = 1;

    WGPUSampler sampler = wgpuDeviceCreateSampler(g_GfxData.device, &sampler_desc);
    if (!sampler)
    {
        wgpuTextureViewRelease(texture_view);
        wgpuTextureRelease(texture);
        return NULL;
    }

    ImPlatform_TrackTexture(texture, texture_view, sampler, desc->width, desc->height, desc->format);

    return (ImTextureID)texture_view;
}

IMPLATFORM_API bool ImPlatform_BeginRenderToTexture(ImTextureID texture)
{
    if (!texture || !g_GfxData.device)
        return false;

    WGPUTextureView view = (WGPUTextureView)texture;
    ImPlatform_TextureTracking_WebGPU* tracking = ImPlatform_FindTrackedTexture(view);
    if (!tracking) return false;

    WGPUCommandEncoderDescriptor enc_desc = {};
    g_RTEncoder = wgpuDeviceCreateCommandEncoder(g_GfxData.device, &enc_desc);

    WGPURenderPassColorAttachment color_attachment = {};
    color_attachment.view              = view;
    color_attachment.depthSlice        = WGPU_DEPTH_SLICE_UNDEFINED;
    color_attachment.loadOp            = WGPULoadOp_Clear;
    color_attachment.storeOp           = WGPUStoreOp_Store;
    color_attachment.clearValue.r      = 0.0;
    color_attachment.clearValue.g      = 0.0;
    color_attachment.clearValue.b      = 0.0;
    color_attachment.clearValue.a      = 0.0;

    WGPURenderPassDescriptor pass_desc = {};
    pass_desc.colorAttachmentCount    = 1;
    pass_desc.colorAttachments        = &color_attachment;

    g_RTPass = wgpuCommandEncoderBeginRenderPass(g_RTEncoder, &pass_desc);

    return true;
}

IMPLATFORM_API void ImPlatform_EndRenderToTexture(void)
{
    if (!g_RTPass || !g_RTEncoder) return;

    wgpuRenderPassEncoderEnd(g_RTPass);

    WGPUCommandBufferDescriptor cmd_desc = {};
    WGPUCommandBuffer cmd = wgpuCommandEncoderFinish(g_RTEncoder, &cmd_desc);
    wgpuQueueSubmit(g_GfxData.queue, 1, &cmd);

    wgpuCommandBufferRelease(cmd);
    wgpuRenderPassEncoderRelease(g_RTPass);
    wgpuCommandEncoderRelease(g_RTEncoder);
    g_RTPass    = nullptr;
    g_RTEncoder = nullptr;
}

IMPLATFORM_API bool ImPlatform_CopyBackbuffer(ImTextureID dst) { (void)dst; return false; }
IMPLATFORM_API void ImPlatform_GetBackbufferSize(unsigned int* width, unsigned int* height)
{
    if (width)  *width  = g_ImPlatform_BackbufferW;
    if (height) *height = g_ImPlatform_BackbufferH;
}

IMPLATFORM_API bool ImPlatform_CopyTexture(ImTextureID dst, ImTextureID src)
{
    if (!dst || !src || !g_GfxData.device)
        return false;

    WGPUTextureView dstView = (WGPUTextureView)dst;
    WGPUTextureView srcView = (WGPUTextureView)src;

    ImPlatform_TextureTracking_WebGPU* dstTracking = ImPlatform_FindTrackedTexture(dstView);
    ImPlatform_TextureTracking_WebGPU* srcTracking = ImPlatform_FindTrackedTexture(srcView);
    if (!dstTracking || !srcTracking)
        return false;

    WGPUCommandEncoderDescriptor encDesc = {};
    WGPUCommandEncoder encoder = wgpuDeviceCreateCommandEncoder(g_GfxData.device, &encDesc);
    if (!encoder)
        return false;

    WGPUTexelCopyTextureInfo srcCopy = {};
    srcCopy.texture = srcTracking->texture;
    srcCopy.mipLevel = 0;
    srcCopy.origin = { 0, 0, 0 };

    WGPUTexelCopyTextureInfo dstCopy = {};
    dstCopy.texture = dstTracking->texture;
    dstCopy.mipLevel = 0;
    dstCopy.origin = { 0, 0, 0 };

    WGPUExtent3D extent = { srcTracking->width, srcTracking->height, 1 };
    wgpuCommandEncoderCopyTextureToTexture(encoder, &srcCopy, &dstCopy, &extent);

    WGPUCommandBufferDescriptor cbDesc = {};
    WGPUCommandBuffer cmdBuf = wgpuCommandEncoderFinish(encoder, &cbDesc);
    wgpuQueueSubmit(g_GfxData.queue, 1, &cmdBuf);

    wgpuCommandBufferRelease(cmdBuf);
    wgpuCommandEncoderRelease(encoder);
    return true;
}

IMPLATFORM_API void ImPlatform_DestroyTexture(ImTextureID texture_id)
{
    if (!texture_id)
        return;

    WGPUTextureView view = (WGPUTextureView)texture_id;
    ImPlatform_TextureTracking_WebGPU* tracking = ImPlatform_FindTrackedTexture(view);
    if (tracking)
    {
        wgpuSamplerRelease(tracking->sampler);
        wgpuTextureViewRelease(tracking->textureView);
        wgpuTextureRelease(tracking->texture);
        ImPlatform_UntrackTexture(view);
    }
    else
    {
        // Fallback: just release the view
        wgpuTextureViewRelease(view);
    }
}

// ============================================================================
// Custom Vertex/Index Buffer Management API - WebGPU
// ============================================================================

// The queue applies a write at once, ahead of the commands being recorded: a buffer drawn in the frame being recorded
// is left to those draws and its handle gets another buffer, the previous content copied on the queue first when the
// update is partial. Destroyed Stream buffers are kept for the next Stream buffer of a close size, once the frame
// that drew them is over: buffers created and destroyed every frame create no WebGPU buffer.
struct ImPlatform_VertexBufferData_WebGPU
{
    WGPUBuffer buffer;
    uint64_t capacity;      // Of 'buffer', in bytes
    int drawn;              // The last frame a draw of it was recorded in
    ImPlatform_VertexBufferDesc desc;
    ImPlatform_VertexAttribute* attributes;
};

struct ImPlatform_IndexBufferData_WebGPU
{
    WGPUBuffer buffer;
    uint64_t capacity;
    int drawn;
    ImPlatform_IndexBufferDesc desc;
};

struct ImPlatform_StreamBuffer_WebGPU
{
    WGPUBuffer buffer;
    uint64_t capacity;
    bool index;
    int drawn;
    int frame;              // The frame it was destroyed in
};
static ImVector<ImPlatform_StreamBuffer_WebGPU> g_StreamBuffers;

// A buffer of 'size' bytes holding 'data' (NULL: left unwritten): for a Stream buffer, a destroyed one when one fits.
static WGPUBuffer ImPlatform_WGPU_NewBuffer(const void* data, uint64_t size, bool index, bool stream, uint64_t* capacity)
{
    if (!size || !g_GfxData.device || !g_GfxData.queue)
        return nullptr;
    const int frame = ImGui::GetFrameCount();
    // Queue writes take sizes that are multiples of 4: other sizes get a buffer of their own, written while mapped.
    for (int i = stream && (size & 3) == 0 ? g_StreamBuffers.Size - 1 : -1; i >= 0; i--)
    {
        const ImPlatform_StreamBuffer_WebGPU b = g_StreamBuffers[i];
        if (b.index == index && b.capacity >= size && b.capacity / 2 <= size && b.drawn != frame)
        {
            g_StreamBuffers.erase(g_StreamBuffers.Data + i);
            if (data)
                wgpuQueueWriteBuffer(g_GfxData.queue, b.buffer, 0, data, (size_t)size);
            *capacity = b.capacity;
            return b.buffer;
        }
        if (frame - b.frame > 240)      // Not taken for a while
        {
            wgpuBufferRelease(b.buffer);
            g_StreamBuffers.erase(g_StreamBuffers.Data + i);
        }
    }
    WGPUBufferDescriptor buf_desc = {};
    buf_desc.usage = (index ? WGPUBufferUsage_Index : WGPUBufferUsage_Vertex) | WGPUBufferUsage_CopyDst | WGPUBufferUsage_CopySrc;
    buf_desc.size = (size + 3) & ~(uint64_t)3;
    buf_desc.mappedAtCreation = data != nullptr;
    WGPUBuffer buffer = wgpuDeviceCreateBuffer(g_GfxData.device, &buf_desc);
    if (!buffer)
        return nullptr;
    if (data)
    {
        void* mapped = wgpuBufferGetMappedRange(buffer, 0, (size_t)buf_desc.size);
        if (mapped)
            memcpy(mapped, data, (size_t)size);
        wgpuBufferUnmap(buffer);
    }
    *capacity = buf_desc.size;
    return buffer;
}

static void ImPlatform_WGPU_ReleaseBuffer(WGPUBuffer buffer, uint64_t capacity, bool index, bool stream, int drawn)
{
    if (!buffer)
        return;
    if (stream)
    {
        const ImPlatform_StreamBuffer_WebGPU b = { buffer, capacity, index, drawn, ImGui::GetFrameCount() };
        g_StreamBuffers.push_back(b);
    }
    else
        wgpuBufferRelease(buffer);      // The commands that draw it keep it alive
}

static void ImPlatform_WGPU_ReleaseStreamBuffers()
{
    for (const ImPlatform_StreamBuffer_WebGPU& b : g_StreamBuffers)
        wgpuBufferRelease(b.buffer);
    g_StreamBuffers.clear();
}

// size: of the buffer's content.
static bool ImPlatform_WGPU_UpdateBuffer(WGPUBuffer* buffer, uint64_t* capacity, int* drawn, bool index, bool stream,
                                         const void* data, uint64_t at, uint64_t bytes, uint64_t size)
{
    if (!*buffer || !g_GfxData.queue || !g_GfxData.device)
        return false;
    if (*drawn == ImGui::GetFrameCount())
    {
        uint64_t next_capacity = 0;
        WGPUBuffer next = ImPlatform_WGPU_NewBuffer(nullptr, size, index, stream, &next_capacity);
        if (!next)
            return false;
        if (bytes != size)
        {
            // The rest of the content: copied on the queue now, as the write below is.
            WGPUCommandEncoderDescriptor enc_desc = {};
            WGPUCommandEncoder encoder = wgpuDeviceCreateCommandEncoder(g_GfxData.device, &enc_desc);
            wgpuCommandEncoderCopyBufferToBuffer(encoder, *buffer, 0, next, 0, *capacity < next_capacity ? *capacity : next_capacity);
            WGPUCommandBufferDescriptor cmd_desc = {};
            WGPUCommandBuffer cmd = wgpuCommandEncoderFinish(encoder, &cmd_desc);
            wgpuQueueSubmit(g_GfxData.queue, 1, &cmd);
            wgpuCommandBufferRelease(cmd);
            wgpuCommandEncoderRelease(encoder);
        }
        ImPlatform_WGPU_ReleaseBuffer(*buffer, *capacity, index, stream, *drawn);
        *buffer = next;
        *capacity = next_capacity;
        *drawn = 0;
    }
    wgpuQueueWriteBuffer(g_GfxData.queue, *buffer, at, data, (size_t)bytes);
    return true;
}

// Currently bound buffers (for DrawIndexed)
static ImPlatform_VertexBufferData_WebGPU* g_BoundVertexBuffer = nullptr;
static ImPlatform_IndexBufferData_WebGPU* g_BoundIndexBuffer = nullptr;

IMPLATFORM_API ImPlatform_VertexBuffer ImPlatform_CreateVertexBuffer(const void* vertex_data, const ImPlatform_VertexBufferDesc* desc)
{
    if (!desc || !vertex_data || !g_GfxData.device)
        return NULL;

    ImPlatform_VertexBufferData_WebGPU* vb = new ImPlatform_VertexBufferData_WebGPU();
    memset(vb, 0, sizeof(*vb));
    vb->desc = *desc;

    // Copy attribute array
    if (desc->attribute_count > 0 && desc->attributes)
    {
        vb->attributes = new ImPlatform_VertexAttribute[desc->attribute_count];
        memcpy(vb->attributes, desc->attributes, sizeof(ImPlatform_VertexAttribute) * desc->attribute_count);
        vb->desc.attributes = vb->attributes;
    }

    vb->buffer = ImPlatform_WGPU_NewBuffer(vertex_data, (uint64_t)desc->vertex_count * desc->vertex_stride, false,
                                           desc->usage == ImPlatform_BufferUsage_Stream, &vb->capacity);
    if (!vb->buffer)
    {
        delete[] vb->attributes;
        delete vb;
        return NULL;
    }

    return (ImPlatform_VertexBuffer)vb;
}

IMPLATFORM_API bool ImPlatform_UpdateVertexBuffer(ImPlatform_VertexBuffer vertex_buffer, const void* vertex_data, unsigned int offset, unsigned int vertex_count)
{
    if (!vertex_buffer || !vertex_data || !g_GfxData.queue)
        return false;

    ImPlatform_VertexBufferData_WebGPU* vb = (ImPlatform_VertexBufferData_WebGPU*)vertex_buffer;
    if ((uint64_t)offset + vertex_count > vb->desc.vertex_count)
        return false;
    const uint64_t stride = vb->desc.vertex_stride;
    return ImPlatform_WGPU_UpdateBuffer(&vb->buffer, &vb->capacity, &vb->drawn, false, vb->desc.usage == ImPlatform_BufferUsage_Stream,
                                        vertex_data, offset * stride, vertex_count * stride, vb->desc.vertex_count * stride);
}

IMPLATFORM_API void ImPlatform_DestroyVertexBuffer(ImPlatform_VertexBuffer vertex_buffer)
{
    if (!vertex_buffer)
        return;

    ImPlatform_VertexBufferData_WebGPU* vb = (ImPlatform_VertexBufferData_WebGPU*)vertex_buffer;
    if (g_BoundVertexBuffer == vb)
        g_BoundVertexBuffer = nullptr;
    ImPlatform_WGPU_ReleaseBuffer(vb->buffer, vb->capacity, false, vb->desc.usage == ImPlatform_BufferUsage_Stream, vb->drawn);
    delete[] vb->attributes;
    delete vb;
}

IMPLATFORM_API ImPlatform_IndexBuffer ImPlatform_CreateIndexBuffer(const void* index_data, const ImPlatform_IndexBufferDesc* desc)
{
    if (!desc || !index_data || !g_GfxData.device)
        return NULL;

    ImPlatform_IndexBufferData_WebGPU* ib = new ImPlatform_IndexBufferData_WebGPU();
    memset(ib, 0, sizeof(*ib));
    ib->desc = *desc;

    unsigned int index_size = (desc->format == ImPlatform_IndexFormat_UInt16) ? sizeof(uint16_t) : sizeof(uint32_t);
    ib->buffer = ImPlatform_WGPU_NewBuffer(index_data, (uint64_t)desc->index_count * index_size, true,
                                           desc->usage == ImPlatform_BufferUsage_Stream, &ib->capacity);
    if (!ib->buffer)
    {
        delete ib;
        return NULL;
    }

    return (ImPlatform_IndexBuffer)ib;
}

IMPLATFORM_API bool ImPlatform_UpdateIndexBuffer(ImPlatform_IndexBuffer index_buffer, const void* index_data, unsigned int offset, unsigned int index_count)
{
    if (!index_buffer || !index_data || !g_GfxData.queue)
        return false;

    ImPlatform_IndexBufferData_WebGPU* ib = (ImPlatform_IndexBufferData_WebGPU*)index_buffer;
    if ((uint64_t)offset + index_count > ib->desc.index_count)
        return false;
    const uint64_t index_size = (ib->desc.format == ImPlatform_IndexFormat_UInt16) ? sizeof(uint16_t) : sizeof(uint32_t);
    return ImPlatform_WGPU_UpdateBuffer(&ib->buffer, &ib->capacity, &ib->drawn, true, ib->desc.usage == ImPlatform_BufferUsage_Stream,
                                        index_data, offset * index_size, index_count * index_size, ib->desc.index_count * index_size);
}

IMPLATFORM_API void ImPlatform_DestroyIndexBuffer(ImPlatform_IndexBuffer index_buffer)
{
    if (!index_buffer)
        return;

    ImPlatform_IndexBufferData_WebGPU* ib = (ImPlatform_IndexBufferData_WebGPU*)index_buffer;
    if (g_BoundIndexBuffer == ib)
        g_BoundIndexBuffer = nullptr;
    ImPlatform_WGPU_ReleaseBuffer(ib->buffer, ib->capacity, true, ib->desc.usage == ImPlatform_BufferUsage_Stream, ib->drawn);
    delete ib;
}

IMPLATFORM_API void ImPlatform_BindVertexBuffer(ImPlatform_VertexBuffer vertex_buffer)
{
    g_BoundVertexBuffer = vertex_buffer ? (ImPlatform_VertexBufferData_WebGPU*)vertex_buffer : nullptr;
}

IMPLATFORM_API void ImPlatform_BindIndexBuffer(ImPlatform_IndexBuffer index_buffer)
{
    g_BoundIndexBuffer = index_buffer ? (ImPlatform_IndexBufferData_WebGPU*)index_buffer : nullptr;
}

IMPLATFORM_API void ImPlatform_BindBuffers(ImPlatform_VertexBuffer vertex_buffer, ImPlatform_IndexBuffer index_buffer)
{
    ImPlatform_BindVertexBuffer(vertex_buffer);
    ImPlatform_BindIndexBuffer(index_buffer);
}

// The layout comes from the vertex buffer's attributes at draw time (attribute i at shader location i).
IMPLATFORM_API bool ImPlatform_CreateVertexInputLayout(ImPlatform_VertexBuffer vertex_buffer, ImPlatform_ShaderProgram program)
{
    return vertex_buffer && program;
}

// Draws the bound buffers inside a draw callback with the program bound last there (ImPlatform_BeginCustomShader,
// ImPlatform_BeginCustomShader_Render), in its pipeline for the vertex buffer's layout. primitive_type: 0 triangles,
// 1 lines, 2 points.
IMPLATFORM_API void ImPlatform_DrawIndexed(unsigned int primitive_type, unsigned int index_count, unsigned int start_index)
{
    // WebGPU draw commands require a render pass encoder.
    // Get the current render pass from ImGui's render state (available during draw callbacks).
    ImGuiPlatformIO& platform_io = ImGui::GetPlatformIO();
    ImGui_ImplWGPU_RenderState* render_state = (ImGui_ImplWGPU_RenderState*)platform_io.Renderer_RenderState;
    ImPlatform_ShaderProgramData_WebGPU* program_data = g_BoundProgram;
    if (!render_state || !render_state->RenderPassEncoder || !program_data || !g_BoundVertexBuffer || primitive_type > 2)
        return;

    WGPURenderPassEncoder pass = render_state->RenderPassEncoder;
    WGPURenderPipeline pipeline = ImPlatform_WGPU_LayoutPipeline(program_data, &g_BoundVertexBuffer->desc, primitive_type);
    if (!pipeline)
        return;
    ImPlatform_WGPU_BindProgram(program_data, g_CurrentDrawData ? g_CurrentDrawData : ImGui::GetDrawData(), nullptr);     // t0: the program's slot 0 texture
    wgpuRenderPassEncoderSetPipeline(pass, pipeline);

    if (g_BoundVertexBuffer && g_BoundVertexBuffer->buffer)
    {
        g_BoundVertexBuffer->drawn = ImGui::GetFrameCount();
        size_t vb_size = (size_t)g_BoundVertexBuffer->desc.vertex_count * g_BoundVertexBuffer->desc.vertex_stride;
        wgpuRenderPassEncoderSetVertexBuffer(pass, 0, g_BoundVertexBuffer->buffer, 0, vb_size);
    }

    if (g_BoundIndexBuffer && g_BoundIndexBuffer->buffer)
    {
        WGPUIndexFormat fmt = (g_BoundIndexBuffer->desc.format == ImPlatform_IndexFormat_UInt16)
            ? WGPUIndexFormat_Uint16 : WGPUIndexFormat_Uint32;
        unsigned int index_size = (g_BoundIndexBuffer->desc.format == ImPlatform_IndexFormat_UInt16) ? 2 : 4;
        size_t ib_size = (size_t)g_BoundIndexBuffer->desc.index_count * index_size;
        g_BoundIndexBuffer->drawn = ImGui::GetFrameCount();
        wgpuRenderPassEncoderSetIndexBuffer(pass, g_BoundIndexBuffer->buffer, fmt, 0, ib_size);
        if (index_count == 0 && start_index < g_BoundIndexBuffer->desc.index_count)
            index_count = g_BoundIndexBuffer->desc.index_count - start_index;     // The rest of the buffer
        wgpuRenderPassEncoderDrawIndexed(pass, index_count, 1, start_index, 0, 0);
    }
}

// ============================================================================
// Custom Shader System API - WebGPU Implementation
// ============================================================================

// Shader data structures
struct ImPlatform_ShaderData_WebGPU
{
    WGPUShaderModule shaderModule;
    ImPlatform_ShaderStage stage;
    char* entryPoint;
    int vertexLocations[3]; // Vertex stage: shader locations of position, uv, color (-1: not an input)
    bool customLayout;      // Vertex stage: inputs other than ImDrawVert's (vertex buffers, by location)
    unsigned int textures3D; // Bit N: tN (binding 16 + N) is declared texture_3d
};

// A program's pipeline for a vertex buffer layout (ImPlatform_DrawIndexed)
struct ImPlatform_LayoutPipeline_WebGPU
{
    ImGuiID layout;
    unsigned int topology;
    WGPURenderPipeline pipeline;
};

struct ImPlatform_ShaderProgramData_WebGPU
{
    WGPUShaderModule vertexModule;
    WGPUShaderModule fragmentModule;
    WGPURenderPipeline renderPipeline;      // ImDrawVert; null for a program with its own vertex layout
    WGPUPipelineLayout pipelineLayout;
    int vertexLocations[3];
    ImPlatform_LayoutPipeline_WebGPU layoutPipelines[8];
    int layoutPipelineCount;
    unsigned int blend;                     // ImPlatform_BlendKey the pipelines are built with; 0: Dear ImGui's blending
    WGPUTextureView texture0;               // t0 of the direct draws (ImPlatform_SetShaderTexture slot 0)
    WGPUBindGroupLayout bindGroupLayout;
    WGPUBindGroup bindGroup;
    WGPUBuffer uniformBuffer;
    size_t uniformBufferCapacity; // Allocated size of uniformBuffer (aligned)
    void* uniformData;       // Custom uniforms (not including projection matrix)
    size_t uniformDataSize;
    bool uniformDataDirty;
    char* vertexEntryPoint;
    char* fragmentEntryPoint;
    WGPUTextureView textures[8];    // t1..t8 from ImPlatform_SetShaderTexture (null: the font atlas)
    // shortcut: a texture_3d slot must be set before drawing (the 2D font atlas cannot stand in for it); add a 1x1x1
    // fallback view if a shader ever leaves one unset.
    WGPUTextureView boundTexture;   // t0 of the last bind
    ImDrawData* boundDrawData;      // Draw data of the last bind
};

// Caching strategy:
//   Verified against imgui_impl_wgpu.h and the current webgpu.h headers
//   bundled with this project: no pipeline cache type, no binary archive
//   type, no serialization/deserialization entry points exist. Concretely:
//
//     (a) WGSL has no standardized binary representation -- the spec only
//         defines a textual source form, so there is nothing analogous to
//         SPIR-V or DXBC to persist at the shader-module level.
//     (b) The WebGPU spec currently has no pipeline cache extension. There
//         is no WGPUPipelineCache, no WGPUBinaryArchive, and no equivalent
//         of VK_EXT_pipeline_cache / MTLBinaryArchive / glProgramBinary.
//     (c) Browsers (Chrome's Dawn backend, Firefox's wgpu-core backend) may
//         cache compiled pipelines internally across page loads, but that
//         cache is opaque to the application -- there is no JS/C API to
//         opt in to it, inspect it, or persist it to application storage.
//     (d) wgpu-native and Dawn both expose native device handles that
//         *could* be bridged to VkPipelineCache on Vulkan-backed builds,
//         but that escape hatch is backend-specific and not part of the
//         portable ImPlatform WebGPU path.
//
//   Consequence: the `cache_key` and `compile_flags` fields of
//   ImPlatform_ShaderDesc are silently ignored on this backend. When (and
//   if) a standardized WGPUPipelineCache ever lands, wire it up here the
//   same way ImPlatform_gfx_vulkan.cpp wires VkPipelineCache: create one at
//   device-create, pass it into every wgpuDeviceCreateRenderPipeline call,
//   serialize it back on cleanup. Until then, this is a documented no-op.

// Records the @location(N) inputs of [b, e) by type, like the other backends: vec4 = color, first vec2 = position,
// second vec2 = uv.
// 'custom' is set by an input ImDrawVert does not have (a second vec4, a third vec2, any other type).
static void ImPlatform_WGPU_ScanLocations(const char* b, const char* e, int locs[3], int* vec2_count, bool* custom)
{
    for (const char* p = strstr(b, "@location("); p && p < e; p = strstr(p, "@location("))
    {
        p += 10;
        const int loc = atoi(p);
        const char* colon = strchr(p, ':');
        if (!colon || colon >= e)
            return;
        const char* type = colon + 1;
        while (*type == ' ' || *type == '\t')
            type++;
        if (strncmp(type, "vec4", 4) == 0 && locs[2] < 0)
            locs[2] = loc;
        else if (strncmp(type, "vec2", 4) == 0 && *vec2_count < 2)
            locs[(*vec2_count)++] = loc;
        else
            *custom = true;
        p = colon;
    }
}

// Texture slots t0..t8 (bindings 16..24) a WGSL module declares as texture_3d, as bits: the bind group layout must
// give their view dimension. Scans "@binding(N) ... ;" declarations (no reflection in WebGPU).
static unsigned int ImPlatform_WGPU_FindTextures3D(const char* src)
{
    unsigned int bits = 0;
    for (const char* p = src ? strstr(src, "@binding(") : NULL; p; p = strstr(p + 1, "@binding("))
    {
        const int binding = atoi(p + 9);
        const char* end = strchr(p, ';');
        const char* t3d = strstr(p, "texture_3d");
        if (binding >= 16 && binding <= 24 && end && t3d && t3d < end)
            bits |= 1u << (binding - 16);
    }
    return bits;
}

// Shader locations of ImDrawVert's position, uv and color for the vertex entry point of a WGSL module. WebGPU has no
// reflection, so the text is scanned: the entry's parameters and the structs they are typed with (Slang's output).
// Falls back to 0, 1, 2 when nothing is found.
static void ImPlatform_WGPU_FindVertexLocations(const char* src, const char* entry, int locs[3], bool* custom)
{
    locs[0] = locs[1] = locs[2] = -1;
    int vec2_count = 0;
    const size_t entry_len = strlen(entry);
    for (const char* fn = strstr(src, "fn "); fn; fn = strstr(fn + 3, "fn "))
    {
        const char* name = fn + 3;
        while (*name == ' ')
            name++;
        const char* open = name + entry_len;
        while (*open == ' ')
            open++;
        if (strncmp(name, entry, entry_len) != 0 || *open != '(')
            continue;
        const char* close = open + 1;
        for (int depth = 1; *close && depth; close++)
            depth += *close == '(' ? 1 : *close == ')' ? -1 : 0;
        ImPlatform_WGPU_ScanLocations(open, close, locs, &vec2_count, custom);
        // Struct-typed parameters: "name : Type"
        for (const char* colon = strchr(open, ':'); colon && colon < close; colon = strchr(colon + 1, ':'))
        {
            const char* type = colon + 1;
            while (*type == ' ')
                type++;
            size_t type_len = 0;
            while (type[type_len] == '_' || isalnum((unsigned char)type[type_len]))
                type_len++;
            for (const char* s = strstr(src, "struct "); s && type_len; s = strstr(s + 7, "struct "))
            {
                const char* sname = s + 7;
                while (*sname == ' ')
                    sname++;
                if (strncmp(sname, type, type_len) != 0 || (sname[type_len] != ' ' && sname[type_len] != '\n' && sname[type_len] != '\r' && sname[type_len] != '{'))
                    continue;
                const char* body = strchr(sname, '{');
                const char* end = body ? strchr(body, '}') : nullptr;
                if (end)
                    ImPlatform_WGPU_ScanLocations(body, end, locs, &vec2_count, custom);
                break;
            }
        }
        break;
    }
    if (locs[0] < 0 && locs[1] < 0 && locs[2] < 0)
    {
        locs[0] = 0;
        locs[1] = 1;
        locs[2] = 2;
    }
}

IMPLATFORM_API ImPlatform_Shader ImPlatform_CreateShader(const ImPlatform_ShaderDesc* desc)
{
    if (!desc || !desc->source_code || !g_GfxData.device)
        return NULL;

    // Create WGSL shader module
    WGPUShaderSourceWGSL wgsl_desc = {};
    wgsl_desc.chain.sType = WGPUSType_ShaderSourceWGSL;
    wgsl_desc.code = WGPU_STR(desc->source_code);

    WGPUShaderModuleDescriptor module_desc = {};
    module_desc.nextInChain = (WGPUChainedStruct*)&wgsl_desc;
    module_desc.label = WGPU_STR("ImPlatform Custom Shader");

    WGPUShaderModule shader_module = wgpuDeviceCreateShaderModule(g_GfxData.device, &module_desc);
    if (!shader_module)
        return NULL;

    ImPlatform_ShaderData_WebGPU* shader_data = new ImPlatform_ShaderData_WebGPU();
    shader_data->shaderModule = shader_module;
    shader_data->stage = desc->stage;

    const char* entry = desc->entry_point ? desc->entry_point : "main";
    shader_data->entryPoint = (char*)malloc(strlen(entry) + 1);
    strcpy(shader_data->entryPoint, entry);
    ImPlatform_WGPU_FindVertexLocations(desc->source_code, entry, shader_data->vertexLocations, &shader_data->customLayout);
    shader_data->textures3D = ImPlatform_WGPU_FindTextures3D(desc->source_code);

    return shader_data;
}

IMPLATFORM_API void ImPlatform_DestroyShader(ImPlatform_Shader shader)
{
    if (!shader)
        return;

    ImPlatform_ShaderData_WebGPU* shader_data = (ImPlatform_ShaderData_WebGPU*)shader;

    if (shader_data->shaderModule)
        wgpuShaderModuleRelease(shader_data->shaderModule);
    if (shader_data->entryPoint)
        free(shader_data->entryPoint);

    delete shader_data;
}

// A program's pipeline: ImDrawVert at the locations its vertex shader declares, or with 'vertices' a vertex buffer whose
// attribute i feeds location i (Slang numbers the inputs in declaration order), as 'topology' (ImPlatform_DrawIndexed's
// primitive type). The program's blending (Dear ImGui's when none is set), into the surface's format.
static WGPURenderPipeline ImPlatform_WGPU_CreatePipeline(ImPlatform_ShaderProgramData_WebGPU* program_data, const ImPlatform_VertexBufferDesc* vertices,
                                                         unsigned int topology)
{
    WGPUVertexAttribute vertex_attributes[16] = {};
    size_t attribute_count = 0;
    if (vertices)
    {
        for (unsigned int i = 0; i < vertices->attribute_count && i < 16; i++)
        {
            WGPUVertexFormat f = WGPUVertexFormat_Float32x4;
            switch (vertices->attributes[i].format)
            {
            case ImPlatform_VertexFormat_Float:   f = WGPUVertexFormat_Float32; break;
            case ImPlatform_VertexFormat_Float2:  f = WGPUVertexFormat_Float32x2; break;
            case ImPlatform_VertexFormat_Float3:  f = WGPUVertexFormat_Float32x3; break;
            case ImPlatform_VertexFormat_UByte4:  f = WGPUVertexFormat_Uint8x4; break;
            case ImPlatform_VertexFormat_UByte4N: f = WGPUVertexFormat_Unorm8x4; break;
            default: break;
            }
            vertex_attributes[attribute_count].format = f;
            vertex_attributes[attribute_count].offset = vertices->attributes[i].offset;
            vertex_attributes[attribute_count].shaderLocation = i;
            attribute_count++;
        }
    }
    else
    {
        // ImDrawVert's position, uv and color, at the locations the vertex shader declares
        const WGPUVertexFormat formats[3] = { WGPUVertexFormat_Float32x2, WGPUVertexFormat_Float32x2, WGPUVertexFormat_Unorm8x4 };
        const uint64_t offsets[3] = { offsetof(ImDrawVert, pos), offsetof(ImDrawVert, uv), offsetof(ImDrawVert, col) };
        for (int i = 0; i < 3; i++)
        {
            if (program_data->vertexLocations[i] < 0)
                continue;
            vertex_attributes[attribute_count].format = formats[i];
            vertex_attributes[attribute_count].offset = offsets[i];
            vertex_attributes[attribute_count].shaderLocation = (uint32_t)program_data->vertexLocations[i];
            attribute_count++;
        }
    }

    WGPUVertexBufferLayout vertex_buffer_layout = {};
    vertex_buffer_layout.arrayStride = vertices ? vertices->vertex_stride : sizeof(ImDrawVert);
    vertex_buffer_layout.stepMode = WGPUVertexStepMode_Vertex;
    vertex_buffer_layout.attributeCount = attribute_count;
    vertex_buffer_layout.attributes = vertex_attributes;

    WGPUVertexState vertex_state = {};
    vertex_state.module = program_data->vertexModule;
    vertex_state.entryPoint = WGPU_STR(program_data->vertexEntryPoint);
    vertex_state.bufferCount = 1;
    vertex_state.buffers = &vertex_buffer_layout;

    static const WGPUBlendFactor blend_factors[] = { WGPUBlendFactor_Zero, WGPUBlendFactor_One, WGPUBlendFactor_Src, WGPUBlendFactor_OneMinusSrc,
                                                     WGPUBlendFactor_SrcAlpha, WGPUBlendFactor_OneMinusSrcAlpha, WGPUBlendFactor_Dst,
                                                     WGPUBlendFactor_OneMinusDst, WGPUBlendFactor_DstAlpha, WGPUBlendFactor_OneMinusDstAlpha };
    static const WGPUBlendOperation blend_ops[] = { WGPUBlendOperation_Add, WGPUBlendOperation_Subtract, WGPUBlendOperation_ReverseSubtract,
                                                    WGPUBlendOperation_Min, WGPUBlendOperation_Max };
    const ImPlatform_BlendDesc blend = ImPlatform_BlendFromKey(program_data->blend);
    WGPUBlendState blend_state = {};
    blend_state.color.operation = blend_ops[blend.op_color];
    blend_state.color.srcFactor = blend_factors[blend.src_color];
    blend_state.color.dstFactor = blend_factors[blend.dst_color];
    blend_state.alpha.operation = blend_ops[blend.op_alpha];
    blend_state.alpha.srcFactor = blend_factors[blend.src_alpha];
    blend_state.alpha.dstFactor = blend_factors[blend.dst_alpha];
    // WebGPU requires the factors of min and max, which do not use them, to be One.
    if (blend.op_color >= ImPlatform_BlendOp_Min)
        blend_state.color.srcFactor = blend_state.color.dstFactor = WGPUBlendFactor_One;
    if (blend.op_alpha >= ImPlatform_BlendOp_Min)
        blend_state.alpha.srcFactor = blend_state.alpha.dstFactor = WGPUBlendFactor_One;

    WGPUColorTargetState color_target = {};
    color_target.format = g_GfxData.swapChainFormat;
    color_target.blend = blend.enable ? &blend_state : NULL;
    color_target.writeMask = WGPUColorWriteMask_All;

    WGPUFragmentState fragment_state = {};
    fragment_state.module = program_data->fragmentModule;
    fragment_state.entryPoint = WGPU_STR(program_data->fragmentEntryPoint);
    fragment_state.targetCount = 1;
    fragment_state.targets = &color_target;

    const WGPUPrimitiveTopology topologies[3] = { WGPUPrimitiveTopology_TriangleList, WGPUPrimitiveTopology_LineList, WGPUPrimitiveTopology_PointList };
    WGPURenderPipelineDescriptor pipeline_desc = {};
    pipeline_desc.layout = program_data->pipelineLayout;
    pipeline_desc.vertex = vertex_state;
    pipeline_desc.fragment = &fragment_state;
    pipeline_desc.primitive.topology = topologies[topology < 3 ? topology : 0];
    pipeline_desc.primitive.cullMode = WGPUCullMode_None;
    pipeline_desc.multisample.count = 1;
    pipeline_desc.multisample.mask = 0xFFFFFFFF;
    return wgpuDeviceCreateRenderPipeline(g_GfxData.device, &pipeline_desc);
}

IMPLATFORM_API ImPlatform_ShaderProgram ImPlatform_CreateShaderProgram(ImPlatform_Shader vertex_shader, ImPlatform_Shader fragment_shader)
{
    if (!vertex_shader || !fragment_shader || !g_GfxData.device)
        return NULL;

    ImPlatform_ShaderData_WebGPU* vs_data = (ImPlatform_ShaderData_WebGPU*)vertex_shader;
    ImPlatform_ShaderData_WebGPU* fs_data = (ImPlatform_ShaderData_WebGPU*)fragment_shader;

    // Bind group 0, the HLSL registers with compile_shaders' GL shifts (slangc -target wgsl):
    // binding 0: b0 (projection matrix), binding 1: b1 (parameters), binding 16: t0 (the draw's texture), binding 32: s0,
    // bindings 17..24: t1..t8 (ImPlatform_SetShaderTexture)
    const WGPUShaderStage visibility = WGPUShaderStage_Vertex | WGPUShaderStage_Fragment;
    WGPUBindGroupLayoutEntry bg_layout_entries[4 + 8] = {};

    bg_layout_entries[0].binding = 0;
    bg_layout_entries[0].visibility = visibility;
    bg_layout_entries[0].buffer.type = WGPUBufferBindingType_Uniform;

    bg_layout_entries[1].binding = 1;
    bg_layout_entries[1].visibility = visibility;
    bg_layout_entries[1].buffer.type = WGPUBufferBindingType_Uniform;

    bg_layout_entries[2].binding = 16;
    bg_layout_entries[2].visibility = visibility;
    bg_layout_entries[2].texture.sampleType = WGPUTextureSampleType_Float;
    bg_layout_entries[2].texture.viewDimension = WGPUTextureViewDimension_2D;

    bg_layout_entries[3].binding = 32;
    bg_layout_entries[3].visibility = visibility;
    bg_layout_entries[3].sampler.type = WGPUSamplerBindingType_Filtering;

    const unsigned int textures3D = vs_data->textures3D | fs_data->textures3D;
    for (int i = 0; i < 8; i++)
    {
        bg_layout_entries[4 + i] = bg_layout_entries[2];
        bg_layout_entries[4 + i].binding = 17 + i;
        if (textures3D & (1u << (i + 1)))
            bg_layout_entries[4 + i].texture.viewDimension = WGPUTextureViewDimension_3D;
    }

    WGPUBindGroupLayoutDescriptor bg_layout_desc = {};
    bg_layout_desc.entryCount = 4 + 8;
    bg_layout_desc.entries = bg_layout_entries;

    WGPUBindGroupLayout bind_group_layout = wgpuDeviceCreateBindGroupLayout(g_GfxData.device, &bg_layout_desc);
    if (!bind_group_layout)
        return NULL;

    // Create pipeline layout
    WGPUPipelineLayoutDescriptor pipeline_layout_desc = {};
    pipeline_layout_desc.bindGroupLayoutCount = 1;
    pipeline_layout_desc.bindGroupLayouts = &bind_group_layout;

    WGPUPipelineLayout pipeline_layout = wgpuDeviceCreatePipelineLayout(g_GfxData.device, &pipeline_layout_desc);
    if (!pipeline_layout)
    {
        wgpuBindGroupLayoutRelease(bind_group_layout);
        return NULL;
    }

    ImPlatform_ShaderProgramData_WebGPU* program_data = new ImPlatform_ShaderProgramData_WebGPU();
    memset(program_data, 0, sizeof(*program_data));
    program_data->vertexModule = vs_data->shaderModule;
    program_data->fragmentModule = fs_data->shaderModule;
    program_data->bindGroupLayout = bind_group_layout;
    program_data->pipelineLayout = pipeline_layout;
    memcpy(program_data->vertexLocations, vs_data->vertexLocations, sizeof(program_data->vertexLocations));
    program_data->vertexEntryPoint = (char*)malloc(strlen(vs_data->entryPoint) + 1);
    strcpy(program_data->vertexEntryPoint, vs_data->entryPoint);
    program_data->fragmentEntryPoint = (char*)malloc(strlen(fs_data->entryPoint) + 1);
    strcpy(program_data->fragmentEntryPoint, fs_data->entryPoint);

    // A program whose vertex inputs are not ImDrawVert's draws vertex buffers only (ImPlatform_DrawIndexed)
    if (!vs_data->customLayout && !(program_data->renderPipeline = ImPlatform_WGPU_CreatePipeline(program_data, NULL, 0)))
    {
        ImPlatform_DestroyShaderProgram(program_data);
        return NULL;
    }
    return program_data;
}

// Blending is part of the pipelines: the one for Dear ImGui's vertex layout is built again here, those of the vertex
// buffer layouts at their next draw. A pass keeps the pipelines it was given, so the earlier ones can be released.
IMPLATFORM_API bool ImPlatform_SetShaderProgramBlend(ImPlatform_ShaderProgram program, const ImPlatform_BlendDesc* blend)
{
    ImPlatform_ShaderProgramData_WebGPU* program_data = (ImPlatform_ShaderProgramData_WebGPU*)program;
    unsigned int key = 0;
    if (!program_data || !g_GfxData.device || !ImPlatform_BlendKey(blend, &key))
        return false;
    if (key == program_data->blend)
        return true;
    const unsigned int previous = program_data->blend;
    program_data->blend = key;
    if (program_data->renderPipeline)
    {
        WGPURenderPipeline pipeline = ImPlatform_WGPU_CreatePipeline(program_data, NULL, 0);
        if (!pipeline)
        {
            program_data->blend = previous;
            return false;
        }
        wgpuRenderPipelineRelease(program_data->renderPipeline);
        program_data->renderPipeline = pipeline;
    }
    for (int i = 0; i < program_data->layoutPipelineCount; i++)
        if (program_data->layoutPipelines[i].pipeline)
            wgpuRenderPipelineRelease(program_data->layoutPipelines[i].pipeline);
    program_data->layoutPipelineCount = 0;
    return true;
}

IMPLATFORM_API void ImPlatform_DestroyShaderProgram(ImPlatform_ShaderProgram program)
{
    if (!program)
        return;

    ImPlatform_ShaderProgramData_WebGPU* program_data = (ImPlatform_ShaderProgramData_WebGPU*)program;
    if (g_BoundProgram == program_data)
        g_BoundProgram = nullptr;

    if (program_data->bindGroup) wgpuBindGroupRelease(program_data->bindGroup);
    if (program_data->uniformBuffer) wgpuBufferRelease(program_data->uniformBuffer);
    if (program_data->bindGroupLayout) wgpuBindGroupLayoutRelease(program_data->bindGroupLayout);
    if (program_data->renderPipeline) wgpuRenderPipelineRelease(program_data->renderPipeline);
    for (int i = 0; i < program_data->layoutPipelineCount; i++)
        if (program_data->layoutPipelines[i].pipeline) wgpuRenderPipelineRelease(program_data->layoutPipelines[i].pipeline);
    if (program_data->pipelineLayout) wgpuPipelineLayoutRelease(program_data->pipelineLayout);
    if (program_data->uniformData) free(program_data->uniformData);
    if (program_data->vertexEntryPoint) free(program_data->vertexEntryPoint);
    if (program_data->fragmentEntryPoint) free(program_data->fragmentEntryPoint);

    delete program_data;
}

IMPLATFORM_API void ImPlatform_UseShaderProgram(ImPlatform_ShaderProgram program)
{
    // WebGPU doesn't have a global "use program" concept
    // Shaders are bound per render pass via callbacks
    (void)program;
}

IMPLATFORM_API bool ImPlatform_SetShaderUniform(ImPlatform_ShaderProgram program, const char* /*name*/, const void* data, unsigned int size)
{
    if (!program || !data || size == 0)
        return false;

    ImPlatform_ShaderProgramData_WebGPU* program_data = (ImPlatform_ShaderProgramData_WebGPU*)program;

    if (!program_data->uniformData || program_data->uniformDataSize != size)
    {
        if (program_data->uniformData)
            free(program_data->uniformData);
        program_data->uniformData = malloc(size);
        if (!program_data->uniformData)
            return false;
        program_data->uniformDataSize = size;
    }

    memcpy(program_data->uniformData, data, size);
    program_data->uniformDataDirty = true;
    return true;
}

IMPLATFORM_API bool ImPlatform_SetShaderTexture(ImPlatform_ShaderProgram program, const char* name, unsigned int slot, ImTextureID texture)
{
    // Register t<slot> (binding 16 + slot); the program keeps it for its later binds, a null texture restores the font
    // atlas. Slot 0 serves the direct draws (ImPlatform_DrawIndexed; Dear ImGui's draws bind their own t0). The texture
    // view must stay alive while it is set.
    (void)name;
    if (!program || slot > 8)
        return false;
    ImPlatform_ShaderProgramData_WebGPU* program_data = (ImPlatform_ShaderProgramData_WebGPU*)program;
    WGPUTextureView view = (WGPUTextureView)(void*)(intptr_t)texture;
    (slot == 0 ? program_data->texture0 : program_data->textures[slot - 1]) = view;

    // Inside a draw callback with this program bound: rebind now, as the Direct3D backends do
    ImGui_ImplWGPU_RenderState* render_state = (ImGui_ImplWGPU_RenderState*)ImGui::GetPlatformIO().Renderer_RenderState;
    if (render_state && render_state->RenderPassEncoder && g_BoundProgram == program_data)
        ImPlatform_WGPU_BindProgram(program_data, program_data->boundDrawData, slot == 0 ? view : program_data->boundTexture);
    return true;
}

IMPLATFORM_API void ImPlatform_BeginUniformBlock(ImPlatform_ShaderProgram program)
{
    if (!program)
        return;

    g_CurrentUniformBlockProgram = program;

    if (g_UniformBlockData)
    {
        free(g_UniformBlockData);
        g_UniformBlockData = nullptr;
        g_UniformBlockSize = 0;
    }
}

IMPLATFORM_API bool ImPlatform_SetUniform(const char* /*name*/, const void* data, unsigned int size)
{
    if (!g_CurrentUniformBlockProgram || !data || size == 0)
        return false;

    size_t new_size = g_UniformBlockSize + size;
    void* new_data = realloc(g_UniformBlockData, new_size);
    if (!new_data)
        return false;

    g_UniformBlockData = new_data;
    memcpy((char*)g_UniformBlockData + g_UniformBlockSize, data, size);
    g_UniformBlockSize = new_size;

    return true;
}

IMPLATFORM_API void ImPlatform_EndUniformBlock(ImPlatform_ShaderProgram program)
{
    if (!program || program != g_CurrentUniformBlockProgram)
        return;

    if (g_UniformBlockData && g_UniformBlockSize > 0)
    {
        ImPlatform_ShaderProgramData_WebGPU* program_data = (ImPlatform_ShaderProgramData_WebGPU*)program;

        // Store custom uniform data for later use in the render callback
        // The projection matrix will be prepended in the callback
        if (!program_data->uniformData || program_data->uniformDataSize != g_UniformBlockSize)
        {
            if (program_data->uniformData)
                free(program_data->uniformData);
            program_data->uniformData = malloc(g_UniformBlockSize);
            program_data->uniformDataSize = g_UniformBlockSize;
        }

        if (program_data->uniformData)
        {
            memcpy(program_data->uniformData, g_UniformBlockData, g_UniformBlockSize);
            program_data->uniformDataDirty = true;
        }

        free(g_UniformBlockData);
        g_UniformBlockData = nullptr;
        g_UniformBlockSize = 0;
    }

    g_CurrentUniformBlockProgram = nullptr;
}

// ============================================================================
// Custom Shader DrawList Integration
// ============================================================================

// Uploads b0 (projection) and b1 (parameters), builds bind group 0 with the given texture and binds the program.
static void ImPlatform_WGPU_BindProgram(ImPlatform_ShaderProgramData_WebGPU* program_data, ImDrawData* draw_data, WGPUTextureView texture)
{
    ImGui_ImplWGPU_RenderState* render_state = (ImGui_ImplWGPU_RenderState*)ImGui::GetPlatformIO().Renderer_RenderState;
    if (!render_state || !render_state->RenderPassEncoder || !draw_data)
        return;
    WGPURenderPassEncoder pass = render_state->RenderPassEncoder;

    const float L = draw_data->DisplayPos.x;
    const float R = draw_data->DisplayPos.x + draw_data->DisplaySize.x;
    const float T = draw_data->DisplayPos.y;
    const float B = draw_data->DisplayPos.y + draw_data->DisplaySize.y;
    const float mvp[4][4] =
    {
        { 2.0f / (R - L),     0.0f,              0.0f, 0.0f },
        { 0.0f,               2.0f / (T - B),    0.0f, 0.0f },
        { 0.0f,               0.0f,              0.5f, 0.0f },
        { (R + L) / (L - R),  (T + B) / (B - T), 0.5f, 1.0f },
    };

    // b0 at offset 0, b1 at 256 (minUniformBufferOffsetAlignment); b1 is at least 256 bytes so a shader that reads it
    // before any parameter is set still binds. Parameters belong to the program as on the other backends (the last
    // values set before rendering), and queue writes are ordered with submissions, so one buffer per program suffices.
    // b1: the constants of ImPlatform_PushShaderConstants while pushed, else the program's parameters
    const void* custom_data = g_PushedConstantsActive ? (const void*)g_PushedConstants.Data : program_data->uniformData;
    const size_t custom_size = g_PushedConstantsActive ? (size_t)g_PushedConstants.Size : program_data->uniformData ? program_data->uniformDataSize : 0;
    const size_t required_capacity = 256 + (custom_size > 256 ? (custom_size + 255) & ~(size_t)255 : 256);
    if (!program_data->uniformBuffer || program_data->uniformBufferCapacity < required_capacity)
    {
        if (program_data->uniformBuffer)
            wgpuBufferRelease(program_data->uniformBuffer);
        WGPUBufferDescriptor buf_desc = {};
        buf_desc.usage = WGPUBufferUsage_Uniform | WGPUBufferUsage_CopyDst;
        buf_desc.size = required_capacity;
        program_data->uniformBuffer = wgpuDeviceCreateBuffer(g_GfxData.device, &buf_desc);
        program_data->uniformBufferCapacity = program_data->uniformBuffer ? required_capacity : 0;
    }
    if (!program_data->uniformBuffer)
        return;
    wgpuQueueWriteBuffer(g_GfxData.queue, program_data->uniformBuffer, 0, mvp, sizeof(mvp));
    if (custom_size > 0)
        wgpuQueueWriteBuffer(g_GfxData.queue, program_data->uniformBuffer, 256, custom_data, custom_size);
    if (!g_DefaultSampler)
    {
        WGPUSamplerDescriptor sampler_desc = {};
        sampler_desc.addressModeU = WGPUAddressMode_ClampToEdge;
        sampler_desc.addressModeV = WGPUAddressMode_ClampToEdge;
        sampler_desc.addressModeW = WGPUAddressMode_ClampToEdge;
        sampler_desc.magFilter = WGPUFilterMode_Linear;
        sampler_desc.minFilter = WGPUFilterMode_Linear;
        sampler_desc.mipmapFilter = WGPUMipmapFilterMode_Linear;
        sampler_desc.maxAnisotropy = 1;
        g_DefaultSampler = wgpuDeviceCreateSampler(g_GfxData.device, &sampler_desc);
    }

    program_data->boundTexture = texture;
    program_data->boundDrawData = draw_data;
    const WGPUTextureView font_atlas = (WGPUTextureView)(void*)(intptr_t)ImGui::GetIO().Fonts->TexRef.GetTexID();
    if (!texture)
        texture = program_data->texture0 ? program_data->texture0 : font_atlas;

    WGPUBindGroupEntry bg_entries[4 + 8] = {};
    bg_entries[0].binding = 0;
    bg_entries[0].buffer = program_data->uniformBuffer;
    bg_entries[0].size = sizeof(mvp);
    bg_entries[1].binding = 1;
    bg_entries[1].buffer = program_data->uniformBuffer;
    bg_entries[1].offset = 256;
    bg_entries[1].size = program_data->uniformBufferCapacity - 256;
    bg_entries[2].binding = 16;
    bg_entries[2].textureView = texture;
    bg_entries[3].binding = 32;
    bg_entries[3].sampler = g_DefaultSampler;
    for (int i = 0; i < 8; i++)
    {
        bg_entries[4 + i].binding = 17 + i;
        bg_entries[4 + i].textureView = program_data->textures[i] ? program_data->textures[i] : font_atlas;
    }

    WGPUBindGroupDescriptor bg_desc = {};
    bg_desc.layout = program_data->bindGroupLayout;
    bg_desc.entryCount = 4 + 8;
    bg_desc.entries = bg_entries;

    if (program_data->bindGroup)
        wgpuBindGroupRelease(program_data->bindGroup);
    program_data->bindGroup = wgpuDeviceCreateBindGroup(g_GfxData.device, &bg_desc);
    if (!program_data->bindGroup)
        return;

    // ImGui rebinds only group 1 (its texture) per draw, so group 0 stays this program's until the callback ends. A
    // program with its own vertex layout gets its pipeline from ImPlatform_DrawIndexed.
    if (program_data->renderPipeline)
        wgpuRenderPassEncoderSetPipeline(pass, program_data->renderPipeline);
    wgpuRenderPassEncoderSetBindGroup(pass, 0, program_data->bindGroup, 0, nullptr);
    g_BoundProgram = program_data;
}

// ImDrawCallback handler to activate a custom shader during rendering
static void ImPlatform_SetCustomShader(const ImDrawList* parent_list, const ImDrawCmd* cmd)
{
    ImPlatform_ShaderProgramData_WebGPU* program_data = (ImPlatform_ShaderProgramData_WebGPU*)cmd->UserCallbackData;
    if (!program_data)
        return;

    ImDrawData* draw_data = g_CurrentDrawData;
    if (!draw_data)
    {
        ImGuiPlatformIO& pio = ImGui::GetPlatformIO();
        for (int i = 0; i < pio.Viewports.Size && !draw_data; i++)
        {
            ImDrawData* viewport_data = pio.Viewports[i]->DrawData;
            if (viewport_data && viewport_data->CmdLists.contains((ImDrawList*)parent_list))
                draw_data = viewport_data;
        }
    }

    // t0 is the texture of the next draw
    WGPUTextureView texture = nullptr;
    for (const ImDrawCmd* next = cmd + 1; next < parent_list->CmdBuffer.Data + parent_list->CmdBuffer.Size; next++)
        if (!next->UserCallback)
        {
            texture = (WGPUTextureView)(void*)(intptr_t)next->GetTexID();
            break;
        }
    ImPlatform_WGPU_BindProgram(program_data, draw_data, texture);
}

// Activate a custom shader immediately (for use inside draw callbacks); t0 is the font atlas.
IMPLATFORM_API void ImPlatform_BeginCustomShader_Render(ImPlatform_ShaderProgram program)
{
    if (!program)
        return;
    ImDrawData* draw_data = g_CurrentDrawData ? g_CurrentDrawData : ImGui::GetDrawData();
    ImPlatform_WGPU_BindProgram((ImPlatform_ShaderProgramData_WebGPU*)program, draw_data, nullptr);
}

IMPLATFORM_API void ImPlatform_BeginCustomShader(ImDrawList* draw, ImPlatform_ShaderProgram shader)
{
    if (!draw || !shader)
        return;

    ImPlatform_ScissorBeforeCallbacks(draw);
    draw->AddCallback(&ImPlatform_SetCustomShader, shader);
}

IMPLATFORM_API void ImPlatform_EndCustomShader(ImDrawList* draw)
{
    if (!draw)
        return;

    draw->AddCallback([](const ImDrawList*, const ImDrawCmd*) { g_BoundProgram = nullptr; }, NULL);
    draw->AddCallback(ImGui::GetPlatformIO().DrawCallback_ResetRenderState, NULL);
    ImPlatform_ScopesReapply(draw);     // The reset ended the sampler and premultiplied alpha scopes open here
}

// b1 for the draws that follow in this draw callback, and for Dear ImGui's draws after it until a program is bound again.
// shortcut: b1 lives in the program's one uniform buffer (see ImPlatform_WGPU_BindProgram), so every draw of the program in
// the frame reads the constants written last; give each push its own buffer range when draws need different ones.
IMPLATFORM_API void* ImPlatform_PushShaderConstants(const void* data, unsigned int size)
{
    if (!data || size == 0)
        return nullptr;
    g_PushedConstants.resize((int)size);
    memcpy(g_PushedConstants.Data, data, size);
    g_PushedConstantsActive = true;
    ImGui_ImplWGPU_RenderState* render_state = (ImGui_ImplWGPU_RenderState*)ImGui::GetPlatformIO().Renderer_RenderState;
    if (render_state && render_state->RenderPassEncoder && g_BoundProgram)
        ImPlatform_WGPU_BindProgram(g_BoundProgram, g_BoundProgram->boundDrawData, g_BoundProgram->boundTexture);
    return &g_PushedConstants;
}

IMPLATFORM_API void ImPlatform_PopShaderConstants(void* handle)
{
    if (handle == &g_PushedConstants)
        g_PushedConstantsActive = false;
}

// The program's pipeline for a vertex buffer layout and primitive type, created on first use (a few per program).
static WGPURenderPipeline ImPlatform_WGPU_LayoutPipeline(ImPlatform_ShaderProgramData_WebGPU* program_data, const ImPlatform_VertexBufferDesc* vertices,
                                                         unsigned int topology)
{
    // FNV-1a of the stride and each attribute's format and offset
    ImGuiID layout = (2166136261u ^ vertices->vertex_stride) * 16777619u;
    for (unsigned int i = 0; i < vertices->attribute_count; i++)
        layout = (((layout ^ (ImGuiID)vertices->attributes[i].format) * 16777619u) ^ vertices->attributes[i].offset) * 16777619u;
    for (int i = 0; i < program_data->layoutPipelineCount; i++)
        if (program_data->layoutPipelines[i].layout == layout && program_data->layoutPipelines[i].topology == topology)
            return program_data->layoutPipelines[i].pipeline;
    if (program_data->layoutPipelineCount == IM_COUNTOF(program_data->layoutPipelines))
        return nullptr;
    WGPURenderPipeline pipeline = ImPlatform_WGPU_CreatePipeline(program_data, vertices, topology);
    if (pipeline)
        program_data->layoutPipelines[program_data->layoutPipelineCount++] = { layout, topology, pipeline };
    return pipeline;
}

// ============================================================================
// Sampler Override API - WebGPU
// ============================================================================
// Uses the standard DrawCallback_SetSamplerLinear/Nearest callbacks of the ImGui WebGPU backend,
// which switches between its linear/nearest common bind groups.
// Only the filter is honored: the wrap mode stays clamp.

IMPLATFORM_API void ImPlatform_PushSamplerEx(ImDrawList* draw, ImPlatform_TextureFilter filter, ImPlatform_TextureWrap wrap)
{
    ImPlatform_PushSampler_StdCallbacks(draw, filter, wrap);
}

IMPLATFORM_API void ImPlatform_PopSamplerEx(ImDrawList* draw)
{
    ImPlatform_PopSampler_StdCallbacks(draw);
}

// shortcut: no render-target stack, current-target copy or immediate quad (IMPLATFORM_GFX_SUPPORT_RENDER_TARGETS). Dear ImGui's backend keeps drawing with
// its render pass encoder after a draw callback returns, so a callback cannot end that pass to switch targets, and what
// the pass drew is not in the target yet to copy. Recording them would need passes split around the callbacks.

// The size of the target being rendered (the draw data's, in pixels), else the surface's.
IMPLATFORM_API void ImPlatform_GetCurrentTargetSize(unsigned int* width, unsigned int* height)
{
    const ImDrawData* d = g_CurrentDrawData;
    const bool rendering = d && ImGui::GetPlatformIO().Renderer_RenderState != NULL;
    // Rounded as the backend rounds its viewport
    if (width) *width = rendering ? (unsigned int)(d->DisplaySize.x * d->FramebufferScale.x + 0.5f) : g_GfxData.uSurfaceWidth;
    if (height) *height = rendering ? (unsigned int)(d->DisplaySize.y * d->FramebufferScale.y + 0.5f) : g_GfxData.uSurfaceHeight;
}

#endif // IM_GFX_WGPU
