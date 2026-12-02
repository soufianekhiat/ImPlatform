// dear imgui: Platform Abstraction - GLFW Application Backend
// This handles window creation, message loop, and input for GLFW

#include "ImPlatform_Internal.h"

#include <stdio.h>
#include <string.h>

#ifdef IM_PLATFORM_GLFW

#include "../imgui/backends/imgui_impl_glfw.h"
#include <GLFW/glfw3.h>

// Global state
static ImPlatform_AppData_GLFW g_AppData = { 0 };

// Error callback
static void glfw_error_callback(int error, const char* description)
{
    fprintf(stderr, "GLFW Error %d: %s\n", error, description);
}

// DPI change callback (GLFW 3.3+)
#if GLFW_VERSION_MAJOR > 3 || (GLFW_VERSION_MAJOR == 3 && GLFW_VERSION_MINOR >= 3)
static void glfw_content_scale_callback(GLFWwindow* window, float xscale, float yscale)
{
    (void)xscale;
    (void)yscale;
    // The scale Dear ImGui's backend gives the window's monitor, as at creation: 1 where the framebuffer scale does
    // the scaling (macOS, Wayland, the web), GLFW's content scale elsewhere.
    g_AppData.fDpiScale = ImGui_ImplGlfw_GetContentScaleForWindow(window);
    ImPlatform_NotifyDpiChange(g_AppData.fDpiScale);
}
#endif

#if IMPLATFORM_APP_SUPPORT_DROP_FILE
// File drop callback: paths are already UTF-8, position taken from current cursor
static void glfw_drop_callback(GLFWwindow* window, int count, const char** paths)
{
    double cx = 0.0, cy = 0.0;
    glfwGetCursorPos(window, &cx, &cy);
    ImVec2 pos((float)cx, (float)cy);
    ImPlatform_NotifyDrop(ImPlatform_DropEvent_Begin, NULL, pos);
    for (int i = 0; i < count; ++i)
        ImPlatform_NotifyDrop(ImPlatform_DropEvent_File, paths[i], pos);
    ImPlatform_NotifyDrop(ImPlatform_DropEvent_End, NULL, pos);
}
#endif

