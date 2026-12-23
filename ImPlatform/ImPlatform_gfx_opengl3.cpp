// dear imgui: Graphics API Abstraction - OpenGL 3 Backend
// This handles OpenGL context creation, rendering, and presentation

#include "ImPlatform_Internal.h"

#if defined(IM_CURRENT_GFX) && (IM_CURRENT_GFX == IM_GFX_OPENGL3)

#include <stdint.h>  // For uint16_t, uint32_t
#include <stdio.h>   // For fprintf, stderr
#include <string.h>  // For memset, memcpy
#include "../imgui/backends/imgui_impl_opengl3.h"
#ifdef __EMSCRIPTEN__
#include <emscripten/html5.h>
#include <emscripten/html5_webgl.h>
// WebGL 2: GL entry points from the WebGL context (the loader would look for a desktop OpenGL library). Those WebGL
// does not have are null, and what needs them reports itself unsupported.
static GL3WglProc ImPlatform_WebGLProc(const char* name)
{
    void* proc = emscripten_webgl_get_proc_address(name);
    return (GL3WglProc)(proc != nullptr ? proc : emscripten_webgl2_get_proc_address(name));
}
#define imgl3wGetProcAddress(name) ImPlatform_WebGLProc(name)
#endif

// Note: OpenGL loader is included in ImPlatform_Internal.h

// Define additional GL constants not in the stripped loader
#ifndef GL_RGB
#define GL_RGB                            0x1907
#endif
#ifndef GL_RGB8
#define GL_RGB8                           0x8051
#endif
#ifndef GL_RGBA8
#define GL_RGBA8                          0x8058
#endif
#ifndef GL_RGBA16
#define GL_RGBA16                         0x805B
#endif
#ifndef GL_LINES
#define GL_LINES                          0x0001
#endif
#ifndef GL_ZERO
#define GL_ZERO                           0
#endif
#ifndef GL_SRC_COLOR
#define GL_SRC_COLOR                      0x0300
#define GL_ONE_MINUS_SRC_COLOR            0x0301
#define GL_DST_ALPHA                      0x0304
#define GL_ONE_MINUS_DST_ALPHA            0x0305
#define GL_DST_COLOR                      0x0306
#define GL_ONE_MINUS_DST_COLOR            0x0307
#endif
#ifndef GL_FUNC_SUBTRACT
#define GL_MIN                            0x8007
#define GL_MAX                            0x8008
#define GL_FUNC_SUBTRACT                  0x800A
#define GL_FUNC_REVERSE_SUBTRACT          0x800B
#endif
#ifndef GL_POINTS
#define GL_POINTS                         0x0000
#endif
#ifndef GL_TEXTURE_INTERNAL_FORMAT
#define GL_TEXTURE_INTERNAL_FORMAT        0x1003
#endif
#ifndef GL_RED
#define GL_RED                            0x1903
#endif
#ifndef GL_RG
#define GL_RG                             0x8227
#endif
#ifndef GL_R8
#define GL_R8                             0x8229
#endif
#ifndef GL_R16
#define GL_R16                            0x822A
#endif
#ifndef GL_RG8
#define GL_RG8                            0x822B
#endif
#ifndef GL_RG16
#define GL_RG16                           0x822C
#endif
#ifndef GL_R32F
#define GL_R32F                           0x822E
#endif
#ifndef GL_RG32F
#define GL_RG32F                          0x8230
#endif
#ifndef GL_RGBA32F
#define GL_RGBA32F                        0x8814
#endif
#ifndef GL_UNSIGNED_SHORT
#define GL_UNSIGNED_SHORT                 0x1403
#endif
#ifndef GL_BYTE
#define GL_BYTE                           0x1400
#endif
#ifndef GL_SHORT
#define GL_SHORT                          0x1402
#endif
#ifndef GL_INT
#define GL_INT                            0x1404
#endif
#ifndef GL_DEPTH_STENCIL
#define GL_DEPTH_STENCIL                  0x84F9
#endif
#ifndef GL_FLOAT_32_UNSIGNED_INT_24_8_REV
#define GL_FLOAT_32_UNSIGNED_INT_24_8_REV 0x8DAD
#endif
#ifndef GL_RED_INTEGER
#define GL_RED_INTEGER                    0x8D94
#endif
#ifndef GL_R8I
#define GL_R8I                            0x8231
#endif
#ifndef GL_R8UI
#define GL_R8UI                           0x8232
#endif
#ifndef GL_R16I
#define GL_R16I                           0x8233
#endif
#ifndef GL_R16UI
#define GL_R16UI                          0x8234
#endif
#ifndef GL_R32I
#define GL_R32I                           0x8235
#endif
#ifndef GL_R32UI
#define GL_R32UI                          0x8236
#endif
// BGRA format
#ifndef GL_BGRA
#define GL_BGRA                           0x80E1
#endif
// Extended RGB formats
#ifndef GL_RGB16
#define GL_RGB16                          0x8054
#endif
// Half-float formats
#ifndef GL_HALF_FLOAT
#define GL_HALF_FLOAT                     0x140B
#endif
#ifndef GL_R16F
#define GL_R16F                           0x822D
#endif
#ifndef GL_RG16F
#define GL_RG16F                          0x822F
#endif
#ifndef GL_RGBA16F
#define GL_RGBA16F                        0x881A
#endif
#ifndef GL_RGB16F
#define GL_RGB16F                         0x881B
#endif
#ifndef GL_RGB32F
#define GL_RGB32F                         0x8815
#endif
// sRGB formats
#ifndef GL_SRGB8
#define GL_SRGB8                          0x8C41
#endif
#ifndef GL_SRGB8_ALPHA8
#define GL_SRGB8_ALPHA8                   0x8C43
#endif
// Packed formats
#ifndef GL_RGB10_A2
#define GL_RGB10_A2                       0x8059
#endif
#ifndef GL_UNSIGNED_INT_2_10_10_10_REV
#define GL_UNSIGNED_INT_2_10_10_10_REV    0x8368
#endif
// Depth/stencil formats
#ifndef GL_DEPTH_COMPONENT
#define GL_DEPTH_COMPONENT                0x1902
#endif
#ifndef GL_DEPTH_COMPONENT16
#define GL_DEPTH_COMPONENT16              0x81A5
#endif
#ifndef GL_DEPTH_COMPONENT32F
#define GL_DEPTH_COMPONENT32F             0x8CAC
#endif
#ifndef GL_UNSIGNED_INT_24_8
#define GL_UNSIGNED_INT_24_8              0x84FA
#endif
#ifndef GL_DEPTH24_STENCIL8
#define GL_DEPTH24_STENCIL8               0x88F0
#endif
#ifndef GL_DEPTH32F_STENCIL8
#define GL_DEPTH32F_STENCIL8              0x8CAD
#endif
// Texture level query
#ifndef GL_TEXTURE_WIDTH
#define GL_TEXTURE_WIDTH                  0x1000
#endif
#ifndef GL_TEXTURE_HEIGHT
#define GL_TEXTURE_HEIGHT                 0x1001
#endif
// Framebuffer objects (render-to-texture, texture copy)
#ifndef GL_FRAMEBUFFER
#define GL_FRAMEBUFFER                    0x8D40
#endif
#ifndef GL_READ_FRAMEBUFFER
#define GL_READ_FRAMEBUFFER               0x8CA8
#endif
#ifndef GL_DRAW_FRAMEBUFFER
#define GL_DRAW_FRAMEBUFFER               0x8CA9
#endif
#ifndef GL_FRAMEBUFFER_BINDING
#define GL_FRAMEBUFFER_BINDING            0x8CA6
#endif
#ifndef GL_COLOR_ATTACHMENT0
#define GL_COLOR_ATTACHMENT0              0x8CE0
#endif
// Program binary (GL 4.1 / ARB_get_program_binary)
#ifndef GL_PROGRAM_BINARY_LENGTH
#define GL_PROGRAM_BINARY_LENGTH          0x8741
#endif

// Load additional GL function pointers not in the stripped loader
typedef void (APIENTRYP PFNGLUNIFORM1FVPROC) (GLint location, GLsizei count, const GLfloat *value);
typedef void (APIENTRYP PFNGLUNIFORM2FVPROC) (GLint location, GLsizei count, const GLfloat *value);
typedef void (APIENTRYP PFNGLUNIFORM3FVPROC) (GLint location, GLsizei count, const GLfloat *value);
typedef void (APIENTRYP PFNGLUNIFORM4FVPROC) (GLint location, GLsizei count, const GLfloat *value);
typedef void (APIENTRYP PFNGLUNIFORM1IVPROC) (GLint location, GLsizei count, const GLint *value);
typedef void (APIENTRYP PFNGLGETTEXLEVELPARAMETERIVPROC) (GLenum target, GLint level, GLenum pname, GLint *params);
// GL 3.3 sampler objects
typedef void (APIENTRYP PFNGLGENSAMPLERSPROC)         (GLsizei count, GLuint *samplers);
typedef void (APIENTRYP PFNGLDELETESAMPLERSPROC)      (GLsizei count, const GLuint *samplers);
typedef void (APIENTRYP PFNGLBINDSAMPLERPROC)         (GLuint unit, GLuint sampler);
typedef void (APIENTRYP PFNGLSAMPLERPARAMETERIPROC)   (GLuint sampler, GLenum pname, GLint param);
// GL 4.1 program binary (shader cache)
typedef void (APIENTRYP PFNGLPROGRAMBINARYPROC)       (GLuint program, GLenum binaryFormat, const void* binary, GLsizei length);
typedef void (APIENTRYP PFNGLGETPROGRAMBINARYPROC)    (GLuint program, GLsizei bufSize, GLsizei* length, GLenum* binaryFormat, void* binary);

static PFNGLUNIFORM1FVPROC glUniform1fv_Ptr = NULL;
static PFNGLUNIFORM2FVPROC glUniform2fv_Ptr = NULL;
static PFNGLUNIFORM3FVPROC glUniform3fv_Ptr = NULL;
static PFNGLUNIFORM4FVPROC glUniform4fv_Ptr = NULL;
static PFNGLUNIFORM1IVPROC glUniform1iv_Ptr = NULL;
static PFNGLGETTEXLEVELPARAMETERIVPROC glGetTexLevelParameteriv_Ptr = NULL;
static PFNGLGENSAMPLERSPROC       glGenSamplers_Ptr       = NULL;
static PFNGLDELETESAMPLERSPROC    glDeleteSamplers_Ptr    = NULL;
static PFNGLBINDSAMPLERPROC       glBindSampler_Ptr       = NULL;
static PFNGLSAMPLERPARAMETERIPROC glSamplerParameteri_Ptr = NULL;
// Uniform buffers (GL 3.1): Slang emits every HLSL cbuffer as a std140 uniform
// block, at the binding of its register (b0 = vertexBuffer, b1 = parameters).
#ifndef GL_UNIFORM_BUFFER
#define GL_UNIFORM_BUFFER 0x8A11
#endif
typedef void (APIENTRYP PFNIMPGLBINDBUFFERBASEPROC)(GLenum target, GLuint index, GLuint buffer);
static PFNIMPGLBINDBUFFERBASEPROC glBindBufferBase_Ptr = NULL;
// Uniform blocks bound by name (GL 3.1) and attribute introspection (GL 2.0), not in Dear ImGui's loader
typedef GLuint (APIENTRYP PFNIMPGLGETUNIFORMBLOCKINDEXPROC)(GLuint program, const char* name);
typedef void (APIENTRYP PFNIMPGLUNIFORMBLOCKBINDINGPROC)(GLuint program, GLuint index, GLuint binding);
typedef void (APIENTRYP PFNIMPGLGETACTIVEATTRIBPROC)(GLuint program, GLuint index, GLsizei buf_size, GLsizei* length, GLint* size, GLenum* type, char* name);
static PFNIMPGLGETUNIFORMBLOCKINDEXPROC glGetUniformBlockIndex_Ptr = NULL;
static PFNIMPGLUNIFORMBLOCKBINDINGPROC  glUniformBlockBinding_Ptr = NULL;
static PFNIMPGLGETACTIVEATTRIBPROC      glGetActiveAttrib_Ptr = NULL;
static PFNIMPGLGETACTIVEATTRIBPROC      glGetActiveUniform_Ptr = NULL;     // Same signature as glGetActiveAttrib
// 3D textures (GL 1.2), not in Dear ImGui's loader
#define IMP_GL_TEXTURE_3D 0x806F
#define IMP_GL_TEXTURE_WRAP_R 0x8072
typedef void (APIENTRYP PFNIMPGLTEXIMAGE3DPROC)(GLenum target, GLint level, GLint internal_format, GLsizei width, GLsizei height, GLsizei depth, GLint border, GLenum format, GLenum type, const void* pixels);
static PFNIMPGLTEXIMAGE3DPROC glTexImage3D_Ptr = NULL;
static ImVector<GLuint> g_GL_Textures3D; // names created by ImPlatform_CreateTexture3D: bound to GL_TEXTURE_3D

// The internal format and size of each 2D texture ImPlatform creates, recorded then: OpenGL ES 3.0 (WebGL 2) has no
// glGetTexLevelParameteriv to ask them. Textures made elsewhere (Dear ImGui's) are asked where the query exists.
static ImGuiStorage g_GL_TexFormat, g_GL_TexWidth, g_GL_TexHeight;
static void ImPlatform_GL_RecordTexture(GLuint tex, GLint internal_format, GLint width, GLint height)
{
    g_GL_TexFormat.SetInt((ImGuiID)tex, internal_format);
    g_GL_TexWidth.SetInt((ImGuiID)tex, width);
    g_GL_TexHeight.SetInt((ImGuiID)tex, height);
}
// False when neither the record nor the query knows the texture. Binds it to GL_TEXTURE_2D for the query.
static bool ImPlatform_GL_TextureInfo(GLuint tex, GLint* internal_format, GLint* width, GLint* height)
{
    const GLint recorded = (GLint)g_GL_TexFormat.GetInt((ImGuiID)tex, 0);
    if (recorded != 0)
    {
        if (internal_format) *internal_format = recorded;
        if (width) *width = (GLint)g_GL_TexWidth.GetInt((ImGuiID)tex, 0);
        if (height) *height = (GLint)g_GL_TexHeight.GetInt((ImGuiID)tex, 0);
        return true;
    }
    if (!glGetTexLevelParameteriv_Ptr)
        return false;
    glBindTexture(GL_TEXTURE_2D, tex);
    if (internal_format) glGetTexLevelParameteriv_Ptr(GL_TEXTURE_2D, 0, 0x1003 /* GL_TEXTURE_INTERNAL_FORMAT */, internal_format);
    if (width) glGetTexLevelParameteriv_Ptr(GL_TEXTURE_2D, 0, GL_TEXTURE_WIDTH, width);
    if (height) glGetTexLevelParameteriv_Ptr(GL_TEXTURE_2D, 0, GL_TEXTURE_HEIGHT, height);
    return true;
}
static PFNGLPROGRAMBINARYPROC     glProgramBinary_Ptr     = NULL;
static PFNGLGETPROGRAMBINARYPROC  glGetProgramBinary_Ptr  = NULL;

#if defined(IM_CURRENT_PLATFORM) && (IM_CURRENT_PLATFORM == IM_PLATFORM_WIN32)
    // Need to link with opengl32.lib
    #pragma comment(lib, "opengl32")
#elif defined(IM_CURRENT_PLATFORM) && (IM_CURRENT_PLATFORM == IM_PLATFORM_GLFW)
    #include <GLFW/glfw3.h>
#elif defined(IM_CURRENT_PLATFORM) && (IM_CURRENT_PLATFORM == IM_PLATFORM_SDL2)
    #include <SDL.h>
    #include <SDL_opengl.h>
#elif defined(IM_CURRENT_PLATFORM) && (IM_CURRENT_PLATFORM == IM_PLATFORM_SDL3)
    #include <SDL3/SDL.h>
    #include <SDL3/SDL_opengl.h>
#endif

// Global state
static ImPlatform_GfxData_OpenGL3 g_GfxData = {};
unsigned int g_ImPlatform_BackbufferW = 0;
unsigned int g_ImPlatform_BackbufferH = 0;

// Render texture tracking
struct ImPlatform_RTTracking_GL {
    GLuint       tex;
    GLuint       depth;     // Renderbuffer, 0 without (ImPlatform_CreateRenderTextureWithDepth)
    unsigned int width, height;
    ImPlatform_RTTracking_GL* next;
};
static ImPlatform_RTTracking_GL* g_RTTrackingHead = nullptr;

// Saved GL state for Begin/EndRenderToTexture
// Render-target stack (Push/PopRenderTarget; Begin/EndRenderToTexture use it too).
struct ImPlatform_SavedTarget_GL { GLint fbo; GLint viewport[4]; GLint scissor[4]; GLboolean scissorOn; GLuint ownFbo; };
static ImPlatform_SavedTarget_GL g_TargetStack[8] = {};
static int                       g_TargetDepth = 0;

// Framebuffer entry points (not in Dear ImGui's stripped loader), loaded on first use.
#ifndef GL_READ_FRAMEBUFFER
#define GL_READ_FRAMEBUFFER          0x8CA8
#endif
#ifndef GL_DRAW_FRAMEBUFFER
#define GL_DRAW_FRAMEBUFFER          0x8CA9
#endif
#ifndef GL_READ_FRAMEBUFFER_BINDING
#define GL_READ_FRAMEBUFFER_BINDING  0x8CAA
#endif
#ifndef GL_DRAW_FRAMEBUFFER_BINDING
#define GL_DRAW_FRAMEBUFFER_BINDING  0x8CA6
#endif
struct ImPlatform_FboFns_GL
{
    void (APIENTRYP Gen)(GLsizei, GLuint*);
    void (APIENTRYP Delete)(GLsizei, const GLuint*);
    void (APIENTRYP Bind)(GLenum, GLuint);
    void (APIENTRYP Texture2D)(GLenum, GLenum, GLenum, GLuint, GLint);
    void (APIENTRYP Blit)(GLint, GLint, GLint, GLint, GLint, GLint, GLint, GLint, GLbitfield, GLenum);
};
static const ImPlatform_FboFns_GL* ImPlatform_GL_Fbo()
{
    static ImPlatform_FboFns_GL fns = {};
    static bool loaded = false;
    if (!loaded)
    {
        loaded = true;
        *(void**)&fns.Gen       = (void*)imgl3wGetProcAddress("glGenFramebuffers");
        *(void**)&fns.Delete    = (void*)imgl3wGetProcAddress("glDeleteFramebuffers");
        *(void**)&fns.Bind      = (void*)imgl3wGetProcAddress("glBindFramebuffer");
        *(void**)&fns.Texture2D = (void*)imgl3wGetProcAddress("glFramebufferTexture2D");
        *(void**)&fns.Blit      = (void*)imgl3wGetProcAddress("glBlitFramebuffer");
    }
    return (fns.Gen && fns.Delete && fns.Bind && fns.Texture2D && fns.Blit) ? &fns : NULL;
}

// Depth buffers and depth, cull states (not in Dear ImGui's stripped loader either), loaded on first use.
#define IMP_GL_RENDERBUFFER       0x8D41
#define IMP_GL_DEPTH_ATTACHMENT   0x8D00
#define IMP_GL_DEPTH_BUFFER_BIT   0x00000100
struct ImPlatform_DepthFns_GL
{
    void (APIENTRYP GenRenderbuffers)(GLsizei, GLuint*);
    void (APIENTRYP DeleteRenderbuffers)(GLsizei, const GLuint*);
    void (APIENTRYP BindRenderbuffer)(GLenum, GLuint);
    void (APIENTRYP RenderbufferStorage)(GLenum, GLenum, GLsizei, GLsizei);
    void (APIENTRYP FramebufferRenderbuffer)(GLenum, GLenum, GLenum, GLuint);
    void (APIENTRYP DepthFunc)(GLenum);
    void (APIENTRYP DepthMask)(GLboolean);
    void (APIENTRYP FrontFace)(GLenum);
};
static const ImPlatform_DepthFns_GL* ImPlatform_GL_Depth()
{
    static ImPlatform_DepthFns_GL fns = {};
    static bool loaded = false;
    if (!loaded)
    {
        loaded = true;
        *(void**)&fns.GenRenderbuffers        = (void*)imgl3wGetProcAddress("glGenRenderbuffers");
        *(void**)&fns.DeleteRenderbuffers     = (void*)imgl3wGetProcAddress("glDeleteRenderbuffers");
        *(void**)&fns.BindRenderbuffer        = (void*)imgl3wGetProcAddress("glBindRenderbuffer");
        *(void**)&fns.RenderbufferStorage     = (void*)imgl3wGetProcAddress("glRenderbufferStorage");
        *(void**)&fns.FramebufferRenderbuffer = (void*)imgl3wGetProcAddress("glFramebufferRenderbuffer");
        *(void**)&fns.DepthFunc               = (void*)imgl3wGetProcAddress("glDepthFunc");
        *(void**)&fns.DepthMask               = (void*)imgl3wGetProcAddress("glDepthMask");
        *(void**)&fns.FrontFace               = (void*)imgl3wGetProcAddress("glFrontFace");
    }
    return (fns.GenRenderbuffers && fns.DeleteRenderbuffers && fns.BindRenderbuffer && fns.RenderbufferStorage
            && fns.FramebufferRenderbuffer && fns.DepthFunc && fns.DepthMask && fns.FrontFace) ? &fns : NULL;
}

