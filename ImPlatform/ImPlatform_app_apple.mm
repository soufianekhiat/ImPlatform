// dear imgui: Platform Abstraction - macOS (Cocoa) Application Backend
// A Cocoa window made without GLFW or SDL: its events are polled once per frame, and Dear ImGui's imgui_impl_osx
// reads them (mouse, keyboard, text input, gamepads, the platform windows of multi-viewports).
//
// Objective-C++ with ARC: this file, and the file that includes it through ImPlatform.h with
// IMPLATFORM_IMPLEMENTATION, are compiled as such. Link the Cocoa and GameController frameworks (imgui_impl_osx).
// The window has the system's titlebar: no custom titlebar or file drop on this platform.

#include "ImPlatform_Internal.h"

#if defined(IM_CURRENT_PLATFORM) && (IM_CURRENT_PLATFORM == IM_PLATFORM_APPLE)

#include <TargetConditionals.h>
#if !TARGET_OS_OSX
    #error "IM_PLATFORM_APPLE is the macOS platform (Cocoa)"
#endif

#include "../imgui/backends/imgui_impl_osx.h"
#import <Cocoa/Cocoa.h>

static bool g_Done = false;     // The close button or Quit: ImPlatform_PlatformContinue ends the application's loop

// The window's delegate, and the target of the Quit menu item
@interface ImPlatformWindowDelegate : NSObject <NSWindowDelegate>
- (void)quit:(id)sender;
@end

@implementation ImPlatformWindowDelegate
// The window stays until ImPlatform_DestroyWindow: the application shuts its graphics down first
- (BOOL)windowShouldClose:(NSWindow*)sender
{
    (void)sender;
    g_Done = true;
    return NO;
}

- (void)quit:(id)sender
{
    (void)sender;
    g_Done = true;
}
@end

static NSWindow* g_Window = nil;
static ImPlatformWindowDelegate* g_Delegate = nil;

// Internal API - the NSWindow* and its content view, the NSView* the graphics backend puts its layer on
void* ImPlatform_App_GetNSWindow(void)
{
    return (__bridge void*)g_Window;
}

void* ImPlatform_App_GetNSView(void)
{
    return (__bridge void*)g_Window.contentView;
}

// ImPlatform API - CreateWindow. vPos is the top left corner of the content area, from the top left of the main screen.
IMPLATFORM_API bool ImPlatform_CreateWindow(char const* pWindowsName, ImVec2 const vPos, unsigned int uWidth, unsigned int uHeight)
{
    @autoreleasepool {
        g_Done = false;
        g_Delegate = [ImPlatformWindowDelegate new];

        // An application with a Dock icon and a menu bar, though it has no bundle and no nib (a program started from
        // a terminal is a background process otherwise). The menu gives it Quit and its shortcut.
        [NSApplication sharedApplication];
        [NSApp setActivationPolicy:NSApplicationActivationPolicyRegular];
        NSMenu* menu_bar = [NSMenu new];
        NSMenuItem* app_item = [menu_bar addItemWithTitle:@"" action:nil keyEquivalent:@""];
        NSMenu* app_menu = [NSMenu new];
        NSMenuItem* quit_item = [app_menu addItemWithTitle:@"Quit" action:@selector(quit:) keyEquivalent:@"q"];
        quit_item.target = g_Delegate;
        app_item.submenu = app_menu;
        NSApp.mainMenu = menu_bar;
        [NSApp finishLaunching];

        // Cocoa's origin is the bottom left corner of the first screen
        const CGFloat screen_height = NSScreen.screens.count > 0 ? NSScreen.screens[0].frame.size.height : (CGFloat)uHeight;
        const NSRect content = NSMakeRect(vPos.x, screen_height - vPos.y - (CGFloat)uHeight, (CGFloat)uWidth, (CGFloat)uHeight);
        g_Window = [[NSWindow alloc] initWithContentRect:content
                                               styleMask:NSWindowStyleMaskTitled | NSWindowStyleMaskClosable | NSWindowStyleMaskResizable | NSWindowStyleMaskMiniaturizable
                                                 backing:NSBackingStoreBuffered
                                                   defer:NO];
        if (!g_Window)
            return false;
        g_Window.releasedWhenClosed = NO;           // ImPlatform_DestroyWindow closes it and drops the reference
        g_Window.acceptsMouseMovedEvents = YES;     // imgui_impl_osx reads the mouse position from them
        g_Window.delegate = g_Delegate;
        NSString* title = pWindowsName ? [NSString stringWithUTF8String:pWindowsName] : nil;
        if (title)
            g_Window.title = title;
        return true;
    }
}

