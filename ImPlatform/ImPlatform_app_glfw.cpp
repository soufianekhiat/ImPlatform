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

#ifdef __EMSCRIPTEN__
#include <emscripten.h>
#include <emscripten/html5.h>

// The page around the canvas: touch, the on-screen keyboard, the page going to the background. ImGui's units are CSS
// pixels there; the device pixel ratio is the framebuffer scale (GLFW's framebuffer at the screen's resolution).

static bool g_WebFingerLifted = false;     // The last finger lifted: ImGui's mouse leaves at the next events.

// The canvas takes every touch (no page pan or zoom, no text selection, no tap highlight, no long-press menu).
EM_JS(void, ImPlatform_Web_SetupCanvas, (const char* selector), {
    var canvas = document.querySelector(UTF8ToString(selector));
    if (!canvas)
        return;
    canvas.style.touchAction = 'none';
    canvas.style.userSelect = 'none';
    canvas.style.webkitUserSelect = 'none';
    canvas.style.webkitTapHighlightColor = 'transparent';
    canvas.addEventListener('contextmenu', function(e) { e.preventDefault(); });
});

EM_JS(int, ImPlatform_Web_CoarsePointer, (), {
    return (window.matchMedia && window.matchMedia('(pointer: coarse)').matches) ? 1 : 0;
});

// ImPlatform_GetDpiScale() on the web: a finger needs larger controls than a mouse at the same CSS size.
static float ImPlatform_Web_DpiScale(void)
{
    return ImPlatform_Web_CoarsePointer() ? 1.25f : 1.0f;
}

// Text typed on the on-screen keyboard (code points; 8 erases): from the hidden field below.
extern "C" EMSCRIPTEN_KEEPALIVE void ImPlatform_Web_TextInput(int c)
{
    if (!ImGui::GetCurrentContext())
        return;
    ImGuiIO& io = ImGui::GetIO();
    if (c == 8)
    {
        io.AddKeyEvent(ImGuiKey_Backspace, true);
        io.AddKeyEvent(ImGuiKey_Backspace, false);
    }
    else if (c > 0)
        io.AddInputCharacter((unsigned int)c);
}

// A phone shows its keyboard for a focused text field only: a hidden one, focused while ImGui wants text, under the
// text cursor (the browser keeps it in view). Its text goes to ImGui as it changes, even while the keyboard composes a
// word, then the field is emptied. It holds one space when empty, so an erase there still changes it. Physical keys do
// not reach it: GLFW takes their key events (and their default) on the window.
EM_JS(void, ImPlatform_Web_SetTextInput, (int on, float x, float y, float h), {
    var input = Module['ImPlatformTextInput'];
    if (!input)
    {
        input = document.createElement('input');
        input.type = 'text';
        input.setAttribute('autocomplete', 'off');
        input.setAttribute('autocorrect', 'off');
        input.setAttribute('autocapitalize', 'off');
        input.setAttribute('spellcheck', 'false');
        input.setAttribute('aria-hidden', 'true');
        input.style.cssText = 'position:fixed;left:0;top:0;width:1px;height:1px;padding:0;border:0;margin:0;opacity:0;' +
                              'font-size:16px;pointer-events:none;caret-color:transparent;';
        var sent = ' ';
        input.reset = function() { input.value = ' '; sent = ' '; input.setSelectionRange(1, 1); };
        input.addEventListener('input', function(e) {
            var now = Array.from(input.value), was = Array.from(sent), same = 0;
            while (same < now.length && same < was.length && now[same] === was[same])
                same++;
            for (var i = same; i < was.length; i++)
                _ImPlatform_Web_TextInput(8);
            for (var i = same; i < now.length; i++)
                _ImPlatform_Web_TextInput(now[i].codePointAt(0));
            sent = input.value;
            if (!e.isComposing)
                input.reset();
        });
        input.addEventListener('compositionend', function() { input.reset(); });
        document.body.appendChild(input);
        Module['ImPlatformTextInput'] = input;
    }
    if (on)
    {
        var canvas = document.querySelector('#canvas');
        var r = canvas ? canvas.getBoundingClientRect() : { left: 0, top: 0 };
        input.style.left = (r.left + x) + 'px';
        input.style.top = (r.top + y) + 'px';
        input.style.height = Math.max(h, 1) + 'px';
        if (document.activeElement !== input)
        {
            input.reset();
            input.focus({ preventScroll: true });
        }
    }
    else if (document.activeElement === input)
        input.blur();
});

// Called by ImGui when the text input state or the text cursor changed (at the end of a frame).
static void ImPlatform_Web_SetImeData(ImGuiContext*, ImGuiViewport*, ImGuiPlatformImeData* data)
{
    ImPlatform_Web_SetTextInput(data->WantTextInput || data->WantVisible, data->InputPos.x, data->InputPos.y, data->InputLineHeight);
}

