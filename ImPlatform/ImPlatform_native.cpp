// dear imgui: Platform Abstraction - system services reached without the window library
// The user's light or dark mode, images on the clipboard, the pen, the trackpad's gestures, drags in and out: what
// GLFW, SDL2 or SDL3 do not expose is taken from the system itself.
//   Windows: Win32 and OLE. The pen, touch, pinch and drops of the Win32 backend's window are those of a GLFW or SDL2
//            window too.
//   macOS:   CoreFoundation, the pasteboard and ImageIO through their C interfaces, AppKit's events through the
//            Objective-C runtime, so this file compiles as C++ and as Objective-C++.
//   Linux:   the settings portal over D-Bus, libpng, the X11 clipboard and the X11 drag protocol (SDL3: SDL's own).
//            libdbus, libpng and libX11 are loaded at run time: where one is not installed, what needs it reports
//            that it is unsupported.

#include "ImPlatform_Internal.h"

#include <string.h>

#if defined(_WIN32) && !defined(_WINDOWS_)
    #ifndef WIN32_LEAN_AND_MEAN
        #define WIN32_LEAN_AND_MEAN
    #endif
    #ifndef NOMINMAX
        #define NOMINMAX
    #endif
    #undef APIENTRY         // GLFW's header leaves its own definition, which windows.h would redefine
    #include <windows.h>    // The GLFW backends do not need it for anything else
#endif

#if defined(__APPLE__)
    #include <TargetConditionals.h>
#endif
#if defined(__APPLE__) && TARGET_OS_OSX
    #define IMPLATFORM_NATIVE_MACOS 1
    #include <ApplicationServices/ApplicationServices.h>    // CoreGraphics, ImageIO, the pasteboard
    #include <objc/message.h>
    #include <objc/runtime.h>
    #include <time.h>
    extern "C" void* objc_autoreleasePoolPush(void);
    extern "C" void objc_autoreleasePoolPop(void* pool);
    // Casts between CoreFoundation and Objective-C objects: the Metal configurations compile this file as
    // Objective-C++ with ARC, which wants them marked
    #if defined(__OBJC__) && __has_feature(objc_arc)
        #define IMPLATFORM_BRIDGE __bridge
    #else
        #define IMPLATFORM_BRIDGE
    #endif
#else
    #define IMPLATFORM_NATIVE_MACOS 0
#endif

#if defined(__linux__) && !defined(__ANDROID__)
    #define IMPLATFORM_NATIVE_LINUX 1
    #include <dlfcn.h>
    #include <stdio.h>
    #include <sys/wait.h>
    #include <time.h>
    #include <unistd.h>
#else
    #define IMPLATFORM_NATIVE_LINUX 0
#endif

// Linux with GLFW or SDL2, which carry text on the clipboard and nothing else: the X11 clipboard is read and owned here.
#if IMPLATFORM_NATIVE_LINUX && defined(IM_CURRENT_PLATFORM) && (IM_CURRENT_PLATFORM == IM_PLATFORM_GLFW || IM_CURRENT_PLATFORM == IM_PLATFORM_SDL2)
    #define IMPLATFORM_NATIVE_X11 1
#else
    #define IMPLATFORM_NATIVE_X11 0
#endif

#if defined(IM_CURRENT_PLATFORM) && (IM_CURRENT_PLATFORM == IM_PLATFORM_SDL3)
    #define IMPLATFORM_NATIVE_SDL3 1
#else
    #define IMPLATFORM_NATIVE_SDL3 0
#endif

// ============================================================================
// Windows: pen, touch, pinch and drops of the window, whichever library made it
// ============================================================================

#ifdef _WIN32
#include <math.h>
#include <ole2.h>       // IDropTarget, RegisterDragDrop, DoDragDrop
#include <shellapi.h>   // DragQueryFileW
#include <shlobj.h>     // SHCreateDataObject, DROPFILES

// The backends whose window gets its pen, touch and drops here. SDL3 reads them itself.
#if defined(IM_CURRENT_PLATFORM) && (IM_CURRENT_PLATFORM == IM_PLATFORM_WIN32 || IM_CURRENT_PLATFORM == IM_PLATFORM_GLFW || IM_CURRENT_PLATFORM == IM_PLATFORM_SDL2)
    #define IMPLATFORM_NATIVE_WINDOW 1
#else
    #define IMPLATFORM_NATIVE_WINDOW 0
#endif

#if defined(IM_CURRENT_PLATFORM) && (IM_CURRENT_PLATFORM == IM_PLATFORM_GLFW)
    #define GLFW_EXPOSE_NATIVE_WIN32
    #include <GLFW/glfw3native.h>
#endif

void* ImPlatform_Native_MainWindow(void)
{
#if defined(IM_CURRENT_PLATFORM) && (IM_CURRENT_PLATFORM == IM_PLATFORM_GLFW)
    GLFWwindow* window = ImPlatform_App_GetGLFWWindow();
    return window ? glfwGetWin32Window(window) : NULL;
#elif defined(IM_CURRENT_PLATFORM) && (IM_CURRENT_PLATFORM == IM_PLATFORM_WIN32 || IM_CURRENT_PLATFORM == IM_PLATFORM_SDL2 || IM_CURRENT_PLATFORM == IM_PLATFORM_SDL3)
    return ImPlatform_App_GetHWND();
#else
    return NULL;
#endif
}

#if IMPLATFORM_NATIVE_WINDOW
// Windows Ink pen samples: every hardware sample since the previous message (history is newest first).
static void ImPlatform_Native_PenMessage(HWND hWnd, WPARAM wParam)
{
    const UINT32 id = GET_POINTERID_WPARAM(wParam);
    POINTER_INPUT_TYPE type = PT_POINTER;
    POINTER_PEN_INFO pen = {};
    if (!::GetPointerType(id, &type) || type != PT_PEN || !::GetPointerPenInfo(id, &pen))
        return;
    POINTER_PEN_INFO history[64];
    UINT32 count = pen.pointerInfo.historyCount;
    if (count > 64)
        count = 64;     // Older samples beyond the buffer are skipped (rare: the queue is read every message).
    if (count <= 1 || !::GetPointerPenInfoHistory(id, &count, history))
    {
        history[0] = pen;
        count = 1;
    }
    LARGE_INTEGER freq;
    ::QueryPerformanceFrequency(&freq);
    for (UINT32 k = count; k-- > 0;)
    {
        const POINTER_PEN_INFO& h = history[k];
        POINT pt = h.pointerInfo.ptPixelLocation;
        ::ScreenToClient(hWnd, &pt);
        ImPlatform_PenSample s = {};
        s.x = (float)pt.x;
        s.y = (float)pt.y;
        s.pressure = (h.penMask & PEN_MASK_PRESSURE) ? (float)h.pressure / 1024.0f : -1.0f;
        s.has_tilt = (h.penMask & (PEN_MASK_TILT_X | PEN_MASK_TILT_Y)) != 0;
        s.tilt_x = (float)h.tiltX;
        s.tilt_y = (float)h.tiltY;
        s.time = (double)h.pointerInfo.PerformanceCount / (double)freq.QuadPart;
        s.in_contact = (h.pointerInfo.pointerFlags & POINTER_FLAG_INCONTACT) != 0;
        s.eraser = (h.penFlags & (PEN_FLAG_INVERTED | PEN_FLAG_ERASER)) != 0;
        s.has_rotation = (h.penMask & PEN_MASK_ROTATION) != 0;
        s.rotation = (float)h.rotation;
        ImPlatform_Pen_Push(&s);
    }
}

#if IM_CURRENT_PLATFORM != IM_PLATFORM_SDL2    // SDL2 reports the fingers itself, as its finger events
// A finger on the touch screen: in contact at a position, or lifted (a finger that hovers counts as lifted).
static void ImPlatform_Native_TouchMessage(HWND hWnd, UINT msg, WPARAM wParam)
{
    const UINT32 id = GET_POINTERID_WPARAM(wParam);
    POINTER_INPUT_TYPE type = PT_POINTER;
    POINTER_TOUCH_INFO touch = {};
    if (!::GetPointerType(id, &type) || type != PT_TOUCH || !::GetPointerTouchInfo(id, &touch))
        return;
    POINT pt = touch.pointerInfo.ptPixelLocation;
    ::ScreenToClient(hWnd, &pt);
    ImPlatform_Touch_Set(id, (float)pt.x, (float)pt.y, (touch.touchMask & TOUCH_MASK_PRESSURE) ? (float)touch.pressure / 1024.0f : -1.0f,
                         msg != WM_POINTERUP && (touch.pointerInfo.pointerFlags & POINTER_FLAG_INCONTACT) != 0);
}
#endif

// The pen, touch and pinch messages of the main window. Returns true when the message is used up (a pinch); the
// others are observed only and still reach Dear ImGui and the window's own procedure.
bool ImPlatform_Native_WindowMessage(HWND hWnd, UINT msg, WPARAM wParam, LPARAM)
{
    // A pinch on a precision touchpad arrives as a wheel message marked Ctrl while the key is up. It is the gesture's
    // zoom, and no scroll for Dear ImGui.
    if (msg == WM_MOUSEWHEEL && (GET_KEYSTATE_WPARAM(wParam) & MK_CONTROL) && ::GetKeyState(VK_CONTROL) >= 0)
    {
        ImPlatform_Touch_Zoom(powf(2.0f, (float)GET_WHEEL_DELTA_WPARAM(wParam) / (4.0f * (float)WHEEL_DELTA)));
        return true;
    }
    if (msg == WM_POINTERDOWN || msg == WM_POINTERUPDATE || msg == WM_POINTERUP)
    {
        ImPlatform_Native_PenMessage(hWnd, wParam);
#if IM_CURRENT_PLATFORM != IM_PLATFORM_SDL2
        ImPlatform_Native_TouchMessage(hWnd, msg, wParam);
#endif
    }
    else if (msg == WM_POINTERLEAVE || msg == WM_POINTERCAPTURECHANGED)
    {
        ImPlatform_Pen_Leave();
#if IM_CURRENT_PLATFORM != IM_PLATFORM_SDL2
        ImPlatform_Touch_Set(GET_POINTERID_WPARAM(wParam), 0.0f, 0.0f, 0.0f, false);   // Nothing to lift when it is the pen's
#endif
    }
    return false;
}

#if IM_CURRENT_PLATFORM != IM_PLATFORM_WIN32
// GLFW and SDL2 own the window procedure: this one is put before theirs.
static HWND    g_NativeHooked = NULL;
static WNDPROC g_NativeNextProc = NULL;

static LRESULT CALLBACK ImPlatform_Native_WndProc(HWND hWnd, UINT msg, WPARAM wParam, LPARAM lParam)
{
    if (ImPlatform_Native_WindowMessage(hWnd, msg, wParam, lParam))
        return 0;
    return ::CallWindowProcW(g_NativeNextProc, hWnd, msg, wParam, lParam);
}
#endif
#endif // IMPLATFORM_NATIVE_WINDOW

// UTF-8 text as a global memory block of UTF-16, the form the clipboard and OLE carry text in.
static HGLOBAL ImPlatform_Native_WideMemory(const char* utf8)
{
    const int chars = ::MultiByteToWideChar(CP_UTF8, 0, utf8, -1, NULL, 0);
    HGLOBAL memory = ::GlobalAlloc(GMEM_MOVEABLE | GMEM_ZEROINIT, (size_t)chars * sizeof(wchar_t));
    if (wchar_t* wide = memory ? (wchar_t*)::GlobalLock(memory) : NULL)
    {
        ::MultiByteToWideChar(CP_UTF8, 0, utf8, -1, wide, chars);
        ::GlobalUnlock(memory);
    }
    return memory;
}

#if IMPLATFORM_APP_SUPPORT_DROP_FILE && IMPLATFORM_NATIVE_WINDOW
// The files of a drop, one File event each.
void ImPlatform_Native_NotifyDroppedFiles(void* drop, ImVec2 pos)
{
    const UINT count = ::DragQueryFileW((HDROP)drop, 0xFFFFFFFF, NULL, 0);
    for (UINT i = 0; i < count; ++i)
    {
        wchar_t wpath[32767];
        ::DragQueryFileW((HDROP)drop, i, wpath, 32767);
        char utf8path[32767 * 3];
        ::WideCharToMultiByte(CP_UTF8, 0, wpath, -1, utf8path, sizeof(utf8path), NULL, NULL);
        ImPlatform_NotifyDrop(ImPlatform_DropEvent_File, utf8path, pos);
    }
}

// Drags from other applications over the application's windows (OLE): reported when they enter, as they move, and
// when they drop their files and text or leave. One object serves the main window and Dear ImGui's platform windows.
struct ImPlatform_DropTarget_Win32 : IDropTarget
{
    bool bAccepted;     // The drag over the window carries files or text

