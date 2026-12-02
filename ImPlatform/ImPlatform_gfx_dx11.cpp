// dear imgui: Graphics API Abstraction - DirectX 11 Backend
// This handles D3D11 device creation, rendering, and presentation

#include "ImPlatform_Internal.h"

#ifdef IM_GFX_DIRECTX11

#include "../imgui/backends/imgui_impl_dx11.h"
#include <d3d11.h>
#include <d3dcompiler.h>
#include <dxgi.h>
#include <dxgi1_5.h>
#include <stdio.h>
#include <string.h>
#include <stdint.h>
#include <stdlib.h>

#ifdef _MSC_VER
#pragma comment(lib, "dxgi") // CreateDXGIFactory1 for adapter selection
#endif

// Global state
static ImPlatform_GfxData_DX11 g_GfxData = { 0 };
unsigned int g_ImPlatform_BackbufferW = 0;
unsigned int g_ImPlatform_BackbufferH = 0;

// Render texture tracking (SRV ↔ RTV pairs)
struct ImPlatform_RTTracking_DX11 {
    ID3D11ShaderResourceView*  pSRV;
    ID3D11RenderTargetView*    pRTV;
    ID3D11DepthStencilView*    pDSV;    // Optional (ImPlatform_CreateRenderTextureWithDepth).
    unsigned int               width, height;
    ImPlatform_RTTracking_DX11* next;
};
static ImPlatform_RTTracking_DX11* g_RTTrackingHead = NULL;

// Render-target stack (Push/PopRenderTarget; Begin/EndRenderToTexture use it too)
struct ImPlatform_SavedTarget_DX11 {
    ID3D11RenderTargetView* pRTV;
    ID3D11DepthStencilView* pDSV;
    D3D11_VIEWPORT          viewport;
    D3D11_RECT              scissor;
};
static ImPlatform_SavedTarget_DX11 g_TargetStack[8] = {};
static int                         g_TargetDepth = 0;

// ImPlatform_DrawQuadNow resources (created on first use)
static ID3D11Buffer* g_QuadVB = NULL;
static ID3D11Buffer* g_QuadIB = NULL;
static ID3D11Buffer* g_QuadCB = NULL;
// ImPlatform_CopyCurrentTarget: resolve target for MSAA render targets
static ID3D11Texture2D* g_ResolveTex = NULL;

// Storage texture tracking (SRV <-> UAV pairs)
struct ImPlatform_StorageTracking_DX11 {
    ID3D11ShaderResourceView*  pSRV;
    ID3D11UnorderedAccessView* pUAV;
    ImPlatform_StorageTracking_DX11* next;
};
static ImPlatform_StorageTracking_DX11* g_StorageTrackingHead = NULL;

// Sampler table: [filter][wrap] — filter: 0=Nearest,1=Linear  wrap: 0=Clamp,1=Repeat,2=Mirror
static ID3D11SamplerState* g_Samplers[2][3]  = {};
static ID3D11SamplerState* g_SamplerStack[8] = {};
static int                 g_SamplerDepth    = 0;

// HDR output (ImPlatform_SetHdr): while it runs, pRenderTargetView is the UI plane's and the swap chain's view is apart
static ImPlatform_HdrOutput      g_HdrOutput = ImPlatform_HdrOutput_Off;
static ImPlatform_HdrConstants   g_HdrConstants = {};
static ID3D11RenderTargetView*   g_HdrSwapRTV = NULL;
static ID3D11ShaderResourceView* g_HdrUiSRV = NULL;
static ImTextureID               g_HdrContent = NULL;       // A render texture, so ImPlatform_PushRenderTarget takes it
static ID3D11VertexShader*       g_HdrVS = NULL;
static ID3D11PixelShader*        g_HdrPS = NULL;
static ID3D11Buffer*             g_HdrCB = NULL;
static HWND                      g_SwapChainWindow = NULL;
static UINT                      g_SwapChainFlags = 0;       // DXGI_SWAP_CHAIN_FLAG_ALLOW_TEARING where the system has it
static void ImPlatform_DX11_CreateHdrPlanes(UINT width, UINT height);

// Helper functions
static void CreateRenderTarget()
{
    ID3D11Texture2D* pBackBuffer = NULL;
    g_GfxData.pSwapChain->GetBuffer(0, __uuidof(ID3D11Texture2D), (void**)&pBackBuffer);
    if (pBackBuffer)
    {
        g_GfxData.pDevice->CreateRenderTargetView(pBackBuffer, NULL, g_HdrOutput != ImPlatform_HdrOutput_Off ? &g_HdrSwapRTV : &g_GfxData.pRenderTargetView);

        // Update stored backbuffer size
        D3D11_TEXTURE2D_DESC bbDesc;
        pBackBuffer->GetDesc(&bbDesc);
        g_ImPlatform_BackbufferW = bbDesc.Width;
        g_ImPlatform_BackbufferH = bbDesc.Height;

        pBackBuffer->Release();
        if (g_HdrOutput != ImPlatform_HdrOutput_Off)
            ImPlatform_DX11_CreateHdrPlanes(bbDesc.Width, bbDesc.Height);
    }
}

static void CleanupRenderTarget()
{
    if (g_GfxData.pRenderTargetView)
    {
        g_GfxData.pRenderTargetView->Release();
        g_GfxData.pRenderTargetView = NULL;
    }
    if (g_HdrSwapRTV)  { g_HdrSwapRTV->Release(); g_HdrSwapRTV = NULL; }
    if (g_HdrUiSRV)    { g_HdrUiSRV->Release();   g_HdrUiSRV = NULL; }
    if (g_HdrContent)  { ImPlatform_DestroyTexture(g_HdrContent); g_HdrContent = NULL; }
}

// A windowed present without vsync still waits for the display unless the flip model swap chain allows tearing
// (Windows 10 1709 and later, with a driver that has it)
static UINT ImPlatform_DX11_TearingFlag()
{
    IDXGIFactory5* factory = NULL;
    BOOL tearing = FALSE;
    if (SUCCEEDED(CreateDXGIFactory1(IID_PPV_ARGS(&factory))))
    {
        if (FAILED(factory->CheckFeatureSupport(DXGI_FEATURE_PRESENT_ALLOW_TEARING, &tearing, sizeof(tearing))))
            tearing = FALSE;
        factory->Release();
    }
    return tearing ? (UINT)DXGI_SWAP_CHAIN_FLAG_ALLOW_TEARING : 0u;
}

// Internal API - Create DX11 device
bool ImPlatform_Gfx_CreateDevice_DX11(void* hWnd, ImPlatform_GfxData_DX11* pData)
{
    HWND hwnd = (HWND)hWnd;
    g_SwapChainWindow = hwnd;
    g_SwapChainFlags = ImPlatform_DX11_TearingFlag();

    // Setup swap chain
    DXGI_SWAP_CHAIN_DESC sd;
    ZeroMemory(&sd, sizeof(sd));
    sd.BufferCount = 2;
    sd.BufferDesc.Width = 0;
    sd.BufferDesc.Height = 0;
    sd.BufferDesc.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
    sd.BufferDesc.RefreshRate.Numerator = 60;
    sd.BufferDesc.RefreshRate.Denominator = 1;
    sd.Flags = g_SwapChainFlags;
    sd.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT;
    sd.OutputWindow = hwnd;
    sd.SampleDesc.Count = 1;
    sd.SampleDesc.Quality = 0;
    sd.Windowed = TRUE;
    sd.SwapEffect = DXGI_SWAP_EFFECT_FLIP_DISCARD;     // Flip model: tearing without vsync, and HDR, need it

    UINT createDeviceFlags = 0;
    //createDeviceFlags |= D3D11_CREATE_DEVICE_DEBUG;

    D3D_FEATURE_LEVEL featureLevel;
    const D3D_FEATURE_LEVEL featureLevelArray[2] = { D3D_FEATURE_LEVEL_11_0, D3D_FEATURE_LEVEL_10_0, };

    ID3D11Device* pDevice = NULL;
    ID3D11DeviceContext* pDeviceContext = NULL;
    IDXGISwapChain* pSwapChain = NULL;

    // Prefer the adapter with the most dedicated VRAM instead of the OS
    // default. On hybrid laptops the default is the integrated GPU, and the
    // Intel Iris Xe D3D11 UMD (igd10um64xe.dll 30.0.101.1660) corrupts its own
    // heap under sustained texture churn with a debug-layer-clean API stream:
    // its worker thread runs `rep stosb` with a size read from a freed heap
    // block (0xC0000005 WRITE at a heap commit frontier / 0xC0000374),
    // reproduced by the_flow's flow_diff UI-test suite and gone on the same
    // stream against the discrete adapter. Picking the biggest-VRAM adapter
    // matches the compute backend's selection policy and routes the UI off
    // the buggy UMD wherever a discrete GPU exists; single-GPU machines keep
    // the previous behavior. IMPLATFORM_UI_ADAPTER=<index> forces a specific
    // DXGI adapter (for tests or to opt back into the default).
    IDXGIAdapter* pPreferredAdapter = NULL;
    {
        IDXGIFactory1* pFactory = NULL;
        if (SUCCEEDED(CreateDXGIFactory1(__uuidof(IDXGIFactory1), (void**)&pFactory)) && pFactory)
        {
            char const* forced_env = getenv("IMPLATFORM_UI_ADAPTER");
            if (forced_env)
            {
                if (FAILED(pFactory->EnumAdapters((UINT)atoi(forced_env), &pPreferredAdapter)))
                    pPreferredAdapter = NULL;
            }
            else
            {
                SIZE_T best_vram = 0;
                UINT best_index = 0;
                bool have_best = false;
                IDXGIAdapter* pAdapter = NULL;
                for (UINT i = 0; pFactory->EnumAdapters(i, &pAdapter) != DXGI_ERROR_NOT_FOUND; ++i)
                {
                    DXGI_ADAPTER_DESC desc = {};
                    if (SUCCEEDED(pAdapter->GetDesc(&desc)) &&
                        desc.DedicatedVideoMemory > best_vram)
                    {
                        best_vram = desc.DedicatedVideoMemory;
                        best_index = i;
                        have_best = true;
                    }
                    pAdapter->Release();
                    pAdapter = NULL;
                }
                if (have_best)
                    if (FAILED(pFactory->EnumAdapters(best_index, &pPreferredAdapter)))
                        pPreferredAdapter = NULL;
            }
            if (pPreferredAdapter)
            {
                DXGI_ADAPTER_DESC desc = {};
                pPreferredAdapter->GetDesc(&desc);
                fprintf(stderr, "[ImPlatform] D3D11 UI adapter: %ls (%zu MB dedicated VRAM)\n",
                        desc.Description, (size_t)(desc.DedicatedVideoMemory >> 20));
            }
            pFactory->Release();
        }
    }

    HRESULT res = D3D11CreateDeviceAndSwapChain(
        pPreferredAdapter,
        pPreferredAdapter ? D3D_DRIVER_TYPE_UNKNOWN : D3D_DRIVER_TYPE_HARDWARE,
        NULL,
        createDeviceFlags,
        featureLevelArray,
        2,
        D3D11_SDK_VERSION,
        &sd,
        &pSwapChain,
        &pDevice,
        &featureLevel,
        &pDeviceContext);
    if (pPreferredAdapter)
    {
        // If creation on the preferred adapter failed for any reason, fall
        // back to the previous default-adapter behavior (whose own
        // DXGI_ERROR_UNSUPPORTED still reaches the WARP fallback below).
        if (res != S_OK)
        {
            res = D3D11CreateDeviceAndSwapChain(
                NULL,
                D3D_DRIVER_TYPE_HARDWARE,
                NULL,
                createDeviceFlags,
                featureLevelArray,
                2,
                D3D11_SDK_VERSION,
                &sd,
                &pSwapChain,
                &pDevice,
                &featureLevel,
                &pDeviceContext);
        }
        pPreferredAdapter->Release();
    }

    // Try WARP software driver if hardware is not available
    if (res == DXGI_ERROR_UNSUPPORTED)
    {
        res = D3D11CreateDeviceAndSwapChain(
            NULL,
            D3D_DRIVER_TYPE_WARP,
            NULL,
            createDeviceFlags,
            featureLevelArray,
            2,
            D3D11_SDK_VERSION,
            &sd,
            &pSwapChain,
            &pDevice,
            &featureLevel,
            &pDeviceContext);
    }

    if (res != S_OK)
        return false;

    // Disable DXGI's default Alt+Enter fullscreen behavior.
    // - It does not work properly with multiple viewports.
    // - This must be done for all windows associated to the device. The DX11 backend does this automatically for secondary viewports that it creates.
    IDXGIFactory* pSwapChainFactory;
    if (SUCCEEDED(pSwapChain->GetParent(IID_PPV_ARGS(&pSwapChainFactory))))
    {
        pSwapChainFactory->MakeWindowAssociation(hwnd, DXGI_MWA_NO_ALT_ENTER);
        pSwapChainFactory->Release();
    }

    pData->pDevice = pDevice;
    pData->pDeviceContext = pDeviceContext;
    pData->pSwapChain = pSwapChain;
    pData->bSwapChainOccluded = false;
    pData->uResizeWidth = 0;
    pData->uResizeHeight = 0;

    CreateRenderTarget();
    return true;
}

// Internal API - Cleanup DX11 device
void ImPlatform_Gfx_CleanupDevice_DX11(ImPlatform_GfxData_DX11* pData)
{
    CleanupRenderTarget();
    if (g_HdrVS) { g_HdrVS->Release(); g_HdrVS = NULL; }
    if (g_HdrPS) { g_HdrPS->Release(); g_HdrPS = NULL; }
    if (g_HdrCB) { g_HdrCB->Release(); g_HdrCB = NULL; }
    if (g_HdrOutput != ImPlatform_HdrOutput_Off)
        g_ImPlatform_HdrChanged = true;     // A new device starts without the planes: they come back on its first check
    g_HdrOutput = ImPlatform_HdrOutput_Off;

    if (pData->pSwapChain)
    {
        pData->pSwapChain->Release();
        pData->pSwapChain = NULL;
    }
    if (pData->pDeviceContext)
    {
        pData->pDeviceContext->Release();
        pData->pDeviceContext = NULL;
    }
    if (pData->pDevice)
    {
        pData->pDevice->Release();
        pData->pDevice = NULL;
    }
}

// Internal API - Resize handling
void ImPlatform_Gfx_OnResize_DX11(ImPlatform_GfxData_DX11* pData, unsigned int uWidth, unsigned int uHeight)
{
    pData->uResizeWidth = uWidth;
    pData->uResizeHeight = uHeight;
}

// Internal API - Get DX11 gfx data
ImPlatform_GfxData_DX11* ImPlatform_Gfx_GetData_DX11(void)
{
    return &g_GfxData;
}