// ImPlatform_DrawQuadNow resources (created on first use)
// Vertex array and framebuffer objects belong to one context, and each platform window of GLFW and SDL has its own
// (buffers, textures and programs are shared): the direct draws create theirs for one use and delete them after it,
// as Dear ImGui's backend does with its vertex array object.
static GLuint g_QuadVBO = 0, g_QuadIBO = 0;

// Cached draw data for custom shader callbacks (needed for multi-viewport support)
static ImDrawData* g_CurrentDrawData = nullptr;

// Sampler override state - [filter][wrap]: filter 0=Nearest 1=Linear, wrap 0=Clamp 1=Wrap 2=Mirror
static GLuint g_Samplers[2][3]  = {};
static GLuint g_SamplerStack[8] = {};
static int    g_SamplerDepth    = 0;

#if defined(IM_CURRENT_PLATFORM) && (IM_CURRENT_PLATFORM == IM_PLATFORM_WIN32)
static HGLRC g_hRC = NULL; // Shared GL context for main window
static int g_Width = 1280;
static int g_Height = 800;

// Data stored per platform window (for multi-viewports)
struct WGL_WindowData { HDC hDC; };
static WGL_WindowData g_MainWindow;

#ifdef IMGUI_HAS_VIEWPORT
// Forward declarations for viewport hooks
static void Hook_Renderer_CreateWindow(ImGuiViewport* viewport);
static void Hook_Renderer_DestroyWindow(ImGuiViewport* viewport);
static void Hook_Platform_RenderWindow(ImGuiViewport* viewport, void*);
static void Hook_Renderer_SwapBuffers(ImGuiViewport* viewport, void*);
#endif // IMGUI_HAS_VIEWPORT
#endif

// Internal API - Create OpenGL context
#if defined(IM_CURRENT_PLATFORM) && (IM_CURRENT_PLATFORM == IM_PLATFORM_WIN32)
bool ImPlatform_Gfx_CreateDevice_OpenGL3(void* hWnd, ImPlatform_GfxData_OpenGL3* pData)
{
    HWND hwnd = (HWND)hWnd;
    HDC hDc = ::GetDC(hwnd);
    PIXELFORMATDESCRIPTOR pfd = { 0 };
    pfd.nSize = sizeof(pfd);
    pfd.nVersion = 1;
    pfd.dwFlags = PFD_DRAW_TO_WINDOW | PFD_SUPPORT_OPENGL | PFD_DOUBLEBUFFER;
    pfd.iPixelType = PFD_TYPE_RGBA;
    pfd.cColorBits = 32;

    const int pf = ::ChoosePixelFormat(hDc, &pfd);
    if (pf == 0)
        return false;
    if (::SetPixelFormat(hDc, pf, &pfd) == FALSE)
        return false;
    ::ReleaseDC(hwnd, hDc);

    pData->hDC = ::GetDC(hwnd);
    if (!g_hRC)
    {
        // Create legacy context (same approach as upstream example_win32_opengl3, see #9427)
        HGLRC tempRC = wglCreateContext(pData->hDC);
        if (!tempRC) { ::ReleaseDC(hwnd, pData->hDC); return false; }
        if (!wglMakeCurrent(pData->hDC, tempRC))
        {
            wglDeleteContext(tempRC);
            ::ReleaseDC(hwnd, pData->hDC);
            return false;
        }

        // Get context version.
        // Query GL 1.1 entry points directly from opengl32.dll: ImGui's GL loader is not initialized yet at this point.
        typedef void (WINAPI* GetIntegervFn)(GLenum, GLint*);
        typedef const GLubyte* (WINAPI* GetStringFn)(GLenum);
        HMODULE opengl32 = ::GetModuleHandleA("opengl32.dll");
        GetIntegervFn get_integerv = opengl32 ? (GetIntegervFn)(void*)::GetProcAddress(opengl32, "glGetIntegerv") : NULL;
        GetStringFn get_string = opengl32 ? (GetStringFn)(void*)::GetProcAddress(opengl32, "glGetString") : NULL;
        GLint major = 0, minor = 0;
        if (get_integerv)
        {
            get_integerv(0x821B, &major); // GL_MAJOR_VERSION
            get_integerv(0x821C, &minor); // GL_MINOR_VERSION
        }
        const char* gl_version_str = get_string ? (const char*)get_string(0x1F02 /*GL_VERSION*/) : NULL;
        if (major == 0 && minor == 0 && gl_version_str)
        {
            // Query GL_VERSION in desktop GL 2.x, the string will start with "<major>.<minor>"
#ifdef _MSC_VER
            sscanf_s(gl_version_str, "%d.%d", &major, &minor);
#else
            sscanf(gl_version_str, "%d.%d", &major, &minor);
#endif
        }
        const GLuint gl_version = (GLuint)(major * 100 + minor * 10);

        // Keep temporary context: already OpenGL 3.0+.
        g_hRC = tempRC;
        if (gl_version < 300)
        {
            typedef HGLRC (WINAPI* PFNWGLCREATECONTEXTATTRIBSARBPROC)(HDC, HGLRC, const int*);
            const PFNWGLCREATECONTEXTATTRIBSARBPROC wglCreateContextAttribsARB = (PFNWGLCREATECONTEXTATTRIBSARBPROC)(void*)wglGetProcAddress("wglCreateContextAttribsARB");

            // GL 3.0
            const int attribs[] =
            {
                0x2091, 3,      // WGL_CONTEXT_MAJOR_VERSION_ARB
                0x2092, 0,      // WGL_CONTEXT_MINOR_VERSION_ARB
                0x9126, 0x0001, // WGL_CONTEXT_PROFILE_MASK_ARB, WGL_CONTEXT_CORE_PROFILE_BIT_ARB
                0
            };
            HGLRC newRC = NULL;
            if (wglCreateContextAttribsARB)
                newRC = wglCreateContextAttribsARB(pData->hDC, 0, attribs);

            // If we managed to create 3.0+ context: use that one and destroy the temporary OpenGL 2.x compatibility context.
            if (newRC)
            {
                wglMakeCurrent(NULL, NULL);
                wglDeleteContext(tempRC);
                g_hRC = newRC;
            }
        }
    }
    pData->hRC = g_hRC;

    wglMakeCurrent(pData->hDC, pData->hRC);

    // Store main window HDC for viewport system (only for the first window created)
    // Viewport windows will also call this function, but we don't want to overwrite the main window HDC
    if (g_MainWindow.hDC == NULL)
        g_MainWindow.hDC = pData->hDC;

    return true;
}

void ImPlatform_Gfx_CleanupDevice_OpenGL3(void* hWnd, ImPlatform_GfxData_OpenGL3* pData)
{
    HWND hwnd = (HWND)hWnd;
    wglMakeCurrent(NULL, NULL);
    ::ReleaseDC(hwnd, pData->hDC);
}
#elif defined(IM_CURRENT_PLATFORM) && (IM_CURRENT_PLATFORM == IM_PLATFORM_GLFW)
bool ImPlatform_Gfx_CreateDevice_OpenGL3(void* pWindow, ImPlatform_GfxData_OpenGL3* pData)
{
    // GLFW creates and manages the OpenGL context automatically
    (void)pWindow;
    (void)pData;
    return true;
}

void ImPlatform_Gfx_CleanupDevice_OpenGL3(void* pWindow, ImPlatform_GfxData_OpenGL3* pData)
{
    // GLFW destroys the context automatically
    (void)pWindow;
    (void)pData;
}
#elif defined(IM_CURRENT_PLATFORM) && ((IM_CURRENT_PLATFORM == IM_PLATFORM_SDL2) || (IM_CURRENT_PLATFORM == IM_PLATFORM_SDL3))
bool ImPlatform_Gfx_CreateDevice_OpenGL3(void* pWindow, void* glContext, ImPlatform_GfxData_OpenGL3* pData)
{
    // SDL creates and manages the OpenGL context
    (void)pWindow;
    (void)glContext;
    (void)pData;
    return true;
}

void ImPlatform_Gfx_CleanupDevice_OpenGL3(void* pWindow, void* glContext, ImPlatform_GfxData_OpenGL3* pData)
{
    // SDL destroys the context in the app backend
    (void)pWindow;
    (void)glContext;
    (void)pData;
}
#endif

// Internal API - Get OpenGL3 gfx data
ImPlatform_GfxData_OpenGL3* ImPlatform_Gfx_GetData_OpenGL3(void)
{
    return &g_GfxData;
}

// ImPlatform API - InitGfxAPI
IMPLATFORM_API bool ImPlatform_InitGfxAPI(void)
{
#if defined(IM_CURRENT_PLATFORM) && (IM_CURRENT_PLATFORM == IM_PLATFORM_WIN32)
    HWND hWnd = ImPlatform_App_GetHWND();
    if (!ImPlatform_Gfx_CreateDevice_OpenGL3(hWnd, &g_GfxData))
    {
        return false;
    }
    return true;
#elif defined(IM_CURRENT_PLATFORM) && (IM_CURRENT_PLATFORM == IM_PLATFORM_GLFW)
    GLFWwindow* pWindow = ImPlatform_App_GetGLFWWindow();
    if (!ImPlatform_Gfx_CreateDevice_OpenGL3(pWindow, &g_GfxData))
    {
        return false;
    }
    return true;
#elif defined(IM_CURRENT_PLATFORM) && (IM_CURRENT_PLATFORM == IM_PLATFORM_SDL2)
    SDL_Window* pWindow = ImPlatform_App_GetSDL2Window();
    SDL_GLContext glContext = ImPlatform_App_GetData_SDL2()->glContext;
    if (!ImPlatform_Gfx_CreateDevice_OpenGL3(pWindow, glContext, &g_GfxData))
    {
        return false;
    }
    return true;
#elif defined(IM_CURRENT_PLATFORM) && (IM_CURRENT_PLATFORM == IM_PLATFORM_SDL3)
    SDL_Window* pWindow = ImPlatform_App_GetSDL3Window();
    SDL_GLContext glContext = ImPlatform_App_GetData_SDL3()->glContext;
    if (!ImPlatform_Gfx_CreateDevice_OpenGL3(pWindow, glContext, &g_GfxData))
    {
        return false;
    }
    return true;
#else
    return false;
#endif
}

#ifdef __EMSCRIPTEN__
// WebGL's context lost (the GPU process restarted, the page long in the background), then given back by the browser
// with none of its objects: frames are skipped meanwhile, then Dear ImGui's renderer and ImPlatform's samplers are
// made again (ImPlatform_GfxCheck; Dear ImGui makes its textures again). What the application made through ImPlatform
// (textures, shaders, programs) draws nothing afterwards.
enum ImPlatform_WebGLState { ImPlatform_WebGL_InUse, ImPlatform_WebGL_Lost, ImPlatform_WebGL_Restored };
static ImPlatform_WebGLState g_WebGLState = ImPlatform_WebGL_InUse;

static EM_BOOL ImPlatform_WebGL_OnContextEvent(int type, const void*, void*)
{
    g_WebGLState = type == EMSCRIPTEN_EVENT_WEBGLCONTEXTLOST ? ImPlatform_WebGL_Lost : ImPlatform_WebGL_Restored;
    return EM_TRUE;     // The loss' default prevented: the browser may give the context back.
}
#endif

// Create 6 sampler objects for all filter/wrap combinations (GL 3.3+)
static void ImPlatform_GL_CreateSamplers(void)
{
    if (glGenSamplers_Ptr && glSamplerParameteri_Ptr)
    {
        static const GLint kMinMag[2] = { 0x2600 /*GL_NEAREST*/, 0x2601 /*GL_LINEAR*/ };
        static const GLint kWrap[3]   = { 0x812F /*GL_CLAMP_TO_EDGE*/, 0x2901 /*GL_REPEAT*/, 0x8370 /*GL_MIRRORED_REPEAT*/ };
        for (int f = 0; f < 2; ++f)
        for (int w = 0; w < 3; ++w)
        {
            glGenSamplers_Ptr(1, &g_Samplers[f][w]);
            glSamplerParameteri_Ptr(g_Samplers[f][w], 0x2801 /*GL_TEXTURE_MIN_FILTER*/, kMinMag[f]);
            glSamplerParameteri_Ptr(g_Samplers[f][w], 0x2800 /*GL_TEXTURE_MAG_FILTER*/, kMinMag[f]);
            glSamplerParameteri_Ptr(g_Samplers[f][w], 0x2802 /*GL_TEXTURE_WRAP_S*/,     kWrap[w]);
            glSamplerParameteri_Ptr(g_Samplers[f][w], 0x2803 /*GL_TEXTURE_WRAP_T*/,     kWrap[w]);
        }
    }
}

// ImPlatform API - InitGfx
IMPLATFORM_API bool ImPlatform_InitGfx(void)
{
    // The GL version is selected by the platform backend when creating the context.
    // Let the renderer backend select a GLSL version matching the context it gets (same as upstream examples, see #9427).
    const char* glsl_version = nullptr;

#ifdef __EMSCRIPTEN__
    imgl3wInit2(ImPlatform_WebGLProc);      // The loader's table, which ImPlatform's own GL calls go through.
    static bool context_events = false;
    if (!context_events)
    {
        emscripten_set_webglcontextlost_callback("#canvas", nullptr, false, ImPlatform_WebGL_OnContextEvent);
        emscripten_set_webglcontextrestored_callback("#canvas", nullptr, false, ImPlatform_WebGL_OnContextEvent);
        context_events = true;
    }
#endif
    if (!ImGui_ImplOpenGL3_Init(glsl_version))
        return false;

    // Load additional GL function pointers not in the stripped loader
    glUniform1fv_Ptr = (PFNGLUNIFORM1FVPROC)imgl3wGetProcAddress("glUniform1fv");
    glUniform2fv_Ptr = (PFNGLUNIFORM2FVPROC)imgl3wGetProcAddress("glUniform2fv");
    glUniform3fv_Ptr = (PFNGLUNIFORM3FVPROC)imgl3wGetProcAddress("glUniform3fv");
    glUniform4fv_Ptr = (PFNGLUNIFORM4FVPROC)imgl3wGetProcAddress("glUniform4fv");
    glUniform1iv_Ptr = (PFNGLUNIFORM1IVPROC)imgl3wGetProcAddress("glUniform1iv");
    glGetTexLevelParameteriv_Ptr = (PFNGLGETTEXLEVELPARAMETERIVPROC)imgl3wGetProcAddress("glGetTexLevelParameteriv");

    glGenSamplers_Ptr       = (PFNGLGENSAMPLERSPROC)imgl3wGetProcAddress("glGenSamplers");
    glDeleteSamplers_Ptr    = (PFNGLDELETESAMPLERSPROC)imgl3wGetProcAddress("glDeleteSamplers");
    glBindSampler_Ptr       = (PFNGLBINDSAMPLERPROC)imgl3wGetProcAddress("glBindSampler");
    glSamplerParameteri_Ptr = (PFNGLSAMPLERPARAMETERIPROC)imgl3wGetProcAddress("glSamplerParameteri");
    glBindBufferBase_Ptr    = (PFNIMPGLBINDBUFFERBASEPROC)imgl3wGetProcAddress("glBindBufferBase");
    glGetUniformBlockIndex_Ptr = (PFNIMPGLGETUNIFORMBLOCKINDEXPROC)imgl3wGetProcAddress("glGetUniformBlockIndex");
    glUniformBlockBinding_Ptr  = (PFNIMPGLUNIFORMBLOCKBINDINGPROC)imgl3wGetProcAddress("glUniformBlockBinding");
    glGetActiveAttrib_Ptr      = (PFNIMPGLGETACTIVEATTRIBPROC)imgl3wGetProcAddress("glGetActiveAttrib");
    glGetActiveUniform_Ptr     = (PFNIMPGLGETACTIVEATTRIBPROC)imgl3wGetProcAddress("glGetActiveUniform");
    glTexImage3D_Ptr           = (PFNIMPGLTEXIMAGE3DPROC)imgl3wGetProcAddress("glTexImage3D");

    // Program binary cache (GL 4.1+), disabled when unavailable. WebGL has none (Emscripten's entry points are stubs).
#ifndef __EMSCRIPTEN__
    glProgramBinary_Ptr    = (PFNGLPROGRAMBINARYPROC)imgl3wGetProcAddress("glProgramBinary");
    glGetProgramBinary_Ptr = (PFNGLGETPROGRAMBINARYPROC)imgl3wGetProcAddress("glGetProgramBinary");
#endif

    ImPlatform_GL_CreateSamplers();

#if defined(IM_CURRENT_PLATFORM) && (IM_CURRENT_PLATFORM == IM_PLATFORM_WIN32) && defined(IMGUI_HAS_VIEWPORT)
    // Win32+GL needs specific hooks for viewport, as there are specific things needed to tie Win32 and GL api.
    ImGuiIO& io = ImGui::GetIO();
    if (io.ConfigFlags & ImGuiConfigFlags_ViewportsEnable)
    {
        ImGuiPlatformIO& platform_io = ImGui::GetPlatformIO();
        IM_ASSERT(platform_io.Renderer_CreateWindow == NULL);
        IM_ASSERT(platform_io.Renderer_DestroyWindow == NULL);
        IM_ASSERT(platform_io.Renderer_SwapBuffers == NULL);
        IM_ASSERT(platform_io.Platform_RenderWindow == NULL);
        platform_io.Renderer_CreateWindow = Hook_Renderer_CreateWindow;
        platform_io.Renderer_DestroyWindow = Hook_Renderer_DestroyWindow;
        platform_io.Renderer_SwapBuffers = Hook_Renderer_SwapBuffers;
        platform_io.Platform_RenderWindow = Hook_Platform_RenderWindow;
    }
#endif

    return true;
}

// ImPlatform API - GfxCheck
IMPLATFORM_API bool ImPlatform_GfxCheck(void)
{
#if defined(IM_CURRENT_PLATFORM) && (IM_CURRENT_PLATFORM == IM_PLATFORM_WIN32)
    // Skip rendering while minimized (same as upstream example_win32_opengl3)
    if (::IsIconic(ImPlatform_App_GetHWND()))
    {
        ::Sleep(10);
        return false;
    }
#endif
#ifdef __EMSCRIPTEN__
    if (g_WebGLState == ImPlatform_WebGL_Lost)
        return false;
    if (g_WebGLState == ImPlatform_WebGL_Restored)
    {
        // The old context's objects are gone: ImPlatform's forgotten, Dear ImGui's made again at its next frame (not
        // ImGui_ImplOpenGL3_Shutdown(): it would also take the main viewport's window from the platform backend).
        memset(g_Samplers, 0, sizeof(g_Samplers));
        ImGui_ImplOpenGL3_DestroyDeviceObjects();
        ImPlatform_GL_CreateSamplers();
        g_WebGLState = ImPlatform_WebGL_InUse;
    }
#endif
    return true;
}

// ImPlatform API - GfxAPINewFrame
IMPLATFORM_API void ImPlatform_GfxAPINewFrame(void)
{
    ImGui_ImplOpenGL3_NewFrame();
}

// ImPlatform API - GfxAPIClear
IMPLATFORM_API bool ImPlatform_GfxAPIClear(ImVec4 const vClearColor)
{
#if defined(IM_CURRENT_PLATFORM) && (IM_CURRENT_PLATFORM == IM_PLATFORM_WIN32)
    glViewport(0, 0, g_Width, g_Height);
#elif defined(IM_CURRENT_PLATFORM) && (IM_CURRENT_PLATFORM == IM_PLATFORM_GLFW)
    // GLFW handles viewport through framebuffer size callback
    int display_w, display_h;
    glfwGetFramebufferSize(ImPlatform_App_GetGLFWWindow(), &display_w, &display_h);
    glViewport(0, 0, display_w, display_h);
#elif defined(IM_CURRENT_PLATFORM) && ((IM_CURRENT_PLATFORM == IM_PLATFORM_SDL2) || (IM_CURRENT_PLATFORM == IM_PLATFORM_SDL3))
    // SDL handles viewport through display size
    ImGuiIO& io = ImGui::GetIO();
    glViewport(0, 0, (int)io.DisplaySize.x, (int)io.DisplaySize.y);
#endif

#if defined(IM_CURRENT_PLATFORM) && (IM_CURRENT_PLATFORM == IM_PLATFORM_WIN32)
    glClearColor(vClearColor.x, vClearColor.y, vClearColor.z, vClearColor.w);
#else
    glClearColor(vClearColor.x * vClearColor.w, vClearColor.y * vClearColor.w, vClearColor.z * vClearColor.w, vClearColor.w);
#endif
    glClear(GL_COLOR_BUFFER_BIT);
    return true;
}