    // The main window's client area, whichever window the drag is over: ImPlatform_NotifyDrop takes it from there
    static ImVec2 ClientPos(POINTL pt)
    {
        POINT p = { pt.x, pt.y };
        ::ScreenToClient((HWND)ImPlatform_Native_MainWindow(), &p);
        return ImVec2((float)p.x, (float)p.y);
    }
    static FORMATETC Format(CLIPFORMAT format)
    {
        const FORMATETC f = { format, NULL, DVASPECT_CONTENT, -1, TYMED_HGLOBAL };
        return f;
    }

    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID riid, void** object) override
    {
        const bool mine = IsEqualIID(riid, IID_IUnknown) || IsEqualIID(riid, IID_IDropTarget);
        *object = mine ? this : NULL;
        return mine ? S_OK : E_NOINTERFACE;
    }
    ULONG STDMETHODCALLTYPE AddRef() override { return 1; }     // Static storage: not counted
    ULONG STDMETHODCALLTYPE Release() override { return 1; }

    HRESULT STDMETHODCALLTYPE DragEnter(IDataObject* data, DWORD keys, POINTL pt, DWORD* effect) override
    {
        FORMATETC files = Format(CF_HDROP), text = Format(CF_UNICODETEXT);
        bAccepted = data->QueryGetData(&files) == S_OK || data->QueryGetData(&text) == S_OK;
        if (bAccepted)
            ImPlatform_NotifyDrop(ImPlatform_DropEvent_Begin, NULL, ClientPos(pt));
        return DragOver(keys, pt, effect);
    }
    HRESULT STDMETHODCALLTYPE DragOver(DWORD, POINTL pt, DWORD* effect) override
    {
        if (bAccepted)
            ImPlatform_NotifyDrop(ImPlatform_DropEvent_Position, NULL, ClientPos(pt));
        *effect = bAccepted ? DROPEFFECT_COPY : DROPEFFECT_NONE;
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE DragLeave() override
    {
        if (bAccepted)
            ImPlatform_NotifyDrop(ImPlatform_DropEvent_End, NULL, ImVec2(0.0f, 0.0f));
        bAccepted = false;
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE Drop(IDataObject* data, DWORD, POINTL pt, DWORD* effect) override
    {
        *effect = bAccepted ? DROPEFFECT_COPY : DROPEFFECT_NONE;
        if (!bAccepted)
            return S_OK;
        const ImVec2 pos = ClientPos(pt);
        FORMATETC files = Format(CF_HDROP), text = Format(CF_UNICODETEXT);
        STGMEDIUM medium;
        if (data->GetData(&files, &medium) == S_OK)
        {
            ImPlatform_Native_NotifyDroppedFiles(medium.hGlobal, pos);
            ::ReleaseStgMedium(&medium);
        }
        if (data->GetData(&text, &medium) == S_OK)
        {
            if (const wchar_t* wide = (const wchar_t*)::GlobalLock(medium.hGlobal))
            {
                ImVector<char> utf8;
                utf8.resize(::WideCharToMultiByte(CP_UTF8, 0, wide, -1, NULL, 0, NULL, NULL));
                ::WideCharToMultiByte(CP_UTF8, 0, wide, -1, utf8.Data, utf8.Size, NULL, NULL);
                ::GlobalUnlock(medium.hGlobal);
                if (utf8.Size > 1)
                    ImPlatform_NotifyDrop(ImPlatform_DropEvent_Text, utf8.Data, pos);
            }
            ::ReleaseStgMedium(&medium);
        }
        bAccepted = false;
        ImPlatform_NotifyDrop(ImPlatform_DropEvent_End, NULL, pos);
        return S_OK;
    }
};
static ImPlatform_DropTarget_Win32 g_DropTarget;
static bool           g_DropWanted = false;         // The application set a drop callback
static bool           g_DropOle = false;            // OleInitialize succeeded, to be undone
static ImVector<HWND> g_DropWindows;                // The windows seen while drops are wanted

void* ImPlatform_Native_GetDropTarget(void)
{
    return static_cast<IDropTarget*>(&g_DropTarget);
}

// Makes the main window and each platform window of Dear ImGui a drop target while drops are wanted, and no longer
// one when they are not.
static void ImPlatform_Native_SyncDrops()
{
    HWND main = (HWND)ImPlatform_Native_MainWindow();
    for (int i = g_DropWindows.Size - 1; i >= 0; --i)
        if (!g_DropWanted || !::IsWindow(g_DropWindows[i]))
        {
            if (::IsWindow(g_DropWindows[i]))
                ::RevokeDragDrop(g_DropWindows[i]);
            g_DropWindows.erase(&g_DropWindows[i]);
        }
    if (!g_DropWanted || !main)
        return;
    if (!g_DropOle)
        g_DropOle = SUCCEEDED(::OleInitialize(NULL));
    ImVector<HWND> windows;
    windows.push_back(main);
#ifdef IMGUI_HAS_VIEWPORT
    if (ImGui::GetCurrentContext() && (ImGui::GetIO().ConfigFlags & ImGuiConfigFlags_ViewportsEnable))
        for (ImGuiViewport* viewport : ImGui::GetPlatformIO().Viewports)
            if (viewport->PlatformHandleRaw && viewport->PlatformHandleRaw != (void*)main)
                windows.push_back((HWND)viewport->PlatformHandleRaw);
#endif
    for (HWND window : windows)
    {
        if (g_DropWindows.contains(window))
            continue;
        g_DropWindows.push_back(window);
        const bool registered = g_DropOle && SUCCEEDED(::RegisterDragDrop(window, &g_DropTarget));
#if IM_CURRENT_PLATFORM == IM_PLATFORM_WIN32
        // A thread in the multithreaded apartment has no OLE: files, at the release (WM_DROPFILES). GLFW and SDL2
        // keep their own handling of that message for this case.
        if (window == main)
            ::DragAcceptFiles(main, registered ? FALSE : TRUE);
#else
        (void)registered;
#endif
    }
}

void ImPlatform_Native_AcceptDrops(bool accept)
{
    g_DropWanted = accept;
#if IM_CURRENT_PLATFORM == IM_PLATFORM_WIN32
    if (!accept && ImPlatform_Native_MainWindow())
        ::DragAcceptFiles((HWND)ImPlatform_Native_MainWindow(), FALSE);
#endif
    ImPlatform_Native_SyncDrops();
}
#else
void* ImPlatform_Native_GetDropTarget(void) { return NULL; }
void ImPlatform_Native_AcceptDrops(bool) {}
#endif

// What is dragged out of the application lets go when no mouse button is held any more.
struct ImPlatform_DropSource_Win32 : IDropSource
{
    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID riid, void** object) override
    {
        const bool mine = IsEqualIID(riid, IID_IUnknown) || IsEqualIID(riid, IID_IDropSource);
        *object = mine ? this : NULL;
        return mine ? S_OK : E_NOINTERFACE;
    }
    ULONG STDMETHODCALLTYPE AddRef() override { return 1; }     // On the stack of ImPlatform_DragOut: not counted
    ULONG STDMETHODCALLTYPE Release() override { return 1; }
    HRESULT STDMETHODCALLTYPE QueryContinueDrag(BOOL escape, DWORD keys) override
    {
        return escape ? DRAGDROP_S_CANCEL : (keys & (MK_LBUTTON | MK_RBUTTON | MK_MBUTTON)) ? S_OK : DRAGDROP_S_DROP;
    }
    HRESULT STDMETHODCALLTYPE GiveFeedback(DWORD) override { return DRAGDROP_S_USEDEFAULTCURSORS; }
};
#endif // _WIN32

// ============================================================================
// System theme
// ============================================================================

#if IMPLATFORM_NATIVE_LINUX && !IMPLATFORM_NATIVE_SDL3
// The settings portal's org.freedesktop.appearance color-scheme (1: dark, otherwise light), asked over D-Bus.
static ImPlatform_SystemTheme ImPlatform_Linux_SystemTheme()
{
    typedef void* (*BusGet)(int, void*);
    typedef void (*SetExit)(void*, unsigned);
    typedef void* (*NewCall)(const char*, const char*, const char*, const char*);
    typedef unsigned (*AppendArgs)(void*, int, ...);
    typedef void* (*SendBlock)(void*, void*, int, void*);
    typedef void (*Unref)(void*);
    typedef unsigned (*IterInit)(void*, void*);
    typedef int (*IterType)(void*);
    typedef void (*IterRecurse)(void*, void*);
    typedef void (*IterBasic)(void*, void*);
    static void* lib = dlopen("libdbus-1.so.3", RTLD_LAZY);
    static void* bus = NULL;
    static int unanswered = 0;      // Calls the portal left without a reply: after three it is not asked again
    if (!lib || unanswered >= 3)
        return ImPlatform_SystemTheme_Unknown;
    const BusGet bus_get = (BusGet)dlsym(lib, "dbus_bus_get");
    const SetExit set_exit = (SetExit)dlsym(lib, "dbus_connection_set_exit_on_disconnect");
    const NewCall new_call = (NewCall)dlsym(lib, "dbus_message_new_method_call");
    const AppendArgs append_args = (AppendArgs)dlsym(lib, "dbus_message_append_args");
    const SendBlock send_block = (SendBlock)dlsym(lib, "dbus_connection_send_with_reply_and_block");
    const Unref unref = (Unref)dlsym(lib, "dbus_message_unref");
    const IterInit iter_init = (IterInit)dlsym(lib, "dbus_message_iter_init");
    const IterType iter_type = (IterType)dlsym(lib, "dbus_message_iter_get_arg_type");
    const IterRecurse iter_recurse = (IterRecurse)dlsym(lib, "dbus_message_iter_recurse");
    const IterBasic iter_basic = (IterBasic)dlsym(lib, "dbus_message_iter_get_basic");
    if (!bus_get || !set_exit || !new_call || !append_args || !send_block || !unref || !iter_init || !iter_type || !iter_recurse || !iter_basic)
        return ImPlatform_SystemTheme_Unknown;
    if (!bus && (bus = bus_get(0, NULL)) != NULL)   // 0: the session bus
        set_exit(bus, 0);                           // libdbus would end the process when the bus goes away
    if (!bus)
        return ImPlatform_SystemTheme_Unknown;
    void* call = new_call("org.freedesktop.portal.Desktop", "/org/freedesktop/portal/desktop", "org.freedesktop.portal.Settings", "Read");
    if (!call)
        return ImPlatform_SystemTheme_Unknown;
    const char* group = "org.freedesktop.appearance";
    const char* key = "color-scheme";
    append_args(call, 's', &group, 's', &key, 0);
    void* reply = send_block(bus, call, 200, NULL);     // Milliseconds
    unref(call);
    if (!reply)
    {
        unanswered++;
        return ImPlatform_SystemTheme_Unknown;
    }
    ImPlatform_SystemTheme theme = ImPlatform_SystemTheme_Unknown;
    struct { void* opaque[16]; } iter[4];   // A DBusMessageIter is smaller. The value comes as a variant in a variant.
    int depth = 0;
    if (iter_init(reply, &iter[0]))
    {
        for (; depth < 3 && iter_type(&iter[depth]) == 'v'; ++depth)
            iter_recurse(&iter[depth], &iter[depth + 1]);
        if (iter_type(&iter[depth]) == 'u')
        {
            unsigned scheme = 0;
            iter_basic(&iter[depth], &scheme);
            theme = scheme == 1 ? ImPlatform_SystemTheme_Dark : ImPlatform_SystemTheme_Light;
        }
    }
    unref(reply);
    return theme;
}
#endif

IMPLATFORM_API ImPlatform_SystemTheme ImPlatform_GetSystemTheme(void)
{
#if IMPLATFORM_NATIVE_SDL3
    const SDL_SystemTheme theme = SDL_GetSystemTheme();
    return theme == SDL_SYSTEM_THEME_DARK ? ImPlatform_SystemTheme_Dark : theme == SDL_SYSTEM_THEME_LIGHT ? ImPlatform_SystemTheme_Light : ImPlatform_SystemTheme_Unknown;
#elif defined(_WIN32)
    DWORD light = 1, size = sizeof(light);
    if (::RegGetValueW(HKEY_CURRENT_USER, L"Software\\Microsoft\\Windows\\CurrentVersion\\Themes\\Personalize", L"AppsUseLightTheme",
                       RRF_RT_REG_DWORD, NULL, &light, &size) != ERROR_SUCCESS)
        return ImPlatform_SystemTheme_Unknown;      // Before Windows 10 1607
    return light ? ImPlatform_SystemTheme_Light : ImPlatform_SystemTheme_Dark;
#elif IMPLATFORM_NATIVE_MACOS || IMPLATFORM_NATIVE_LINUX
    // Asked once a second at most (a round trip to the preferences daemon, or to the portal), whatever the call rate.
    static ImPlatform_SystemTheme theme = ImPlatform_SystemTheme_Unknown;
    static time_t asked = 0;
    const time_t now = time(NULL);
    if (now == asked)
        return theme;
    asked = now;
#if IMPLATFORM_NATIVE_MACOS
    // AppleInterfaceStyle is "Dark" in dark mode and absent in light mode
    CFPreferencesAppSynchronize(kCFPreferencesCurrentApplication);
    CFPropertyListRef style = CFPreferencesCopyAppValue(CFSTR("AppleInterfaceStyle"), kCFPreferencesCurrentApplication);
    const bool dark = style && CFGetTypeID(style) == CFStringGetTypeID() && CFStringCompare((CFStringRef)style, CFSTR("Dark"), 0) == kCFCompareEqualTo;
    if (style)
        CFRelease(style);
    theme = dark ? ImPlatform_SystemTheme_Dark : ImPlatform_SystemTheme_Light;
#else
    theme = ImPlatform_Linux_SystemTheme();
#endif
    return theme;
#else
    return ImPlatform_SystemTheme_Unknown;
#endif
}

// ============================================================================
// macOS: trackpad gestures, clipboard image
// ============================================================================

#if IMPLATFORM_NATIVE_MACOS
// AppKit's magnify and rotate events, seen before the window library's view receives them.
static void ImPlatform_Mac_WatchGestures()
{
    static bool watching = false;
    if (watching)
        return;
    watching = true;
    enum { Rotate = 18, Magnify = 30 };     // NSEventTypeRotate, NSEventTypeMagnify
    unsigned long long mask = 1ULL << Rotate;
#if IMPLATFORM_NATIVE_SDL3
#if SDL_VERSION_ATLEAST(3, 4, 0)
    const bool magnify = false;     // SDL reports the magnify events itself, as its pinch events
#else
    const bool magnify = true;
#endif
#else
    const bool magnify = true;
#endif
    if (magnify)
        mask |= 1ULL << Magnify;
    typedef id (^Handler)(id);
    const Handler handler = ^id(id event)
    {
        const unsigned long type = ((unsigned long (*)(id, SEL))objc_msgSend)(event, sel_registerName("type"));
        if (type == Magnify)
            ImPlatform_Touch_Zoom(1.0f + (float)((double (*)(id, SEL))objc_msgSend)(event, sel_registerName("magnification")));
        else if (type == Rotate)
            ImPlatform_Touch_Rotate(-((float (*)(id, SEL))objc_msgSend)(event, sel_registerName("rotation")));   // AppKit turns counterclockwise
        return event;
    };
    ((id (*)(Class, SEL, unsigned long long, Handler))objc_msgSend)(objc_getClass("NSEvent"), sel_registerName("addLocalMonitorForEventsMatchingMask:handler:"), mask, handler);
}

// The first PNG or TIFF item of the clipboard, decoded by ImageIO and drawn into RGBA8.
static bool ImPlatform_Native_ReadClipboardImage(ImVector<unsigned char>* rgba, int* width, int* height)
{
    PasteboardRef pasteboard = NULL;
    if (PasteboardCreate(kPasteboardClipboard, &pasteboard) != noErr)
        return false;
    PasteboardSynchronize(pasteboard);
    const CFStringRef flavors[2] = { CFSTR("public.png"), CFSTR("public.tiff") };
    CFDataRef data = NULL;
    ItemCount count = 0;
    PasteboardGetItemCount(pasteboard, &count);
    for (ItemCount i = 1; i <= count && !data; ++i)
    {
        PasteboardItemID item = NULL;
        if (PasteboardGetItemIdentifier(pasteboard, i, &item) != noErr)
            continue;
        for (int f = 0; f < 2 && !data; ++f)
            if (PasteboardCopyItemFlavorData(pasteboard, item, flavors[f], &data) != noErr)
                data = NULL;
    }
    CFRelease(pasteboard);
    if (!data)
        return false;
    bool ok = false;
    CGImageSourceRef source = CGImageSourceCreateWithData(data, NULL);
    CGImageRef image = source ? CGImageSourceCreateImageAtIndex(source, 0, NULL) : NULL;
    if (image)
    {
        const size_t w = CGImageGetWidth(image), h = CGImageGetHeight(image);
        rgba->resize((int)(w * h * 4));
        memset(rgba->Data, 0, w * h * 4);
        CGColorSpaceRef space = CGColorSpaceCreateWithName(kCGColorSpaceSRGB);
        CGContextRef context = CGBitmapContextCreate(rgba->Data, w, h, 8, w * 4, space, (uint32_t)kCGImageAlphaPremultipliedLast | (uint32_t)kCGBitmapByteOrder32Big);
        if (context)
        {
            CGContextDrawImage(context, CGRectMake(0, 0, (CGFloat)w, (CGFloat)h), image);
            CGContextRelease(context);
            for (size_t i = 3; i < w * h * 4; i += 4)
                rgba->Data[i] = 255;
            *width = (int)w;
            *height = (int)h;
            ok = true;
        }
        CGColorSpaceRelease(space);
        CGImageRelease(image);
    }
    if (source)
        CFRelease(source);
    CFRelease(data);
    return ok;
}

// The image as a PNG, the one item of the clipboard.
static bool ImPlatform_Native_WriteClipboardImage(const unsigned char* rgba, int width, int height)
{
    const size_t w = (size_t)width, h = (size_t)height;
    CGColorSpaceRef space = CGColorSpaceCreateWithName(kCGColorSpaceSRGB);
    CGDataProviderRef provider = CGDataProviderCreateWithData(NULL, rgba, w * h * 4, NULL);
    CGImageRef image = CGImageCreate(w, h, 8, 32, w * 4, space, (uint32_t)kCGImageAlphaLast | (uint32_t)kCGBitmapByteOrder32Big, provider, NULL, false, kCGRenderingIntentDefault);
    CFMutableDataRef png = CFDataCreateMutable(NULL, 0);
    CGImageDestinationRef destination = CGImageDestinationCreateWithData(png, CFSTR("public.png"), 1, NULL);
    bool ok = false;
    if (image && destination)
    {
        CGImageDestinationAddImage(destination, image, NULL);
        ok = CGImageDestinationFinalize(destination);
    }
    PasteboardRef pasteboard = NULL;
    if (ok && PasteboardCreate(kPasteboardClipboard, &pasteboard) == noErr)
    {
        PasteboardClear(pasteboard);
        PasteboardSynchronize(pasteboard);
        ok = PasteboardPutItemFlavor(pasteboard, (PasteboardItemID)1, CFSTR("public.png"), png, 0) == noErr;
        CFRelease(pasteboard);
    }
    else
        ok = false;
    if (destination)
        CFRelease(destination);
    CFRelease(png);
    CGImageRelease(image);
    CGDataProviderRelease(provider);
    CGColorSpaceRelease(space);
    return ok;
}
#endif // IMPLATFORM_NATIVE_MACOS

// ============================================================================
// Linux: PNG through libpng, the clipboard through SDL3 or X11
// ============================================================================

#if IMPLATFORM_NATIVE_LINUX
// libpng 1.6's png_image, for its simplified interface.
struct ImPlatform_PngImage
{
    void*    opaque;
    unsigned version, width, height, format, flags, colormap_entries, warning_or_error;
    char     message[64];
};