// ImPlatform API - CreateWindow
IMPLATFORM_API bool ImPlatform_CreateWindow(char const* pWindowsName, ImVec2 const vPos, unsigned int uWidth, unsigned int uHeight)
{
    glfwSetErrorCallback(glfw_error_callback);
    if (!glfwInit())
        return false;

    // Decide GL+GLSL versions (only for OpenGL backends)
#if IM_CURRENT_GFX == IM_GFX_OPENGL3
    #if defined(IMGUI_IMPL_OPENGL_ES2)
        // GL ES 2.0 + GLSL 100 (WebGL 1.0)
        glfwWindowHint(GLFW_CONTEXT_VERSION_MAJOR, 2);
        glfwWindowHint(GLFW_CONTEXT_VERSION_MINOR, 0);
        glfwWindowHint(GLFW_CLIENT_API, GLFW_OPENGL_ES_API);
    #elif defined(IMGUI_IMPL_OPENGL_ES3)
        // GL ES 3.0 + GLSL 300 es (WebGL 2.0)
        glfwWindowHint(GLFW_CONTEXT_VERSION_MAJOR, 3);
        glfwWindowHint(GLFW_CONTEXT_VERSION_MINOR, 0);
        glfwWindowHint(GLFW_CLIENT_API, GLFW_OPENGL_ES_API);
    #elif defined(__APPLE__)
        // GL 3.2 + GLSL 150
        glfwWindowHint(GLFW_CONTEXT_VERSION_MAJOR, 3);
        glfwWindowHint(GLFW_CONTEXT_VERSION_MINOR, 2);
        glfwWindowHint(GLFW_OPENGL_PROFILE, GLFW_OPENGL_CORE_PROFILE);  // 3.2+ only
        glfwWindowHint(GLFW_OPENGL_FORWARD_COMPAT, GL_TRUE);            // Required on Mac
    #else
        // GL 3.0 + GLSL 130
        glfwWindowHint(GLFW_CONTEXT_VERSION_MAJOR, 3);
        glfwWindowHint(GLFW_CONTEXT_VERSION_MINOR, 0);
    #endif
#elif (IM_CURRENT_GFX == IM_GFX_VULKAN) || (IM_CURRENT_GFX == IM_GFX_WGPU) || (IM_CURRENT_GFX == IM_GFX_METAL) || (IM_CURRENT_GFX == IM_GFX_CUSTOM)
    // Vulkan/WebGPU/Metal/the application's own backend don't use an OpenGL context
    glfwWindowHint(GLFW_CLIENT_API, GLFW_NO_API);
#endif

#if IMPLATFORM_APP_SUPPORT_CUSTOM_TITLEBAR && !defined(__EMSCRIPTEN__)
    // Custom titlebar support (not applicable on web)
    if (g_AppData.bCustomTitleBar)
    {
#ifdef IM_THE_CHERNO_GLFW3
        // TheCherno's GLFW fork: native titlebar removal with hit-test support
        glfwWindowHint(GLFW_TITLEBAR, false);
#else
        // Standard GLFW: remove window decorations for borderless
        glfwWindowHint(GLFW_DECORATED, GLFW_FALSE);
#endif
        glfwWindowHint(GLFW_VISIBLE, GLFW_FALSE);
    }
#endif

    // Query DPI scale (same helper as upstream examples: consistent with the monitor DpiScale reported by the backend,
    // handles legacy GLFW < 3.3 on Windows and returns 1.0f on Apple platforms which use FramebufferScale instead)
    float main_scale = ImGui_ImplGlfw_GetContentScaleForMonitor(glfwGetPrimaryMonitor());
    g_AppData.fDpiScale = main_scale;

    // Create window with graphics context
    g_AppData.pWindow = glfwCreateWindow((int)(uWidth * main_scale), (int)(uHeight * main_scale), pWindowsName, NULL, NULL);
    if (g_AppData.pWindow == NULL)
        return false;

#if IMPLATFORM_APP_SUPPORT_CUSTOM_TITLEBAR
    // Setup custom titlebar hit-test callback
    if (g_AppData.bCustomTitleBar)
    {
        glfwSetWindowUserPointer(g_AppData.pWindow, &g_AppData);
#ifdef IM_THE_CHERNO_GLFW3
        glfwSetTitlebarHitTestCallback(g_AppData.pWindow,
            [](GLFWwindow* window, int x, int y, int* hit) {
                ImPlatform_AppData_GLFW* app = (ImPlatform_AppData_GLFW*)glfwGetWindowUserPointer(window);
                *hit = app->bTitleBarHovered;
            });
#endif
    }
#endif

#ifndef __EMSCRIPTEN__
    // Set window position (GLFW doesn't support this in creation, so we set it after)
    glfwSetWindowPos(g_AppData.pWindow, (int)vPos.x, (int)vPos.y);
#endif

#if IMPLATFORM_APP_SUPPORT_DROP_FILE
    if (g_AppData.bDropFileEnabled)
        glfwSetDropCallback(g_AppData.pWindow, glfw_drop_callback);
#endif

    // Register callback for runtime changes (GLFW 3.3+)
#if GLFW_VERSION_MAJOR > 3 || (GLFW_VERSION_MAJOR == 3 && GLFW_VERSION_MINOR >= 3)
    glfwSetWindowContentScaleCallback(g_AppData.pWindow, glfw_content_scale_callback);
#endif

#if IMPLATFORM_APP_SUPPORT_CUSTOM_TITLEBAR
    if (g_AppData.bCustomTitleBar && (g_BorderlessParams.minWidth > 0 || g_BorderlessParams.minHeight > 0))
    {
        int minW = g_BorderlessParams.minWidth > 0 ? g_BorderlessParams.minWidth : GLFW_DONT_CARE;
        int minH = g_BorderlessParams.minHeight > 0 ? g_BorderlessParams.minHeight : GLFW_DONT_CARE;
        glfwSetWindowSizeLimits(g_AppData.pWindow, minW, minH, GLFW_DONT_CARE, GLFW_DONT_CARE);
    }
#endif

#if IM_CURRENT_GFX == IM_GFX_OPENGL3
    glfwMakeContextCurrent(g_AppData.pWindow);
    glfwSwapInterval(1); // Enable vsync
#elif IM_CURRENT_GFX == IM_GFX_CUSTOM
    // The application's backend owns its swap chain: tell it the framebuffer's new size.
    // (imgui_impl_glfw installs no framebuffer-size callback, so this chains nothing.)
    glfwSetFramebufferSizeCallback(g_AppData.pWindow, [](GLFWwindow*, int w, int h)
    {
        ImPlatform_Gfx_OnResize_Custom((unsigned int)w, (unsigned int)h);
    });
#endif

    return true;
}

