// dear imgui: Graphics API Abstraction - DirectX 10 Backend
// This handles D3D10 device creation, rendering, and presentation

#include "ImPlatform_Internal.h"

#ifdef IM_GFX_DIRECTX10

#include "../imgui/backends/imgui_impl_dx10.h"
#include <d3dcompiler.h>
#include <stdio.h>
#include <string.h>
#include <stdint.h>

// Global state
static ImPlatform_GfxData_DX10 g_GfxData = { 0 };
unsigned int g_ImPlatform_BackbufferW = 0;
unsigned int g_ImPlatform_BackbufferH = 0;

// Render texture tracking (SRV ↔ RTV pairs)
struct ImPlatform_RTTracking_DX10 {
    ID3D10ShaderResourceView*  pSRV;
    ID3D10RenderTargetView*    pRTV;
    ID3D10DepthStencilView*    pDSV;    // Optional (ImPlatform_CreateRenderTextureWithDepth).
    unsigned int               width, height;
    ImPlatform_RTTracking_DX10* next;
};
static ImPlatform_RTTracking_DX10* g_RTTrackingHead = NULL;

// Saved render target for Begin/EndRenderToTexture
static bool                    g_TargetSaved   = false;
static ID3D10RenderTargetView* g_SavedRTV      = NULL;      // Null when none was bound (before the first frame)
static D3D10_VIEWPORT          g_SavedViewport  = {};
static RECT                    g_SavedScissor   = {};
static UINT                    g_SavedScissorCount = 0;

// Sampler table: [filter][wrap]  filter: 0=Nearest,1=Linear  wrap: 0=Clamp,1=Repeat,2=Mirror
static ID3D10SamplerState* g_Samplers[2][3]  = {};
static ID3D10SamplerState* g_SamplerStack[8] = {};
static int                 g_SamplerDepth    = 0;

// Helper functions
static void CreateRenderTarget()
{
    ID3D10Texture2D* pBackBuffer = NULL;
    g_GfxData.pSwapChain->GetBuffer(0, __uuidof(ID3D10Texture2D), (void**)&pBackBuffer);
    if (pBackBuffer)
    {
        g_GfxData.pDevice->CreateRenderTargetView(pBackBuffer, NULL, &g_GfxData.pRenderTargetView);

        // Update stored backbuffer size
        D3D10_TEXTURE2D_DESC bbDesc;
        pBackBuffer->GetDesc(&bbDesc);
        g_ImPlatform_BackbufferW = bbDesc.Width;
        g_ImPlatform_BackbufferH = bbDesc.Height;

        pBackBuffer->Release();
    }
}

static void CleanupRenderTarget()
{
    if (g_GfxData.pRenderTargetView)
    {
        g_GfxData.pRenderTargetView->Release();
        g_GfxData.pRenderTargetView = NULL;
    }
}

// Internal API - Create DX10 device
bool ImPlatform_Gfx_CreateDevice_DX10(HWND hWnd, ImPlatform_GfxData_DX10* pData)
{
    // Setup swap chain
    DXGI_SWAP_CHAIN_DESC sd;
    ZeroMemory(&sd, sizeof(sd));
    sd.BufferCount = 2;
    sd.BufferDesc.Width = 0;
    sd.BufferDesc.Height = 0;
    sd.BufferDesc.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
    sd.BufferDesc.RefreshRate.Numerator = 60;
    sd.BufferDesc.RefreshRate.Denominator = 1;
    sd.Flags = DXGI_SWAP_CHAIN_FLAG_ALLOW_MODE_SWITCH;
    sd.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT;
    sd.OutputWindow = hWnd;
    sd.SampleDesc.Count = 1;
    sd.SampleDesc.Quality = 0;
    sd.Windowed = TRUE;
    sd.SwapEffect = DXGI_SWAP_EFFECT_DISCARD;

    UINT createDeviceFlags = 0;
    //createDeviceFlags |= D3D10_CREATE_DEVICE_DEBUG;

    HRESULT res = D3D10CreateDeviceAndSwapChain(
        NULL,
        D3D10_DRIVER_TYPE_HARDWARE,
        NULL,
        createDeviceFlags,
        D3D10_SDK_VERSION,
        &sd,
        &pData->pSwapChain,
        &pData->pDevice);

    // Try high-performance WARP software driver if hardware is not available
    if (res == DXGI_ERROR_UNSUPPORTED)
        res = D3D10CreateDeviceAndSwapChain(
            NULL,
            D3D10_DRIVER_TYPE_WARP,
            NULL,
            createDeviceFlags,
            D3D10_SDK_VERSION,
            &sd,
            &pData->pSwapChain,
            &pData->pDevice);

    if (res != S_OK)
        return false;

    // Disable DXGI's default Alt+Enter fullscreen behavior.
    // - It does not work properly with multiple viewports.
    // - This must be done for all windows associated to the device. The DX10 backend does this automatically for secondary viewports that it creates.
    IDXGIFactory* pSwapChainFactory;
    if (SUCCEEDED(pData->pSwapChain->GetParent(IID_PPV_ARGS(&pSwapChainFactory))))
    {
        pSwapChainFactory->MakeWindowAssociation(hWnd, DXGI_MWA_NO_ALT_ENTER);
        pSwapChainFactory->Release();
    }

    pData->bSwapChainOccluded = false;
    pData->uResizeWidth = 0;
    pData->uResizeHeight = 0;

    CreateRenderTarget();
    return true;
}

// Internal API - Cleanup DX10 device
void ImPlatform_Gfx_CleanupDevice_DX10(ImPlatform_GfxData_DX10* pData)
{
    CleanupRenderTarget();

    if (pData->pSwapChain)
    {
        pData->pSwapChain->Release();
        pData->pSwapChain = NULL;
    }
    if (pData->pDevice)
    {
        pData->pDevice->Release();
        pData->pDevice = NULL;
    }
}

// Internal API - Resize handling
void ImPlatform_Gfx_OnResize_DX10(ImPlatform_GfxData_DX10* pData, unsigned int uWidth, unsigned int uHeight)
{
    pData->uResizeWidth = uWidth;
    pData->uResizeHeight = uHeight;
}

// Internal API - Get DX10 gfx data
ImPlatform_GfxData_DX10* ImPlatform_Gfx_GetData_DX10(void)
{
    return &g_GfxData;
}

// ImPlatform API - InitGfxAPI
IMPLATFORM_API bool ImPlatform_InitGfxAPI(void)
{
#ifdef _WIN32
    HWND hWnd = ImPlatform_App_GetHWND();
    if (!ImPlatform_Gfx_CreateDevice_DX10(hWnd, &g_GfxData))
    {
        ImPlatform_Gfx_CleanupDevice_DX10(&g_GfxData);
        return false;
    }
    return true;
#else
    return false;
#endif
}

// ImPlatform API - InitGfx
IMPLATFORM_API bool ImPlatform_InitGfx(void)
{
    if (!ImGui_ImplDX10_Init(g_GfxData.pDevice))
        return false;

    static const D3D10_FILTER kFilters[2] = { D3D10_FILTER_MIN_MAG_MIP_POINT, D3D10_FILTER_MIN_MAG_MIP_LINEAR };
    static const D3D10_TEXTURE_ADDRESS_MODE kAddr[3] = { D3D10_TEXTURE_ADDRESS_CLAMP, D3D10_TEXTURE_ADDRESS_WRAP, D3D10_TEXTURE_ADDRESS_MIRROR };
    for (int f = 0; f < 2; ++f)
    for (int w = 0; w < 3; ++w)
    {
        D3D10_SAMPLER_DESC sd = {};
        sd.Filter         = kFilters[f];
        sd.AddressU       = kAddr[w];
        sd.AddressV       = kAddr[w];
        sd.AddressW       = D3D10_TEXTURE_ADDRESS_CLAMP;
        sd.ComparisonFunc = D3D10_COMPARISON_NEVER;
        sd.MaxLOD         = D3D10_FLOAT32_MAX;
        g_GfxData.pDevice->CreateSamplerState(&sd, &g_Samplers[f][w]);
    }

    return true;
}

// ImPlatform API - GfxCheck
IMPLATFORM_API bool ImPlatform_GfxCheck(void)
{
    // Handle window being minimized or screen locked
    if (g_GfxData.bSwapChainOccluded && g_GfxData.pSwapChain->Present(0, DXGI_PRESENT_TEST) == DXGI_STATUS_OCCLUDED)
    {
        Sleep(10);
        return false;
    }
    g_GfxData.bSwapChainOccluded = false;

    // Handle window resize
    if (g_GfxData.uResizeWidth != 0 && g_GfxData.uResizeHeight != 0)
    {
        CleanupRenderTarget();
        g_GfxData.pSwapChain->ResizeBuffers(0, g_GfxData.uResizeWidth, g_GfxData.uResizeHeight, DXGI_FORMAT_UNKNOWN, 0);
        g_GfxData.uResizeWidth = g_GfxData.uResizeHeight = 0;
        CreateRenderTarget();
    }

    return true;
}

// ImPlatform API - GfxAPINewFrame
IMPLATFORM_API void ImPlatform_GfxAPINewFrame(void)
{
    ImGui_ImplDX10_NewFrame();
}

// ImPlatform API - GfxAPIClear
IMPLATFORM_API bool ImPlatform_GfxAPIClear(ImVec4 const vClearColor)
{
    const float clear_color_with_alpha[4] = {
        vClearColor.x * vClearColor.w,
        vClearColor.y * vClearColor.w,
        vClearColor.z * vClearColor.w,
        vClearColor.w
    };

    g_GfxData.pDevice->OMSetRenderTargets(1, &g_GfxData.pRenderTargetView, NULL);
    g_GfxData.pDevice->ClearRenderTargetView(g_GfxData.pRenderTargetView, clear_color_with_alpha);
    return true;
}

// ImPlatform API - GfxAPIRender
// Render pass queued by ImPlatform_QueueRenderPass(), run at the start of ImPlatform_GfxAPIRender()
static ImTextureID g_PassTarget = NULL;
static ImDrawData* g_PassDrawData = NULL;
static bool        g_PassClear = false;

static ImPlatform_RTTracking_DX10* ImPlatform_FindRT_DX10(ImTextureID texture)
{
    ImPlatform_RTTracking_DX10* entry = g_RTTrackingHead;
    while (entry && entry->pSRV != (ID3D10ShaderResourceView*)texture)
        entry = entry->next;
    return entry;
}