static void* ImPlatform_Png(const char* function)
{
    static void* lib = dlopen("libpng16.so.16", RTLD_LAZY);
    return lib ? dlsym(lib, function) : NULL;
}

static bool ImPlatform_PngDecode(const void* png, size_t size, ImVector<unsigned char>* rgba, int* width, int* height)
{
    typedef int (*BeginRead)(ImPlatform_PngImage*, const void*, size_t);
    typedef int (*FinishRead)(ImPlatform_PngImage*, const void*, void*, int, void*);
    typedef void (*Free)(ImPlatform_PngImage*);
    const BeginRead begin = (BeginRead)ImPlatform_Png("png_image_begin_read_from_memory");
    const FinishRead finish = (FinishRead)ImPlatform_Png("png_image_finish_read");
    const Free release = (Free)ImPlatform_Png("png_image_free");
    ImPlatform_PngImage image;
    memset(&image, 0, sizeof(image));
    image.version = 1;
    if (!begin || !finish || !release || !begin(&image, png, size))
        return false;
    image.format = 3;       // PNG_FORMAT_RGBA
    rgba->resize((int)(image.width * image.height * 4));
    *width = (int)image.width;
    *height = (int)image.height;
    if (finish(&image, NULL, rgba->Data, 0, NULL))
        return true;
    release(&image);
    return false;
}

static bool ImPlatform_PngEncode(const unsigned char* rgba, int width, int height, ImVector<unsigned char>* png)
{
    typedef int (*Write)(ImPlatform_PngImage*, void*, size_t*, int, const void*, int, const void*);
    const Write encode = (Write)ImPlatform_Png("png_image_write_to_memory");
    size_t bytes = 0;
    for (int pass = 0; encode && pass < 2; ++pass)  // The size, then the bytes
    {
        ImPlatform_PngImage image;
        memset(&image, 0, sizeof(image));
        image.version = 1;
        image.width = (unsigned)width;
        image.height = (unsigned)height;
        image.format = 3;   // PNG_FORMAT_RGBA
        png->resize((int)bytes);
        if (!encode(&image, pass ? png->Data : NULL, &bytes, 0, rgba, 0, NULL))
            return false;
    }
    png->resize((int)bytes);
    return encode != NULL;
}

// The PNG this application put on the clipboard: it is given to the applications that paste it for as long as this
// one runs and nothing else is copied.
static ImVector<unsigned char> g_ClipboardPng;
#endif // IMPLATFORM_NATIVE_LINUX

#if IMPLATFORM_NATIVE_X11
// Xlib, loaded at run time and declared here: its header defines names (None, Status, Bool) into every file after it.
typedef unsigned long ImPlatform_XID;   // Window, Atom, Time
union ImPlatform_XEvent
{
    int type;
    struct { int type; unsigned long serial; int send_event; void* display; ImPlatform_XID owner, requestor, selection, target, property, time; } request;  // XSelectionRequestEvent
    struct { int type; unsigned long serial; int send_event; void* display; ImPlatform_XID requestor, selection, target, property, time; } selection;       // XSelectionEvent
    struct { int type; unsigned long serial; int send_event; void* display; ImPlatform_XID window, atom, time; int state; } property;                       // XPropertyEvent
    struct { int type; unsigned long serial; int send_event; void* display; ImPlatform_XID window, message_type; int format; long l[5]; } client;           // XClientMessageEvent
    long pad[24];
};
enum { ImPlatform_XPropertyNotify = 28, ImPlatform_XSelectionClear = 29, ImPlatform_XSelectionRequest = 30, ImPlatform_XSelectionNotify = 31, ImPlatform_XClientMessage = 33 };

static struct
{
    void*          (*OpenDisplay)(const char*);
    ImPlatform_XID (*RootOf)(void*);        // XDefaultRootWindow: SDL2's headers bring Xlib's macro of the shorter name
    ImPlatform_XID (*CreateSimpleWindow)(void*, ImPlatform_XID, int, int, unsigned, unsigned, unsigned, unsigned long, unsigned long);
    int            (*SelectInput)(void*, ImPlatform_XID, long);
    ImPlatform_XID (*InternAtom)(void*, const char*, int);
    int            (*Pending)(void*);
    int            (*NextEvent)(void*, ImPlatform_XEvent*);
    int            (*ConvertSelection)(void*, ImPlatform_XID, ImPlatform_XID, ImPlatform_XID, ImPlatform_XID, ImPlatform_XID);
    int            (*GetWindowProperty)(void*, ImPlatform_XID, ImPlatform_XID, long, long, int, ImPlatform_XID, ImPlatform_XID*, int*, unsigned long*, unsigned long*, unsigned char**);
    int            (*Free)(void*);
    int            (*SetSelectionOwner)(void*, ImPlatform_XID, ImPlatform_XID, ImPlatform_XID);
    ImPlatform_XID (*GetSelectionOwner)(void*, ImPlatform_XID);
    int            (*ChangeProperty)(void*, ImPlatform_XID, ImPlatform_XID, ImPlatform_XID, int, int, const unsigned char*, int);
    int            (*SendEvent)(void*, ImPlatform_XID, int, long, ImPlatform_XEvent*);
    int            (*Flush)(void*);
    int            (*Sync)(void*, int);
    int            (*TranslateCoordinates)(void*, ImPlatform_XID, ImPlatform_XID, int, int, int*, int*, ImPlatform_XID*);
    int            (*DeleteProperty)(void*, ImPlatform_XID, ImPlatform_XID);
    int            (*QueryPointer)(void*, ImPlatform_XID, ImPlatform_XID*, ImPlatform_XID*, int*, int*, int*, int*, unsigned*);
    int            (*QueryKeymap)(void*, char*);
    unsigned char  (*KeysymToKeycode)(void*, unsigned long);
    int            (*(*SetErrorHandler)(int (*)(void*, void*)))(void*, void*);
    void*          display;
    ImPlatform_XID window, clipboard, png, targets, incr, property;
} g_X;

// A connection of this file's own, with a window that is never shown: the window library's event loop does not see
// its events, and answers nothing in its place.
static bool ImPlatform_X11_Open()
{
    static bool tried = false;
    if (tried)
        return g_X.display != NULL;
    tried = true;
    void* lib = dlopen("libX11.so.6", RTLD_LAZY);
    if (!lib)
        return false;
    bool ok = true;
#define IMPLATFORM_X_AS(name, symbol) { void* f = dlsym(lib, symbol); memcpy(&g_X.name, &f, sizeof(f)); ok = f && ok; }
#define IMPLATFORM_X(name) IMPLATFORM_X_AS(name, "X" #name)
    IMPLATFORM_X(OpenDisplay); IMPLATFORM_X_AS(RootOf, "XDefaultRootWindow"); IMPLATFORM_X(CreateSimpleWindow); IMPLATFORM_X(SelectInput);
    IMPLATFORM_X(InternAtom); IMPLATFORM_X(Pending); IMPLATFORM_X(NextEvent); IMPLATFORM_X(ConvertSelection);
    IMPLATFORM_X(GetWindowProperty); IMPLATFORM_X(Free); IMPLATFORM_X(SetSelectionOwner); IMPLATFORM_X(GetSelectionOwner);
    IMPLATFORM_X(ChangeProperty); IMPLATFORM_X(SendEvent); IMPLATFORM_X(Flush); IMPLATFORM_X(Sync);
    IMPLATFORM_X(SetErrorHandler); IMPLATFORM_X(TranslateCoordinates); IMPLATFORM_X(DeleteProperty); IMPLATFORM_X(QueryPointer);
    IMPLATFORM_X(QueryKeymap); IMPLATFORM_X(KeysymToKeycode);
#undef IMPLATFORM_X
#undef IMPLATFORM_X_AS
    void* display = ok ? g_X.OpenDisplay(NULL) : NULL;
    if (!display)
        return false;
    g_X.window = g_X.CreateSimpleWindow(display, g_X.RootOf(display), 0, 0, 1, 1, 0, 0, 0);
    g_X.SelectInput(display, g_X.window, 1L << 22);     // PropertyChangeMask: the chunks of an incremental transfer
    g_X.clipboard = g_X.InternAtom(display, "CLIPBOARD", 0);
    g_X.png = g_X.InternAtom(display, "image/png", 0);
    g_X.targets = g_X.InternAtom(display, "TARGETS", 0);
    g_X.incr = g_X.InternAtom(display, "INCR", 0);
    g_X.property = g_X.InternAtom(display, "IMPLATFORM_CLIPBOARD", 0);
    g_X.display = display;
    return true;
}

// Xlib ends the process on an error, and a window that asked for the clipboard can go away while it is answered:
// the errors are ignored while this connection is used. Its errors only arrive while it is read, which only happens
// here, so the handler of the window library is back in place for its own connection.
static int ImPlatform_X11_IgnoreError(void*, void*)
{
    return 0;
}
struct ImPlatform_X11_Errors
{
    int (*previous)(void*, void*);
    ImPlatform_X11_Errors() { previous = g_X.SetErrorHandler(ImPlatform_X11_IgnoreError); }
    ~ImPlatform_X11_Errors() { g_X.Sync(g_X.display, 0); g_X.SetErrorHandler(previous); }
};

// Data larger than this goes to the application that asks for it in increments (INCR), as the X11 conventions ask.
enum { ImPlatform_XIncrement = 256 * 1024 };
struct ImPlatform_XTransfer
{
    ImPlatform_XID       requestor, property, type;
    const unsigned char* data;
    int                  size, sent;
};
static ImVector<ImPlatform_XTransfer> g_XTransfers;

#if IMPLATFORM_APP_SUPPORT_DROP_FILE
// Drags over the main window (the XDND protocol). GLFW reports the dropped files only, SDL2 nothing before the
// release: the window's XdndProxy property sends the messages of a drag to this connection's window, which answers
// them in the window's place.
static struct
{
    ImPlatform_XID aware, proxy, enter, position, status, leave, drop, finished, selection, copy, type_list;
    ImPlatform_XID uri_list, utf8, text_utf8, text;
    ImPlatform_XID target;      // The window this connection answers for; 0 while it answers for none
    ImPlatform_XID source;      // The window the drag comes from
    ImPlatform_XID format;      // What the drag is asked for when it drops; 0 when it carries neither files nor text
    bool           wanted;      // The application set a drop callback
    ImVec2         pos;
} g_XDrop;


// What ImPlatform_DragOut is dragging: a URI list for the files, and the text.
static ImVector<char> g_XDragUris, g_XDragText;

static void ImPlatform_X11_DropAtoms()
{
    if (g_XDrop.enter)
        return;
#define IMPLATFORM_ATOM(member, name) g_XDrop.member = g_X.InternAtom(g_X.display, name, 0)
    IMPLATFORM_ATOM(aware, "XdndAware"); IMPLATFORM_ATOM(proxy, "XdndProxy"); IMPLATFORM_ATOM(enter, "XdndEnter");
    IMPLATFORM_ATOM(position, "XdndPosition"); IMPLATFORM_ATOM(status, "XdndStatus"); IMPLATFORM_ATOM(leave, "XdndLeave");
    IMPLATFORM_ATOM(drop, "XdndDrop"); IMPLATFORM_ATOM(finished, "XdndFinished"); IMPLATFORM_ATOM(selection, "XdndSelection");
    IMPLATFORM_ATOM(copy, "XdndActionCopy"); IMPLATFORM_ATOM(type_list, "XdndTypeList"); IMPLATFORM_ATOM(uri_list, "text/uri-list");
    IMPLATFORM_ATOM(utf8, "UTF8_STRING"); IMPLATFORM_ATOM(text_utf8, "text/plain;charset=utf-8"); IMPLATFORM_ATOM(text, "text/plain");
#undef IMPLATFORM_ATOM
}

static void ImPlatform_X11_DropMessage(const ImPlatform_XEvent* event);
#endif

// Answers an application that asks what this one put on the clipboard or is dragging out, gives the next increment of
// what it is reading, forgets the clipboard's image when another application copied, or follows a drag over the window.
static void ImPlatform_X11_Serve(const ImPlatform_XEvent* event)
{
#if IMPLATFORM_APP_SUPPORT_DROP_FILE
    if (event->type == ImPlatform_XClientMessage)
        ImPlatform_X11_DropMessage(event);
#endif
    if (event->type == ImPlatform_XSelectionClear && event->request.requestor == g_X.clipboard)    // A clear event has its selection where a request has its requestor
    {
        g_ClipboardPng.clear();
        g_XTransfers.clear();
    }
    if (event->type == ImPlatform_XPropertyNotify && event->property.state == 1)   // PropertyDelete: the increment was read
        for (int i = 0; i < g_XTransfers.Size; ++i)
        {
            ImPlatform_XTransfer& transfer = g_XTransfers[i];
            if (transfer.requestor != event->property.window || transfer.property != event->property.atom)
                continue;
            const int left = transfer.size - transfer.sent;
            const int bytes = left < ImPlatform_XIncrement ? left : (int)ImPlatform_XIncrement;
            g_X.ChangeProperty(g_X.display, transfer.requestor, transfer.property, transfer.type, 8, 0, transfer.data + transfer.sent, bytes);
            g_X.Flush(g_X.display);
            transfer.sent += bytes;
            if (bytes == 0)     // The empty increment ends the transfer
            {
                if (transfer.requestor != g_X.window)
                    g_X.SelectInput(g_X.display, transfer.requestor, 0);
                g_XTransfers.erase(&transfer);
            }
            break;
        }
    if (event->type != ImPlatform_XSelectionRequest)
        return;
    ImPlatform_XEvent reply;
    memset(&reply, 0, sizeof(reply));
    reply.selection.type = ImPlatform_XSelectionNotify;
    reply.selection.requestor = event->request.requestor;
    reply.selection.selection = event->request.selection;
    reply.selection.target = event->request.target;
    reply.selection.time = event->request.time;
    const ImPlatform_XID requestor = event->request.requestor, target = event->request.target;
    const ImPlatform_XID property = event->request.property ? event->request.property : target;
    const unsigned char* data = NULL;
    int size = 0;
    if (event->request.selection == g_X.clipboard && target == g_X.png)
    {
        data = g_ClipboardPng.Data;
        size = g_ClipboardPng.Size;
    }
#if IMPLATFORM_APP_SUPPORT_DROP_FILE
    else if (g_XDrop.selection && event->request.selection == g_XDrop.selection)
    {
        const bool uris = target == g_XDrop.uri_list;
        if (uris || target == g_XDrop.utf8 || target == g_XDrop.text_utf8 || target == g_XDrop.text)
        {
            data = (const unsigned char*)(uris ? g_XDragUris.Data : g_XDragText.Data);
            size = uris ? g_XDragUris.Size : g_XDragText.Size;
        }
    }
#endif
    if (event->request.selection == g_X.clipboard && target == g_X.targets)
    {
        const ImPlatform_XID targets[2] = { g_X.targets, g_X.png };
        g_X.ChangeProperty(g_X.display, requestor, property, 4, 32, 0, (const unsigned char*)targets, 2);   // XA_ATOM, PropModeReplace
        reply.selection.property = property;
    }
    else if (data && size > 0)
    {
        if (size <= ImPlatform_XIncrement)
            g_X.ChangeProperty(g_X.display, requestor, property, target, 8, 0, data, size);
        else
        {
            // The property announces the size; each time the requestor deletes it, the next increment replaces it
            const long announced = size;
            const ImPlatform_XTransfer transfer = { requestor, property, target, data, size, 0 };
            if (requestor != g_X.window)
                g_X.SelectInput(g_X.display, requestor, 1L << 22);     // PropertyChangeMask
            g_X.ChangeProperty(g_X.display, requestor, property, g_X.incr, 32, 0, (const unsigned char*)&announced, 1);
            g_XTransfers.push_back(transfer);
        }
        reply.selection.property = property;
    }
    g_X.SendEvent(g_X.display, requestor, 0, 0, &reply);
    g_X.Flush(g_X.display);
}