// ImPlatform API - InitGfxAPI
IMPLATFORM_API bool ImPlatform_InitGfxAPI(void)
{
#ifdef _WIN32
    HWND hWnd = ImPlatform_App_GetHWND();
    if (!ImPlatform_Gfx_CreateDevice_DX11(hWnd, &g_GfxData))
    {
        ImPlatform_Gfx_CleanupDevice_DX11(&g_GfxData);
        return false;
    }
    return true;
#else
    return false;
#endif
}

// ImPlatform API - InitPlatform (gfx-specific part)
// This is called after InitPlatform in app backend
// We need to declare it here but the app backend calls ImGui_ImplWin32_Init first
// Then we need to init our graphics backend
bool ImPlatform_InitGfx_Internal_DX11(void)
{
    if (!ImGui_ImplDX11_Init(g_GfxData.pDevice, g_GfxData.pDeviceContext))
        return false;

    // Pre-create all filter×wrap sampler combinations
    static const D3D11_FILTER      kFilters[2] = { D3D11_FILTER_MIN_MAG_MIP_POINT, D3D11_FILTER_MIN_MAG_MIP_LINEAR };
    static const D3D11_TEXTURE_ADDRESS_MODE kAddr[3] = { D3D11_TEXTURE_ADDRESS_CLAMP, D3D11_TEXTURE_ADDRESS_WRAP, D3D11_TEXTURE_ADDRESS_MIRROR };
    for (int f = 0; f < 2; ++f)
    for (int w = 0; w < 3; ++w)
    {
        D3D11_SAMPLER_DESC sd = {};
        sd.Filter         = kFilters[f];
        sd.AddressU       = kAddr[w];
        sd.AddressV       = kAddr[w];
        sd.AddressW       = D3D11_TEXTURE_ADDRESS_CLAMP;
        sd.ComparisonFunc = D3D11_COMPARISON_NEVER;
        sd.MaxLOD         = D3D11_FLOAT32_MAX;
        g_GfxData.pDevice->CreateSamplerState(&sd, &g_Samplers[f][w]);
    }

    return true;
}

// ImPlatform API - InitGfx
static bool g_P11_DeviceReady = false;     // ImPlatform_InitGfx succeeded and no shutdown since.

IMPLATFORM_API bool ImPlatform_InitGfx(void)
{
    g_P11_DeviceReady = ImPlatform_InitGfx_Internal_DX11();
    return g_P11_DeviceReady;
}

static void ImPlatform_DX11_ApplyHdr();
static void ImPlatform_DX11_HdrPass();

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

    if (g_ImPlatform_HdrChanged)
    {
        g_ImPlatform_HdrChanged = false;
        ImPlatform_DX11_ApplyHdr();
    }

    // Handle window resize
    if (g_GfxData.uResizeWidth != 0 && g_GfxData.uResizeHeight != 0)
    {
        CleanupRenderTarget();
        g_GfxData.pDeviceContext->OMSetRenderTargets(0, NULL, NULL);    // No view of the buffers stays bound
        g_GfxData.pSwapChain->ResizeBuffers(0, g_GfxData.uResizeWidth, g_GfxData.uResizeHeight, DXGI_FORMAT_UNKNOWN, g_SwapChainFlags);
        g_GfxData.uResizeWidth = g_GfxData.uResizeHeight = 0;
        CreateRenderTarget();
    }

    return true;
}

// ImPlatform API - GfxAPINewFrame
IMPLATFORM_API void ImPlatform_GfxAPINewFrame(void)
{
    ImGui_ImplDX11_NewFrame();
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

    g_GfxData.pDeviceContext->OMSetRenderTargets(1, &g_GfxData.pRenderTargetView, NULL);
    if (g_HdrOutput != ImPlatform_HdrOutput_Off)
    {
        // Both planes transparent: the final pass puts the clear color where neither covers
        memcpy(g_HdrConstants.clear, clear_color_with_alpha, sizeof(clear_color_with_alpha));
        const float transparent[4] = { 0, 0, 0, 0 };
        g_GfxData.pDeviceContext->ClearRenderTargetView(g_GfxData.pRenderTargetView, transparent);
        for (ImPlatform_RTTracking_DX11* entry = g_RTTrackingHead; entry; entry = entry->next)
            if (entry->pSRV == (ID3D11ShaderResourceView*)g_HdrContent)
                g_GfxData.pDeviceContext->ClearRenderTargetView(entry->pRTV, transparent);
        return true;
    }
    g_GfxData.pDeviceContext->ClearRenderTargetView(g_GfxData.pRenderTargetView, clear_color_with_alpha);
    return true;
}

// Render pass queued by ImPlatform_QueueRenderPass(), run at the start of ImPlatform_GfxAPIRender()
static ImTextureID g_PassTarget = NULL;
static ImDrawData* g_PassDrawData = NULL;
static bool        g_PassClear = false;
static void        ImPlatform_RunRenderPass();

// ImPlatform API - GfxAPIRender
IMPLATFORM_API bool ImPlatform_GfxAPIRender(ImVec4 const vClearColor)
{
    (void)vClearColor; // Not used for DX11
    ImPlatform_RunRenderPass();
    ImGui_ImplDX11_RenderDrawData(ImGui::GetDrawData());
    if (g_HdrOutput != ImPlatform_HdrOutput_Off)
        ImPlatform_DX11_HdrPass();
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
    const UINT tearing = !g_VSync && (g_SwapChainFlags & DXGI_SWAP_CHAIN_FLAG_ALLOW_TEARING) ? DXGI_PRESENT_ALLOW_TEARING : 0;
    HRESULT hr = g_GfxData.pSwapChain->Present(g_VSync ? 1 : 0, tearing);
    g_GfxData.bSwapChainOccluded = (hr == DXGI_STATUS_OCCLUDED);
    return true;
}

// ImPlatform API - ShutdownGfxAPI
static void ImPlatform_DX11_ReleaseStreamBuffers();
IMPLATFORM_API void ImPlatform_ShutdownGfxAPI(void)
{
    g_P11_DeviceReady = false;
    ImPlatform_DX11_ReleaseStreamBuffers();
}

// ImPlatform API - ShutdownWindow (gfx-specific part)
IMPLATFORM_API void ImPlatform_ShutdownWindow(void)
{
    g_P11_DeviceReady = false;
    for (int f = 0; f < 2; ++f)
        for (int w = 0; w < 3; ++w)
            if (g_Samplers[f][w]) { g_Samplers[f][w]->Release(); g_Samplers[f][w] = nullptr; }
    if (g_QuadVB)     { g_QuadVB->Release();     g_QuadVB = nullptr; }
    if (g_QuadIB)     { g_QuadIB->Release();     g_QuadIB = nullptr; }
    if (g_QuadCB)     { g_QuadCB->Release();     g_QuadCB = nullptr; }
    if (g_ResolveTex) { g_ResolveTex->Release(); g_ResolveTex = nullptr; }
    ImGui_ImplDX11_Shutdown();
    ImPlatform_Gfx_CleanupDevice_DX11(&g_GfxData);
}

// ============================================================================
// Texture Creation API - DirectX 11 Implementation
// ============================================================================

// Helper to get D3D11 format from ImPlatform format
static DXGI_FORMAT ImPlatform_GetD3D11Format(ImPlatform_PixelFormat format, int* out_bytes_per_pixel)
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
        // D3D11 doesn't have RGB8, use RGBA8 instead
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

IMPLATFORM_API ImTextureID ImPlatform_CreateTexture(const void* pixel_data, const ImPlatform_TextureDesc* desc)
{
    if (!desc || !pixel_data || !g_GfxData.pDevice)
        return NULL;

    int bytes_per_pixel;
    DXGI_FORMAT format = ImPlatform_GetD3D11Format(desc->format, &bytes_per_pixel);

    // Create texture
    D3D11_TEXTURE2D_DESC tex_desc;
    ZeroMemory(&tex_desc, sizeof(tex_desc));
    tex_desc.Width = desc->width;
    tex_desc.Height = desc->height;
    tex_desc.MipLevels = 1;
    tex_desc.ArraySize = 1;
    tex_desc.Format = format;
    tex_desc.SampleDesc.Count = 1;
    tex_desc.Usage = D3D11_USAGE_DEFAULT;
    tex_desc.BindFlags = D3D11_BIND_SHADER_RESOURCE;
    tex_desc.CPUAccessFlags = 0;

    D3D11_SUBRESOURCE_DATA subResource;
    subResource.pSysMem = pixel_data;
    subResource.SysMemPitch = desc->width * bytes_per_pixel;
    subResource.SysMemSlicePitch = 0;

    ID3D11Texture2D* pTexture = NULL;
    HRESULT hr = g_GfxData.pDevice->CreateTexture2D(&tex_desc, &subResource, &pTexture);
    if (FAILED(hr) || !pTexture)
        return NULL;

    // Create shader resource view
    D3D11_SHADER_RESOURCE_VIEW_DESC srv_desc;
    ZeroMemory(&srv_desc, sizeof(srv_desc));
    srv_desc.Format = format;
    srv_desc.ViewDimension = D3D11_SRV_DIMENSION_TEXTURE2D;
    srv_desc.Texture2D.MipLevels = tex_desc.MipLevels;
    srv_desc.Texture2D.MostDetailedMip = 0;

    ID3D11ShaderResourceView* pSRV = NULL;
    hr = g_GfxData.pDevice->CreateShaderResourceView(pTexture, &srv_desc, &pSRV);
    pTexture->Release();

    if (FAILED(hr) || !pSRV)
        return NULL;

    // Note: Filtering and wrapping are set via samplers in D3D11, not per-texture
    // The renderer backend manages sampler states

    return (ImTextureID)pSRV;
}

// ------------------- 3D Texture (D3D11 native) -------------------
IMPLATFORM_API ImPlatform_TextureDesc3D ImPlatform_TextureDesc3D_Default(
    unsigned int width, unsigned int height, unsigned int depth)
{
    ImPlatform_TextureDesc3D d;
    d.width = width; d.height = height; d.depth = depth;
    d.format = ImPlatform_PixelFormat_RGBA8;
    d.min_filter = ImPlatform_TextureFilter_Linear;
    d.mag_filter = ImPlatform_TextureFilter_Linear;
    d.wrap_u = ImPlatform_TextureWrap_Clamp;
    d.wrap_v = ImPlatform_TextureWrap_Clamp;
    d.wrap_w = ImPlatform_TextureWrap_Clamp;
    return d;
}

IMPLATFORM_API bool ImPlatform_SupportsTexture3D(void) { return true; }

IMPLATFORM_API ImTextureID ImPlatform_CreateTexture3D(const void* voxel_data,
                                                      const ImPlatform_TextureDesc3D* desc)
{
    if (!desc || !voxel_data || !g_GfxData.pDevice) return NULL;
    int bytes_per_pixel = 0;
    DXGI_FORMAT format = ImPlatform_GetD3D11Format(desc->format, &bytes_per_pixel);

    D3D11_TEXTURE3D_DESC td;
    ZeroMemory(&td, sizeof(td));
    td.Width = desc->width;
    td.Height = desc->height;
    td.Depth = desc->depth;
    td.MipLevels = 1;
    td.Format = format;
    td.Usage = D3D11_USAGE_DEFAULT;
    td.BindFlags = D3D11_BIND_SHADER_RESOURCE;
    td.CPUAccessFlags = 0;

    D3D11_SUBRESOURCE_DATA sub;
    sub.pSysMem = voxel_data;
    sub.SysMemPitch = desc->width * bytes_per_pixel;
    sub.SysMemSlicePitch = desc->width * desc->height * bytes_per_pixel;

    ID3D11Texture3D* pTex = NULL;
    HRESULT hr = g_GfxData.pDevice->CreateTexture3D(&td, &sub, &pTex);
    if (FAILED(hr) || !pTex) return NULL;

    D3D11_SHADER_RESOURCE_VIEW_DESC sv;
    ZeroMemory(&sv, sizeof(sv));
    sv.Format = format;
    sv.ViewDimension = D3D11_SRV_DIMENSION_TEXTURE3D;
    sv.Texture3D.MipLevels = 1;
    sv.Texture3D.MostDetailedMip = 0;

    ID3D11ShaderResourceView* pSRV = NULL;
    hr = g_GfxData.pDevice->CreateShaderResourceView(pTex, &sv, &pSRV);
    pTex->Release();
    if (FAILED(hr) || !pSRV) return NULL;
    return (ImTextureID)pSRV;
}

IMPLATFORM_API bool ImPlatform_UpdateTexture(ImTextureID texture_id, const void* pixel_data,
                                              unsigned int x, unsigned int y,
                                              unsigned int width, unsigned int height)
{
    if (!texture_id || !pixel_data || !g_GfxData.pDeviceContext)
        return false;

    ID3D11ShaderResourceView* pSRV = (ID3D11ShaderResourceView*)texture_id;

    // Get the underlying texture
    ID3D11Resource* pResource = NULL;
    pSRV->GetResource(&pResource);
    if (!pResource)
        return false;

    ID3D11Texture2D* pTexture = NULL;
    HRESULT hr = pResource->QueryInterface(__uuidof(ID3D11Texture2D), (void**)&pTexture);
    pResource->Release();

    if (FAILED(hr) || !pTexture)
        return false;

    // Get texture description to determine format
    D3D11_TEXTURE2D_DESC desc;
    pTexture->GetDesc(&desc);

    // Calculate bytes per pixel from format
    int bytes_per_pixel = 4; // Default to RGBA8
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
    D3D11_BOX box;
    box.left = x;
    box.right = x + width;
    box.top = y;
    box.bottom = y + height;
    box.front = 0;
    box.back = 1;

    g_GfxData.pDeviceContext->UpdateSubresource(pTexture, 0, &box, pixel_data, width * bytes_per_pixel, 0);

    pTexture->Release();
    return true;
}

IMPLATFORM_API ImTextureID ImPlatform_CreateRenderTexture(const ImPlatform_TextureDesc* desc)
{
    if (!desc || !g_GfxData.pDevice)
        return NULL;

    int bytes_per_pixel;
    DXGI_FORMAT format = ImPlatform_GetD3D11Format(desc->format, &bytes_per_pixel);

    D3D11_TEXTURE2D_DESC tex_desc = {};
    tex_desc.Width = desc->width;
    tex_desc.Height = desc->height;
    tex_desc.MipLevels = 1;
    tex_desc.ArraySize = 1;
    tex_desc.Format = format;
    tex_desc.SampleDesc.Count = 1;
    tex_desc.Usage = D3D11_USAGE_DEFAULT;
    tex_desc.BindFlags = D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_RENDER_TARGET;

    ID3D11Texture2D* pTexture = NULL;
    HRESULT hr = g_GfxData.pDevice->CreateTexture2D(&tex_desc, NULL, &pTexture);
    if (FAILED(hr) || !pTexture)
        return NULL;

    D3D11_SHADER_RESOURCE_VIEW_DESC srv_desc = {};
    srv_desc.Format = format;
    srv_desc.ViewDimension = D3D11_SRV_DIMENSION_TEXTURE2D;
    srv_desc.Texture2D.MipLevels = 1;

    ID3D11ShaderResourceView* pSRV = NULL;
    hr = g_GfxData.pDevice->CreateShaderResourceView(pTexture, &srv_desc, &pSRV);
    if (FAILED(hr) || !pSRV) { pTexture->Release(); return NULL; }

    D3D11_RENDER_TARGET_VIEW_DESC rtv_desc = {};
    rtv_desc.Format = format;
    rtv_desc.ViewDimension = D3D11_RTV_DIMENSION_TEXTURE2D;

    ID3D11RenderTargetView* pRTV = NULL;
    hr = g_GfxData.pDevice->CreateRenderTargetView(pTexture, &rtv_desc, &pRTV);
    pTexture->Release();
    if (FAILED(hr) || !pRTV) { pSRV->Release(); return NULL; }

    // Track the pair
    ImPlatform_RTTracking_DX11* entry = new ImPlatform_RTTracking_DX11();
    entry->pSRV = pSRV;
    entry->pRTV = pRTV;
    entry->width = desc->width;
    entry->height = desc->height;
    entry->next = g_RTTrackingHead;
    g_RTTrackingHead = entry;

    return (ImTextureID)pSRV;
}