// ImPlatform API - GfxAPIRender
// Render pass queued by ImPlatform_QueueRenderPass(), run at the start of ImPlatform_GfxAPIRender()
static ImTextureID g_PassTarget = 0;
static ImDrawData* g_PassDrawData = NULL;
static bool        g_PassClear = false;
static void        ImPlatform_RunRenderPass();

IMPLATFORM_API bool ImPlatform_GfxAPIRender(ImVec4 const vClearColor)
{
    (void)vClearColor; // Not used for OpenGL
    ImPlatform_RunRenderPass();     // Queued by ImPlatform_QueueRenderPass(): before the frame.
    ImDrawData* draw_data = ImGui::GetDrawData();

    // Cache draw data for custom shader callbacks
    g_CurrentDrawData = draw_data;

    ImGui_ImplOpenGL3_RenderDrawData(draw_data);
    return true;
}

IMPLATFORM_API ImPlatform_PixelFormat ImPlatform_GetRenderPassFormat(void) { return ImPlatform_PixelFormat_RGBA8; }

IMPLATFORM_API bool ImPlatform_QueueRenderPass(ImTextureID target, ImDrawData* draw_data, bool clear)
{
    ImPlatform_RTTracking_GL* entry = g_RTTrackingHead;
    while (entry && entry->tex != (GLuint)(intptr_t)target)
        entry = entry->next;
    if (!entry || !draw_data || !ImPlatform_GL_Fbo())
        return false;
    g_PassTarget = target;
    g_PassDrawData = draw_data;
    g_PassClear = clear;
    return true;
}

static float g_PassMirror[2] = {};     // Mirror of the render pass being drawn (see ImPlatform_GL_SetProjectionBlock)

static void ImPlatform_RunRenderPass()
{
    ImDrawData* draw_data = g_PassDrawData;
    g_PassDrawData = NULL;
    if (!draw_data)
        return;
    ImPlatform_RTTracking_GL* entry = g_RTTrackingHead;
    while (entry && entry->tex != (GLuint)(intptr_t)g_PassTarget)
        entry = entry->next;
    ImVector<ImVec4> clear_rects;
    ImPlatform_TakePassClearRects(entry ? entry->width : 0, entry ? entry->height : 0, &clear_rects);
    if (!entry || !ImPlatform_PushRenderTarget(g_PassTarget, g_PassClear))     // Destroyed since it was queued.
        return;
    if (clear_rects.Size)       // The pass draws mirrored (below): row y of the picture is row y of the framebuffer.
    {
        glEnable(GL_SCISSOR_TEST);      // ImPlatform_PopRenderTarget restores the scissor.
        glClearColor(0.f, 0.f, 0.f, 0.f);
        for (const ImVec4& r : clear_rects)
        {
            glScissor((GLint)r.x, (GLint)r.y, (GLsizei)(r.z - r.x), (GLsizei)(r.w - r.y));
            glClear(GL_COLOR_BUFFER_BIT);
        }
    }
    // Render textures are stored bottom-up: mirrored within the display rectangle, rows land top-down.
    const float mirror = draw_data->DisplayPos.y * 2.0f + draw_data->DisplaySize.y;
    for (ImDrawList* list : draw_data->CmdLists)
    {
        for (ImDrawVert& v : list->VtxBuffer)
            v.pos.y = mirror - v.pos.y;
        for (ImDrawCmd& cmd : list->CmdBuffer)
        {
            const float y0 = mirror - cmd.ClipRect.w, y1 = mirror - cmd.ClipRect.y;
            cmd.ClipRect.y = y0;
            cmd.ClipRect.w = y1;
        }
    }
    if (draw_data->Textures == NULL)
        draw_data->Textures = &ImGui::GetPlatformIO().Textures;     // The frame's texture updates, before they are drawn.
    g_CurrentDrawData = draw_data;
    g_PassMirror[0] = 1.0f;
    g_PassMirror[1] = mirror;
    ImPlatform_RenderPassLists(draw_data, [](ImDrawData* d) { ImGui_ImplOpenGL3_RenderDrawData(d); });  // Viewport and projection from the draw data.
    g_PassMirror[0] = g_PassMirror[1] = 0.0f;
    ImPlatform_PopRenderTarget();
}

static GLint g_BlendStack[8][4] = {};
static int   g_BlendDepth = 0;

IMPLATFORM_API void ImPlatform_PushPremultipliedAlpha(ImDrawList* draw)
{
    ImDrawList* list = draw ? draw : ImGui::GetWindowDrawList();
    ImPlatform_ScopePush(list, -1);
    list->AddCallback([](const ImDrawList*, const ImDrawCmd*)
    {
        if (g_BlendDepth < IM_COUNTOF(g_BlendStack))
        {
            GLint* saved = g_BlendStack[g_BlendDepth++];
            glGetIntegerv(GL_BLEND_SRC_RGB, &saved[0]);
            glGetIntegerv(GL_BLEND_DST_RGB, &saved[1]);
            glGetIntegerv(GL_BLEND_SRC_ALPHA, &saved[2]);
            glGetIntegerv(GL_BLEND_DST_ALPHA, &saved[3]);
        }
        glBlendFuncSeparate(GL_ONE, GL_ONE_MINUS_SRC_ALPHA, GL_ONE, GL_ONE_MINUS_SRC_ALPHA);
    }, NULL);
}

IMPLATFORM_API void ImPlatform_PopPremultipliedAlpha(ImDrawList* draw)
{
    ImDrawList* list = draw ? draw : ImGui::GetWindowDrawList();
    ImPlatform_ScopePop(list, false);
    list->AddCallback([](const ImDrawList*, const ImDrawCmd*)
    {
        if (g_BlendDepth <= 0)
            return;
        const GLint* saved = g_BlendStack[--g_BlendDepth];
        glBlendFuncSeparate((GLenum)saved[0], (GLenum)saved[1], (GLenum)saved[2], (GLenum)saved[3]);
    }, NULL);
}

// ImPlatform API - GfxViewportPre
#ifdef IMGUI_HAS_VIEWPORT

// Custom viewport render callback that wraps ImGui's callback to cache draw data
static void (*g_OriginalRendererRenderWindow)(ImGuiViewport*, void*) = nullptr;

static void ImPlatform_RendererRenderWindowWrapper(ImGuiViewport* viewport, void* renderer_arg)
{
    // Cache the viewport's draw data before rendering
    // This ensures custom shader callbacks have access to the correct viewport's projection
    g_CurrentDrawData = viewport->DrawData;

    // Call the original ImGui OpenGL3 renderer
    if (g_OriginalRendererRenderWindow)
        g_OriginalRendererRenderWindow(viewport, renderer_arg);
}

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
        // Replace the renderer callback with our wrapper (only once)
        ImGuiPlatformIO& platform_io = ImGui::GetPlatformIO();
        if (!g_OriginalRendererRenderWindow && platform_io.Renderer_RenderWindow)
        {
            g_OriginalRendererRenderWindow = platform_io.Renderer_RenderWindow;
            platform_io.Renderer_RenderWindow = ImPlatform_RendererRenderWindowWrapper;
        }

        ImGui::RenderPlatformWindowsDefault();

#if defined(IM_CURRENT_PLATFORM) && (IM_CURRENT_PLATFORM == IM_PLATFORM_WIN32)
        // Restore the OpenGL rendering context to the main window DC
        wglMakeCurrent(g_MainWindow.hDC, g_hRC);
#elif defined(IM_CURRENT_PLATFORM) && (IM_CURRENT_PLATFORM == IM_PLATFORM_GLFW)
        // GLFW backend handles context switching automatically
        glfwMakeContextCurrent(ImPlatform_App_GetGLFWWindow());
#elif defined(IM_CURRENT_PLATFORM) && (IM_CURRENT_PLATFORM == IM_PLATFORM_SDL2)
        // Restore the main window context (platform windows rendering may have changed it)
        SDL_GL_MakeCurrent(ImPlatform_App_GetSDL2Window(), ImPlatform_App_GetData_SDL2()->glContext);
#elif defined(IM_CURRENT_PLATFORM) && (IM_CURRENT_PLATFORM == IM_PLATFORM_SDL3)
        // Restore the main window context (platform windows rendering may have changed it)
        SDL_GL_MakeCurrent(ImPlatform_App_GetSDL3Window(), ImPlatform_App_GetData_SDL3()->glContext);
#endif
    }
}
#endif

// The swap interval of the main window's context, current between frames.
IMPLATFORM_API bool ImPlatform_SetVSync(bool vsync)
{
#if defined(IM_CURRENT_PLATFORM) && (IM_CURRENT_PLATFORM == IM_PLATFORM_WIN32)
    typedef BOOL (WINAPI* ImPlatform_wglSwapIntervalEXT)(int);
    const ImPlatform_wglSwapIntervalEXT swap_interval = (ImPlatform_wglSwapIntervalEXT)(void*)wglGetProcAddress("wglSwapIntervalEXT");
    return swap_interval && swap_interval(vsync ? 1 : 0);
#elif defined(IM_CURRENT_PLATFORM) && (IM_CURRENT_PLATFORM == IM_PLATFORM_GLFW)
    glfwSwapInterval(vsync ? 1 : 0);
    return true;
#elif defined(IM_CURRENT_PLATFORM) && (IM_CURRENT_PLATFORM == IM_PLATFORM_SDL2)
    return SDL_GL_SetSwapInterval(vsync ? 1 : 0) == 0;
#elif defined(IM_CURRENT_PLATFORM) && (IM_CURRENT_PLATFORM == IM_PLATFORM_SDL3)
    return SDL_GL_SetSwapInterval(vsync ? 1 : 0);
#else
    (void)vsync;
    return false;
#endif
}

// ImPlatform API - GfxAPISwapBuffer
IMPLATFORM_API bool ImPlatform_GfxAPISwapBuffer(void)
{
#if defined(IM_CURRENT_PLATFORM) && (IM_CURRENT_PLATFORM == IM_PLATFORM_WIN32)
    ::SwapBuffers(g_MainWindow.hDC);
#elif defined(IM_CURRENT_PLATFORM) && (IM_CURRENT_PLATFORM == IM_PLATFORM_GLFW) && !defined(__EMSCRIPTEN__)   // The browser presents the canvas
    glfwSwapBuffers(ImPlatform_App_GetGLFWWindow());
#elif defined(IM_CURRENT_PLATFORM) && (IM_CURRENT_PLATFORM == IM_PLATFORM_SDL2)
    SDL_GL_SwapWindow(ImPlatform_App_GetSDL2Window());
#elif defined(IM_CURRENT_PLATFORM) && (IM_CURRENT_PLATFORM == IM_PLATFORM_SDL3)
    SDL_GL_SwapWindow(ImPlatform_App_GetSDL3Window());
#endif
    return true;
}

// ImPlatform API - ShutdownGfxAPI
IMPLATFORM_API void ImPlatform_ShutdownGfxAPI(void)
{
    // Nothing special needed for OpenGL
}

// ImPlatform API - ShutdownWindow
IMPLATFORM_API void ImPlatform_ShutdownWindow(void)
{
    if (glDeleteSamplers_Ptr)
        for (int f = 0; f < 2; ++f)
        for (int w = 0; w < 3; ++w)
            if (g_Samplers[f][w]) { glDeleteSamplers_Ptr(1, &g_Samplers[f][w]); g_Samplers[f][w] = 0; }

    ImGui_ImplOpenGL3_Shutdown();
#ifdef IMGUI_HAS_VIEWPORT
    g_OriginalRendererRenderWindow = nullptr;
#endif

#if defined(IM_CURRENT_PLATFORM) && (IM_CURRENT_PLATFORM == IM_PLATFORM_WIN32)
    HWND hWnd = ImPlatform_App_GetHWND();
    ImPlatform_Gfx_CleanupDevice_OpenGL3(hWnd, &g_GfxData);
    g_MainWindow.hDC = NULL;
    if (g_hRC)
    {
        wglDeleteContext(g_hRC);
        g_hRC = NULL;
    }
#elif defined(IM_CURRENT_PLATFORM) && (IM_CURRENT_PLATFORM == IM_PLATFORM_GLFW)
    GLFWwindow* pWindow = ImPlatform_App_GetGLFWWindow();
    ImPlatform_Gfx_CleanupDevice_OpenGL3(pWindow, &g_GfxData);
#elif defined(IM_CURRENT_PLATFORM) && (IM_CURRENT_PLATFORM == IM_PLATFORM_SDL2)
    SDL_Window* pWindow = ImPlatform_App_GetSDL2Window();
    SDL_GLContext glContext = ImPlatform_App_GetData_SDL2()->glContext;
    ImPlatform_Gfx_CleanupDevice_OpenGL3(pWindow, glContext, &g_GfxData);
#elif defined(IM_CURRENT_PLATFORM) && (IM_CURRENT_PLATFORM == IM_PLATFORM_SDL3)
    SDL_Window* pWindow = ImPlatform_App_GetSDL3Window();
    SDL_GLContext glContext = ImPlatform_App_GetData_SDL3()->glContext;
    ImPlatform_Gfx_CleanupDevice_OpenGL3(pWindow, glContext, &g_GfxData);
#endif
}

// Platform-specific size tracking for Win32
#if defined(IM_CURRENT_PLATFORM) && (IM_CURRENT_PLATFORM == IM_PLATFORM_WIN32)
void ImPlatform_Gfx_SetSize_OpenGL3(int width, int height)
{
    g_Width = width;
    g_Height = height;
}

#ifdef IMGUI_HAS_VIEWPORT
// Win32+OpenGL viewport hooks
// Unlike most other backend combinations, we need specific hooks to combine Win32+OpenGL.
static void Hook_Renderer_CreateWindow(ImGuiViewport* viewport)
{
    assert(viewport->RendererUserData == NULL);

    WGL_WindowData* data = IM_NEW(WGL_WindowData);
    // Create OpenGL context for this viewport window
    // We need a temporary structure to get the HDC
    ImPlatform_GfxData_OpenGL3 temp_data = { 0 };
    ImPlatform_Gfx_CreateDevice_OpenGL3((HWND)viewport->PlatformHandle, &temp_data);
    data->hDC = temp_data.hDC;
    viewport->RendererUserData = data;
}

static void Hook_Renderer_DestroyWindow(ImGuiViewport* viewport)
{
    if (viewport->RendererUserData != NULL)
    {
        WGL_WindowData* data = (WGL_WindowData*)viewport->RendererUserData;
        // We need to pass the correct data structure for cleanup
        ImPlatform_GfxData_OpenGL3 temp_data = { 0 };
        temp_data.hDC = data->hDC;
        temp_data.hRC = g_hRC;  // Shared context
        ImPlatform_Gfx_CleanupDevice_OpenGL3((HWND)viewport->PlatformHandle, &temp_data);
        IM_DELETE(data);
        viewport->RendererUserData = NULL;
    }
}

static void Hook_Platform_RenderWindow(ImGuiViewport* viewport, void*)
{
    // Activate the platform window DC in the OpenGL rendering context
    if (WGL_WindowData* data = (WGL_WindowData*)viewport->RendererUserData)
        wglMakeCurrent(data->hDC, g_hRC);
}

static void Hook_Renderer_SwapBuffers(ImGuiViewport* viewport, void*)
{
    if (WGL_WindowData* data = (WGL_WindowData*)viewport->RendererUserData)
        ::SwapBuffers(data->hDC);
}
#endif // IMGUI_HAS_VIEWPORT
#endif // IM_PLATFORM_WIN32

// ============================================================================
// Texture Creation API - OpenGL3 Implementation
// ============================================================================

// Define OpenGL 3.0+ constants if not available
#ifndef GL_R8
#define GL_R8 0x8229
#endif
#ifndef GL_RG8
#define GL_RG8 0x822B
#endif
#ifndef GL_R16
#define GL_R16 0x822A
#endif
#ifndef GL_RG16
#define GL_RG16 0x822C
#endif
#ifndef GL_R32F
#define GL_R32F 0x822E
#endif
#ifndef GL_RG32F
#define GL_RG32F 0x8230
#endif
#ifndef GL_RGBA32F
#define GL_RGBA32F 0x8814
#endif
#ifndef GL_RED
#define GL_RED 0x1903
#endif
#ifndef GL_RG
#define GL_RG 0x8227
#endif
#ifndef GL_CLAMP_TO_EDGE
#define GL_CLAMP_TO_EDGE 0x812F
#endif
#ifndef GL_MIRRORED_REPEAT
#define GL_MIRRORED_REPEAT 0x8370
#endif

// Define buffer-related constants if not available
#ifndef GL_ARRAY_BUFFER
#define GL_ARRAY_BUFFER 0x8892
#endif
#ifndef GL_ELEMENT_ARRAY_BUFFER
#define GL_ELEMENT_ARRAY_BUFFER 0x8893
#endif
#ifndef GL_STATIC_DRAW
#define GL_STATIC_DRAW 0x88E4
#endif
#ifndef GL_DYNAMIC_DRAW
#define GL_DYNAMIC_DRAW 0x88E8
#endif
#ifndef GL_STREAM_DRAW
#define GL_STREAM_DRAW 0x88E0
#endif