// Waits for the answer to this file's own request (the selection notification, or a new value of its property),
// answering the other events. Returns false after a second without it.
static bool ImPlatform_X11_Wait(int type, ImPlatform_XEvent* event)
{
    for (int ms = 0; ms < 1000; ++ms)
    {
        while (g_X.Pending(g_X.display))
        {
            g_X.NextEvent(g_X.display, event);
            if (event->type == type && (type != ImPlatform_XPropertyNotify
                || (event->property.state == 0 && event->property.window == g_X.window && event->property.atom == g_X.property)))     // PropertyNewValue
                return true;
            ImPlatform_X11_Serve(event);
        }
        usleep(1000);
    }
    return false;
}

// The data of a selection (the clipboard's PNG, a drag's files), whole or in the increments large data comes in.
static bool ImPlatform_X11_ReadSelection(ImPlatform_XID selection, ImPlatform_XID target, ImPlatform_XID time, ImVector<unsigned char>* out)
{
    ImPlatform_XEvent event;
    g_X.ConvertSelection(g_X.display, selection, target, g_X.property, g_X.window, time);
    if (!ImPlatform_X11_Wait(ImPlatform_XSelectionNotify, &event) || !event.selection.property)
        return false;
    for (bool incremental = false;;)
    {
        ImPlatform_XID type = 0;
        int format = 0;
        unsigned long count = 0, left = 0;
        unsigned char* data = NULL;
        if (g_X.GetWindowProperty(g_X.display, g_X.window, g_X.property, 0, 0x1fffffff, 1, 0, &type, &format, &count, &left, &data) != 0)
            return false;
        const bool announce = type == g_X.incr && !incremental;     // The owner announces increments: the data follows
        if (!announce && format == 8 && count > 0)
        {
            const int at = out->Size;
            out->resize(at + (int)count);
            memcpy(out->Data + at, data, count);
        }
        if (data)
            g_X.Free(data);
        if (announce)
            incremental = true;
        else if (!incremental || count == 0)    // Whole in one property, or the empty increment that ends the transfer
            return out->Size > 0;
        if (!ImPlatform_X11_Wait(ImPlatform_XPropertyNotify, &event))
            return false;
    }
}

#if IMPLATFORM_APP_SUPPORT_DROP_FILE
// Answers the source of the drag: XdndStatus while it moves, XdndFinished once it dropped.
static void ImPlatform_X11_DropReply(ImPlatform_XID message, bool accepted)
{
    ImPlatform_XEvent reply;
    memset(&reply, 0, sizeof(reply));
    reply.client.type = ImPlatform_XClientMessage;
    reply.client.window = g_XDrop.source;
    reply.client.message_type = message;
    reply.client.format = 32;
    reply.client.l[0] = (long)g_XDrop.target;
    reply.client.l[1] = accepted ? 1 : 0;
    reply.client.l[message == g_XDrop.status ? 4 : 2] = accepted ? (long)g_XDrop.copy : 0;     // The action taken
    g_X.SendEvent(g_X.display, g_XDrop.source, 0, 0, &reply);
    g_X.Flush(g_X.display);
}

// What a drag dropped: the lines of a URI list (a File event per file, a Text event per link), or a text.
static void ImPlatform_X11_NotifyDropped(char* data, bool uris)
{
    if (!uris)
    {
        if (data[0])
            ImPlatform_NotifyDrop(ImPlatform_DropEvent_Text, data, g_XDrop.pos);
        return;
    }
    for (char* line = data; *line;)
    {
        char* end = line;
        while (*end && *end != '\r' && *end != '\n')
            ++end;
        char* next = end;
        while (*next == '\r' || *next == '\n')
            ++next;
        *end = 0;
        char* path = strncmp(line, "file://", 7) == 0 ? strchr(line + 7, '/') : NULL;   // After the host name, empty as a rule
        if (path)
        {
            char* out = path;
            for (const char* in = path; *in; ++in)      // %XX is a byte
            {
                unsigned value = 0;
                if (in[0] == '%' && in[1] && in[2] && sscanf(in + 1, "%2x", &value) == 1)
                {
                    *out++ = (char)value;
                    in += 2;
                }
                else
                    *out++ = *in;
            }
            *out = 0;
            ImPlatform_NotifyDrop(ImPlatform_DropEvent_File, path, g_XDrop.pos);
        }
        else if (line[0] && line[0] != '#')
            ImPlatform_NotifyDrop(ImPlatform_DropEvent_Text, line, g_XDrop.pos);    // A link: its URL
        line = next;
    }
}

static void ImPlatform_X11_DropMessage(const ImPlatform_XEvent* event)
{
    const ImPlatform_XID message = event->client.message_type;
    const long* l = event->client.l;
    if (message == g_XDrop.enter)
    {
        // Up to three types come in the message; more are in a property of the source
        ImPlatform_XID types[64];
        int count = 0;
        g_XDrop.source = (ImPlatform_XID)l[0];
        if (l[1] & 1)
        {
            ImPlatform_XID type = 0;
            int format = 0;
            unsigned long listed = 0, left = 0;
            unsigned char* data = NULL;
            if (g_X.GetWindowProperty(g_X.display, g_XDrop.source, g_XDrop.type_list, 0, 64, 0, 4, &type, &format, &listed, &left, &data) == 0 && data)    // XA_ATOM
            {
                for (; format == 32 && count < (int)listed && count < 64; ++count)
                    types[count] = ((const ImPlatform_XID*)data)[count];
                g_X.Free(data);
            }
        }
        else
            for (int i = 2; i < 5; ++i)
                if (l[i])
                    types[count++] = (ImPlatform_XID)l[i];
        // Files and links first, then text in the best encoding the drag offers
        const ImPlatform_XID formats[4] = { g_XDrop.uri_list, g_XDrop.utf8, g_XDrop.text_utf8, g_XDrop.text };
        g_XDrop.format = 0;
        for (int f = 0; f < 4 && !g_XDrop.format; ++f)
            for (int i = 0; i < count; ++i)
                if (types[i] == formats[f])
                    g_XDrop.format = formats[f];
        if (g_XDrop.format)
            ImPlatform_NotifyDrop(ImPlatform_DropEvent_Begin, NULL, g_XDrop.pos);
    }
    else if (message == g_XDrop.position)
    {
        int x = 0, y = 0;
        ImPlatform_XID child = 0;
        g_XDrop.source = (ImPlatform_XID)l[0];
        g_X.TranslateCoordinates(g_X.display, g_X.RootOf(g_X.display), g_XDrop.target, (short)(l[2] >> 16), (short)(l[2] & 0xffff), &x, &y, &child);
        g_XDrop.pos = ImVec2((float)x, (float)y);
        if (g_XDrop.format)
            ImPlatform_NotifyDrop(ImPlatform_DropEvent_Position, NULL, g_XDrop.pos);
        ImPlatform_X11_DropReply(g_XDrop.status, g_XDrop.format != 0);
    }
    else if (message == g_XDrop.leave)
    {
        if (g_XDrop.format)
            ImPlatform_NotifyDrop(ImPlatform_DropEvent_End, NULL, g_XDrop.pos);
        g_XDrop.format = 0;
    }
    else if (message == g_XDrop.drop)
    {
        const ImPlatform_XID format = g_XDrop.format;
        g_XDrop.source = (ImPlatform_XID)l[0];
        g_XDrop.format = 0;     // Messages of another drag may come while this one is read
        ImVector<unsigned char> data;
        if (format && ImPlatform_X11_ReadSelection(g_XDrop.selection, format, (ImPlatform_XID)l[2], &data))
        {
            data.push_back(0);
            ImPlatform_X11_NotifyDropped((char*)data.Data, format == g_XDrop.uri_list);
        }
        if (format)
            ImPlatform_NotifyDrop(ImPlatform_DropEvent_End, NULL, g_XDrop.pos);
        ImPlatform_X11_DropReply(g_XDrop.finished, format != 0);
    }
}

// Stands for the main window in the drags over it while a drop callback is set, and no longer when none is.
static void ImPlatform_X11_WatchDrops()
{
    const ImPlatform_XID window = g_XDrop.wanted ? (ImPlatform_XID)ImPlatform_App_GetX11Window() : 0;
    if (window == g_XDrop.target || !ImPlatform_X11_Open())
        return;
    ImPlatform_X11_Errors ignored;
    ImPlatform_X11_DropAtoms();
    if (g_XDrop.target)
        g_X.DeleteProperty(g_X.display, g_XDrop.target, g_XDrop.proxy);
    g_XDrop.target = window;
    if (window)
    {
        // The window says where its drags go; the proxy names itself, which is how a source tells it is one
        const long version = 5;
        g_X.ChangeProperty(g_X.display, g_X.window, g_XDrop.aware, 4, 32, 0, (const unsigned char*)&version, 1);       // XA_ATOM
        g_X.ChangeProperty(g_X.display, g_X.window, g_XDrop.proxy, 33, 32, 0, (const unsigned char*)&g_X.window, 1);   // XA_WINDOW
        g_X.ChangeProperty(g_X.display, window, g_XDrop.proxy, 33, 32, 0, (const unsigned char*)&g_X.window, 1);
    }
    g_X.Flush(g_X.display);
}

// One 32-bit property of a window (a window id, a protocol version). Returns 0 when the window does not have it.
static long ImPlatform_X11_Property(ImPlatform_XID window, ImPlatform_XID property)
{
    ImPlatform_XID type = 0;
    int format = 0;
    unsigned long count = 0, left = 0;
    unsigned char* data = NULL;
    long value = 0;
    if (g_X.GetWindowProperty(g_X.display, window, property, 0, 1, 0, 0, &type, &format, &count, &left, &data) == 0 && data)
    {
        if (format == 32 && count == 1)
            value = *(const long*)data;
        g_X.Free(data);
    }
    return value;
}

// A message of the drag this application makes, to the window it is over (or to that window's proxy).
static void ImPlatform_X11_DragMessage(ImPlatform_XID window, ImPlatform_XID to, ImPlatform_XID message, long l1, long l2, long l3, long l4)
{
    ImPlatform_XEvent event;
    memset(&event, 0, sizeof(event));
    event.client.type = ImPlatform_XClientMessage;
    event.client.window = window;
    event.client.message_type = message;
    event.client.format = 32;
    event.client.l[0] = (long)g_X.window;
    event.client.l[1] = l1;
    event.client.l[2] = l2;
    event.client.l[3] = l3;
    event.client.l[4] = l4;
    g_X.SendEvent(g_X.display, to, 0, 0, &event);
    g_X.Flush(g_X.display);
}

// The drag out of the application, as the source of the XDND protocol: the pointer is followed while a button is
// held, the window under it is told the drag enters, moves and leaves, and takes the data when the button is released.
static bool ImPlatform_X11_DragOut(const char* const* file_paths, int file_count, const char* text)
{
    if (!ImPlatform_X11_Open())
        return false;
    ImPlatform_X11_Errors ignored;
    ImPlatform_X11_DropAtoms();
    g_XDragUris.clear();
    g_XDragText.clear();
    for (int i = 0; i < file_count; ++i)
    {
        for (const char* c = "file://"; *c; ++c)
            g_XDragUris.push_back(*c);
        for (const unsigned char* c = (const unsigned char*)file_paths[i]; *c; ++c)    // Bytes outside the unreserved set are %XX
            if ((*c >= 'a' && *c <= 'z') || (*c >= 'A' && *c <= 'Z') || (*c >= '0' && *c <= '9') || strchr("-._~/", *c))
                g_XDragUris.push_back((char)*c);
            else
            {
                char hex[4];
                snprintf(hex, sizeof(hex), "%%%02X", *c);
                g_XDragUris.push_back(hex[0]);
                g_XDragUris.push_back(hex[1]);
                g_XDragUris.push_back(hex[2]);
            }
        g_XDragUris.push_back('\r');
        g_XDragUris.push_back('\n');
    }
    for (const char* c = text ? text : ""; *c; ++c)
        g_XDragText.push_back(*c);
    if (g_XDragUris.Size == 0 && g_XDragText.Size == 0)
        return false;
    g_X.SetSelectionOwner(g_X.display, g_XDrop.selection, g_X.window, 0);

    const ImPlatform_XID root = g_X.RootOf(g_X.display);
    const unsigned char escape = g_X.KeysymToKeycode(g_X.display, 0xff1b);     // XK_Escape
    ImPlatform_XID over = 0, to = 0;    // The window under the pointer that takes drags, and where its messages go
    long version = 0;
    int last_x = 0, last_y = 0;
    bool accepted = false, dropped = false;
    for (;;)
    {
        ImPlatform_XID root_seen = 0, child = 0;
        int rx = 0, ry = 0, wx = 0, wy = 0;
        unsigned buttons = 0;
        char keys[32] = {};
        g_X.QueryPointer(g_X.display, root, &root_seen, &child, &rx, &ry, &wx, &wy, &buttons);
        g_X.QueryKeymap(g_X.display, keys);
        const bool cancelled = (keys[escape / 8] & (1 << (escape % 8))) != 0;
        // The deepest window under the pointer that says it takes drags, itself or through a proxy
        ImPlatform_XID found = 0, found_to = 0, window = root;
        long found_version = 0;
        for (int depth = 0; depth < 32 && !found; ++depth)
        {
            int x = 0, y = 0;
            if (!g_X.TranslateCoordinates(g_X.display, root, window, rx, ry, &x, &y, &child) || !child)
                break;
            window = child;
            const ImPlatform_XID proxy = (ImPlatform_XID)ImPlatform_X11_Property(window, g_XDrop.proxy);
            const ImPlatform_XID asked = proxy && (ImPlatform_XID)ImPlatform_X11_Property(proxy, g_XDrop.proxy) == proxy ? proxy : window;
            found_version = ImPlatform_X11_Property(asked, g_XDrop.aware);
            if (found_version > 0)
            {
                found = window;
                found_to = asked;
            }
        }
        if (cancelled)
            found = 0;
        const bool moved = found != over || rx != last_x || ry != last_y;
        last_x = rx;
        last_y = ry;
        if (found != over)
        {
            if (over)
                ImPlatform_X11_DragMessage(over, to, g_XDrop.leave, 0, 0, 0, 0);
            over = found;
            to = found_to;
            version = found_version < 5 ? found_version : 5;
            accepted = false;
            if (over)
                ImPlatform_X11_DragMessage(over, to, g_XDrop.enter, version << 24, g_XDragUris.Size ? (long)g_XDrop.uri_list : (long)g_XDrop.utf8,
                                           g_XDragUris.Size && g_XDragText.Size ? (long)g_XDrop.utf8 : g_XDragText.Size ? (long)g_XDrop.text : 0, 0);
        }
        if (over && moved)
            ImPlatform_X11_DragMessage(over, to, g_XDrop.position, 0, ((long)rx << 16) | (long)(ry & 0xffff), 0, (long)g_XDrop.copy);
        // Its answer, and whatever else arrives meanwhile (a window of this application under the pointer, served by
        // this same connection, included)
        const bool released = (buttons & (0x100 | 0x200 | 0x400)) == 0;     // Button1Mask, Button2Mask, Button3Mask
        for (int ms = 0; ms < (released && over && !accepted ? 200 : 10); ++ms)
        {
            ImPlatform_XEvent event;
            while (g_X.Pending(g_X.display))
            {
                g_X.NextEvent(g_X.display, &event);
                if (event.type == ImPlatform_XClientMessage && event.client.message_type == g_XDrop.status && (ImPlatform_XID)event.client.l[0] == over)
                    accepted = (event.client.l[1] & 1) != 0;
                else
                    ImPlatform_X11_Serve(&event);
            }
            if (accepted && released)
                break;
            usleep(1000);
        }
        if (!released && !cancelled)
            continue;
        if (over && accepted && !cancelled)
        {
            ImPlatform_XEvent event;
            ImPlatform_X11_DragMessage(over, to, g_XDrop.drop, 0, 0, 0, 0);
            // The target asks for the data, then says it is done (the protocol's version 5 also says whether it took it)
            for (int ms = 0; ms < 3000 && !dropped; ++ms)
            {
                while (g_X.Pending(g_X.display) && !dropped)
                {
                    g_X.NextEvent(g_X.display, &event);
                    if (event.type == ImPlatform_XClientMessage && event.client.message_type == g_XDrop.finished)
                        dropped = version < 5 || (event.client.l[1] & 1) != 0;
                    else
                        ImPlatform_X11_Serve(&event);
                }
                usleep(1000);
            }
        }
        else if (over)
            ImPlatform_X11_DragMessage(over, to, g_XDrop.leave, 0, 0, 0, 0);
        break;
    }
    g_XTransfers.clear();
    g_XDragUris.clear();
    g_XDragText.clear();
    return dropped;
}
#endif // IMPLATFORM_APP_SUPPORT_DROP_FILE
#endif // IMPLATFORM_NATIVE_X11