IMPLATFORM_API ImPlatform_PixelFormat ImPlatform_GetRenderPassFormat(void) { return ImPlatform_PixelFormat_RGBA8; }

IMPLATFORM_API bool ImPlatform_QueueRenderPass(ImTextureID target, ImDrawData* draw_data, bool clear)
{
    if (!ImPlatform_FindRT_DX10(target) || !draw_data)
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
    ImPlatform_RTTracking_DX10* entry = ImPlatform_FindRT_DX10(g_PassTarget);
    if (!draw_data)
        return;
    ImVector<ImVec4> clear_rects;
    ImPlatform_TakePassClearRects(entry ? entry->width : 0, entry ? entry->height : 0, &clear_rects);
    if (!entry)     // Destroyed since it was queued.
        return;
    ID3D10Device* dev = g_GfxData.pDevice;
    ID3D10ShaderResourceView* nullSRV = NULL;
    dev->PSSetShaderResources(0, 1, &nullSRV);      // Not bound as an input while it is the target.
    dev->OMSetRenderTargets(1, &entry->pRTV, NULL);
    if (g_PassClear)
    {
        const float transparent[4] = { 0, 0, 0, 0 };
        dev->ClearRenderTargetView(entry->pRTV, transparent);
    }
    if (clear_rects.Size)       // Zeros copied in tiles: ClearRenderTargetView clears the whole view.
    {
        ID3D10Resource* resource = NULL;
        entry->pRTV->GetResource(&resource);
        const UINT tile = IMPLATFORM_PASS_CLEAR_TILE;
        for (const ImVec4& r : clear_rects)
            for (UINT y = (UINT)r.y; y < (UINT)r.w; y += tile)
                for (UINT x = (UINT)r.x; x < (UINT)r.z; x += tile)
                {
                    const D3D10_BOX box = { x, y, 0, x + tile < (UINT)r.z ? x + tile : (UINT)r.z, y + tile < (UINT)r.w ? y + tile : (UINT)r.w, 1 };
                    dev->UpdateSubresource(resource, 0, &box, ImPlatform_PassClearZeros(), tile * 4, 0);
                }
        if (resource)
            resource->Release();
    }
    if (draw_data->Textures == NULL)
        draw_data->Textures = &ImGui::GetPlatformIO().Textures;     // The frame's texture updates, before they are drawn.
    ImPlatform_RenderPassLists(draw_data, [](ImDrawData* d) { ImGui_ImplDX10_RenderDrawData(d); });     // Viewport and projection from the draw data.
    dev->OMSetRenderTargets(1, &g_GfxData.pRenderTargetView, NULL);
}

static ID3D10BlendState* g_PremultipliedBlend = NULL;
static ID3D10BlendState* g_BlendStack[8] = {};
static int               g_BlendDepth = 0;

IMPLATFORM_API void ImPlatform_PushPremultipliedAlpha(ImDrawList* draw)
{
    if (!g_PremultipliedBlend && g_GfxData.pDevice)
    {
        D3D10_BLEND_DESC desc = {};
        desc.BlendEnable[0] = TRUE;
        desc.SrcBlend = D3D10_BLEND_ONE;
        desc.DestBlend = D3D10_BLEND_INV_SRC_ALPHA;
        desc.BlendOp = D3D10_BLEND_OP_ADD;
        desc.SrcBlendAlpha = D3D10_BLEND_ONE;
        desc.DestBlendAlpha = D3D10_BLEND_INV_SRC_ALPHA;
        desc.BlendOpAlpha = D3D10_BLEND_OP_ADD;
        desc.RenderTargetWriteMask[0] = D3D10_COLOR_WRITE_ENABLE_ALL;
        g_GfxData.pDevice->CreateBlendState(&desc, &g_PremultipliedBlend);
    }
    ImDrawList* list = draw ? draw : ImGui::GetWindowDrawList();
    ImPlatform_ScopePush(list, -1);
    list->AddCallback([](const ImDrawList*, const ImDrawCmd*)
    {
        ID3D10BlendState* old = NULL;
        FLOAT factor[4];
        UINT mask;
        g_GfxData.pDevice->OMGetBlendState(&old, factor, &mask);      // Adds a reference.
        if (g_BlendDepth < IM_COUNTOF(g_BlendStack))
            g_BlendStack[g_BlendDepth++] = old;
        else if (old)
            old->Release();
        const float zero[4] = { 0, 0, 0, 0 };
        g_GfxData.pDevice->OMSetBlendState(g_PremultipliedBlend, zero, 0xffffffff);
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
        ID3D10BlendState* saved = g_BlendStack[--g_BlendDepth];
        const float zero[4] = { 0, 0, 0, 0 };
        g_GfxData.pDevice->OMSetBlendState(saved, zero, 0xffffffff);
        if (saved)
            saved->Release();
    }, NULL);
}