// Helper to get OpenGL format info from ImPlatform format
static void ImPlatform_GetOpenGLFormat(ImPlatform_PixelFormat format, GLint* out_internal_format, GLenum* out_format, GLenum* out_type, int* out_channels)
{
    switch (format)
    {
    case ImPlatform_PixelFormat_R8:
        *out_internal_format = GL_R8;
        *out_format = GL_RED;
        *out_type = GL_UNSIGNED_BYTE;
        *out_channels = 1;
        break;
    case ImPlatform_PixelFormat_RG8:
        *out_internal_format = GL_RG8;
        *out_format = GL_RG;
        *out_type = GL_UNSIGNED_BYTE;
        *out_channels = 2;
        break;
    case ImPlatform_PixelFormat_RGB8:
        *out_internal_format = GL_RGB8;
        *out_format = GL_RGB;
        *out_type = GL_UNSIGNED_BYTE;
        *out_channels = 3;
        break;
    case ImPlatform_PixelFormat_RGBA8:
        *out_internal_format = GL_RGBA8;
        *out_format = GL_RGBA;
        *out_type = GL_UNSIGNED_BYTE;
        *out_channels = 4;
        break;
    case ImPlatform_PixelFormat_R16:
        *out_internal_format = GL_R16;
        *out_format = GL_RED;
        *out_type = GL_UNSIGNED_SHORT;
        *out_channels = 1;
        break;
    case ImPlatform_PixelFormat_RG16:
        *out_internal_format = GL_RG16;
        *out_format = GL_RG;
        *out_type = GL_UNSIGNED_SHORT;
        *out_channels = 2;
        break;
    case ImPlatform_PixelFormat_RGBA16:
        *out_internal_format = GL_RGBA16;
        *out_format = GL_RGBA;
        *out_type = GL_UNSIGNED_SHORT;
        *out_channels = 4;
        break;
    case ImPlatform_PixelFormat_R32F:
        *out_internal_format = GL_R32F;
        *out_format = GL_RED;
        *out_type = GL_FLOAT;
        *out_channels = 1;
        break;
    case ImPlatform_PixelFormat_RG32F:
        *out_internal_format = GL_RG32F;
        *out_format = GL_RG;
        *out_type = GL_FLOAT;
        *out_channels = 2;
        break;
    case ImPlatform_PixelFormat_RGBA32F:
        *out_internal_format = GL_RGBA32F;
        *out_format = GL_RGBA;
        *out_type = GL_FLOAT;
        *out_channels = 4;
        break;
#if IMPLATFORM_GFX_SUPPORT_BGRA_FORMATS
    case ImPlatform_PixelFormat_BGRA8:
        *out_internal_format = GL_RGBA8;
        *out_format = GL_BGRA;
        *out_type = GL_UNSIGNED_BYTE;
        *out_channels = 4;
        break;
#endif
#if IMPLATFORM_GFX_SUPPORT_HALF_FLOAT_FORMATS
    case ImPlatform_PixelFormat_R16F:
        *out_internal_format = GL_R16F;
        *out_format = GL_RED;
        *out_type = GL_HALF_FLOAT;
        *out_channels = 1;
        break;
    case ImPlatform_PixelFormat_RG16F:
        *out_internal_format = GL_RG16F;
        *out_format = GL_RG;
        *out_type = GL_HALF_FLOAT;
        *out_channels = 2;
        break;
    case ImPlatform_PixelFormat_RGBA16F:
        *out_internal_format = GL_RGBA16F;
        *out_format = GL_RGBA;
        *out_type = GL_HALF_FLOAT;
        *out_channels = 4;
        break;
#endif
#if IMPLATFORM_GFX_SUPPORT_RGB_EXTENDED
    case ImPlatform_PixelFormat_RGB16:
        *out_internal_format = GL_RGB16;
        *out_format = GL_RGB;
        *out_type = GL_UNSIGNED_SHORT;
        *out_channels = 3;
        break;
    case ImPlatform_PixelFormat_RGB16F:
        *out_internal_format = GL_RGB16F;
        *out_format = GL_RGB;
        *out_type = GL_HALF_FLOAT;
        *out_channels = 3;
        break;
    case ImPlatform_PixelFormat_RGB32F:
        *out_internal_format = GL_RGB32F;
        *out_format = GL_RGB;
        *out_type = GL_FLOAT;
        *out_channels = 3;
        break;
#endif
#if IMPLATFORM_GFX_SUPPORT_SRGB_FORMATS
    case ImPlatform_PixelFormat_RGB8_SRGB:
        *out_internal_format = GL_SRGB8;
        *out_format = GL_RGB;
        *out_type = GL_UNSIGNED_BYTE;
        *out_channels = 3;
        break;
    case ImPlatform_PixelFormat_RGBA8_SRGB:
        *out_internal_format = GL_SRGB8_ALPHA8;
        *out_format = GL_RGBA;
        *out_type = GL_UNSIGNED_BYTE;
        *out_channels = 4;
        break;
#endif
#if IMPLATFORM_GFX_SUPPORT_PACKED_FORMATS
    case ImPlatform_PixelFormat_RGB10A2:
        *out_internal_format = GL_RGB10_A2;
        *out_format = GL_RGBA;
        *out_type = GL_UNSIGNED_INT_2_10_10_10_REV;
        *out_channels = 4;
        break;
#endif
#if IMPLATFORM_GFX_SUPPORT_DEPTH_FORMATS
    case ImPlatform_PixelFormat_D16:
        *out_internal_format = GL_DEPTH_COMPONENT16;
        *out_format = GL_DEPTH_COMPONENT;
        *out_type = GL_UNSIGNED_SHORT;
        *out_channels = 1;
        break;
    case ImPlatform_PixelFormat_D32F:
        *out_internal_format = GL_DEPTH_COMPONENT32F;
        *out_format = GL_DEPTH_COMPONENT;
        *out_type = GL_FLOAT;
        *out_channels = 1;
        break;
    case ImPlatform_PixelFormat_D24S8:
        *out_internal_format = GL_DEPTH24_STENCIL8;
        *out_format = GL_DEPTH_STENCIL;
        *out_type = GL_UNSIGNED_INT_24_8;
        *out_channels = 1;
        break;
    case ImPlatform_PixelFormat_D32FS8:
        *out_internal_format = GL_DEPTH32F_STENCIL8;
        *out_format = GL_DEPTH_STENCIL;
        *out_type = GL_FLOAT_32_UNSIGNED_INT_24_8_REV;
        *out_channels = 1;
        break;
#endif
#if IMPLATFORM_GFX_SUPPORT_INTEGER_FORMATS
    case ImPlatform_PixelFormat_R8UI:
        *out_internal_format = GL_R8UI;
        *out_format = GL_RED_INTEGER;
        *out_type = GL_UNSIGNED_BYTE;
        *out_channels = 1;
        break;
    case ImPlatform_PixelFormat_R8I:
        *out_internal_format = GL_R8I;
        *out_format = GL_RED_INTEGER;
        *out_type = GL_BYTE;
        *out_channels = 1;
        break;
    case ImPlatform_PixelFormat_R16UI:
        *out_internal_format = GL_R16UI;
        *out_format = GL_RED_INTEGER;
        *out_type = GL_UNSIGNED_SHORT;
        *out_channels = 1;
        break;
    case ImPlatform_PixelFormat_R16I:
        *out_internal_format = GL_R16I;
        *out_format = GL_RED_INTEGER;
        *out_type = GL_SHORT;
        *out_channels = 1;
        break;
    case ImPlatform_PixelFormat_R32UI:
        *out_internal_format = GL_R32UI;
        *out_format = GL_RED_INTEGER;
        *out_type = GL_UNSIGNED_INT;
        *out_channels = 1;
        break;
    case ImPlatform_PixelFormat_R32I:
        *out_internal_format = GL_R32I;
        *out_format = GL_RED_INTEGER;
        *out_type = GL_INT;
        *out_channels = 1;
        break;
#endif
    default:
        *out_internal_format = GL_RGBA8;
        *out_format = GL_RGBA;
        *out_type = GL_UNSIGNED_BYTE;
        *out_channels = 4;
        break;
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

// 3D textures: bound to GL_TEXTURE_3D by ImPlatform_SetShaderTexture (g_GL_Textures3D tells them apart).
IMPLATFORM_API ImPlatform_TextureDesc3D ImPlatform_TextureDesc3D_Default(unsigned int w, unsigned int h, unsigned int d)
{
    ImPlatform_TextureDesc3D x; x.width = w; x.height = h; x.depth = d;
    x.format = ImPlatform_PixelFormat_RGBA8;
    x.min_filter = ImPlatform_TextureFilter_Linear; x.mag_filter = ImPlatform_TextureFilter_Linear;
    x.wrap_u = x.wrap_v = x.wrap_w = ImPlatform_TextureWrap_Clamp;
    return x;
}
IMPLATFORM_API bool ImPlatform_SupportsTexture3D(void) { return glTexImage3D_Ptr != NULL; }

IMPLATFORM_API ImTextureID ImPlatform_CreateTexture3D(const void* voxel_data, const ImPlatform_TextureDesc3D* desc)
{
    if (!desc || !voxel_data || !glTexImage3D_Ptr)
        return 0;
    GLint internal_format;
    GLenum format;
    GLenum type;
    int channels;
    ImPlatform_GetOpenGLFormat(desc->format, &internal_format, &format, &type, &channels);
    static const GLint kWrap3D[3] = { GL_CLAMP_TO_EDGE, GL_REPEAT, GL_MIRRORED_REPEAT };    // ImPlatform_TextureWrap
    GLint prev = 0;
    glGetIntegerv(0x806A /*GL_TEXTURE_BINDING_3D*/, &prev);
    GLuint tex = 0;
    glGenTextures(1, &tex);
    glBindTexture(IMP_GL_TEXTURE_3D, tex);
    glTexParameteri(IMP_GL_TEXTURE_3D, GL_TEXTURE_MIN_FILTER, desc->min_filter == ImPlatform_TextureFilter_Nearest ? GL_NEAREST : GL_LINEAR);
    glTexParameteri(IMP_GL_TEXTURE_3D, GL_TEXTURE_MAG_FILTER, desc->mag_filter == ImPlatform_TextureFilter_Nearest ? GL_NEAREST : GL_LINEAR);
    glTexParameteri(IMP_GL_TEXTURE_3D, GL_TEXTURE_WRAP_S, kWrap3D[(int)desc->wrap_u % 3]);
    glTexParameteri(IMP_GL_TEXTURE_3D, GL_TEXTURE_WRAP_T, kWrap3D[(int)desc->wrap_v % 3]);
    glTexParameteri(IMP_GL_TEXTURE_3D, IMP_GL_TEXTURE_WRAP_R, kWrap3D[(int)desc->wrap_w % 3]);
    glTexParameteri(IMP_GL_TEXTURE_3D, 0x813D /*GL_TEXTURE_MAX_LEVEL*/, 0);
#if defined(GL_UNPACK_ROW_LENGTH) && !defined(__EMSCRIPTEN__)
    glPixelStorei(GL_UNPACK_ROW_LENGTH, 0);
#endif
    glPixelStorei(GL_UNPACK_ALIGNMENT, 1);
    glTexImage3D_Ptr(IMP_GL_TEXTURE_3D, 0, internal_format, (GLsizei)desc->width, (GLsizei)desc->height, (GLsizei)desc->depth, 0, format, type, voxel_data);
    glBindTexture(IMP_GL_TEXTURE_3D, (GLuint)prev);
    g_GL_Textures3D.push_back(tex);
    return (ImTextureID)(intptr_t)tex;
}

IMPLATFORM_API ImTextureID ImPlatform_CreateTexture(const void* pixel_data, const ImPlatform_TextureDesc* desc)
{
    if (!desc || !pixel_data)
        return 0;

    GLint internal_format;
    GLenum format;
    GLenum type;
    int channels;
    ImPlatform_GetOpenGLFormat(desc->format, &internal_format, &format, &type, &channels);

    GLuint texture_id;
    glGenTextures(1, &texture_id);
    glBindTexture(GL_TEXTURE_2D, texture_id);

    // Set filtering
    GLint min_filter = (desc->min_filter == ImPlatform_TextureFilter_Nearest) ? GL_NEAREST : GL_LINEAR;
    GLint mag_filter = (desc->mag_filter == ImPlatform_TextureFilter_Nearest) ? GL_NEAREST : GL_LINEAR;
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, min_filter);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, mag_filter);

    // Set wrapping
    GLint wrap_s = GL_CLAMP_TO_EDGE;
    GLint wrap_t = GL_CLAMP_TO_EDGE;

    if (desc->wrap_u == ImPlatform_TextureWrap_Repeat)
        wrap_s = GL_REPEAT;
    else if (desc->wrap_u == ImPlatform_TextureWrap_Mirror)
        wrap_s = GL_MIRRORED_REPEAT;

    if (desc->wrap_v == ImPlatform_TextureWrap_Repeat)
        wrap_t = GL_REPEAT;
    else if (desc->wrap_v == ImPlatform_TextureWrap_Mirror)
        wrap_t = GL_MIRRORED_REPEAT;

    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, wrap_s);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, wrap_t);

#if defined(GL_UNPACK_ROW_LENGTH) && !defined(__EMSCRIPTEN__)
    glPixelStorei(GL_UNPACK_ROW_LENGTH, 0);
#endif

    // Upload texture data
    glTexImage2D(GL_TEXTURE_2D, 0, internal_format, desc->width, desc->height, 0, format, type, pixel_data);
    ImPlatform_GL_RecordTexture(texture_id, internal_format, (GLint)desc->width, (GLint)desc->height);

    return (ImTextureID)(intptr_t)texture_id;
}

IMPLATFORM_API bool ImPlatform_UpdateTexture(ImTextureID texture_id, const void* pixel_data,
                                              unsigned int x, unsigned int y,
                                              unsigned int width, unsigned int height)
{
    if (!texture_id || !pixel_data)
        return false;

    GLuint tex = (GLuint)(intptr_t)texture_id;
    glBindTexture(GL_TEXTURE_2D, tex);

    // Get texture format info
    GLint internal_format = GL_RGBA8; // Default
    ImPlatform_GL_TextureInfo(tex, &internal_format, NULL, NULL);
    glBindTexture(GL_TEXTURE_2D, tex);

    // Determine format and type from internal format
    GLenum format = GL_RGBA;
    GLenum type = GL_UNSIGNED_BYTE;

    // Map internal format to format/type (simplified)
    if (internal_format == GL_R8 || internal_format == GL_R16 || internal_format == GL_R32F)
        format = GL_RED;
    else if (internal_format == GL_RG8 || internal_format == GL_RG16 || internal_format == GL_RG32F)
        format = GL_RG;
    else if (internal_format == GL_RGB8)
        format = GL_RGB;
    else if (internal_format == GL_RGBA8 || internal_format == GL_RGBA16 || internal_format == GL_RGBA32F)
        format = GL_RGBA;

    if (internal_format == GL_R16 || internal_format == GL_RG16 || internal_format == GL_RGBA16)
        type = GL_UNSIGNED_SHORT;
    else if (internal_format == GL_R32F || internal_format == GL_RG32F || internal_format == GL_RGBA32F)
        type = GL_FLOAT;

#if defined(GL_UNPACK_ROW_LENGTH) && !defined(__EMSCRIPTEN__)
    glPixelStorei(GL_UNPACK_ROW_LENGTH, 0);
#endif

    // Update texture sub-region
    glTexSubImage2D(GL_TEXTURE_2D, 0, x, y, width, height, format, type, pixel_data);

    return true;
}

IMPLATFORM_API ImTextureID ImPlatform_CreateRenderTexture(const ImPlatform_TextureDesc* desc)
{
    if (!desc)
        return (ImTextureID)0;

    GLint internal_format;
    GLenum format;
    GLenum type;
    int channels;
    ImPlatform_GetOpenGLFormat(desc->format, &internal_format, &format, &type, &channels);

    GLuint tex = 0;
    glGenTextures(1, &tex);
    glBindTexture(GL_TEXTURE_2D, tex);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
    glTexImage2D(GL_TEXTURE_2D, 0, internal_format, desc->width, desc->height, 0, format, type, NULL);
    ImPlatform_GL_RecordTexture(tex, internal_format, (GLint)desc->width, (GLint)desc->height);
    glBindTexture(GL_TEXTURE_2D, 0);

    ImPlatform_RTTracking_GL* entry = new ImPlatform_RTTracking_GL();
    entry->tex    = tex;
    entry->depth  = 0;
    entry->width  = desc->width;
    entry->height = desc->height;
    entry->next   = g_RTTrackingHead;
    g_RTTrackingHead = entry;

    return (ImTextureID)(intptr_t)tex;
}

IMPLATFORM_API bool ImPlatform_PushRenderTarget(ImTextureID texture, bool clear)
{
    const ImPlatform_FboFns_GL* fbo = ImPlatform_GL_Fbo();
    if (!texture || !fbo || g_TargetDepth >= IM_COUNTOF(g_TargetStack))
        return false;
    GLuint tex = (GLuint)(intptr_t)texture;
    ImPlatform_RTTracking_GL* entry = g_RTTrackingHead;
    while (entry) { if (entry->tex == tex) break; entry = entry->next; }
    if (!entry) return false;

    // Pushed while the frame renders (a draw callback): the caller mirrors the draws as render passes do (see
    // ImPlatform_RunRenderPass, which sets the mirror itself), so shader parts undo it.
    if (g_TargetDepth == 0 && g_CurrentDrawData)
    {
        g_PassMirror[0] = 1.0f;
        g_PassMirror[1] = g_CurrentDrawData->DisplayPos.y * 2.0f + g_CurrentDrawData->DisplaySize.y;
    }
    ImPlatform_SavedTarget_GL& saved = g_TargetStack[g_TargetDepth++];
    glGetIntegerv(GL_FRAMEBUFFER_BINDING, &saved.fbo);
    glGetIntegerv(GL_VIEWPORT, saved.viewport);
    glGetIntegerv(GL_SCISSOR_BOX, saved.scissor);
    saved.scissorOn = glIsEnabled(GL_SCISSOR_TEST);

    fbo->Gen(1, &saved.ownFbo);
    fbo->Bind(GL_FRAMEBUFFER, saved.ownFbo);
    fbo->Texture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, tex, 0);
    glViewport(0, 0, (GLsizei)entry->width, (GLsizei)entry->height);
    glScissor(0, 0, (GLsizei)entry->width, (GLsizei)entry->height);
    if (entry->depth)
    {
        // Cleared to far at each push, as on Direct3D
        const ImPlatform_DepthFns_GL* depth = ImPlatform_GL_Depth();
        depth->FramebufferRenderbuffer(GL_FRAMEBUFFER, IMP_GL_DEPTH_ATTACHMENT, IMP_GL_RENDERBUFFER, entry->depth);
        depth->DepthMask(GL_TRUE);
        glClear(IMP_GL_DEPTH_BUFFER_BIT);
    }
    if (clear)
    {
        glClearColor(0.f, 0.f, 0.f, 0.f);
        glClear(GL_COLOR_BUFFER_BIT);
    }
    return true;
}

IMPLATFORM_API void ImPlatform_PopRenderTarget(void)
{
    const ImPlatform_FboFns_GL* fbo = ImPlatform_GL_Fbo();
    if (!fbo || g_TargetDepth <= 0)
        return;
    ImPlatform_SavedTarget_GL& saved = g_TargetStack[--g_TargetDepth];
    if (g_TargetDepth == 0)
        g_PassMirror[0] = g_PassMirror[1] = 0.0f;
    fbo->Bind(GL_FRAMEBUFFER, (GLuint)saved.fbo);
    fbo->Delete(1, &saved.ownFbo);
    saved.ownFbo = 0;
    glViewport(saved.viewport[0], saved.viewport[1], saved.viewport[2], saved.viewport[3]);
    glScissor(saved.scissor[0], saved.scissor[1], saved.scissor[2], saved.scissor[3]);
    if (saved.scissorOn) glEnable(GL_SCISSOR_TEST); else glDisable(GL_SCISSOR_TEST);
}

IMPLATFORM_API bool ImPlatform_BeginRenderToTexture(ImTextureID texture) { return ImPlatform_PushRenderTarget(texture, true); }
IMPLATFORM_API void ImPlatform_EndRenderToTexture(void)                  { ImPlatform_PopRenderTarget(); }

// The viewport is the full target while Dear ImGui renders a viewport and after a push.
IMPLATFORM_API void ImPlatform_GetCurrentTargetSize(unsigned int* width, unsigned int* height)
{
    GLint vp[4] = {};
    glGetIntegerv(GL_VIEWPORT, vp);
    if (width)  *width  = (unsigned int)vp[2];
    if (height) *height = (unsigned int)vp[3];
}

// Window framebuffers are stored bottom-up: copies from them are flipped so `dst` reads top-down
// like any texture. Pushed render textures drawn by ImPlatform_DrawQuadNow are already top-down.
// Dear ImGui's draws into a pushed render texture land bottom-up unless mirrored (render passes mirror them; callers
// pushing from draw callbacks mirror their draws too).
static inline int ImPlatform_Min3(int a, int b, int c) { int m = a < b ? a : b; return m < c ? m : c; }

IMPLATFORM_API bool ImPlatform_CopyCurrentTarget(ImTextureID dst, int src_x, int src_y, int w, int h, int dst_x, int dst_y)
{
    const ImPlatform_FboFns_GL* fbo = ImPlatform_GL_Fbo();
    if (!dst || !fbo)
        return false;
    GLuint dstTex = (GLuint)(intptr_t)dst;
    GLint dw = 0, dh = 0, prevTex = 0;
    glGetIntegerv(GL_TEXTURE_BINDING_2D, &prevTex);
    const bool known = ImPlatform_GL_TextureInfo(dstTex, NULL, &dw, &dh);
    glBindTexture(GL_TEXTURE_2D, (GLuint)prevTex);
    if (!known)
        return false;
    unsigned int tw = 0, th = 0;
    ImPlatform_GetCurrentTargetSize(&tw, &th);

    if (src_x < 0) { w += src_x; dst_x -= src_x; src_x = 0; }
    if (src_y < 0) { h += src_y; dst_y -= src_y; src_y = 0; }
    if (dst_x < 0) { w += dst_x; src_x -= dst_x; dst_x = 0; }
    if (dst_y < 0) { h += dst_y; src_y -= dst_y; dst_y = 0; }
    w = ImPlatform_Min3(w, (int)tw - src_x, dw - dst_x);
    h = ImPlatform_Min3(h, (int)th - src_y, dh - dst_y);
    if (w <= 0 || h <= 0)
        return false;

    GLint drawFbo = 0, readFbo = 0;
    glGetIntegerv(GL_DRAW_FRAMEBUFFER_BINDING, &drawFbo);
    glGetIntegerv(GL_READ_FRAMEBUFFER_BINDING, &readFbo);
    const GLboolean scissorOn = glIsEnabled(GL_SCISSOR_TEST);
    glDisable(GL_SCISSOR_TEST); // blits honour the scissor box

    GLuint copyFbo = 0;
    fbo->Gen(1, &copyFbo);
    fbo->Bind(GL_DRAW_FRAMEBUFFER, copyFbo);
    fbo->Texture2D(GL_DRAW_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, dstTex, 0);
    fbo->Bind(GL_READ_FRAMEBUFFER, (GLuint)drawFbo);
    const bool flip = (drawFbo == 0);
    const GLint sy0 = flip ? (GLint)th - (src_y + h) : src_y;
    // A blit to a multisampled source resolves it (same size, flip allowed on the destination side).
    fbo->Blit(src_x, sy0, src_x + w, sy0 + h,
              dst_x, flip ? dst_y + h : dst_y, dst_x + w, flip ? dst_y : dst_y + h,
              GL_COLOR_BUFFER_BIT, GL_NEAREST);

    fbo->Bind(GL_DRAW_FRAMEBUFFER, (GLuint)drawFbo);
    fbo->Bind(GL_READ_FRAMEBUFFER, (GLuint)readFbo);
    fbo->Delete(1, &copyFbo);
    if (scissorOn) glEnable(GL_SCISSOR_TEST);
    return true;
}

IMPLATFORM_API bool ImPlatform_CopyBackbuffer(ImTextureID dst) { (void)dst; return false; }
IMPLATFORM_API void ImPlatform_GetBackbufferSize(unsigned int* width, unsigned int* height)
{
    // No swap-chain object on GL: the main window's framebuffer is the display size in pixels.
    const ImGuiIO& io = ImGui::GetIO();
    g_ImPlatform_BackbufferW = (unsigned int)(io.DisplaySize.x * io.DisplayFramebufferScale.x);
    g_ImPlatform_BackbufferH = (unsigned int)(io.DisplaySize.y * io.DisplayFramebufferScale.y);
    if (width)  *width  = g_ImPlatform_BackbufferW;
    if (height) *height = g_ImPlatform_BackbufferH;
}