#ifndef _WIN32
void ImPlatform_Native_AcceptDrops(bool accept)
{
#if IMPLATFORM_NATIVE_X11 && IMPLATFORM_APP_SUPPORT_DROP_FILE
    g_XDrop.wanted = accept;    // Applied by ImPlatform_Native_Pump, once the window exists
#else
    (void)accept;
#endif
}
#endif

#if IMPLATFORM_NATIVE_LINUX
#if IMPLATFORM_NATIVE_SDL3
static const void* SDLCALL ImPlatform_SDL3_ClipboardPng(void*, const char*, size_t* size)
{
    *size = (size_t)g_ClipboardPng.Size;
    return g_ClipboardPng.Data;
}
#endif

static bool ImPlatform_Native_ReadClipboardImage(ImVector<unsigned char>* rgba, int* width, int* height)
{
#if IMPLATFORM_NATIVE_SDL3
    size_t size = 0;
    void* png = SDL_GetClipboardData("image/png", &size);
    const bool ok = png && size > 0 && ImPlatform_PngDecode(png, size, rgba, width, height);
    SDL_free(png);
    return ok;
#elif IMPLATFORM_NATIVE_X11
    ImVector<unsigned char> png;
    if (!ImPlatform_X11_Open())
        return false;
    ImPlatform_X11_Errors ignored;
    return ImPlatform_X11_ReadSelection(g_X.clipboard, g_X.png, 0, &png) && ImPlatform_PngDecode(png.Data, (size_t)png.Size, rgba, width, height);
#else
    (void)rgba; (void)width; (void)height;
    return false;
#endif
}

static bool ImPlatform_Native_WriteClipboardImage(const unsigned char* rgba, int width, int height)
{
#if IMPLATFORM_NATIVE_SDL3
    const char* types[1] = { "image/png" };
    return ImPlatform_PngEncode(rgba, width, height, &g_ClipboardPng) && SDL_SetClipboardData(ImPlatform_SDL3_ClipboardPng, NULL, NULL, types, 1);
#elif IMPLATFORM_NATIVE_X11
    if (!ImPlatform_X11_Open() || !ImPlatform_PngEncode(rgba, width, height, &g_ClipboardPng))
        return false;
    ImPlatform_X11_Errors ignored;
    g_XTransfers.clear();   // An application still reading the previous image gets no more of it
    g_X.SetSelectionOwner(g_X.display, g_X.clipboard, g_X.window, 0);   // CurrentTime
    g_X.Flush(g_X.display);
    return g_X.GetSelectionOwner(g_X.display, g_X.clipboard) == g_X.window;
#else
    (void)rgba; (void)width; (void)height;
    return false;
#endif
}
#endif // IMPLATFORM_NATIVE_LINUX

// What the system libraries need between two frames (ImPlatform_PlatformEvents).
#if IMPLATFORM_NATIVE_LINUX && IMPLATFORM_APP_SUPPORT_FILE_DIALOG
static void ImPlatform_Portal_Pump();
#endif
#if IMPLATFORM_APP_SUPPORT_WINDOW_STATE
static void ImPlatform_ColorProfile_Pump();
#endif

void ImPlatform_Native_Pump(void)
{
#if IMPLATFORM_APP_SUPPORT_WINDOW_STATE
    ImPlatform_ColorProfile_Pump();
#endif
#if IMPLATFORM_NATIVE_LINUX && IMPLATFORM_APP_SUPPORT_FILE_DIALOG
    ImPlatform_Portal_Pump();
#endif
#if defined(_WIN32)
#if IMPLATFORM_NATIVE_WINDOW
#if IM_CURRENT_PLATFORM != IM_PLATFORM_WIN32
    HWND main = (HWND)ImPlatform_Native_MainWindow();
    if (main && main != g_NativeHooked)
    {
        g_NativeNextProc = (WNDPROC)::SetWindowLongPtrW(main, GWLP_WNDPROC, (LONG_PTR)ImPlatform_Native_WndProc);
        g_NativeHooked = main;
    }
#endif
#if IMPLATFORM_APP_SUPPORT_DROP_FILE
    if (g_DropWanted || g_DropWindows.Size > 0)
        ImPlatform_Native_SyncDrops();      // Dear ImGui's platform windows come and go
#endif
#endif
#elif IMPLATFORM_NATIVE_MACOS
    ImPlatform_Mac_WatchGestures();
#elif IMPLATFORM_NATIVE_X11
#if IMPLATFORM_APP_SUPPORT_DROP_FILE
    ImPlatform_X11_WatchDrops();
#endif
    if (g_X.display && g_X.Pending(g_X.display))
    {
        ImPlatform_X11_Errors ignored;
        ImPlatform_XEvent event;
        while (g_X.Pending(g_X.display))
        {
            g_X.NextEvent(g_X.display, &event);
            ImPlatform_X11_Serve(&event);
        }
    }
#endif
}

// Before the main window is destroyed.
void ImPlatform_Native_Shutdown(void)
{
#if defined(_WIN32) && IMPLATFORM_NATIVE_WINDOW
#if IMPLATFORM_APP_SUPPORT_DROP_FILE
    g_DropWanted = false;
    ImPlatform_Native_SyncDrops();
    if (g_DropOle)
        ::OleUninitialize();
    g_DropOle = false;
#endif
#if IM_CURRENT_PLATFORM != IM_PLATFORM_WIN32
    // Dear ImGui's GLFW backend puts GLFW's own procedure back when it shuts down: this one is then already out
    if (g_NativeHooked && ::IsWindow(g_NativeHooked) && (WNDPROC)::GetWindowLongPtrW(g_NativeHooked, GWLP_WNDPROC) == ImPlatform_Native_WndProc)
        ::SetWindowLongPtrW(g_NativeHooked, GWLP_WNDPROC, (LONG_PTR)g_NativeNextProc);
    g_NativeHooked = NULL;
#endif
#endif
}

// ============================================================================
// Clipboard image
// ============================================================================

IMPLATFORM_API bool ImPlatform_SupportsClipboardImage(void)
{
#if defined(_WIN32) || IMPLATFORM_NATIVE_MACOS
    return true;
#elif IMPLATFORM_NATIVE_SDL3 && IMPLATFORM_NATIVE_LINUX
    return ImPlatform_Png("png_image_write_to_memory") != NULL;
#elif IMPLATFORM_NATIVE_X11
    return ImPlatform_Png("png_image_write_to_memory") != NULL && ImPlatform_X11_Open();
#else
    return false;
#endif
}

#ifdef _WIN32

IMPLATFORM_API bool ImPlatform_SetClipboardImage(const unsigned char* rgba, int width, int height)
{
    if (!rgba || width <= 0 || height <= 0)
        return false;
    const size_t bytes = (size_t)width * (size_t)height * 4;
    HGLOBAL memory = ::GlobalAlloc(GMEM_MOVEABLE, sizeof(BITMAPINFOHEADER) + bytes);
    BITMAPINFOHEADER* header = memory ? (BITMAPINFOHEADER*)::GlobalLock(memory) : NULL;
    if (!header)
        return false;
    memset(header, 0, sizeof(*header));
    header->biSize = sizeof(*header);
    header->biWidth = width;
    header->biHeight = height;      // Rows bottom-up, the form every application reads
    header->biPlanes = 1;
    header->biBitCount = 32;
    header->biCompression = BI_RGB;
    header->biSizeImage = (DWORD)bytes;
    unsigned char* bgra = (unsigned char*)(header + 1);
    for (int y = height - 1; y >= 0; --y)
    {
        const unsigned char* src = rgba + (size_t)y * (size_t)width * 4;
        for (int x = 0; x < width; ++x, src += 4, bgra += 4)
        {
            bgra[0] = src[2];
            bgra[1] = src[1];
            bgra[2] = src[0];
            bgra[3] = src[3];
        }
    }
    ::GlobalUnlock(memory);
    bool ok = false;
    if (::OpenClipboard(NULL))
    {
        ::EmptyClipboard();
        ok = ::SetClipboardData(CF_DIB, memory) != NULL;    // The clipboard owns the memory from here
        ::CloseClipboard();
    }
    if (!ok)
        ::GlobalFree(memory);
    return ok;
}

// The bitmap on the clipboard: its size (rgba NULL), or its pixels when it has the size given.
static bool ImPlatform_ClipboardBitmap(unsigned char* rgba, int* width, int* height)
{
    if (!width || !height || !::OpenClipboard(NULL))
        return false;
    bool ok = false;
    BITMAP info;
    HBITMAP bitmap = (HBITMAP)::GetClipboardData(CF_BITMAP);    // Windows makes it from whichever bitmap format is there
    if (bitmap && ::GetObjectW(bitmap, sizeof(info), &info))
    {
        if (!rgba)
        {
            *width = info.bmWidth;
            *height = info.bmHeight;
            ok = true;
        }
        else if (*width == info.bmWidth && *height == info.bmHeight)
        {
            BITMAPINFO bi;
            memset(&bi, 0, sizeof(bi));
            bi.bmiHeader.biSize = sizeof(bi.bmiHeader);
            bi.bmiHeader.biWidth = info.bmWidth;
            bi.bmiHeader.biHeight = -info.bmHeight;     // Rows top-down
            bi.bmiHeader.biPlanes = 1;
            bi.bmiHeader.biBitCount = 32;
            bi.bmiHeader.biCompression = BI_RGB;
            HDC dc = ::GetDC(NULL);
            ok = ::GetDIBits(dc, bitmap, 0, (UINT)info.bmHeight, rgba, &bi, DIB_RGB_COLORS) == info.bmHeight;
            ::ReleaseDC(NULL, dc);
            for (unsigned char* p = rgba, *end = rgba + (size_t)info.bmWidth * (size_t)info.bmHeight * 4; ok && p < end; p += 4)
            {
                const unsigned char blue = p[0];
                p[0] = p[2];
                p[2] = blue;
                p[3] = 255;
            }
        }
    }
    ::CloseClipboard();
    return ok;
}

IMPLATFORM_API bool ImPlatform_GetClipboardImageSize(int* width, int* height)
{
    return ImPlatform_ClipboardBitmap(NULL, width, height);
}

IMPLATFORM_API bool ImPlatform_GetClipboardImage(unsigned char* rgba, int width, int height)
{
    return rgba && ImPlatform_ClipboardBitmap(rgba, &width, &height);
}

#elif IMPLATFORM_NATIVE_MACOS || IMPLATFORM_NATIVE_LINUX

// The image ImPlatform_GetClipboardImageSize() read, kept for the ImPlatform_GetClipboardImage() that follows it:
// these clipboards hold an encoded image, decoded once.
static ImVector<unsigned char> g_ClipboardImage;
static int g_ClipboardImageSize[2] = { 0, 0 };

IMPLATFORM_API bool ImPlatform_SetClipboardImage(const unsigned char* rgba, int width, int height)
{
    return rgba && width > 0 && height > 0 && ImPlatform_Native_WriteClipboardImage(rgba, width, height);
}

IMPLATFORM_API bool ImPlatform_GetClipboardImageSize(int* width, int* height)
{
    g_ClipboardImage.clear();
    if (!width || !height || !ImPlatform_Native_ReadClipboardImage(&g_ClipboardImage, &g_ClipboardImageSize[0], &g_ClipboardImageSize[1]))
        return false;
    *width = g_ClipboardImageSize[0];
    *height = g_ClipboardImageSize[1];
    return true;
}

IMPLATFORM_API bool ImPlatform_GetClipboardImage(unsigned char* rgba, int width, int height)
{
    if (!rgba || g_ClipboardImage.Size == 0 || width != g_ClipboardImageSize[0] || height != g_ClipboardImageSize[1])
        return false;
    memcpy(rgba, g_ClipboardImage.Data, (size_t)g_ClipboardImage.Size);
    g_ClipboardImage.clear();
    return true;
}

#else

IMPLATFORM_API bool ImPlatform_SetClipboardImage(const unsigned char*, int, int) { return false; }
IMPLATFORM_API bool ImPlatform_GetClipboardImageSize(int*, int*) { return false; }
IMPLATFORM_API bool ImPlatform_GetClipboardImage(unsigned char*, int, int) { return false; }

#endif

// ============================================================================
// Dragging out of the application
// ============================================================================

IMPLATFORM_API bool ImPlatform_SupportsDragOut(void)
{
#ifdef _WIN32
    return true;
#elif IMPLATFORM_NATIVE_X11 && IMPLATFORM_APP_SUPPORT_DROP_FILE
    return ImPlatform_X11_Open();
#else
    return false;
#endif
}

IMPLATFORM_API bool ImPlatform_DragOut(const char* const* file_paths, int file_count, const char* text)
{
#ifdef _WIN32
    if (FAILED(::OleInitialize(NULL)))      // Counted: undone below, also when OLE was initialized before
        return false;
    bool dropped = false;
    IDataObject* data = NULL;
    if (SUCCEEDED(::SHCreateDataObject(NULL, 0, NULL, NULL, IID_IDataObject, (void**)&data)))
    {
        FORMATETC format = { CF_UNICODETEXT, NULL, DVASPECT_CONTENT, -1, TYMED_HGLOBAL };
        STGMEDIUM medium;
        memset(&medium, 0, sizeof(medium));
        medium.tymed = TYMED_HGLOBAL;
        if (text && text[0] && (medium.hGlobal = ImPlatform_Native_WideMemory(text)) != NULL)
            if (FAILED(data->SetData(&format, &medium, TRUE)))  // TRUE: the object owns the memory
                ::GlobalFree(medium.hGlobal);
        // The files: a DROPFILES header, the paths one after the other, each ended by a zero, and a last zero
        size_t chars = 1;
        for (int i = 0; i < file_count; ++i)
            chars += (size_t)::MultiByteToWideChar(CP_UTF8, 0, file_paths[i], -1, NULL, 0);
        medium.hGlobal = file_count > 0 ? ::GlobalAlloc(GMEM_MOVEABLE | GMEM_ZEROINIT, sizeof(DROPFILES) + chars * sizeof(wchar_t)) : NULL;
        if (DROPFILES* drop = medium.hGlobal ? (DROPFILES*)::GlobalLock(medium.hGlobal) : NULL)
        {
            drop->pFiles = sizeof(DROPFILES);
            drop->fWide = TRUE;
            wchar_t* at = (wchar_t*)(drop + 1);
            for (int i = 0; i < file_count; ++i)
                at += ::MultiByteToWideChar(CP_UTF8, 0, file_paths[i], -1, at, (int)chars);
            ::GlobalUnlock(medium.hGlobal);
            format.cfFormat = CF_HDROP;
            if (FAILED(data->SetData(&format, &medium, TRUE)))
                ::GlobalFree(medium.hGlobal);
        }
        ImPlatform_DropSource_Win32 source;
        DWORD effect = DROPEFFECT_NONE;
        dropped = ::DoDragDrop(data, &source, DROPEFFECT_COPY | DROPEFFECT_LINK, &effect) == DRAGDROP_S_DROP && effect != DROPEFFECT_NONE;
        data->Release();
        // The button was released inside the drag: Dear ImGui did not see it
        if (ImGui::GetCurrentContext())
            for (int button = 0; button < 3; ++button)
                ImGui::GetIO().AddMouseButtonEvent(button, false);
    }
    ::OleUninitialize();
    return dropped;
#elif IMPLATFORM_NATIVE_X11 && IMPLATFORM_APP_SUPPORT_DROP_FILE
    return ImPlatform_X11_DragOut(file_paths, file_count, text);
#else
    (void)file_paths; (void)file_count; (void)text;
    return false;
#endif
}

// ============================================================================
// File dialogs
// ============================================================================

#if IMPLATFORM_APP_SUPPORT_FILE_DIALOG
// The chosen paths, kept until the callback returns.
struct ImPlatform_DialogPaths
{
    ImVector<char> text;        // One after the other, each NUL-terminated
    ImVector<int>  starts;

    void Add(const char* path, int length)
    {
        starts.push_back(text.Size);
        for (int i = 0; i < length; ++i)
            text.push_back(path[i]);
        text.push_back(0);
    }
    void Deliver(ImPlatform_FileDialogCallback callback, void* user_data) const
    {
        ImVector<const char*> paths;
        for (int start : starts)
            paths.push_back(text.Data + start);
        if (callback)
            callback(user_data, paths.Data, paths.Size);
    }
};