IMPLATFORM_API bool ImPlatform_GfxAPIRender(ImVec4 const vClearColor)
{
    (void)vClearColor; // Not used for DX10
    ImPlatform_RunRenderPass();
    ImGui_ImplDX10_RenderDrawData(ImGui::GetDrawData());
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
static bool g_VSync = true;
IMPLATFORM_API bool ImPlatform_SetVSync(bool vsync) { g_VSync = vsync; return true; }

IMPLATFORM_API bool ImPlatform_GfxAPISwapBuffer(void)
{
    HRESULT hr = g_GfxData.pSwapChain->Present(g_VSync ? 1 : 0, 0);
    g_GfxData.bSwapChainOccluded = (hr == DXGI_STATUS_OCCLUDED);
    return true;
}

// ImPlatform API - ShutdownGfxAPI
static void ImPlatform_DX10_ReleaseStreamBuffers();
IMPLATFORM_API void ImPlatform_ShutdownGfxAPI(void)
{
    ImPlatform_DX10_ReleaseStreamBuffers();
}

// ImPlatform API - ShutdownWindow
IMPLATFORM_API void ImPlatform_ShutdownWindow(void)
{
    for (int f = 0; f < 2; ++f)
        for (int w = 0; w < 3; ++w)
            if (g_Samplers[f][w]) { g_Samplers[f][w]->Release(); g_Samplers[f][w] = nullptr; }
    ImGui_ImplDX10_Shutdown();
    ImPlatform_Gfx_CleanupDevice_DX10(&g_GfxData);
}

// ============================================================================
// Texture Creation API - DirectX 10 Implementation
// ============================================================================

// Helper to get D3D10 format from ImPlatform format (same as DX11)
static DXGI_FORMAT ImPlatform_GetD3D10Format(ImPlatform_PixelFormat format, int* out_bytes_per_pixel)
{
    switch (format)
    {
    case ImPlatform_PixelFormat_R8:
        *out_bytes_per_pixel = 1;
        return DXGI_FORMAT_R8_UNORM;
    case ImPlatform_PixelFormat_RG8:
        *out_bytes_per_pixel = 2;
        return DXGI_FORMAT_R8G8_UNORM;
    case ImPlatform_PixelFormat_RGB8:
        *out_bytes_per_pixel = 4;
        return DXGI_FORMAT_R8G8B8A8_UNORM;
    case ImPlatform_PixelFormat_RGBA8:
        *out_bytes_per_pixel = 4;
        return DXGI_FORMAT_R8G8B8A8_UNORM;
    case ImPlatform_PixelFormat_R16:
        *out_bytes_per_pixel = 2;
        return DXGI_FORMAT_R16_UNORM;
    case ImPlatform_PixelFormat_RG16:
        *out_bytes_per_pixel = 4;
        return DXGI_FORMAT_R16G16_UNORM;
    case ImPlatform_PixelFormat_RGBA16:
        *out_bytes_per_pixel = 8;
        return DXGI_FORMAT_R16G16B16A16_UNORM;
    case ImPlatform_PixelFormat_R32F:
        *out_bytes_per_pixel = 4;
        return DXGI_FORMAT_R32_FLOAT;
    case ImPlatform_PixelFormat_RG32F:
        *out_bytes_per_pixel = 8;
        return DXGI_FORMAT_R32G32_FLOAT;
    case ImPlatform_PixelFormat_RGBA32F:
        *out_bytes_per_pixel = 16;
        return DXGI_FORMAT_R32G32B32A32_FLOAT;
#if IMPLATFORM_GFX_SUPPORT_BGRA_FORMATS
    case ImPlatform_PixelFormat_BGRA8:
        *out_bytes_per_pixel = 4;
        return DXGI_FORMAT_B8G8R8A8_UNORM;
#endif
#if IMPLATFORM_GFX_SUPPORT_HALF_FLOAT_FORMATS
    case ImPlatform_PixelFormat_R16F:
        *out_bytes_per_pixel = 2;
        return DXGI_FORMAT_R16_FLOAT;
    case ImPlatform_PixelFormat_RG16F:
        *out_bytes_per_pixel = 4;
        return DXGI_FORMAT_R16G16_FLOAT;
    case ImPlatform_PixelFormat_RGBA16F:
        *out_bytes_per_pixel = 8;
        return DXGI_FORMAT_R16G16B16A16_FLOAT;
#endif
#if IMPLATFORM_GFX_SUPPORT_RGB_EXTENDED
    case ImPlatform_PixelFormat_RGB16:
        // No DXGI 3-channel 16-bit unorm — expand to RGBA16
        *out_bytes_per_pixel = 8;
        return DXGI_FORMAT_R16G16B16A16_UNORM;
    case ImPlatform_PixelFormat_RGB16F:
        // No DXGI 3-channel 16F — expand to RGBA16F
        *out_bytes_per_pixel = 8;
        return DXGI_FORMAT_R16G16B16A16_FLOAT;
    case ImPlatform_PixelFormat_RGB32F:
        *out_bytes_per_pixel = 12;
        return DXGI_FORMAT_R32G32B32_FLOAT;
#endif
#if IMPLATFORM_GFX_SUPPORT_SRGB_FORMATS
    case ImPlatform_PixelFormat_RGB8_SRGB:
        // No DXGI 3-channel sRGB — expand to RGBA8_SRGB
        *out_bytes_per_pixel = 4;
        return DXGI_FORMAT_R8G8B8A8_UNORM_SRGB;
    case ImPlatform_PixelFormat_RGBA8_SRGB:
        *out_bytes_per_pixel = 4;
        return DXGI_FORMAT_R8G8B8A8_UNORM_SRGB;
#endif
#if IMPLATFORM_GFX_SUPPORT_PACKED_FORMATS
    case ImPlatform_PixelFormat_RGB10A2:
        *out_bytes_per_pixel = 4;
        return DXGI_FORMAT_R10G10B10A2_UNORM;
#endif
#if IMPLATFORM_GFX_SUPPORT_DEPTH_FORMATS
    case ImPlatform_PixelFormat_D16:
        *out_bytes_per_pixel = 2;
        return DXGI_FORMAT_D16_UNORM;
    case ImPlatform_PixelFormat_D32F:
        *out_bytes_per_pixel = 4;
        return DXGI_FORMAT_D32_FLOAT;
    case ImPlatform_PixelFormat_D24S8:
        *out_bytes_per_pixel = 4;
        return DXGI_FORMAT_D24_UNORM_S8_UINT;
    case ImPlatform_PixelFormat_D32FS8:
        *out_bytes_per_pixel = 8;
        return DXGI_FORMAT_D32_FLOAT_S8X24_UINT;
#endif
#if IMPLATFORM_GFX_SUPPORT_INTEGER_FORMATS
    case ImPlatform_PixelFormat_R8UI:
        *out_bytes_per_pixel = 1;
        return DXGI_FORMAT_R8_UINT;
    case ImPlatform_PixelFormat_R8I:
        *out_bytes_per_pixel = 1;
        return DXGI_FORMAT_R8_SINT;
    case ImPlatform_PixelFormat_R16UI:
        *out_bytes_per_pixel = 2;
        return DXGI_FORMAT_R16_UINT;
    case ImPlatform_PixelFormat_R16I:
        *out_bytes_per_pixel = 2;
        return DXGI_FORMAT_R16_SINT;
    case ImPlatform_PixelFormat_R32UI:
        *out_bytes_per_pixel = 4;
        return DXGI_FORMAT_R32_UINT;
    case ImPlatform_PixelFormat_R32I:
        *out_bytes_per_pixel = 4;
        return DXGI_FORMAT_R32_SINT;
#endif
    default:
        *out_bytes_per_pixel = 4;
        return DXGI_FORMAT_R8G8B8A8_UNORM;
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
IMPLATFORM_API bool ImPlatform_SupportsTexture3D(void) { return true; }
// A shader resource view like the 2D textures: SetShaderTexture and DestroyTexture take either.
IMPLATFORM_API ImTextureID ImPlatform_CreateTexture3D(const void* voxel_data, const ImPlatform_TextureDesc3D* desc)
{
    if (!desc || !voxel_data || !g_GfxData.pDevice)
        return NULL;
    int bytes_per_pixel = 0;
    DXGI_FORMAT format = ImPlatform_GetD3D10Format(desc->format, &bytes_per_pixel);
    D3D10_TEXTURE3D_DESC td;
    ZeroMemory(&td, sizeof(td));
    td.Width = desc->width;
    td.Height = desc->height;
    td.Depth = desc->depth;
    td.MipLevels = 1;
    td.Format = format;
    td.Usage = D3D10_USAGE_DEFAULT;
    td.BindFlags = D3D10_BIND_SHADER_RESOURCE;
    D3D10_SUBRESOURCE_DATA sub;
    sub.pSysMem = voxel_data;
    sub.SysMemPitch = desc->width * bytes_per_pixel;
    sub.SysMemSlicePitch = desc->width * desc->height * bytes_per_pixel;
    ID3D10Texture3D* pTex = NULL;
    if (FAILED(g_GfxData.pDevice->CreateTexture3D(&td, &sub, &pTex)) || !pTex)
        return NULL;
    D3D10_SHADER_RESOURCE_VIEW_DESC sv;
    ZeroMemory(&sv, sizeof(sv));
    sv.Format = format;
    sv.ViewDimension = D3D10_SRV_DIMENSION_TEXTURE3D;
    sv.Texture3D.MipLevels = 1;
    ID3D10ShaderResourceView* pSRV = NULL;
    HRESULT hr = g_GfxData.pDevice->CreateShaderResourceView(pTex, &sv, &pSRV);
    pTex->Release();
    return SUCCEEDED(hr) ? (ImTextureID)pSRV : NULL;
}

IMPLATFORM_API ImTextureID ImPlatform_CreateTexture(const void* pixel_data, const ImPlatform_TextureDesc* desc)
{
    if (!desc || !pixel_data || !g_GfxData.pDevice)
        return NULL;

    int bytes_per_pixel;
    DXGI_FORMAT format = ImPlatform_GetD3D10Format(desc->format, &bytes_per_pixel);

    // Create texture
    D3D10_TEXTURE2D_DESC tex_desc;
    ZeroMemory(&tex_desc, sizeof(tex_desc));
    tex_desc.Width = desc->width;
    tex_desc.Height = desc->height;
    tex_desc.MipLevels = 1;
    tex_desc.ArraySize = 1;
    tex_desc.Format = format;
    tex_desc.SampleDesc.Count = 1;
    tex_desc.Usage = D3D10_USAGE_DEFAULT;
    tex_desc.BindFlags = D3D10_BIND_SHADER_RESOURCE;
    tex_desc.CPUAccessFlags = 0;

    D3D10_SUBRESOURCE_DATA subResource;
    subResource.pSysMem = pixel_data;
    subResource.SysMemPitch = desc->width * bytes_per_pixel;
    subResource.SysMemSlicePitch = 0;

    ID3D10Texture2D* pTexture = NULL;
    HRESULT hr = g_GfxData.pDevice->CreateTexture2D(&tex_desc, &subResource, &pTexture);
    if (FAILED(hr) || !pTexture)
        return NULL;

    // Create shader resource view
    D3D10_SHADER_RESOURCE_VIEW_DESC srv_desc;
    ZeroMemory(&srv_desc, sizeof(srv_desc));
    srv_desc.Format = format;
    srv_desc.ViewDimension = D3D10_SRV_DIMENSION_TEXTURE2D;
    srv_desc.Texture2D.MipLevels = tex_desc.MipLevels;
    srv_desc.Texture2D.MostDetailedMip = 0;

    ID3D10ShaderResourceView* pSRV = NULL;
    hr = g_GfxData.pDevice->CreateShaderResourceView(pTexture, &srv_desc, &pSRV);
    pTexture->Release();

    if (FAILED(hr) || !pSRV)
        return NULL;

    return (ImTextureID)pSRV;
}

IMPLATFORM_API bool ImPlatform_UpdateTexture(ImTextureID texture_id, const void* pixel_data,
                                              unsigned int x, unsigned int y,
                                              unsigned int width, unsigned int height)
{
    if (!texture_id || !pixel_data || !g_GfxData.pDevice)
        return false;

    ID3D10ShaderResourceView* pSRV = (ID3D10ShaderResourceView*)texture_id;

    // Get the underlying texture
    ID3D10Resource* pResource = NULL;
    pSRV->GetResource(&pResource);
    if (!pResource)
        return false;

    ID3D10Texture2D* pTexture = NULL;
    HRESULT hr = pResource->QueryInterface(__uuidof(ID3D10Texture2D), (void**)&pTexture);
    pResource->Release();

    if (FAILED(hr) || !pTexture)
        return false;

    // Get texture description to determine format
    D3D10_TEXTURE2D_DESC desc;
    pTexture->GetDesc(&desc);

    // Calculate bytes per pixel from format
    int bytes_per_pixel = 4;
    switch (desc.Format)
    {
    case DXGI_FORMAT_R8_UNORM: bytes_per_pixel = 1; break;
    case DXGI_FORMAT_R8G8_UNORM: bytes_per_pixel = 2; break;
    case DXGI_FORMAT_R8G8B8A8_UNORM: bytes_per_pixel = 4; break;
    case DXGI_FORMAT_R16_UNORM: bytes_per_pixel = 2; break;
    case DXGI_FORMAT_R16G16_UNORM: bytes_per_pixel = 4; break;
    case DXGI_FORMAT_R16G16B16A16_UNORM: bytes_per_pixel = 8; break;
    case DXGI_FORMAT_R32_FLOAT: bytes_per_pixel = 4; break;
    case DXGI_FORMAT_R32G32_FLOAT: bytes_per_pixel = 8; break;
    case DXGI_FORMAT_R32G32B32A32_FLOAT: bytes_per_pixel = 16; break;
    }

    // Update texture sub-region
    D3D10_BOX box;
    box.left = x;
    box.right = x + width;
    box.top = y;
    box.bottom = y + height;
    box.front = 0;
    box.back = 1;

    g_GfxData.pDevice->UpdateSubresource(pTexture, 0, &box, pixel_data, width * bytes_per_pixel, 0);

    pTexture->Release();
    return true;
}

IMPLATFORM_API ImTextureID ImPlatform_CreateRenderTexture(const ImPlatform_TextureDesc* desc)
{
    if (!desc || !g_GfxData.pDevice)
        return NULL;

    int bytes_per_pixel;
    DXGI_FORMAT format = ImPlatform_GetD3D10Format(desc->format, &bytes_per_pixel);

    D3D10_TEXTURE2D_DESC tex_desc = {};
    tex_desc.Width            = desc->width;
    tex_desc.Height           = desc->height;
    tex_desc.MipLevels        = 1;
    tex_desc.ArraySize        = 1;
    tex_desc.Format           = format;
    tex_desc.SampleDesc.Count = 1;
    tex_desc.Usage            = D3D10_USAGE_DEFAULT;
    tex_desc.BindFlags        = D3D10_BIND_SHADER_RESOURCE | D3D10_BIND_RENDER_TARGET;

    ID3D10Texture2D* pTexture = NULL;
    HRESULT hr = g_GfxData.pDevice->CreateTexture2D(&tex_desc, NULL, &pTexture);
    if (FAILED(hr) || !pTexture)
        return NULL;

    D3D10_SHADER_RESOURCE_VIEW_DESC srv_desc = {};
    srv_desc.Format                    = format;
    srv_desc.ViewDimension             = D3D10_SRV_DIMENSION_TEXTURE2D;
    srv_desc.Texture2D.MipLevels       = 1;
    srv_desc.Texture2D.MostDetailedMip = 0;

    ID3D10ShaderResourceView* pSRV = NULL;
    hr = g_GfxData.pDevice->CreateShaderResourceView(pTexture, &srv_desc, &pSRV);
    if (FAILED(hr) || !pSRV) { pTexture->Release(); return NULL; }

    D3D10_RENDER_TARGET_VIEW_DESC rtv_desc = {};
    rtv_desc.Format             = format;
    rtv_desc.ViewDimension      = D3D10_RTV_DIMENSION_TEXTURE2D;
    rtv_desc.Texture2D.MipSlice = 0;

    ID3D10RenderTargetView* pRTV = NULL;
    hr = g_GfxData.pDevice->CreateRenderTargetView(pTexture, &rtv_desc, &pRTV);
    pTexture->Release();
    if (FAILED(hr) || !pRTV) { pSRV->Release(); return NULL; }

    ImPlatform_RTTracking_DX10* entry = new ImPlatform_RTTracking_DX10();
    entry->pSRV   = pSRV;
    entry->pRTV   = pRTV;
    entry->pDSV   = NULL;
    entry->width  = desc->width;
    entry->height = desc->height;
    entry->next   = g_RTTrackingHead;
    g_RTTrackingHead = entry;

    return (ImTextureID)pSRV;
}

IMPLATFORM_API bool ImPlatform_BeginRenderToTexture(ImTextureID texture)
{
    if (!texture || !g_GfxData.pDevice)
        return false;

    ID3D10ShaderResourceView* pSRV = (ID3D10ShaderResourceView*)texture;

    ImPlatform_RTTracking_DX10* entry = g_RTTrackingHead;
    while (entry) { if (entry->pSRV == pSRV) break; entry = entry->next; }
    if (!entry) return false;

    // Save current render target, viewport, and scissor
    UINT numViewports = 1;
    g_TargetSaved = true;
    g_GfxData.pDevice->OMGetRenderTargets(1, &g_SavedRTV, NULL);
    g_GfxData.pDevice->RSGetViewports(&numViewports, &g_SavedViewport);
    g_SavedScissorCount = 1;
    g_GfxData.pDevice->RSGetScissorRects(&g_SavedScissorCount, &g_SavedScissor);

    // Unbind the SRV so D3D10 doesn't complain about RT/SRV overlap
    ID3D10ShaderResourceView* nullSRV = NULL;
    g_GfxData.pDevice->PSSetShaderResources(0, 1, &nullSRV);

    // Set new render target and its depth buffer, cleared to far
    g_GfxData.pDevice->OMSetRenderTargets(1, &entry->pRTV, entry->pDSV);
    if (entry->pDSV)
        g_GfxData.pDevice->ClearDepthStencilView(entry->pDSV, D3D10_CLEAR_DEPTH, 1.0f, 0);

    D3D10_VIEWPORT vp = {};
    vp.Width    = entry->width;
    vp.Height   = entry->height;
    vp.MaxDepth = 1.0f;
    g_GfxData.pDevice->RSSetViewports(1, &vp);

    RECT scissor = { 0, 0, (LONG)entry->width, (LONG)entry->height };
    g_GfxData.pDevice->RSSetScissorRects(1, &scissor);

    float clearColor[4] = { 0.f, 0.f, 0.f, 0.f };
    g_GfxData.pDevice->ClearRenderTargetView(entry->pRTV, clearColor);

    return true;
}

IMPLATFORM_API void ImPlatform_EndRenderToTexture(void)
{
    if (!g_GfxData.pDevice || !g_TargetSaved)
        return;
    g_TargetSaved = false;

    g_GfxData.pDevice->OMSetRenderTargets(1, &g_SavedRTV, NULL);
    g_GfxData.pDevice->RSSetViewports(1, &g_SavedViewport);
    if (g_SavedScissorCount > 0)
        g_GfxData.pDevice->RSSetScissorRects(1, &g_SavedScissor);
    if (g_SavedRTV)
        g_SavedRTV->Release();
    g_SavedRTV = NULL;
}

IMPLATFORM_API bool ImPlatform_CopyBackbuffer(ImTextureID dst) { (void)dst; return false; }
IMPLATFORM_API void ImPlatform_GetBackbufferSize(unsigned int* width, unsigned int* height)
{
    if (width)  *width  = g_ImPlatform_BackbufferW;
    if (height) *height = g_ImPlatform_BackbufferH;
}

IMPLATFORM_API bool ImPlatform_CopyTexture(ImTextureID dst, ImTextureID src)
{
    if (!dst || !src || !g_GfxData.pDevice)
        return false;

    ID3D10ShaderResourceView* pDstSRV = (ID3D10ShaderResourceView*)dst;
    ID3D10ShaderResourceView* pSrcSRV = (ID3D10ShaderResourceView*)src;

    ID3D10Resource* pDstRes = NULL;
    ID3D10Resource* pSrcRes = NULL;
    pDstSRV->GetResource(&pDstRes);
    pSrcSRV->GetResource(&pSrcRes);

    if (!pDstRes || !pSrcRes)
    {
        if (pDstRes) pDstRes->Release();
        if (pSrcRes) pSrcRes->Release();
        return false;
    }

    g_GfxData.pDevice->CopyResource(pDstRes, pSrcRes);

    pDstRes->Release();
    pSrcRes->Release();
    return true;
}

IMPLATFORM_API void ImPlatform_DestroyTexture(ImTextureID texture_id)
{
    if (!texture_id)
        return;

    ID3D10ShaderResourceView* pSRV = (ID3D10ShaderResourceView*)texture_id;
    for (ImPlatform_RTTracking_DX10** e = &g_RTTrackingHead; *e; e = &(*e)->next)
        if ((*e)->pSRV == pSRV)
        {
            ImPlatform_RTTracking_DX10* dead = *e;
            *e = dead->next;
            dead->pRTV->Release();
            if (dead->pDSV)
                dead->pDSV->Release();
            delete dead;
            break;
        }
    pSRV->Release();
}

IMPLATFORM_API void ImPlatform_PushSamplerEx(ImDrawList* draw, ImPlatform_TextureFilter filter, ImPlatform_TextureWrap wrap)
{
    int f = (filter == ImPlatform_TextureFilter_Linear) ? 1 : 0;
    int w = (int)wrap; if (w < 0 || w > 2) w = 0;
    ID3D10SamplerState* s = g_Samplers[f][w];
    if (!s) return;

    ImDrawList* list = draw ? draw : ImGui::GetWindowDrawList();
    ImPlatform_ScopePush(list, ((int)filter << 8) | (int)wrap);
    list->AddCallback(
        [](const ImDrawList*, const ImDrawCmd* cmd) {
            auto* rs = static_cast<ImGui_ImplDX10_RenderState*>(
                ImGui::GetPlatformIO().Renderer_RenderState);
            if (!rs) return;
            ID3D10SamplerState* newS = static_cast<ID3D10SamplerState*>(cmd->UserCallbackData);
            ID3D10SamplerState* old = nullptr;
            rs->Device->PSGetSamplers(0, 1, &old);
            if (g_SamplerDepth < 8) g_SamplerStack[g_SamplerDepth++] = old;
            else if (old) old->Release();
            rs->Device->PSSetSamplers(0, 1, &newS);
        }, static_cast<void*>(s));
}

IMPLATFORM_API void ImPlatform_PopSamplerEx(ImDrawList* draw)
{
    ImDrawList* list = draw ? draw : ImGui::GetWindowDrawList();
    ImPlatform_ScopePop(list, true);
    list->AddCallback(
        [](const ImDrawList*, const ImDrawCmd*) {
            auto* rs = static_cast<ImGui_ImplDX10_RenderState*>(
                ImGui::GetPlatformIO().Renderer_RenderState);
            if (!rs || g_SamplerDepth <= 0) return;
            ID3D10SamplerState* saved = g_SamplerStack[--g_SamplerDepth];
            rs->Device->PSSetSamplers(0, 1, &saved);
            if (saved) saved->Release();
        }, nullptr);
}

// ============================================================================
// Custom Vertex/Index Buffer Management API - DirectX 10
// ============================================================================

struct ImPlatform_BufferData_DX10
{
    ID3D10Buffer* pVertexBuffer;
    ID3D10Buffer* pIndexBuffer;
    ID3D10InputLayout* pInputLayout;
    ImPlatform_VertexBufferDesc vb_desc;
    ImPlatform_IndexBufferDesc ib_desc;
    ImPlatform_VertexAttribute* attributes;
    UINT capacity;      // Of the Direct3D buffer, in bytes: a Stream buffer may have taken a larger one
    bool bound;         // Bound for a draw since its last whole write
};

static DXGI_FORMAT ImPlatform_GetIndexFormat_DX10(ImPlatform_IndexFormat format)
{
    return (format == ImPlatform_IndexFormat_UInt16) ? DXGI_FORMAT_R16_UINT : DXGI_FORMAT_R32_UINT;
}

// Static and Dynamic buffers are D3D10_USAGE_DEFAULT. An update of a Dynamic buffer is an UpdateSubresource, which
// Direct3D orders with the draws around it, for a part as for the whole. Stream buffers are D3D10_USAGE_DYNAMIC and
// written by Map: a whole write discards (the driver hands out memory no issued draw reads); a part is written in place,
// and refused once the buffer has been bound for a draw. Destroyed Stream buffers are kept for the next Stream buffer of
// a close size, which discards them: buffers created and destroyed every frame create no Direct3D buffer.
struct ImPlatform_StreamBuffer_DX10
{
    ID3D10Buffer* buffer;
    UINT capacity;
    bool index;
    int frame;          // The frame it was destroyed in
};
static ImVector<ImPlatform_StreamBuffer_DX10> g_StreamBuffers;

static void* ImPlatform_DX10_MapBuffer(ID3D10Buffer* buffer, bool discard)
{
    void* mapped = NULL;
    return SUCCEEDED(buffer->Map(discard ? D3D10_MAP_WRITE_DISCARD : D3D10_MAP_WRITE_NO_OVERWRITE, 0, &mapped)) ? mapped : NULL;
}

static ID3D10Buffer* ImPlatform_DX10_NewBuffer(const void* data, UINT size, ImPlatform_BufferUsage usage, bool index, UINT* capacity)
{
    if (!data || !size)
        return NULL;
    const bool stream = usage == ImPlatform_BufferUsage_Stream;
    const int frame = ImGui::GetFrameCount();
    for (int i = stream ? g_StreamBuffers.Size - 1 : -1; i >= 0; i--)
    {
        const ImPlatform_StreamBuffer_DX10 s = g_StreamBuffers[i];
        void* mapped = NULL;
        if (s.index == index && s.capacity >= size && s.capacity / 2 <= size && (mapped = ImPlatform_DX10_MapBuffer(s.buffer, true)) != NULL)
        {
            memcpy(mapped, data, size);
            s.buffer->Unmap();
            g_StreamBuffers.erase(g_StreamBuffers.Data + i);
            *capacity = s.capacity;
            return s.buffer;
        }
        if (frame - s.frame > 240)      // Not taken for a while
        {
            s.buffer->Release();
            g_StreamBuffers.erase(g_StreamBuffers.Data + i);
        }
    }
    D3D10_BUFFER_DESC bd;
    memset(&bd, 0, sizeof(bd));
    bd.Usage = stream ? D3D10_USAGE_DYNAMIC : D3D10_USAGE_DEFAULT;
    bd.ByteWidth = size;
    bd.BindFlags = index ? D3D10_BIND_INDEX_BUFFER : D3D10_BIND_VERTEX_BUFFER;
    bd.CPUAccessFlags = stream ? D3D10_CPU_ACCESS_WRITE : 0;
    D3D10_SUBRESOURCE_DATA init;
    memset(&init, 0, sizeof(init));
    init.pSysMem = data;
    ID3D10Buffer* buffer = NULL;
    if (FAILED(g_GfxData.pDevice->CreateBuffer(&bd, &init, &buffer)))
        return NULL;
    *capacity = size;
    return buffer;
}

static void ImPlatform_DX10_ReleaseBuffer(ID3D10Buffer* buffer, UINT capacity, ImPlatform_BufferUsage usage, bool index)
{
    if (!buffer)
        return;
    if (usage == ImPlatform_BufferUsage_Stream)
    {
        const ImPlatform_StreamBuffer_DX10 s = { buffer, capacity, index, ImGui::GetFrameCount() };
        g_StreamBuffers.push_back(s);
    }
    else
        buffer->Release();
}

static void ImPlatform_DX10_ReleaseStreamBuffers()
{
    for (const ImPlatform_StreamBuffer_DX10& s : g_StreamBuffers)
        s.buffer->Release();
    g_StreamBuffers.clear();
}

// size: of the buffer's content. bound: set when the buffer is bound for a draw.
static bool ImPlatform_DX10_UpdateBuffer(ID3D10Buffer* buffer, ImPlatform_BufferUsage usage, bool* bound, const void* data, UINT at, UINT bytes, UINT size)
{
    if (usage == ImPlatform_BufferUsage_Static)
        return false;
    if (bytes == 0)
        return true;
    if (usage == ImPlatform_BufferUsage_Dynamic)
    {
        const D3D10_BOX box = { at, 0, 0, at + bytes, 1, 1 };
        g_GfxData.pDevice->UpdateSubresource(buffer, 0, &box, data, 0, 0);
        return true;
    }
    const bool whole = bytes == size;
    if (!whole && *bound)
        return false;       // Nothing holds the rest of its content for another version: the whole buffer only
    void* mapped = ImPlatform_DX10_MapBuffer(buffer, whole);
    if (!mapped)
        return false;
    memcpy((char*)mapped + at, data, bytes);
    buffer->Unmap();
    if (whole)
        *bound = false;
    return true;
}

IMPLATFORM_API ImPlatform_VertexBuffer ImPlatform_CreateVertexBuffer(const void* vertex_data, const ImPlatform_VertexBufferDesc* desc)
{
    if (!desc || !vertex_data)
        return NULL;
    UINT capacity = 0;
    ID3D10Buffer* d3d_buffer = ImPlatform_DX10_NewBuffer(vertex_data, desc->vertex_count * desc->vertex_stride, desc->usage, false, &capacity);
    if (!d3d_buffer)
        return NULL;

    ImPlatform_BufferData_DX10* buffer = new ImPlatform_BufferData_DX10();
    memset(buffer, 0, sizeof(ImPlatform_BufferData_DX10));
    buffer->pVertexBuffer = d3d_buffer;
    buffer->capacity = capacity;
    buffer->vb_desc = *desc;

    // Copy attribute array
    if (desc->attribute_count > 0 && desc->attributes)
    {
        buffer->attributes = new ImPlatform_VertexAttribute[desc->attribute_count];
        memcpy(buffer->attributes, desc->attributes, sizeof(ImPlatform_VertexAttribute) * desc->attribute_count);
        buffer->vb_desc.attributes = buffer->attributes;
    }
    return (ImPlatform_VertexBuffer)buffer;
}

IMPLATFORM_API bool ImPlatform_UpdateVertexBuffer(ImPlatform_VertexBuffer vertex_buffer, const void* vertex_data, unsigned int offset, unsigned int vertex_count)
{
    ImPlatform_BufferData_DX10* buffer = (ImPlatform_BufferData_DX10*)vertex_buffer;
    if (!buffer || !buffer->pVertexBuffer || !vertex_data || (unsigned long long)offset + vertex_count > buffer->vb_desc.vertex_count)
        return false;
    const UINT stride = buffer->vb_desc.vertex_stride;
    return ImPlatform_DX10_UpdateBuffer(buffer->pVertexBuffer, buffer->vb_desc.usage, &buffer->bound, vertex_data, offset * stride,
                                        vertex_count * stride, buffer->vb_desc.vertex_count * stride);
}

IMPLATFORM_API void ImPlatform_DestroyVertexBuffer(ImPlatform_VertexBuffer vertex_buffer)
{
    if (!vertex_buffer)
        return;

    ImPlatform_BufferData_DX10* buffer = (ImPlatform_BufferData_DX10*)vertex_buffer;
    ImPlatform_DX10_ReleaseBuffer(buffer->pVertexBuffer, buffer->capacity, buffer->vb_desc.usage, false);
    if (buffer->pInputLayout)
        buffer->pInputLayout->Release();

    delete[] buffer->attributes;
    delete buffer;
}

IMPLATFORM_API ImPlatform_IndexBuffer ImPlatform_CreateIndexBuffer(const void* index_data, const ImPlatform_IndexBufferDesc* desc)
{
    if (!desc || !index_data)
        return NULL;
    const UINT index_size = (desc->format == ImPlatform_IndexFormat_UInt16) ? sizeof(uint16_t) : sizeof(uint32_t);
    UINT capacity = 0;
    ID3D10Buffer* d3d_buffer = ImPlatform_DX10_NewBuffer(index_data, desc->index_count * index_size, desc->usage, true, &capacity);
    if (!d3d_buffer)
        return NULL;

    ImPlatform_BufferData_DX10* buffer = new ImPlatform_BufferData_DX10();
    memset(buffer, 0, sizeof(ImPlatform_BufferData_DX10));
    buffer->pIndexBuffer = d3d_buffer;
    buffer->capacity = capacity;
    buffer->ib_desc = *desc;
    return (ImPlatform_IndexBuffer)buffer;
}

IMPLATFORM_API bool ImPlatform_UpdateIndexBuffer(ImPlatform_IndexBuffer index_buffer, const void* index_data, unsigned int offset, unsigned int index_count)
{
    ImPlatform_BufferData_DX10* buffer = (ImPlatform_BufferData_DX10*)index_buffer;
    if (!buffer || !buffer->pIndexBuffer || !index_data || (unsigned long long)offset + index_count > buffer->ib_desc.index_count)
        return false;
    const UINT index_size = (buffer->ib_desc.format == ImPlatform_IndexFormat_UInt16) ? sizeof(uint16_t) : sizeof(uint32_t);
    return ImPlatform_DX10_UpdateBuffer(buffer->pIndexBuffer, buffer->ib_desc.usage, &buffer->bound, index_data, offset * index_size,
                                        index_count * index_size, buffer->ib_desc.index_count * index_size);
}

IMPLATFORM_API void ImPlatform_DestroyIndexBuffer(ImPlatform_IndexBuffer index_buffer)
{
    if (!index_buffer)
        return;

    ImPlatform_BufferData_DX10* buffer = (ImPlatform_BufferData_DX10*)index_buffer;
    ImPlatform_DX10_ReleaseBuffer(buffer->pIndexBuffer, buffer->capacity, buffer->ib_desc.usage, true);
    delete buffer;
}

IMPLATFORM_API void ImPlatform_BindVertexBuffer(ImPlatform_VertexBuffer vertex_buffer)
{
    if (!vertex_buffer)
        return;

    ImPlatform_BufferData_DX10* buffer = (ImPlatform_BufferData_DX10*)vertex_buffer;
    UINT stride = buffer->vb_desc.vertex_stride;
    UINT offset = 0;
    buffer->bound = true;
    g_GfxData.pDevice->IASetVertexBuffers(0, 1, &buffer->pVertexBuffer, &stride, &offset);
    if (buffer->pInputLayout)
        g_GfxData.pDevice->IASetInputLayout(buffer->pInputLayout);
}

IMPLATFORM_API void ImPlatform_BindIndexBuffer(ImPlatform_IndexBuffer index_buffer)
{
    if (!index_buffer)
        return;

    ImPlatform_BufferData_DX10* buffer = (ImPlatform_BufferData_DX10*)index_buffer;
    DXGI_FORMAT format = ImPlatform_GetIndexFormat_DX10(buffer->ib_desc.format);
    buffer->bound = true;
    g_GfxData.pDevice->IASetIndexBuffer(buffer->pIndexBuffer, format, 0);
}

IMPLATFORM_API void ImPlatform_BindBuffers(ImPlatform_VertexBuffer vertex_buffer, ImPlatform_IndexBuffer index_buffer)
{
    ImPlatform_BindVertexBuffer(vertex_buffer);
    ImPlatform_BindIndexBuffer(index_buffer);
}

IMPLATFORM_API void ImPlatform_DrawIndexed(unsigned int primitive_type, unsigned int index_count, unsigned int start_index)
{
    D3D10_PRIMITIVE_TOPOLOGY topology;
    switch (primitive_type)
    {
    case 0: topology = D3D10_PRIMITIVE_TOPOLOGY_TRIANGLELIST; break;
    case 1: topology = D3D10_PRIMITIVE_TOPOLOGY_LINELIST; break;
    case 2: topology = D3D10_PRIMITIVE_TOPOLOGY_POINTLIST; break;
    default: topology = D3D10_PRIMITIVE_TOPOLOGY_TRIANGLELIST; break;
    }

    g_GfxData.pDevice->IASetPrimitiveTopology(topology);
    g_GfxData.pDevice->DrawIndexed(index_count, start_index, 0);
}

// ============================================================================
// Custom Shader System API - DirectX 10
// ============================================================================

struct ImPlatform_ShaderData_DX10
{
    union
    {
        ID3D10VertexShader* pVertexShader;
        ID3D10PixelShader* pPixelShader;
    };
    ImPlatform_ShaderStage stage;
    ID3DBlob* pBlob;
};

struct ImPlatform_ShaderProgramData_DX10
{
    ID3D10VertexShader* pVertexShader;
    ID3D10PixelShader* pPixelShader;
    ID3DBlob* pVSBlob;
    ID3D10InputLayout* pInputLayout;
    ID3D10Buffer* pVertexConstantBuffer;
    ID3D10Buffer* pPixelConstantBuffer;
    void* pPixelConstantData;  // CPU-side copy of pixel shader constants
    size_t pixelConstantDataSize;
    bool pixelConstantDataDirty;
    unsigned int blend;         // ImPlatform_BlendKey; 0: Dear ImGui's blending is left as it is
    ID3D10BlendState* pBlendState;
};

// The vertex buffer's input layout, matched against the program's vertex shader: attributes sharing a semantic name
// take indices 0, 1, ... in order. ImPlatform_BindBuffers sets it.
IMPLATFORM_API bool ImPlatform_CreateVertexInputLayout(ImPlatform_VertexBuffer vertex_buffer, ImPlatform_ShaderProgram program)
{
    ImPlatform_BufferData_DX10* vb = (ImPlatform_BufferData_DX10*)vertex_buffer;
    ImPlatform_ShaderProgramData_DX10* prog = (ImPlatform_ShaderProgramData_DX10*)program;
    if (!vb || !prog || !prog->pVSBlob || !vb->vb_desc.attributes || vb->vb_desc.attribute_count == 0)
        return false;
    ImVector<D3D10_INPUT_ELEMENT_DESC> layout;
    layout.resize((int)vb->vb_desc.attribute_count);
    for (int i = 0; i < layout.Size; i++)
    {
        const ImPlatform_VertexAttribute& attr = vb->vb_desc.attributes[i];
        UINT semantic_index = 0;
        for (int j = 0; j < i; j++)
            semantic_index += strcmp(vb->vb_desc.attributes[j].semantic_name, attr.semantic_name) == 0 ? 1 : 0;
        static const DXGI_FORMAT formats[] = { DXGI_FORMAT_R32_FLOAT, DXGI_FORMAT_R32G32_FLOAT, DXGI_FORMAT_R32G32B32_FLOAT,
                                               DXGI_FORMAT_R32G32B32A32_FLOAT, DXGI_FORMAT_R8G8B8A8_UINT, DXGI_FORMAT_R8G8B8A8_UNORM };
        D3D10_INPUT_ELEMENT_DESC& e = layout[i];
        e.SemanticName = attr.semantic_name;
        e.SemanticIndex = semantic_index;
        e.Format = formats[(int)attr.format < IM_COUNTOF(formats) ? (int)attr.format : 3];
        e.InputSlot = 0;
        e.AlignedByteOffset = attr.offset;
        e.InputSlotClass = D3D10_INPUT_PER_VERTEX_DATA;
        e.InstanceDataStepRate = 0;
    }
    if (vb->pInputLayout)
        vb->pInputLayout->Release();
    vb->pInputLayout = NULL;
    return SUCCEEDED(g_GfxData.pDevice->CreateInputLayout(layout.Data, (UINT)layout.Size, prog->pVSBlob->GetBufferPointer(),
                                                          prog->pVSBlob->GetBufferSize(), &vb->pInputLayout));
}

// Global state for uniform block batching
static ImPlatform_ShaderProgram g_CurrentUniformBlockProgram = nullptr;
static void* g_UniformBlockData = nullptr;
static size_t g_UniformBlockSize = 0;

// Constant buffer structure for projection matrix
struct VERTEX_CONSTANT_BUFFER_DX10
{
    float   mvp[4][4];
};

IMPLATFORM_API ImPlatform_Shader ImPlatform_CreateShader(const ImPlatform_ShaderDesc* desc)
{
    ImPlatform_ShaderDesc with_defines;
    ImGuiTextBuffer defined_source;
    desc = ImPlatform_ShaderApplyDefines(desc, &with_defines, &defined_source);
    if (!desc || (!desc->source_code && !desc->bytecode))
        return NULL;

    // Accept HLSL source OR pre-compiled DXBC bytecode.
    if (desc->source_code && desc->format != ImPlatform_ShaderFormat_HLSL)
        return NULL;

    ImPlatform_ShaderData_DX10* shader_data = new ImPlatform_ShaderData_DX10();
    memset(shader_data, 0, sizeof(ImPlatform_ShaderData_DX10));
    shader_data->stage = desc->stage;

    HRESULT hr = S_OK;

    if (!ImPlatform_D3DShaderTarget(desc->stage))
    {
        delete shader_data;
        return NULL;
    }

    if (desc->bytecode && desc->bytecode_size > 0)
    {
        // Bytecode path: wrap user bytes in an ID3DBlob.
        hr = D3DCreateBlob(desc->bytecode_size, &shader_data->pBlob);
        if (FAILED(hr) || !shader_data->pBlob)
        {
            fprintf(stderr, "DX10 shader bytecode blob allocation failed (size=%u)\n", desc->bytecode_size);
            delete shader_data;
            return NULL;
        }
        memcpy(shader_data->pBlob->GetBufferPointer(), desc->bytecode, desc->bytecode_size);
    }
    else
    {
        // HLSL source, through the disk cache when desc->cache_key is set.
        char* messages = NULL;
        shader_data->pBlob = ImPlatform_D3DCompileShader(desc, &messages);
        if (!shader_data->pBlob)
        {
            ImPlatform_ShaderLog("Shader compilation failed: %s", messages ? messages : "");
            free(messages);
            delete shader_data;
            return NULL;
        }
    }

    if (desc->stage == ImPlatform_ShaderStage_Vertex)
    {
        hr = g_GfxData.pDevice->CreateVertexShader(
            shader_data->pBlob->GetBufferPointer(),
            shader_data->pBlob->GetBufferSize(),
            &shader_data->pVertexShader);
    }
    else
    {
        hr = g_GfxData.pDevice->CreatePixelShader(
            shader_data->pBlob->GetBufferPointer(),
            shader_data->pBlob->GetBufferSize(),
            &shader_data->pPixelShader);
    }

    if (FAILED(hr))
    {
        shader_data->pBlob->Release();
        delete shader_data;
        return NULL;
    }

    return (ImPlatform_Shader)shader_data;
}

IMPLATFORM_API void ImPlatform_DestroyShader(ImPlatform_Shader shader)
{
    if (!shader)
        return;

    ImPlatform_ShaderData_DX10* shader_data = (ImPlatform_ShaderData_DX10*)shader;
    if (shader_data->stage == ImPlatform_ShaderStage_Vertex && shader_data->pVertexShader)
        shader_data->pVertexShader->Release();
    else if (shader_data->stage == ImPlatform_ShaderStage_Fragment && shader_data->pPixelShader)
        shader_data->pPixelShader->Release();
    if (shader_data->pBlob)
        shader_data->pBlob->Release();
    delete shader_data;
}

IMPLATFORM_API ImPlatform_ShaderProgram ImPlatform_CreateShaderProgram(ImPlatform_Shader vertex_shader, ImPlatform_Shader fragment_shader)
{
    if (!vertex_shader || !fragment_shader)
        return NULL;

    ImPlatform_ShaderData_DX10* vs_data = (ImPlatform_ShaderData_DX10*)vertex_shader;
    ImPlatform_ShaderData_DX10* ps_data = (ImPlatform_ShaderData_DX10*)fragment_shader;

    if (vs_data->stage != ImPlatform_ShaderStage_Vertex || ps_data->stage != ImPlatform_ShaderStage_Fragment)
        return NULL;

    ImPlatform_ShaderProgramData_DX10* program = new ImPlatform_ShaderProgramData_DX10();
    memset(program, 0, sizeof(ImPlatform_ShaderProgramData_DX10));
    program->pVertexShader = vs_data->pVertexShader;
    program->pPixelShader = ps_data->pPixelShader;
    program->pVSBlob = vs_data->pBlob;

    program->pVertexShader->AddRef();
    program->pPixelShader->AddRef();
    if (program->pVSBlob)
        program->pVSBlob->AddRef();

    // Create input layout for ImGui's vertex format (must match ImDrawVert structure)
    // ImDrawVert layout: pos(8 bytes), uv(8 bytes), col(4 bytes) = offsets 0, 8, 16
    if (program->pVSBlob)
    {
        D3D10_INPUT_ELEMENT_DESC layout[] =
        {
            { "POSITION", 0, DXGI_FORMAT_R32G32_FLOAT,   0, 0,  D3D10_INPUT_PER_VERTEX_DATA, 0 },
            { "TEXCOORD", 0, DXGI_FORMAT_R32G32_FLOAT,   0, 8,  D3D10_INPUT_PER_VERTEX_DATA, 0 },
            { "COLOR",    0, DXGI_FORMAT_R8G8B8A8_UNORM, 0, 16, D3D10_INPUT_PER_VERTEX_DATA, 0 },
        };
        g_GfxData.pDevice->CreateInputLayout(
            layout,
            3,
            program->pVSBlob->GetBufferPointer(),
            program->pVSBlob->GetBufferSize(),
            &program->pInputLayout
        );
    }

    // Create constant buffer for projection matrix
    D3D10_BUFFER_DESC cbDesc = {};
    cbDesc.ByteWidth = sizeof(VERTEX_CONSTANT_BUFFER_DX10);
    cbDesc.Usage = D3D10_USAGE_DYNAMIC;
    cbDesc.BindFlags = D3D10_BIND_CONSTANT_BUFFER;
    cbDesc.CPUAccessFlags = D3D10_CPU_ACCESS_WRITE;
    cbDesc.MiscFlags = 0;
    g_GfxData.pDevice->CreateBuffer(&cbDesc, nullptr, &program->pVertexConstantBuffer);

    return (ImPlatform_ShaderProgram)program;
}

// The blend state is created here and set when the program is bound; Dear ImGui's reset callback restores its own.
IMPLATFORM_API bool ImPlatform_SetShaderProgramBlend(ImPlatform_ShaderProgram program, const ImPlatform_BlendDesc* blend)
{
    ImPlatform_ShaderProgramData_DX10* program_data = (ImPlatform_ShaderProgramData_DX10*)program;
    unsigned int key = 0;
    if (!program_data || !ImPlatform_BlendKey(blend, &key))
        return false;
    if (key == program_data->blend)
        return true;
    if (program_data->pBlendState)
        program_data->pBlendState->Release();
    program_data->pBlendState = NULL;
    program_data->blend = key;
    if (key)
    {
        static const D3D10_BLEND factors[] = { D3D10_BLEND_ZERO, D3D10_BLEND_ONE, D3D10_BLEND_SRC_COLOR, D3D10_BLEND_INV_SRC_COLOR, D3D10_BLEND_SRC_ALPHA,
                                            D3D10_BLEND_INV_SRC_ALPHA, D3D10_BLEND_DEST_COLOR, D3D10_BLEND_INV_DEST_COLOR, D3D10_BLEND_DEST_ALPHA,
                                            D3D10_BLEND_INV_DEST_ALPHA };
        static const D3D10_BLEND_OP ops[] = { D3D10_BLEND_OP_ADD, D3D10_BLEND_OP_SUBTRACT, D3D10_BLEND_OP_REV_SUBTRACT, D3D10_BLEND_OP_MIN, D3D10_BLEND_OP_MAX };
        const ImPlatform_BlendDesc b = ImPlatform_BlendFromKey(key);
        D3D10_BLEND_DESC desc = {};
        desc.BlendEnable[0] = b.enable;
        desc.SrcBlend = factors[b.src_color];
        desc.DestBlend = factors[b.dst_color];
        desc.BlendOp = ops[b.op_color];
        desc.SrcBlendAlpha = factors[b.src_alpha];
        desc.DestBlendAlpha = factors[b.dst_alpha];
        desc.BlendOpAlpha = ops[b.op_alpha];
        desc.RenderTargetWriteMask[0] = D3D10_COLOR_WRITE_ENABLE_ALL;
        g_GfxData.pDevice->CreateBlendState(&desc, &program_data->pBlendState);
    }
    return program_data->pBlendState != NULL || !key;
}

IMPLATFORM_API void ImPlatform_DestroyShaderProgram(ImPlatform_ShaderProgram program)
{
    if (!program)
        return;

    ImPlatform_ShaderProgramData_DX10* program_data = (ImPlatform_ShaderProgramData_DX10*)program;
    if (program_data->pBlendState)
        program_data->pBlendState->Release();
    if (program_data->pVertexShader) program_data->pVertexShader->Release();
    if (program_data->pPixelShader) program_data->pPixelShader->Release();
    if (program_data->pVSBlob) program_data->pVSBlob->Release();
    if (program_data->pInputLayout) program_data->pInputLayout->Release();
    if (program_data->pVertexConstantBuffer) program_data->pVertexConstantBuffer->Release();
    if (program_data->pPixelConstantBuffer) program_data->pPixelConstantBuffer->Release();
    if (program_data->pPixelConstantData) free(program_data->pPixelConstantData);
    delete program_data;
}

IMPLATFORM_API void ImPlatform_UseShaderProgram(ImPlatform_ShaderProgram program)
{
    if (!program)
        return;

    ImPlatform_ShaderProgramData_DX10* program_data = (ImPlatform_ShaderProgramData_DX10*)program;
    g_GfxData.pDevice->VSSetShader(program_data->pVertexShader);
    g_GfxData.pDevice->PSSetShader(program_data->pPixelShader);
}

IMPLATFORM_API bool ImPlatform_SetShaderUniform(ImPlatform_ShaderProgram program, const char* /*name*/, const void* data, unsigned int size)
{
    if (!program || !data || size == 0)
        return false;

    ImPlatform_ShaderProgramData_DX10* program_data = (ImPlatform_ShaderProgramData_DX10*)program;

    // Allocate or reallocate pixel constant buffer storage if needed
    if (program_data->pPixelConstantData == nullptr || program_data->pixelConstantDataSize < size)
    {
        if (program_data->pPixelConstantData)
            free(program_data->pPixelConstantData);

        program_data->pPixelConstantData = malloc(size);
        program_data->pixelConstantDataSize = size;

        // Recreate GPU constant buffer with new size
        if (program_data->pPixelConstantBuffer)
            program_data->pPixelConstantBuffer->Release();

        D3D10_BUFFER_DESC cbDesc = {};
        cbDesc.ByteWidth = (size + 15) & ~15; // Round up to 16-byte boundary
        cbDesc.Usage = D3D10_USAGE_DYNAMIC;
        cbDesc.BindFlags = D3D10_BIND_CONSTANT_BUFFER;
        cbDesc.CPUAccessFlags = D3D10_CPU_ACCESS_WRITE;
        cbDesc.MiscFlags = 0;
        g_GfxData.pDevice->CreateBuffer(&cbDesc, nullptr, &program_data->pPixelConstantBuffer);
    }

    // Copy data to CPU storage
    memcpy(program_data->pPixelConstantData, data, size);
    program_data->pixelConstantDataDirty = true;

    return true;
}

IMPLATFORM_API void ImPlatform_BeginUniformBlock(ImPlatform_ShaderProgram program)
{
    if (!program)
        return;

    g_CurrentUniformBlockProgram = program;

    // Free any previous block data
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

    // For DirectX, we accumulate all uniforms into a single buffer
    // Allocate or expand the buffer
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
        // Upload the accumulated uniform block to the shader
        ImPlatform_SetShaderUniform(program, "pixelBuffer", g_UniformBlockData, (unsigned int)g_UniformBlockSize);

        // Clean up
        free(g_UniformBlockData);
        g_UniformBlockData = nullptr;
        g_UniformBlockSize = 0;
    }

    g_CurrentUniformBlockProgram = nullptr;
}

IMPLATFORM_API bool ImPlatform_SetShaderTexture(ImPlatform_ShaderProgram program, const char* /*name*/, unsigned int slot, ImTextureID texture)
{
    if (!program || !texture)
        return false;

    ID3D10ShaderResourceView* pSRV = (ID3D10ShaderResourceView*)texture;
    g_GfxData.pDevice->PSSetShaderResources(slot, 1, &pSRV);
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
    ImPlatform_ShaderProgramData_DX10* program_data = (ImPlatform_ShaderProgramData_DX10*)program;

    // Set custom shaders
    ImPlatform_UseShaderProgram(program);
    if (program_data->pBlendState)
    {
        const float blend_factor[4] = { 0.0f, 0.0f, 0.0f, 0.0f };
        g_GfxData.pDevice->OMSetBlendState(program_data->pBlendState, blend_factor, 0xffffffff);
    }

    // Set the input layout for the custom shader
    if (program_data->pInputLayout)
    {
        g_GfxData.pDevice->IASetInputLayout(program_data->pInputLayout);
    }

    // Note: Vertex constant buffer (b0) is already set by ImGui's backend with projection matrix

    // Update pixel shader constant buffer if dirty
    if (program_data->pPixelConstantBuffer && program_data->pixelConstantDataDirty && program_data->pPixelConstantData)
    {
        void* mapped_resource = nullptr;
        if (program_data->pPixelConstantBuffer->Map(D3D10_MAP_WRITE_DISCARD, 0, &mapped_resource) == S_OK)
        {
            memcpy(mapped_resource, program_data->pPixelConstantData, program_data->pixelConstantDataSize);
            program_data->pPixelConstantBuffer->Unmap();
            program_data->pixelConstantDataDirty = false;
        }

        // Bind pixel shader constant buffer to register b1 (b0 is used by vertex shader for projection matrix)
        g_GfxData.pDevice->PSSetConstantBuffers(1, 1, &program_data->pPixelConstantBuffer);
        g_GfxData.pDevice->VSSetConstantBuffers(1, 1, &program_data->pPixelConstantBuffer);     // b1 in both stages
    }
    else if (program_data->pPixelConstantBuffer)
    {
        // Even if not dirty, ensure the constant buffer is bound
        g_GfxData.pDevice->PSSetConstantBuffers(1, 1, &program_data->pPixelConstantBuffer);
        g_GfxData.pDevice->VSSetConstantBuffers(1, 1, &program_data->pPixelConstantBuffer);     // b1 in both stages
    }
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

    draw->AddCallback(ImGui::GetPlatformIO().DrawCallback_ResetRenderState, NULL);
    ImPlatform_ScopesReapply(draw);     // The reset ended the sampler and premultiplied alpha scopes open here
}



// ============================================================================
// Readback (no compute: cs_4_0 cannot write typed UAV textures, so storage textures stay DX11+)
// ============================================================================
static int ImPlatform_DX10_BytesPerPixel(DXGI_FORMAT format)
{
    switch (format)
    {
    case DXGI_FORMAT_R8_UNORM: return 1;
    case DXGI_FORMAT_R8G8_UNORM: case DXGI_FORMAT_R16_UNORM: case DXGI_FORMAT_R16_FLOAT: return 2;
    case DXGI_FORMAT_R8G8B8A8_UNORM: case DXGI_FORMAT_B8G8R8A8_UNORM: case DXGI_FORMAT_R16G16_UNORM:
    case DXGI_FORMAT_R16G16_FLOAT: case DXGI_FORMAT_R32_FLOAT: return 4;
    case DXGI_FORMAT_R16G16B16A16_UNORM: case DXGI_FORMAT_R16G16B16A16_FLOAT: case DXGI_FORMAT_R32G32_FLOAT: return 8;
    case DXGI_FORMAT_R32G32B32A32_FLOAT: return 16;
    default: return 0;
    }
}

IMPLATFORM_API bool ImPlatform_SupportsReadback(void) { return true; }

IMPLATFORM_API bool ImPlatform_ReadTexture(ImTextureID texture, unsigned int x, unsigned int y,
                                           unsigned int width, unsigned int height, void* out_pixels, size_t out_size)
{
    if (!texture || !out_pixels || !width || !height || !g_GfxData.pDevice)
        return false;

    ID3D10Resource* pResource = NULL;
    ((ID3D10ShaderResourceView*)texture)->GetResource(&pResource);
    if (!pResource)
        return false;
    ID3D10Texture2D* pTexture = NULL;
    HRESULT hr = pResource->QueryInterface(__uuidof(ID3D10Texture2D), (void**)&pTexture);
    pResource->Release();
    if (FAILED(hr) || !pTexture)
        return false;

    D3D10_TEXTURE2D_DESC desc;
    pTexture->GetDesc(&desc);
    const size_t bpp = (size_t)ImPlatform_DX10_BytesPerPixel(desc.Format);
    if (!bpp || x + width > desc.Width || y + height > desc.Height || out_size < (size_t)width * height * bpp)
    {
        pTexture->Release();
        return false;
    }

    // Copy the region to a staging texture, then map it (Map waits for the copy: the GPU work is complete).
    D3D10_TEXTURE2D_DESC sd = {};
    sd.Width = width;
    sd.Height = height;
    sd.MipLevels = 1;
    sd.ArraySize = 1;
    sd.Format = desc.Format;
    sd.SampleDesc.Count = 1;
    sd.Usage = D3D10_USAGE_STAGING;
    sd.CPUAccessFlags = D3D10_CPU_ACCESS_READ;
    ID3D10Texture2D* pStaging = NULL;
    hr = g_GfxData.pDevice->CreateTexture2D(&sd, NULL, &pStaging);
    if (FAILED(hr) || !pStaging)
    {
        pTexture->Release();
        return false;
    }
    D3D10_BOX box = { x, y, 0, x + width, y + height, 1 };
    g_GfxData.pDevice->CopySubresourceRegion(pStaging, 0, 0, 0, 0, pTexture, 0, &box);
    pTexture->Release();

    D3D10_MAPPED_TEXTURE2D mapped;
    hr = pStaging->Map(0, D3D10_MAP_READ, 0, &mapped);
    if (FAILED(hr))
    {
        pStaging->Release();
        return false;
    }
    const size_t row = (size_t)width * bpp;
    for (unsigned int r = 0; r < height; r++)
        memcpy((unsigned char*)out_pixels + r * row, (const unsigned char*)mapped.pData + (size_t)r * mapped.RowPitch, row);
    pStaging->Unmap(0);
    pStaging->Release();
    return true;
}

IMPLATFORM_API bool ImPlatform_SupportsDepthDraw(void) { return true; }

IMPLATFORM_API ImTextureID ImPlatform_CreateRenderTextureWithDepth(const ImPlatform_TextureDesc* desc)
{
    ImTextureID tex = ImPlatform_CreateRenderTexture(desc);
    if (!tex)
        return NULL;
    D3D10_TEXTURE2D_DESC dd = {};
    dd.Width = desc->width;
    dd.Height = desc->height;
    dd.MipLevels = 1;
    dd.ArraySize = 1;
    dd.Format = DXGI_FORMAT_D32_FLOAT;
    dd.SampleDesc.Count = 1;
    dd.Usage = D3D10_USAGE_DEFAULT;
    dd.BindFlags = D3D10_BIND_DEPTH_STENCIL;
    ID3D10Texture2D* depth = NULL;
    HRESULT hr = g_GfxData.pDevice->CreateTexture2D(&dd, NULL, &depth);
    if (SUCCEEDED(hr) && depth)
    {
        hr = g_GfxData.pDevice->CreateDepthStencilView(depth, NULL, &g_RTTrackingHead->pDSV);   // The entry just added
        depth->Release();
    }
    if (FAILED(hr))
    {
        ImPlatform_DestroyTexture(tex);
        return NULL;
    }
    return tex;
}

IMPLATFORM_API bool ImPlatform_DrawMesh(const ImPlatform_DrawMeshDesc* desc)
{
    ID3D10Device* dev = g_GfxData.pDevice;
    if (!desc || !desc->program || !desc->vertices || !desc->indices || !dev || !g_TargetSaved || desc->texture_count > 16
        || (desc->texture_count && !desc->textures))
        return false;
    ImPlatform_ShaderProgramData_DX10* prog = (ImPlatform_ShaderProgramData_DX10*)desc->program;
    ImPlatform_BufferData_DX10* vb = (ImPlatform_BufferData_DX10*)desc->vertices;
    ImPlatform_BufferData_DX10* ib = (ImPlatform_BufferData_DX10*)desc->indices;
    if (!prog->pVertexShader || !prog->pPixelShader || !vb->pVertexBuffer || !vb->pInputLayout || !ib->pIndexBuffer
        || desc->index_count > ib->ib_desc.index_count)
        return false;

    // shortcut: states and constant buffers are made for each draw; keep them if a DX10 application draws many meshes.
    const bool dt = desc->depth_test, dw = desc->depth_write;
    D3D10_DEPTH_STENCIL_DESC d = {};
    d.DepthEnable = dt || dw;
    d.DepthWriteMask = dw ? D3D10_DEPTH_WRITE_MASK_ALL : D3D10_DEPTH_WRITE_MASK_ZERO;
    d.DepthFunc = dt ? D3D10_COMPARISON_LESS_EQUAL : D3D10_COMPARISON_ALWAYS;
    D3D10_BLEND_DESC b = {};
    b.BlendEnable[0] = desc->alpha_blend;
    b.SrcBlend = D3D10_BLEND_SRC_ALPHA;
    b.DestBlend = D3D10_BLEND_INV_SRC_ALPHA;
    b.BlendOp = D3D10_BLEND_OP_ADD;
    b.SrcBlendAlpha = D3D10_BLEND_ONE;
    b.DestBlendAlpha = D3D10_BLEND_INV_SRC_ALPHA;
    b.BlendOpAlpha = D3D10_BLEND_OP_ADD;
    b.RenderTargetWriteMask[0] = D3D10_COLOR_WRITE_ENABLE_ALL;
    D3D10_RASTERIZER_DESC r = {};
    r.FillMode = D3D10_FILL_SOLID;
    r.CullMode = desc->cull_back ? D3D10_CULL_BACK : D3D10_CULL_NONE;
    r.FrontCounterClockwise = TRUE;
    r.DepthClipEnable = TRUE;
    ID3D10DepthStencilState* depth_state = NULL;
    ID3D10BlendState* blend_state = NULL;
    ID3D10RasterizerState* raster_state = NULL;
    dev->CreateDepthStencilState(&d, &depth_state);
    dev->CreateBlendState(&b, &blend_state);
    dev->CreateRasterizerState(&r, &raster_state);

    // Per-draw constant buffers (16-byte padded).
    auto make_cb = [&](const void* data, unsigned int size) -> ID3D10Buffer* {
        if (!data || !size)
            return NULL;
        ImVector<char> padded;
        padded.resize((int)((size + 15u) & ~15u), 0);
        memcpy(padded.Data, data, size);
        D3D10_BUFFER_DESC bd = {};
        bd.ByteWidth = (UINT)padded.Size;
        bd.Usage = D3D10_USAGE_DEFAULT;
        bd.BindFlags = D3D10_BIND_CONSTANT_BUFFER;
        D3D10_SUBRESOURCE_DATA init = { padded.Data, 0, 0 };
        ID3D10Buffer* buf = NULL;
        dev->CreateBuffer(&bd, &init, &buf);
        return buf;
    };
    ID3D10Buffer* vcb = make_cb(desc->vs_constants, desc->vs_constants_size);
    ID3D10Buffer* pcb = make_cb(desc->ps_constants, desc->ps_constants_size);

    const bool ok = depth_state && blend_state && raster_state;
    if (ok)
    {
        const UINT stride = vb->vb_desc.vertex_stride, offset = 0;
        vb->bound = ib->bound = true;
        dev->IASetInputLayout(vb->pInputLayout);
        dev->IASetVertexBuffers(0, 1, &vb->pVertexBuffer, &stride, &offset);
        dev->IASetIndexBuffer(ib->pIndexBuffer, ib->ib_desc.format == ImPlatform_IndexFormat_UInt16 ? DXGI_FORMAT_R16_UINT : DXGI_FORMAT_R32_UINT, 0);
        dev->IASetPrimitiveTopology(D3D10_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
        dev->VSSetShader(prog->pVertexShader);
        dev->PSSetShader(prog->pPixelShader);
        dev->GSSetShader(NULL);
        dev->VSSetConstantBuffers(0, 1, &vcb);
        dev->PSSetConstantBuffers(0, 1, &pcb);
        ID3D10ShaderResourceView* srvs[16] = {};
        for (unsigned int i = 0; i < desc->texture_count; i++)
            srvs[i] = (ID3D10ShaderResourceView*)desc->textures[i];
        if (desc->texture_count)
            dev->PSSetShaderResources(0, desc->texture_count, srvs);
        if (g_Samplers[1][0])
            dev->PSSetSamplers(0, 1, &g_Samplers[1][0]);
        const float factor[4] = { 0, 0, 0, 0 };
        dev->OMSetDepthStencilState(depth_state, 0);
        dev->OMSetBlendState(blend_state, factor, 0xffffffff);
        dev->RSSetState(raster_state);
        dev->DrawIndexed(desc->index_count, 0, 0);

        // Unbind inputs so the textures can be render targets later.
        ID3D10ShaderResourceView* none[16] = {};
        if (desc->texture_count)
            dev->PSSetShaderResources(0, desc->texture_count, none);

        // Direct3D 10 keeps no reference on what is bound: unbound before it is released.
        ID3D10Buffer* no_cb = NULL;
        dev->VSSetConstantBuffers(0, 1, &no_cb);
        dev->PSSetConstantBuffers(0, 1, &no_cb);
        dev->OMSetDepthStencilState(NULL, 0);
        dev->OMSetBlendState(NULL, factor, 0xffffffff);
        dev->RSSetState(NULL);
    }
    IUnknown* const made[] = { depth_state, blend_state, raster_state, vcb, pcb };
    for (IUnknown* object : made)
        if (object)
            object->Release();
    return ok;
}

// shortcut: no direct draws (IMPLATFORM_GFX_SUPPORT_DIRECT_DRAW, _RENDER_TARGETS) on DX10; port DX11's when a DX10
// application needs them.

#endif // IM_GFX_DIRECTX10