// ImPlatform API - ShowWindow
IMPLATFORM_API bool ImPlatform_ShowWindow(void)
{
    @autoreleasepool {
        if (!g_Window)
            return false;
        [g_Window makeKeyAndOrderFront:nil];
        // Started from a terminal, the application is not the active one and its window would open behind. Same call as
        // Dear ImGui's example_apple_metal and GLFW: an activation without it waits for the active application to give way.
        [NSApp activateIgnoringOtherApps:YES];

        // An activation brings the key window in front of the application's other windows, and it ends when its event is
        // handled: left to the first frame, that would be after the platform windows of that frame are shown, which
        // then stay behind this one. The events are handled here until it has ended, half a second at most.
        NSDate* until = [NSDate dateWithTimeIntervalSinceNow:0.5];
        while (!NSApp.isActive)
        {
            NSEvent* event = [NSApp nextEventMatchingMask:NSEventMaskAny untilDate:until inMode:NSDefaultRunLoopMode dequeue:YES];
            if (!event)
                break;
            [NSApp sendEvent:event];
        }
        return true;
    }
}

// ImPlatform API - InitPlatform
IMPLATFORM_API bool ImPlatform_InitPlatform(void)
{
    @autoreleasepool {
        return g_Window != nil && ImGui_ImplOSX_Init(g_Window.contentView);
    }
}

// ImPlatform API - PlatformContinue
IMPLATFORM_API bool ImPlatform_PlatformContinue(void)
{
    return !g_Done;
}

// ImPlatform API - PlatformEvents. The events waiting are handed to the application object, which runs the monitor of
// imgui_impl_osx and the window's own handling (close, resize, miniaturize).
// Cursors. A created cursor is retained by the handle; the arrow comes back from imgui_impl_osx, which compares its
// cursor with the current one each frame.
static void* g_Cursor = NULL;           // ImPlatform_SetCursor: an NSCursor
static bool g_MouseRelative = false;    // ImPlatform_SetRelativeMouseMode: the cursor detached from the mouse

IMPLATFORM_API ImPlatform_Cursor ImPlatform_CreateCursor(const unsigned char* rgba, int width, int height, int hot_x, int hot_y)
{
    if (!rgba || width <= 0 || height <= 0)
        return NULL;
    @autoreleasepool {
        NSBitmapImageRep* rep = [[NSBitmapImageRep alloc] initWithBitmapDataPlanes:NULL pixelsWide:width pixelsHigh:height bitsPerSample:8
                                                                   samplesPerPixel:4 hasAlpha:YES isPlanar:NO colorSpaceName:NSDeviceRGBColorSpace
                                                                      bitmapFormat:NSBitmapFormatAlphaNonpremultiplied bytesPerRow:width * 4 bitsPerPixel:32];
        if (!rep || !rep.bitmapData)
            return NULL;
        memcpy(rep.bitmapData, rgba, (size_t)width * height * 4);
        NSImage* image = [[NSImage alloc] initWithSize:NSMakeSize(width, height)];
        [image addRepresentation:rep];
        NSCursor* cursor = [[NSCursor alloc] initWithImage:image hotSpot:NSMakePoint(hot_x, hot_y)];
        return cursor ? (ImPlatform_Cursor)CFBridgingRetain(cursor) : NULL;
    }
}