// The extensions of a filter one by one: "png;jpg" gives "png" then "jpg". Returns the length of the next, 0 at the end.
static int ImPlatform_NextExtension(const char** at)
{
    while (**at == ';' || **at == ' ' || **at == '.')
        (*at)++;
    int length = 0;
    while ((*at)[length] && (*at)[length] != ';')
        length++;
    return length;
}
#endif

#if IMPLATFORM_APP_SUPPORT_FILE_DIALOG && defined(_WIN32)
#include <shobjidl.h>   // IFileDialog

static void ImPlatform_Win32_AppendWide(ImVector<wchar_t>* out, const char* utf8)
{
    const int length = ::MultiByteToWideChar(CP_UTF8, 0, utf8, -1, NULL, 0);
    const int at = out->Size;
    out->resize(at + (length > 0 ? length : 1));
    out->Data[at] = 0;
    if (length > 0)
        ::MultiByteToWideChar(CP_UTF8, 0, utf8, -1, out->Data + at, length);
}

static void ImPlatform_Win32_AddItem(IShellItem* item, ImPlatform_DialogPaths* paths)
{
    PWSTR wide = NULL;
    if (!item || FAILED(item->GetDisplayName(SIGDN_FILESYSPATH, &wide)))
        return;
    const int length = ::WideCharToMultiByte(CP_UTF8, 0, wide, -1, NULL, 0, NULL, NULL);
    if (length > 1)
    {
        ImVector<char> utf8;
        utf8.resize(length);
        ::WideCharToMultiByte(CP_UTF8, 0, wide, -1, utf8.Data, length, NULL, NULL);
        paths->Add(utf8.Data, length - 1);
    }
    ::CoTaskMemFree(wide);
}

IMPLATFORM_API bool ImPlatform_ShowFileDialog(ImPlatform_FileDialogType type, const char* title, const ImPlatform_FileFilter* filters,
                                              int filter_count, const char* default_path, ImPlatform_FileDialogCallback callback, void* user_data)
{
    const HRESULT com = ::CoInitializeEx(NULL, COINIT_APARTMENTTHREADED | COINIT_DISABLE_OLE1DDE);
    const bool save = type == ImPlatform_FileDialog_SaveFile;
    IFileDialog* dialog = NULL;
    if (FAILED(::CoCreateInstance(save ? __uuidof(FileSaveDialog) : __uuidof(FileOpenDialog), NULL, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&dialog))))
    {
        if (SUCCEEDED(com))
            ::CoUninitialize();
        return false;
    }
    FILEOPENDIALOGOPTIONS options = 0;
    dialog->GetOptions(&options);
    options |= FOS_FORCEFILESYSTEM | FOS_NOCHANGEDIR;
    if (type == ImPlatform_FileDialog_OpenFiles)
        options |= FOS_ALLOWMULTISELECT;
    if (type == ImPlatform_FileDialog_OpenFolder)
        options |= FOS_PICKFOLDERS;
    if (save)
        options |= FOS_OVERWRITEPROMPT;
    dialog->SetOptions(options);

    ImVector<wchar_t> text;     // Every string the dialog is given, pointed to once all are in
    if (title)
    {
        ImPlatform_Win32_AppendWide(&text, title);
        dialog->SetTitle(text.Data);
    }

    // Filters: "*.png;*.jpg" from "png;jpg"; the first extension is the one a saved name without one gets
    ImVector<int> at;
    for (int i = 0; type != ImPlatform_FileDialog_OpenFolder && filters && i < filter_count; ++i)
    {
        ImGuiTextBuffer spec;
        const char* ext = filters[i].extensions ? filters[i].extensions : "*";
        for (int length; (length = ImPlatform_NextExtension(&ext)) > 0; ext += length)
            spec.appendf(spec.empty() ? "*.%.*s" : ";*.%.*s", length, ext);
        at.push_back(text.Size);
        ImPlatform_Win32_AppendWide(&text, filters[i].name ? filters[i].name : "");
        at.push_back(text.Size);
        ImPlatform_Win32_AppendWide(&text, spec.empty() ? "*.*" : spec.c_str());
    }
    ImVector<COMDLG_FILTERSPEC> specs;
    for (int i = 0; i + 1 < at.Size; i += 2)
    {
        COMDLG_FILTERSPEC spec = { text.Data + at[i], text.Data + at[i + 1] };
        specs.push_back(spec);
    }
    if (specs.Size > 0)
    {
        dialog->SetFileTypes((UINT)specs.Size, specs.Data);
        if (save && wcscmp(specs[0].pszSpec, L"*.*") != 0)
        {
            ImVector<wchar_t> ext;
            const wchar_t* first = specs[0].pszSpec + 2;   // Past "*."
            for (; *first && *first != L';'; ++first)
                ext.push_back(*first);
            ext.push_back(0);
            dialog->SetDefaultExtension(ext.Data);
        }
    }

    // The folder to start in; for Save, the name after the last separator
    if (default_path && *default_path)
    {
        ImVector<wchar_t> path;
        ImPlatform_Win32_AppendWide(&path, default_path);
        for (wchar_t& c : path)
            c = c == L'/' ? L'\\' : c;
        wchar_t* name = save ? wcsrchr(path.Data, L'\\') : NULL;
        if (save)
        {
            if (name)
                *name++ = 0;
            dialog->SetFileName(name ? name : path.Data);
        }
        IShellItem* folder = NULL;
        if ((!save || name) && SUCCEEDED(::SHCreateItemFromParsingName(path.Data, NULL, IID_PPV_ARGS(&folder))))
        {
            dialog->SetFolder(folder);
            folder->Release();
        }
    }

    const HRESULT shown = dialog->Show((HWND)ImPlatform_Native_MainWindow());
    ImPlatform_DialogPaths paths;
    if (SUCCEEDED(shown) && type == ImPlatform_FileDialog_OpenFiles)
    {
        IFileOpenDialog* open = NULL;
        IShellItemArray* items = NULL;
        DWORD count = 0;
        if (SUCCEEDED(dialog->QueryInterface(IID_PPV_ARGS(&open))) && SUCCEEDED(open->GetResults(&items)) && SUCCEEDED(items->GetCount(&count)))
            for (DWORD i = 0; i < count; ++i)
            {
                IShellItem* item = NULL;
                if (SUCCEEDED(items->GetItemAt(i, &item)))
                {
                    ImPlatform_Win32_AddItem(item, &paths);
                    item->Release();
                }
            }
        if (items)
            items->Release();
        if (open)
            open->Release();
    }
    else if (SUCCEEDED(shown))
    {
        IShellItem* item = NULL;
        if (SUCCEEDED(dialog->GetResult(&item)))
        {
            ImPlatform_Win32_AddItem(item, &paths);
            item->Release();
        }
    }
    dialog->Release();
    if (SUCCEEDED(com))
        ::CoUninitialize();
    if (FAILED(shown) && shown != HRESULT_FROM_WIN32(ERROR_CANCELLED))
        return false;
    paths.Deliver(callback, user_data);
    return true;
}

IMPLATFORM_API bool ImPlatform_OpenURL(const char* url)
{
    if (!url || !*url)
        return false;
    ImVector<wchar_t> wide;
    ImPlatform_Win32_AppendWide(&wide, url);
    return (INT_PTR)::ShellExecuteW(NULL, L"open", wide.Data, NULL, NULL, SW_SHOWNORMAL) > 32;
}

IMPLATFORM_API bool ImPlatform_RevealInFileManager(const char* path)
{
    if (!path || !*path)
        return false;
    ImVector<wchar_t> wide;
    ImPlatform_Win32_AppendWide(&wide, path);
    for (wchar_t& c : wide)
        c = c == L'/' ? L'\\' : c;
    const HRESULT com = ::CoInitializeEx(NULL, COINIT_APARTMENTTHREADED | COINIT_DISABLE_OLE1DDE);
    PIDLIST_ABSOLUTE item = NULL;
    bool shown = SUCCEEDED(::SHParseDisplayName(wide.Data, NULL, &item, 0, NULL)) && SUCCEEDED(::SHOpenFolderAndSelectItems(item, 0, NULL, 0));
    if (item)
        ::CoTaskMemFree(item);
    if (SUCCEEDED(com))
        ::CoUninitialize();
    return shown;
}

#elif IMPLATFORM_APP_SUPPORT_FILE_DIALOG && IMPLATFORM_NATIVE_MACOS

static id ImPlatform_Mac_String(const char* utf8, int length)
{
    return (IMPLATFORM_BRIDGE id)CFAutorelease(CFStringCreateWithBytes(NULL, (const UInt8*)utf8, length, kCFStringEncodingUTF8, false));
}

static void ImPlatform_Mac_AddUrl(id url, ImPlatform_DialogPaths* paths)
{
    char path[4096];
    if (url && CFURLGetFileSystemRepresentation((IMPLATFORM_BRIDGE CFURLRef)url, true, (UInt8*)path, sizeof(path)))
        paths->Add(path, (int)strlen(path));
}

IMPLATFORM_API bool ImPlatform_ShowFileDialog(ImPlatform_FileDialogType type, const char* title, const ImPlatform_FileFilter* filters,
                                              int filter_count, const char* default_path, ImPlatform_FileDialogCallback callback, void* user_data)
{
    typedef void (*SetBool)(id, SEL, BOOL);
    typedef void (*SetObject)(id, SEL, id);
    typedef id (*GetObject)(id, SEL);
    void* pool = objc_autoreleasePoolPush();
    const bool save = type == ImPlatform_FileDialog_SaveFile;
    id panel = ((id (*)(Class, SEL))objc_msgSend)(objc_getClass(save ? "NSSavePanel" : "NSOpenPanel"), sel_registerName(save ? "savePanel" : "openPanel"));
    if (!panel)
    {
        objc_autoreleasePoolPop(pool);
        return false;
    }
    if (!save)
    {
        const bool folder = type == ImPlatform_FileDialog_OpenFolder;
        ((SetBool)objc_msgSend)(panel, sel_registerName("setCanChooseFiles:"), folder ? NO : YES);
        ((SetBool)objc_msgSend)(panel, sel_registerName("setCanChooseDirectories:"), folder ? YES : NO);
        ((SetBool)objc_msgSend)(panel, sel_registerName("setAllowsMultipleSelection:"), type == ImPlatform_FileDialog_OpenFiles ? YES : NO);
    }
    if (title)
    {
        // Recent macOS shows the message, not the title
        ((SetObject)objc_msgSend)(panel, sel_registerName("setTitle:"), ImPlatform_Mac_String(title, (int)strlen(title)));
        ((SetObject)objc_msgSend)(panel, sel_registerName("setMessage:"), ImPlatform_Mac_String(title, (int)strlen(title)));
    }

    // The extensions of every filter together (the panel has no type list); none when one of them takes any file
    CFMutableArrayRef types = CFArrayCreateMutable(NULL, 0, &kCFTypeArrayCallBacks);
    bool any = type == ImPlatform_FileDialog_OpenFolder;
    for (int i = 0; filters && i < filter_count && !any; ++i)
    {
        const char* ext = filters[i].extensions ? filters[i].extensions : "*";
        for (int length; (length = ImPlatform_NextExtension(&ext)) > 0; ext += length)
            if (length == 1 && ext[0] == '*')
                any = true;
            else
                CFArrayAppendValue(types, (IMPLATFORM_BRIDGE const void*)ImPlatform_Mac_String(ext, length));
    }
    if (!any && CFArrayGetCount(types) > 0)
        ((SetObject)objc_msgSend)(panel, sel_registerName("setAllowedFileTypes:"), (IMPLATFORM_BRIDGE id)types);
    CFRelease(types);

    if (default_path && *default_path)
    {
        const char* slash = save ? strrchr(default_path, '/') : NULL;
        const char* name = save ? (slash ? slash + 1 : default_path) : NULL;
        if (name && *name)
            ((SetObject)objc_msgSend)(panel, sel_registerName("setNameFieldStringValue:"), ImPlatform_Mac_String(name, (int)strlen(name)));
        const int folder_length = save ? (slash ? (int)(slash - default_path) : 0) : (int)strlen(default_path);
        if (folder_length > 0)
        {
            CFURLRef url = CFURLCreateFromFileSystemRepresentation(NULL, (const UInt8*)default_path, folder_length, true);
            if (url)
            {
                ((SetObject)objc_msgSend)(panel, sel_registerName("setDirectoryURL:"), (IMPLATFORM_BRIDGE id)url);
                CFRelease(url);
            }
        }
    }

    const long response = ((long (*)(id, SEL))objc_msgSend)(panel, sel_registerName("runModal"));
    ImPlatform_DialogPaths paths;
    if (response == 1)      // NSModalResponseOK
    {
        if (save)
            ImPlatform_Mac_AddUrl(((GetObject)objc_msgSend)(panel, sel_registerName("URL")), &paths);
        else
        {
            CFArrayRef urls = (IMPLATFORM_BRIDGE CFArrayRef)((GetObject)objc_msgSend)(panel, sel_registerName("URLs"));
            for (CFIndex i = 0; urls && i < CFArrayGetCount(urls); ++i)
                ImPlatform_Mac_AddUrl((IMPLATFORM_BRIDGE id)CFArrayGetValueAtIndex(urls, i), &paths);
        }
    }
    paths.Deliver(callback, user_data);
    objc_autoreleasePoolPop(pool);
    return true;
}

static id ImPlatform_Mac_Workspace()
{
    return ((id (*)(Class, SEL))objc_msgSend)(objc_getClass("NSWorkspace"), sel_registerName("sharedWorkspace"));
}

// A path (it starts with '/') is a file URL; anything else is taken as a URL
IMPLATFORM_API bool ImPlatform_OpenURL(const char* url)
{
    if (!url || !*url)
        return false;
    CFURLRef cf = url[0] == '/' ? CFURLCreateFromFileSystemRepresentation(NULL, (const UInt8*)url, (CFIndex)strlen(url), false)
                                : CFURLCreateWithBytes(NULL, (const UInt8*)url, (CFIndex)strlen(url), kCFStringEncodingUTF8, NULL);
    if (!cf)
        return false;
    const BOOL opened = ((BOOL (*)(id, SEL, id))objc_msgSend)(ImPlatform_Mac_Workspace(), sel_registerName("openURL:"), (IMPLATFORM_BRIDGE id)cf);
    CFRelease(cf);
    return opened;
}

IMPLATFORM_API bool ImPlatform_RevealInFileManager(const char* path)
{
    if (!path || !*path)
        return false;
    CFURLRef cf = CFURLCreateFromFileSystemRepresentation(NULL, (const UInt8*)path, (CFIndex)strlen(path), false);
    if (!cf)
        return false;
    const void* items[1] = { cf };
    CFArrayRef urls = CFArrayCreate(NULL, items, 1, &kCFTypeArrayCallBacks);
    ((void (*)(id, SEL, id))objc_msgSend)(ImPlatform_Mac_Workspace(), sel_registerName("activateFileViewerSelectingURLs:"), (IMPLATFORM_BRIDGE id)urls);
    CFRelease(urls);
    CFRelease(cf);
    return true;
}

#elif IMPLATFORM_APP_SUPPORT_FILE_DIALOG && IMPLATFORM_NATIVE_LINUX
// The desktop portal's FileChooser over D-Bus. The call gives a request object at once; its Response signal carries
// the chosen URIs when the dialog closes, read by ImPlatform_Native_Pump.
// shortcut: the signal does not end an idle wait (ImPlatform_SetIdleTimeout): the answer can wait for the next event
// or the end of the wait; give the portal's socket to the wait if that matters.
typedef struct { void* opaque[16]; } ImPlatform_DBusIter;     // A DBusMessageIter is smaller