IMPLATFORM_API bool ImPlatform_PushRenderTarget(ImTextureID texture, bool clear)
{
    if (!texture || !g_GfxData.pDeviceContext || g_TargetDepth >= IM_COUNTOF(g_TargetStack))
        return false;

    ID3D11ShaderResourceView* pSRV = (ID3D11ShaderResourceView*)texture;
    ImPlatform_RTTracking_DX11* entry = g_RTTrackingHead;
    while (entry) { if (entry->pSRV == pSRV) break; entry = entry->next; }
    if (!entry) return false;

    // Save the current target, viewport and scissor
    ImPlatform_SavedTarget_DX11& saved = g_TargetStack[g_TargetDepth++];
    UINT numViewports = 1, numScissors = 1;
    g_GfxData.pDeviceContext->OMGetRenderTargets(1, &saved.pRTV, &saved.pDSV);
    g_GfxData.pDeviceContext->RSGetViewports(&numViewports, &saved.viewport);
    g_GfxData.pDeviceContext->RSGetScissorRects(&numScissors, &saved.scissor);

    // A texture bound as a shader input cannot be a render target (D3D11 validation)
    ID3D11ShaderResourceView* nullSRVs[8] = {};
    g_GfxData.pDeviceContext->PSSetShaderResources(0, 8, nullSRVs);

    // New render target and its depth buffer (ImPlatform_CreateRenderTextureWithDepth), cleared to far
    g_GfxData.pDeviceContext->OMSetRenderTargets(1, &entry->pRTV, entry->pDSV);
    if (entry->pDSV)
        g_GfxData.pDeviceContext->ClearDepthStencilView(entry->pDSV, D3D11_CLEAR_DEPTH, 1.0f, 0);
    D3D11_VIEWPORT vp = {};
    vp.Width = (float)entry->width;
    vp.Height = (float)entry->height;
    vp.MaxDepth = 1.0f;
    g_GfxData.pDeviceContext->RSSetViewports(1, &vp);
    D3D11_RECT scissor = { 0, 0, (LONG)entry->width, (LONG)entry->height };
    g_GfxData.pDeviceContext->RSSetScissorRects(1, &scissor);

    if (clear)
    {
        float clearColor[4] = { 0, 0, 0, 0 };
        g_GfxData.pDeviceContext->ClearRenderTargetView(entry->pRTV, clearColor);
    }
    return true;
}

IMPLATFORM_API void ImPlatform_PopRenderTarget(void)
{
    if (!g_GfxData.pDeviceContext || g_TargetDepth <= 0)
        return;
    ImPlatform_SavedTarget_DX11& saved = g_TargetStack[--g_TargetDepth];
    g_GfxData.pDeviceContext->OMSetRenderTargets(1, &saved.pRTV, saved.pDSV);
    g_GfxData.pDeviceContext->RSSetViewports(1, &saved.viewport);
    g_GfxData.pDeviceContext->RSSetScissorRects(1, &saved.scissor);
    if (saved.pRTV)
        saved.pRTV->Release();
    if (saved.pDSV)
        saved.pDSV->Release();
    saved.pRTV = NULL;
    saved.pDSV = NULL;
}

IMPLATFORM_API ImPlatform_PixelFormat ImPlatform_GetRenderPassFormat(void) { return ImPlatform_PixelFormat_RGBA8; }

IMPLATFORM_API bool ImPlatform_QueueRenderPass(ImTextureID target, ImDrawData* draw_data, bool clear)
{
    ImPlatform_RTTracking_DX11* entry = g_RTTrackingHead;
    while (entry && entry->pSRV != (ID3D11ShaderResourceView*)target)
        entry = entry->next;
    if (!entry || !draw_data)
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
    ImPlatform_RTTracking_DX11* entry = g_RTTrackingHead;
    while (entry && entry->pSRV != (ID3D11ShaderResourceView*)g_PassTarget)
        entry = entry->next;
    if (!draw_data)
        return;
    ImVector<ImVec4> clear_rects;
    ImPlatform_TakePassClearRects(entry ? entry->width : 0, entry ? entry->height : 0, &clear_rects);
    if (!entry)     // Destroyed since it was queued.
        return;
    ID3D11DeviceContext* ctx = g_GfxData.pDeviceContext;
    ID3D11ShaderResourceView* nullSRV = NULL;
    ctx->PSSetShaderResources(0, 1, &nullSRV);      // Not bound as an input while it is the target.
    ctx->OMSetRenderTargets(1, &entry->pRTV, NULL);
    if (g_PassClear)
    {
        const float transparent[4] = { 0, 0, 0, 0 };
        ctx->ClearRenderTargetView(entry->pRTV, transparent);
    }
    if (clear_rects.Size)       // Zeros copied in tiles: ClearRenderTargetView clears the whole view.
    {
        ID3D11Resource* resource = NULL;
        entry->pRTV->GetResource(&resource);
        const UINT tile = IMPLATFORM_PASS_CLEAR_TILE;
        for (const ImVec4& r : clear_rects)
            for (UINT y = (UINT)r.y; y < (UINT)r.w; y += tile)
                for (UINT x = (UINT)r.x; x < (UINT)r.z; x += tile)
                {
                    const D3D11_BOX box = { x, y, 0, x + tile < (UINT)r.z ? x + tile : (UINT)r.z, y + tile < (UINT)r.w ? y + tile : (UINT)r.w, 1 };
                    ctx->UpdateSubresource(resource, 0, &box, ImPlatform_PassClearZeros(), tile * 4, 0);
                }
        if (resource)
            resource->Release();
    }
    if (draw_data->Textures == NULL)
        draw_data->Textures = &ImGui::GetPlatformIO().Textures;     // The frame's texture updates, before they are drawn.
    ImPlatform_RenderPassLists(draw_data, [](ImDrawData* d) { ImGui_ImplDX11_RenderDrawData(d); });     // Viewport and projection from the draw data.
    ctx->OMSetRenderTargets(1, &g_GfxData.pRenderTargetView, NULL);
}

static ID3D11BlendState* g_PremultipliedBlend = NULL;
static ID3D11BlendState* g_BlendStack[8] = {};
static int               g_BlendDepth = 0;

IMPLATFORM_API void ImPlatform_PushPremultipliedAlpha(ImDrawList* draw)
{
    if (!g_PremultipliedBlend && g_GfxData.pDevice)
    {
        D3D11_BLEND_DESC desc = {};
        desc.RenderTarget[0].BlendEnable = TRUE;
        desc.RenderTarget[0].SrcBlend = D3D11_BLEND_ONE;
        desc.RenderTarget[0].DestBlend = D3D11_BLEND_INV_SRC_ALPHA;
        desc.RenderTarget[0].BlendOp = D3D11_BLEND_OP_ADD;
        desc.RenderTarget[0].SrcBlendAlpha = D3D11_BLEND_ONE;
        desc.RenderTarget[0].DestBlendAlpha = D3D11_BLEND_INV_SRC_ALPHA;
        desc.RenderTarget[0].BlendOpAlpha = D3D11_BLEND_OP_ADD;
        desc.RenderTarget[0].RenderTargetWriteMask = D3D11_COLOR_WRITE_ENABLE_ALL;
        g_GfxData.pDevice->CreateBlendState(&desc, &g_PremultipliedBlend);
    }
    ImDrawList* list = draw ? draw : ImGui::GetWindowDrawList();
    ImPlatform_ScopePush(list, -1);
    list->AddCallback([](const ImDrawList*, const ImDrawCmd*)
    {
        ID3D11BlendState* old = NULL;
        FLOAT factor[4];
        UINT mask;
        g_GfxData.pDeviceContext->OMGetBlendState(&old, factor, &mask);     // Adds a reference.
        if (g_BlendDepth < IM_COUNTOF(g_BlendStack))
            g_BlendStack[g_BlendDepth++] = old;
        else if (old)
            old->Release();
        const float zero[4] = { 0, 0, 0, 0 };
        g_GfxData.pDeviceContext->OMSetBlendState(g_PremultipliedBlend, zero, 0xffffffff);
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
        ID3D11BlendState* saved = g_BlendStack[--g_BlendDepth];
        const float zero[4] = { 0, 0, 0, 0 };
        g_GfxData.pDeviceContext->OMSetBlendState(saved, zero, 0xffffffff);
        if (saved)
            saved->Release();
    }, NULL);
}

IMPLATFORM_API bool ImPlatform_BeginRenderToTexture(ImTextureID texture) { return ImPlatform_PushRenderTarget(texture, true); }
IMPLATFORM_API void ImPlatform_EndRenderToTexture(void)                  { ImPlatform_PopRenderTarget(); }

// Texture behind the current render target view (AddRef'd), or NULL.
static ID3D11Texture2D* ImPlatform_GetCurrentTargetTexture_DX11()
{
    ID3D11RenderTargetView* pRTV = NULL;
    g_GfxData.pDeviceContext->OMGetRenderTargets(1, &pRTV, NULL);
    if (!pRTV)
        return NULL;
    ID3D11Resource* pRes = NULL;
    pRTV->GetResource(&pRes);
    pRTV->Release();
    if (!pRes)
        return NULL;
    ID3D11Texture2D* pTex = NULL;
    pRes->QueryInterface(__uuidof(ID3D11Texture2D), (void**)&pTex);
    pRes->Release();
    return pTex;
}

IMPLATFORM_API void ImPlatform_GetCurrentTargetSize(unsigned int* width, unsigned int* height)
{
    D3D11_TEXTURE2D_DESC desc = {};
    if (ID3D11Texture2D* pTex = g_GfxData.pDeviceContext ? ImPlatform_GetCurrentTargetTexture_DX11() : NULL)
    {
        pTex->GetDesc(&desc);
        pTex->Release();
    }
    if (width)  *width  = desc.Width;
    if (height) *height = desc.Height;
}

static inline int ImPlatform_Min3(int a, int b, int c) { int m = a < b ? a : b; return m < c ? m : c; }

IMPLATFORM_API bool ImPlatform_CopyCurrentTarget(ImTextureID dst, int src_x, int src_y, int w, int h, int dst_x, int dst_y)
{
    if (!dst || !g_GfxData.pDeviceContext)
        return false;
    ID3D11Texture2D* pSrc = ImPlatform_GetCurrentTargetTexture_DX11();
    if (!pSrc)
        return false;
    ID3D11Resource* pDstRes = NULL;
    ((ID3D11ShaderResourceView*)dst)->GetResource(&pDstRes);
    ID3D11Texture2D* pDst = NULL;
    if (pDstRes) { pDstRes->QueryInterface(__uuidof(ID3D11Texture2D), (void**)&pDst); pDstRes->Release(); }
    if (!pDst) { pSrc->Release(); return false; }

    D3D11_TEXTURE2D_DESC sd = {}, dd = {};
    pSrc->GetDesc(&sd);
    pDst->GetDesc(&dd);

    // Clip the rectangle to both surfaces
    if (src_x < 0) { w += src_x; dst_x -= src_x; src_x = 0; }
    if (src_y < 0) { h += src_y; dst_y -= src_y; src_y = 0; }
    if (dst_x < 0) { w += dst_x; src_x -= dst_x; dst_x = 0; }
    if (dst_y < 0) { h += dst_y; src_y -= dst_y; dst_y = 0; }
    w = ImPlatform_Min3(w, (int)sd.Width - src_x, (int)dd.Width - dst_x);
    h = ImPlatform_Min3(h, (int)sd.Height - src_y, (int)dd.Height - dst_y);
    bool copied = false;
    if (w > 0 && h > 0)
    {
        ID3D11Texture2D* pFrom = pSrc;
        if (sd.SampleDesc.Count > 1)
        {
            // MSAA target: resolve the whole surface first (cached per size / format)
            D3D11_TEXTURE2D_DESC rd = {};
            if (g_ResolveTex) g_ResolveTex->GetDesc(&rd);
            if (!g_ResolveTex || rd.Width != sd.Width || rd.Height != sd.Height || rd.Format != sd.Format)
            {
                if (g_ResolveTex) { g_ResolveTex->Release(); g_ResolveTex = NULL; }
                rd = sd;
                rd.SampleDesc.Count = 1; rd.SampleDesc.Quality = 0;
                rd.BindFlags = 0; rd.MiscFlags = 0; rd.CPUAccessFlags = 0;
                rd.Usage = D3D11_USAGE_DEFAULT;
                g_GfxData.pDevice->CreateTexture2D(&rd, NULL, &g_ResolveTex);
            }
            if (g_ResolveTex)
                g_GfxData.pDeviceContext->ResolveSubresource(g_ResolveTex, 0, pSrc, 0, sd.Format);
            pFrom = g_ResolveTex;
        }
        if (pFrom)
        {
            D3D11_BOX box = { (UINT)src_x, (UINT)src_y, 0, (UINT)(src_x + w), (UINT)(src_y + h), 1 };
            g_GfxData.pDeviceContext->CopySubresourceRegion(pDst, 0, (UINT)dst_x, (UINT)dst_y, 0, pFrom, 0, &box);
            copied = true;
        }
    }
    pDst->Release();
    pSrc->Release();
    return copied;
}

IMPLATFORM_API bool ImPlatform_CopyBackbuffer(ImTextureID dst)
{
    if (!dst || !g_GfxData.pRenderTargetView || !g_GfxData.pDeviceContext)
        return false;

    ID3D11Resource* pBackBuffer = NULL;     // With HDR planes, the UI plane: the format callers expect
    g_GfxData.pRenderTargetView->GetResource(&pBackBuffer);
    if (!pBackBuffer)
        return false;

    ID3D11ShaderResourceView* pDstSRV = (ID3D11ShaderResourceView*)dst;
    ID3D11Resource* pDstRes = NULL;
    pDstSRV->GetResource(&pDstRes);

    if (!pDstRes)
    {
        pBackBuffer->Release();
        return false;
    }

    g_GfxData.pDeviceContext->CopyResource(pDstRes, pBackBuffer);

    pDstRes->Release();
    pBackBuffer->Release();
    return true;
}