IMPLATFORM_API void ImPlatform_DestroyCursor(ImPlatform_Cursor cursor)
{
    if (cursor && (void*)cursor == g_Cursor)
        ImPlatform_SetCursor(NULL);
    if (cursor)
        CFRelease((CFTypeRef)cursor);
}

IMPLATFORM_API void ImPlatform_SetCursor(ImPlatform_Cursor cursor)
{
    g_Cursor = (void*)cursor;
    if (cursor)
        [(__bridge NSCursor*)g_Cursor set];
    ImPlatform_Cursor_Override(g_Cursor || g_MouseRelative);
}

IMPLATFORM_API bool ImPlatform_SetRelativeMouseMode(bool relative)
{
    if (relative == g_MouseRelative)
        return true;
    if (CGAssociateMouseAndMouseCursorPosition(relative ? false : true) != kCGErrorSuccess)
        return false;
    if (relative)
        [NSCursor hide];
    else
    {
        [NSCursor unhide];
        ImPlatform_ConsumeMouseMotion(NULL, NULL);
    }
    g_MouseRelative = relative;
    ImPlatform_Cursor_Override(g_Cursor || g_MouseRelative);
    return true;
}

IMPLATFORM_API bool ImPlatform_GetRelativeMouseMode(void)
{
    return g_MouseRelative;
}

IMPLATFORM_API bool ImPlatform_PlatformEvents(void)
{
    @autoreleasepool {
        // The first event is waited for up to the idle wait (ImPlatform_Pacing_Begin), the others are taken as they are
        const double wait = ImPlatform_Pacing_Begin();
        NSDate* until = wait >= 0.0 ? [NSDate dateWithTimeIntervalSinceNow:wait] : [NSDate distantPast];
        bool events = false;
        for (;;)
        {
            NSEvent* event = [NSApp nextEventMatchingMask:NSEventMaskAny untilDate:until inMode:NSDefaultRunLoopMode dequeue:YES];
            if (!event)
                break;
            events = true;
            until = [NSDate distantPast];
            if (g_MouseRelative && (event.type == NSEventTypeMouseMoved || event.type == NSEventTypeLeftMouseDragged ||
                                    event.type == NSEventTypeRightMouseDragged || event.type == NSEventTypeOtherMouseDragged))
                ImPlatform_Cursor_AddMotion((float)event.deltaX, (float)event.deltaY);
            [NSApp sendEvent:event];
        }
        ImPlatform_Pacing_End(events);
        ImPlatform_Native_Pump();
        NSCursor* cursor = (__bridge NSCursor*)g_Cursor;
        if (cursor && NSCursor.currentCursor != cursor)    // AppKit sets the arrow back over a window's edges
            [cursor set];

        if (g_Window.miniaturized)
        {
            [NSThread sleepForTimeInterval:0.01];
            return false;   // Skip frame
        }
        return true;
    }
}

// An application-defined event ends nextEventMatchingMask; postEvent:atStart: may be called from any thread.
IMPLATFORM_API void ImPlatform_WakeUp(void)
{
    @autoreleasepool {
        NSEvent* event = [NSEvent otherEventWithType:NSEventTypeApplicationDefined location:NSZeroPoint modifierFlags:0 timestamp:0
                                        windowNumber:0 context:nil subtype:0 data1:0 data2:0];
        [NSApp postEvent:event atStart:NO];
    }
}

// ImPlatform API - PlatformNewFrame
IMPLATFORM_API void ImPlatform_PlatformNewFrame(void)
{
    @autoreleasepool {
        ImGui_ImplOSX_NewFrame(g_Window.contentView);
    }
}

// ImPlatform API - ShutdownPostGfxAPI
IMPLATFORM_API void ImPlatform_ShutdownPostGfxAPI(void)
{
    @autoreleasepool {
        ImGui_ImplOSX_Shutdown();
    }
}