// ImPlatform API - ShowWindow
IMPLATFORM_API bool ImPlatform_ShowWindow(void)
{
    // GLFW windows are visible by default
    glfwShowWindow(g_AppData.pWindow);
    return true;
}

// ImPlatform API - InitPlatform
IMPLATFORM_API bool ImPlatform_InitPlatform(void)
{
    bool result;
#if IM_CURRENT_GFX == IM_GFX_OPENGL3
    result = ImGui_ImplGlfw_InitForOpenGL(g_AppData.pWindow, true);
#elif IM_CURRENT_GFX == IM_GFX_VULKAN
    result = ImGui_ImplGlfw_InitForVulkan(g_AppData.pWindow, true);
#else
    result = ImGui_ImplGlfw_InitForOther(g_AppData.pWindow, true);
#endif

#ifdef __EMSCRIPTEN__
    ImGui_ImplGlfw_InstallEmscriptenCallbacks(g_AppData.pWindow, "#canvas");
#endif

    return result;
}

// ImPlatform API - PlatformContinue
IMPLATFORM_API bool ImPlatform_PlatformContinue(void)
{
    return !glfwWindowShouldClose(g_AppData.pWindow);
}

// ImPlatform API - PlatformEvents
IMPLATFORM_API void ImPlatform_SetLiveResizeCallback(void (*)(void*), void*) {}     // Win32 only, see ImPlatform.h.

#if IMPLATFORM_APP_SUPPORT_CURSOR
static GLFWcursor* g_Cursor = NULL;         // ImPlatform_SetCursor
static bool g_MouseRelative = false;        // ImPlatform_SetRelativeMouseMode: GLFW's disabled cursor
static double g_MouseLast[2] = {};          // Its position at the previous frame

IMPLATFORM_API ImPlatform_Cursor ImPlatform_CreateCursor(const unsigned char* rgba, int width, int height, int hot_x, int hot_y)
{
    if (!rgba || width <= 0 || height <= 0)
        return NULL;
    GLFWimage image = { width, height, (unsigned char*)rgba };     // Copied by GLFW
    return (ImPlatform_Cursor)glfwCreateCursor(&image, hot_x, hot_y);
}

IMPLATFORM_API void ImPlatform_DestroyCursor(ImPlatform_Cursor cursor)
{
    if (cursor && (GLFWcursor*)cursor == g_Cursor)
        ImPlatform_SetCursor(NULL);
    if (cursor)
        glfwDestroyCursor((GLFWcursor*)cursor);
}

// Set on the windows by ImPlatform_PlatformEvents; Dear ImGui's backend sets its own again each frame once it is NULL.
IMPLATFORM_API void ImPlatform_SetCursor(ImPlatform_Cursor cursor)
{
    g_Cursor = (GLFWcursor*)cursor;
    ImPlatform_Cursor_Override(g_Cursor || g_MouseRelative);
}

IMPLATFORM_API bool ImPlatform_SetRelativeMouseMode(bool relative)
{
    if (!g_AppData.pWindow)
        return false;
    if (relative == g_MouseRelative)
        return true;
    glfwSetInputMode(g_AppData.pWindow, GLFW_CURSOR, relative ? GLFW_CURSOR_DISABLED : GLFW_CURSOR_NORMAL);
#ifdef GLFW_RAW_MOUSE_MOTION    // GLFW 3.3
    if (glfwRawMouseMotionSupported())
        glfwSetInputMode(g_AppData.pWindow, GLFW_RAW_MOUSE_MOTION, relative ? GLFW_TRUE : GLFW_FALSE);
#endif
    glfwGetCursorPos(g_AppData.pWindow, &g_MouseLast[0], &g_MouseLast[1]);
    g_MouseRelative = relative;
    if (!relative)
        ImPlatform_ConsumeMouseMotion(NULL, NULL);
    ImPlatform_Cursor_Override(g_Cursor || g_MouseRelative);
    return true;
}