IMPLATFORM_API void ImPlatform_GetBackbufferSize(unsigned int* width, unsigned int* height)
{
    if (width)  *width  = g_ImPlatform_BackbufferW;
    if (height) *height = g_ImPlatform_BackbufferH;
}

IMPLATFORM_API bool ImPlatform_CopyTexture(ImTextureID dst, ImTextureID src)
{
    if (!dst || !src || !g_GfxData.pDeviceContext)
        return false;

    ID3D11ShaderResourceView* pDstSRV = (ID3D11ShaderResourceView*)dst;
    ID3D11ShaderResourceView* pSrcSRV = (ID3D11ShaderResourceView*)src;

    ID3D11Resource* pDstRes = NULL;
    ID3D11Resource* pSrcRes = NULL;
    pDstSRV->GetResource(&pDstRes);
    pSrcSRV->GetResource(&pSrcRes);

    if (!pDstRes || !pSrcRes)
    {
        if (pDstRes) pDstRes->Release();
        if (pSrcRes) pSrcRes->Release();
        return false;
    }

    g_GfxData.pDeviceContext->CopyResource(pDstRes, pSrcRes);

    pDstRes->Release();
    pSrcRes->Release();
    return true;
}

IMPLATFORM_API void ImPlatform_DestroyTexture(ImTextureID texture_id)
{
    if (!texture_id)
        return;

    ID3D11ShaderResourceView* pSRV = (ID3D11ShaderResourceView*)texture_id;
    for (ImPlatform_RTTracking_DX11** e = &g_RTTrackingHead; *e; e = &(*e)->next)
        if ((*e)->pSRV == pSRV)
        {
            ImPlatform_RTTracking_DX11* dead = *e;
            *e = dead->next;
            dead->pRTV->Release();
            if (dead->pDSV)
                dead->pDSV->Release();
            delete dead;
            break;
        }
    for (ImPlatform_StorageTracking_DX11** e = &g_StorageTrackingHead; *e; e = &(*e)->next)
        if ((*e)->pSRV == pSRV)
        {
            ImPlatform_StorageTracking_DX11* dead = *e;
            *e = dead->next;
            dead->pUAV->Release();
            delete dead;
            break;
        }
    pSRV->Release();
}

IMPLATFORM_API void ImPlatform_PushSamplerEx(ImDrawList* draw, ImPlatform_TextureFilter filter, ImPlatform_TextureWrap wrap)
{
    int f = (filter == ImPlatform_TextureFilter_Linear) ? 1 : 0;
    int w = (int)wrap;
    if (w < 0 || w > 2) w = 0;
    ID3D11SamplerState* s = g_Samplers[f][w];
    if (!s) return;

    ImDrawList* list = draw ? draw : ImGui::GetWindowDrawList();
    ImPlatform_ScopePush(list, ((int)filter << 8) | (int)wrap);
    list->AddCallback(
        [](const ImDrawList*, const ImDrawCmd* cmd) {
            auto* rs = static_cast<ImGui_ImplDX11_RenderState*>(
                ImGui::GetPlatformIO().Renderer_RenderState);
            if (!rs) return;
            ID3D11SamplerState* newS = static_cast<ID3D11SamplerState*>(cmd->UserCallbackData);
            // Save current sampler onto the stack
            ID3D11SamplerState* old = nullptr;
            rs->DeviceContext->PSGetSamplers(0, 1, &old); // adds a ref
            if (g_SamplerDepth < 8) g_SamplerStack[g_SamplerDepth++] = old;
            else if (old) old->Release();
            rs->DeviceContext->PSSetSamplers(0, 1, &newS);
        }, static_cast<void*>(s));
}

IMPLATFORM_API void ImPlatform_PopSamplerEx(ImDrawList* draw)
{
    ImDrawList* list = draw ? draw : ImGui::GetWindowDrawList();
    ImPlatform_ScopePop(list, true);
    list->AddCallback(
        [](const ImDrawList*, const ImDrawCmd*) {
            auto* rs = static_cast<ImGui_ImplDX11_RenderState*>(
                ImGui::GetPlatformIO().Renderer_RenderState);
            if (!rs || g_SamplerDepth <= 0) return;
            ID3D11SamplerState* saved = g_SamplerStack[--g_SamplerDepth];
            rs->DeviceContext->PSSetSamplers(0, 1, &saved);
            if (saved) saved->Release(); // balance PSGetSamplers ref
        }, nullptr);
}

// ============================================================================
// Custom Vertex/Index Buffer Management API - DirectX 11
// ============================================================================

// Internal buffer structure for DX11
struct ImPlatform_BufferData_DX11
{
    ID3D11Buffer* pVertexBuffer;
    ID3D11Buffer* pIndexBuffer;
    ID3D11InputLayout* pInputLayout;
    ImPlatform_VertexBufferDesc vb_desc;
    ImPlatform_IndexBufferDesc ib_desc;
    ImPlatform_VertexAttribute* attributes;
    UINT capacity;      // Of the Direct3D buffer, in bytes: a Stream buffer may have taken a larger one
    bool bound;         // Bound for a draw since its last whole write
};

// Helper to convert ImPlatform vertex format to DXGI format
static DXGI_FORMAT ImPlatform_GetDXGIFormat(ImPlatform_VertexFormat format)
{
    switch (format)
    {
    case ImPlatform_VertexFormat_Float:     return DXGI_FORMAT_R32_FLOAT;
    case ImPlatform_VertexFormat_Float2:    return DXGI_FORMAT_R32G32_FLOAT;
    case ImPlatform_VertexFormat_Float3:    return DXGI_FORMAT_R32G32B32_FLOAT;
    case ImPlatform_VertexFormat_Float4:    return DXGI_FORMAT_R32G32B32A32_FLOAT;
    case ImPlatform_VertexFormat_UByte4:    return DXGI_FORMAT_R8G8B8A8_UINT;
    case ImPlatform_VertexFormat_UByte4N:   return DXGI_FORMAT_R8G8B8A8_UNORM;
    default: return DXGI_FORMAT_R32G32B32A32_FLOAT;
    }
}

// Helper to convert ImPlatform index format to DXGI format
static DXGI_FORMAT ImPlatform_GetIndexFormat_DX11(ImPlatform_IndexFormat format)
{
    return (format == ImPlatform_IndexFormat_UInt16) ? DXGI_FORMAT_R16_UINT : DXGI_FORMAT_R32_UINT;
}

// Static and Dynamic buffers are D3D11_USAGE_DEFAULT. An update of a Dynamic buffer is an UpdateSubresource, which
// Direct3D orders with the draws around it, for a part as for the whole. Stream buffers are D3D11_USAGE_DYNAMIC and
// written by Map: a whole write discards (the driver hands out memory no issued draw reads); a part is written in place,
// and refused once the buffer has been bound for a draw. Destroyed Stream buffers are kept for the next Stream buffer of
// a close size, which discards them: buffers created and destroyed every frame create no Direct3D buffer.
struct ImPlatform_StreamBuffer_DX11
{
    ID3D11Buffer* buffer;
    UINT capacity;
    bool index;
    int frame;          // The frame it was destroyed in
};
static ImVector<ImPlatform_StreamBuffer_DX11> g_StreamBuffers;

static void* ImPlatform_DX11_MapBuffer(ID3D11Buffer* buffer, bool discard)
{
    D3D11_MAPPED_SUBRESOURCE mapped;
    const D3D11_MAP map = discard ? D3D11_MAP_WRITE_DISCARD : D3D11_MAP_WRITE_NO_OVERWRITE;
    return SUCCEEDED(g_GfxData.pDeviceContext->Map(buffer, 0, map, 0, &mapped)) ? mapped.pData : NULL;
}