static struct
{
    void*       (*bus_get)(int, void*);
    void        (*set_exit_on_disconnect)(void*, unsigned);
    const char* (*get_unique_name)(void*);
    void*       (*new_method_call)(const char*, const char*, const char*, const char*);
    void        (*iter_init_append)(void*, ImPlatform_DBusIter*);
    unsigned    (*append_basic)(ImPlatform_DBusIter*, int, const void*);
    unsigned    (*open_container)(ImPlatform_DBusIter*, int, const char*, ImPlatform_DBusIter*);
    unsigned    (*close_container)(ImPlatform_DBusIter*, ImPlatform_DBusIter*);
    void*       (*send_with_reply_and_block)(void*, void*, int, void*);
    void        (*unref)(void*);
    void        (*add_match)(void*, const char*, void*);
    void        (*remove_match)(void*, const char*, void*);
    unsigned    (*read_write)(void*, int);
    void*       (*pop_message)(void*);
    unsigned    (*is_signal)(void*, const char*, const char*);
    const char* (*get_path)(void*);
    unsigned    (*iter_init)(void*, ImPlatform_DBusIter*);
    int         (*get_arg_type)(ImPlatform_DBusIter*);
    void        (*recurse)(ImPlatform_DBusIter*, ImPlatform_DBusIter*);
    void        (*get_basic)(ImPlatform_DBusIter*, void*);
    unsigned    (*next)(ImPlatform_DBusIter*);
    void*       bus;
    // The open dialog
    bool        open;
    ImVector<char> rule;        // Its match rule, removed once it answered
    ImVector<char> request;     // Its request object
    ImPlatform_FileDialogCallback callback;
    void*       user_data;
} g_Portal;

static bool ImPlatform_Portal_Load()
{
    static int loaded = -1;
    if (loaded >= 0)
        return loaded == 1;
    loaded = 0;
    void* lib = dlopen("libdbus-1.so.3", RTLD_LAZY);
    if (!lib)
        return false;
    bool ok = true;
#define IMPLATFORM_DBUS(name, symbol) { void* f = dlsym(lib, symbol); memcpy(&g_Portal.name, &f, sizeof(f)); ok = f && ok; }
    IMPLATFORM_DBUS(bus_get, "dbus_bus_get"); IMPLATFORM_DBUS(set_exit_on_disconnect, "dbus_connection_set_exit_on_disconnect");
    IMPLATFORM_DBUS(get_unique_name, "dbus_bus_get_unique_name"); IMPLATFORM_DBUS(new_method_call, "dbus_message_new_method_call");
    IMPLATFORM_DBUS(iter_init_append, "dbus_message_iter_init_append"); IMPLATFORM_DBUS(append_basic, "dbus_message_iter_append_basic");
    IMPLATFORM_DBUS(open_container, "dbus_message_iter_open_container"); IMPLATFORM_DBUS(close_container, "dbus_message_iter_close_container");
    IMPLATFORM_DBUS(send_with_reply_and_block, "dbus_connection_send_with_reply_and_block"); IMPLATFORM_DBUS(unref, "dbus_message_unref");
    IMPLATFORM_DBUS(add_match, "dbus_bus_add_match"); IMPLATFORM_DBUS(remove_match, "dbus_bus_remove_match");
    IMPLATFORM_DBUS(read_write, "dbus_connection_read_write"); IMPLATFORM_DBUS(pop_message, "dbus_connection_pop_message");
    IMPLATFORM_DBUS(is_signal, "dbus_message_is_signal"); IMPLATFORM_DBUS(get_path, "dbus_message_get_path");
    IMPLATFORM_DBUS(iter_init, "dbus_message_iter_init"); IMPLATFORM_DBUS(get_arg_type, "dbus_message_iter_get_arg_type");
    IMPLATFORM_DBUS(recurse, "dbus_message_iter_recurse"); IMPLATFORM_DBUS(get_basic, "dbus_message_iter_get_basic");
    IMPLATFORM_DBUS(next, "dbus_message_iter_next");
#undef IMPLATFORM_DBUS
    if (ok && (g_Portal.bus = g_Portal.bus_get(0, NULL)) != NULL)     // 0: the session bus, shared with libdbus' other users
        g_Portal.set_exit_on_disconnect(g_Portal.bus, 0);           // libdbus would end the process when the bus goes away
    loaded = ok && g_Portal.bus ? 1 : 0;
    return loaded == 1;
}

// An a{sv} entry: the key and a value of one basic type
static void ImPlatform_Portal_Entry(ImPlatform_DBusIter* dict, const char* key, int type, const void* value)
{
    const char signature[2] = { (char)type, 0 };
    ImPlatform_DBusIter entry, variant;
    g_Portal.open_container(dict, 'e', NULL, &entry);
    g_Portal.append_basic(&entry, 's', &key);
    g_Portal.open_container(&entry, 'v', signature, &variant);
    g_Portal.append_basic(&variant, type, value);
    g_Portal.close_container(&entry, &variant);
    g_Portal.close_container(dict, &entry);
}

// An a{sv} entry of bytes (a path given to the portal), the terminating NUL included
static void ImPlatform_Portal_Bytes(ImPlatform_DBusIter* dict, const char* key, const char* bytes, int length)
{
    ImPlatform_DBusIter entry, variant, array;
    g_Portal.open_container(dict, 'e', NULL, &entry);
    g_Portal.append_basic(&entry, 's', &key);
    g_Portal.open_container(&entry, 'v', "ay", &variant);
    g_Portal.open_container(&variant, 'a', "y", &array);
    for (int i = 0; i <= length; ++i)
    {
        const unsigned char byte = i < length ? (unsigned char)bytes[i] : 0;
        g_Portal.append_basic(&array, 'y', &byte);
    }
    g_Portal.close_container(&variant, &array);
    g_Portal.close_container(&entry, &variant);
    g_Portal.close_container(dict, &entry);
}

IMPLATFORM_API bool ImPlatform_ShowFileDialog(ImPlatform_FileDialogType type, const char* title, const ImPlatform_FileFilter* filters,
                                              int filter_count, const char* default_path, ImPlatform_FileDialogCallback callback, void* user_data)
{
    if (g_Portal.open || !ImPlatform_Portal_Load())
        return false;
    const bool save = type == ImPlatform_FileDialog_SaveFile;

    // The request object's path is known before the call (from the handle token): its signal cannot be missed
    static int dialogs = 0;
    char token[32];
    snprintf(token, sizeof(token), "implatform%d", ++dialogs);
    const char* unique = g_Portal.get_unique_name(g_Portal.bus);
    ImGuiTextBuffer request;
    request.append("/org/freedesktop/portal/desktop/request/");
    for (const char* c = unique && *unique == ':' ? unique + 1 : (unique ? unique : ""); *c; ++c)
        request.appendf("%c", *c == '.' ? '_' : *c);
    request.appendf("/%s", token);
    ImGuiTextBuffer rule;
    rule.appendf("type='signal',interface='org.freedesktop.portal.Request',member='Response',path='%s'", request.c_str());
    g_Portal.add_match(g_Portal.bus, rule.c_str(), NULL);

    void* call = g_Portal.new_method_call("org.freedesktop.portal.Desktop", "/org/freedesktop/portal/desktop",
                                          "org.freedesktop.portal.FileChooser", save ? "SaveFile" : "OpenFile");
    if (!call)
    {
        g_Portal.remove_match(g_Portal.bus, rule.c_str(), NULL);
        return false;
    }
    char parent[32] = "";
#if IMPLATFORM_NATIVE_X11
    if (const unsigned long window = ImPlatform_App_GetX11Window())
        snprintf(parent, sizeof(parent), "x11:%lx", window);
#endif
    const char* parent_text = parent;
    const char* title_text = title ? title : "";
    ImPlatform_DBusIter args, dict;
    g_Portal.iter_init_append(call, &args);
    g_Portal.append_basic(&args, 's', &parent_text);
    g_Portal.append_basic(&args, 's', &title_text);
    g_Portal.open_container(&args, 'a', "{sv}", &dict);
    const char* token_text = token;
    const int yes = 1;
    ImPlatform_Portal_Entry(&dict, "handle_token", 's', &token_text);
    ImPlatform_Portal_Entry(&dict, "modal", 'b', &yes);
    if (type == ImPlatform_FileDialog_OpenFiles)
        ImPlatform_Portal_Entry(&dict, "multiple", 'b', &yes);
    if (type == ImPlatform_FileDialog_OpenFolder)
        ImPlatform_Portal_Entry(&dict, "directory", 'b', &yes);
    if (filters && filter_count > 0 && type != ImPlatform_FileDialog_OpenFolder)
    {
        // a(sa(us)): per filter its name and its globs (0: a glob)
        const char* key = "filters";
        ImPlatform_DBusIter entry, variant, list;
        g_Portal.open_container(&dict, 'e', NULL, &entry);
        g_Portal.append_basic(&entry, 's', &key);
        g_Portal.open_container(&entry, 'v', "a(sa(us))", &variant);
        g_Portal.open_container(&variant, 'a', "(sa(us))", &list);
        for (int i = 0; i < filter_count; ++i)
        {
            ImPlatform_DBusIter filter, globs;
            const char* name = filters[i].name ? filters[i].name : "";
            g_Portal.open_container(&list, 'r', NULL, &filter);
            g_Portal.append_basic(&filter, 's', &name);
            g_Portal.open_container(&filter, 'a', "(us)", &globs);
            const char* ext = filters[i].extensions ? filters[i].extensions : "*";
            for (int length; (length = ImPlatform_NextExtension(&ext)) > 0; ext += length)
            {
                char glob[64];
                snprintf(glob, sizeof(glob), length == 1 && ext[0] == '*' ? "%.*s" : "*.%.*s", length, ext);
                const char* glob_text = glob;
                const unsigned kind = 0;
                ImPlatform_DBusIter pair;
                g_Portal.open_container(&globs, 'r', NULL, &pair);
                g_Portal.append_basic(&pair, 'u', &kind);
                g_Portal.append_basic(&pair, 's', &glob_text);
                g_Portal.close_container(&globs, &pair);
            }
            g_Portal.close_container(&filter, &globs);
            g_Portal.close_container(&list, &filter);
        }
        g_Portal.close_container(&variant, &list);
        g_Portal.close_container(&entry, &variant);
        g_Portal.close_container(&dict, &entry);
    }
    if (default_path && *default_path)
    {
        const char* slash = save ? strrchr(default_path, '/') : NULL;
        const char* name = save ? (slash ? slash + 1 : default_path) : NULL;
        if (name && *name)
            ImPlatform_Portal_Entry(&dict, "current_name", 's', &name);
        const int folder_length = save ? (slash ? (int)(slash - default_path) : 0) : (int)strlen(default_path);
        if (folder_length > 0)
            ImPlatform_Portal_Bytes(&dict, "current_folder", default_path, folder_length);
    }
    g_Portal.close_container(&args, &dict);

    void* reply = g_Portal.send_with_reply_and_block(g_Portal.bus, call, 2000, NULL);   // Milliseconds; no portal: no reply
    g_Portal.unref(call);
    if (!reply)
    {
        g_Portal.remove_match(g_Portal.bus, rule.c_str(), NULL);
        return false;
    }
    // An older portal names its request object itself
    ImPlatform_DBusIter result;
    const char* handle = NULL;
    if (g_Portal.iter_init(reply, &result) && g_Portal.get_arg_type(&result) == 'o')
        g_Portal.get_basic(&result, &handle);
    if (handle && strcmp(handle, request.c_str()) != 0)
    {
        g_Portal.remove_match(g_Portal.bus, rule.c_str(), NULL);
        request.clear();
        request.append(handle);
        rule.clear();
        rule.appendf("type='signal',interface='org.freedesktop.portal.Request',member='Response',path='%s'", request.c_str());
        g_Portal.add_match(g_Portal.bus, rule.c_str(), NULL);
    }
    g_Portal.unref(reply);
    g_Portal.rule.resize(0);
    g_Portal.rule.reserve(rule.size() + 1);
    for (const char* c = rule.c_str(); ; ++c) { g_Portal.rule.push_back(*c); if (!*c) break; }
    g_Portal.request.resize(0);
    for (const char* c = request.c_str(); ; ++c) { g_Portal.request.push_back(*c); if (!*c) break; }
    g_Portal.callback = callback;
    g_Portal.user_data = user_data;
    g_Portal.open = true;
    return true;
}

// A file:// URI's path, its %XX escapes decoded
static void ImPlatform_Portal_AddUri(const char* uri, ImPlatform_DialogPaths* paths)
{
    if (strncmp(uri, "file://", 7) != 0)
        return;
    uri += 7;
    while (*uri && *uri != '/')     // A host name
        uri++;
    ImVector<char> path;
    for (; *uri; ++uri)
    {
        int code = 0;
        if (uri[0] == '%' && uri[1] && uri[2] && sscanf(uri + 1, "%2x", &code) == 1)
        {
            path.push_back((char)code);
            uri += 2;
        }
        else
            path.push_back(*uri);
    }
    paths->Add(path.Data, path.Size);
}

// The open dialog's Response: (u response, a{sv} results), the URIs in results["uris"]; response 0 is a choice
static void ImPlatform_Portal_Pump()
{
    if (!g_Portal.open)
        return;
    g_Portal.read_write(g_Portal.bus, 0);
    while (void* message = g_Portal.pop_message(g_Portal.bus))
    {
        if (!g_Portal.is_signal(message, "org.freedesktop.portal.Request", "Response") || !g_Portal.get_path(message) ||
            strcmp(g_Portal.get_path(message), g_Portal.request.Data) != 0)
        {
            g_Portal.unref(message);
            continue;
        }
        ImPlatform_DialogPaths paths;
        ImPlatform_DBusIter args;
        unsigned response = 2;
        if (g_Portal.iter_init(message, &args) && g_Portal.get_arg_type(&args) == 'u')
        {
            g_Portal.get_basic(&args, &response);
            if (response == 0 && g_Portal.next(&args) && g_Portal.get_arg_type(&args) == 'a')
            {
                ImPlatform_DBusIter dict;
                for (g_Portal.recurse(&args, &dict); g_Portal.get_arg_type(&dict) == 'e'; g_Portal.next(&dict))
                {
                    ImPlatform_DBusIter entry, variant, uris;
                    const char* key = NULL;
                    g_Portal.recurse(&dict, &entry);
                    g_Portal.get_basic(&entry, &key);
                    if (!key || strcmp(key, "uris") != 0 || !g_Portal.next(&entry) || g_Portal.get_arg_type(&entry) != 'v')
                        continue;
                    g_Portal.recurse(&entry, &variant);
                    if (g_Portal.get_arg_type(&variant) != 'a')
                        continue;
                    for (g_Portal.recurse(&variant, &uris); g_Portal.get_arg_type(&uris) == 's'; g_Portal.next(&uris))
                    {
                        const char* uri = NULL;
                        g_Portal.get_basic(&uris, &uri);
                        if (uri)
                            ImPlatform_Portal_AddUri(uri, &paths);
                    }
                }
            }
        }
        g_Portal.unref(message);
        g_Portal.remove_match(g_Portal.bus, g_Portal.rule.Data, NULL);
        g_Portal.open = false;      // Before the callback, which may open another dialog
        paths.Deliver(g_Portal.callback, g_Portal.user_data);
        return;
    }
}

// xdg-open, from a grandchild so that no child is left to wait for
static bool ImPlatform_Linux_XdgOpen(const char* target)
{
    const pid_t child = fork();
    if (child < 0)
        return false;
    if (child == 0)
    {
        if (fork() == 0)
        {
            char* const argv[] = { (char*)"xdg-open", (char*)target, NULL };
            execvp("xdg-open", argv);
        }
        _exit(0);
    }
    int status = 0;
    waitpid(child, &status, 0);
    return true;
}

IMPLATFORM_API bool ImPlatform_OpenURL(const char* url)
{
    return url && *url && ImPlatform_Linux_XdgOpen(url);
}