// ImPlatform API - DestroyWindow
IMPLATFORM_API void ImPlatform_DestroyWindow(void)
{
    @autoreleasepool {
        ImPlatform_Native_Shutdown();
        g_Window.delegate = nil;
        [g_Window close];
        g_Window = nil;
        g_Delegate = nil;
    }
}

// Window state. Fullscreen is the system's own (a space of its own, animated): ImPlatform_IsFullscreen follows once the
// animation is over.
IMPLATFORM_API void ImPlatform_SetFullscreen(bool fullscreen)
{
    @autoreleasepool {
        if (g_Window && fullscreen != ImPlatform_IsFullscreen())
            [g_Window toggleFullScreen:nil];
    }
}

IMPLATFORM_API bool ImPlatform_IsFullscreen(void)
{
    return g_Window && (g_Window.styleMask & NSWindowStyleMaskFullScreen) != 0;
}

IMPLATFORM_API void ImPlatform_SetAlwaysOnTop(bool on_top)
{
    g_Window.level = on_top ? NSFloatingWindowLevel : NSNormalWindowLevel;
}

// The application's Dock icon: macOS gives windows no icon of their own.
IMPLATFORM_API bool ImPlatform_SetWindowIcon(const unsigned char* rgba, int width, int height)
{
    if (!rgba || width <= 0 || height <= 0)
        return false;
    @autoreleasepool {
        NSBitmapImageRep* rep = [[NSBitmapImageRep alloc] initWithBitmapDataPlanes:NULL pixelsWide:width pixelsHigh:height bitsPerSample:8
                                                                   samplesPerPixel:4 hasAlpha:YES isPlanar:NO colorSpaceName:NSDeviceRGBColorSpace
                                                                      bitmapFormat:NSBitmapFormatAlphaNonpremultiplied bytesPerRow:width * 4 bitsPerPixel:32];
        if (!rep || !rep.bitmapData)
            return false;
        memcpy(rep.bitmapData, rgba, (size_t)width * height * 4);
        NSImage* image = [[NSImage alloc] initWithSize:NSMakeSize(width, height)];
        [image addRepresentation:rep];
        NSApp.applicationIconImage = image;
        return true;
    }
}

IMPLATFORM_API void ImPlatform_SetWindowTitle(const char* title)
{
    @autoreleasepool {
        NSString* text = title ? [NSString stringWithUTF8String:title] : nil;
        if (g_Window && text)
            g_Window.title = text;
    }
}

// Cocoa's origin is the bottom left corner of the first screen; Dear ImGui's monitors (imgui_impl_osx) start at its top
// left corner, as ImPlatform_CreateWindow's position.
static CGFloat ImPlatform_Apple_ScreenTop(void)
{
    return NSScreen.screens.count > 0 ? NSScreen.screens[0].frame.size.height : 0.0;
}

IMPLATFORM_API void ImPlatform_GetWindowRect(int* x, int* y, int* width, int* height)
{
    @autoreleasepool {
        const NSRect content = g_Window ? [g_Window contentRectForFrameRect:g_Window.frame] : NSZeroRect;
        if (x) *x = (int)content.origin.x;
        if (y) *y = (int)(ImPlatform_Apple_ScreenTop() - content.origin.y - content.size.height);
        if (width) *width = (int)content.size.width;
        if (height) *height = (int)content.size.height;
    }
}

IMPLATFORM_API void ImPlatform_SetWindowRect(int x, int y, int width, int height)
{
    @autoreleasepool {
        if (!g_Window)
            return;
        const NSRect content = NSMakeRect(x, ImPlatform_Apple_ScreenTop() - y - height, width, height);
        [g_Window setFrame:[g_Window frameRectForContentRect:content] display:YES];
    }
}

// Internal API - Get DPI scale: 1, as Dear ImGui's GLFW and SDL backends report on macOS. The window is sized in
// points, and io.DisplayFramebufferScale (the backing scale factor) does the scaling.
float ImPlatform_App_GetDpiScale_Apple(void)
{
    return 1.0f;
}

#endif // IM_CURRENT_PLATFORM == IM_PLATFORM_APPLE