IMPLATFORM_API bool ImPlatform_GetRelativeMouseMode(void)
{
    return g_MouseRelative;
}
#endif // IMPLATFORM_APP_SUPPORT_CURSOR

IMPLATFORM_API bool ImPlatform_PlatformEvents(void)
{
    // GLFW does not tell whether there were events: a wait that ended early counts as one.
    // shortcut: the frames after a wait poll and count as quiet even with events; enough to settle, as the wait follows.
    const double wait = ImPlatform_Pacing_Begin();
    bool events = false;
    if (wait >= 0.0)
    {
        const double start = glfwGetTime();
        glfwWaitEventsTimeout(wait);
        events = glfwGetTime() - start < wait * 0.9;
    }
    else
        glfwPollEvents();
    ImPlatform_Pacing_End(events);
    ImPlatform_Native_Pump();

#if IMPLATFORM_APP_SUPPORT_CURSOR
    // The relative mode's motion: the disabled cursor's position moves without bound
    if (g_MouseRelative)
    {
        double x = 0.0, y = 0.0;
        glfwGetCursorPos(g_AppData.pWindow, &x, &y);
        ImPlatform_Cursor_AddMotion((float)(x - g_MouseLast[0]), (float)(y - g_MouseLast[1]));
        g_MouseLast[0] = x;
        g_MouseLast[1] = y;
    }
    // A custom cursor on every window, Dear ImGui's platform windows as they come
    if (g_Cursor && ImGui::GetCurrentContext())
        for (ImGuiViewport* viewport : ImGui::GetPlatformIO().Viewports)
            if (viewport->PlatformHandle)
                glfwSetCursor((GLFWwindow*)viewport->PlatformHandle, g_Cursor);
#endif

#ifndef __EMSCRIPTEN__
    // Handle minimize
    if (glfwGetWindowAttrib(g_AppData.pWindow, GLFW_ICONIFIED) != 0)
    {
        ImGui_ImplGlfw_Sleep(10);
        return false; // Skip frame
    }
#endif

#if IMPLATFORM_APP_SUPPORT_CUSTOM_TITLEBAR && !defined(IM_THE_CHERNO_GLFW3)
    // Software move and resize of the borderless window (stock GLFW has no hit-testing; TheCherno's fork does): a press
    // on a resize border or on the titlebar starts a drag that lasts until the button is released. Not in fullscreen.
    if (g_AppData.bCustomTitleBar && !glfwGetWindowMonitor(g_AppData.pWindow))
    {
        GLFWwindow* window = g_AppData.pWindow;
        const bool down = glfwGetMouseButton(window, GLFW_MOUSE_BUTTON_LEFT) == GLFW_PRESS;
        int win[4];
        double cx, cy;
        glfwGetWindowPos(window, &win[0], &win[1]);
        glfwGetWindowSize(window, &win[2], &win[3]);
        glfwGetCursorPos(window, &cx, &cy);        // Relative to the window
        const int border = g_BorderlessParams.resizeBorderSize;
        int edges = 0;
        if (g_BorderlessParams.allowResize && !glfwGetWindowAttrib(window, GLFW_MAXIMIZED)
            && cx >= 0 && cy >= 0 && cx < win[2] && cy < win[3])
            edges = (cx < border ? 1 : 0) | (cx >= win[2] - border ? 2 : 0) | (cy < border ? 4 : 0) | (cy >= win[3] - border ? 8 : 0);
        // Screen coordinates: they do not change when the window moves under a still cursor.
        const double sx = win[0] + cx, sy = win[1] + cy;
        if (!down)
            g_AppData.iDragEdges = 0;
        else if (!g_AppData.bMouseWasDown)
        {
            g_AppData.iDragEdges = edges ? edges : (g_AppData.bTitleBarHovered && g_BorderlessParams.allowMove) ? 16 : 0;
            g_AppData.fDragStartX = sx;
            g_AppData.fDragStartY = sy;
            memcpy(g_AppData.iWinStart, win, sizeof(win));
        }
        else if (g_AppData.iDragEdges)
        {
            int rect[4];
            ImPlatform_DragRect(g_AppData.iDragEdges, g_AppData.iWinStart, (int)(sx - g_AppData.fDragStartX), (int)(sy - g_AppData.fDragStartY),
                                g_BorderlessParams.minWidth > 1 ? g_BorderlessParams.minWidth : 1,
                                g_BorderlessParams.minHeight > 1 ? g_BorderlessParams.minHeight : 1, rect);
            if (rect[0] != win[0] || rect[1] != win[1])
                glfwSetWindowPos(window, rect[0], rect[1]);
            if (rect[2] != win[2] || rect[3] != win[3])
                glfwSetWindowSize(window, rect[2], rect[3]);
        }
        g_AppData.bMouseWasDown = down;
        g_AppData.iHoverEdges = g_AppData.iDragEdges ? (g_AppData.iDragEdges & 15) : edges;
    }
#endif

    return true;
}