IMPLATFORM_API bool ImPlatform_CopyTexture(ImTextureID dst, ImTextureID src)
{
    if (!dst || !src)
        return false;

    GLuint srcTex = (GLuint)(intptr_t)src;
    GLuint dstTex = (GLuint)(intptr_t)dst;

    if (!glGetTexLevelParameteriv_Ptr)
        return false;

    // Get source texture dimensions
    GLint width = 0, height = 0;
    const bool known = ImPlatform_GL_TextureInfo(srcTex, NULL, &width, &height);
    glBindTexture(GL_TEXTURE_2D, 0);
    if (!known)
        return false;

    if (width <= 0 || height <= 0)
        return false;

    // Use FBO blit: attach src to READ, dst to DRAW, then blit
    typedef void (APIENTRYP PFNGLGENFRAMEBUFFERSPROC)(GLsizei n, GLuint* framebuffers);
    typedef void (APIENTRYP PFNGLBINDFRAMEBUFFERPROC)(GLenum target, GLuint framebuffer);
    typedef void (APIENTRYP PFNGLFRAMEBUFFERTEXTURE2DPROC)(GLenum target, GLenum attachment, GLenum textarget, GLuint texture, GLint level);
    typedef void (APIENTRYP PFNGLBLITFRAMEBUFFERPROC)(GLint srcX0, GLint srcY0, GLint srcX1, GLint srcY1, GLint dstX0, GLint dstY0, GLint dstX1, GLint dstY1, GLbitfield mask, GLenum filter);
    typedef void (APIENTRYP PFNGLDELETEFRAMEBUFFERSPROC)(GLsizei n, const GLuint* framebuffers);

    static PFNGLGENFRAMEBUFFERSPROC glGenFramebuffers_fn = (PFNGLGENFRAMEBUFFERSPROC)imgl3wGetProcAddress("glGenFramebuffers");
    static PFNGLBINDFRAMEBUFFERPROC glBindFramebuffer_fn = (PFNGLBINDFRAMEBUFFERPROC)imgl3wGetProcAddress("glBindFramebuffer");
    static PFNGLFRAMEBUFFERTEXTURE2DPROC glFramebufferTexture2D_fn = (PFNGLFRAMEBUFFERTEXTURE2DPROC)imgl3wGetProcAddress("glFramebufferTexture2D");
    static PFNGLBLITFRAMEBUFFERPROC glBlitFramebuffer_fn = (PFNGLBLITFRAMEBUFFERPROC)imgl3wGetProcAddress("glBlitFramebuffer");
    static PFNGLDELETEFRAMEBUFFERSPROC glDeleteFramebuffers_fn = (PFNGLDELETEFRAMEBUFFERSPROC)imgl3wGetProcAddress("glDeleteFramebuffers");

    if (!glGenFramebuffers_fn || !glBindFramebuffer_fn || !glFramebufferTexture2D_fn || !glBlitFramebuffer_fn || !glDeleteFramebuffers_fn)
        return false;

    GLuint fbos[2] = { 0, 0 };
    glGenFramebuffers_fn(2, fbos);

    glBindFramebuffer_fn(GL_READ_FRAMEBUFFER, fbos[0]);
    glFramebufferTexture2D_fn(GL_READ_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, srcTex, 0);

    glBindFramebuffer_fn(GL_DRAW_FRAMEBUFFER, fbos[1]);
    glFramebufferTexture2D_fn(GL_DRAW_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, dstTex, 0);

    glBlitFramebuffer_fn(0, 0, width, height, 0, 0, width, height, GL_COLOR_BUFFER_BIT, GL_NEAREST);

    glBindFramebuffer_fn(GL_FRAMEBUFFER, 0);
    glDeleteFramebuffers_fn(2, fbos);

    return true;
}

IMPLATFORM_API void ImPlatform_DestroyTexture(ImTextureID texture_id)
{
    if (!texture_id)
        return;

    GLuint tex = (GLuint)(intptr_t)texture_id;
    g_GL_Textures3D.find_erase_unsorted(tex);
    ImPlatform_GL_RecordTexture(tex, 0, 0, 0);     // Forgotten: GL may give the name to another texture.
    for (ImPlatform_RTTracking_GL** e = &g_RTTrackingHead; *e; e = &(*e)->next)
        if ((*e)->tex == tex)
        {
            ImPlatform_RTTracking_GL* rt = *e;
            *e = rt->next;
            if (rt->depth)
                ImPlatform_GL_Depth()->DeleteRenderbuffers(1, &rt->depth);
            delete rt;
            break;
        }
    glDeleteTextures(1, &tex);
}

// ============================================================================
// Custom Vertex/Index Buffer Management API - OpenGL3 Implementation
// ============================================================================

// Internal buffer structure
struct ImPlatform_BufferData_GL
{
    GLuint vbo;                          // Vertex buffer object
    GLuint ibo;                          // Index buffer object
    ImPlatform_VertexBufferDesc vb_desc; // Vertex buffer descriptor (for updates)
    ImPlatform_IndexBufferDesc ib_desc;  // Index buffer descriptor (for updates)
    ImPlatform_VertexAttribute* attributes; // Cached attribute array
};

// Helper to convert buffer usage to GL usage hint
static GLenum ImPlatform_GetGLBufferUsage(ImPlatform_BufferUsage usage)
{
    switch (usage)
    {
    case ImPlatform_BufferUsage_Static:  return GL_STATIC_DRAW;
    case ImPlatform_BufferUsage_Dynamic: return GL_DYNAMIC_DRAW;
    case ImPlatform_BufferUsage_Stream:  return GL_STREAM_DRAW;
    default:                             return GL_STATIC_DRAW;
    }
}

// Helper to get GL type and size for vertex format
static void ImPlatform_GetGLVertexFormat(ImPlatform_VertexFormat format, GLenum* out_type, GLint* out_size, GLboolean* out_normalized)
{
    switch (format)
    {
    case ImPlatform_VertexFormat_Float:
        *out_type = GL_FLOAT;
        *out_size = 1;
        *out_normalized = GL_FALSE;
        break;
    case ImPlatform_VertexFormat_Float2:
        *out_type = GL_FLOAT;
        *out_size = 2;
        *out_normalized = GL_FALSE;
        break;
    case ImPlatform_VertexFormat_Float3:
        *out_type = GL_FLOAT;
        *out_size = 3;
        *out_normalized = GL_FALSE;
        break;
    case ImPlatform_VertexFormat_Float4:
        *out_type = GL_FLOAT;
        *out_size = 4;
        *out_normalized = GL_FALSE;
        break;
    case ImPlatform_VertexFormat_UByte4:
        *out_type = GL_UNSIGNED_BYTE;
        *out_size = 4;
        *out_normalized = GL_FALSE;
        break;
    case ImPlatform_VertexFormat_UByte4N:
        *out_type = GL_UNSIGNED_BYTE;
        *out_size = 4;
        *out_normalized = GL_TRUE;
        break;
    default:
        *out_type = GL_FLOAT;
        *out_size = 3;
        *out_normalized = GL_FALSE;
        break;
    }
}

IMPLATFORM_API ImPlatform_VertexBuffer ImPlatform_CreateVertexBuffer(const void* vertex_data, const ImPlatform_VertexBufferDesc* desc)
{
    if (!desc || !vertex_data)
        return NULL;

    ImPlatform_BufferData_GL* buffer = new ImPlatform_BufferData_GL();
    memset(buffer, 0, sizeof(ImPlatform_BufferData_GL));
    buffer->vb_desc = *desc;

    // Copy attribute array
    if (desc->attribute_count > 0 && desc->attributes)
    {
        buffer->attributes = new ImPlatform_VertexAttribute[desc->attribute_count];
        memcpy(buffer->attributes, desc->attributes, sizeof(ImPlatform_VertexAttribute) * desc->attribute_count);
        buffer->vb_desc.attributes = buffer->attributes;
    }

    // The binding is left as found: a buffer may be created inside a draw callback, between Dear ImGui's draws.
    // ImPlatform_DrawIndexed points the attributes.
    GLint bound = 0;
    glGetIntegerv(GL_ARRAY_BUFFER_BINDING, &bound);
    glGenBuffers(1, &buffer->vbo);
    glBindBuffer(GL_ARRAY_BUFFER, buffer->vbo);
    size_t size = desc->vertex_count * desc->vertex_stride;
    GLenum usage = ImPlatform_GetGLBufferUsage(desc->usage);
    glBufferData(GL_ARRAY_BUFFER, size, vertex_data, usage);
    glBindBuffer(GL_ARRAY_BUFFER, (GLuint)bound);

    return (ImPlatform_VertexBuffer)buffer;
}

IMPLATFORM_API bool ImPlatform_UpdateVertexBuffer(ImPlatform_VertexBuffer buffer, const void* vertex_data, unsigned int offset, unsigned int count)
{
    if (!buffer || !vertex_data)
        return false;

    ImPlatform_BufferData_GL* buf = (ImPlatform_BufferData_GL*)buffer;

    // The binding is left as found: an update may run inside a draw callback, between Dear ImGui's draws.
    GLint bound = 0;
    glGetIntegerv(GL_ARRAY_BUFFER_BINDING, &bound);
    glBindBuffer(GL_ARRAY_BUFFER, buf->vbo);
    size_t byte_offset = offset * buf->vb_desc.vertex_stride;
    size_t byte_size = count * buf->vb_desc.vertex_stride;
    glBufferSubData(GL_ARRAY_BUFFER, byte_offset, byte_size, vertex_data);
    glBindBuffer(GL_ARRAY_BUFFER, (GLuint)bound);

    return true;
}

IMPLATFORM_API void ImPlatform_DestroyVertexBuffer(ImPlatform_VertexBuffer buffer)
{
    if (!buffer)
        return;

    ImPlatform_BufferData_GL* buf = (ImPlatform_BufferData_GL*)buffer;

    if (buf->vbo)
        glDeleteBuffers(1, &buf->vbo);
    if (buf->attributes)
        delete[] buf->attributes;

    delete buf;
}

IMPLATFORM_API ImPlatform_IndexBuffer ImPlatform_CreateIndexBuffer(const void* index_data, const ImPlatform_IndexBufferDesc* desc)
{
    if (!desc || !index_data)
        return NULL;

    ImPlatform_BufferData_GL* buffer = new ImPlatform_BufferData_GL();
    memset(buffer, 0, sizeof(ImPlatform_BufferData_GL));
    buffer->ib_desc = *desc;

    // Uploaded through the array buffer binding, left as found: the element array binding is part of the bound vertex
    // array object, Dear ImGui's inside a draw callback.
    GLint bound = 0;
    glGetIntegerv(GL_ARRAY_BUFFER_BINDING, &bound);
    glGenBuffers(1, &buffer->ibo);
    glBindBuffer(GL_ARRAY_BUFFER, buffer->ibo);
    size_t size = desc->index_count * (desc->format == ImPlatform_IndexFormat_UInt16 ? sizeof(uint16_t) : sizeof(uint32_t));
    GLenum usage = ImPlatform_GetGLBufferUsage(desc->usage);
    glBufferData(GL_ARRAY_BUFFER, size, index_data, usage);
    glBindBuffer(GL_ARRAY_BUFFER, (GLuint)bound);

    return (ImPlatform_IndexBuffer)buffer;
}

IMPLATFORM_API bool ImPlatform_UpdateIndexBuffer(ImPlatform_IndexBuffer buffer, const void* index_data, unsigned int offset, unsigned int count)
{
    if (!buffer || !index_data)
        return false;

    ImPlatform_BufferData_GL* buf = (ImPlatform_BufferData_GL*)buffer;

    unsigned int index_size = (buf->ib_desc.format == ImPlatform_IndexFormat_UInt16) ? sizeof(uint16_t) : sizeof(uint32_t);
    size_t byte_offset = offset * index_size;
    size_t byte_size = count * index_size;

    GLint bound = 0;    // Part of the bound vertex array object
    glGetIntegerv(GL_ELEMENT_ARRAY_BUFFER_BINDING, &bound);
    glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, buf->ibo);
    glBufferSubData(GL_ELEMENT_ARRAY_BUFFER, byte_offset, byte_size, index_data);
    glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, (GLuint)bound);

    return true;
}

IMPLATFORM_API void ImPlatform_DestroyIndexBuffer(ImPlatform_IndexBuffer buffer)
{
    if (!buffer)
        return;

    ImPlatform_BufferData_GL* buf = (ImPlatform_BufferData_GL*)buffer;

    if (buf->ibo)
        glDeleteBuffers(1, &buf->ibo);

    delete buf;
}

// Global state for currently bound buffers
static ImPlatform_BufferData_GL* g_BoundVertexBuffer = NULL;
static ImPlatform_BufferData_GL* g_BoundIndexBuffer = NULL;

IMPLATFORM_API void ImPlatform_BindBuffers(ImPlatform_VertexBuffer vertex_buffer, ImPlatform_IndexBuffer index_buffer)
{
    // Bound by ImPlatform_DrawIndexed, in the vertex array object of the draw
    g_BoundVertexBuffer = (ImPlatform_BufferData_GL*)vertex_buffer;
    g_BoundIndexBuffer = (ImPlatform_BufferData_GL*)index_buffer;
}

// The layout comes from the vertex buffer's attributes at draw time (attribute i at shader location i).
IMPLATFORM_API bool ImPlatform_CreateVertexInputLayout(ImPlatform_VertexBuffer vertex_buffer, ImPlatform_ShaderProgram program)
{
    return vertex_buffer && program;
}

IMPLATFORM_API void ImPlatform_DrawIndexed(unsigned int primitive_type, unsigned int index_count, unsigned int start_index)
{
    if (!g_BoundVertexBuffer || !g_BoundIndexBuffer)
        return;

    // Map primitive type
    GLenum mode = GL_TRIANGLES;
    if (primitive_type == 1)
        mode = GL_LINES;
    else if (primitive_type == 2)
        mode = GL_POINTS;

    // Determine index type
    GLenum index_type = (g_BoundIndexBuffer->ib_desc.format == ImPlatform_IndexFormat_UInt16) ? GL_UNSIGNED_SHORT : GL_UNSIGNED_INT;
    unsigned int index_size = (index_type == GL_UNSIGNED_SHORT) ? sizeof(uint16_t) : sizeof(uint32_t);

    // Use all indices if count is 0
    if (index_count == 0)
        index_count = g_BoundIndexBuffer->ib_desc.index_count;

    // The vertex array object of this draw (attribute i of the buffer at location i); the one bound before and the
    // array buffer binding are put back.
    GLint previous_vao = 0, previous_buffer = 0;
    glGetIntegerv(GL_VERTEX_ARRAY_BINDING, &previous_vao);
    glGetIntegerv(GL_ARRAY_BUFFER_BINDING, &previous_buffer);
    GLuint vao = 0;
    glGenVertexArrays(1, &vao);
    glBindVertexArray(vao);
    glBindBuffer(GL_ARRAY_BUFFER, g_BoundVertexBuffer->vbo);
    const ImPlatform_VertexBufferDesc& vb = g_BoundVertexBuffer->vb_desc;
    for (unsigned int i = 0; i < vb.attribute_count; i++)
    {
        GLenum type;
        GLint size_components;
        GLboolean normalized;
        ImPlatform_GetGLVertexFormat(vb.attributes[i].format, &type, &size_components, &normalized);
        glEnableVertexAttribArray(i);
        glVertexAttribPointer(i, size_components, type, normalized, vb.vertex_stride, (void*)(intptr_t)vb.attributes[i].offset);
    }
    glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, g_BoundIndexBuffer->ibo);
    glDrawElements(mode, index_count, index_type, (void*)(intptr_t)(start_index * index_size));
    glBindVertexArray((GLuint)previous_vao);
    glBindBuffer(GL_ARRAY_BUFFER, (GLuint)previous_buffer);
    glDeleteVertexArrays(1, &vao);
}

// ============================================================================
// Custom Shader System API - OpenGL3 Implementation
// ============================================================================

// Internal shader structure
struct ImPlatform_ShaderData_GL
{
    GLuint shader_id;
    GLuint compute_program;   // compute stage: program linked on first dispatch
    ImPlatform_ShaderStage stage;
    // Cache-enabled path: source/entry/cache_key are stashed so CreateShaderProgram
    // can hash them and look up a pre-linked program binary. source_code owns its
    // storage; it is freed in DestroyShader.
    char*        source_code;     // NULL if not using cache
    char*        entry_point;     // NULL if not using cache
    char*        cache_key;       // NULL if not using cache
    unsigned int compile_flags;
    // Uniform blocks whose binding qualifier was removed from the source, bound by name once linked
    int          block_count;
    char         block_names[4][64];
    GLuint       block_bindings[4];
};

// Internal shader program structure
// Uniform storage for deferred setting
struct ImPlatform_UniformData_GL
{
    char name[64];
    float data[16];  // Support up to mat4
    unsigned int size;
};

struct ImPlatform_ShaderProgramData_GL
{
    GLuint program_id;
    GLuint vertex_shader;
    GLuint fragment_shader;
    ImPlatform_UniformData_GL uniforms[8];  // Support up to 8 uniforms
    int uniform_count;
    int attrib_locations[3];                // ImDrawVert's pos, uv, col in this program, -1 when not read
    const struct ImPlatform_ShaderData_GL* pending[2];  // Linked without waiting: its shaders, until ImPlatform_GL_FinishProgram
    // Raw parameter block, as on D3D11 (pixel constant buffer b1): uploaded to a
    // uniform buffer at binding 1 when the shader is activated.
    void*        cb_data;
    unsigned int cb_size;
    GLuint       cb_ubo;
    unsigned int blend;                     // ImPlatform_BlendKey; 0: Dear ImGui's blending is left as it is
};

// Projection matrix block (binding 0, HLSL `cbuffer vertexBuffer : register(b0)`),
// same bytes as the D3D11 backend's vertex constant buffer, followed by the render pass mirror (x: 1 while the vertices
// are mirrored for a render texture, y: the mirror line), which shader parts undo (Slang shaders read the matrix only).
static GLuint g_ProjectionUBO = 0;

// Upload an orthographic projection (D3D11 vertex-constant layout) to the block at binding 0.
static void ImPlatform_GL_SetProjectionBlock(float L, float R, float T, float B, bool mirrored = false)
{
    if (!glBindBufferBase_Ptr)
        return;
    const float mvp[5][4] = {
        { 2.0f / (R - L),     0.0f,              0.0f, 0.0f },
        { 0.0f,               2.0f / (T - B),    0.0f, 0.0f },
        { 0.0f,               0.0f,              0.5f, 0.0f },
        { (R + L) / (L - R),  (T + B) / (B - T), 0.5f, 1.0f },
        { mirrored ? g_PassMirror[0] : 0.0f, mirrored ? g_PassMirror[1] : 0.0f, 0.0f, 0.0f },
    };
    if (!g_ProjectionUBO)
        glGenBuffers(1, &g_ProjectionUBO);
    glBindBuffer(GL_UNIFORM_BUFFER, g_ProjectionUBO);
    glBufferData(GL_UNIFORM_BUFFER, sizeof(mvp), mvp, GL_DYNAMIC_DRAW);
    glBindBufferBase_Ptr(GL_UNIFORM_BUFFER, 0, g_ProjectionUBO);
    glBindBufferBase_Ptr(GL_UNIFORM_BUFFER, 2, g_ProjectionUBO);     // g_GL_FragmentB0
    glBindBuffer(GL_UNIFORM_BUFFER, 0);
}

static void ImPlatform_GL_BindUniformBlocks(ImPlatform_ShaderProgramData_GL* program_data, const ImDrawData* draw_data)
{
    if (!glBindBufferBase_Ptr)
        return;
    if (draw_data)
        ImPlatform_GL_SetProjectionBlock(draw_data->DisplayPos.x, draw_data->DisplayPos.x + draw_data->DisplaySize.x,
                                         draw_data->DisplayPos.y, draw_data->DisplayPos.y + draw_data->DisplaySize.y, true);
    if (program_data->cb_data && program_data->cb_size)
    {
        if (!program_data->cb_ubo)
            glGenBuffers(1, &program_data->cb_ubo);
        glBindBuffer(GL_UNIFORM_BUFFER, program_data->cb_ubo);
        glBufferData(GL_UNIFORM_BUFFER, (program_data->cb_size + 15) & ~15u, NULL, GL_DYNAMIC_DRAW);
        glBufferSubData(GL_UNIFORM_BUFFER, 0, program_data->cb_size, program_data->cb_data);
        glBindBufferBase_Ptr(GL_UNIFORM_BUFFER, 1, program_data->cb_ubo);
    }
    glBindBuffer(GL_UNIFORM_BUFFER, 0);
}

// Global state for uniform block batching
static ImPlatform_ShaderProgram g_CurrentUniformBlockProgram = nullptr;

// Structure to pass viewport info along with shader program to callback
struct ImPlatform_CallbackData_GL
{
    ImPlatform_ShaderProgram program;
    ImVec2 DisplayPos;
    ImVec2 DisplaySize;
};

static bool g_GL_DeferStatus = false;     // See ImPlatform_GL_DeferStatus
void ImPlatform_GL_DeferStatus(bool defer) { g_GL_DeferStatus = defer; }