// org.freedesktop.FileManager1.ShowItems(as uris, s startup_id), which Nautilus, Dolphin, Nemo and others answer;
// without it the folder that holds the item is opened.
IMPLATFORM_API bool ImPlatform_RevealInFileManager(const char* path)
{
    if (!path || path[0] != '/')
        return false;
    if (ImPlatform_Portal_Load())
    {
        ImGuiTextBuffer uri;
        uri.append("file://");
        for (const unsigned char* c = (const unsigned char*)path; *c; ++c)
            if ((*c >= 'a' && *c <= 'z') || (*c >= 'A' && *c <= 'Z') || (*c >= '0' && *c <= '9') || strchr("/-._~", *c))
                uri.appendf("%c", *c);
            else
                uri.appendf("%%%02X", *c);
        void* call = g_Portal.new_method_call("org.freedesktop.FileManager1", "/org/freedesktop/FileManager1", "org.freedesktop.FileManager1", "ShowItems");
        if (call)
        {
            ImPlatform_DBusIter args, uris;
            const char* uri_text = uri.c_str();
            const char* startup = "";
            g_Portal.iter_init_append(call, &args);
            g_Portal.open_container(&args, 'a', "s", &uris);
            g_Portal.append_basic(&uris, 's', &uri_text);
            g_Portal.close_container(&args, &uris);
            g_Portal.append_basic(&args, 's', &startup);
            void* reply = g_Portal.send_with_reply_and_block(g_Portal.bus, call, 2000, NULL);
            g_Portal.unref(call);
            if (reply)
            {
                g_Portal.unref(reply);
                return true;
            }
        }
    }
    ImVector<char> folder;
    for (const char* c = path; *c; ++c)
        folder.push_back(*c);
    while (folder.Size > 1 && folder.back() != '/')
        folder.pop_back();
    folder.push_back(0);
    return ImPlatform_Linux_XdgOpen(folder.Data);
}

#elif IMPLATFORM_APP_SUPPORT_FILE_DIALOG
IMPLATFORM_API bool ImPlatform_ShowFileDialog(ImPlatform_FileDialogType, const char*, const ImPlatform_FileFilter*, int, const char*,
                                              ImPlatform_FileDialogCallback, void*)
{
    return false;
}
IMPLATFORM_API bool ImPlatform_OpenURL(const char*) { return false; }
IMPLATFORM_API bool ImPlatform_RevealInFileManager(const char*) { return false; }
#endif

// ============================================================================
// Display color profile
// ============================================================================

#if IMPLATFORM_APP_SUPPORT_WINDOW_STATE
// SDL2 has its profile query from 2.0.18
#if defined(IM_CURRENT_PLATFORM) && IM_CURRENT_PLATFORM == IM_PLATFORM_SDL2
    #if SDL_VERSION_ATLEAST(2, 0, 18)
        #define IMPLATFORM_NATIVE_SDL_PROFILE 1
    #endif
#elif IMPLATFORM_NATIVE_SDL3
    #define IMPLATFORM_NATIVE_SDL_PROFILE 1
#endif
#ifndef IMPLATFORM_NATIVE_SDL_PROFILE
    #define IMPLATFORM_NATIVE_SDL_PROFILE 0
#endif

static bool ImPlatform_Native_ColorProfile(ImVector<unsigned char>* out)
{
    out->resize(0);
#if IMPLATFORM_NATIVE_SDL_PROFILE
#if IMPLATFORM_NATIVE_SDL3
    SDL_Window* window = ImPlatform_App_GetSDL3Window();
#else
    SDL_Window* window = ImPlatform_App_GetSDL2Window();
#endif
    size_t size = 0;
    void* data = window ? SDL_GetWindowICCProfile(window, &size) : NULL;
    if (data && size > 0)
    {
        out->resize((int)size);
        memcpy(out->Data, data, size);
    }
    SDL_free(data);
#elif defined(_WIN32)
    // The profile of the display device of the window's monitor, read from its file
    HWND window = (HWND)ImPlatform_Native_MainWindow();
    MONITORINFOEXW monitor = {};
    monitor.cbSize = sizeof(monitor);
    if (!window || !::GetMonitorInfoW(::MonitorFromWindow(window, MONITOR_DEFAULTTONEAREST), (MONITORINFO*)&monitor))
        return false;
    HDC dc = ::CreateDCW(L"DISPLAY", monitor.szDevice, NULL, NULL);
    wchar_t path[MAX_PATH];
    DWORD length = MAX_PATH;
    const bool found = dc && ::GetICMProfileW(dc, &length, path);
    if (dc)
        ::DeleteDC(dc);
    HANDLE file = found ? ::CreateFileW(path, GENERIC_READ, FILE_SHARE_READ, NULL, OPEN_EXISTING, 0, NULL) : INVALID_HANDLE_VALUE;
    if (file == INVALID_HANDLE_VALUE)
        return false;
    LARGE_INTEGER size = {};
    DWORD read = 0;
    if (::GetFileSizeEx(file, &size) && size.QuadPart > 0 && size.QuadPart < (1 << 26))
    {
        out->resize((int)size.QuadPart);
        if (!::ReadFile(file, out->Data, (DWORD)size.QuadPart, &read, NULL) || read != (DWORD)size.QuadPart)
            out->resize(0);
    }
    ::CloseHandle(file);
#elif IMPLATFORM_NATIVE_MACOS
    // The display under the window's center, in the global display coordinates the window's rectangle is in
    int x = 0, y = 0, w = 0, h = 0;
    ImPlatform_GetWindowRect(&x, &y, &w, &h);
    CGDirectDisplayID display = CGMainDisplayID();
    uint32_t count = 0;
    CGGetDisplaysWithPoint(CGPointMake(x + w * 0.5, y + h * 0.5), 1, &display, &count);
    CGColorSpaceRef space = CGDisplayCopyColorSpace(count > 0 ? display : CGMainDisplayID());
    CFDataRef data = space ? CGColorSpaceCopyICCData(space) : NULL;
    if (data && CFDataGetLength(data) > 0)
    {
        out->resize((int)CFDataGetLength(data));
        memcpy(out->Data, CFDataGetBytePtr(data), (size_t)out->Size);
    }
    if (data)
        CFRelease(data);
    if (space)
        CGColorSpaceRelease(space);
#elif IMPLATFORM_NATIVE_X11
    // The profile colord (or the desktop) puts on the root window: the first screen's
    if (!ImPlatform_X11_Open())
        return false;
    ImPlatform_X11_Errors ignored;
    const ImPlatform_XID atom = g_X.InternAtom(g_X.display, "_ICC_PROFILE", 1);    // Only if it exists
    ImPlatform_XID type = 0;
    int format = 0;
    unsigned long items = 0, after = 0;
    unsigned char* data = NULL;
    if (atom && g_X.GetWindowProperty(g_X.display, g_X.RootOf(g_X.display), atom, 0, 1L << 24, 0, 0, &type, &format, &items, &after, &data) == 0 && data)
    {
        if (format == 8 && items > 0)
        {
            out->resize((int)items);
            memcpy(out->Data, data, items);
        }
        g_X.Free(data);
    }
#endif
    return out->Size > 0;
}

IMPLATFORM_API int ImPlatform_GetDisplayColorProfile(void* buffer, int buffer_size)
{
    ImVector<unsigned char> profile;
    ImPlatform_Native_ColorProfile(&profile);
    if (buffer && buffer_size >= profile.Size && profile.Size > 0)
        memcpy(buffer, profile.Data, (size_t)profile.Size);
    return profile.Size;
}

static ImPlatform_ColorProfileCallback g_ColorProfileCallback = NULL;
static void* g_ColorProfileUserData = NULL;
static ImVector<unsigned char> g_ColorProfile;     // The last one seen
static double g_ColorProfileChecked = 0.0;

IMPLATFORM_API void ImPlatform_SetDisplayColorProfileCallback(ImPlatform_ColorProfileCallback callback, void* user_data)
{
    g_ColorProfileCallback = callback;
    g_ColorProfileUserData = user_data;
    ImPlatform_Native_ColorProfile(&g_ColorProfile);
    g_ColorProfileChecked = ImGui::GetCurrentContext() ? ImGui::GetTime() : 0.0;
}

static void ImPlatform_ColorProfile_Pump()
{
    if (!g_ColorProfileCallback || !ImGui::GetCurrentContext() || ImGui::GetTime() - g_ColorProfileChecked < 1.0)
        return;
    g_ColorProfileChecked = ImGui::GetTime();
    ImVector<unsigned char> profile;
    ImPlatform_Native_ColorProfile(&profile);
    if (profile.Size == g_ColorProfile.Size && (profile.Size == 0 || memcmp(profile.Data, g_ColorProfile.Data, (size_t)profile.Size) == 0))
        return;
    g_ColorProfile.swap(profile);
    g_ColorProfileCallback(g_ColorProfileUserData);
}
#endif // IMPLATFORM_APP_SUPPORT_WINDOW_STATE

// ============================================================================
// Display information (HDR)
// ============================================================================

#if IMPLATFORM_APP_SUPPORT_WINDOW_STATE && defined(_WIN32)
#include <dxgi1_6.h>    // The interfaces only: dxgi.dll is loaded at run time, the OpenGL and Vulkan builds do not link it

// The SDR white level of the display path whose source is the given GDI device: SDRWhiteLevel is in units of 80 nits / 1000
static float ImPlatform_Win32_SdrWhiteLevel(const wchar_t* device)
{
    UINT32 path_count = 0, mode_count = 0;
    if (::GetDisplayConfigBufferSizes(QDC_ONLY_ACTIVE_PATHS, &path_count, &mode_count) != ERROR_SUCCESS || path_count == 0)
        return 0.0f;
    ImVector<DISPLAYCONFIG_PATH_INFO> paths;
    ImVector<DISPLAYCONFIG_MODE_INFO> modes;
    paths.resize((int)path_count);
    modes.resize((int)mode_count);
    if (::QueryDisplayConfig(QDC_ONLY_ACTIVE_PATHS, &path_count, paths.Data, &mode_count, modes.Data, NULL) != ERROR_SUCCESS)
        return 0.0f;
    for (UINT32 i = 0; i < path_count; ++i)
    {
        DISPLAYCONFIG_SOURCE_DEVICE_NAME source = {};
        source.header.type = DISPLAYCONFIG_DEVICE_INFO_GET_SOURCE_NAME;
        source.header.size = sizeof(source);
        source.header.adapterId = paths[i].sourceInfo.adapterId;
        source.header.id = paths[i].sourceInfo.id;
        if (::DisplayConfigGetDeviceInfo(&source.header) != ERROR_SUCCESS || wcscmp(source.viewGdiDeviceName, device) != 0)
            continue;
        DISPLAYCONFIG_SDR_WHITE_LEVEL white = {};
        white.header.type = DISPLAYCONFIG_DEVICE_INFO_GET_SDR_WHITE_LEVEL;
        white.header.size = sizeof(white);
        white.header.adapterId = paths[i].targetInfo.adapterId;
        white.header.id = paths[i].targetInfo.id;
        if (::DisplayConfigGetDeviceInfo(&white.header) == ERROR_SUCCESS)
            return (float)white.SDRWhiteLevel * 80.0f / 1000.0f;
    }
    return 0.0f;
}

IMPLATFORM_API bool ImPlatform_GetDisplayInfo(ImPlatform_DisplayInfo* info)
{
    if (!info)
        return false;
    memset(info, 0, sizeof(*info));
    HWND window = (HWND)ImPlatform_Native_MainWindow();
    HMONITOR monitor = window ? ::MonitorFromWindow(window, MONITOR_DEFAULTTONEAREST) : NULL;
    MONITORINFOEXW monitor_info = {};
    monitor_info.cbSize = sizeof(monitor_info);
    if (!monitor || !::GetMonitorInfoW(monitor, (MONITORINFO*)&monitor_info))
        return false;

    // The DXGI output of that monitor
    typedef HRESULT (WINAPI* CreateFactory)(REFIID, void**);
    static HMODULE dxgi = ::LoadLibraryW(L"dxgi.dll");
    const CreateFactory create = dxgi ? (CreateFactory)(void*)::GetProcAddress(dxgi, "CreateDXGIFactory1") : NULL;
    IDXGIFactory1* factory = NULL;
    bool found = false;
    if (create && SUCCEEDED(create(__uuidof(IDXGIFactory1), (void**)&factory)))
    {
        IDXGIAdapter1* adapter = NULL;
        for (UINT a = 0; !found && factory->EnumAdapters1(a, &adapter) != DXGI_ERROR_NOT_FOUND; ++a)
        {
            IDXGIOutput* output = NULL;
            for (UINT o = 0; !found && adapter->EnumOutputs(o, &output) != DXGI_ERROR_NOT_FOUND; ++o)
            {
                IDXGIOutput6* output6 = NULL;
                DXGI_OUTPUT_DESC1 desc = {};
                if (SUCCEEDED(output->QueryInterface(__uuidof(IDXGIOutput6), (void**)&output6)) && SUCCEEDED(output6->GetDesc1(&desc)) &&
                    desc.Monitor == monitor)
                {
                    found = true;
                    info->hdr = desc.ColorSpace == DXGI_COLOR_SPACE_RGB_FULL_G2084_NONE_P2020;
                    info->max_luminance = desc.MaxLuminance;
                    info->max_full_frame_luminance = desc.MaxFullFrameLuminance;
                    info->min_luminance = desc.MinLuminance;
                    const float primaries[8] = { desc.RedPrimary[0], desc.RedPrimary[1], desc.GreenPrimary[0], desc.GreenPrimary[1],
                                                 desc.BluePrimary[0], desc.BluePrimary[1], desc.WhitePoint[0], desc.WhitePoint[1] };
                    memcpy(info->primaries, primaries, sizeof(primaries));
                }
                if (output6)
                    output6->Release();
                output->Release();
            }
            adapter->Release();
        }
        factory->Release();
    }
    info->sdr_white_level = ImPlatform_Win32_SdrWhiteLevel(monitor_info.szDevice);
    info->headroom = 1.0f;     // In SDR the system shows nothing above SDR white
    if (info->hdr && info->sdr_white_level > 0.0f && info->max_luminance > 0.0f)
        info->headroom = info->max_luminance / info->sdr_white_level;
    return found || info->sdr_white_level > 0.0f;
}

#elif IMPLATFORM_APP_SUPPORT_WINDOW_STATE && IMPLATFORM_NATIVE_MACOS
// The NSScreen of the display under the window's center; EDR values are relative to SDR white, whose nits macOS
// does not tell
IMPLATFORM_API bool ImPlatform_GetDisplayInfo(ImPlatform_DisplayInfo* info)
{
    if (!info)
        return false;
    memset(info, 0, sizeof(*info));
    int x = 0, y = 0, w = 0, h = 0;
    ImPlatform_GetWindowRect(&x, &y, &w, &h);
    CGDirectDisplayID display = CGMainDisplayID();
    uint32_t count = 0;
    CGGetDisplaysWithPoint(CGPointMake(x + w * 0.5, y + h * 0.5), 1, &display, &count);
    typedef id (*GetObject)(id, SEL);
    typedef id (*GetObjectAt)(id, SEL, unsigned long);
    typedef id (*GetForKey)(id, SEL, id);
    void* pool = objc_autoreleasePoolPush();
    id screens = ((GetObject)objc_msgSend)((id)objc_getClass("NSScreen"), sel_registerName("screens"));
    const unsigned long screen_count = screens ? ((unsigned long (*)(id, SEL))objc_msgSend)(screens, sel_registerName("count")) : 0;
    id key = (IMPLATFORM_BRIDGE id)CFSTR("NSScreenNumber");
    bool found = false;
    for (unsigned long i = 0; i < screen_count && !found; ++i)
    {
        id screen = ((GetObjectAt)objc_msgSend)(screens, sel_registerName("objectAtIndex:"), i);
        id number = ((GetForKey)objc_msgSend)(((GetObject)objc_msgSend)(screen, sel_registerName("deviceDescription")), sel_registerName("objectForKey:"), key);
        if (!number || ((unsigned (*)(id, SEL))objc_msgSend)(number, sel_registerName("unsignedIntValue")) != display)
            continue;
        found = true;
        const SEL potential = sel_registerName("maximumPotentialExtendedDynamicRangeColorComponentValue");
        const SEL current = sel_registerName("maximumExtendedDynamicRangeColorComponentValue");
        if (((BOOL (*)(id, SEL, SEL))objc_msgSend)(screen, sel_registerName("respondsToSelector:"), potential))
        {
            const double edr_potential = ((double (*)(id, SEL))objc_msgSend)(screen, potential);
            info->hdr = edr_potential > 1.0;
            info->headroom = (float)((double (*)(id, SEL))objc_msgSend)(screen, current);
        }
    }
    objc_autoreleasePoolPop(pool);
    return found;
}

#elif IMPLATFORM_APP_SUPPORT_WINDOW_STATE
IMPLATFORM_API bool ImPlatform_GetDisplayInfo(ImPlatform_DisplayInfo* info)
{
    if (info)
        memset(info, 0, sizeof(*info));
    return false;
}
#endif