// glfwPostEmptyEvent may be called from any thread.
IMPLATFORM_API void ImPlatform_WakeUp(void)
{
    if (g_AppData.pWindow)
        glfwPostEmptyEvent();
}

// ImPlatform API - PlatformNewFrame
IMPLATFORM_API void ImPlatform_PlatformNewFrame(void)
{
    ImGui_ImplGlfw_NewFrame();
}

// ImPlatform API - ShutdownPostGfxAPI
IMPLATFORM_API void ImPlatform_ShutdownPostGfxAPI(void)
{
    ImGui_ImplGlfw_Shutdown();
}

// ImPlatform API - DestroyWindow
IMPLATFORM_API void ImPlatform_DestroyWindow(void)
{
    ImPlatform_Native_Shutdown();
    glfwDestroyWindow(g_AppData.pWindow);
    g_AppData.pWindow = NULL;
    glfwTerminate();
}

#if IMPLATFORM_APP_SUPPORT_WINDOW_STATE
IMPLATFORM_API void ImPlatform_SetFullscreen(bool fullscreen)
{
    static int restore[4];      // The window's position and size before it went fullscreen
    GLFWwindow* window = g_AppData.pWindow;
    if (!window || fullscreen == ImPlatform_IsFullscreen())
        return;
    if (!fullscreen)
    {
        glfwSetWindowMonitor(window, NULL, restore[0], restore[1], restore[2], restore[3], 0);
        return;
    }
    glfwGetWindowPos(window, &restore[0], &restore[1]);
    glfwGetWindowSize(window, &restore[2], &restore[3]);
    // The monitor that holds the window's center, at the mode it is in
    const int cx = restore[0] + restore[2] / 2, cy = restore[1] + restore[3] / 2;
    int count = 0;
    GLFWmonitor** monitors = glfwGetMonitors(&count);
    GLFWmonitor* monitor = glfwGetPrimaryMonitor();
    for (int i = 0; i < count; ++i)
    {
        int mx = 0, my = 0;
        glfwGetMonitorPos(monitors[i], &mx, &my);
        const GLFWvidmode* mode = glfwGetVideoMode(monitors[i]);
        if (mode && cx >= mx && cx < mx + mode->width && cy >= my && cy < my + mode->height)
            monitor = monitors[i];
    }
    if (const GLFWvidmode* mode = monitor ? glfwGetVideoMode(monitor) : NULL)
        glfwSetWindowMonitor(window, monitor, 0, 0, mode->width, mode->height, mode->refreshRate);
}

IMPLATFORM_API bool ImPlatform_IsFullscreen(void)
{
    return g_AppData.pWindow && glfwGetWindowMonitor(g_AppData.pWindow) != NULL;
}

IMPLATFORM_API void ImPlatform_SetAlwaysOnTop(bool on_top)
{
#if GLFW_VERSION_MAJOR > 3 || (GLFW_VERSION_MAJOR == 3 && GLFW_VERSION_MINOR >= 3)
    glfwSetWindowAttrib(g_AppData.pWindow, GLFW_FLOATING, on_top ? GLFW_TRUE : GLFW_FALSE);
#else
    (void)on_top;   // GLFW 3.2 sets it at creation only
#endif
}