// Helper to compile a shader and check for errors
static GLuint ImPlatform_CompileShader_GL(GLenum shader_type, const char* source)
{
    GLuint shader = glCreateShader(shader_type);
    glShaderSource(shader, 1, &source, NULL);
    glCompileShader(shader);
    if (g_GL_DeferStatus)
        return shader;      // Checked by ImPlatform_GL_FinishProgram: asking now would wait for the driver.

    // Check for compilation errors
    GLint success;
    glGetShaderiv(shader, GL_COMPILE_STATUS, &success);
    if (!success)
    {
        char info_log[4096];
        glGetShaderInfoLog(shader, sizeof(info_log), NULL, info_log);
        ImPlatform_ShaderLog("Shader compilation failed: %s", info_log);
        glDeleteShader(shader);
        return 0;
    }

    return shader;
}

// SPIRV-Cross writes HLSL cbuffers as "layout(binding = N, std140) uniform Name". Binding qualifiers need GLSL 4.20
// (macOS stops at 4.10), so they are removed and the blocks bound by name once the program is linked.
static void ImPlatform_GL_StripBlockBindings(const char* source, ImGuiTextBuffer* out, ImPlatform_ShaderData_GL* shader_data)
{
    static const char prefix[] = "layout(binding = ";
    static const char middle[] = ", std140) uniform ";
    const char* p = source;
    for (const char* hit = strstr(p, prefix); hit; hit = strstr(p, prefix))
    {
        char* end = NULL;
        const long binding = strtol(hit + sizeof(prefix) - 1, &end, 10);
        if (end == hit + sizeof(prefix) - 1 || strncmp(end, middle, sizeof(middle) - 1) != 0)
        {
            out->append(p, hit + sizeof(prefix) - 1);     // Another layout: kept as is
            p = hit + sizeof(prefix) - 1;
            continue;
        }
        const char* name = end + sizeof(middle) - 1;
        const size_t len = strcspn(name, " \t\r\n{");
        if (shader_data->block_count < 4 && len < sizeof(shader_data->block_names[0]))
        {
            memcpy(shader_data->block_names[shader_data->block_count], name, len);
            shader_data->block_names[shader_data->block_count][len] = 0;
            shader_data->block_bindings[shader_data->block_count++] = (GLuint)binding;
        }
        out->append(p, hit);
        out->append("layout(std140) uniform ");
        p = name;
    }
    out->append(p);
}

// ImPlatform_DrawMesh draws HLSL's clip space (y up, z in 0..w) into render textures stored top-down: a vertex shader
// gets an epilogue that mirrors y and maps z to OpenGL's -w..w while imp_mesh is set, and does nothing otherwise.
static void ImPlatform_GL_AddMeshClipSpace(ImGuiTextBuffer* source)
{
    const char* entry = strstr(source->c_str(), "void main(");
    if (!entry)
        return;
    const int at = (int)(entry - source->c_str()) + 5;
    ImGuiTextBuffer out;
    out.append(source->c_str(), source->c_str() + at);
    out.append("imp_");
    out.append(source->c_str() + at);
    out.append("\nuniform int imp_mesh;\n"
               "void main()\n{\n    imp_main();\n"
               "    if (imp_mesh != 0) gl_Position = vec4(gl_Position.x, -gl_Position.y, 2.0 * gl_Position.z - gl_Position.w, gl_Position.w);\n}\n");
    source->Buf.swap(out.Buf);
}

// b0 of the fragment stage gets a binding of its own when the vertex stage does not declare the same cbuffer (OpenGL
// links equal names into one block), so that ImPlatform_DrawMesh gives each stage its constants.
static const GLuint g_GL_FragmentB0 = 2;

static void ImPlatform_GL_BindBlocksByName(GLuint program, const ImPlatform_ShaderData_GL* vs, const ImPlatform_ShaderData_GL* fs)
{
    if (!glGetUniformBlockIndex_Ptr || !glUniformBlockBinding_Ptr)
        return;
    const ImPlatform_ShaderData_GL* const stages[2] = { vs, fs };
    for (const ImPlatform_ShaderData_GL* shader_data : stages)
        for (int i = 0; i < shader_data->block_count; i++)
        {
            GLuint binding = shader_data->block_bindings[i];
            bool shared = false;
            for (int j = 0; j < vs->block_count; j++)
                shared |= strcmp(vs->block_names[j], shader_data->block_names[i]) == 0;
            if (binding == 0 && !shared)
                binding = g_GL_FragmentB0;
            const GLuint index = glGetUniformBlockIndex_Ptr(program, shader_data->block_names[i]);
            if (index != 0xFFFFFFFFu)     // GL_INVALID_INDEX: optimized out
                glUniformBlockBinding_Ptr(program, index, binding);
        }
}

// Custom programs draw with Dear ImGui's vertex array, so its attributes are pointed at the program's own locations.
// Found by Dear ImGui's names (Position, UV, Color), else by type: the vec4 is the color, the first vec2 (lowest
// location) the position and the second the UV.
static void ImPlatform_GL_FindAttributes(GLuint program, int locations[3])
{
    locations[0] = glGetAttribLocation(program, "Position");
    locations[1] = glGetAttribLocation(program, "UV");
    locations[2] = glGetAttribLocation(program, "Color");
    if (locations[0] >= 0 || !glGetActiveAttrib_Ptr)
        return;
    GLint count = 0;
    glGetProgramiv(program, 0x8B89 /*GL_ACTIVE_ATTRIBUTES*/, &count);
    GLenum type_at[16] = {};
    for (GLint i = 0; i < count; i++)
    {
        char name[64];
        GLint size = 0;
        GLenum type = 0;
        glGetActiveAttrib_Ptr(program, (GLuint)i, sizeof(name), NULL, &size, &type, name);
        const GLint location = glGetAttribLocation(program, name);
        if (location >= 0 && location < 16)
            type_at[location] = type;
    }
    for (int location = 0; location < 16; location++)
    {
        if (type_at[location] == 0x8B52 /*GL_FLOAT_VEC4*/ && locations[2] < 0)
            locations[2] = location;
        else if (type_at[location] == 0x8B50 /*GL_FLOAT_VEC2*/ && locations[0] < 0)
            locations[0] = location;
        else if (type_at[location] == 0x8B50 && locations[1] < 0)
            locations[1] = location;
    }
}

static void ImPlatform_GL_PointAttributes(const ImPlatform_ShaderProgramData_GL* program_data)
{
    const GLint    sizes[3]   = { 2, 2, 4 };
    const GLenum   types[3]   = { GL_FLOAT, GL_FLOAT, GL_UNSIGNED_BYTE };
    const size_t   offsets[3] = { offsetof(ImDrawVert, pos), offsetof(ImDrawVert, uv), offsetof(ImDrawVert, col) };
    for (int i = 0; i < 3; i++)
    {
        const int location = program_data->attrib_locations[i];
        if (location < 0)
            continue;
        glEnableVertexAttribArray((GLuint)location);
        glVertexAttribPointer((GLuint)location, sizes[i], types[i], i == 2 ? GL_TRUE : GL_FALSE, sizeof(ImDrawVert), (void*)offsets[i]);
    }
}

// Tiny string dup helper (malloc-based so DestroyShader can use free()).
static char* ImPlatform_StrDup_GL(const char* s)
{
    if (!s) return NULL;
    size_t n = strlen(s);
    char* r = (char*)malloc(n + 1);
    if (r) memcpy(r, s, n + 1);
    return r;
}

IMPLATFORM_API ImPlatform_Shader ImPlatform_CreateShader(const ImPlatform_ShaderDesc* desc)
{
    ImPlatform_ShaderDesc with_defines;
    ImGuiTextBuffer defined_source;
    desc = ImPlatform_ShaderApplyDefines(desc, &with_defines, &defined_source);
    if (!desc || !desc->source_code)
        return NULL;

    // Only support GLSL for OpenGL
    if (desc->format != ImPlatform_ShaderFormat_GLSL)
        return NULL;

    GLenum shader_type;
    switch (desc->stage)
    {
    case ImPlatform_ShaderStage_Vertex:
        shader_type = GL_VERTEX_SHADER;
        break;
    case ImPlatform_ShaderStage_Fragment:
        shader_type = GL_FRAGMENT_SHADER;
        break;
    case ImPlatform_ShaderStage_Compute:
        shader_type = 0x91B9; // GL_COMPUTE_SHADER (GL 4.3; not in Dear ImGui's loader)
        break;
    default:
        return NULL;
    }

    ImPlatform_ShaderData_GL* shader_data = new ImPlatform_ShaderData_GL();
    shader_data->block_count = 0;
    ImGuiTextBuffer source;
    ImPlatform_GL_StripBlockBindings(desc->source_code, &source, shader_data);
    if (desc->stage == ImPlatform_ShaderStage_Vertex)
        ImPlatform_GL_AddMeshClipSpace(&source);

    GLuint shader_id = ImPlatform_CompileShader_GL(shader_type, source.c_str());
    if (shader_id == 0)
    {
        delete shader_data;
        return NULL;
    }

    shader_data->shader_id   = shader_id;
    shader_data->compute_program = 0;
    shader_data->stage       = desc->stage;
    shader_data->compile_flags = desc->compile_flags;

    // Stash source/entry/cache_key only if caller opted into caching.
    // CreateShaderProgram will use them to compute the program-binary cache key.
    if (desc->cache_key && desc->cache_key[0])
    {
        shader_data->source_code  = ImPlatform_StrDup_GL(source.c_str());      // As compiled: what the cached binary holds
        shader_data->entry_point  = ImPlatform_StrDup_GL(desc->entry_point ? desc->entry_point : "main");
        shader_data->cache_key    = ImPlatform_StrDup_GL(desc->cache_key);
    }
    else
    {
        shader_data->source_code  = NULL;
        shader_data->entry_point  = NULL;
        shader_data->cache_key    = NULL;
    }

    return (ImPlatform_Shader)shader_data;
}

IMPLATFORM_API void ImPlatform_DestroyShader(ImPlatform_Shader shader)
{
    if (!shader)
        return;

    ImPlatform_ShaderData_GL* shader_data = (ImPlatform_ShaderData_GL*)shader;
    if (shader_data->compute_program)
        glDeleteProgram(shader_data->compute_program);
    if (shader_data->shader_id)
        glDeleteShader(shader_data->shader_id);
    if (shader_data->source_code) free(shader_data->source_code);
    if (shader_data->entry_point) free(shader_data->entry_point);
    if (shader_data->cache_key)   free(shader_data->cache_key);

    delete shader_data;
}

// -----------------------------------------------------------------------------
// GL program binary cache (via GL_ARB_get_program_binary / core 4.1+)
// -----------------------------------------------------------------------------
// Cache file layout:
//   4 bytes: magic "IPGL"
//   4 bytes: GL binary format (GLenum, driver-specific)
//   4 bytes: binary length N
//   N bytes: raw program binary
//
// On load: magic check, then glProgramBinary(format, data, N). If the driver
// rejects the binary (e.g. driver upgrade changed the format) we fall back to
// a normal compile+link path. There's no versioning beyond the magic — the
// source hash in the filename already invalidates on any source change.

static const char kGLProgramBinaryMagic[4] = { 'I', 'P', 'G', 'L' };

// Try to load a cached linked program from disk into `out_program`.
// out_cache_path receives the computed path (so the caller can save on miss).
// Returns true on successful load + link.
static bool ImPlatform_GL_TryLoadCachedProgram(
    const ImPlatform_ShaderData_GL* vs_data,
    const ImPlatform_ShaderData_GL* fs_data,
    GLuint program,
    char* out_cache_path, size_t out_cache_path_size)
{
    out_cache_path[0] = '\0';
    if (!vs_data->cache_key || !fs_data->cache_key) return false;
    if (!glProgramBinary_Ptr || !glGetProgramBinary_Ptr) return false; // No GL 4.1 / ARB_get_program_binary

    // Combined cache key: hash both sources + both entry points.
    unsigned long long vs_hash = ImPlatform_ShaderCacheHashSource(
        vs_data->source_code, strlen(vs_data->source_code), vs_data->entry_point, "gl_vs");
    unsigned long long fs_hash = ImPlatform_ShaderCacheHashSource(
        fs_data->source_code, strlen(fs_data->source_code), fs_data->entry_point, "gl_fs");
    unsigned long long combined = vs_hash ^ (fs_hash * 1099511628211ull);

    ImPlatform_ShaderCacheBuildPath(out_cache_path, out_cache_path_size,
                                    vs_data->cache_key, "program", "glbin", combined);

    size_t file_size = 0;
    void* file_data = ImPlatform_ShaderCacheLoad(out_cache_path, &file_size);
    if (!file_data || file_size < 12) { if (file_data) free(file_data); return false; }

    const unsigned char* p = (const unsigned char*)file_data;
    if (memcmp(p, kGLProgramBinaryMagic, 4) != 0) { free(file_data); return false; }

    GLenum binary_format;
    unsigned int binary_len;
    memcpy(&binary_format, p + 4, 4);
    memcpy(&binary_len,    p + 8, 4);

    if ((size_t)binary_len + 12 > file_size) { free(file_data); return false; }

    glProgramBinary_Ptr(program, binary_format, p + 12, (GLsizei)binary_len);
    free(file_data);

    GLint link_status = GL_FALSE;
    glGetProgramiv(program, GL_LINK_STATUS, &link_status);
    if (!link_status)
    {
        // Driver rejected the binary (e.g. GPU/driver upgrade). Let the caller
        // re-link from source. We leave `program` in an unspecified state; the
        // caller will re-attach shaders and relink.
        return false;
    }

    fprintf(stderr, "[ImPlatform shader cache] HIT  %s/program (GL binary %u bytes)\n",
            vs_data->cache_key, binary_len);
    return true;
}

// Save the linked program binary to disk.
static void ImPlatform_GL_SaveProgramBinary(GLuint program, const char* cache_path, const char* cache_key)
{
    if (!cache_path || !cache_path[0]) return;
    if (!glGetProgramBinary_Ptr) return; // No GL 4.1 / ARB_get_program_binary

    GLint binary_length = 0;
    glGetProgramiv(program, GL_PROGRAM_BINARY_LENGTH, &binary_length);
    if (binary_length <= 0) return;

    void* binary_data = malloc((size_t)binary_length);
    if (!binary_data) return;

    GLsizei actual_len = 0;
    GLenum  binary_format = 0;
    glGetProgramBinary_Ptr(program, binary_length, &actual_len, &binary_format, binary_data);
    if (actual_len <= 0) { free(binary_data); return; }

    // Build file: magic(4) + format(4) + length(4) + data
    size_t file_size = 12 + (size_t)actual_len;
    unsigned char* file_data = (unsigned char*)malloc(file_size);
    if (!file_data) { free(binary_data); return; }
    memcpy(file_data,     kGLProgramBinaryMagic, 4);
    memcpy(file_data + 4, &binary_format,        4);
    unsigned int ulen = (unsigned int)actual_len;
    memcpy(file_data + 8, &ulen,                 4);
    memcpy(file_data + 12, binary_data,          (size_t)actual_len);
    free(binary_data);

    if (ImPlatform_ShaderCacheSave(cache_path, file_data, file_size))
    {
        fprintf(stderr, "[ImPlatform shader cache] SAVE %s/program (GL binary %d bytes)\n",
                cache_key ? cache_key : "?", (int)actual_len);
    }
    free(file_data);
}

IMPLATFORM_API ImPlatform_ShaderProgram ImPlatform_CreateShaderProgram(ImPlatform_Shader vertex_shader, ImPlatform_Shader fragment_shader)
{
    if (!vertex_shader || !fragment_shader)
        return NULL;

    ImPlatform_ShaderData_GL* vs_data = (ImPlatform_ShaderData_GL*)vertex_shader;
    ImPlatform_ShaderData_GL* fs_data = (ImPlatform_ShaderData_GL*)fragment_shader;

    // Create program
    GLuint program = glCreateProgram();
    if (g_GL_DeferStatus)
    {
        glAttachShader(program, vs_data->shader_id);
        glAttachShader(program, fs_data->shader_id);
        glLinkProgram(program);
        ImPlatform_ShaderProgramData_GL* pending = new ImPlatform_ShaderProgramData_GL();
        pending->program_id = program;
        pending->vertex_shader = vs_data->shader_id;
        pending->fragment_shader = fs_data->shader_id;
        pending->pending[0] = vs_data;
        pending->pending[1] = fs_data;
        return (ImPlatform_ShaderProgram)pending;
    }

    // Hint the driver to produce a retrievable binary if we want to cache it.
    bool cache_enabled = (vs_data->cache_key && fs_data->cache_key);
    if (cache_enabled && glGetProgramBinary_Ptr)     // Only where binaries exist (not WebGL).
    {
#ifdef GL_PROGRAM_BINARY_RETRIEVABLE_HINT
        glProgramParameteri(program, GL_PROGRAM_BINARY_RETRIEVABLE_HINT, GL_TRUE);
#endif
    }

    // 1) Try to load the pre-linked program binary from disk
    char cache_path[512];
    cache_path[0] = '\0';
    bool cache_hit = false;
    if (cache_enabled)
    {
        cache_hit = ImPlatform_GL_TryLoadCachedProgram(vs_data, fs_data, program,
                                                       cache_path, sizeof(cache_path));
    }

    // 2) Cache miss (or no cache_key): attach shaders and link normally
    if (!cache_hit)
    {
        if (cache_enabled)
            fprintf(stderr, "[ImPlatform shader cache] MISS %s/program -- linking...\n", vs_data->cache_key);

        glAttachShader(program, vs_data->shader_id);
        glAttachShader(program, fs_data->shader_id);
        glLinkProgram(program);

        GLint success;
        glGetProgramiv(program, GL_LINK_STATUS, &success);
        if (!success)
        {
            char info_log[4096];
            glGetProgramInfoLog(program, sizeof(info_log), NULL, info_log);
            ImPlatform_ShaderLog("Shader program linking failed: %s", info_log);
            glDeleteProgram(program);
            return NULL;
        }

        // 3) Save the linked binary for next launch
        if (cache_enabled)
            ImPlatform_GL_SaveProgramBinary(program, cache_path, vs_data->cache_key);
    }

    ImPlatform_GL_BindBlocksByName(program, vs_data, fs_data);

    ImPlatform_ShaderProgramData_GL* program_data = new ImPlatform_ShaderProgramData_GL();
    program_data->program_id = program;
    program_data->vertex_shader = vs_data->shader_id;
    program_data->fragment_shader = fs_data->shader_id;
    program_data->uniform_count = 0;
    ImPlatform_GL_FindAttributes(program, program_data->attrib_locations);

    return (ImPlatform_ShaderProgram)program_data;
}

int ImPlatform_GL_FinishProgram(ImPlatform_ShaderProgram program, ImGuiTextBuffer* log)
{
    ImPlatform_ShaderProgramData_GL* data = (ImPlatform_ShaderProgramData_GL*)program;
    if (!data->pending[0])
        return 1;
    static int parallel = -1;   // KHR_parallel_shader_compile: whether the driver is done, asked without waiting
    if (parallel < 0)
    {
        GLint count = 0;
        glGetIntegerv(GL_NUM_EXTENSIONS, &count);
        parallel = 0;
        for (GLint i = 0; i < count && !parallel; i++)
            if (const char* ext = (const char*)glGetStringi(GL_EXTENSIONS, (GLuint)i))
                parallel = strstr(ext, "parallel_shader_compile") != NULL;    }
    GLint done = GL_TRUE;
    if (parallel)
        glGetProgramiv(data->program_id, 0x91B1 /* GL_COMPLETION_STATUS_KHR */, &done);
    if (!done)
        return 0;
    char info[4096];
    const GLuint shaders[2] = { data->vertex_shader, data->fragment_shader };
    for (int i = 0; i < 2; i++)
    {
        GLint ok = GL_FALSE;
        glGetShaderiv(shaders[i], GL_COMPILE_STATUS, &ok);
        if (!ok)
        {
            glGetShaderInfoLog(shaders[i], sizeof(info), NULL, info);
            log->appendf("%s shader: Shader compilation failed: %s\n", i == 0 ? "vertex" : "fragment", info);
            return -1;
        }
    }
    GLint linked = GL_FALSE;
    glGetProgramiv(data->program_id, GL_LINK_STATUS, &linked);
    if (!linked)
    {
        glGetProgramInfoLog(data->program_id, sizeof(info), NULL, info);
        log->appendf("program: Shader program linking failed: %s\n", info);
        return -1;
    }
    ImPlatform_GL_BindBlocksByName(data->program_id, data->pending[0], data->pending[1]);
    ImPlatform_GL_FindAttributes(data->program_id, data->attrib_locations);
    data->pending[0] = data->pending[1] = NULL;
    return 1;
}

// Blend state set when the program is bound; Dear ImGui's reset callback restores its own.
IMPLATFORM_API bool ImPlatform_SetShaderProgramBlend(ImPlatform_ShaderProgram program, const ImPlatform_BlendDesc* blend)
{
    ImPlatform_ShaderProgramData_GL* program_data = (ImPlatform_ShaderProgramData_GL*)program;
    return program_data && ImPlatform_BlendKey(blend, &program_data->blend);
}