static ID3D11Buffer* ImPlatform_DX11_NewBuffer(const void* data, UINT size, ImPlatform_BufferUsage usage, bool index, UINT* capacity)
{
    if (!data || !size)
        return NULL;
    const bool stream = usage == ImPlatform_BufferUsage_Stream;
    const int frame = ImGui::GetFrameCount();
    for (int i = stream ? g_StreamBuffers.Size - 1 : -1; i >= 0; i--)
    {
        const ImPlatform_StreamBuffer_DX11 s = g_StreamBuffers[i];
        void* mapped = NULL;
        if (s.index == index && s.capacity >= size && s.capacity / 2 <= size && (mapped = ImPlatform_DX11_MapBuffer(s.buffer, true)) != NULL)
        {
            memcpy(mapped, data, size);
            g_GfxData.pDeviceContext->Unmap(s.buffer, 0);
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
    D3D11_BUFFER_DESC bd;
    memset(&bd, 0, sizeof(bd));
    bd.Usage = stream ? D3D11_USAGE_DYNAMIC : D3D11_USAGE_DEFAULT;
    bd.ByteWidth = size;
    bd.BindFlags = index ? D3D11_BIND_INDEX_BUFFER : D3D11_BIND_VERTEX_BUFFER;
    bd.CPUAccessFlags = stream ? D3D11_CPU_ACCESS_WRITE : 0;
    D3D11_SUBRESOURCE_DATA init;
    memset(&init, 0, sizeof(init));
    init.pSysMem = data;
    ID3D11Buffer* buffer = NULL;
    if (FAILED(g_GfxData.pDevice->CreateBuffer(&bd, &init, &buffer)))
        return NULL;
    *capacity = size;
    return buffer;
}

static void ImPlatform_DX11_ReleaseBuffer(ID3D11Buffer* buffer, UINT capacity, ImPlatform_BufferUsage usage, bool index)
{
    if (!buffer)
        return;
    if (usage == ImPlatform_BufferUsage_Stream)
    {
        const ImPlatform_StreamBuffer_DX11 s = { buffer, capacity, index, ImGui::GetFrameCount() };
        g_StreamBuffers.push_back(s);
    }
    else
        buffer->Release();
}

static void ImPlatform_DX11_ReleaseStreamBuffers()
{
    for (const ImPlatform_StreamBuffer_DX11& s : g_StreamBuffers)
        s.buffer->Release();
    g_StreamBuffers.clear();
}

// size: of the buffer's content. bound: set when the buffer is bound for a draw.
static bool ImPlatform_DX11_UpdateBuffer(ID3D11Buffer* buffer, ImPlatform_BufferUsage usage, bool* bound, const void* data, UINT at, UINT bytes, UINT size)
{
    if (usage == ImPlatform_BufferUsage_Static)
        return false;
    if (bytes == 0)
        return true;
    if (usage == ImPlatform_BufferUsage_Dynamic)
    {
        const D3D11_BOX box = { at, 0, 0, at + bytes, 1, 1 };
        g_GfxData.pDeviceContext->UpdateSubresource(buffer, 0, &box, data, 0, 0);
        return true;
    }
    const bool whole = bytes == size;
    if (!whole && *bound)
        return false;       // Nothing holds the rest of its content for another version: the whole buffer only
    void* mapped = ImPlatform_DX11_MapBuffer(buffer, whole);
    if (!mapped)
        return false;
    memcpy((char*)mapped + at, data, bytes);
    g_GfxData.pDeviceContext->Unmap(buffer, 0);
    if (whole)
        *bound = false;
    return true;
}

IMPLATFORM_API ImPlatform_VertexBuffer ImPlatform_CreateVertexBuffer(const void* vertex_data, const ImPlatform_VertexBufferDesc* desc)
{
    if (!desc || !vertex_data)
        return NULL;
    UINT capacity = 0;
    ID3D11Buffer* d3d_buffer = ImPlatform_DX11_NewBuffer(vertex_data, desc->vertex_count * desc->vertex_stride, desc->usage, false, &capacity);
    if (!d3d_buffer)
        return NULL;

    ImPlatform_BufferData_DX11* buffer = new ImPlatform_BufferData_DX11();
    memset(buffer, 0, sizeof(ImPlatform_BufferData_DX11));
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
    ImPlatform_BufferData_DX11* buffer = (ImPlatform_BufferData_DX11*)vertex_buffer;
    if (!buffer || !buffer->pVertexBuffer || !vertex_data || (unsigned long long)offset + vertex_count > buffer->vb_desc.vertex_count)
        return false;
    const UINT stride = buffer->vb_desc.vertex_stride;
    return ImPlatform_DX11_UpdateBuffer(buffer->pVertexBuffer, buffer->vb_desc.usage, &buffer->bound, vertex_data, offset * stride,
                                        vertex_count * stride, buffer->vb_desc.vertex_count * stride);
}

IMPLATFORM_API void ImPlatform_DestroyVertexBuffer(ImPlatform_VertexBuffer vertex_buffer)
{
    if (!vertex_buffer)
        return;

    ImPlatform_BufferData_DX11* buffer = (ImPlatform_BufferData_DX11*)vertex_buffer;
    ImPlatform_DX11_ReleaseBuffer(buffer->pVertexBuffer, buffer->capacity, buffer->vb_desc.usage, false);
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
    ID3D11Buffer* d3d_buffer = ImPlatform_DX11_NewBuffer(index_data, desc->index_count * index_size, desc->usage, true, &capacity);
    if (!d3d_buffer)
        return NULL;

    ImPlatform_BufferData_DX11* buffer = new ImPlatform_BufferData_DX11();
    memset(buffer, 0, sizeof(ImPlatform_BufferData_DX11));
    buffer->pIndexBuffer = d3d_buffer;
    buffer->capacity = capacity;
    buffer->ib_desc = *desc;
    return (ImPlatform_IndexBuffer)buffer;
}

IMPLATFORM_API bool ImPlatform_UpdateIndexBuffer(ImPlatform_IndexBuffer index_buffer, const void* index_data, unsigned int offset, unsigned int index_count)
{
    ImPlatform_BufferData_DX11* buffer = (ImPlatform_BufferData_DX11*)index_buffer;
    if (!buffer || !buffer->pIndexBuffer || !index_data || (unsigned long long)offset + index_count > buffer->ib_desc.index_count)
        return false;
    const UINT index_size = (buffer->ib_desc.format == ImPlatform_IndexFormat_UInt16) ? sizeof(uint16_t) : sizeof(uint32_t);
    return ImPlatform_DX11_UpdateBuffer(buffer->pIndexBuffer, buffer->ib_desc.usage, &buffer->bound, index_data, offset * index_size,
                                        index_count * index_size, buffer->ib_desc.index_count * index_size);
}

IMPLATFORM_API void ImPlatform_DestroyIndexBuffer(ImPlatform_IndexBuffer index_buffer)
{
    if (!index_buffer)
        return;

    ImPlatform_BufferData_DX11* buffer = (ImPlatform_BufferData_DX11*)index_buffer;
    ImPlatform_DX11_ReleaseBuffer(buffer->pIndexBuffer, buffer->capacity, buffer->ib_desc.usage, true);
    delete buffer;
}

IMPLATFORM_API void ImPlatform_BindVertexBuffer(ImPlatform_VertexBuffer vertex_buffer)
{
    if (!vertex_buffer)
        return;

    ImPlatform_BufferData_DX11* buffer = (ImPlatform_BufferData_DX11*)vertex_buffer;

    UINT stride = buffer->vb_desc.vertex_stride;
    UINT offset = 0;
    buffer->bound = true;
    g_GfxData.pDeviceContext->IASetVertexBuffers(0, 1, &buffer->pVertexBuffer, &stride, &offset);

    if (buffer->pInputLayout)
        g_GfxData.pDeviceContext->IASetInputLayout(buffer->pInputLayout);
}

IMPLATFORM_API void ImPlatform_BindIndexBuffer(ImPlatform_IndexBuffer index_buffer)
{
    if (!index_buffer)
        return;

    ImPlatform_BufferData_DX11* buffer = (ImPlatform_BufferData_DX11*)index_buffer;
    DXGI_FORMAT format = ImPlatform_GetIndexFormat_DX11(buffer->ib_desc.format);

    buffer->bound = true;
    g_GfxData.pDeviceContext->IASetIndexBuffer(buffer->pIndexBuffer, format, 0);
}

IMPLATFORM_API void ImPlatform_BindBuffers(ImPlatform_VertexBuffer vertex_buffer, ImPlatform_IndexBuffer index_buffer)
{
    ImPlatform_BindVertexBuffer(vertex_buffer);
    ImPlatform_BindIndexBuffer(index_buffer);
}

IMPLATFORM_API void ImPlatform_DrawIndexed(unsigned int primitive_type, unsigned int index_count, unsigned int start_index)
{
    D3D11_PRIMITIVE_TOPOLOGY topology;
    switch (primitive_type)
    {
    case 0: topology = D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST; break; // ImPlatform_PrimitiveType_Triangles
    case 1: topology = D3D11_PRIMITIVE_TOPOLOGY_LINELIST; break;     // ImPlatform_PrimitiveType_Lines
    case 2: topology = D3D11_PRIMITIVE_TOPOLOGY_POINTLIST; break;    // ImPlatform_PrimitiveType_Points
    default: topology = D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST; break;
    }

    g_GfxData.pDeviceContext->IASetPrimitiveTopology(topology);
    g_GfxData.pDeviceContext->DrawIndexed(index_count, start_index, 0);
}

// ============================================================================
// Custom Shader System API - DirectX 11
// ============================================================================

// Internal shader structure for DX11
struct ImPlatform_ShaderData_DX11
{
    union
    {
        ID3D11VertexShader* pVertexShader;
        ID3D11PixelShader* pPixelShader;
        ID3D11ComputeShader* pComputeShader;
    };
    ImPlatform_ShaderStage stage;
    ID3DBlob* pBlob; // Keep blob for input layout creation
};

// Internal shader program structure for DX11
struct ImPlatform_ShaderProgramData_DX11
{
    ID3D11VertexShader* pVertexShader;
    ID3D11PixelShader* pPixelShader;
    ID3DBlob* pVSBlob;
    ID3D11InputLayout* pInputLayout;
    ID3D11Buffer* pVertexConstantBuffer;
    ID3D11Buffer* pPixelConstantBuffer;
    void* pPixelConstantData;  // CPU-side copy of pixel shader constants
    size_t pixelConstantDataSize;
    bool pixelConstantDataDirty;
    unsigned int blend;         // ImPlatform_BlendKey; 0: Dear ImGui's blending is left as it is
    ID3D11BlendState* pBlendState;
};

IMPLATFORM_API bool ImPlatform_CreateVertexInputLayout(ImPlatform_VertexBuffer vertex_buffer, ImPlatform_ShaderProgram program)
{
    if (!vertex_buffer || !program)
        return false;

    ImPlatform_BufferData_DX11*        vb   = (ImPlatform_BufferData_DX11*)vertex_buffer;
    ImPlatform_ShaderProgramData_DX11* prog = (ImPlatform_ShaderProgramData_DX11*)program;

    if (!prog->pVSBlob || !vb->vb_desc.attributes || vb->vb_desc.attribute_count == 0)
        return false;

    // Release any previously created layout
    if (vb->pInputLayout)
    {
        vb->pInputLayout->Release();
        vb->pInputLayout = nullptr;
    }

    unsigned int count = vb->vb_desc.attribute_count;

    // Build D3D11_INPUT_ELEMENT_DESC array.
    // Auto-increment SemanticIndex for attributes sharing the same semantic name
    // (e.g., two "TEXCOORD" entries get indices 0 and 1).
    D3D11_INPUT_ELEMENT_DESC* layout = new D3D11_INPUT_ELEMENT_DESC[count];
    for (unsigned int i = 0; i < count; i++)
    {
        const ImPlatform_VertexAttribute& attr = vb->vb_desc.attributes[i];

        // Count how many earlier attributes share this semantic name
        unsigned int semantic_index = 0;
        for (unsigned int j = 0; j < i; j++)
        {
            if (strcmp(vb->vb_desc.attributes[j].semantic_name, attr.semantic_name) == 0)
                semantic_index++;
        }

        layout[i].SemanticName         = attr.semantic_name;
        layout[i].SemanticIndex        = semantic_index;
        layout[i].Format               = ImPlatform_GetDXGIFormat(attr.format);
        layout[i].InputSlot            = 0;
        layout[i].AlignedByteOffset    = attr.offset;
        layout[i].InputSlotClass       = D3D11_INPUT_PER_VERTEX_DATA;
        layout[i].InstanceDataStepRate = 0;
    }

    HRESULT hr = g_GfxData.pDevice->CreateInputLayout(
        layout, count,
        prog->pVSBlob->GetBufferPointer(),
        prog->pVSBlob->GetBufferSize(),
        &vb->pInputLayout);

    delete[] layout;
    return SUCCEEDED(hr);
}

// Global state for uniform block batching
static ImPlatform_ShaderProgram g_CurrentUniformBlockProgram = nullptr;
static void* g_UniformBlockData = nullptr;
static size_t g_UniformBlockSize = 0;

// Constant buffer structure for projection matrix
struct VERTEX_CONSTANT_BUFFER_DX11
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

    ImPlatform_ShaderData_DX11* shader_data = new ImPlatform_ShaderData_DX11();
    memset(shader_data, 0, sizeof(ImPlatform_ShaderData_DX11));
    shader_data->stage = desc->stage;

    HRESULT hr = S_OK;

    if (!ImPlatform_D3DShaderTarget(desc->stage))
    {
        delete shader_data;
        return NULL;
    }

    if (desc->bytecode && desc->bytecode_size > 0)
    {
        // Caller-supplied bytecode: wrap in an ID3DBlob so the rest of the
        // pipeline (CreateVertexShader/PixelShader, CreateInputLayout) works
        // uniformly. Cache and compile_flags are ignored on this path.
        hr = D3DCreateBlob(desc->bytecode_size, &shader_data->pBlob);
        if (FAILED(hr) || !shader_data->pBlob)
        {
            fprintf(stderr, "Shader bytecode blob allocation failed (size=%u)\n", desc->bytecode_size);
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

    // Create shader object
    if (desc->stage == ImPlatform_ShaderStage_Vertex)
    {
        hr = g_GfxData.pDevice->CreateVertexShader(
            shader_data->pBlob->GetBufferPointer(),
            shader_data->pBlob->GetBufferSize(),
            NULL,
            &shader_data->pVertexShader);
    }
    else if (desc->stage == ImPlatform_ShaderStage_Compute)
    {
        hr = g_GfxData.pDevice->CreateComputeShader(
            shader_data->pBlob->GetBufferPointer(),
            shader_data->pBlob->GetBufferSize(),
            NULL,
            &shader_data->pComputeShader);
    }
    else
    {
        hr = g_GfxData.pDevice->CreatePixelShader(
            shader_data->pBlob->GetBufferPointer(),
            shader_data->pBlob->GetBufferSize(),
            NULL,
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

    ImPlatform_ShaderData_DX11* shader_data = (ImPlatform_ShaderData_DX11*)shader;

    if (shader_data->stage == ImPlatform_ShaderStage_Vertex && shader_data->pVertexShader)
        shader_data->pVertexShader->Release();
    else if (shader_data->stage == ImPlatform_ShaderStage_Fragment && shader_data->pPixelShader)
        shader_data->pPixelShader->Release();
    else if (shader_data->stage == ImPlatform_ShaderStage_Compute && shader_data->pComputeShader)
        shader_data->pComputeShader->Release();

    if (shader_data->pBlob)
        shader_data->pBlob->Release();

    delete shader_data;
}

// ------------------- Readback -------------------
static int ImPlatform_DX11_BytesPerPixel(DXGI_FORMAT format)
{
    switch (format)
    {
    case DXGI_FORMAT_R8_UNORM: return 1;
    case DXGI_FORMAT_R8G8_UNORM: case DXGI_FORMAT_R16_UNORM: case DXGI_FORMAT_R16_FLOAT: return 2;
    case DXGI_FORMAT_R8G8B8A8_UNORM: case DXGI_FORMAT_B8G8R8A8_UNORM: case DXGI_FORMAT_R16G16_UNORM:
    case DXGI_FORMAT_R16G16_FLOAT: case DXGI_FORMAT_R32_FLOAT: case DXGI_FORMAT_R10G10B10A2_UNORM: return 4;
    case DXGI_FORMAT_R16G16B16A16_UNORM: case DXGI_FORMAT_R16G16B16A16_FLOAT: case DXGI_FORMAT_R32G32_FLOAT: return 8;
    case DXGI_FORMAT_R32G32B32A32_FLOAT: return 16;
    default: return 0;
    }
}

IMPLATFORM_API bool ImPlatform_SupportsReadback(void) { return true; }

IMPLATFORM_API bool ImPlatform_ReadTexture(ImTextureID texture, unsigned int x, unsigned int y,
                                           unsigned int width, unsigned int height, void* out_pixels, size_t out_size)
{
    if (!texture || !out_pixels || !width || !height || !g_GfxData.pDevice || !g_GfxData.pDeviceContext)
        return false;

    ID3D11Resource* pResource = NULL;
    ((ID3D11ShaderResourceView*)texture)->GetResource(&pResource);
    if (!pResource)
        return false;
    ID3D11Texture2D* pTexture = NULL;
    HRESULT hr = pResource->QueryInterface(__uuidof(ID3D11Texture2D), (void**)&pTexture);
    pResource->Release();
    if (FAILED(hr) || !pTexture)
        return false;

    D3D11_TEXTURE2D_DESC desc;
    pTexture->GetDesc(&desc);
    const size_t bpp = (size_t)ImPlatform_DX11_BytesPerPixel(desc.Format);
    if (!bpp || x + width > desc.Width || y + height > desc.Height || out_size < (size_t)width * height * bpp)
    {
        pTexture->Release();
        return false;
    }

    // Copy the region to a staging texture, then map it (Map waits for the copy: the GPU work is complete).
    D3D11_TEXTURE2D_DESC sd = {};
    sd.Width = width;
    sd.Height = height;
    sd.MipLevels = 1;
    sd.ArraySize = 1;
    sd.Format = desc.Format;
    sd.SampleDesc.Count = 1;
    sd.Usage = D3D11_USAGE_STAGING;
    sd.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
    ID3D11Texture2D* pStaging = NULL;
    hr = g_GfxData.pDevice->CreateTexture2D(&sd, NULL, &pStaging);
    if (FAILED(hr) || !pStaging)
    {
        pTexture->Release();
        return false;
    }
    D3D11_BOX box = { x, y, 0, x + width, y + height, 1 };
    g_GfxData.pDeviceContext->CopySubresourceRegion(pStaging, 0, 0, 0, 0, pTexture, 0, &box);
    pTexture->Release();

    D3D11_MAPPED_SUBRESOURCE mapped;
    hr = g_GfxData.pDeviceContext->Map(pStaging, 0, D3D11_MAP_READ, 0, &mapped);
    if (FAILED(hr))
    {
        pStaging->Release();
        return false;
    }
    const size_t row = (size_t)width * bpp;
    for (unsigned int r = 0; r < height; r++)
        memcpy((unsigned char*)out_pixels + r * row, (const unsigned char*)mapped.pData + (size_t)r * mapped.RowPitch, row);
    g_GfxData.pDeviceContext->Unmap(pStaging, 0);
    pStaging->Release();
    return true;
}

// Non-blocking readback: the region is copied into a staging texture and an event query marks the copy; polling
// maps the staging texture only once the query reports completion (never stalls).
struct ImPlatform_Readback_t
{
    ID3D11Texture2D* staging;
    ID3D11Query* done;
    unsigned int width, height, bpp;
    D3D11_MAPPED_SUBRESOURCE mapped;    // ImPlatform_MapReadback: kept mapped until release.
};

IMPLATFORM_API ImPlatform_Readback ImPlatform_BeginReadTexture(ImTextureID texture, unsigned int x, unsigned int y, unsigned int width, unsigned int height)
{
    if (!texture || !width || !height || !g_GfxData.pDevice || !g_GfxData.pDeviceContext)
        return NULL;
    ID3D11Resource* res = NULL;
    ((ID3D11ShaderResourceView*)texture)->GetResource(&res);
    ID3D11Texture2D* tex = NULL;
    if (!res || FAILED(res->QueryInterface(__uuidof(ID3D11Texture2D), (void**)&tex)) || !tex)
    {
        if (res) res->Release();
        return NULL;
    }
    res->Release();
    D3D11_TEXTURE2D_DESC desc;
    tex->GetDesc(&desc);
    const int bpp = ImPlatform_DX11_BytesPerPixel(desc.Format);
    D3D11_TEXTURE2D_DESC sd = {};
    sd.Width = width;
    sd.Height = height;
    sd.MipLevels = 1;
    sd.ArraySize = 1;
    sd.Format = desc.Format;
    sd.SampleDesc.Count = 1;
    sd.Usage = D3D11_USAGE_STAGING;
    sd.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
    ImPlatform_Readback_t* r = new ImPlatform_Readback_t();
    D3D11_QUERY_DESC qd = { D3D11_QUERY_EVENT, 0 };
    if (!bpp || x + width > desc.Width || y + height > desc.Height || FAILED(g_GfxData.pDevice->CreateTexture2D(&sd, NULL, &r->staging))
        || FAILED(g_GfxData.pDevice->CreateQuery(&qd, &r->done)))
    {
        if (r->staging) r->staging->Release();
        delete r;
        tex->Release();
        return NULL;
    }
    D3D11_BOX box = { x, y, 0, x + width, y + height, 1 };
    g_GfxData.pDeviceContext->CopySubresourceRegion(r->staging, 0, 0, 0, 0, tex, 0, &box);
    g_GfxData.pDeviceContext->End(r->done);
    tex->Release();
    r->width = width;
    r->height = height;
    r->bpp = (unsigned int)bpp;
    return r;
}

IMPLATFORM_API int ImPlatform_PollReadback(ImPlatform_Readback r, void* out_pixels, size_t out_size)
{
    if (!r || !out_pixels || out_size < (size_t)r->width * r->height * r->bpp)
        return -1;
    if (g_GfxData.pDeviceContext->GetData(r->done, NULL, 0, D3D11_ASYNC_GETDATA_DONOTFLUSH) != S_OK)
        return 0;
    D3D11_MAPPED_SUBRESOURCE mapped;
    const HRESULT hr = g_GfxData.pDeviceContext->Map(r->staging, 0, D3D11_MAP_READ, D3D11_MAP_FLAG_DO_NOT_WAIT, &mapped);
    if (hr == DXGI_ERROR_WAS_STILL_DRAWING)
        return 0;
    if (FAILED(hr))
        return -1;
    const size_t row = (size_t)r->width * r->bpp;
    for (unsigned int y = 0; y < r->height; y++)
        memcpy((unsigned char*)out_pixels + y * row, (const unsigned char*)mapped.pData + (size_t)y * mapped.RowPitch, row);
    g_GfxData.pDeviceContext->Unmap(r->staging, 0);
    return 1;
}

IMPLATFORM_API int ImPlatform_MapReadback(ImPlatform_Readback r, const void** pixels, size_t* row_pitch)
{
    if (!r || !pixels || !row_pitch)
        return -1;
    if (!r->mapped.pData)
    {
        if (g_GfxData.pDeviceContext->GetData(r->done, NULL, 0, D3D11_ASYNC_GETDATA_DONOTFLUSH) != S_OK)
            return 0;
        const HRESULT hr = g_GfxData.pDeviceContext->Map(r->staging, 0, D3D11_MAP_READ, D3D11_MAP_FLAG_DO_NOT_WAIT, &r->mapped);
        if (hr == DXGI_ERROR_WAS_STILL_DRAWING)
            return 0;
        if (FAILED(hr))
        {
            r->mapped.pData = NULL;
            return -1;
        }
    }
    *pixels = r->mapped.pData;
    *row_pitch = r->mapped.RowPitch;
    return 1;
}

IMPLATFORM_API void ImPlatform_ReleaseReadback(ImPlatform_Readback r)
{
    if (!r)
        return;
    if (r->mapped.pData)
        g_GfxData.pDeviceContext->Unmap(r->staging, 0);
    r->staging->Release();
    r->done->Release();
    delete r;
}

// ------------------- Compute -------------------
IMPLATFORM_API bool ImPlatform_SupportsCompute(void) { return true; }

IMPLATFORM_API ImTextureID ImPlatform_CreateStorageTexture(const void* pixel_data, const ImPlatform_TextureDesc* desc)
{
    if (!desc || !desc->width || !desc->height || !g_GfxData.pDevice)
        return NULL;

    int bytes_per_pixel;
    DXGI_FORMAT format = ImPlatform_GetD3D11Format(desc->format, &bytes_per_pixel);

    D3D11_TEXTURE2D_DESC tex_desc = {};
    tex_desc.Width = desc->width;
    tex_desc.Height = desc->height;
    tex_desc.MipLevels = 1;
    tex_desc.ArraySize = 1;
    tex_desc.Format = format;
    tex_desc.SampleDesc.Count = 1;
    tex_desc.Usage = D3D11_USAGE_DEFAULT;
    tex_desc.BindFlags = D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_UNORDERED_ACCESS;

    D3D11_SUBRESOURCE_DATA sub = {};
    sub.pSysMem = pixel_data;
    sub.SysMemPitch = desc->width * bytes_per_pixel;
    ID3D11Texture2D* pTexture = NULL;
    HRESULT hr = g_GfxData.pDevice->CreateTexture2D(&tex_desc, pixel_data ? &sub : NULL, &pTexture);
    if (FAILED(hr) || !pTexture)
        return NULL;

    ID3D11ShaderResourceView* pSRV = NULL;
    ID3D11UnorderedAccessView* pUAV = NULL;
    hr = g_GfxData.pDevice->CreateShaderResourceView(pTexture, NULL, &pSRV);
    if (SUCCEEDED(hr))
        hr = g_GfxData.pDevice->CreateUnorderedAccessView(pTexture, NULL, &pUAV);
    pTexture->Release();
    if (FAILED(hr) || !pSRV || !pUAV)
    {
        if (pSRV) pSRV->Release();
        if (pUAV) pUAV->Release();
        return NULL;
    }

    ImPlatform_StorageTracking_DX11* entry = new ImPlatform_StorageTracking_DX11();
    entry->pSRV = pSRV;
    entry->pUAV = pUAV;
    entry->next = g_StorageTrackingHead;
    g_StorageTrackingHead = entry;
    return (ImTextureID)pSRV;
}

IMPLATFORM_API bool ImPlatform_DispatchCompute(ImPlatform_Shader compute_shader,
                                               const ImTextureID* inputs, unsigned int input_count,
                                               const ImTextureID* outputs, unsigned int output_count,
                                               const void* constants, unsigned int constants_size,
                                               unsigned int groups_x, unsigned int groups_y, unsigned int groups_z)
{
    ImPlatform_ShaderData_DX11* cs = (ImPlatform_ShaderData_DX11*)compute_shader;
    ID3D11DeviceContext* ctx = g_GfxData.pDeviceContext;
    if (!cs || cs->stage != ImPlatform_ShaderStage_Compute || !cs->pComputeShader || !ctx
        || input_count > D3D11_COMMONSHADER_INPUT_RESOURCE_SLOT_COUNT || output_count > D3D11_PS_CS_UAV_REGISTER_COUNT
        || (input_count && !inputs) || (output_count && !outputs) || (constants_size && !constants))
        return false;

    ID3D11UnorderedAccessView* uavs[D3D11_PS_CS_UAV_REGISTER_COUNT] = {};
    for (unsigned int i = 0; i < output_count; i++)
    {
        for (ImPlatform_StorageTracking_DX11* e = g_StorageTrackingHead; e; e = e->next)
            if (e->pSRV == (ID3D11ShaderResourceView*)outputs[i])
                uavs[i] = e->pUAV;
        if (!uavs[i])
            return false;     // Not a storage texture.
    }

    ID3D11Buffer* cb = NULL;
    if (constants_size)
    {
        D3D11_BUFFER_DESC bd = {};
        bd.ByteWidth = (constants_size + 15u) & ~15u;
        bd.Usage = D3D11_USAGE_DEFAULT;
        bd.BindFlags = D3D11_BIND_CONSTANT_BUFFER;
        void* padded = calloc(1, bd.ByteWidth);
        if (!padded)
            return false;
        memcpy(padded, constants, constants_size);
        D3D11_SUBRESOURCE_DATA init = { padded, 0, 0 };
        HRESULT hr = g_GfxData.pDevice->CreateBuffer(&bd, &init, &cb);
        free(padded);
        if (FAILED(hr))
            return false;
    }

    // An output may still be bound as a pixel shader input from drawing: unbind it before binding the UAV.
    ID3D11ShaderResourceView* null_srvs[D3D11_COMMONSHADER_INPUT_RESOURCE_SLOT_COUNT] = {};
    ctx->PSSetShaderResources(0, 1, null_srvs);
    ctx->CSSetShader(cs->pComputeShader, NULL, 0);
    if (input_count)
        ctx->CSSetShaderResources(0, input_count, (ID3D11ShaderResourceView* const*)inputs);
    if (output_count)
        ctx->CSSetUnorderedAccessViews(0, output_count, uavs, NULL);
    if (cb)
        ctx->CSSetConstantBuffers(0, 1, &cb);
    if (g_Samplers[1][0])
        ctx->CSSetSamplers(0, 1, &g_Samplers[1][0]);
    ctx->Dispatch(groups_x, groups_y, groups_z);

    // Clear bindings so outputs can be sampled by the next draw.
    ID3D11UnorderedAccessView* null_uavs[D3D11_PS_CS_UAV_REGISTER_COUNT] = {};
    ID3D11Buffer* null_cb = NULL;
    ctx->CSSetShader(NULL, NULL, 0);
    if (input_count)
        ctx->CSSetShaderResources(0, input_count, null_srvs);
    if (output_count)
        ctx->CSSetUnorderedAccessViews(0, output_count, null_uavs, NULL);
    ctx->CSSetConstantBuffers(0, 1, &null_cb);
    if (cb)
        cb->Release();
    return true;
}

// An event query ended after the dispatch: signaled once the GPU has executed everything before it.
struct ImPlatform_ComputeDispatch_t
{
    ID3D11Query* done;
};

IMPLATFORM_API ImPlatform_ComputeDispatch ImPlatform_DispatchComputeAsync(ImPlatform_Shader compute_shader,
                                               const ImTextureID* inputs, unsigned int input_count,
                                               const ImTextureID* outputs, unsigned int output_count,
                                               const void* constants, unsigned int constants_size,
                                               unsigned int groups_x, unsigned int groups_y, unsigned int groups_z)
{
    const D3D11_QUERY_DESC qd = { D3D11_QUERY_EVENT, 0 };
    ID3D11Query* done = NULL;
    if (!g_GfxData.pDevice || FAILED(g_GfxData.pDevice->CreateQuery(&qd, &done)))
        return NULL;
    if (!ImPlatform_DispatchCompute(compute_shader, inputs, input_count, outputs, output_count, constants, constants_size,
                                    groups_x, groups_y, groups_z))
    {
        done->Release();
        return NULL;
    }
    g_GfxData.pDeviceContext->End(done);
    ImPlatform_ComputeDispatch_t* dispatch = new ImPlatform_ComputeDispatch_t();
    dispatch->done = done;
    return dispatch;
}

IMPLATFORM_API int ImPlatform_PollComputeDispatch(ImPlatform_ComputeDispatch dispatch)
{
    if (!dispatch || !g_GfxData.pDeviceContext)
        return -1;
    // Without D3D11_ASYNC_GETDATA_DONOTFLUSH: the commands are flushed, so polling alone makes the dispatch progress.
    const HRESULT hr = g_GfxData.pDeviceContext->GetData(dispatch->done, NULL, 0, 0);
    return hr == S_OK ? 1 : hr == S_FALSE ? 0 : -1;
}

IMPLATFORM_API void ImPlatform_ReleaseComputeDispatch(ImPlatform_ComputeDispatch dispatch)
{
    if (!dispatch)
        return;
    dispatch->done->Release();
    delete dispatch;
}

IMPLATFORM_API ImPlatform_ShaderProgram ImPlatform_CreateShaderProgram(ImPlatform_Shader vertex_shader, ImPlatform_Shader fragment_shader)
{
    if (!vertex_shader || !fragment_shader)
        return NULL;

    ImPlatform_ShaderData_DX11* vs_data = (ImPlatform_ShaderData_DX11*)vertex_shader;
    ImPlatform_ShaderData_DX11* ps_data = (ImPlatform_ShaderData_DX11*)fragment_shader;

    if (vs_data->stage != ImPlatform_ShaderStage_Vertex || ps_data->stage != ImPlatform_ShaderStage_Fragment)
        return NULL;

    ImPlatform_ShaderProgramData_DX11* program = new ImPlatform_ShaderProgramData_DX11();
    memset(program, 0, sizeof(ImPlatform_ShaderProgramData_DX11));
    program->pVertexShader = vs_data->pVertexShader;
    program->pPixelShader = ps_data->pPixelShader;
    program->pVSBlob = vs_data->pBlob;

    // Add ref to keep shaders alive
    program->pVertexShader->AddRef();
    program->pPixelShader->AddRef();
    if (program->pVSBlob)
        program->pVSBlob->AddRef();

    // Create input layout for ImGui's vertex format (must match ImDrawVert structure)
    // ImDrawVert layout: pos(8 bytes), uv(8 bytes), col(4 bytes) = offsets 0, 8, 16
    if (program->pVSBlob)
    {
        D3D11_INPUT_ELEMENT_DESC layout[] =
        {
            { "POSITION", 0, DXGI_FORMAT_R32G32_FLOAT,   0, 0,  D3D11_INPUT_PER_VERTEX_DATA, 0 },
            { "TEXCOORD", 0, DXGI_FORMAT_R32G32_FLOAT,   0, 8,  D3D11_INPUT_PER_VERTEX_DATA, 0 },
            { "COLOR",    0, DXGI_FORMAT_R8G8B8A8_UNORM, 0, 16, D3D11_INPUT_PER_VERTEX_DATA, 0 },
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
    D3D11_BUFFER_DESC cbDesc = {};
    cbDesc.ByteWidth = sizeof(VERTEX_CONSTANT_BUFFER_DX11);
    cbDesc.Usage = D3D11_USAGE_DYNAMIC;
    cbDesc.BindFlags = D3D11_BIND_CONSTANT_BUFFER;
    cbDesc.CPUAccessFlags = D3D11_CPU_ACCESS_WRITE;
    cbDesc.MiscFlags = 0;
    g_GfxData.pDevice->CreateBuffer(&cbDesc, nullptr, &program->pVertexConstantBuffer);

    return (ImPlatform_ShaderProgram)program;
}

// The blend state is created here and set when the program is bound; Dear ImGui's reset callback restores its own.
IMPLATFORM_API bool ImPlatform_SetShaderProgramBlend(ImPlatform_ShaderProgram program, const ImPlatform_BlendDesc* blend)
{
    ImPlatform_ShaderProgramData_DX11* program_data = (ImPlatform_ShaderProgramData_DX11*)program;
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
        static const D3D11_BLEND factors[] = { D3D11_BLEND_ZERO, D3D11_BLEND_ONE, D3D11_BLEND_SRC_COLOR, D3D11_BLEND_INV_SRC_COLOR, D3D11_BLEND_SRC_ALPHA,
                                            D3D11_BLEND_INV_SRC_ALPHA, D3D11_BLEND_DEST_COLOR, D3D11_BLEND_INV_DEST_COLOR, D3D11_BLEND_DEST_ALPHA,
                                            D3D11_BLEND_INV_DEST_ALPHA };
        static const D3D11_BLEND_OP ops[] = { D3D11_BLEND_OP_ADD, D3D11_BLEND_OP_SUBTRACT, D3D11_BLEND_OP_REV_SUBTRACT, D3D11_BLEND_OP_MIN, D3D11_BLEND_OP_MAX };
        const ImPlatform_BlendDesc b = ImPlatform_BlendFromKey(key);
        D3D11_BLEND_DESC desc = {};
        desc.RenderTarget[0].BlendEnable = b.enable;
        desc.RenderTarget[0].SrcBlend = factors[b.src_color];
        desc.RenderTarget[0].DestBlend = factors[b.dst_color];
        desc.RenderTarget[0].BlendOp = ops[b.op_color];
        desc.RenderTarget[0].SrcBlendAlpha = factors[b.src_alpha];
        desc.RenderTarget[0].DestBlendAlpha = factors[b.dst_alpha];
        desc.RenderTarget[0].BlendOpAlpha = ops[b.op_alpha];
        desc.RenderTarget[0].RenderTargetWriteMask = D3D11_COLOR_WRITE_ENABLE_ALL;
        g_GfxData.pDevice->CreateBlendState(&desc, &program_data->pBlendState);
    }
    return program_data->pBlendState != NULL || !key;
}

IMPLATFORM_API void ImPlatform_DestroyShaderProgram(ImPlatform_ShaderProgram program)
{
    if (!program)
        return;

    ImPlatform_ShaderProgramData_DX11* program_data = (ImPlatform_ShaderProgramData_DX11*)program;
    if (program_data->pBlendState)
        program_data->pBlendState->Release();

    if (program_data->pVertexShader)
        program_data->pVertexShader->Release();
    if (program_data->pPixelShader)
        program_data->pPixelShader->Release();
    if (program_data->pVSBlob)
        program_data->pVSBlob->Release();
    if (program_data->pInputLayout)
        program_data->pInputLayout->Release();
    if (program_data->pVertexConstantBuffer)
        program_data->pVertexConstantBuffer->Release();
    if (program_data->pPixelConstantBuffer)
        program_data->pPixelConstantBuffer->Release();
    if (program_data->pPixelConstantData)
        free(program_data->pPixelConstantData);

    delete program_data;
}

IMPLATFORM_API void ImPlatform_UseShaderProgram(ImPlatform_ShaderProgram program)
{
    if (!program)
        return;

    ImPlatform_ShaderProgramData_DX11* program_data = (ImPlatform_ShaderProgramData_DX11*)program;

    g_GfxData.pDeviceContext->VSSetShader(program_data->pVertexShader, NULL, 0);
    g_GfxData.pDeviceContext->PSSetShader(program_data->pPixelShader, NULL, 0);
}

IMPLATFORM_API bool ImPlatform_SetShaderUniform(ImPlatform_ShaderProgram program, const char* /*name*/, const void* data, unsigned int size)
{
    if (!program || !data || size == 0)
        return false;

    ImPlatform_ShaderProgramData_DX11* program_data = (ImPlatform_ShaderProgramData_DX11*)program;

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

        D3D11_BUFFER_DESC cbDesc = {};
        cbDesc.ByteWidth = (size + 15) & ~15; // Round up to 16-byte boundary
        cbDesc.Usage = D3D11_USAGE_DYNAMIC;
        cbDesc.BindFlags = D3D11_BIND_CONSTANT_BUFFER;
        cbDesc.CPUAccessFlags = D3D11_CPU_ACCESS_WRITE;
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

    ID3D11ShaderResourceView* pSRV = (ID3D11ShaderResourceView*)texture;
    g_GfxData.pDeviceContext->PSSetShaderResources(slot, 1, &pSRV);

    return true;
}

// ------------------- Depth-tested immediate drawing -------------------
IMPLATFORM_API bool ImPlatform_GfxDeviceLost(void)
{
    return g_GfxData.pDevice && g_GfxData.pDevice->GetDeviceRemovedReason() != S_OK;
}

IMPLATFORM_API bool ImPlatform_GfxDeviceReady(void)
{
    return g_P11_DeviceReady && g_GfxData.pDevice && g_GfxData.pDevice->GetDeviceRemovedReason() == S_OK;
}

IMPLATFORM_API bool ImPlatform_GfxDebugRemoveDevice(void) { return false; }     // No supported way on DirectX 11.
IMPLATFORM_API bool ImPlatform_GfxRecreateDevice(void) { return false; }
IMPLATFORM_API void ImPlatform_GfxDebugSetMemoryLimit(size_t) {}
IMPLATFORM_API void ImPlatform_GfxDebugFailTextureStep(int) {}
IMPLATFORM_API const char* ImPlatform_GfxAdapterName(void) { return ""; }
IMPLATFORM_API void ImPlatform_GfxDebugGpuTimer(bool) {}
IMPLATFORM_API size_t ImPlatform_GfxDebugGpuTimings(ImPlatform_GpuTiming*, size_t) { return 0; }

IMPLATFORM_API void ImPlatform_GfxDebugLiveCounts(size_t* resources, size_t* descriptors) { if (resources) *resources = 0; if (descriptors) *descriptors = 0; }

IMPLATFORM_API bool ImPlatform_SupportsDepthDraw(void) { return true; }

IMPLATFORM_API ImTextureID ImPlatform_CreateRenderTextureWithDepth(const ImPlatform_TextureDesc* desc)
{
    ImTextureID tex = ImPlatform_CreateRenderTexture(desc);
    if (!tex)
        return NULL;
    ImPlatform_RTTracking_DX11* entry = g_RTTrackingHead;
    while (entry && entry->pSRV != (ID3D11ShaderResourceView*)tex)
        entry = entry->next;
    D3D11_TEXTURE2D_DESC dd = {};
    dd.Width = desc->width;
    dd.Height = desc->height;
    dd.MipLevels = 1;
    dd.ArraySize = 1;
    dd.Format = DXGI_FORMAT_D32_FLOAT;
    dd.SampleDesc.Count = 1;
    dd.Usage = D3D11_USAGE_DEFAULT;
    dd.BindFlags = D3D11_BIND_DEPTH_STENCIL;
    ID3D11Texture2D* depth = NULL;
    if (!entry || FAILED(g_GfxData.pDevice->CreateTexture2D(&dd, NULL, &depth)) || !depth)
    {
        ImPlatform_DestroyTexture(tex);
        return NULL;
    }
    const HRESULT hr = g_GfxData.pDevice->CreateDepthStencilView(depth, NULL, &entry->pDSV);
    depth->Release();
    if (FAILED(hr))
    {
        ImPlatform_DestroyTexture(tex);
        return NULL;
    }
    return tex;
}

IMPLATFORM_API bool ImPlatform_DrawMesh(const ImPlatform_DrawMeshDesc* desc)
{
    ID3D11DeviceContext* ctx = g_GfxData.pDeviceContext;
    if (!desc || !desc->program || !desc->vertices || !desc->indices || !ctx || desc->texture_count > 16
        || (desc->texture_count && !desc->textures))
        return false;
    ImPlatform_ShaderProgramData_DX11* prog = (ImPlatform_ShaderProgramData_DX11*)desc->program;
    ImPlatform_BufferData_DX11* vb = (ImPlatform_BufferData_DX11*)desc->vertices;
    ImPlatform_BufferData_DX11* ib = (ImPlatform_BufferData_DX11*)desc->indices;
    if (!prog->pVertexShader || !prog->pPixelShader || !vb->pVertexBuffer || !vb->pInputLayout || !ib->pIndexBuffer
        || desc->index_count > ib->ib_desc.index_count)
        return false;

    // Fixed-function states, created once.
    static ID3D11DepthStencilState* depth_states[2][2] = {};    // [test][write]
    static ID3D11BlendState* blend_states[2] = {};              // [alpha]
    static ID3D11RasterizerState* raster_states[2] = {};        // [cull back]
    const int dt = desc->depth_test ? 1 : 0, dw = desc->depth_write ? 1 : 0, ab = desc->alpha_blend ? 1 : 0, cb = desc->cull_back ? 1 : 0;
    if (!depth_states[dt][dw])
    {
        D3D11_DEPTH_STENCIL_DESC d = {};
        d.DepthEnable = dt || dw;
        d.DepthWriteMask = dw ? D3D11_DEPTH_WRITE_MASK_ALL : D3D11_DEPTH_WRITE_MASK_ZERO;
        d.DepthFunc = dt ? D3D11_COMPARISON_LESS_EQUAL : D3D11_COMPARISON_ALWAYS;
        g_GfxData.pDevice->CreateDepthStencilState(&d, &depth_states[dt][dw]);
    }
    if (!blend_states[ab])
    {
        D3D11_BLEND_DESC b = {};
        b.RenderTarget[0].BlendEnable = ab;
        b.RenderTarget[0].SrcBlend = D3D11_BLEND_SRC_ALPHA;
        b.RenderTarget[0].DestBlend = D3D11_BLEND_INV_SRC_ALPHA;
        b.RenderTarget[0].BlendOp = D3D11_BLEND_OP_ADD;
        b.RenderTarget[0].SrcBlendAlpha = D3D11_BLEND_ONE;
        b.RenderTarget[0].DestBlendAlpha = D3D11_BLEND_INV_SRC_ALPHA;
        b.RenderTarget[0].BlendOpAlpha = D3D11_BLEND_OP_ADD;
        b.RenderTarget[0].RenderTargetWriteMask = D3D11_COLOR_WRITE_ENABLE_ALL;
        g_GfxData.pDevice->CreateBlendState(&b, &blend_states[ab]);
    }
    if (!raster_states[cb])
    {
        D3D11_RASTERIZER_DESC r = {};
        r.FillMode = D3D11_FILL_SOLID;
        r.CullMode = cb ? D3D11_CULL_BACK : D3D11_CULL_NONE;
        r.FrontCounterClockwise = TRUE;
        r.DepthClipEnable = TRUE;
        g_GfxData.pDevice->CreateRasterizerState(&r, &raster_states[cb]);
    }
    if (!depth_states[dt][dw] || !blend_states[ab] || !raster_states[cb])
        return false;

    // Per-draw constant buffers (16-byte padded).
    auto make_cb = [&](const void* data, unsigned int size) -> ID3D11Buffer* {
        if (!data || !size)
            return NULL;
        D3D11_BUFFER_DESC bd = {};
        bd.ByteWidth = (size + 15u) & ~15u;
        bd.Usage = D3D11_USAGE_DEFAULT;
        bd.BindFlags = D3D11_BIND_CONSTANT_BUFFER;
        void* padded = calloc(1, bd.ByteWidth);
        if (!padded)
            return NULL;
        memcpy(padded, data, size);
        D3D11_SUBRESOURCE_DATA init = { padded, 0, 0 };
        ID3D11Buffer* buf = NULL;
        g_GfxData.pDevice->CreateBuffer(&bd, &init, &buf);
        free(padded);
        return buf;
    };
    ID3D11Buffer* vcb = make_cb(desc->vs_constants, desc->vs_constants_size);
    ID3D11Buffer* pcb = make_cb(desc->ps_constants, desc->ps_constants_size);

    const UINT stride = vb->vb_desc.vertex_stride, offset = 0;
    vb->bound = ib->bound = true;
    ctx->IASetInputLayout(vb->pInputLayout);
    ctx->IASetVertexBuffers(0, 1, &vb->pVertexBuffer, &stride, &offset);
    ctx->IASetIndexBuffer(ib->pIndexBuffer, ib->ib_desc.format == ImPlatform_IndexFormat_UInt16 ? DXGI_FORMAT_R16_UINT : DXGI_FORMAT_R32_UINT, 0);
    ctx->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
    ctx->VSSetShader(prog->pVertexShader, NULL, 0);
    ctx->PSSetShader(prog->pPixelShader, NULL, 0);
    ctx->GSSetShader(NULL, NULL, 0);
    ctx->HSSetShader(NULL, NULL, 0);
    ctx->DSSetShader(NULL, NULL, 0);
    ctx->VSSetConstantBuffers(0, 1, &vcb);
    ctx->PSSetConstantBuffers(0, 1, &pcb);
    ID3D11ShaderResourceView* srvs[16] = {};
    for (unsigned int i = 0; i < desc->texture_count; i++)
        srvs[i] = (ID3D11ShaderResourceView*)desc->textures[i];
    if (desc->texture_count)
        ctx->PSSetShaderResources(0, desc->texture_count, srvs);
    if (g_Samplers[1][0])
        ctx->PSSetSamplers(0, 1, &g_Samplers[1][0]);
    const float factor[4] = { 0, 0, 0, 0 };
    ctx->OMSetDepthStencilState(depth_states[dt][dw], 0);
    ctx->OMSetBlendState(blend_states[ab], factor, 0xffffffff);
    ctx->RSSetState(raster_states[cb]);
    ctx->DrawIndexed(desc->index_count, 0, 0);

    // Unbind inputs so the textures can be render targets later.
    ID3D11ShaderResourceView* none[16] = {};
    if (desc->texture_count)
        ctx->PSSetShaderResources(0, desc->texture_count, none);
    if (vcb)
        vcb->Release();
    if (pcb)
        pcb->Release();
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
    ImPlatform_ShaderProgramData_DX11* program_data = (ImPlatform_ShaderProgramData_DX11*)program;
    ImPlatform_UseShaderProgram(program);
    if (program_data->pBlendState)
    {
        const float blend_factor[4] = { 0.0f, 0.0f, 0.0f, 0.0f };
        g_GfxData.pDeviceContext->OMSetBlendState(program_data->pBlendState, blend_factor, 0xffffffff);
    }
    if (program_data->pInputLayout)
        g_GfxData.pDeviceContext->IASetInputLayout(program_data->pInputLayout);
    if (program_data->pPixelConstantBuffer && program_data->pixelConstantDataDirty && program_data->pPixelConstantData)
    {
        D3D11_MAPPED_SUBRESOURCE mapped_resource;
        if (g_GfxData.pDeviceContext->Map(program_data->pPixelConstantBuffer, 0, D3D11_MAP_WRITE_DISCARD, 0, &mapped_resource) == S_OK)
        {
            memcpy(mapped_resource.pData, program_data->pPixelConstantData, program_data->pixelConstantDataSize);
            g_GfxData.pDeviceContext->Unmap(program_data->pPixelConstantBuffer, 0);
            program_data->pixelConstantDataDirty = false;
        }
        g_GfxData.pDeviceContext->PSSetConstantBuffers(1, 1, &program_data->pPixelConstantBuffer);
        g_GfxData.pDeviceContext->VSSetConstantBuffers(1, 1, &program_data->pPixelConstantBuffer);     // b1 in both stages
    }
    else if (program_data->pPixelConstantBuffer)
    {
        // Even if not dirty, ensure the constant buffer is bound
        g_GfxData.pDeviceContext->PSSetConstantBuffers(1, 1, &program_data->pPixelConstantBuffer);
        g_GfxData.pDeviceContext->VSSetConstantBuffers(1, 1, &program_data->pPixelConstantBuffer);     // b1 in both stages
    }
}

IMPLATFORM_API void ImPlatform_DrawQuadNow(ImPlatform_ShaderProgram program, ImVec4 dst_rect, ImVec4 uv_rect)
{
    if (!program || !g_GfxData.pDevice || !g_GfxData.pDeviceContext)
        return;
    ID3D11DeviceContext* ctx = g_GfxData.pDeviceContext;
    if (!g_QuadVB)
    {
        D3D11_BUFFER_DESC bd = {};
        bd.ByteWidth = 4 * sizeof(ImDrawVert);
        bd.Usage = D3D11_USAGE_DYNAMIC;
        bd.BindFlags = D3D11_BIND_VERTEX_BUFFER;
        bd.CPUAccessFlags = D3D11_CPU_ACCESS_WRITE;
        g_GfxData.pDevice->CreateBuffer(&bd, NULL, &g_QuadVB);
        const unsigned short idx[6] = { 0, 1, 2, 0, 2, 3 };
        D3D11_BUFFER_DESC ib = {};
        ib.ByteWidth = sizeof(idx);
        ib.Usage = D3D11_USAGE_IMMUTABLE;
        ib.BindFlags = D3D11_BIND_INDEX_BUFFER;
        D3D11_SUBRESOURCE_DATA init = { idx, 0, 0 };
        g_GfxData.pDevice->CreateBuffer(&ib, &init, &g_QuadIB);
        D3D11_BUFFER_DESC cb = {};
        cb.ByteWidth = 64;
        cb.Usage = D3D11_USAGE_DYNAMIC;
        cb.BindFlags = D3D11_BIND_CONSTANT_BUFFER;
        cb.CPUAccessFlags = D3D11_CPU_ACCESS_WRITE;
        g_GfxData.pDevice->CreateBuffer(&cb, NULL, &g_QuadCB);
    }
    if (!g_QuadVB || !g_QuadIB || !g_QuadCB)
        return;

    // Program, input layout and its pending pixel constants (b1)
    ImPlatform_BeginCustomShader_Render(program);

    // Projection for the current target, in its pixels (b0, as Dear ImGui's backend lays it out)
    unsigned int tw = 0, th = 0;
    ImPlatform_GetCurrentTargetSize(&tw, &th);
    if (tw == 0 || th == 0)
        return;
    const float L = 0.0f, R = (float)tw, T = 0.0f, B = (float)th;
    const float mvp[4][4] = {
        { 2.0f / (R - L),     0.0f,              0.0f, 0.0f },
        { 0.0f,               2.0f / (T - B),    0.0f, 0.0f },
        { 0.0f,               0.0f,              0.5f, 0.0f },
        { (R + L) / (L - R),  (T + B) / (B - T), 0.5f, 1.0f },
    };
    D3D11_MAPPED_SUBRESOURCE mapped;
    if (ctx->Map(g_QuadCB, 0, D3D11_MAP_WRITE_DISCARD, 0, &mapped) != S_OK)
        return;
    memcpy(mapped.pData, mvp, sizeof(mvp));
    ctx->Unmap(g_QuadCB, 0);

    if (ctx->Map(g_QuadVB, 0, D3D11_MAP_WRITE_DISCARD, 0, &mapped) != S_OK)
        return;
    ImDrawVert* v = (ImDrawVert*)mapped.pData;
    const ImU32 white = IM_COL32_WHITE;
    v[0].pos = ImVec2(dst_rect.x, dst_rect.y); v[0].uv = ImVec2(uv_rect.x, uv_rect.y); v[0].col = white;
    v[1].pos = ImVec2(dst_rect.z, dst_rect.y); v[1].uv = ImVec2(uv_rect.z, uv_rect.y); v[1].col = white;
    v[2].pos = ImVec2(dst_rect.z, dst_rect.w); v[2].uv = ImVec2(uv_rect.z, uv_rect.w); v[2].col = white;
    v[3].pos = ImVec2(dst_rect.x, dst_rect.w); v[3].uv = ImVec2(uv_rect.x, uv_rect.w); v[3].col = white;
    ctx->Unmap(g_QuadVB, 0);

    const UINT stride = sizeof(ImDrawVert), offset = 0;
    ctx->IASetVertexBuffers(0, 1, &g_QuadVB, &stride, &offset);
    ctx->IASetIndexBuffer(g_QuadIB, DXGI_FORMAT_R16_UINT, 0);
    ctx->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
    ctx->VSSetConstantBuffers(0, 1, &g_QuadCB);
    ctx->DrawIndexed(6, 0, 0);
}

IMPLATFORM_API void* ImPlatform_PushShaderConstants(const void* data, unsigned int size)
{
    if (!data || size == 0) return nullptr;

    D3D11_BUFFER_DESC cbDesc = {};
    cbDesc.ByteWidth = (size + 15) & ~15;
    cbDesc.Usage = D3D11_USAGE_IMMUTABLE;
    cbDesc.BindFlags = D3D11_BIND_CONSTANT_BUFFER;

    D3D11_SUBRESOURCE_DATA initData = {};
    initData.pSysMem = data;

    ID3D11Buffer* pBuffer = nullptr;
    HRESULT hr = g_GfxData.pDevice->CreateBuffer(&cbDesc, &initData, &pBuffer);
    if (FAILED(hr) || !pBuffer) return nullptr;

    g_GfxData.pDeviceContext->PSSetConstantBuffers(1, 1, &pBuffer);

    g_GfxData.pDeviceContext->VSSetConstantBuffers(1, 1, &pBuffer);     // b1 in both stages
    return (void*)pBuffer;
}

IMPLATFORM_API void ImPlatform_PopShaderConstants(void* handle)
{
    if (handle)
        ((ID3D11Buffer*)handle)->Release();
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
// HDR output - DirectX 11 Implementation
// ============================================================================

static void ImPlatform_DX11_CreateHdrPlanes(UINT width, UINT height)
{
    D3D11_TEXTURE2D_DESC desc = {};
    desc.Width = width;
    desc.Height = height;
    desc.MipLevels = 1;
    desc.ArraySize = 1;
    desc.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
    desc.SampleDesc.Count = 1;
    desc.Usage = D3D11_USAGE_DEFAULT;
    desc.BindFlags = D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_RENDER_TARGET;
    ID3D11Texture2D* ui = NULL;
    if (SUCCEEDED(g_GfxData.pDevice->CreateTexture2D(&desc, NULL, &ui)))
    {
        g_GfxData.pDevice->CreateRenderTargetView(ui, NULL, &g_GfxData.pRenderTargetView);
        g_GfxData.pDevice->CreateShaderResourceView(ui, NULL, &g_HdrUiSRV);
        ui->Release();
    }
    ImPlatform_TextureDesc content = ImPlatform_TextureDesc_Default(width, height);
    content.format = ImPlatform_PixelFormat_RGBA16F;
    g_HdrContent = ImPlatform_CreateRenderTexture(&content);
}

static bool ImPlatform_DX11_CreateHdrPass()
{
    if (g_HdrVS && g_HdrPS && g_HdrCB)
        return true;
    const char* source = ImPlatform_Hdr_HLSL();
    const char* entries[2] = { "vs_main", "ps_main" };
    const char* targets[2] = { "vs_5_0", "ps_5_0" };
    for (int i = 0; i < 2; i++)
    {
        ID3DBlob* code = NULL;
        ID3DBlob* errors = NULL;
        if (SUCCEEDED(D3DCompile(source, strlen(source), "ImPlatform_hdr", NULL, NULL, entries[i], targets[i], 0, 0, &code, &errors)))
        {
            if (i == 0 && !g_HdrVS)
                g_GfxData.pDevice->CreateVertexShader(code->GetBufferPointer(), code->GetBufferSize(), NULL, &g_HdrVS);
            if (i == 1 && !g_HdrPS)
                g_GfxData.pDevice->CreatePixelShader(code->GetBufferPointer(), code->GetBufferSize(), NULL, &g_HdrPS);
        }
        if (errors)
        {
            fprintf(stderr, "[ImPlatform HDR] %s\n", (const char*)errors->GetBufferPointer());
            errors->Release();
        }
        if (code)
            code->Release();
    }
    D3D11_BUFFER_DESC cb = {};
    cb.ByteWidth = sizeof(ImPlatform_HdrConstants);
    cb.Usage = D3D11_USAGE_DEFAULT;
    cb.BindFlags = D3D11_BIND_CONSTANT_BUFFER;
    if (!g_HdrCB)
        g_GfxData.pDevice->CreateBuffer(&cb, NULL, &g_HdrCB);
    return g_HdrVS && g_HdrPS && g_HdrCB;
}

// The swap chain's format for an output: 8-bit for Off and SDR
static DXGI_FORMAT ImPlatform_DX11_HdrFormat(ImPlatform_HdrOutput output)
{
    return output == ImPlatform_HdrOutput_HDR10 ? DXGI_FORMAT_R10G10B10A2_UNORM
         : output == ImPlatform_HdrOutput_scRGB ? DXGI_FORMAT_R16G16B16A16_FLOAT : DXGI_FORMAT_R8G8B8A8_UNORM;
}

// A flip model swap chain (as the device's own) of the output's format and color space: 8-bit for Off and SDR. A
// window that had a flip model swap chain cannot go back to the bit-block transfer kind. When the output's cannot be
// had, an 8-bit one: false then.
static bool ImPlatform_DX11_CreateSwapChain(ImPlatform_HdrOutput output)
{
    IDXGIFactory2* factory = NULL;
    if (FAILED(g_GfxData.pSwapChain->GetParent(IID_PPV_ARGS(&factory))))
        return false;
    g_GfxData.pDeviceContext->ClearState();
    g_GfxData.pDeviceContext->Flush();      // The old swap chain's buffers go with it, not later: the window takes a new one
    g_GfxData.pSwapChain->Release();
    g_GfxData.pSwapChain = NULL;
    const ImPlatform_HdrOutput attempts[2] = { output, ImPlatform_HdrOutput_SDR };
    bool wanted = true;
    for (int i = 0; i < 2 && !g_GfxData.pSwapChain; i++)
    {
        wanted = i == 0;
        DXGI_SWAP_CHAIN_DESC1 desc = {};
        desc.Format = ImPlatform_DX11_HdrFormat(attempts[i]);
        desc.SampleDesc.Count = 1;
        desc.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT;
        desc.BufferCount = 2;
        desc.SwapEffect = DXGI_SWAP_EFFECT_FLIP_DISCARD;
        desc.Flags = g_SwapChainFlags;
        IDXGISwapChain1* swap_chain = NULL;
        if (FAILED(factory->CreateSwapChainForHwnd(g_GfxData.pDevice, g_SwapChainWindow, &desc, NULL, NULL, &swap_chain)))
            continue;
        IDXGISwapChain3* swap_chain3 = NULL;
        const DXGI_COLOR_SPACE_TYPE space = attempts[i] == ImPlatform_HdrOutput_HDR10 ? DXGI_COLOR_SPACE_RGB_FULL_G2084_NONE_P2020
                                          : attempts[i] == ImPlatform_HdrOutput_scRGB ? DXGI_COLOR_SPACE_RGB_FULL_G10_NONE_P709
                                          : DXGI_COLOR_SPACE_RGB_FULL_G22_NONE_P709;
        if (SUCCEEDED(swap_chain->QueryInterface(IID_PPV_ARGS(&swap_chain3))) && SUCCEEDED(swap_chain3->SetColorSpace1(space)))
            swap_chain->QueryInterface(IID_PPV_ARGS(&g_GfxData.pSwapChain));
        if (swap_chain3)
            swap_chain3->Release();
        swap_chain->Release();
        if (!g_GfxData.pSwapChain)
            g_GfxData.pDeviceContext->Flush();
    }
    factory->MakeWindowAssociation(g_SwapChainWindow, DXGI_MWA_NO_ALT_ENTER);
    factory->Release();
    return g_GfxData.pSwapChain != NULL && wanted;
}

static void ImPlatform_DX11_ApplyHdr()
{
    float paper_white = 0.0f, peak = 0.0f;
    ImPlatform_HdrOutput output = ImPlatform_Hdr_Resolve(&paper_white, &peak);
    if (output != ImPlatform_HdrOutput_Off && !ImPlatform_DX11_CreateHdrPass())
        output = ImPlatform_HdrOutput_Off;
    if (output == g_HdrOutput)
    {
        // Same swap chain and planes (Auto resolving to what runs, paper white or peak changed): the constants only
        ImPlatform_Hdr_Constants(output, paper_white, peak, &g_HdrConstants);
        return;
    }
    CleanupRenderTarget();
    g_GfxData.pDeviceContext->OMSetRenderTargets(0, NULL, NULL);
    if (ImPlatform_DX11_HdrFormat(g_HdrOutput) != ImPlatform_DX11_HdrFormat(output) && !ImPlatform_DX11_CreateSwapChain(output))
    {
        fprintf(stderr, "[ImPlatform HDR] no swap chain for the output %d: SDR\n", (int)output);
        if (output != ImPlatform_HdrOutput_Off)
            output = ImPlatform_HdrOutput_SDR;
        peak = paper_white;
    }
    g_HdrOutput = output;
    ImPlatform_Hdr_Constants(output, paper_white, peak, &g_HdrConstants);
    if (g_GfxData.pSwapChain)
        CreateRenderTarget();
}

static void ImPlatform_DX11_HdrPass()
{
    ID3D11DeviceContext* ctx = g_GfxData.pDeviceContext;
    ID3D11ShaderResourceView* content = (ID3D11ShaderResourceView*)g_HdrContent;
    if (!g_HdrSwapRTV || !g_HdrUiSRV || !content)
        return;
    ctx->UpdateSubresource(g_HdrCB, 0, NULL, &g_HdrConstants, 0, 0);
    ctx->OMSetRenderTargets(1, &g_HdrSwapRTV, NULL);
    const D3D11_VIEWPORT viewport = { 0.0f, 0.0f, (float)g_ImPlatform_BackbufferW, (float)g_ImPlatform_BackbufferH, 0.0f, 1.0f };
    ctx->RSSetViewports(1, &viewport);
    ctx->RSSetState(NULL);
    ctx->OMSetBlendState(NULL, NULL, 0xFFFFFFFF);
    ctx->OMSetDepthStencilState(NULL, 0);
    ctx->IASetInputLayout(NULL);
    ctx->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
    ctx->VSSetShader(g_HdrVS, NULL, 0);
    ctx->GSSetShader(NULL, NULL, 0);
    ctx->PSSetShader(g_HdrPS, NULL, 0);
    ctx->PSSetConstantBuffers(0, 1, &g_HdrCB);
    ID3D11ShaderResourceView* planes[2] = { content, g_HdrUiSRV };
    ctx->PSSetShaderResources(0, 2, planes);
    ctx->Draw(3, 0);
    ID3D11ShaderResourceView* unbound[2] = {};
    ctx->PSSetShaderResources(0, 2, unbound);   // The planes are render targets again next frame
    ctx->OMSetRenderTargets(1, &g_GfxData.pRenderTargetView, NULL);
}

IMPLATFORM_API ImPlatform_HdrOutput ImPlatform_GetHdrOutput(float* paper_white, float* peak)
{
    const bool on = g_HdrOutput != ImPlatform_HdrOutput_Off;
    if (paper_white) *paper_white = on ? g_HdrConstants.params[0] : 0.0f;
    if (peak)        *peak = on ? g_HdrConstants.params[1] : 0.0f;
    return g_HdrOutput;
}

IMPLATFORM_API ImTextureID ImPlatform_GetHdrContentTarget(void)
{
    return g_HdrContent;
}

IMPLATFORM_API bool ImPlatform_CopyHdrOutput(ImTextureID dst)
{
    if (!dst || !g_GfxData.pSwapChain)
        return false;
    ID3D11Texture2D* buffer = NULL;
    if (FAILED(g_GfxData.pSwapChain->GetBuffer(0, __uuidof(ID3D11Texture2D), (void**)&buffer)) || !buffer)
        return false;
    ID3D11Resource* target = NULL;
    ((ID3D11ShaderResourceView*)dst)->GetResource(&target);
    if (target)
    {
        g_GfxData.pDeviceContext->CopyResource(target, buffer);
        target->Release();
    }
    buffer->Release();
    return target != NULL;
}

#endif // IM_GFX_DIRECTX11