// The fingers on the canvas, to ImPlatform's touch state. A capture listener: it runs before GLFW's own, which makes
// mouse events of the first finger, so these reach ImGui tagged as touch.
static EM_BOOL ImPlatform_Web_OnTouch(int type, const EmscriptenTouchEvent* e, void*)
{
    const bool down = type == EMSCRIPTEN_EVENT_TOUCHSTART || type == EMSCRIPTEN_EVENT_TOUCHMOVE;
    if (ImGui::GetCurrentContext())
        ImGui::GetIO().AddMouseSourceEvent(ImGuiMouseSource_TouchScreen);
    for (int i = 0; i < e->numTouches; ++i)
    {
        const EmscriptenTouchPoint& t = e->touches[i];
        if (t.isChanged)
            ImPlatform_Touch_Set((unsigned long long)(unsigned int)t.identifier, (float)t.targetX, (float)t.targetY, -1.0f, down);
    }
    ImPlatform_TouchPoint any;
    if (!down && ImPlatform_GetTouchPoints(&any, 1) == 0)
        g_WebFingerLifted = true;
    return EM_TRUE;     // Default prevented: no page pan or zoom, no mouse events made of the touch.
}

// A mouse after a finger: its events are the mouse's again.
static EM_BOOL ImPlatform_Web_OnMouse(int, const EmscriptenMouseEvent*, void*)
{
    if (ImGui::GetCurrentContext())
        ImGui::GetIO().AddMouseSourceEvent(ImGuiMouseSource_Mouse);
    return EM_FALSE;
}

// The page hidden (another tab, the phone's home screen): the browser stops drawing it. Fingers down then never lift
// on it, and keys held never come up: both released.
static EM_BOOL ImPlatform_Web_OnVisibility(int, const EmscriptenVisibilityChangeEvent* e, void*)
{
    if (!e->hidden)
        return EM_FALSE;
    ImPlatform_TouchPoint points[16];
    const int count = ImPlatform_GetTouchPoints(points, IM_ARRAYSIZE(points));
    for (int i = 0; i < count; ++i)
        ImPlatform_Touch_Set(points[i].id, points[i].x, points[i].y, -1.0f, false);
    if (ImGui::GetCurrentContext())
        ImGui::GetIO().AddFocusEvent(false);
    return EM_FALSE;
}

static void ImPlatform_Web_Install(void)
{
    const char* canvas = "#canvas";
    ImPlatform_Web_SetupCanvas(canvas);
    emscripten_set_touchstart_callback(canvas, nullptr, true, ImPlatform_Web_OnTouch);
    emscripten_set_touchmove_callback(canvas, nullptr, true, ImPlatform_Web_OnTouch);
    emscripten_set_touchend_callback(canvas, nullptr, true, ImPlatform_Web_OnTouch);
    emscripten_set_touchcancel_callback(canvas, nullptr, true, ImPlatform_Web_OnTouch);
    emscripten_set_mousedown_callback(canvas, nullptr, true, ImPlatform_Web_OnMouse);
    emscripten_set_mousemove_callback(canvas, nullptr, true, ImPlatform_Web_OnMouse);
    emscripten_set_visibilitychange_callback(nullptr, false, ImPlatform_Web_OnVisibility);
    ImGui::GetPlatformIO().Platform_SetImeDataFn = ImPlatform_Web_SetImeData;
}
#endif // __EMSCRIPTEN__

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
    // the scaling (macOS, Wayland), GLFW's content scale elsewhere. The web's follows the pointer (see above).
#ifdef __EMSCRIPTEN__
    IM_UNUSED(window);
    g_AppData.fDpiScale = ImPlatform_Web_DpiScale();
#else
    g_AppData.fDpiScale = ImGui_ImplGlfw_GetContentScaleForWindow(window);
#endif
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
#ifdef __EMSCRIPTEN__
    g_AppData.fDpiScale = ImPlatform_Web_DpiScale();      // The canvas' size is the page's (InitPlatform), not this one.
#else
    g_AppData.fDpiScale = main_scale;
#endif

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
#ifndef __EMSCRIPTEN__
    glfwSwapInterval(1); // Enable vsync (the browser's main loop already runs at the display's rate)
#endif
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
    ImGui_ImplGlfw_InstallEmscriptenCallbacks(g_AppData.pWindow, "#canvas");   // The canvas follows the page's size.
    if (result)
        ImPlatform_Web_Install();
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

#ifdef __EMSCRIPTEN__
    // After the release GLFW queued: the release clicks where the finger was, then nothing stays hovered.
    if (g_WebFingerLifted && ImGui::GetCurrentContext())
        ImGui::GetIO().AddMousePosEvent(-FLT_MAX, -FLT_MAX);
    g_WebFingerLifted = false;
#endif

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