IMPLATFORM_API void ImPlatform_DestroyShaderProgram(ImPlatform_ShaderProgram program)
{
    if (!program)
        return;

    ImPlatform_ShaderProgramData_GL* program_data = (ImPlatform_ShaderProgramData_GL*)program;

    if (program_data->program_id)
    {
        // Detach shaders before deleting program
        if (program_data->vertex_shader)
            glDetachShader(program_data->program_id, program_data->vertex_shader);
        if (program_data->fragment_shader)
            glDetachShader(program_data->program_id, program_data->fragment_shader);

        glDeleteProgram(program_data->program_id);
    }
    if (program_data->cb_ubo)
        glDeleteBuffers(1, &program_data->cb_ubo);
    free(program_data->cb_data);

    delete program_data;
}

IMPLATFORM_API void ImPlatform_BindShaderProgram(ImPlatform_ShaderProgram program)
{
    if (!program)
    {
        glUseProgram(0);
        return;
    }

    ImPlatform_ShaderProgramData_GL* program_data = (ImPlatform_ShaderProgramData_GL*)program;
    glUseProgram(program_data->program_id);
}

// Raw block for the uniform buffer at binding 1 (whole cbuffer struct, as D3D11).
static void ImPlatform_GL_StoreBlock(ImPlatform_ShaderProgramData_GL* program_data, const void* data, unsigned int size)
{
    if (program_data->cb_size < size || !program_data->cb_data)
    {
        free(program_data->cb_data);
        program_data->cb_data = malloc(size);
    }
    memcpy(program_data->cb_data, data, size);
    program_data->cb_size = size;
}

IMPLATFORM_API bool ImPlatform_SetShaderUniform(ImPlatform_ShaderProgram program, const char* name, const void* data, unsigned int size)
{
    if (!program || !name || !data || size == 0)
        return false;

    ImPlatform_ShaderProgramData_GL* program_data = (ImPlatform_ShaderProgramData_GL*)program;
    ImPlatform_GL_StoreBlock(program_data, data, size);
    if (size > sizeof(float) * 16)
        return true; // a whole cbuffer: only the uniform block can take it

    // Find existing uniform or add new one
    int uniform_index = -1;
    for (int i = 0; i < program_data->uniform_count; i++)
    {
        if (strcmp(program_data->uniforms[i].name, name) == 0)
        {
            uniform_index = i;
            break;
        }
    }

    if (uniform_index == -1)
    {
        // Add new uniform
        if (program_data->uniform_count >= 8)
            return false; // Too many uniforms

        uniform_index = program_data->uniform_count++;
        strncpy(program_data->uniforms[uniform_index].name, name, 63);
        program_data->uniforms[uniform_index].name[63] = '\0';
    }

    // Store uniform data
    program_data->uniforms[uniform_index].size = size;
    memcpy(program_data->uniforms[uniform_index].data, data, size);

    return true;
}

static ImVector<char> g_UniformBlockBytes; // accumulated block (D3D11 packing: back to back)

IMPLATFORM_API void ImPlatform_BeginUniformBlock(ImPlatform_ShaderProgram program)
{
    if (!program)
        return;

    g_CurrentUniformBlockProgram = program;
    g_UniformBlockBytes.resize(0);
}

IMPLATFORM_API bool ImPlatform_SetUniform(const char* name, const void* data, unsigned int size)
{
    if (!g_CurrentUniformBlockProgram || !data || size == 0)
        return false; // BeginUniformBlock not called

    const int at = g_UniformBlockBytes.Size;
    g_UniformBlockBytes.resize(at + (int)size);
    memcpy(g_UniformBlockBytes.Data + at, data, size);
    // Named uniform too, for GLSL written with plain (non-block) uniforms.
    if (name && size <= sizeof(float) * 16)
    {
        ImPlatform_ShaderProgramData_GL* program_data = (ImPlatform_ShaderProgramData_GL*)g_CurrentUniformBlockProgram;
        int idx = -1;
        for (int i = 0; i < program_data->uniform_count; i++)
            if (strcmp(program_data->uniforms[i].name, name) == 0) { idx = i; break; }
        if (idx == -1 && program_data->uniform_count < 8)
        {
            idx = program_data->uniform_count++;
            strncpy(program_data->uniforms[idx].name, name, 63);
            program_data->uniforms[idx].name[63] = '\0';
        }
        if (idx != -1)
        {
            program_data->uniforms[idx].size = size;
            memcpy(program_data->uniforms[idx].data, data, size);
        }
    }
    return true;
}

IMPLATFORM_API void ImPlatform_EndUniformBlock(ImPlatform_ShaderProgram program)
{
    if (!program || program != g_CurrentUniformBlockProgram)
        return;

    if (g_UniformBlockBytes.Size > 0)
        ImPlatform_GL_StoreBlock((ImPlatform_ShaderProgramData_GL*)program, g_UniformBlockBytes.Data, (unsigned int)g_UniformBlockBytes.Size);
    g_UniformBlockBytes.resize(0);
    g_CurrentUniformBlockProgram = nullptr;
}

IMPLATFORM_API bool ImPlatform_SetShaderTexture(ImPlatform_ShaderProgram program, const char* name, unsigned int slot, ImTextureID texture)
{
    if (!program || !name)
        return false;

    ImPlatform_ShaderProgramData_GL* program_data = (ImPlatform_ShaderProgramData_GL*)program;

    // Bind texture to the requested unit unconditionally.
    // Shaders using explicit layout(binding=N) qualifiers don't need a uniform set,
    // but still require the texture to be bound to the correct texture unit.
    glActiveTexture(GL_TEXTURE0 + slot);
    const GLuint tex = (GLuint)(intptr_t)texture;
    glBindTexture(g_GL_Textures3D.contains(tex) ? IMP_GL_TEXTURE_3D : GL_TEXTURE_2D, tex);

    // For shaders without explicit binding (legacy sampler uniforms), set the unit.
    // Slang-generated GLSL suffixes resource names with "_0".
    GLint prev_program = 0;
    glGetIntegerv(GL_CURRENT_PROGRAM, &prev_program);
    glUseProgram(program_data->program_id);
    GLint location = glGetUniformLocation(program_data->program_id, name);
    if (location == -1)
    {
        char suffixed[96];
        snprintf(suffixed, sizeof(suffixed), "%s_0", name);
        location = glGetUniformLocation(program_data->program_id, suffixed);
    }
    if (location == -1 && glGetActiveUniform_Ptr)
    {
        // SPIRV-Cross combines an HLSL texture and the sampler it is read with: SPIRV_Cross_Combined<texture><sampler>
        char prefix[96];
        const int prefix_len = snprintf(prefix, sizeof(prefix), "SPIRV_Cross_Combined%s", name);
        GLint count = 0;
        glGetProgramiv(program_data->program_id, 0x8B86 /*GL_ACTIVE_UNIFORMS*/, &count);
        for (GLint i = 0; i < count && location == -1; i++)
        {
            char uniform[128];
            GLint size = 0;
            GLenum type = 0;
            glGetActiveUniform_Ptr(program_data->program_id, (GLuint)i, sizeof(uniform), NULL, &size, &type, uniform);
            if (strncmp(uniform, prefix, (size_t)prefix_len) == 0)
                location = glGetUniformLocation(program_data->program_id, uniform);
        }
    }
    if (location != -1)
        glUniform1i(location, slot);
    glUseProgram((GLuint)prev_program);

    // ImGui's renderer binds each draw command's texture to the ACTIVE unit:
    // leave unit 0 active so it does not land on this slot.
    glActiveTexture(GL_TEXTURE0);
    return true;
}

// ============================================================================
// Custom Shader DrawList Integration
// ============================================================================

// ImDrawCallback handler to activate a custom shader
IMPLATFORM_API void ImPlatform_BeginCustomShader_Render(ImPlatform_ShaderProgram program);
static void ImPlatform_SetCustomShader(const ImDrawList* /*parent_list*/, const ImDrawCmd* cmd)
{
    ImPlatform_BeginCustomShader_Render((ImPlatform_ShaderProgram)cmd->UserCallbackData);
}

// Activate a custom shader immediately (for use inside draw callbacks).
IMPLATFORM_API void ImPlatform_BeginCustomShader_Render(ImPlatform_ShaderProgram program)
{
    if (!program) return;
    ImPlatform_ShaderProgramData_GL* program_data = (ImPlatform_ShaderProgramData_GL*)program;

    // Bind the shader program
    ImPlatform_BindShaderProgram(program);
    ImPlatform_GL_PointAttributes(program_data);
    if (program_data->blend)
    {
        static const GLenum factors[] = { GL_ZERO, GL_ONE, GL_SRC_COLOR, GL_ONE_MINUS_SRC_COLOR, GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA,
                                          GL_DST_COLOR, GL_ONE_MINUS_DST_COLOR, GL_DST_ALPHA, GL_ONE_MINUS_DST_ALPHA };
        static const GLenum ops[] = { GL_FUNC_ADD, GL_FUNC_SUBTRACT, GL_FUNC_REVERSE_SUBTRACT, GL_MIN, GL_MAX };
        const ImPlatform_BlendDesc b = ImPlatform_BlendFromKey(program_data->blend);
        if (b.enable)
            glEnable(GL_BLEND);
        else
            glDisable(GL_BLEND);
        glBlendFuncSeparate(factors[b.src_color], factors[b.dst_color], factors[b.src_alpha], factors[b.dst_alpha]);
        glBlendEquationSeparate(ops[b.op_color], ops[b.op_alpha]);
    }

    // Use cached draw data for correct viewport projection in multi-viewport mode
    ImDrawData* draw_data = g_CurrentDrawData;
    if (!draw_data)
        draw_data = ImGui::GetDrawData();
    ImPlatform_GL_BindUniformBlocks(program_data, draw_data);
    if (!draw_data) return;

    float L = draw_data->DisplayPos.x;
    float R = draw_data->DisplayPos.x + draw_data->DisplaySize.x;
    float T = draw_data->DisplayPos.y;
    float B = draw_data->DisplayPos.y + draw_data->DisplaySize.y;

    const float ortho_projection[4][4] = {
        { 2.0f/(R-L),   0.0f,         0.0f,   0.0f },
        { 0.0f,         2.0f/(T-B),   0.0f,   0.0f },
        { 0.0f,         0.0f,        -1.0f,   0.0f },
        { (R+L)/(L-R),  (T+B)/(B-T),  0.0f,   1.0f },
    };

    // Apply projection matrix
    GLint proj_loc = glGetUniformLocation(program_data->program_id, "ProjMtx");
    if (proj_loc != -1)
        glUniformMatrix4fv(proj_loc, 1, GL_FALSE, &ortho_projection[0][0]);

    // Apply all stored uniforms
    for (int i = 0; i < program_data->uniform_count; i++)
    {
        ImPlatform_UniformData_GL* uniform = &program_data->uniforms[i];
        GLint location = glGetUniformLocation(program_data->program_id, uniform->name);

        if (location == -1)
            continue;

        unsigned int size = uniform->size;
        const float* data = uniform->data;

        if (size == sizeof(float) * 1)
            glUniform1fv_Ptr(location, 1, data);
        else if (size == sizeof(float) * 2)
            glUniform2fv_Ptr(location, 1, data);
        else if (size == sizeof(float) * 3)
            glUniform3fv_Ptr(location, 1, data);
        else if (size == sizeof(float) * 4)
            glUniform4fv_Ptr(location, 1, data);
        else if (size == sizeof(float) * 16)
            glUniformMatrix4fv(location, 1, GL_FALSE, data);
    }
}

IMPLATFORM_API void ImPlatform_BeginCustomShader(ImDrawList* draw, ImPlatform_ShaderProgram shader)
{
    if (!draw || !shader)
        return;

    ImPlatform_ScissorBeforeCallbacks(draw);
    // Just pass the shader program - we'll get viewport info in the callback
    draw->AddCallback(&ImPlatform_SetCustomShader, shader);
}

IMPLATFORM_API void ImPlatform_EndCustomShader(ImDrawList* draw)
{
    if (!draw)
        return;

    draw->AddCallback(ImGui::GetPlatformIO().DrawCallback_ResetRenderState, NULL);
    ImPlatform_ScopesReapply(draw);     // The reset ended the sampler and premultiplied alpha scopes open here
}

// ------------------- Readback and compute (GL 4.3 for compute) -------------------

typedef void (APIENTRYP PFNIMPGLDISPATCHCOMPUTEPROC)(GLuint, GLuint, GLuint);
typedef void (APIENTRYP PFNIMPGLMEMORYBARRIERPROC)(GLbitfield);
typedef void (APIENTRYP PFNIMPGLBINDIMAGETEXTUREPROC)(GLuint, GLuint, GLint, GLboolean, GLint, GLenum, GLenum);
static PFNIMPGLDISPATCHCOMPUTEPROC   glDispatchCompute_Ptr   = NULL;
static PFNIMPGLMEMORYBARRIERPROC     glMemoryBarrier_Ptr     = NULL;
static PFNIMPGLBINDIMAGETEXTUREPROC  glBindImageTexture_Ptr  = NULL;
static GLuint                        g_ComputeUBO     = 0;
static GLuint                        g_ComputeSampler = 0;

static bool ImPlatform_GL_LoadCompute()
{
    static int state = -1; // -1 unknown, 0 no, 1 yes
    if (state < 0)
    {
        GLint major = 0, minor = 0;
        glGetIntegerv(0x821B /* GL_MAJOR_VERSION */, &major);
        glGetIntegerv(0x821C /* GL_MINOR_VERSION */, &minor);
        glDispatchCompute_Ptr  = (PFNIMPGLDISPATCHCOMPUTEPROC)imgl3wGetProcAddress("glDispatchCompute");
        glMemoryBarrier_Ptr    = (PFNIMPGLMEMORYBARRIERPROC)imgl3wGetProcAddress("glMemoryBarrier");
        glBindImageTexture_Ptr = (PFNIMPGLBINDIMAGETEXTUREPROC)imgl3wGetProcAddress("glBindImageTexture");
        state = (major > 4 || (major == 4 && minor >= 3)) && glDispatchCompute_Ptr && glMemoryBarrier_Ptr
             && glBindImageTexture_Ptr && glBindBufferBase_Ptr ? 1 : 0;
    }
    return state == 1;
}

// Client format / type / bytes per pixel to read a texture of this sized internal format.
static bool ImPlatform_GL_ReadFormat(GLint internal_format, GLenum* format, GLenum* type, int* bpp)
{
    switch (internal_format)
    {
    case 0x8229: *format = 0x1903; *type = GL_UNSIGNED_BYTE;  *bpp = 1;  return true; // R8 -> RED
    case 0x822B: *format = 0x8227; *type = GL_UNSIGNED_BYTE;  *bpp = 2;  return true; // RG8 -> RG
    case 0x8058:                                                                        // RGBA8
    case 0x8C43: *format = GL_RGBA; *type = GL_UNSIGNED_BYTE; *bpp = 4;  return true; // SRGB8_ALPHA8
    case 0x822A: *format = 0x1903; *type = GL_UNSIGNED_SHORT; *bpp = 2;  return true; // R16
    case 0x822C: *format = 0x8227; *type = GL_UNSIGNED_SHORT; *bpp = 4;  return true; // RG16
    case 0x805B: *format = GL_RGBA; *type = GL_UNSIGNED_SHORT; *bpp = 8; return true; // RGBA16
    case 0x822D: *format = 0x1903; *type = 0x140B;            *bpp = 2;  return true; // R16F (HALF_FLOAT)
    case 0x822F: *format = 0x8227; *type = 0x140B;            *bpp = 4;  return true; // RG16F
    case 0x881A: *format = GL_RGBA; *type = 0x140B;           *bpp = 8;  return true; // RGBA16F
    case 0x822E: *format = 0x1903; *type = GL_FLOAT;          *bpp = 4;  return true; // R32F
    case 0x8230: *format = 0x8227; *type = GL_FLOAT;          *bpp = 8;  return true; // RG32F
    case 0x8814: *format = GL_RGBA; *type = GL_FLOAT;         *bpp = 16; return true; // RGBA32F
    default: return false;
    }
}

static GLint ImPlatform_GL_TextureInternalFormat(GLuint tex, GLint* w, GLint* h)
{
    GLint prev = 0, internal_format = 0;
    glGetIntegerv(GL_TEXTURE_BINDING_2D, &prev);
    ImPlatform_GL_TextureInfo(tex, &internal_format, w, h);
    glBindTexture(GL_TEXTURE_2D, (GLuint)prev);
    return internal_format;
}

IMPLATFORM_API bool ImPlatform_SupportsReadback(void) { return ImPlatform_GL_Fbo() && glGetTexLevelParameteriv_Ptr; }

// Rows come out top-down like the uploaded pixels: GL texture row 0 is the first row given to
// ImPlatform_CreateTexture and the row compute shaders address as y = 0.
IMPLATFORM_API bool ImPlatform_ReadTexture(ImTextureID texture, unsigned int x, unsigned int y,
                                           unsigned int width, unsigned int height, void* out_pixels, size_t out_size)
{
    const ImPlatform_FboFns_GL* fbo = ImPlatform_GL_Fbo();
    if (!texture || !out_pixels || !width || !height || !fbo || !glGetTexLevelParameteriv_Ptr)
        return false;
    GLuint tex = (GLuint)(intptr_t)texture;
    GLint tw = 0, th = 0;
    GLenum format, type; int bpp;
    if (!ImPlatform_GL_ReadFormat(ImPlatform_GL_TextureInternalFormat(tex, &tw, &th), &format, &type, &bpp))
        return false;
    if (x + width > (unsigned int)tw || y + height > (unsigned int)th || out_size < (size_t)width * height * bpp)
        return false;

    // The result is this read's own GL errors: clear any an earlier call left pending (glGetError is sticky).
    for (int i = 0; i < 16 && glGetError() != 0; i++) {}
    GLint readFbo = 0, packAlign = 4;
    glGetIntegerv(GL_READ_FRAMEBUFFER_BINDING, &readFbo);
    glGetIntegerv(GL_PACK_ALIGNMENT, &packAlign);
    GLuint copyFbo = 0;
    fbo->Gen(1, &copyFbo);
    fbo->Bind(GL_READ_FRAMEBUFFER, copyFbo);
    fbo->Texture2D(GL_READ_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, tex, 0);
    glPixelStorei(GL_PACK_ALIGNMENT, 1);
    glReadPixels((GLint)x, (GLint)y, (GLsizei)width, (GLsizei)height, format, type, out_pixels); // synchronous
    glPixelStorei(GL_PACK_ALIGNMENT, packAlign);
    fbo->Bind(GL_READ_FRAMEBUFFER, (GLuint)readFbo);
    fbo->Delete(1, &copyFbo);
    return glGetError() == 0; // GL_NO_ERROR
}

IMPLATFORM_API bool ImPlatform_SupportsCompute(void) { return ImPlatform_GL_LoadCompute(); }

IMPLATFORM_API ImTextureID ImPlatform_CreateStorageTexture(const void* pixel_data, const ImPlatform_TextureDesc* desc)
{
    if (!desc || !desc->width || !desc->height || !ImPlatform_GL_LoadCompute())
        return (ImTextureID)0;
    GLint internal_format; GLenum format, type; int channels;
    ImPlatform_GetOpenGLFormat(desc->format, &internal_format, &format, &type, &channels);
    GLint prev = 0;
    glGetIntegerv(GL_TEXTURE_BINDING_2D, &prev);
    GLuint tex = 0;
    glGenTextures(1, &tex);
    glBindTexture(GL_TEXTURE_2D, tex);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
#if defined(GL_UNPACK_ROW_LENGTH) && !defined(__EMSCRIPTEN__)
    glPixelStorei(GL_UNPACK_ROW_LENGTH, 0);
#endif
    // Start zeroed when no pixels are given, as on DX11 (a NULL upload leaves GL contents undefined).
    void* zeros = pixel_data ? NULL : calloc((size_t)desc->width * desc->height, 16); // 16 = largest texel
    glTexImage2D(GL_TEXTURE_2D, 0, internal_format, (GLsizei)desc->width, (GLsizei)desc->height, 0, format, type, pixel_data ? pixel_data : zeros);
    free(zeros);
    ImPlatform_GL_RecordTexture(tex, internal_format, (GLint)desc->width, (GLint)desc->height);
    glBindTexture(GL_TEXTURE_2D, (GLuint)prev);
    return (ImTextureID)(intptr_t)tex;
}