IMPLATFORM_API bool ImPlatform_SetWindowIcon(const unsigned char* rgba, int width, int height)
{
    if (!g_AppData.pWindow || !rgba || width <= 0 || height <= 0)
        return false;
#ifndef __APPLE__   // macOS shows the application's icon, and GLFW reports an error for a window's
    const GLFWimage image = { width, height, const_cast<unsigned char*>(rgba) };
    glfwSetWindowIcon(g_AppData.pWindow, 1, &image);
#endif
    return true;
}

IMPLATFORM_API void ImPlatform_SetWindowTitle(const char* title)
{
    if (g_AppData.pWindow && title)
        glfwSetWindowTitle(g_AppData.pWindow, title);
}

IMPLATFORM_API void ImPlatform_GetWindowRect(int* x, int* y, int* width, int* height)
{
    int r[4] = {};
    if (g_AppData.pWindow)
    {
        glfwGetWindowPos(g_AppData.pWindow, &r[0], &r[1]);      // Reports an error on Wayland, and leaves 0
        glfwGetWindowSize(g_AppData.pWindow, &r[2], &r[3]);
    }
    if (x) *x = r[0];
    if (y) *y = r[1];
    if (width) *width = r[2];
    if (height) *height = r[3];
}

IMPLATFORM_API void ImPlatform_SetWindowRect(int x, int y, int width, int height)
{
    if (!g_AppData.pWindow)
        return;
#if GLFW_VERSION_MAJOR > 3 || (GLFW_VERSION_MAJOR == 3 && GLFW_VERSION_MINOR >= 4)
    if (glfwGetPlatform() != GLFW_PLATFORM_WAYLAND)
#endif
        glfwSetWindowPos(g_AppData.pWindow, x, y);
    glfwSetWindowSize(g_AppData.pWindow, width, height);
}
#endif // IMPLATFORM_APP_SUPPORT_WINDOW_STATE

// Internal API - Get DPI scale
float ImPlatform_App_GetDpiScale_GLFW(void)
{
    return g_AppData.fDpiScale > 0.0f ? g_AppData.fDpiScale : 1.0f;
}

#if defined(__linux__)
// Declared by glfw3native.h along with the Xlib headers, whose macros would leak here. Weak: a GLFW built without X11
// does not have it.
extern "C" unsigned long glfwGetX11Window(GLFWwindow* window) __attribute__((weak));

unsigned long ImPlatform_App_GetX11Window(void)
{
#if GLFW_VERSION_MAJOR > 3 || (GLFW_VERSION_MAJOR == 3 && GLFW_VERSION_MINOR >= 4)
    if (glfwGetPlatform() != GLFW_PLATFORM_X11)     // GLFW 3.4 picks X11 or Wayland when it starts
        return 0;
#endif
    return glfwGetX11Window && g_AppData.pWindow ? glfwGetX11Window(g_AppData.pWindow) : 0;
}
#endif

// Internal API - Get GLFW window
GLFWwindow* ImPlatform_App_GetGLFWWindow(void)
{
    return g_AppData.pWindow;
}

// Internal API - Get GLFW app data
ImPlatform_AppData_GLFW* ImPlatform_App_GetData_GLFW(void)
{
    return &g_AppData;
}

#if IMPLATFORM_APP_SUPPORT_DROP_FILE
void ImPlatform_App_OnDropFileCallbackChanged(bool has_callback)
{
    g_AppData.bDropFileEnabled = has_callback;
    if (g_AppData.pWindow)
        glfwSetDropCallback(g_AppData.pWindow, has_callback ? glfw_drop_callback : NULL);
    // Windows and X11: the system's own drag protocol is followed for the window (ImPlatform_native.cpp), which
    // reports the drag while it hovers and carries text. GLFW's callback, files at the release, stays for where that
    // is not possible.
    ImPlatform_Native_AcceptDrops(has_callback);
}
#endif // IMPLATFORM_APP_SUPPORT_DROP_FILE

#endif // IM_PLATFORM_GLFW