IMPLATFORM_API bool ImPlatform_DispatchCompute(ImPlatform_Shader compute_shader,
                                               const ImTextureID* inputs, unsigned int input_count,
                                               const ImTextureID* outputs, unsigned int output_count,
                                               const void* constants, unsigned int constants_size,
                                               unsigned int groups_x, unsigned int groups_y, unsigned int groups_z)
{
    ImPlatform_ShaderData_GL* cs = (ImPlatform_ShaderData_GL*)compute_shader;
    if (!cs || cs->stage != ImPlatform_ShaderStage_Compute || !ImPlatform_GL_LoadCompute()
        || input_count > 16 || output_count > 8
        || (input_count && !inputs) || (output_count && !outputs) || (constants_size && !constants))
        return false;
    if (!cs->compute_program)
    {
        GLuint prog = glCreateProgram();
        glAttachShader(prog, cs->shader_id);
        glLinkProgram(prog);
        GLint linked = 0;
        glGetProgramiv(prog, GL_LINK_STATUS, &linked);
        if (!linked)
        {
            char log[1024] = {};
            glGetProgramInfoLog(prog, sizeof(log), NULL, log);
            fprintf(stderr, "[ImPlatform] compute program link failed: %s\n", log);
            glDeleteProgram(prog);
            return false;
        }
        cs->compute_program = prog;
    }
    if (!g_ComputeSampler && glGenSamplers_Ptr)
    {
        // s0 = linear clamp, as on DX11
        glGenSamplers_Ptr(1, &g_ComputeSampler);
        glSamplerParameteri_Ptr(g_ComputeSampler, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
        glSamplerParameteri_Ptr(g_ComputeSampler, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
        glSamplerParameteri_Ptr(g_ComputeSampler, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
        glSamplerParameteri_Ptr(g_ComputeSampler, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
    }

    GLint prevProgram = 0, prevActive = 0;
    glGetIntegerv(GL_CURRENT_PROGRAM, &prevProgram);
    glGetIntegerv(GL_ACTIVE_TEXTURE, &prevActive);
    glUseProgram(cs->compute_program);
    for (unsigned int i = 0; i < input_count; i++)
    {
        glActiveTexture(GL_TEXTURE0 + i);
        glBindTexture(GL_TEXTURE_2D, (GLuint)(intptr_t)inputs[i]);
        if (g_ComputeSampler) glBindSampler_Ptr(i, g_ComputeSampler);
    }
    for (unsigned int i = 0; i < output_count; i++)
    {
        GLuint tex = (GLuint)(intptr_t)outputs[i];
        glBindImageTexture_Ptr(i, tex, 0, GL_FALSE, 0, 0x88BA /* GL_READ_WRITE */, (GLenum)ImPlatform_GL_TextureInternalFormat(tex, NULL, NULL));
    }
    if (constants_size)
    {
        if (!g_ComputeUBO) glGenBuffers(1, &g_ComputeUBO);
        glBindBuffer(GL_UNIFORM_BUFFER, g_ComputeUBO);
        glBufferData(GL_UNIFORM_BUFFER, (constants_size + 15) & ~15u, NULL, GL_STREAM_DRAW);
        glBufferSubData(GL_UNIFORM_BUFFER, 0, constants_size, constants);
        glBindBuffer(GL_UNIFORM_BUFFER, 0);
        glBindBufferBase_Ptr(GL_UNIFORM_BUFFER, 0, g_ComputeUBO);
    }
    glDispatchCompute_Ptr(groups_x, groups_y, groups_z);
    glMemoryBarrier_Ptr(0xFFFFFFFF); // GL_ALL_BARRIER_BITS: outputs visible to sampling, readback and drawing

    // Clear bindings so outputs can be drawn or read back
    for (unsigned int i = 0; i < output_count; i++)
        glBindImageTexture_Ptr(i, 0, 0, GL_FALSE, 0, 0x88BA, 0x8058 /* GL_RGBA8 */);
    for (unsigned int i = 0; i < input_count; i++)
    {
        glActiveTexture(GL_TEXTURE0 + i);
        glBindTexture(GL_TEXTURE_2D, 0);
        if (g_ComputeSampler) glBindSampler_Ptr(i, 0);
    }
    glActiveTexture((GLenum)prevActive);
    glUseProgram((GLuint)prevProgram);
    return true;
}

// A fence sync object (OpenGL 3.2) created after the dispatch: signaled once the GPU has executed everything before it.
typedef GLsync (APIENTRYP PFNIMPGLFENCESYNCPROC)(GLenum, GLbitfield);
typedef GLenum (APIENTRYP PFNIMPGLCLIENTWAITSYNCPROC)(GLsync, GLbitfield, GLuint64);
typedef void (APIENTRYP PFNIMPGLDELETESYNCPROC)(GLsync);
static PFNIMPGLFENCESYNCPROC      glFenceSync_Ptr      = NULL;
static PFNIMPGLCLIENTWAITSYNCPROC glClientWaitSync_Ptr = NULL;
static PFNIMPGLDELETESYNCPROC     glDeleteSync_Ptr     = NULL;

struct ImPlatform_ComputeDispatch_t
{
    GLsync sync;
};

IMPLATFORM_API ImPlatform_ComputeDispatch ImPlatform_DispatchComputeAsync(ImPlatform_Shader compute_shader,
                                               const ImTextureID* inputs, unsigned int input_count,
                                               const ImTextureID* outputs, unsigned int output_count,
                                               const void* constants, unsigned int constants_size,
                                               unsigned int groups_x, unsigned int groups_y, unsigned int groups_z)
{
    if (!glFenceSync_Ptr)
    {
        glFenceSync_Ptr      = (PFNIMPGLFENCESYNCPROC)imgl3wGetProcAddress("glFenceSync");
        glClientWaitSync_Ptr = (PFNIMPGLCLIENTWAITSYNCPROC)imgl3wGetProcAddress("glClientWaitSync");
        glDeleteSync_Ptr     = (PFNIMPGLDELETESYNCPROC)imgl3wGetProcAddress("glDeleteSync");
    }
    if (!glFenceSync_Ptr || !glClientWaitSync_Ptr || !glDeleteSync_Ptr
        || !ImPlatform_DispatchCompute(compute_shader, inputs, input_count, outputs, output_count, constants, constants_size,
                                       groups_x, groups_y, groups_z))
        return NULL;
    const GLsync sync = glFenceSync_Ptr(0x9117 /* GL_SYNC_GPU_COMMANDS_COMPLETE */, 0);
    if (!sync)
        return NULL;
    ImPlatform_ComputeDispatch_t* dispatch = new ImPlatform_ComputeDispatch_t();
    dispatch->sync = sync;
    return dispatch;
}

IMPLATFORM_API int ImPlatform_PollComputeDispatch(ImPlatform_ComputeDispatch dispatch)
{
    if (!dispatch)
        return -1;
    // No timeout: it only asks. GL_SYNC_FLUSH_COMMANDS_BIT flushes the commands, so polling alone makes the dispatch progress.
    const GLenum state = glClientWaitSync_Ptr(dispatch->sync, 0x00000001 /* GL_SYNC_FLUSH_COMMANDS_BIT */, 0);
    return state == 0x911A /* GL_ALREADY_SIGNALED */ || state == 0x911C /* GL_CONDITION_SATISFIED */ ? 1
         : state == 0x911B /* GL_TIMEOUT_EXPIRED */ ? 0 : -1;
}

IMPLATFORM_API void ImPlatform_ReleaseComputeDispatch(ImPlatform_ComputeDispatch dispatch)
{
    if (!dispatch)
        return;
    glDeleteSync_Ptr(dispatch->sync);
    delete dispatch;
}

IMPLATFORM_API void ImPlatform_DrawQuadNow(ImPlatform_ShaderProgram program, ImVec4 dst_rect, ImVec4 uv_rect)
{
    if (!program)
        return;
    if (!g_QuadVBO)
    {
        // Four ImDrawVert and their indices, uploaded through the array buffer binding (the element array binding is
        // part of the bound vertex array object, Dear ImGui's here)
        const unsigned short idx[6] = { 0, 1, 2, 0, 2, 3 };
        glGenBuffers(1, &g_QuadVBO);
        glGenBuffers(1, &g_QuadIBO);
        glBindBuffer(GL_ARRAY_BUFFER, g_QuadIBO);
        glBufferData(GL_ARRAY_BUFFER, sizeof(idx), idx, GL_STATIC_DRAW);
        glBindBuffer(GL_ARRAY_BUFFER, g_QuadVBO);
        glBufferData(GL_ARRAY_BUFFER, 4 * sizeof(ImDrawVert), NULL, GL_STREAM_DRAW);
    }

    // Program, its named uniforms and parameter block
    ImPlatform_BeginCustomShader_Render(program);

    // Projection for the current target in its pixels. Render textures are flipped so they
    // store top-down, like every other texture (see ImPlatform_CopyCurrentTarget).
    unsigned int tw = 0, th = 0;
    ImPlatform_GetCurrentTargetSize(&tw, &th);
    if (tw == 0 || th == 0)
        return;
    GLint fb = 0;
    glGetIntegerv(GL_FRAMEBUFFER_BINDING, &fb);
    const float T = fb ? (float)th : 0.0f, B = fb ? 0.0f : (float)th;
    ImPlatform_GL_SetProjectionBlock(0.0f, (float)tw, T, B);
    ImPlatform_ShaderProgramData_GL* program_data = (ImPlatform_ShaderProgramData_GL*)program;
    GLint proj_loc = glGetUniformLocation(program_data->program_id, "ProjMtx");
    if (proj_loc != -1)
    {
        const float R = (float)tw;
        const float ortho[4][4] = {
            { 2.0f / R, 0.0f,            0.0f, 0.0f },
            { 0.0f,     2.0f / (T - B),  0.0f, 0.0f },
            { 0.0f,     0.0f,           -1.0f, 0.0f },
            { -1.0f,    (T + B) / (B - T), 0.0f, 1.0f },
        };
        glUniformMatrix4fv(proj_loc, 1, GL_FALSE, &ortho[0][0]);
    }

    const ImU32 white = IM_COL32_WHITE;
    ImDrawVert v[4];
    v[0].pos = ImVec2(dst_rect.x, dst_rect.y); v[0].uv = ImVec2(uv_rect.x, uv_rect.y); v[0].col = white;
    v[1].pos = ImVec2(dst_rect.z, dst_rect.y); v[1].uv = ImVec2(uv_rect.z, uv_rect.y); v[1].col = white;
    v[2].pos = ImVec2(dst_rect.z, dst_rect.w); v[2].uv = ImVec2(uv_rect.z, uv_rect.w); v[2].col = white;
    v[3].pos = ImVec2(dst_rect.x, dst_rect.w); v[3].uv = ImVec2(uv_rect.x, uv_rect.w); v[3].col = white;
    GLuint vao = 0;     // Of this draw
    glGenVertexArrays(1, &vao);
    glBindVertexArray(vao);
    glBindBuffer(GL_ARRAY_BUFFER, g_QuadVBO);
    glBufferSubData(GL_ARRAY_BUFFER, 0, sizeof(v), v);
    glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, g_QuadIBO);
    ImPlatform_GL_PointAttributes(program_data);    // The program's own input locations, as for Dear ImGui's draws
    glDrawElements(GL_TRIANGLES, 6, GL_UNSIGNED_SHORT, (void*)0);
    glBindVertexArray(0);
    glDeleteVertexArrays(1, &vao);
}

IMPLATFORM_API bool ImPlatform_SupportsDepthDraw(void) { return ImPlatform_GL_Fbo() && ImPlatform_GL_Depth() && glBindBufferBase_Ptr; }

IMPLATFORM_API ImTextureID ImPlatform_CreateRenderTextureWithDepth(const ImPlatform_TextureDesc* desc)
{
    if (!ImPlatform_SupportsDepthDraw())
        return (ImTextureID)0;
    const ImTextureID tex = ImPlatform_CreateRenderTexture(desc);
    if (!tex)
        return (ImTextureID)0;
    const ImPlatform_DepthFns_GL* depth = ImPlatform_GL_Depth();
    GLuint rb = 0;
    depth->GenRenderbuffers(1, &rb);
    depth->BindRenderbuffer(IMP_GL_RENDERBUFFER, rb);
    depth->RenderbufferStorage(IMP_GL_RENDERBUFFER, GL_DEPTH_COMPONENT32F, (GLsizei)desc->width, (GLsizei)desc->height);
    depth->BindRenderbuffer(IMP_GL_RENDERBUFFER, 0);
    g_RTTrackingHead->depth = rb;       // The entry ImPlatform_CreateRenderTexture just added
    return tex;
}

// Texture i is bound to unit i: the units of a program's samplers past the first are those ImPlatform_SetShaderTexture
// gave their names.
IMPLATFORM_API bool ImPlatform_DrawMesh(const ImPlatform_DrawMeshDesc* desc)
{
    if (!desc || !desc->program || !desc->vertices || !desc->indices || desc->texture_count > 16
        || (desc->texture_count && !desc->textures) || g_TargetDepth <= 0 || !ImPlatform_SupportsDepthDraw())
        return false;
    const ImPlatform_ShaderProgramData_GL* prog = (const ImPlatform_ShaderProgramData_GL*)desc->program;
    ImPlatform_BufferData_GL* vb = (ImPlatform_BufferData_GL*)desc->vertices;
    ImPlatform_BufferData_GL* ib = (ImPlatform_BufferData_GL*)desc->indices;
    if (!prog->program_id || prog->pending[0] || !vb->vbo || !ib->ibo || desc->index_count > ib->ib_desc.index_count)
        return false;

    // b0 of each stage. A cbuffer both stages declare is one block here, which holds the vertex constants. Padded with
    // zeros by a float4 more: shader parts' block ends with the render pass mirror.
    static GLuint ubos[2] = {};
    const void* data[2] = { desc->vs_constants ? desc->vs_constants : desc->ps_constants, desc->ps_constants };
    const unsigned int sizes[2] = { desc->vs_constants ? desc->vs_constants_size : desc->ps_constants_size, desc->ps_constants_size };
    ImVector<char> padded;
    for (int i = 0; i < 2; i++)
    {
        if (!data[i] || !sizes[i])
            continue;
        padded.resize(0);
        padded.resize((int)((sizes[i] + 15u) & ~15u) + 16, 0);
        memcpy(padded.Data, data[i], sizes[i]);
        if (!ubos[i])
            glGenBuffers(1, &ubos[i]);
        glBindBuffer(GL_UNIFORM_BUFFER, ubos[i]);
        glBufferData(GL_UNIFORM_BUFFER, padded.Size, padded.Data, GL_STREAM_DRAW);
        glBindBufferBase_Ptr(GL_UNIFORM_BUFFER, i == 0 ? 0 : g_GL_FragmentB0, ubos[i]);
    }
    glBindBuffer(GL_UNIFORM_BUFFER, 0);

    const ImPlatform_DepthFns_GL* depth = ImPlatform_GL_Depth();
    GLint previous_program = 0;
    glGetIntegerv(GL_CURRENT_PROGRAM, &previous_program);
    const GLboolean blend_on = glIsEnabled(GL_BLEND), cull_on = glIsEnabled(GL_CULL_FACE), depth_on = glIsEnabled(GL_DEPTH_TEST),
                    scissor_on = glIsEnabled(GL_SCISSOR_TEST);

    glDisable(GL_SCISSOR_TEST);
    if (desc->depth_test || desc->depth_write)      // Nothing is written with the test off
        glEnable(GL_DEPTH_TEST);
    else
        glDisable(GL_DEPTH_TEST);
    depth->DepthFunc(desc->depth_test ? 0x0203 /*GL_LEQUAL*/ : 0x0207 /*GL_ALWAYS*/);
    depth->DepthMask(desc->depth_write ? GL_TRUE : GL_FALSE);
    if (desc->alpha_blend)
    {
        glEnable(GL_BLEND);
        glBlendEquation(GL_FUNC_ADD);
        glBlendFuncSeparate(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA, GL_ONE, GL_ONE_MINUS_SRC_ALPHA);
    }
    else
        glDisable(GL_BLEND);
    if (desc->cull_back)
        glEnable(GL_CULL_FACE);
    else
        glDisable(GL_CULL_FACE);
    depth->FrontFace(0x0900 /*GL_CW*/);     // The mirrored y turns counterclockwise triangles around

    glUseProgram(prog->program_id);
    const GLint mesh = glGetUniformLocation(prog->program_id, "imp_mesh");
    if (mesh != -1)
        glUniform1i(mesh, 1);
    for (unsigned int i = 0; i < desc->texture_count; i++)
    {
        const GLuint tex = (GLuint)(intptr_t)desc->textures[i];
        glActiveTexture(GL_TEXTURE0 + i);
        glBindTexture(g_GL_Textures3D.contains(tex) ? IMP_GL_TEXTURE_3D : GL_TEXTURE_2D, tex);
        if (glBindSampler_Ptr)
            glBindSampler_Ptr(i, g_Samplers[1][0]);
    }

    ImPlatform_BufferData_GL* const bound[2] = { g_BoundVertexBuffer, g_BoundIndexBuffer };
    ImPlatform_BindBuffers(desc->vertices, desc->indices);
    if (desc->index_count)
        ImPlatform_DrawIndexed(0, desc->index_count, 0);
    g_BoundVertexBuffer = bound[0];
    g_BoundIndexBuffer = bound[1];

    for (unsigned int i = 0; i < desc->texture_count; i++)
    {
        glActiveTexture(GL_TEXTURE0 + i);
        glBindTexture(GL_TEXTURE_2D, 0);
        if (glBindSampler_Ptr)
            glBindSampler_Ptr(i, 0);
    }
    glActiveTexture(GL_TEXTURE0);
    if (mesh != -1)
        glUniform1i(mesh, 0);
    glUseProgram((GLuint)previous_program);
    depth->FrontFace(0x0901 /*GL_CCW*/);
    depth->DepthMask(GL_TRUE);
    if (blend_on) glEnable(GL_BLEND); else glDisable(GL_BLEND);
    if (cull_on) glEnable(GL_CULL_FACE); else glDisable(GL_CULL_FACE);
    if (depth_on) glEnable(GL_DEPTH_TEST); else glDisable(GL_DEPTH_TEST);
    if (scissor_on) glEnable(GL_SCISSOR_TEST); else glDisable(GL_SCISSOR_TEST);
    return true;
}

// One buffer, re-specified per push: callers may pop before drawing (as on D3D11, where the bound
// buffer stays alive), and deleting a GL buffer would unbind it. Re-specifying orphans the old
// storage, so draws already issued keep their data.
static GLuint g_PushConstantsUBO = 0;

IMPLATFORM_API void* ImPlatform_PushShaderConstants(const void* data, unsigned int size)
{
    if (!data || size == 0 || !glBindBufferBase_Ptr)
        return nullptr;
    if (!g_PushConstantsUBO)
        glGenBuffers(1, &g_PushConstantsUBO);
    glBindBuffer(GL_UNIFORM_BUFFER, g_PushConstantsUBO);
    glBufferData(GL_UNIFORM_BUFFER, (size + 15) & ~15u, NULL, GL_STREAM_DRAW);
    glBufferSubData(GL_UNIFORM_BUFFER, 0, size, data);
    glBindBuffer(GL_UNIFORM_BUFFER, 0);
    glBindBufferBase_Ptr(GL_UNIFORM_BUFFER, 1, g_PushConstantsUBO);
    return (void*)(intptr_t)g_PushConstantsUBO;
}

IMPLATFORM_API void ImPlatform_PopShaderConstants(void* handle)
{
    (void)handle; // the buffer is reused by the next push
}

// ============================================================================
// Sampler Override API - OpenGL3
// ============================================================================

IMPLATFORM_API void ImPlatform_PushSamplerEx(ImDrawList* draw, ImPlatform_TextureFilter filter, ImPlatform_TextureWrap wrap)
{
    uintptr_t encoded = (uintptr_t)(((int)filter << 8) | (int)wrap);
    ImDrawList* list = draw ? draw : ImGui::GetWindowDrawList();
    ImPlatform_ScopePush(list, ((int)filter << 8) | (int)wrap);
    list->AddCallback(
        [](const ImDrawList*, const ImDrawCmd* cmd) {
            if (!glBindSampler_Ptr || !glGenSamplers_Ptr) return;
            // Save current binding onto the stack
            if (g_SamplerDepth < 8)
            {
                GLint cur = 0;
                glGetIntegerv(0x8919 /*GL_SAMPLER_BINDING*/, &cur);
                g_SamplerStack[g_SamplerDepth++] = (GLuint)cur;
            }
            int enc = (int)(uintptr_t)cmd->UserCallbackData;
            int f = (enc >> 8) & 0xFF;
            int w = enc & 0xFF;
            if (f < 2 && w < 3 && g_Samplers[f][w])
                glBindSampler_Ptr(0, g_Samplers[f][w]);
        }, (void*)encoded);
}

IMPLATFORM_API void ImPlatform_PopSamplerEx(ImDrawList* draw)
{
    ImDrawList* list = draw ? draw : ImGui::GetWindowDrawList();
    ImPlatform_ScopePop(list, true);
    list->AddCallback(
        [](const ImDrawList*, const ImDrawCmd*) {
            if (!glBindSampler_Ptr || g_SamplerDepth <= 0) return;
            glBindSampler_Ptr(0, g_SamplerStack[--g_SamplerDepth]);
        }, nullptr);
}

#endif // IM_GFX_OPENGL3
