// dear imgui: Graphics API Abstraction - DirectX 12 Backend
// This handles D3D12 device creation, rendering, and presentation

#include "ImPlatform_Internal.h"

#ifdef IM_GFX_DIRECTX12

#include <stdio.h>
#include <d3dcompiler.h>
#include <string>
#include <algorithm>
#include <unordered_map>
#pragma comment(lib, "d3dcompiler.lib")

#include "../imgui/backends/imgui_impl_dx12.h"

#ifdef _DEBUG
#define DX12_ENABLE_DEBUG_LAYER
#endif

#ifdef DX12_ENABLE_DEBUG_LAYER
#include <dxgidebug.h>
#pragma comment(lib, "dxguid.lib")
#endif
#include <dxgi1_6.h>

static char g_P12_AdapterName[256] = "";     // ImPlatform_GfxAdapterName (UTF-8).

#define APP_SRV_HEAP_SIZE 8192     // ImGui textures plus application textures (ImPlatform_CreateTexture and friends)

// Descriptor heap allocator (from example_win32_directx12)
struct ExampleDescriptorHeapAllocator
{
    ID3D12DescriptorHeap* Heap;
    D3D12_DESCRIPTOR_HEAP_TYPE HeapType;
    D3D12_CPU_DESCRIPTOR_HANDLE HeapStartCpu;
    D3D12_GPU_DESCRIPTOR_HANDLE HeapStartGpu;
    UINT HeapHandleIncrement;
    int* FreeIndices;
    int FreeIndicesCount;
    int FreeIndicesCapacity;

    ExampleDescriptorHeapAllocator() : Heap(NULL), HeapType(D3D12_DESCRIPTOR_HEAP_TYPE_NUM_TYPES),
        HeapHandleIncrement(0), FreeIndices(NULL), FreeIndicesCount(0), FreeIndicesCapacity(0) {}

    void Create(ID3D12Device* device, ID3D12DescriptorHeap* heap)
    {
        Heap = heap;
        D3D12_DESCRIPTOR_HEAP_DESC desc = heap->GetDesc();
        HeapType = desc.Type;
        HeapStartCpu = Heap->GetCPUDescriptorHandleForHeapStart();
        HeapStartGpu = Heap->GetGPUDescriptorHandleForHeapStart();
        HeapHandleIncrement = device->GetDescriptorHandleIncrementSize(HeapType);

        FreeIndicesCapacity = (int)desc.NumDescriptors;
        FreeIndices = new int[FreeIndicesCapacity];
        for (int n = desc.NumDescriptors; n > 0; n--)
            FreeIndices[FreeIndicesCount++] = n - 1;
    }

    void Destroy()
    {
        if (FreeIndices)
        {
            delete[] FreeIndices;
            FreeIndices = NULL;
        }
        Heap = NULL;
        FreeIndicesCount = 0;
        FreeIndicesCapacity = 0;
    }

    void Alloc(D3D12_CPU_DESCRIPTOR_HANDLE* out_cpu, D3D12_GPU_DESCRIPTOR_HANDLE* out_gpu)
    {
        IM_ASSERT(FreeIndicesCount > 0 && "SRV descriptor heap is full (APP_SRV_HEAP_SIZE)");
        int idx = FreeIndices[--FreeIndicesCount];
        out_cpu->ptr = HeapStartCpu.ptr + (idx * HeapHandleIncrement);
        out_gpu->ptr = HeapStartGpu.ptr + (idx * HeapHandleIncrement);
    }

    void Free(D3D12_CPU_DESCRIPTOR_HANDLE cpu, D3D12_GPU_DESCRIPTOR_HANDLE gpu)
    {
        int cpu_idx = (int)((cpu.ptr - HeapStartCpu.ptr) / HeapHandleIncrement);
        int gpu_idx = (int)((gpu.ptr - HeapStartGpu.ptr) / HeapHandleIncrement);
        IM_ASSERT(cpu_idx == gpu_idx);
        IM_ASSERT(FreeIndicesCount < FreeIndicesCapacity);
        FreeIndices[FreeIndicesCount++] = cpu_idx;
        (void)gpu_idx;
    }
};

// Global state
static ImPlatform_GfxData_DX12 g_GfxData = { 0 };
unsigned int g_ImPlatform_BackbufferW = 0;
unsigned int g_ImPlatform_BackbufferH = 0;
static ExampleDescriptorHeapAllocator g_SrvDescHeapAlloc;
static void ImPlatform_DX12_FlushWork();     // Resource layer (end of this file).
static void ImPlatform_DX12_ReleaseAll();
static void ImPlatform_DX12_DeferRelease(IUnknown* object);
static void ImPlatform_DX12_EndFrame(UINT64 fence);

// Render texture tracking
struct ImPlatform_RTTracking_DX12 {
    ID3D12Resource*             pTexture;
    D3D12_CPU_DESCRIPTOR_HANDLE rtvCpuHandle;
    D3D12_GPU_DESCRIPTOR_HANDLE srvGpuHandle;
    unsigned int                width, height;
    DXGI_FORMAT                 format;
    ImPlatform_RTTracking_DX12* next;
};
static ImPlatform_RTTracking_DX12* g_RTTrackingHead = NULL;

// Small RTV descriptor heap dedicated to render textures (created lazily)
static ID3D12DescriptorHeap*   g_RTVTexDescHeap     = NULL;
static UINT                    g_RTVTexDescOffset    = 0;
static UINT                    g_RTVTexDescStride    = 0;
static const UINT              g_RTVTexDescCapacity  = 16;

// The entry that is currently acting as render target (set by BeginRenderToTexture)
static ImPlatform_RTTracking_DX12* g_ActiveRTEntry = NULL;

// Uniform block API state
static ImPlatform_ShaderProgram g_CurrentUniformBlockProgram = nullptr;
static void* g_UniformBlockData = nullptr;
static size_t g_UniformBlockSize = 0;

// Current draw data for custom shader rendering (needed for multi-viewport)
static ImDrawData* g_CurrentDrawData = nullptr;

// Custom shader state of the command list being recorded (draw callbacks): the program bound last (ImPlatform_DrawIndexed
// draws with it) and the b1 constants of ImPlatform_PushShaderConstants, until ImPlatform_PopShaderConstants.
struct ImPlatform_ShaderProgramData_DX12;
static ImPlatform_ShaderProgramData_DX12* g_P12_Program = NULL;
static UINT64 g_P12_PushedConstants = 0;
static bool ImP12_PushedTargetSize(UINT* width, UINT* height);     // A target pushed by ImPlatform_PushRenderTarget.
static DXGI_FORMAT ImP12_CurrentTargetFormat();     // The format of the target draw callbacks render into.

// HDR output (ImPlatform_SetHdr): while it runs, the UI plane is the frame's main target in place of the back buffer,
// and the final pass draws both planes into the back buffer
static ImPlatform_HdrOutput  g_HdrOutput = ImPlatform_HdrOutput_Off;
static ImPlatform_HdrConstants g_HdrConstants = {};
static ImTextureID           g_HdrUi = 0;           // RGBA8 render texture: Dear ImGui's draws
static ImTextureID           g_HdrContent = 0;      // RGBA16F render texture: ImPlatform_GetHdrContentTarget
static ID3D12RootSignature*  g_HdrRoot = NULL;
static ID3D12PipelineState*  g_HdrPSO = NULL;
static DXGI_FORMAT           g_HdrPSOFormat = DXGI_FORMAT_UNKNOWN;     // The swap chain format g_HdrPSO draws to
static void ImPlatform_DX12_CreateHdrPlanes(UINT width, UINT height);
static void ImPlatform_DX12_DestroyHdrPlanes();
static void ImPlatform_DX12_ApplyHdr();
static void ImPlatform_DX12_HdrBegin(ID3D12GraphicsCommandList* list);
static void ImPlatform_DX12_HdrPass(ID3D12GraphicsCommandList* list, UINT back_buffer);

// Helper functions
static void CreateRenderTarget()
{
    for (UINT i = 0; i < IM_DX12_NUM_BACK_BUFFERS; i++)
    {
        ID3D12Resource* pBackBuffer = NULL;
        g_GfxData.pSwapChain->GetBuffer(i, IID_PPV_ARGS(&pBackBuffer));
        g_GfxData.pDevice->CreateRenderTargetView(pBackBuffer, NULL, g_GfxData.renderTargetDescriptor[i]);
        g_GfxData.pRenderTargetResource[i] = pBackBuffer;
    }

    // Update stored backbuffer size
    if (g_GfxData.pRenderTargetResource[0])
    {
        D3D12_RESOURCE_DESC bbDesc = g_GfxData.pRenderTargetResource[0]->GetDesc();
        g_ImPlatform_BackbufferW = (unsigned int)bbDesc.Width;
        g_ImPlatform_BackbufferH = (unsigned int)bbDesc.Height;
        if (g_HdrOutput != ImPlatform_HdrOutput_Off)
            ImPlatform_DX12_CreateHdrPlanes((UINT)bbDesc.Width, bbDesc.Height);
    }
}

// Waits for every handle, without waiting forever on a lost device (same as upstream example_win32_directx12): a
// removed device never signals its fence or the swap chain's waitable object again. False: the device is lost, or the
// wait failed.
static bool ImP12_WaitForObjects(HANDLE* handles, UINT count)
{
    for (;;)
    {
        const DWORD result = ::WaitForMultipleObjects(count, handles, TRUE, 1000);     // A wait that times out consumes no signal
        if (result != WAIT_TIMEOUT)
            return result != WAIT_FAILED;
        if (!g_GfxData.pDevice || FAILED(g_GfxData.pDevice->GetDeviceRemovedReason()))
            return false;
    }
}

// Wait for all command lists submitted to the queue so far to complete (same as upstream example_win32_directx12)
static void WaitForPendingOperations()
{
    if (!g_GfxData.pCommandQueue || !g_GfxData.pFence || !g_GfxData.hFenceEvent)
        return; // Device creation failed half-way
    if (FAILED(g_GfxData.pCommandQueue->Signal(g_GfxData.pFence, ++g_GfxData.uFenceLastSignaledValue)))
        return; // Device lost: nothing left to wait for

    if (FAILED(g_GfxData.pFence->SetEventOnCompletion(g_GfxData.uFenceLastSignaledValue, g_GfxData.hFenceEvent)))
        return;
    ImP12_WaitForObjects(&g_GfxData.hFenceEvent, 1);
}

static void CleanupRenderTarget()
{
    WaitForPendingOperations();
    ImPlatform_DX12_DestroyHdrPlanes();

    for (UINT i = 0; i < IM_DX12_NUM_BACK_BUFFERS; i++)
    {
        if (g_GfxData.pRenderTargetResource[i])
        {
            g_GfxData.pRenderTargetResource[i]->Release();
            g_GfxData.pRenderTargetResource[i] = NULL;
        }
    }
}

// Wait for the swapchain and for the GPU to be done with the next frame context (same as upstream example_win32_directx12)
static ImPlatform_FrameContext_DX12* WaitForNextFrameContext()
{
    ImPlatform_FrameContext_DX12* frameCtx = &g_GfxData.frameContext[g_GfxData.uFrameIndex % IM_DX12_NUM_FRAMES_IN_FLIGHT];
    // On a lost device the waits give up and the frame goes on: its calls fail without effect, and the application
    // sees ImPlatform_GfxDeviceLost().
    if (g_GfxData.pFence->GetCompletedValue() < frameCtx->uFenceValue
        && SUCCEEDED(g_GfxData.pFence->SetEventOnCompletion(frameCtx->uFenceValue, g_GfxData.hFenceEvent)))
    {
        HANDLE waitableObjects[] = { g_GfxData.hSwapChainWaitableObject, g_GfxData.hFenceEvent };
        ImP12_WaitForObjects(waitableObjects, 2);
    }
    else
    {
        ImP12_WaitForObjects(&g_GfxData.hSwapChainWaitableObject, 1);
    }

    return frameCtx;
}

// C callbacks for descriptor allocator
static void DescriptorAllocCallback(ImGui_ImplDX12_InitInfo*, D3D12_CPU_DESCRIPTOR_HANDLE* out_cpu, D3D12_GPU_DESCRIPTOR_HANDLE* out_gpu)
{
    g_SrvDescHeapAlloc.Alloc(out_cpu, out_gpu);
}

static void DescriptorFreeCallback(ImGui_ImplDX12_InitInfo*, D3D12_CPU_DESCRIPTOR_HANDLE cpu, D3D12_GPU_DESCRIPTOR_HANDLE gpu)
{
    g_SrvDescHeapAlloc.Free(cpu, gpu);
}

// Internal API - Create DX12 device
bool ImPlatform_Gfx_CreateDevice_DX12(HWND hWnd, ImPlatform_GfxData_DX12* pData)
{
    // Setup swap chain
    DXGI_SWAP_CHAIN_DESC1 sd;
    ZeroMemory(&sd, sizeof(sd));
    sd.BufferCount = IM_DX12_NUM_BACK_BUFFERS;
    sd.Width = 0;
    sd.Height = 0;
    sd.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
    sd.Flags = DXGI_SWAP_CHAIN_FLAG_FRAME_LATENCY_WAITABLE_OBJECT;
    sd.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT;
    sd.SampleDesc.Count = 1;
    sd.SampleDesc.Quality = 0;
    sd.SwapEffect = DXGI_SWAP_EFFECT_FLIP_DISCARD;
    sd.AlphaMode = DXGI_ALPHA_MODE_UNSPECIFIED;
    sd.Scaling = DXGI_SCALING_STRETCH;
    sd.Stereo = FALSE;

    // Enable debug layer
#ifdef DX12_ENABLE_DEBUG_LAYER
    ID3D12Debug* pdx12Debug = NULL;
    if (SUCCEEDED(D3D12GetDebugInterface(IID_PPV_ARGS(&pdx12Debug))))
        pdx12Debug->EnableDebugLayer();
#endif

    // Create device on the high-performance adapter: hybrid systems (laptops) otherwise default to the integrated GPU.
    // IMPLATFORM_GPU=default keeps the system's default adapter.
    D3D_FEATURE_LEVEL featureLevel = D3D_FEATURE_LEVEL_11_0;
    IDXGIAdapter1* adapter = NULL;
    {
        const char* pref = getenv("IMPLATFORM_GPU");
        IDXGIFactory6* factory6 = NULL;
        if (!(pref && strcmp(pref, "default") == 0) && SUCCEEDED(CreateDXGIFactory1(IID_PPV_ARGS(&factory6))))
        {
            if (FAILED(factory6->EnumAdapterByGpuPreference(0, DXGI_GPU_PREFERENCE_HIGH_PERFORMANCE, IID_PPV_ARGS(&adapter))))
                adapter = NULL;
            factory6->Release();
        }
    }
    if (D3D12CreateDevice(adapter, featureLevel, IID_PPV_ARGS(&pData->pDevice)) != S_OK)
    {
        if (adapter)
            adapter->Release();
        adapter = NULL;
        if (D3D12CreateDevice(NULL, featureLevel, IID_PPV_ARGS(&pData->pDevice)) != S_OK)
            return false;
    }
    {
        // The adapter actually used (the device's LUID), for diagnostics and benchmark reports.
        g_P12_AdapterName[0] = 0;
        IDXGIFactory4* factory4 = NULL;
        IDXGIAdapter1* used = NULL;
        if (SUCCEEDED(CreateDXGIFactory1(IID_PPV_ARGS(&factory4))))
        {
            if (SUCCEEDED(factory4->EnumAdapterByLuid(pData->pDevice->GetAdapterLuid(), IID_PPV_ARGS(&used))))
            {
                DXGI_ADAPTER_DESC1 desc;
                if (SUCCEEDED(used->GetDesc1(&desc)))
                    WideCharToMultiByte(CP_UTF8, 0, desc.Description, -1, g_P12_AdapterName, (int)sizeof(g_P12_AdapterName), NULL, NULL);
                used->Release();
            }
            factory4->Release();
        }
    }
    if (adapter)
        adapter->Release();

#ifdef DX12_ENABLE_DEBUG_LAYER
    if (pdx12Debug != NULL)
    {
        pdx12Debug->Release();
        pdx12Debug = NULL;
    }
#endif

    // Create command queue
    {
        D3D12_COMMAND_QUEUE_DESC desc = {};
        desc.Type = D3D12_COMMAND_LIST_TYPE_DIRECT;
        desc.Flags = D3D12_COMMAND_QUEUE_FLAG_NONE;
        desc.NodeMask = 1;
        if (pData->pDevice->CreateCommandQueue(&desc, IID_PPV_ARGS(&pData->pCommandQueue)) != S_OK)
            return false;
    }

    // Create command allocators
    for (UINT i = 0; i < IM_DX12_NUM_FRAMES_IN_FLIGHT; i++)
        if (pData->pDevice->CreateCommandAllocator(D3D12_COMMAND_LIST_TYPE_DIRECT, IID_PPV_ARGS(&pData->frameContext[i].pCommandAllocator)) != S_OK)
            return false;

    // Create command list
    if (pData->pDevice->CreateCommandList(0, D3D12_COMMAND_LIST_TYPE_DIRECT, pData->frameContext[0].pCommandAllocator, NULL, IID_PPV_ARGS(&pData->pCommandList)) != S_OK ||
        pData->pCommandList->Close() != S_OK)
        return false;

    // Create fence
    if (pData->pDevice->CreateFence(0, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(&pData->pFence)) != S_OK)
        return false;

    pData->hFenceEvent = CreateEvent(NULL, FALSE, FALSE, NULL);
    if (pData->hFenceEvent == NULL)
        return false;

    // Create swap chain
    {
        IDXGIFactory5* dxgiFactory = NULL;
        IDXGISwapChain1* swapChain1 = NULL;
        if (CreateDXGIFactory1(IID_PPV_ARGS(&dxgiFactory)) != S_OK)
            return false;

        BOOL allow_tearing = FALSE;
        dxgiFactory->CheckFeatureSupport(DXGI_FEATURE_PRESENT_ALLOW_TEARING, &allow_tearing, sizeof(allow_tearing));
        pData->bSwapChainTearingSupport = (allow_tearing == TRUE);
        if (pData->bSwapChainTearingSupport)
            sd.Flags |= DXGI_SWAP_CHAIN_FLAG_ALLOW_TEARING;

        if (dxgiFactory->CreateSwapChainForHwnd(pData->pCommandQueue, hWnd, &sd, NULL, NULL, &swapChain1) != S_OK)
            return false;
        if (swapChain1->QueryInterface(IID_PPV_ARGS(&pData->pSwapChain)) != S_OK)
            return false;
        if (pData->bSwapChainTearingSupport)
            dxgiFactory->MakeWindowAssociation(hWnd, DXGI_MWA_NO_ALT_ENTER);

        swapChain1->Release();
        dxgiFactory->Release();
        pData->pSwapChain->SetMaximumFrameLatency(IM_DX12_NUM_BACK_BUFFERS);
        pData->hSwapChainWaitableObject = pData->pSwapChain->GetFrameLatencyWaitableObject();
    }

    // Create descriptor heaps
    {
        D3D12_DESCRIPTOR_HEAP_DESC desc = {};
        desc.Type = D3D12_DESCRIPTOR_HEAP_TYPE_RTV;
        desc.NumDescriptors = IM_DX12_NUM_BACK_BUFFERS;
        desc.Flags = D3D12_DESCRIPTOR_HEAP_FLAG_NONE;
        desc.NodeMask = 1;
        if (pData->pDevice->CreateDescriptorHeap(&desc, IID_PPV_ARGS(&pData->pRtvDescHeap)) != S_OK)
            return false;

        SIZE_T rtvDescriptorSize = pData->pDevice->GetDescriptorHandleIncrementSize(D3D12_DESCRIPTOR_HEAP_TYPE_RTV);
        D3D12_CPU_DESCRIPTOR_HANDLE rtvHandle = pData->pRtvDescHeap->GetCPUDescriptorHandleForHeapStart();
        for (UINT i = 0; i < IM_DX12_NUM_BACK_BUFFERS; i++)
        {
            pData->renderTargetDescriptor[i] = rtvHandle;
            rtvHandle.ptr += rtvDescriptorSize;
        }
    }

    {
        D3D12_DESCRIPTOR_HEAP_DESC desc = {};
        desc.Type = D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV;
        desc.NumDescriptors = APP_SRV_HEAP_SIZE;
        desc.Flags = D3D12_DESCRIPTOR_HEAP_FLAG_SHADER_VISIBLE;
        if (pData->pDevice->CreateDescriptorHeap(&desc, IID_PPV_ARGS(&pData->pSrvDescHeap)) != S_OK)
            return false;
    }

    // Create descriptor heap allocator
    g_SrvDescHeapAlloc.Create(pData->pDevice, pData->pSrvDescHeap);
    pData->pSrvDescHeapAlloc = &g_SrvDescHeapAlloc;

    pData->bSwapChainOccluded = false;
    pData->uFrameIndex = 0;
    pData->uFenceLastSignaledValue = 0;

    CreateRenderTarget();
    return true;
}

// Internal API - Cleanup DX12 device
void ImPlatform_Gfx_CleanupDevice_DX12(ImPlatform_GfxData_DX12* pData)
{
    CleanupRenderTarget();
    if (g_HdrPSO)  { g_HdrPSO->Release();  g_HdrPSO = NULL; }
    if (g_HdrRoot) { g_HdrRoot->Release(); g_HdrRoot = NULL; }
    g_HdrPSOFormat = DXGI_FORMAT_UNKNOWN;
    if (g_HdrOutput != ImPlatform_HdrOutput_Off)
        g_ImPlatform_HdrChanged = true;     // A new device starts with an 8-bit swap chain and no planes: applied again
    g_HdrOutput = ImPlatform_HdrOutput_Off;

    if (pData->pSwapChain) { pData->pSwapChain->SetFullscreenState(false, NULL); pData->pSwapChain->Release(); pData->pSwapChain = NULL; }
    if (pData->hSwapChainWaitableObject != NULL) { CloseHandle(pData->hSwapChainWaitableObject); }
    for (UINT i = 0; i < IM_DX12_NUM_FRAMES_IN_FLIGHT; i++)
        if (pData->frameContext[i].pCommandAllocator) { pData->frameContext[i].pCommandAllocator->Release(); pData->frameContext[i].pCommandAllocator = NULL; }
    if (pData->pCommandQueue) { pData->pCommandQueue->Release(); pData->pCommandQueue = NULL; }
    if (pData->pCommandList) { pData->pCommandList->Release(); pData->pCommandList = NULL; }
    if (pData->pRtvDescHeap) { pData->pRtvDescHeap->Release(); pData->pRtvDescHeap = NULL; }
    if (pData->pSrvDescHeap) { g_SrvDescHeapAlloc.Destroy(); pData->pSrvDescHeap->Release(); pData->pSrvDescHeap = NULL; }
    if (pData->pFence) { pData->pFence->Release(); pData->pFence = NULL; }
    if (pData->hFenceEvent) { CloseHandle(pData->hFenceEvent); pData->hFenceEvent = NULL; }
    if (pData->pDevice) { pData->pDevice->Release(); pData->pDevice = NULL; }

#ifdef DX12_ENABLE_DEBUG_LAYER
    IDXGIDebug1* pDebug = NULL;
    if (SUCCEEDED(DXGIGetDebugInterface1(0, IID_PPV_ARGS(&pDebug))))
    {
        pDebug->ReportLiveObjects(DXGI_DEBUG_ALL, DXGI_DEBUG_RLO_SUMMARY);
        pDebug->Release();
    }
#endif
}

// Internal API - Resize handling
void ImPlatform_Gfx_OnResize_DX12(ImPlatform_GfxData_DX12* pData, unsigned int uWidth, unsigned int uHeight)
{
    if (pData->pDevice != NULL && pData->pSwapChain != NULL && uWidth > 0 && uHeight > 0)
    {
        CleanupRenderTarget(); // Waits for pending operations
        DXGI_SWAP_CHAIN_DESC1 desc = {};
        pData->pSwapChain->GetDesc1(&desc);
        HRESULT result = pData->pSwapChain->ResizeBuffers(0, uWidth, uHeight, desc.Format, desc.Flags);
        IM_ASSERT(SUCCEEDED(result) && "Failed to resize swapchain.");
        CreateRenderTarget();
        (void)result;
    }
}

// Internal API - Get DX12 gfx data
ImPlatform_GfxData_DX12* ImPlatform_Gfx_GetData_DX12(void)
{
    return &g_GfxData;
}

// ImPlatform API - InitGfxAPI
IMPLATFORM_API bool ImPlatform_InitGfxAPI(void)
{
#ifdef _WIN32
    HWND hWnd = ImPlatform_App_GetHWND();
    if (!ImPlatform_Gfx_CreateDevice_DX12(hWnd, &g_GfxData))
    {
        ImPlatform_Gfx_CleanupDevice_DX12(&g_GfxData);
        return false;
    }
    return true;
#else
    return false;
#endif
}

static bool g_P12_DeviceReady = false;     // ImPlatform_InitGfx succeeded and no shutdown or recreation since.

// ImPlatform API - InitGfx
IMPLATFORM_API bool ImPlatform_InitGfx(void)
{
    ImGui_ImplDX12_InitInfo init_info = {};
    init_info.Device = g_GfxData.pDevice;
    init_info.CommandQueue = g_GfxData.pCommandQueue;
    init_info.NumFramesInFlight = IM_DX12_NUM_FRAMES_IN_FLIGHT * 2;     // Its buffers turn per render: a render pass and the frame.
    init_info.RTVFormat = DXGI_FORMAT_R8G8B8A8_UNORM;
    init_info.DSVFormat = DXGI_FORMAT_UNKNOWN;
    init_info.SrvDescriptorHeap = g_GfxData.pSrvDescHeap;
    init_info.SrvDescriptorAllocFn = DescriptorAllocCallback;
    init_info.SrvDescriptorFreeFn = DescriptorFreeCallback;

    if (!ImGui_ImplDX12_Init(&init_info))
        return false;

    g_P12_DeviceReady = true;
    return true;
}

// ImPlatform API - GfxCheck
IMPLATFORM_API bool ImPlatform_GfxCheck(void)
{
    // A lost device draws nothing and its waits take a second each to give up: the frame is skipped, and the loop keeps
    // pumping messages until the application recreates the device (same as upstream example_win32_directx12)
    if (g_GfxData.pDevice && FAILED(g_GfxData.pDevice->GetDeviceRemovedReason()))
    {
        ::Sleep(10);
        return false;
    }

    // Handle window screen locked or minimized (flip model swapchains don't report DXGI_STATUS_OCCLUDED when minimized)
    if ((g_GfxData.bSwapChainOccluded && g_GfxData.pSwapChain->Present(0, DXGI_PRESENT_TEST) == DXGI_STATUS_OCCLUDED) || ::IsIconic(ImPlatform_App_GetHWND()))
    {
        ::Sleep(10);
        return false;
    }
    g_GfxData.bSwapChainOccluded = false;

    if (g_ImPlatform_HdrChanged)
    {
        g_ImPlatform_HdrChanged = false;
        ImPlatform_DX12_ApplyHdr();
    }

    return true;
}

// ImPlatform API - GfxAPINewFrame
IMPLATFORM_API void ImPlatform_GfxAPINewFrame(void)
{
    ImGui_ImplDX12_NewFrame();
}

// Frame context used by the frame being recorded (between GfxAPIClear and GfxAPISwapBuffer)
static ImPlatform_FrameContext_DX12* g_CurrentFrameCtx = NULL;

// ImPlatform API - GfxAPIClear
IMPLATFORM_API bool ImPlatform_GfxAPIClear(ImVec4 const vClearColor)
{
    ImPlatform_FrameContext_DX12* frameCtx = WaitForNextFrameContext();
    g_CurrentFrameCtx = frameCtx;
    UINT backBufferIdx = g_GfxData.pSwapChain->GetCurrentBackBufferIndex();
    frameCtx->pCommandAllocator->Reset();

    D3D12_RESOURCE_BARRIER barrier = {};
    barrier.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
    barrier.Flags = D3D12_RESOURCE_BARRIER_FLAG_NONE;
    barrier.Transition.pResource = g_GfxData.pRenderTargetResource[backBufferIdx];
    barrier.Transition.Subresource = D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES;
    barrier.Transition.StateBefore = D3D12_RESOURCE_STATE_PRESENT;
    barrier.Transition.StateAfter = D3D12_RESOURCE_STATE_RENDER_TARGET;
    g_GfxData.pCommandList->Reset(frameCtx->pCommandAllocator, NULL);
    g_GfxData.pCommandList->ResourceBarrier(1, &barrier);

    // Clear
    const float clear_color_with_alpha[4] = {
        vClearColor.x * vClearColor.w,
        vClearColor.y * vClearColor.w,
        vClearColor.z * vClearColor.w,
        vClearColor.w
    };
    g_GfxData.pCommandList->ClearRenderTargetView(g_GfxData.renderTargetDescriptor[backBufferIdx], clear_color_with_alpha, 0, NULL);
    g_GfxData.pCommandList->OMSetRenderTargets(1, &g_GfxData.renderTargetDescriptor[backBufferIdx], FALSE, NULL);
    g_GfxData.pCommandList->SetDescriptorHeaps(1, &g_GfxData.pSrvDescHeap);
    if (g_HdrOutput != ImPlatform_HdrOutput_Off)
    {
        // Both planes transparent: the final pass puts the clear color where neither covers
        memcpy(g_HdrConstants.clear, clear_color_with_alpha, sizeof(clear_color_with_alpha));
        ImPlatform_DX12_HdrBegin(g_GfxData.pCommandList);
    }
    return true;
}

static void ImPlatform_RunRenderPass();     // Resource layer (end of this file).
static void ImPlatform_ReleaseRenderPasses();

// Wrapper for ImGui_ImplDX12_RenderDrawData that stores draw_data for custom shader callbacks
static void ImPlatform_RenderDrawDataWrapper(ImDrawData* draw_data, ID3D12GraphicsCommandList* command_list)
{
    // Store draw data for custom shader callbacks (needed for multi-viewport)
    g_CurrentDrawData = draw_data;

    ImGui_ImplDX12_RenderDrawData(draw_data, command_list);

    // NOTE: Don't clear g_CurrentDrawData here - it will be updated by the next render call
}

// ImPlatform API - GfxAPIRender
IMPLATFORM_API bool ImPlatform_GfxAPIRender(ImVec4 const vClearColor)
{
    (void)vClearColor;

    ImPlatform_RunRenderPass();     // Queued by ImPlatform_QueueRenderPass(): before the frame.
    ImPlatform_RenderDrawDataWrapper(ImGui::GetDrawData(), g_GfxData.pCommandList);
    ImPlatform_DX12_FlushWork();        // Uploads, dispatches and offscreen draws recorded this frame run first.

    // Submit the main viewport before rendering secondary viewports (same order as upstream example_win32_directx12)
    UINT backBufferIdx = g_GfxData.pSwapChain->GetCurrentBackBufferIndex();
    if (g_HdrOutput != ImPlatform_HdrOutput_Off)
        ImPlatform_DX12_HdrPass(g_GfxData.pCommandList, backBufferIdx);
    D3D12_RESOURCE_BARRIER barrier = {};
    barrier.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
    barrier.Flags = D3D12_RESOURCE_BARRIER_FLAG_NONE;
    barrier.Transition.pResource = g_GfxData.pRenderTargetResource[backBufferIdx];
    barrier.Transition.Subresource = D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES;
    barrier.Transition.StateBefore = D3D12_RESOURCE_STATE_RENDER_TARGET;
    barrier.Transition.StateAfter = D3D12_RESOURCE_STATE_PRESENT;
    g_GfxData.pCommandList->ResourceBarrier(1, &barrier);
    g_GfxData.pCommandList->Close();

    g_GfxData.pCommandQueue->ExecuteCommandLists(1, (ID3D12CommandList* const*)&g_GfxData.pCommandList);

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

// Custom viewport render callback that wraps ImGui's callback to use our wrapper
static void (*g_OriginalRendererRenderWindow)(ImGuiViewport*, void*) = nullptr;

static void ImPlatform_RendererRenderWindowWrapper(ImGuiViewport* viewport, void* renderer_arg)
{
    // Store the draw data before calling the original renderer
    // NOTE: We DON'T clear this after - it will be cleared when the next viewport renders
    // or when the frame is done. This ensures custom shader callbacks have access to it.
    g_CurrentDrawData = viewport->DrawData;

    // Call the original ImGui DX12 renderer
    if (g_OriginalRendererRenderWindow)
        g_OriginalRendererRenderWindow(viewport, renderer_arg);

    // NOTE: Don't clear g_CurrentDrawData here - callbacks need it!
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
    }
}
#endif

// ImPlatform API - GfxAPISwapBuffer
static bool g_VSync = true;
IMPLATFORM_API bool ImPlatform_SetVSync(bool vsync) { g_VSync = vsync; return true; }

IMPLATFORM_API bool ImPlatform_GfxAPISwapBuffer(void)
{
    // The main viewport command list was submitted by ImPlatform_GfxAPIRender, secondary viewports by RenderPlatformWindowsDefault()
    ImPlatform_DX12_FlushWork();    // Work recorded since then reads this frame's stream buffers: it goes before the frame's fence.
    g_GfxData.pCommandQueue->Signal(g_GfxData.pFence, ++g_GfxData.uFenceLastSignaledValue);
    ImPlatform_DX12_EndFrame(g_GfxData.uFenceLastSignaledValue);
    if (g_CurrentFrameCtx)
        g_CurrentFrameCtx->uFenceValue = g_GfxData.uFenceLastSignaledValue;
    g_CurrentFrameCtx = NULL;

    // Present
    HRESULT hr = g_VSync ? g_GfxData.pSwapChain->Present(1, 0)
                         : g_GfxData.pSwapChain->Present(0, g_GfxData.bSwapChainTearingSupport ? DXGI_PRESENT_ALLOW_TEARING : 0);
    g_GfxData.bSwapChainOccluded = (hr == DXGI_STATUS_OCCLUDED);    g_GfxData.uFrameIndex++;

    return true;
}

// ImPlatform API - ShutdownGfxAPI
IMPLATFORM_API void ImPlatform_ShutdownGfxAPI(void)
{
    g_P12_DeviceReady = false;
    ImPlatform_DX12_FlushWork();
    WaitForPendingOperations();
    ImPlatform_ReleaseRenderPasses();
    ImPlatform_DX12_ReleaseAll();
}

// ImPlatform API - ShutdownWindow
IMPLATFORM_API void ImPlatform_ShutdownWindow(void)
{
    g_P12_DeviceReady = false;
    if (ImGui::GetIO().BackendRendererUserData)     // None after an ImPlatform_GfxRecreateDevice that found no device
        ImGui_ImplDX12_Shutdown();
#ifdef IMGUI_HAS_VIEWPORT
    g_OriginalRendererRenderWindow = nullptr;   // ImPlatform_GfxViewportPost wraps the callback of the next backend init.
#endif
    ImPlatform_Gfx_CleanupDevice_DX12(&g_GfxData);
}

// ============================================================================
// Texture Creation API - DirectX 12 Implementation
// ============================================================================

// Helper to get D3D12 format from ImPlatform format
static DXGI_FORMAT ImPlatform_GetD3D12Format(ImPlatform_PixelFormat format, int* out_bytes_per_pixel)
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
        // D3D12 doesn't have RGB8, use RGBA8 instead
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

// 3D textures: ImPlatform_CreateTexture3D is with the texture resources below.
IMPLATFORM_API ImPlatform_TextureDesc3D ImPlatform_TextureDesc3D_Default(unsigned int w, unsigned int h, unsigned int d)
{
    ImPlatform_TextureDesc3D x; x.width = w; x.height = h; x.depth = d;
    x.format = ImPlatform_PixelFormat_RGBA8;
    x.min_filter = ImPlatform_TextureFilter_Linear; x.mag_filter = ImPlatform_TextureFilter_Linear;
    x.wrap_u = x.wrap_v = x.wrap_w = ImPlatform_TextureWrap_Clamp;
    return x;
}
IMPLATFORM_API bool ImPlatform_SupportsTexture3D(void) { return true; }

IMPLATFORM_API bool ImPlatform_CopyBackbuffer(ImTextureID dst) { (void)dst; return false; }
IMPLATFORM_API void ImPlatform_GetBackbufferSize(unsigned int* width, unsigned int* height)
{
    if (width)  *width  = g_ImPlatform_BackbufferW;
    if (height) *height = g_ImPlatform_BackbufferH;
}

// ============================================================================
// Custom Shader System API - DirectX 12
// ============================================================================

// Internal shader structure for DX12
struct ImPlatform_ShaderData_DX12
{
    ID3DBlob* pBlob;                    // Compiled shader bytecode
    ImPlatform_ShaderStage stage;       // Shader stage (vertex/pixel/compute)
    ID3D12PipelineState* pComputePSO;   // Compute stage: created on the first dispatch
    std::string label;                  // "<cache_key>/<entry>" (GPU timings)
};

// Internal shader program structure for DX12
static const UINT kExtraTextures = 8;      // Custom shader programs: pixel shader textures t1..t8 besides t0.

struct ImPlatform_ShaderProgramData_DX12
{
    ID3DBlob* pVSBlob;                  // Vertex shader bytecode
    ID3DBlob* pPSBlob;                  // Pixel shader bytecode
    ID3D12PipelineState* pPSO;          // The pipeline for Dear ImGui's vertex layout and 'blend' (owned by meshPSOs)
    unsigned int blend;                 // ImPlatform_BlendKey; 0: Dear ImGui's blending
    ID3D12RootSignature* pRootSignature; // Root signature
    ID3D12Resource* pPixelConstantBuffer; // GPU constant buffer for pixel shader
    void* pPixelConstantData;           // CPU-side copy of pixel shader constants
    size_t pixelConstantDataSize;       // Size of pixel constant data
    bool pixelConstantDataDirty;        // Whether constant data needs upload
    std::unordered_map<std::string, ID3D12PipelineState*> meshPSOs;     // Every pipeline of this program, by layout, target and blending.
    ImTextureID extraTextures[kExtraTextures];                          // t1..t8 (ImPlatform_SetShaderTexture), 0 when unset
    ImTextureID texture0;                                               // t0 of the direct draws (ImPlatform_SetShaderTexture slot 0)
};

// Constant buffer structure for projection matrix (vertex shader)
struct VERTEX_CONSTANT_BUFFER_DX12
{
    float mvp[4][4];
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

    ImPlatform_ShaderData_DX12* shader_data = new ImPlatform_ShaderData_DX12();
    memset(shader_data, 0, sizeof(ImPlatform_ShaderData_DX12));
    shader_data->stage = desc->stage;

    HRESULT hr = S_OK;

    if (!ImPlatform_D3DShaderTarget(desc->stage))
    {
        delete shader_data;
        return NULL;
    }
    shader_data->label = std::string(desc->cache_key ? desc->cache_key : "shader") + "/" + (desc->entry_point ? desc->entry_point : "main");

    if (desc->bytecode && desc->bytecode_size > 0)
    {
        // Bytecode path: wrap user bytes in an ID3DBlob.
        hr = D3DCreateBlob(desc->bytecode_size, &shader_data->pBlob);
        if (FAILED(hr) || !shader_data->pBlob)
        {
            fprintf(stderr, "DX12 shader bytecode blob allocation failed (size=%u)\n", desc->bytecode_size);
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

    return (ImPlatform_Shader)shader_data;
}

IMPLATFORM_API void ImPlatform_DestroyShader(ImPlatform_Shader shader)
{
    if (!shader)
        return;

    ImPlatform_ShaderData_DX12* shader_data = (ImPlatform_ShaderData_DX12*)shader;

    if (shader_data->pBlob)
        shader_data->pBlob->Release();
    if (shader_data->pComputePSO)
        ImPlatform_DX12_DeferRelease(shader_data->pComputePSO);     // Dispatches recorded but not yet submitted still use it.

    delete shader_data;
}

// A program's blending (ImPlatform_SetShaderProgramBlend; Dear ImGui's when none is set) in a pipeline description.
static void ImP12_ProgramBlend(D3D12_RENDER_TARGET_BLEND_DESC& rt, unsigned int key)
{
    static const D3D12_BLEND factors[] = { D3D12_BLEND_ZERO, D3D12_BLEND_ONE, D3D12_BLEND_SRC_COLOR, D3D12_BLEND_INV_SRC_COLOR, D3D12_BLEND_SRC_ALPHA,
                                           D3D12_BLEND_INV_SRC_ALPHA, D3D12_BLEND_DEST_COLOR, D3D12_BLEND_INV_DEST_COLOR, D3D12_BLEND_DEST_ALPHA,
                                           D3D12_BLEND_INV_DEST_ALPHA };
    static const D3D12_BLEND_OP ops[] = { D3D12_BLEND_OP_ADD, D3D12_BLEND_OP_SUBTRACT, D3D12_BLEND_OP_REV_SUBTRACT, D3D12_BLEND_OP_MIN, D3D12_BLEND_OP_MAX };
    const ImPlatform_BlendDesc b = ImPlatform_BlendFromKey(key);
    rt.BlendEnable = b.enable;
    rt.SrcBlend = factors[b.src_color];
    rt.DestBlend = factors[b.dst_color];
    rt.BlendOp = ops[b.op_color];
    rt.SrcBlendAlpha = factors[b.src_alpha];
    rt.DestBlendAlpha = factors[b.dst_alpha];
    rt.BlendOpAlpha = ops[b.op_alpha];
    rt.LogicOp = D3D12_LOGIC_OP_NOOP;
    rt.RenderTargetWriteMask = D3D12_COLOR_WRITE_ENABLE_ALL;
}

// The program's pipeline for Dear ImGui's vertex layout and the program's blending, created on first use and kept in
// meshPSOs: pipelines of an earlier blending stay there, as command lists being recorded may still use them. NULL (kept
// too) for a program written for ImPlatform_DrawMesh: its own vertex layout and root signature do not fit.
static ID3D12PipelineState* ImP12_ImGuiPipeline(ImPlatform_ShaderProgramData_DX12* program, DXGI_FORMAT format = DXGI_FORMAT_R8G8B8A8_UNORM)
{
    std::string key = "imgui|" + std::to_string(program->blend);
    if (format != DXGI_FORMAT_R8G8B8A8_UNORM)
        key += "|" + std::to_string((int)format);     // A render target of another format (the HDR content plane)
    auto it = program->meshPSOs.find(key);
    if (it != program->meshPSOs.end())
        return it->second;

    // Input layout matching ImDrawVert
    D3D12_INPUT_ELEMENT_DESC inputLayout[] =
    {
        { "POSITION", 0, DXGI_FORMAT_R32G32_FLOAT,   0,  0, D3D12_INPUT_CLASSIFICATION_PER_VERTEX_DATA, 0 },
        { "TEXCOORD", 0, DXGI_FORMAT_R32G32_FLOAT,   0,  8, D3D12_INPUT_CLASSIFICATION_PER_VERTEX_DATA, 0 },
        { "COLOR",    0, DXGI_FORMAT_R8G8B8A8_UNORM, 0, 16, D3D12_INPUT_CLASSIFICATION_PER_VERTEX_DATA, 0 },
    };

    D3D12_GRAPHICS_PIPELINE_STATE_DESC psoDesc = {};
    psoDesc.pRootSignature = program->pRootSignature;
    psoDesc.VS = { program->pVSBlob->GetBufferPointer(), program->pVSBlob->GetBufferSize() };
    psoDesc.PS = { program->pPSBlob->GetBufferPointer(), program->pPSBlob->GetBufferSize() };
    ImP12_ProgramBlend(psoDesc.BlendState.RenderTarget[0], program->blend);
    psoDesc.SampleMask = UINT_MAX;
    psoDesc.RasterizerState.FillMode = D3D12_FILL_MODE_SOLID;
    psoDesc.RasterizerState.CullMode = D3D12_CULL_MODE_NONE;
    psoDesc.RasterizerState.FrontCounterClockwise = FALSE;
    psoDesc.RasterizerState.DepthBias = D3D12_DEFAULT_DEPTH_BIAS;
    psoDesc.RasterizerState.DepthBiasClamp = D3D12_DEFAULT_DEPTH_BIAS_CLAMP;
    psoDesc.RasterizerState.SlopeScaledDepthBias = D3D12_DEFAULT_SLOPE_SCALED_DEPTH_BIAS;
    psoDesc.RasterizerState.DepthClipEnable = TRUE;
    psoDesc.RasterizerState.MultisampleEnable = FALSE;
    psoDesc.RasterizerState.AntialiasedLineEnable = FALSE;
    psoDesc.DepthStencilState.DepthEnable = FALSE;
    psoDesc.DepthStencilState.StencilEnable = FALSE;
    psoDesc.InputLayout = { inputLayout, 3 };
    psoDesc.PrimitiveTopologyType = D3D12_PRIMITIVE_TOPOLOGY_TYPE_TRIANGLE;
    psoDesc.NumRenderTargets = 1;
    psoDesc.RTVFormats[0] = format;
    psoDesc.SampleDesc.Count = 1;

    ID3D12PipelineState* pso = NULL;
    if (FAILED(g_GfxData.pDevice->CreateGraphicsPipelineState(&psoDesc, IID_PPV_ARGS(&pso))))
        pso = NULL;
    program->meshPSOs[key] = pso;
    return pso;
}

IMPLATFORM_API bool ImPlatform_SetShaderProgramBlend(ImPlatform_ShaderProgram program, const ImPlatform_BlendDesc* blend)
{
    ImPlatform_ShaderProgramData_DX12* program_data = (ImPlatform_ShaderProgramData_DX12*)program;
    if (!program_data || !g_GfxData.pDevice || !ImPlatform_BlendKey(blend, &program_data->blend))
        return false;
    program_data->pPSO = ImP12_ImGuiPipeline(program_data);
    return true;
}

IMPLATFORM_API ImPlatform_ShaderProgram ImPlatform_CreateShaderProgram(ImPlatform_Shader vertex_shader, ImPlatform_Shader fragment_shader)
{
    if (!vertex_shader || !fragment_shader)
        return NULL;

    ImPlatform_ShaderData_DX12* vs_data = (ImPlatform_ShaderData_DX12*)vertex_shader;
    ImPlatform_ShaderData_DX12* ps_data = (ImPlatform_ShaderData_DX12*)fragment_shader;

    if (vs_data->stage != ImPlatform_ShaderStage_Vertex || ps_data->stage != ImPlatform_ShaderStage_Fragment)
        return NULL;

    ImPlatform_ShaderProgramData_DX12* program = new ImPlatform_ShaderProgramData_DX12();

    program->pVSBlob = vs_data->pBlob;
    program->pPSBlob = ps_data->pBlob;

    // Add ref to keep shader blobs alive
    if (program->pVSBlob)
        program->pVSBlob->AddRef();
    if (program->pPSBlob)
        program->pPSBlob->AddRef();

    // Create Root Signature
    // Root signature MUST be compatible with ImGui's DX12 backend root signature!
    // ImGui's layout:
    // - Root parameter 0: 32-bit constants (16 values) for projection matrix - register(b0) VS
    // - Root parameter 1: Descriptor table for texture SRV - register(t0) PS
    //
    // Our layout (compatible superset):
    // - Root parameter 0: 32-bit constants (16 values) for projection matrix - register(b0) VS [MATCHES ImGui]
    // - Root parameter 1: Descriptor table for texture SRV - register(t0) PS [MATCHES ImGui]
    // - Root parameter 2: CBV for custom pixel shader uniforms - register(b1) PS [OUR ADDITION]

    D3D12_DESCRIPTOR_RANGE descRange = {};
    descRange.RangeType = D3D12_DESCRIPTOR_RANGE_TYPE_SRV;
    descRange.NumDescriptors = 1;
    descRange.BaseShaderRegister = 0; // register(t0)
    descRange.RegisterSpace = 0;
    descRange.OffsetInDescriptorsFromTableStart = 0;

    // Root parameters 3..: one SRV table per extra pixel shader texture, register(t1) up to t(kExtraTextures), set by
    // ImPlatform_SetShaderTexture() (each texture is its own descriptor, so one table per slot).
    D3D12_DESCRIPTOR_RANGE extraRanges[kExtraTextures] = {};
    D3D12_ROOT_PARAMETER rootParameters[3 + kExtraTextures];
    for (UINT i = 0; i < kExtraTextures; i++)
    {
        extraRanges[i] = descRange;
        extraRanges[i].BaseShaderRegister = 1 + i;
        D3D12_ROOT_PARAMETER& p = rootParameters[3 + i];
        p.ParameterType = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE;
        p.DescriptorTable.NumDescriptorRanges = 1;
        p.DescriptorTable.pDescriptorRanges = &extraRanges[i];
        p.ShaderVisibility = D3D12_SHADER_VISIBILITY_PIXEL;
    }

    // Root parameter 0: 32-bit constants for vertex shader (projection matrix)
    // MATCHES ImGui's backend parameter 0
    rootParameters[0].ParameterType = D3D12_ROOT_PARAMETER_TYPE_32BIT_CONSTANTS;
    rootParameters[0].Constants.ShaderRegister = 0; // register(b0)
    rootParameters[0].Constants.RegisterSpace = 0;
    rootParameters[0].Constants.Num32BitValues = 16; // 4x4 matrix = 16 floats
    rootParameters[0].ShaderVisibility = D3D12_SHADER_VISIBILITY_VERTEX;

    // Root parameter 1: Descriptor table for texture SRV
    // MATCHES ImGui's backend parameter 1
    rootParameters[1].ParameterType = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE;
    rootParameters[1].DescriptorTable.NumDescriptorRanges = 1;
    rootParameters[1].DescriptorTable.pDescriptorRanges = &descRange;
    rootParameters[1].ShaderVisibility = D3D12_SHADER_VISIBILITY_PIXEL;

    // Root parameter 2: the program's parameters (register b1), in both stages (vertex animation reads them too)
    rootParameters[2].ParameterType = D3D12_ROOT_PARAMETER_TYPE_CBV;
    rootParameters[2].Descriptor.ShaderRegister = 1;
    rootParameters[2].Descriptor.RegisterSpace = 0;
    rootParameters[2].ShaderVisibility = D3D12_SHADER_VISIBILITY_ALL;

    // Static sampler: Dear ImGui's (linear, clamped), which s0 is on the other backends
    D3D12_STATIC_SAMPLER_DESC sampler = {};
    sampler.Filter = D3D12_FILTER_MIN_MAG_MIP_LINEAR;
    sampler.AddressU = D3D12_TEXTURE_ADDRESS_MODE_CLAMP;
    sampler.AddressV = D3D12_TEXTURE_ADDRESS_MODE_CLAMP;
    sampler.AddressW = D3D12_TEXTURE_ADDRESS_MODE_CLAMP;
    sampler.MipLODBias = 0.f;
    sampler.ComparisonFunc = D3D12_COMPARISON_FUNC_ALWAYS;
    sampler.MinLOD = 0.f;
    sampler.MaxLOD = D3D12_FLOAT32_MAX;
    sampler.ShaderRegister = 0; // register(s0)
    sampler.RegisterSpace = 0;
    sampler.ShaderVisibility = D3D12_SHADER_VISIBILITY_PIXEL;

    D3D12_ROOT_SIGNATURE_DESC rootSigDesc = {};
    rootSigDesc.NumParameters = 3 + kExtraTextures;
    rootSigDesc.pParameters = rootParameters;
    rootSigDesc.NumStaticSamplers = 1;
    rootSigDesc.pStaticSamplers = &sampler;
    rootSigDesc.Flags = D3D12_ROOT_SIGNATURE_FLAG_ALLOW_INPUT_ASSEMBLER_INPUT_LAYOUT;

    ID3DBlob* pSignatureBlob = NULL;
    ID3DBlob* pErrorBlob = NULL;
    HRESULT hr = D3D12SerializeRootSignature(&rootSigDesc, D3D_ROOT_SIGNATURE_VERSION_1, &pSignatureBlob, &pErrorBlob);
    if (FAILED(hr))
    {
        if (pErrorBlob)
        {
            ImPlatform_ShaderLog("DX12 Root signature serialization failed: %s", (char*)pErrorBlob->GetBufferPointer());
            pErrorBlob->Release();
        }
        delete program;
        return NULL;
    }

    hr = g_GfxData.pDevice->CreateRootSignature(
        0,
        pSignatureBlob->GetBufferPointer(),
        pSignatureBlob->GetBufferSize(),
        IID_PPV_ARGS(&program->pRootSignature)
    );

    pSignatureBlob->Release();

    if (FAILED(hr))
    {
        ImPlatform_ShaderLog("DX12 CreateRootSignature failed");
        if (program->pVSBlob) program->pVSBlob->Release();
        if (program->pPSBlob) program->pPSBlob->Release();
        delete program;
        return NULL;
    }

    program->pPSO = ImP12_ImGuiPipeline(program);

    return (ImPlatform_ShaderProgram)program;
}

IMPLATFORM_API void ImPlatform_DestroyShaderProgram(ImPlatform_ShaderProgram program)
{
    if (!program)
        return;

    ImPlatform_ShaderProgramData_DX12* program_data = (ImPlatform_ShaderProgramData_DX12*)program;
    if (g_P12_Program == program_data)
        g_P12_Program = NULL;

    // Wait for GPU to finish using these resources
    // This is important to avoid crashes during shutdown
    if (g_GfxData.pDevice && g_GfxData.pCommandQueue)
    {
        ImPlatform_DX12_FlushWork();        // Draws recorded but not yet submitted use its pipelines.
        // Flush the command queue to ensure GPU is done with these resources
        ID3D12Fence* pFence = nullptr;
        if (SUCCEEDED(g_GfxData.pDevice->CreateFence(0, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(&pFence))))
        {
            HANDLE hEvent = CreateEvent(nullptr, FALSE, FALSE, nullptr);
            if (hEvent)
            {
                if (SUCCEEDED(g_GfxData.pCommandQueue->Signal(pFence, 1)) && SUCCEEDED(pFence->SetEventOnCompletion(1, hEvent)))
                    ImP12_WaitForObjects(&hEvent, 1);
                CloseHandle(hEvent);
            }
            pFence->Release();
        }
    }

    if (program_data->pPixelConstantBuffer)
        program_data->pPixelConstantBuffer->Release();
    if (program_data->pPixelConstantData)
        free(program_data->pPixelConstantData);
    for (auto& kv : program_data->meshPSOs)      // The queue was drained above.
        if (kv.second)
            kv.second->Release();
    if (program_data->pRootSignature)
        program_data->pRootSignature->Release();
    if (program_data->pVSBlob)
        program_data->pVSBlob->Release();
    if (program_data->pPSBlob)
        program_data->pPSBlob->Release();

    delete program_data;
}

IMPLATFORM_API void ImPlatform_UseShaderProgram(ImPlatform_ShaderProgram /*program*/)
{
    // In DX12, shader binding is done via PSO in the draw callback
    // This function is a no-op for DX12
    // The actual PSO binding happens in ImPlatform_SetCustomShader callback
}

IMPLATFORM_API bool ImPlatform_SetShaderUniform(ImPlatform_ShaderProgram program, const char* /*name*/, const void* data, unsigned int size)
{
    if (!program || !data || size == 0)
        return false;

    ImPlatform_ShaderProgramData_DX12* program_data = (ImPlatform_ShaderProgramData_DX12*)program;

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

        // Create upload heap for constant buffer
        D3D12_HEAP_PROPERTIES heapProps = {};
        heapProps.Type = D3D12_HEAP_TYPE_UPLOAD;
        heapProps.CPUPageProperty = D3D12_CPU_PAGE_PROPERTY_UNKNOWN;
        heapProps.MemoryPoolPreference = D3D12_MEMORY_POOL_UNKNOWN;

        D3D12_RESOURCE_DESC resourceDesc = {};
        resourceDesc.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER;
        resourceDesc.Alignment = 0;
        resourceDesc.Width = (size + 255) & ~255; // Round up to 256-byte boundary for CBVs
        resourceDesc.Height = 1;
        resourceDesc.DepthOrArraySize = 1;
        resourceDesc.MipLevels = 1;
        resourceDesc.Format = DXGI_FORMAT_UNKNOWN;
        resourceDesc.SampleDesc.Count = 1;
        resourceDesc.SampleDesc.Quality = 0;
        resourceDesc.Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;
        resourceDesc.Flags = D3D12_RESOURCE_FLAG_NONE;

        g_GfxData.pDevice->CreateCommittedResource(
            &heapProps,
            D3D12_HEAP_FLAG_NONE,
            &resourceDesc,
            D3D12_RESOURCE_STATE_GENERIC_READ,
            nullptr,
            IID_PPV_ARGS(&program_data->pPixelConstantBuffer)
        );
    }

    // Copy data to CPU storage
    memcpy(program_data->pPixelConstantData, data, size);
    program_data->pixelConstantDataDirty = true;

    return true;
}

static void ImP12_BindProgram(ID3D12GraphicsCommandList* list, ImPlatform_ShaderProgramData_DX12* program_data, ImDrawData* draw_data,
                              UINT64 texture0);
static UINT64 ImP12_FrameConstants(const void* data, size_t size);

// Sets register(t<slot>) of the program, kept for its later binds: slots 1..8, and slot 0 for the direct draws
// (ImPlatform_DrawQuadNow, ImPlatform_DrawIndexed; Dear ImGui's draws bind their own t0). Inside a draw callback the
// program is bound again at once with it, as the Direct3D 11 backend binds it at once.
IMPLATFORM_API bool ImPlatform_SetShaderTexture(ImPlatform_ShaderProgram program, const char* /*name*/, unsigned int slot, ImTextureID texture)
{
    ImPlatform_ShaderProgramData_DX12* program_data = (ImPlatform_ShaderProgramData_DX12*)program;
    if (!program_data || !texture || slot > kExtraTextures)
        return false;
    (slot == 0 ? program_data->texture0 : program_data->extraTextures[slot - 1]) = texture;
    ImGui_ImplDX12_RenderState* render_state = (ImGui_ImplDX12_RenderState*)ImGui::GetPlatformIO().Renderer_RenderState;
    if (render_state && render_state->CommandList)
        ImP12_BindProgram(render_state->CommandList, program_data, g_CurrentDrawData ? g_CurrentDrawData : ImGui::GetDrawData(), 0);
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

// ============================================================================
// Custom Shader DrawList Integration
// ============================================================================

// Binds a program on a command list being recorded: its pipeline (Dear ImGui's vertex layout; a program with its own
// layout gets its pipeline from ImPlatform_DrawIndexed), its root signature, which clears every root parameter, and all of
// them again: b0 the projection of the draw data (of the target pushed by ImPlatform_PushRenderTarget while one is), t0
// 'texture0' or else the program's slot 0 texture, b1 the pushed constants or else the program's parameters, t1..t8.
static void ImP12_BindProgram(ID3D12GraphicsCommandList* list, ImPlatform_ShaderProgramData_DX12* program_data, ImDrawData* draw_data,
                              UINT64 texture0)
{
    float L, R, T, B;
    UINT target_w = 0, target_h = 0;
    if (ImP12_PushedTargetSize(&target_w, &target_h))
    {
        // From the draw data's origin, as Dear ImGui's own draws in the target: a viewport not at (0, 0) (multi-viewport)
        // would otherwise shift a program's draws from the others.
        const ImVec2 pos = draw_data ? draw_data->DisplayPos : ImVec2(0.0f, 0.0f);
        const ImVec2 scale = draw_data && draw_data->FramebufferScale.x > 0.0f ? draw_data->FramebufferScale : ImVec2(1.0f, 1.0f);
        L = pos.x; R = pos.x + (float)target_w / scale.x; T = pos.y; B = pos.y + (float)target_h / scale.y;
    }
    else if (draw_data)
    {
        L = draw_data->DisplayPos.x; R = draw_data->DisplayPos.x + draw_data->DisplaySize.x;
        T = draw_data->DisplayPos.y; B = draw_data->DisplayPos.y + draw_data->DisplaySize.y;
    }
    else
        return;
    const DXGI_FORMAT format = ImP12_CurrentTargetFormat();
    ID3D12PipelineState* pso = format == DXGI_FORMAT_UNKNOWN || format == DXGI_FORMAT_R8G8B8A8_UNORM ? program_data->pPSO
                             : ImP12_ImGuiPipeline(program_data, format);
    if (pso)
        list->SetPipelineState(pso);
    list->SetGraphicsRootSignature(program_data->pRootSignature);
    g_P12_Program = program_data;

    const float mvp[4][4] =
    {
        { 2.0f/(R-L),   0.0f,           0.0f,       0.0f },
        { 0.0f,         2.0f/(T-B),     0.0f,       0.0f },
        { 0.0f,         0.0f,           0.5f,       0.0f },
        { (R+L)/(L-R),  (T+B)/(B-T),    0.5f,       1.0f },
    };
    list->SetGraphicsRoot32BitConstants(0, 16, mvp, 0);

    if (!texture0)
        texture0 = (UINT64)program_data->texture0;
    if (texture0)
    {
        D3D12_GPU_DESCRIPTOR_HANDLE handle = {};
        handle.ptr = texture0;
        list->SetGraphicsRootDescriptorTable(1, handle);
    }

    // Each bind gets its own copy of the parameters in the frame's upload memory, so every draw reads the values set
    // when it was recorded (one buffer per program would give all the frame's draws the last values). The program's
    // upload buffer remains for a failed allocation.
    const UINT64 frame_constants = !g_P12_PushedConstants && program_data->pPixelConstantData
        ? ImP12_FrameConstants(program_data->pPixelConstantData, program_data->pixelConstantDataSize) : 0;
    if (!frame_constants && program_data->pPixelConstantBuffer && program_data->pixelConstantDataDirty && program_data->pPixelConstantData)
    {
        void* mapped = nullptr;
        D3D12_RANGE read_range = { 0, 0 };
        if (SUCCEEDED(program_data->pPixelConstantBuffer->Map(0, &read_range, &mapped)))
        {
            memcpy(mapped, program_data->pPixelConstantData, program_data->pixelConstantDataSize);
            program_data->pPixelConstantBuffer->Unmap(0, nullptr);
            program_data->pixelConstantDataDirty = false;
        }
    }
    if (g_P12_PushedConstants || frame_constants)
        list->SetGraphicsRootConstantBufferView(2, g_P12_PushedConstants ? g_P12_PushedConstants : frame_constants);
    else if (program_data->pPixelConstantBuffer)
        list->SetGraphicsRootConstantBufferView(2, program_data->pPixelConstantBuffer->GetGPUVirtualAddress());

    for (UINT i = 0; i < kExtraTextures; i++)
        if (program_data->extraTextures[i])
        {
            D3D12_GPU_DESCRIPTOR_HANDLE handle = {};
            handle.ptr = (UINT64)program_data->extraTextures[i];
            list->SetGraphicsRootDescriptorTable(3 + i, handle);
        }
}

// ImDrawCallback handler to activate a custom shader: t0 is the callback command's texture.
static void ImPlatform_SetCustomShader(const ImDrawList* parent_list, const ImDrawCmd* cmd)
{
    ImPlatform_ShaderProgramData_DX12* program_data = (ImPlatform_ShaderProgramData_DX12*)cmd->UserCallbackData;
    ImGuiPlatformIO& platform_io = ImGui::GetPlatformIO();
    ImGui_ImplDX12_RenderState* render_state = (ImGui_ImplDX12_RenderState*)platform_io.Renderer_RenderState;
    if (!program_data || !render_state || !render_state->CommandList)
        return;

    // The draw data of the viewport being rendered, else the one owning this draw list
    ImDrawData* draw_data = g_CurrentDrawData;
#ifdef IMGUI_HAS_VIEWPORT
    for (int i = 0; i < platform_io.Viewports.Size && !draw_data; i++)
        if (ImDrawData* viewport_data = platform_io.Viewports[i]->DrawData)
            if (viewport_data->CmdLists.contains((ImDrawList*)parent_list))
                draw_data = viewport_data;
#else
    (void)parent_list;
#endif
    if (!draw_data)
        draw_data = ImGui::GetDrawData();
    ImP12_BindProgram(render_state->CommandList, program_data, draw_data, (UINT64)cmd->GetTexID());
}

// Activate a custom shader immediately (for use inside draw callbacks).
IMPLATFORM_API void ImPlatform_BeginCustomShader_Render(ImPlatform_ShaderProgram program)
{
    ImGui_ImplDX12_RenderState* render_state = (ImGui_ImplDX12_RenderState*)ImGui::GetPlatformIO().Renderer_RenderState;
    if (!program || !render_state || !render_state->CommandList)
        return;
    ImP12_BindProgram(render_state->CommandList, (ImPlatform_ShaderProgramData_DX12*)program,
                      g_CurrentDrawData ? g_CurrentDrawData : ImGui::GetDrawData(), 0);
}

// Between ImPlatform_BeginCustomShader and ImPlatform_EndCustomShader, as the draw lists are built: see
// ImPlatform_PushSampler.
static bool g_P12_ScopeOpen = false;

IMPLATFORM_API void ImPlatform_BeginCustomShader(ImDrawList* draw, ImPlatform_ShaderProgram shader)
{
    if (!draw || !shader)
        return;

    ImPlatform_ScissorBeforeCallbacks(draw);
    draw->AddCallback(&ImPlatform_SetCustomShader, shader);
    g_P12_ScopeOpen = true;
}

IMPLATFORM_API void ImPlatform_EndCustomShader(ImDrawList* draw)
{
    if (!draw)
        return;

    draw->AddCallback([](const ImDrawList*, const ImDrawCmd*) { g_P12_Program = NULL; }, NULL);
    draw->AddCallback(ImGui::GetPlatformIO().DrawCallback_ResetRenderState, NULL);
    g_P12_ScopeOpen = false;
    ImPlatform_ScopesReapply(draw);     // The reset ended the sampler and premultiplied alpha scopes open here
}

// Premultiplied alpha: blending is part of the pipeline states, so an ImGui-layout program un-premultiplies the texels
// instead, and the straight alpha blending composites them as premultiplied (texel times the premultiplied vertex color).
static ImPlatform_ShaderProgram g_UnpremultiplyProgram = NULL;
static ImPlatform_Shader        g_UnpremultiplyShaders[2] = {};

static ImPlatform_ShaderProgram ImPlatform_UnpremultiplyProgram()
{
    if (g_UnpremultiplyProgram)
        return g_UnpremultiplyProgram;
    ImPlatform_ShaderDesc vs = {}, ps = {};
    vs.stage = ImPlatform_ShaderStage_Vertex;
    ps.stage = ImPlatform_ShaderStage_Fragment;
    vs.format = ps.format = ImPlatform_ShaderFormat_HLSL;
    vs.entry_point = ps.entry_point = "main";
    vs.source_code =
        "cbuffer vertexBuffer : register(b0) { float4x4 ProjMtx; };\n"
        "struct VS_INPUT { float2 pos : POSITION; float4 col : COLOR0; float2 uv : TEXCOORD0; };\n"
        "struct PS_INPUT { float4 pos : SV_POSITION; float4 col : COLOR0; float2 uv : TEXCOORD0; };\n"
        "PS_INPUT main(VS_INPUT input) {\n"
        "    PS_INPUT output;\n"
        "    output.pos = mul(ProjMtx, float4(input.pos.xy, 0.0, 1.0));\n"
        "    output.col = input.col;\n"
        "    output.uv = input.uv;\n"
        "    return output;\n"
        "}\n";
    ps.source_code =
        "Texture2D texture0 : register(t0);\n"
        "SamplerState sampler0 : register(s0);\n"
        "struct PS_INPUT { float4 pos : SV_POSITION; float4 col : COLOR0; float2 uv : TEXCOORD0; };\n"
        "float4 main(PS_INPUT input) : SV_Target {\n"
        "    float4 t = texture0.Sample(sampler0, input.uv);\n"
        "    float4 c = t * input.col;\n"
        "    return float4(c.a > 0.0 ? c.rgb / c.a : (float3)0, c.a);\n"
        "}\n";
    ImPlatform_Shader v = g_UnpremultiplyShaders[0] = ImPlatform_CreateShader(&vs);
    ImPlatform_Shader f = g_UnpremultiplyShaders[1] = ImPlatform_CreateShader(&ps);
    if (v && f)
        g_UnpremultiplyProgram = ImPlatform_CreateShaderProgram(v, f);
    return g_UnpremultiplyProgram;
}

IMPLATFORM_API void ImPlatform_PushPremultipliedAlpha(ImDrawList* draw)
{
    ImDrawList* list = draw ? draw : ImGui::GetWindowDrawList();
    if (ImPlatform_ShaderProgram program = ImPlatform_UnpremultiplyProgram())
    {
        ImPlatform_ScopePush(list, -1);
        ImPlatform_BeginCustomShader(list, program);
    }
}

IMPLATFORM_API void ImPlatform_PopPremultipliedAlpha(ImDrawList* draw)
{
    ImDrawList* list = draw ? draw : ImGui::GetWindowDrawList();
    if (g_UnpremultiplyProgram)
    {
        ImPlatform_ScopePop(list, false);       // Before the end, which sets again the scopes still open
        ImPlatform_EndCustomShader(list);
    }
}

static void ImPlatform_ReleaseRenderPasses()
{
    if (g_UnpremultiplyProgram)
        ImPlatform_DestroyShaderProgram(g_UnpremultiplyProgram);
    g_UnpremultiplyProgram = NULL;
    for (ImPlatform_Shader& shader : g_UnpremultiplyShaders)
    {
        if (shader)
            ImPlatform_DestroyShader(shader);
        shader = NULL;
    }
}


// ============================================================================
// Sampler Override API - DirectX 12
// ============================================================================
// Uses the standard DrawCallback_SetSamplerLinear/Nearest callbacks of the ImGui DX12 backend.
// Only the filter is honored: the wrap mode stays clamp.
// The sampler is part of the pipeline there: the callbacks bind Dear ImGui's pipeline and root signature, which would
// take the place of a custom program's. Inside a custom shader scope a push or a pop is recorded only: the program
// keeps its own sampler (linear, clamped), and the scope's end sets the sampler pushed at that point.

IMPLATFORM_API void ImPlatform_PushSamplerEx(ImDrawList* draw, ImPlatform_TextureFilter filter, ImPlatform_TextureWrap wrap)
{
    ImPlatform_PushSampler_StdCallbacks(draw, filter, wrap, !g_P12_ScopeOpen);
}

IMPLATFORM_API void ImPlatform_PopSamplerEx(ImDrawList* draw)
{
    ImPlatform_PopSampler_StdCallbacks(draw, !g_P12_ScopeOpen);
}


// ============================================================================
// DX12 resources, work submission, compute, readback and depth-tested drawing
// ============================================================================
// Work outside the frame command list (texture uploads, compute dispatches, offscreen draws, readback copies) is
// recorded into a work command list on the same queue. It is submitted before the frame's ImGui command list
// (ImPlatform_GfxAPIRender) or when a readback needs it, so GPU order matches call order. Upload memory comes from a
// paged arena recycled by fence value; destroyed resources and descriptors are released once the GPU is done with
// them. Every texture created here rests in a shader-readable state between operations.

#include <string>
#include <unordered_map>
#include <vector>

namespace
{
    // ---- Fences and deferred release ---------------------------------------------------------------------------
    UINT64 ImP12_NextFence() { return g_GfxData.uFenceLastSignaledValue + 1; }
    bool   ImP12_Done(UINT64 v) { return g_GfxData.pFence && g_GfxData.pFence->GetCompletedValue() >= v; }
    void   ImP12_Wait(UINT64 v)
    {
        if (ImP12_Done(v))
            return;
        if (SUCCEEDED(g_GfxData.pFence->SetEventOnCompletion(v, g_GfxData.hFenceEvent)))
            ImP12_WaitForObjects(&g_GfxData.hFenceEvent, 1);
    }

    struct ImP12_Simple_Alloc       // Fixed-size descriptor heap with a free list (CPU-only or shader-visible).
    {
        ID3D12DescriptorHeap* heap = NULL;
        UINT stride = 0, capacity = 0;
        std::vector<UINT> free_list;
        bool create(D3D12_DESCRIPTOR_HEAP_TYPE type, UINT count, bool shader_visible)
        {
            D3D12_DESCRIPTOR_HEAP_DESC d = {};
            d.Type = type;
            d.NumDescriptors = count;
            d.Flags = shader_visible ? D3D12_DESCRIPTOR_HEAP_FLAG_SHADER_VISIBLE : D3D12_DESCRIPTOR_HEAP_FLAG_NONE;
            if (FAILED(g_GfxData.pDevice->CreateDescriptorHeap(&d, IID_PPV_ARGS(&heap))))
                return false;
            stride = g_GfxData.pDevice->GetDescriptorHandleIncrementSize(type);
            capacity = count;
            free_list.resize(count);
            for (UINT i = 0; i < count; i++)
                free_list[i] = count - 1 - i;
            return true;
        }
        bool alloc(D3D12_CPU_DESCRIPTOR_HANDLE* out)
        {
            if (free_list.empty())
                return false;
            const UINT i = free_list.back();
            free_list.pop_back();
            out->ptr = heap->GetCPUDescriptorHandleForHeapStart().ptr + (SIZE_T)i * stride;
            return true;
        }
        void free(D3D12_CPU_DESCRIPTOR_HANDLE h)
        {
            if (h.ptr)
                free_list.push_back((UINT)((h.ptr - heap->GetCPUDescriptorHandleForHeapStart().ptr) / stride));
        }
    };

    struct ImP12_Texture
    {
        ID3D12Resource* res = NULL;
        ID3D12Resource* depth = NULL;
        DXGI_FORMAT format = DXGI_FORMAT_UNKNOWN;
        UINT w = 0, h = 0, bpp = 0;
        UINT d = 1;                                         // Depth of a 3D texture (ImPlatform_CreateTexture3D)
        D3D12_RESOURCE_STATES rest = D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE, cur = D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE;
        D3D12_CPU_DESCRIPTOR_HANDLE srv_vis_cpu = {};       // ImGui's shader-visible heap (the ImTextureID).
        D3D12_GPU_DESCRIPTOR_HANDLE srv_vis_gpu = {};
        D3D12_CPU_DESCRIPTOR_HANDLE srv = {}, uav = {}, rtv = {}, dsv = {};   // CPU-only copies for tables / targets.
    };

    struct ImP12_Release { UINT64 fence; IUnknown* res; ImP12_Texture tex; bool texture; };

    struct ImP12_State
    {
        bool ready = false, failed = false;
        // Work list.
        ID3D12CommandAllocator* allocators[4] = {};
        UINT64 allocator_fence[4] = {};
        int allocator = 0;
        ID3D12GraphicsCommandList* list = NULL;
        bool open = false;
        // Upload arena.
        struct page { ID3D12Resource* res; uint8_t* cpu; UINT64 size, used, fence; };
        std::vector<page> pages;
        int page_index = -1;
        std::vector<page> frame_pages;      // Draws recorded on the frame's command lists (draw callbacks): fenced per frame.
        int frame_page_index = -1;
        // Descriptors.
        ImP12_Simple_Alloc cpu_srv;     // SRV/UAV CPU copies.
        ImP12_Simple_Alloc rtv, dsv;
        ID3D12DescriptorHeap* transient = NULL;     // Shader-visible ring for per-op tables.
        UINT transient_stride = 0, transient_cap = 0, transient_head = 0;
        D3D12_CPU_DESCRIPTOR_HANDLE null_srv = {}, null_uav = {};
        // Root signatures.
        ID3D12RootSignature* compute_rs = NULL;
        ID3D12RootSignature* graphics_rs = NULL;
        // Registry and deferred releases.
        std::unordered_map<UINT64, ImP12_Texture> textures;
        std::vector<ImP12_Release> releases, pending_releases;
        ImP12_Texture* active_rt = NULL;
        size_t live_resources = 0;      // Texture resources (color and depth) created and not yet released.
    };
    ImP12_State g_P12;

    // ---- Root signatures ---------------------------------------------------------------------------------------
    ID3D12RootSignature* ImP12_MakeRootSignature(const D3D12_ROOT_SIGNATURE_DESC& d)
    {
        ID3DBlob* blob = NULL;
        ID3DBlob* err = NULL;
        ID3D12RootSignature* rs = NULL;
        if (SUCCEEDED(D3D12SerializeRootSignature(&d, D3D_ROOT_SIGNATURE_VERSION_1, &blob, &err)))
            g_GfxData.pDevice->CreateRootSignature(0, blob->GetBufferPointer(), blob->GetBufferSize(), IID_PPV_ARGS(&rs));
        else if (err)
            fprintf(stderr, "[ImPlatform DX12] root signature: %s\n", (const char*)err->GetBufferPointer());
        if (blob) blob->Release();
        if (err) err->Release();
        return rs;
    }

    D3D12_STATIC_SAMPLER_DESC ImP12_LinearClamp()
    {
        D3D12_STATIC_SAMPLER_DESC s = {};
        s.Filter = D3D12_FILTER_MIN_MAG_MIP_LINEAR;
        s.AddressU = s.AddressV = s.AddressW = D3D12_TEXTURE_ADDRESS_MODE_CLAMP;
        s.MaxLOD = D3D12_FLOAT32_MAX;
        s.ShaderRegister = 0;
        s.ShaderVisibility = D3D12_SHADER_VISIBILITY_ALL;
        return s;
    }

    bool ImP12_Init()
    {
        if (g_P12.ready || g_P12.failed)
            return g_P12.ready;
        g_P12.failed = true;
        ID3D12Device* dev = g_GfxData.pDevice;
        if (!dev || !g_GfxData.pCommandQueue || !g_GfxData.pFence)
            return false;
        for (auto& a : g_P12.allocators)
            if (FAILED(dev->CreateCommandAllocator(D3D12_COMMAND_LIST_TYPE_DIRECT, IID_PPV_ARGS(&a))))
                return false;
        if (FAILED(dev->CreateCommandList(0, D3D12_COMMAND_LIST_TYPE_DIRECT, g_P12.allocators[0], NULL, IID_PPV_ARGS(&g_P12.list))))
            return false;
        g_P12.list->Close();
        if (!g_P12.cpu_srv.create(D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV, 16384, false) || !g_P12.rtv.create(D3D12_DESCRIPTOR_HEAP_TYPE_RTV, 256, false)
            || !g_P12.dsv.create(D3D12_DESCRIPTOR_HEAP_TYPE_DSV, 256, false))
            return false;
        D3D12_DESCRIPTOR_HEAP_DESC td = {};
        td.Type = D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV;
        td.NumDescriptors = 65536;
        td.Flags = D3D12_DESCRIPTOR_HEAP_FLAG_SHADER_VISIBLE;
        if (FAILED(dev->CreateDescriptorHeap(&td, IID_PPV_ARGS(&g_P12.transient))))
            return false;
        g_P12.transient_stride = dev->GetDescriptorHandleIncrementSize(D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV);
        g_P12.transient_cap = td.NumDescriptors;
        // Null descriptors fill unused table slots.
        g_P12.cpu_srv.alloc(&g_P12.null_srv);
        g_P12.cpu_srv.alloc(&g_P12.null_uav);
        D3D12_SHADER_RESOURCE_VIEW_DESC ns = {};
        ns.Format = DXGI_FORMAT_R32G32B32A32_FLOAT;
        ns.ViewDimension = D3D12_SRV_DIMENSION_TEXTURE2D;
        ns.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
        ns.Texture2D.MipLevels = 1;
        dev->CreateShaderResourceView(NULL, &ns, g_P12.null_srv);
        D3D12_UNORDERED_ACCESS_VIEW_DESC nu = {};
        nu.Format = DXGI_FORMAT_R32G32B32A32_FLOAT;
        nu.ViewDimension = D3D12_UAV_DIMENSION_TEXTURE2D;
        dev->CreateUnorderedAccessView(NULL, NULL, &nu, g_P12.null_uav);
        // Compute: b0 root CBV, t0..t7 table, u0..u7 table, s0 linear clamp.
        {
            D3D12_DESCRIPTOR_RANGE ranges[2] = {};
            ranges[0].RangeType = D3D12_DESCRIPTOR_RANGE_TYPE_SRV;
            ranges[0].NumDescriptors = 8;
            ranges[1].RangeType = D3D12_DESCRIPTOR_RANGE_TYPE_UAV;
            ranges[1].NumDescriptors = 8;
            D3D12_ROOT_PARAMETER p[3] = {};
            p[0].ParameterType = D3D12_ROOT_PARAMETER_TYPE_CBV;
            p[0].ShaderVisibility = D3D12_SHADER_VISIBILITY_ALL;
            for (int i = 0; i < 2; i++)
            {
                p[1 + i].ParameterType = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE;
                p[1 + i].DescriptorTable.NumDescriptorRanges = 1;
                p[1 + i].DescriptorTable.pDescriptorRanges = &ranges[i];
                p[1 + i].ShaderVisibility = D3D12_SHADER_VISIBILITY_ALL;
            }
            const D3D12_STATIC_SAMPLER_DESC smp = ImP12_LinearClamp();
            D3D12_ROOT_SIGNATURE_DESC d = {};
            d.NumParameters = 3;
            d.pParameters = p;
            d.NumStaticSamplers = 1;
            d.pStaticSamplers = &smp;
            g_P12.compute_rs = ImP12_MakeRootSignature(d);
        }
        // Graphics: VS b0 CBV, PS b0 CBV, PS t0..t3 table, s0 linear clamp.
        {
            D3D12_DESCRIPTOR_RANGE range = {};
            range.RangeType = D3D12_DESCRIPTOR_RANGE_TYPE_SRV;
            range.NumDescriptors = 4;
            D3D12_ROOT_PARAMETER p[3] = {};
            p[0].ParameterType = D3D12_ROOT_PARAMETER_TYPE_CBV;
            p[0].ShaderVisibility = D3D12_SHADER_VISIBILITY_VERTEX;
            p[1].ParameterType = D3D12_ROOT_PARAMETER_TYPE_CBV;
            p[1].ShaderVisibility = D3D12_SHADER_VISIBILITY_PIXEL;
            p[2].ParameterType = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE;
            p[2].DescriptorTable.NumDescriptorRanges = 1;
            p[2].DescriptorTable.pDescriptorRanges = &range;
            p[2].ShaderVisibility = D3D12_SHADER_VISIBILITY_PIXEL;
            D3D12_STATIC_SAMPLER_DESC smp = ImP12_LinearClamp();
            smp.ShaderVisibility = D3D12_SHADER_VISIBILITY_PIXEL;
            D3D12_ROOT_SIGNATURE_DESC d = {};
            d.NumParameters = 3;
            d.pParameters = p;
            d.NumStaticSamplers = 1;
            d.pStaticSamplers = &smp;
            d.Flags = D3D12_ROOT_SIGNATURE_FLAG_ALLOW_INPUT_ASSEMBLER_INPUT_LAYOUT;
            g_P12.graphics_rs = ImP12_MakeRootSignature(d);
        }
        if (!g_P12.compute_rs || !g_P12.graphics_rs)
            return false;
        g_P12.failed = false;
        g_P12.ready = true;
        return true;
    }

    // ---- Work list ---------------------------------------------------------------------------------------------
    // Releases a texture's resources and descriptors (nothing recorded may still use them).
    void ImP12_FreeTexture(ImP12_Texture& t)
    {
        for (ID3D12Resource* r : { t.res, t.depth })
            if (r)
            {
                r->Release();
                g_P12.live_resources--;
            }
        if (t.srv_vis_cpu.ptr) g_SrvDescHeapAlloc.Free(t.srv_vis_cpu, t.srv_vis_gpu);
        g_P12.cpu_srv.free(t.srv);
        g_P12.cpu_srv.free(t.uav);
        g_P12.rtv.free(t.rtv);
        g_P12.dsv.free(t.dsv);
        t = ImP12_Texture();
    }

    void ImP12_ProcessReleases()
    {
        for (size_t i = 0; i < g_P12.releases.size();)
        {
            ImP12_Release& r = g_P12.releases[i];
            if (!ImP12_Done(r.fence))
            {
                i++;
                continue;
            }
            if (r.res)
                r.res->Release();
            if (r.texture)
                ImP12_FreeTexture(r.tex);
            r = g_P12.releases.back();
            g_P12.releases.pop_back();
        }
    }

    ID3D12GraphicsCommandList* ImP12_List()
    {
        if (!ImP12_Init())
            return NULL;
        if (!g_P12.open)
        {
            const int a = g_P12.allocator;
            ImP12_Wait(g_P12.allocator_fence[a]);
            g_P12.allocators[a]->Reset();
            g_P12.list->Reset(g_P12.allocators[a], NULL);
            g_P12.list->SetDescriptorHeaps(1, &g_P12.transient);
            g_P12.open = true;
        }
        return g_P12.list;
    }

    // Debug layer messages (debug builds): printed and cleared at each submission.
    void ImP12_DumpMessages()
    {
#ifdef DX12_ENABLE_DEBUG_LAYER
        ID3D12InfoQueue* q = NULL;
        if (FAILED(g_GfxData.pDevice->QueryInterface(IID_PPV_ARGS(&q))) || !q)
            return;
        for (UINT64 i = 0, n = q->GetNumStoredMessages(); i < n; i++)
        {
            SIZE_T len = 0;
            q->GetMessage(i, NULL, &len);
            std::vector<char> buf(len);
            D3D12_MESSAGE* m = (D3D12_MESSAGE*)buf.data();
            if (SUCCEEDED(q->GetMessage(i, m, &len)) && m->Severity <= D3D12_MESSAGE_SEVERITY_WARNING)
                fprintf(stderr, "[D3D12] %s\n", m->pDescription);
        }
        q->ClearStoredMessages();
        q->Release();
#endif
    }

    // Submits recorded work; returns the fence value that marks its completion (0 when nothing was recorded).
    // Every texture leaves the work list in its resting state (ImGui and later lists sample it there). Uploads,
    // copies and dispatches leave textures in their last state so consecutive work on them needs no barrier pairs.
    void ImP12_RestoreStates()
    {
        std::vector<D3D12_RESOURCE_BARRIER> bs;
        for (auto& kv : g_P12.textures)
            if (kv.second.cur != kv.second.rest)
            {
                auto& t = kv.second;
                D3D12_RESOURCE_BARRIER b = {};
                b.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
                b.Transition.pResource = t.res;
                b.Transition.Subresource = D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES;
                b.Transition.StateBefore = t.cur;
                b.Transition.StateAfter = t.rest;
                bs.push_back(b);
                t.cur = t.rest;
            }
        if (!bs.empty())
            g_P12.list->ResourceBarrier((UINT)bs.size(), bs.data());
    }

    UINT64 ImP12_Flush()
    {
        if (!g_P12.open)
            return 0;
        ImP12_RestoreStates();
        ImP12_DumpMessages();
        g_P12.list->Close();
        g_GfxData.pCommandQueue->ExecuteCommandLists(1, (ID3D12CommandList* const*)&g_P12.list);
        const UINT64 fence = ++g_GfxData.uFenceLastSignaledValue;
        g_GfxData.pCommandQueue->Signal(g_GfxData.pFence, fence);
        g_P12.allocator_fence[g_P12.allocator] = fence;
        g_P12.allocator = (g_P12.allocator + 1) % 4;
        g_P12.open = false;
        for (auto& p : g_P12.pages)
            if (p.fence == UINT64_MAX)
                p.fence = fence;            // Used by this submission.
        if (g_P12.page_index >= 0)
            g_P12.page_index = -1;          // Next allocation picks a free page.
        for (ImP12_Release& r : g_P12.pending_releases)
        {
            r.fence = fence;
            g_P12.releases.push_back(r);
        }
        g_P12.pending_releases.clear();
        ImP12_ProcessReleases();
        return fence;
    }

    void ImP12_DeferRelease(IUnknown* res)
    {
        ImP12_Release r = {};
        r.res = res;
        r.fence = ImP12_NextFence();
        (g_P12.open ? g_P12.pending_releases : g_P12.releases).push_back(r);
    }

    // ---- Upload arena ------------------------------------------------------------------------------------------
    struct ImP12_Upload { ID3D12Resource* res; UINT64 offset; uint8_t* cpu; D3D12_GPU_VIRTUAL_ADDRESS gpu; };

    // frame: memory read by the frame's command lists (draw callbacks) instead of the work list; its pages are fenced by
    // ImP12_EndFrameUploads once the frame is submitted.
    bool ImP12_Alloc(UINT64 size, UINT64 align, ImP12_Upload* out, bool frame = false)
    {
        std::vector<ImP12_State::page>& pages = frame ? g_P12.frame_pages : g_P12.pages;
        int& page_index = frame ? g_P12.frame_page_index : g_P12.page_index;
        auto fits = [&](const ImP12_State::page& p) { return ((p.used + align - 1) & ~(align - 1)) + size <= p.size; };
        if (page_index < 0 || !fits(pages[(size_t)page_index]))
        {
            page_index = -1;
            for (size_t i = 0; i < pages.size(); i++)
            {
                ImP12_State::page& p = pages[i];
                // A page of the submission being recorded with room left, or one whose submission has completed.
                if (p.fence == UINT64_MAX ? fits(p) : (ImP12_Done(p.fence) && p.size >= size))
                {
                    if (p.fence != UINT64_MAX)
                        p.used = 0;
                    p.fence = UINT64_MAX;
                    page_index = (int)i;
                    break;
                }
            }
            if (page_index < 0)
            {
                ImP12_State::page p = {};
                p.size = std::max<UINT64>(frame ? 4ull << 20 : 32ull << 20, (size + 0xFFFF) & ~0xFFFFull);
                D3D12_HEAP_PROPERTIES hp = {};
                hp.Type = D3D12_HEAP_TYPE_UPLOAD;
                D3D12_RESOURCE_DESC rd = {};
                rd.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER;
                rd.Width = p.size;
                rd.Height = 1;
                rd.DepthOrArraySize = 1;
                rd.MipLevels = 1;
                rd.SampleDesc.Count = 1;
                rd.Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;
                if (FAILED(g_GfxData.pDevice->CreateCommittedResource(&hp, D3D12_HEAP_FLAG_NONE, &rd, D3D12_RESOURCE_STATE_GENERIC_READ, NULL,
                                                                      IID_PPV_ARGS(&p.res))))
                    return false;
                D3D12_RANGE none = { 0, 0 };
                p.res->Map(0, &none, (void**)&p.cpu);
                p.fence = UINT64_MAX;
                pages.push_back(p);
                page_index = (int)pages.size() - 1;
            }
        }
        ImP12_State::page& p = pages[(size_t)page_index];
        p.fence = UINT64_MAX;
        const UINT64 at = (p.used + align - 1) & ~(align - 1);
        p.used = at + size;
        out->res = p.res;
        out->offset = at;
        out->cpu = p.cpu + at;
        out->gpu = p.res->GetGPUVirtualAddress() + at;
        return true;
    }

    // Frames: what the command lists of a frame read (the frame arena, vertex buffers) is free again once the fence
    // signalled after that frame has completed. g_P12_FrameFence holds it for the last frames, by frame % 8; an older
    // frame completed before those.
    UINT64 g_P12_Frame = 1;         // The frame being recorded
    UINT64 g_P12_FrameFence[8] = {};
    bool ImP12_FrameDone(UINT64 frame)
    {
        if (frame >= g_P12_Frame)
            return false;
        if (frame + 8 < g_P12_Frame)
            frame = g_P12_Frame - 8;
        return ImP12_Done(g_P12_FrameFence[frame % 8]);
    }

    // The frame's command lists are submitted and 'fence' follows them: frame pages used since the last call wait for it.
    void ImP12_EndFrameUploads(UINT64 fence)
    {
        for (ImP12_State::page& p : g_P12.frame_pages)
            if (p.fence == UINT64_MAX)
                p.fence = fence;
        g_P12.frame_page_index = -1;
        g_P12_FrameFence[g_P12_Frame % 8] = fence;
        g_P12_Frame++;
    }

    // ---- Transient descriptor tables ---------------------------------------------------------------------------
    // Makes room for `count` table entries before a command is recorded. Wrapping reuses entries that recorded (even not
    // yet submitted) commands still read, so the open list is submitted and the GPU drained first (once per
    // transient_cap entries); an open render-to-texture pass is bound again on the new list.
    void ImP12_Transition(ID3D12GraphicsCommandList* list, ImP12_Texture& t, D3D12_RESOURCE_STATES to);

    void ImP12_ReserveTransient(UINT count)
    {
        if (g_P12.transient_head + count <= g_P12.transient_cap)
            return;
        ImP12_Texture* rt = g_P12.active_rt;
        ImP12_Flush();
        ImP12_Wait(g_GfxData.uFenceLastSignaledValue);
        g_P12.transient_head = 0;
        if (rt)
        {
            ID3D12GraphicsCommandList* list = ImP12_List();
            ImP12_Transition(list, *rt, D3D12_RESOURCE_STATE_RENDER_TARGET);
            list->OMSetRenderTargets(1, &rt->rtv, FALSE, rt->dsv.ptr ? &rt->dsv : NULL);
            D3D12_VIEWPORT vp = { 0, 0, (float)rt->w, (float)rt->h, 0, 1 };
            D3D12_RECT sc = { 0, 0, (LONG)rt->w, (LONG)rt->h };
            list->RSSetViewports(1, &vp);
            list->RSSetScissorRects(1, &sc);
        }
    }

    // Copies a descriptor table into the transient ring (room reserved by ImP12_ReserveTransient beforehand).
    D3D12_GPU_DESCRIPTOR_HANDLE ImP12_Table(const D3D12_CPU_DESCRIPTOR_HANDLE* src, UINT count)
    {
        const UINT at = g_P12.transient_head;
        g_P12.transient_head += count;
        D3D12_CPU_DESCRIPTOR_HANDLE dst = g_P12.transient->GetCPUDescriptorHandleForHeapStart();
        dst.ptr += (SIZE_T)at * g_P12.transient_stride;
        for (UINT i = 0; i < count; i++)
        {
            D3D12_CPU_DESCRIPTOR_HANDLE d = dst;
            d.ptr += (SIZE_T)i * g_P12.transient_stride;
            g_GfxData.pDevice->CopyDescriptorsSimple(1, d, src[i], D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV);
        }
        D3D12_GPU_DESCRIPTOR_HANDLE gpu = g_P12.transient->GetGPUDescriptorHandleForHeapStart();
        gpu.ptr += (UINT64)at * g_P12.transient_stride;
        return gpu;
    }

    // ---- Textures ----------------------------------------------------------------------------------------------
    ImP12_Texture* ImP12_Find(ImTextureID id)
    {
        auto it = g_P12.textures.find((UINT64)id);
        return it == g_P12.textures.end() ? NULL : &it->second;
    }

    void ImP12_Transition(ID3D12GraphicsCommandList* list, ImP12_Texture& t, D3D12_RESOURCE_STATES to)
    {
        if (t.cur == to)
            return;
        D3D12_RESOURCE_BARRIER b = {};
        b.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
        b.Transition.pResource = t.res;
        b.Transition.Subresource = D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES;
        b.Transition.StateBefore = t.cur;
        b.Transition.StateAfter = to;
        list->ResourceBarrier(1, &b);
        t.cur = to;
    }

    int ImP12_Bpp(DXGI_FORMAT f)
    {
        switch (f)
        {
        case DXGI_FORMAT_R8_UNORM: return 1;
        case DXGI_FORMAT_R8G8_UNORM: case DXGI_FORMAT_R16_UNORM: case DXGI_FORMAT_R16_FLOAT: return 2;
        case DXGI_FORMAT_R8G8B8A8_UNORM: case DXGI_FORMAT_R8G8B8A8_UNORM_SRGB: case DXGI_FORMAT_B8G8R8A8_UNORM: case DXGI_FORMAT_R16G16_UNORM:
        case DXGI_FORMAT_R16G16_FLOAT: case DXGI_FORMAT_R32_FLOAT: case DXGI_FORMAT_R10G10B10A2_UNORM: case DXGI_FORMAT_R32_UINT:
        case DXGI_FORMAT_R32_SINT: return 4;
        case DXGI_FORMAT_R16G16B16A16_UNORM: case DXGI_FORMAT_R16G16B16A16_FLOAT: case DXGI_FORMAT_R32G32_FLOAT: return 8;
        case DXGI_FORMAT_R32G32B32_FLOAT: return 12;
        case DXGI_FORMAT_R32G32B32A32_FLOAT: return 16;
        default: return 0;
        }
    }

    // Creates a texture with its ImGui SRV and CPU-side views. flags: UAV and/or render target.
    UINT64 g_P12_DebugMemoryLimit = 0;      // ImPlatform_GfxDebugSetMemoryLimit (0: none).
    int g_P12_DebugFailStep = -1;           // ImPlatform_GfxDebugFailTextureStep (-1: none).

    bool ImP12_StepFails(int step)
    {
        if (g_P12_DebugFailStep != step)
            return false;
        g_P12_DebugFailStep = -1;
        return true;
    }

    // depth3d > 0: a 3D texture of that depth (shader resource only).
    ImTextureID ImP12_CreateTexture(const ImPlatform_TextureDesc* desc, D3D12_RESOURCE_FLAGS flags, bool depth, UINT depth3d = 0)
    {
        if (!desc || !desc->width || !desc->height || !ImP12_Init())
            return NULL;
        int bpp_unused = 0;
        const DXGI_FORMAT format = ImPlatform_GetD3D12Format(desc->format, &bpp_unused);
        ImP12_Texture t;
        t.format = format;
        t.w = desc->width;
        t.h = desc->height;
        t.bpp = (UINT)ImP12_Bpp(format);
        t.rest = t.cur = D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE | D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE;
        D3D12_HEAP_PROPERTIES hp = {};
        hp.Type = D3D12_HEAP_TYPE_DEFAULT;
        D3D12_RESOURCE_DESC rd = {};
        t.d = depth3d ? depth3d : 1;
        rd.Dimension = depth3d ? D3D12_RESOURCE_DIMENSION_TEXTURE3D : D3D12_RESOURCE_DIMENSION_TEXTURE2D;
        rd.Width = t.w;
        rd.Height = t.h;
        rd.DepthOrArraySize = (UINT16)t.d;
        rd.MipLevels = 1;
        rd.Format = format;
        rd.SampleDesc.Count = 1;
        rd.Flags = flags;
        D3D12_CLEAR_VALUE cv = {};
        cv.Format = format;
        if (g_P12_DebugMemoryLimit)
        {
            UINT64 live = (UINT64)t.w * t.h * t.d * t.bpp;
            for (const auto& kv : g_P12.textures)
                live += (UINT64)kv.second.w * kv.second.h * kv.second.d * kv.second.bpp;
            if (live > g_P12_DebugMemoryLimit)
                return NULL;        // Simulated E_OUTOFMEMORY.
        }
        if (ImP12_StepFails(0) || FAILED(g_GfxData.pDevice->CreateCommittedResource(&hp, D3D12_HEAP_FLAG_NONE, &rd, t.cur,
                                                              (flags & D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET) ? &cv : NULL, IID_PPV_ARGS(&t.res))))
            return NULL;
        g_P12.live_resources++;
        // Until construction succeeds, a failure releases everything allocated so far (nothing was recorded yet).
        auto fail = [&]() -> ImTextureID {
            ImP12_FreeTexture(t);
            return NULL;
        };
        if (ImP12_StepFails(1) || g_SrvDescHeapAlloc.FreeIndicesCount <= 0)
            return fail();
        g_SrvDescHeapAlloc.Alloc(&t.srv_vis_cpu, &t.srv_vis_gpu);
        D3D12_SHADER_RESOURCE_VIEW_DESC sd = {};
        sd.Format = format;
        sd.ViewDimension = depth3d ? D3D12_SRV_DIMENSION_TEXTURE3D : D3D12_SRV_DIMENSION_TEXTURE2D;
        sd.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
        sd.Texture2D.MipLevels = 1;     // Texture3D.MipLevels: same offset
        g_GfxData.pDevice->CreateShaderResourceView(t.res, &sd, t.srv_vis_cpu);
        if (ImP12_StepFails(2) || !g_P12.cpu_srv.alloc(&t.srv))
            return fail();
        g_GfxData.pDevice->CreateShaderResourceView(t.res, &sd, t.srv);
        if (flags & D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS)
        {
            if (ImP12_StepFails(3) || !g_P12.cpu_srv.alloc(&t.uav))
                return fail();
            D3D12_UNORDERED_ACCESS_VIEW_DESC ud = {};
            ud.Format = format;
            ud.ViewDimension = D3D12_UAV_DIMENSION_TEXTURE2D;
            g_GfxData.pDevice->CreateUnorderedAccessView(t.res, NULL, &ud, t.uav);
        }
        if (flags & D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET)
        {
            if (ImP12_StepFails(4) || !g_P12.rtv.alloc(&t.rtv))
                return fail();
            g_GfxData.pDevice->CreateRenderTargetView(t.res, NULL, t.rtv);
        }
        if (depth)
        {
            D3D12_RESOURCE_DESC dd = rd;
            dd.Format = DXGI_FORMAT_D32_FLOAT;
            dd.Flags = D3D12_RESOURCE_FLAG_ALLOW_DEPTH_STENCIL | D3D12_RESOURCE_FLAG_DENY_SHADER_RESOURCE;
            D3D12_CLEAR_VALUE dv = {};
            dv.Format = DXGI_FORMAT_D32_FLOAT;
            dv.DepthStencil.Depth = 1.0f;
            if (ImP12_StepFails(5) || FAILED(g_GfxData.pDevice->CreateCommittedResource(&hp, D3D12_HEAP_FLAG_NONE, &dd, D3D12_RESOURCE_STATE_DEPTH_WRITE, &dv, IID_PPV_ARGS(&t.depth))))
                return fail();
            g_P12.live_resources++;
            if (ImP12_StepFails(6) || !g_P12.dsv.alloc(&t.dsv))
                return fail();
            g_GfxData.pDevice->CreateDepthStencilView(t.depth, NULL, t.dsv);
        }
        const ImTextureID id = (ImTextureID)t.srv_vis_gpu.ptr;
        g_P12.textures[(UINT64)id] = t;
        return id;
    }

    bool ImP12_Upload_Region(ImP12_Texture& t, const void* data, UINT x, UINT y, UINT w, UINT h)
    {
        if (!data || !w || !h || x + w > t.w || y + h > t.h || !t.bpp)
            return false;
        ID3D12GraphicsCommandList* list = ImP12_List();
        if (!list)
            return false;
        const UINT row = w * t.bpp, pitch = (row + D3D12_TEXTURE_DATA_PITCH_ALIGNMENT - 1) & ~(D3D12_TEXTURE_DATA_PITCH_ALIGNMENT - 1);
        ImP12_Upload up;
        if (!ImP12_Alloc((UINT64)pitch * h, D3D12_TEXTURE_DATA_PLACEMENT_ALIGNMENT, &up))
            return false;
        for (UINT r = 0; r < h; r++)
            memcpy(up.cpu + (size_t)r * pitch, (const uint8_t*)data + (size_t)r * row, row);
        D3D12_TEXTURE_COPY_LOCATION src = {}, dst = {};
        src.pResource = up.res;
        src.Type = D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT;
        src.PlacedFootprint.Offset = up.offset;
        src.PlacedFootprint.Footprint.Format = t.format;
        src.PlacedFootprint.Footprint.Width = w;
        src.PlacedFootprint.Footprint.Height = h;
        src.PlacedFootprint.Footprint.Depth = 1;
        src.PlacedFootprint.Footprint.RowPitch = pitch;
        dst.pResource = t.res;
        dst.Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX;
        ImP12_Transition(list, t, D3D12_RESOURCE_STATE_COPY_DEST);
        list->CopyTextureRegion(&dst, x, y, 0, &src, NULL);
        return true;        // Back to its resting state when the work list is submitted (ImP12_RestoreStates).
    }

// ---- GPU timer (ImPlatform_GfxDebugGpuTimer): a timestamp pair around every compute dispatch while enabled -------
    struct ImP12_Timer
    {
        bool on = false;
        ID3D12QueryHeap* heap = NULL;
        ID3D12Resource* buffer = NULL;
        size_t count = 0, capacity = 1u << 16;
        std::vector<std::string> labels, returned;
    };
    ImP12_Timer g_P12_Timer;

    // Timestamp pair around non-dispatch GPU work (copies, clears) while the timer runs.
    bool ImP12_TimeBegin(ID3D12GraphicsCommandList* list)
    {
        if (!g_P12_Timer.on || !g_P12_Timer.heap || g_P12_Timer.count + 2 > g_P12_Timer.capacity)
            return false;
        list->EndQuery(g_P12_Timer.heap, D3D12_QUERY_TYPE_TIMESTAMP, (UINT)g_P12_Timer.count);
        return true;
    }
    void ImP12_TimeEnd(ID3D12GraphicsCommandList* list, bool begun, const char* label)
    {
        if (!begun)
            return;
        list->EndQuery(g_P12_Timer.heap, D3D12_QUERY_TYPE_TIMESTAMP, (UINT)g_P12_Timer.count + 1);
        g_P12_Timer.labels.push_back(label);
        g_P12_Timer.count += 2;
    }

    // ---- Readback ----------------------------------------------------------------------------------------------
    // A readback belongs to the device generation it was recorded on: after device loss or recreation its fence value
    // says nothing about the copy (a removed device reports every fence complete; a new device restarts the timeline).
    UINT64 g_P12_Generation = 1;
    struct ImP12_Readback { ID3D12Resource* buffer; UINT64 fence; UINT w, h, bpp, pitch; UINT64 generation; uint8_t* mapped; };
    // Released readback buffers kept for reuse (by exact size, once the copy that wrote them has completed): a fresh
    // committed buffer must be made resident and zeroed before the copy runs, which cost more than the copy itself
    // for large readbacks. They stay mapped (persistent mapping is allowed on readback heaps): mapping a large buffer
    // again faults in every page on the next read. Bounded; device recreation and shutdown release them.
    struct ImP12_PooledReadback { ID3D12Resource* buffer; UINT64 size, fence; uint8_t* mapped; };
    std::vector<ImP12_PooledReadback> g_P12_ReadbackPool;
    UINT64 g_P12_ReadbackPoolBytes = 0;
    const UINT64 readback_pool_cap = (UINT64)256 << 20;

    void ImP12_ReleaseReadbackPool()
    {
        for (const ImP12_PooledReadback& b : g_P12_ReadbackPool)
            b.buffer->Release();
        g_P12_ReadbackPool.clear();
        g_P12_ReadbackPoolBytes = 0;
    }
    // Asynchronous readbacks not yet released: device recreation releases their buffers (a buffer keeps the old device
    // alive, and the adapter would hand the removed device back); their handles stay valid and fail when polled.
    std::vector<ImP12_Readback*> g_P12_Readbacks;

    bool ImP12_ReadbackValid(const ImP12_Readback* r)
    {
        return r->generation == g_P12_Generation && g_GfxData.pDevice && g_GfxData.pDevice->GetDeviceRemovedReason() == S_OK;
    }

    ImP12_Readback* ImP12_StartRead(ImTextureID texture, UINT x, UINT y, UINT w, UINT h)
    {
        ImP12_Texture* t = ImP12_Find(texture);
        if (!t || !w || !h || x + w > t->w || y + h > t->h || !t->bpp)
            return NULL;
        ID3D12GraphicsCommandList* list = ImP12_List();
        if (!list)
            return NULL;
        const UINT pitch = (w * t->bpp + D3D12_TEXTURE_DATA_PITCH_ALIGNMENT - 1) & ~(D3D12_TEXTURE_DATA_PITCH_ALIGNMENT - 1);
        D3D12_HEAP_PROPERTIES hp = {};
        hp.Type = D3D12_HEAP_TYPE_READBACK;
        D3D12_RESOURCE_DESC rd = {};
        rd.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER;
        rd.Width = (UINT64)pitch * h;
        rd.Height = 1;
        rd.DepthOrArraySize = 1;
        rd.MipLevels = 1;
        rd.SampleDesc.Count = 1;
        rd.Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;
        ID3D12Resource* buffer = NULL;
        uint8_t* mapped = NULL;
        for (size_t k = 0; k < g_P12_ReadbackPool.size(); k++)
            if (g_P12_ReadbackPool[k].size == rd.Width && ImP12_Done(g_P12_ReadbackPool[k].fence))
            {
                buffer = g_P12_ReadbackPool[k].buffer;
                mapped = g_P12_ReadbackPool[k].mapped;
                g_P12_ReadbackPoolBytes -= rd.Width;
                g_P12_ReadbackPool.erase(g_P12_ReadbackPool.begin() + k);
                break;
            }
        if (!buffer && FAILED(g_GfxData.pDevice->CreateCommittedResource(&hp, D3D12_HEAP_FLAG_NONE, &rd, D3D12_RESOURCE_STATE_COPY_DEST, NULL, IID_PPV_ARGS(&buffer))))
            return NULL;
        D3D12_TEXTURE_COPY_LOCATION src = {}, dst = {};
        src.pResource = t->res;
        src.Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX;
        dst.pResource = buffer;
        dst.Type = D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT;
        dst.PlacedFootprint.Footprint.Format = t->format;
        dst.PlacedFootprint.Footprint.Width = w;
        dst.PlacedFootprint.Footprint.Height = h;
        dst.PlacedFootprint.Footprint.Depth = 1;
        dst.PlacedFootprint.Footprint.RowPitch = pitch;
        const D3D12_BOX box = { x, y, 0, x + w, y + h, 1 };
        const bool timed = ImP12_TimeBegin(list);
        ImP12_Transition(list, *t, D3D12_RESOURCE_STATE_COPY_SOURCE);
        list->CopyTextureRegion(&dst, 0, 0, 0, &src, &box);
        ImP12_Transition(list, *t, t->rest);
        ImP12_TimeEnd(list, timed, "readback copy");
        ImP12_Readback* r = new ImP12_Readback{ buffer, ImP12_Flush(), w, h, t->bpp, pitch, g_P12_Generation, mapped };
        return r;
    }

    bool ImP12_FinishRead(ImP12_Readback* r, void* out, size_t out_size)
    {
        const size_t row = (size_t)r->w * r->bpp;
        if (out_size < row * r->h)
            return false;
        // Mapped once and kept mapped (released buffers are unmapped by their release).
        D3D12_RANGE range = { 0, (SIZE_T)r->pitch * r->h };
        if (!r->mapped && FAILED(r->buffer->Map(0, &range, (void**)&r->mapped)))
            return false;
        if (row == r->pitch)
            memcpy(out, r->mapped, row * r->h);
        else
            for (UINT y = 0; y < r->h; y++)
                memcpy((uint8_t*)out + y * row, r->mapped + (size_t)y * r->pitch, row);
        return true;
    }
}

// Submits pending work ahead of the frame's command list (called by ImPlatform_GfxAPIRender).
static void ImPlatform_DX12_FlushWork() { ImP12_Flush(); }
static void ImPlatform_DX12_EndFrame(UINT64 fence) { ImP12_EndFrameUploads(fence); }

// Render passes: recorded on the frame's command list before its draw data. The ImGui backend's buffers turn per
// render (NumFramesInFlight doubled at init), so a pass never reuses buffers the GPU may still read.
static ImTextureID g_PassTarget = 0;
static ImDrawData* g_PassDrawData = NULL;
static bool        g_PassClear = false;
static ImP12_Texture* g_PassRunning = NULL;     // The pass target while its draw data renders (ImPlatform_CopyCurrentTarget).

IMPLATFORM_API ImPlatform_PixelFormat ImPlatform_GetRenderPassFormat(void) { return ImPlatform_PixelFormat_RGBA8; }   // The ImGui pipeline's RTVFormat.

IMPLATFORM_API bool ImPlatform_QueueRenderPass(ImTextureID target, ImDrawData* draw_data, bool clear)
{
    ImP12_Texture* t = ImP12_Find(target);
    if (!t || !t->rtv.ptr || t->format != DXGI_FORMAT_R8G8B8A8_UNORM || !draw_data)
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
    ImP12_Texture* t = draw_data ? ImP12_Find(g_PassTarget) : NULL;
    if (!draw_data)
        return;
    ImVector<ImVec4> clear_rects;
    ImPlatform_TakePassClearRects(t ? t->w : 0, t ? t->h : 0, &clear_rects);
    if (!t)     // Destroyed since it was queued.
        return;
    ImVector<D3D12_RECT> rects;     // Never empty when passed: no rectangles would clear it all.
    for (const ImVec4& r : clear_rects)
    {
        const D3D12_RECT c = { (LONG)r.x, (LONG)r.y, (LONG)r.z, (LONG)r.w };
        rects.push_back(c);
    }
    ID3D12GraphicsCommandList* list = g_GfxData.pCommandList;
    ImP12_Transition(list, *t, D3D12_RESOURCE_STATE_RENDER_TARGET);
    const float transparent[4] = { 0, 0, 0, 0 };
    if (g_PassClear)
        list->ClearRenderTargetView(t->rtv, transparent, 0, NULL);
    if (rects.Size)
        list->ClearRenderTargetView(t->rtv, transparent, (UINT)rects.Size, rects.Data);
    list->OMSetRenderTargets(1, &t->rtv, FALSE, NULL);
    if (draw_data->OwnerViewport == NULL)
        draw_data->OwnerViewport = ImGui::GetMainViewport();     // The backend keeps its buffers per viewport.
    if (draw_data->Textures == NULL)
        draw_data->Textures = &ImGui::GetPlatformIO().Textures;     // The frame's texture updates, before they are drawn.
    g_PassRunning = t;
    ImPlatform_RenderDrawDataWrapper(draw_data, list);      // Its viewport and projection come from the draw data.
    g_PassRunning = NULL;
    ImP12_Transition(list, *t, t->rest);
    const UINT back = g_GfxData.pSwapChain->GetCurrentBackBufferIndex();
    ImP12_Texture* ui = g_HdrUi ? ImP12_Find(g_HdrUi) : NULL;
    list->OMSetRenderTargets(1, ui ? &ui->rtv : &g_GfxData.renderTargetDescriptor[back], FALSE, NULL);
}
static void ImPlatform_DX12_DeferRelease(IUnknown* object) { ImP12_DeferRelease(object); }

IMPLATFORM_API ImTextureID ImPlatform_CreateTexture(const void* pixel_data, const ImPlatform_TextureDesc* desc)
{
    if (!desc || !pixel_data)
        return NULL;
    const ImTextureID id = ImP12_CreateTexture(desc, D3D12_RESOURCE_FLAG_NONE, false);
    ImP12_Texture* t = id ? ImP12_Find(id) : NULL;
    if (t && (ImP12_StepFails(7) || !ImP12_Upload_Region(*t, pixel_data, 0, 0, t->w, t->h)))
    {
        ImPlatform_DestroyTexture(id);      // The caller never receives the ID.
        return NULL;
    }
    return id;
}

// A texture of ImP12_Texture::d slices, uploaded at once through the work list like the 2D ones.
IMPLATFORM_API ImTextureID ImPlatform_CreateTexture3D(const void* voxel_data, const ImPlatform_TextureDesc3D* desc)
{
    if (!desc || !voxel_data || !desc->depth)
        return NULL;
    ImPlatform_TextureDesc d2 = ImPlatform_TextureDesc_Default(desc->width, desc->height);
    d2.format = desc->format;
    const ImTextureID id = ImP12_CreateTexture(&d2, D3D12_RESOURCE_FLAG_NONE, false, desc->depth);
    ImP12_Texture* t = id ? ImP12_Find(id) : NULL;
    ID3D12GraphicsCommandList* list = t && t->bpp ? ImP12_List() : NULL;
    const UINT row = t ? t->w * t->bpp : 0;
    const UINT pitch = (row + D3D12_TEXTURE_DATA_PITCH_ALIGNMENT - 1) & ~(D3D12_TEXTURE_DATA_PITCH_ALIGNMENT - 1);
    ImP12_Upload up;
    if (!list || !ImP12_Alloc((UINT64)pitch * t->h * t->d, D3D12_TEXTURE_DATA_PLACEMENT_ALIGNMENT, &up))
    {
        ImPlatform_DestroyTexture(id);
        return NULL;
    }
    for (UINT r = 0; r < t->h * t->d; r++)
        memcpy(up.cpu + (size_t)r * pitch, (const uint8_t*)voxel_data + (size_t)r * row, row);
    D3D12_TEXTURE_COPY_LOCATION src = {}, dst = {};
    src.pResource = up.res;
    src.Type = D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT;
    src.PlacedFootprint.Offset = up.offset;
    src.PlacedFootprint.Footprint.Format = t->format;
    src.PlacedFootprint.Footprint.Width = t->w;
    src.PlacedFootprint.Footprint.Height = t->h;
    src.PlacedFootprint.Footprint.Depth = t->d;
    src.PlacedFootprint.Footprint.RowPitch = pitch;
    dst.pResource = t->res;
    dst.Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX;
    ImP12_Transition(list, *t, D3D12_RESOURCE_STATE_COPY_DEST);
    list->CopyTextureRegion(&dst, 0, 0, 0, &src, NULL);
    return id;
}

IMPLATFORM_API bool ImPlatform_UpdateTexture(ImTextureID texture_id, const void* pixel_data, unsigned int x, unsigned int y,
                                             unsigned int width, unsigned int height)
{
    ImP12_Texture* t = ImP12_Find(texture_id);
    return t && ImP12_Upload_Region(*t, pixel_data, x, y, width, height);
}

IMPLATFORM_API bool ImPlatform_CopyTexture(ImTextureID dst_id, ImTextureID src_id)
{
    ImP12_Texture* dst = ImP12_Find(dst_id);
    ImP12_Texture* src = ImP12_Find(src_id);
    ID3D12GraphicsCommandList* list = dst && src && dst != src ? ImP12_List() : NULL;
    if (!list || dst->w != src->w || dst->h != src->h || dst->format != src->format)
        return false;
    ImP12_Transition(list, *dst, D3D12_RESOURCE_STATE_COPY_DEST);
    ImP12_Transition(list, *src, D3D12_RESOURCE_STATE_COPY_SOURCE);
    list->CopyResource(dst->res, src->res);
    // Resting states are restored at submission (ImP12_RestoreStates).
    return true;
}

IMPLATFORM_API void ImPlatform_DestroyTexture(ImTextureID texture_id)
{
    auto it = g_P12.textures.find((UINT64)texture_id);
    if (it == g_P12.textures.end())
        return;
    if (g_P12.active_rt == &it->second)
        g_P12.active_rt = NULL;
    ImP12_Release r = {};
    r.texture = true;
    r.tex = it->second;
    r.fence = ImP12_NextFence();        // Frame lists may still sample it: released after the next submission completes.
    (g_P12.open ? g_P12.pending_releases : g_P12.releases).push_back(r);
    g_P12.textures.erase(it);
}

IMPLATFORM_API ImTextureID ImPlatform_CreateRenderTexture(const ImPlatform_TextureDesc* desc)
{
    return ImP12_CreateTexture(desc, D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET, false);
}

IMPLATFORM_API ImTextureID ImPlatform_CreateRenderTextureWithDepth(const ImPlatform_TextureDesc* desc)
{
    return ImP12_CreateTexture(desc, D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET, true);
}

IMPLATFORM_API bool ImPlatform_BeginRenderToTexture(ImTextureID texture)
{
    ImP12_Texture* t = ImP12_Find(texture);
    ID3D12GraphicsCommandList* list = t && t->rtv.ptr ? ImP12_List() : NULL;
    if (!list)
        return false;
    ImP12_Transition(list, *t, D3D12_RESOURCE_STATE_RENDER_TARGET);
    const float clear[4] = { 0, 0, 0, 0 };
    list->ClearRenderTargetView(t->rtv, clear, 0, NULL);
    if (t->dsv.ptr)
        list->ClearDepthStencilView(t->dsv, D3D12_CLEAR_FLAG_DEPTH, 1.0f, 0, 0, NULL);
    list->OMSetRenderTargets(1, &t->rtv, FALSE, t->dsv.ptr ? &t->dsv : NULL);
    D3D12_VIEWPORT vp = { 0, 0, (float)t->w, (float)t->h, 0, 1 };
    D3D12_RECT sc = { 0, 0, (LONG)t->w, (LONG)t->h };
    list->RSSetViewports(1, &vp);
    list->RSSetScissorRects(1, &sc);
    g_P12.active_rt = t;
    return true;
}

IMPLATFORM_API void ImPlatform_EndRenderToTexture(void)
{
    if (!g_P12.active_rt || !g_P12.open)
        return;
    ImP12_Transition(g_P12.list, *g_P12.active_rt, g_P12.active_rt->rest);
    g_P12.active_rt = NULL;
}

// ---- Vertex / index buffers ------------------------------------------------------------------------------------
// Static: device memory (DEFAULT heap), filled by a copy recorded on the work list (submitted before the frame, so before
// any draw that reads it); not updatable.
// Dynamic: CPU-written memory of its own (UPLOAD heap, read by the GPU over the bus at every draw: large static meshes
// there cost the bus bandwidth each frame). An update of memory that a frame in flight may still read goes to another
// version of the buffer; versions are kept and written again once the GPU is done with them, so a buffer updated every
// frame settles at one version per frame in flight.
// Stream: memory of the frame arena, no resource of its own. It holds for the draws of the frame that wrote it
// (ImPlatform_CreateVertexBuffer or an update of the whole buffer) and is recycled once that frame has completed.
// shortcut: frames end at ImPlatform_GfxAPISwapBuffer; an application that draws and never presents keeps every stream
// allocation and dynamic version, end its frames from ImP12_Flush when one needs that.
struct ImP12_BufferMemory
{
    ID3D12Resource* res;                // Null for Stream: the arena's page
    uint8_t* cpu;                       // Null for Static
    D3D12_GPU_VIRTUAL_ADDRESS gpu;
    UINT64 drawn;                       // The last frame whose command lists read it; 0: none since it was written
};
struct ImPlatform_BufferData_DX12
{
    ImP12_BufferMemory mem;                     // What draws read
    std::vector<ImP12_BufferMemory> spares;     // Dynamic: versions left to the frames that drew them
    UINT64 size;
    UINT64 stream_frame;                        // Stream: the frame its memory belongs to
    ImPlatform_BufferUsage usage;
    ImPlatform_VertexBufferDesc vb_desc;
    ImPlatform_IndexBufferDesc ib_desc;
    std::vector<ImPlatform_VertexAttribute> attributes;
    std::vector<std::string> semantics;
    bool is_index;
};

static D3D12_RESOURCE_DESC ImP12_BufferDesc(UINT64 size)
{
    D3D12_RESOURCE_DESC rd = {};
    rd.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER;
    rd.Width = size;
    rd.Height = 1;
    rd.DepthOrArraySize = 1;
    rd.MipLevels = 1;
    rd.SampleDesc.Count = 1;
    rd.Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;
    return rd;
}

// A committed upload buffer, mapped for its lifetime.
static bool ImP12_NewUploadMemory(UINT64 size, ImP12_BufferMemory* out)
{
    D3D12_HEAP_PROPERTIES hp = {};
    hp.Type = D3D12_HEAP_TYPE_UPLOAD;
    const D3D12_RESOURCE_DESC rd = ImP12_BufferDesc(size);
    ImP12_BufferMemory m = {};
    D3D12_RANGE none = { 0, 0 };
    if (FAILED(g_GfxData.pDevice->CreateCommittedResource(&hp, D3D12_HEAP_FLAG_NONE, &rd, D3D12_RESOURCE_STATE_GENERIC_READ, NULL, IID_PPV_ARGS(&m.res))))
        return false;
    if (FAILED(m.res->Map(0, &none, (void**)&m.cpu)))
    {
        m.res->Release();
        return false;
    }
    m.gpu = m.res->GetGPUVirtualAddress();
    *out = m;
    return true;
}

static bool ImP12_NewStreamMemory(ImPlatform_BufferData_DX12* b)
{
    ImP12_Upload up;
    if (!ImP12_Alloc(b->size, 16, &up, true))
        return false;
    b->mem = { NULL, up.cpu, up.gpu, 0 };
    b->stream_frame = g_P12_Frame;
    return true;
}

static ImPlatform_BufferData_DX12* ImP12_CreateBuffer(const void* data, UINT64 size, ImPlatform_BufferUsage usage, D3D12_RESOURCE_STATES rest)
{
    if (!data || !size || !ImP12_Init())
        return NULL;
    ImPlatform_BufferData_DX12* b = new ImPlatform_BufferData_DX12();
    b->size = size;
    b->usage = usage;
    if (usage == ImPlatform_BufferUsage_Static)
    {
        ID3D12GraphicsCommandList* list = ImP12_List();
        D3D12_HEAP_PROPERTIES dh = {};
        dh.Type = D3D12_HEAP_TYPE_DEFAULT;
        const D3D12_RESOURCE_DESC rd = ImP12_BufferDesc(size);
        ImP12_BufferMemory staging = {};
        if (!list || FAILED(g_GfxData.pDevice->CreateCommittedResource(&dh, D3D12_HEAP_FLAG_NONE, &rd, D3D12_RESOURCE_STATE_COPY_DEST, NULL, IID_PPV_ARGS(&b->mem.res))))
        {
            delete b;
            return NULL;
        }
        if (!ImP12_NewUploadMemory(size, &staging))
        {
            b->mem.res->Release();
            delete b;
            return NULL;
        }
        memcpy(staging.cpu, data, (size_t)size);
        staging.res->Unmap(0, NULL);
        list->CopyBufferRegion(b->mem.res, 0, staging.res, 0, size);
        D3D12_RESOURCE_BARRIER bar = {};
        bar.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
        bar.Transition.pResource = b->mem.res;
        bar.Transition.Subresource = D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES;
        bar.Transition.StateBefore = D3D12_RESOURCE_STATE_COPY_DEST;
        bar.Transition.StateAfter = rest;
        list->ResourceBarrier(1, &bar);
        ImP12_DeferRelease(staging.res);    // Released once the work list that reads it has completed.
        b->mem.gpu = b->mem.res->GetGPUVirtualAddress();
        return b;
    }
    if (usage == ImPlatform_BufferUsage_Stream ? !ImP12_NewStreamMemory(b) : !ImP12_NewUploadMemory(size, &b->mem))
    {
        delete b;
        return NULL;
    }
    memcpy(b->mem.cpu, data, (size_t)size);
    return b;
}

// Leaves in b->mem memory that no recorded or running command list reads. whole: every byte is about to be replaced,
// the previous content is not carried over.
static bool ImP12_WritableBuffer(ImPlatform_BufferData_DX12* b, bool whole)
{
    if (!b->mem.cpu)
        return false;       // Static buffers (device memory) are not updatable.
    if (b->usage == ImPlatform_BufferUsage_Stream)
    {
        const bool current = b->stream_frame == g_P12_Frame;
        if (current && !b->mem.drawn)
            return true;
        const uint8_t* previous = b->mem.cpu;
        if ((!current && !whole) || !ImP12_NewStreamMemory(b))
            return false;   // The memory of an earlier frame is gone: only an update of the whole buffer brings it back.
        if (!whole)
            memcpy(b->mem.cpu, previous, (size_t)b->size);
        return true;
    }
    if (!b->mem.drawn || ImP12_FrameDone(b->mem.drawn))
    {
        b->mem.drawn = 0;
        return true;
    }
    ImP12_BufferMemory next = {};
    for (size_t i = 0; i < b->spares.size(); i++)
        if (ImP12_FrameDone(b->spares[i].drawn))
        {
            next = b->spares[i];
            b->spares.erase(b->spares.begin() + (ptrdiff_t)i);
            break;
        }
    if (!next.cpu && !ImP12_NewUploadMemory(b->size, &next))
        return false;
    if (!whole)
        memcpy(next.cpu, b->mem.cpu, (size_t)b->size);     // Reads write-combined memory, slowly: whole updates skip it.
    next.drawn = 0;
    b->spares.push_back(b->mem);
    b->mem = next;
    return true;
}

static bool ImP12_UpdateBuffer(ImPlatform_BufferData_DX12* b, const void* data, UINT64 at, UINT64 bytes)
{
    if (!b || !data || at + bytes > b->size || !ImP12_WritableBuffer(b, at == 0 && bytes == b->size))
        return false;
    memcpy(b->mem.cpu + at, data, (size_t)bytes);
    return true;
}

// A draw of b is being recorded. False for stream memory of an earlier frame, which the arena has handed out again.
static bool ImP12_BufferDrawn(ImPlatform_BufferData_DX12* b)
{
    if (b->usage == ImPlatform_BufferUsage_Stream && b->stream_frame != g_P12_Frame)
        return false;
    b->mem.drawn = g_P12_Frame;
    return true;
}

IMPLATFORM_API ImPlatform_VertexBuffer ImPlatform_CreateVertexBuffer(const void* vertex_data, const ImPlatform_VertexBufferDesc* desc)
{
    if (!desc || !desc->attributes || !desc->attribute_count)
        return NULL;
    ImPlatform_BufferData_DX12* b = ImP12_CreateBuffer(vertex_data, (UINT64)desc->vertex_count * desc->vertex_stride, desc->usage,
                                                       D3D12_RESOURCE_STATE_VERTEX_AND_CONSTANT_BUFFER);
    if (!b)
        return NULL;
    b->vb_desc = *desc;
    for (unsigned i = 0; i < desc->attribute_count; i++)
    {
        b->attributes.push_back(desc->attributes[i]);
        b->semantics.push_back(desc->attributes[i].semantic_name ? desc->attributes[i].semantic_name : "");
    }
    b->vb_desc.attributes = b->attributes.data();
    return (ImPlatform_VertexBuffer)b;
}

IMPLATFORM_API bool ImPlatform_UpdateVertexBuffer(ImPlatform_VertexBuffer vertex_buffer, const void* vertex_data, unsigned int offset, unsigned int count)
{
    ImPlatform_BufferData_DX12* b = (ImPlatform_BufferData_DX12*)vertex_buffer;
    const UINT64 stride = b ? b->vb_desc.vertex_stride : 0;
    return b && !b->is_index && ImP12_UpdateBuffer(b, vertex_data, (UINT64)offset * stride, (UINT64)count * stride);
}

IMPLATFORM_API void ImPlatform_DestroyVertexBuffer(ImPlatform_VertexBuffer vertex_buffer)
{
    ImPlatform_BufferData_DX12* b = (ImPlatform_BufferData_DX12*)vertex_buffer;
    if (!b)
        return;
    if (b->mem.res)
        ImP12_DeferRelease(b->mem.res);
    for (ImP12_BufferMemory& m : b->spares)
        ImP12_DeferRelease(m.res);
    delete b;
}

IMPLATFORM_API ImPlatform_IndexBuffer ImPlatform_CreateIndexBuffer(const void* index_data, const ImPlatform_IndexBufferDesc* desc)
{
    if (!desc)
        return NULL;
    const UINT64 isize = desc->format == ImPlatform_IndexFormat_UInt16 ? 2 : 4;
    ImPlatform_BufferData_DX12* b = ImP12_CreateBuffer(index_data, (UINT64)desc->index_count * isize, desc->usage, D3D12_RESOURCE_STATE_INDEX_BUFFER);
    if (!b)
        return NULL;
    b->ib_desc = *desc;
    b->is_index = true;
    return (ImPlatform_IndexBuffer)b;
}

IMPLATFORM_API bool ImPlatform_UpdateIndexBuffer(ImPlatform_IndexBuffer index_buffer, const void* index_data, unsigned int offset, unsigned int count)
{
    ImPlatform_BufferData_DX12* b = (ImPlatform_BufferData_DX12*)index_buffer;
    const UINT64 isize = b && b->ib_desc.format == ImPlatform_IndexFormat_UInt16 ? 2 : 4;
    return b && b->is_index && ImP12_UpdateBuffer(b, index_data, (UINT64)offset * isize, (UINT64)count * isize);
}

IMPLATFORM_API void ImPlatform_DestroyIndexBuffer(ImPlatform_IndexBuffer index_buffer)
{
    ImPlatform_DestroyVertexBuffer((ImPlatform_VertexBuffer)index_buffer);
}

IMPLATFORM_API bool ImPlatform_CreateVertexInputLayout(ImPlatform_VertexBuffer vertex_buffer, ImPlatform_ShaderProgram program)
{
    return vertex_buffer && program;    // The layout is part of the pipeline state, built from the attributes at draw time.
}


// ---- Readback ---------------------------------------------------------------------------------------------------
IMPLATFORM_API bool ImPlatform_SupportsReadback(void) { return true; }

IMPLATFORM_API bool ImPlatform_ReadTexture(ImTextureID texture, unsigned int x, unsigned int y, unsigned int width, unsigned int height,
                                           void* out_pixels, size_t out_size)
{
    if (!out_pixels)
        return false;
    ImP12_Readback* r = ImP12_StartRead(texture, x, y, width, height);
    if (!r)
        return false;
    ImP12_Wait(r->fence);
    const bool ok = ImP12_ReadbackValid(r) && ImP12_FinishRead(r, out_pixels, out_size);
    r->buffer->Release();
    delete r;
    return ok;
}

IMPLATFORM_API ImPlatform_Readback ImPlatform_BeginReadTexture(ImTextureID texture, unsigned int x, unsigned int y, unsigned int width, unsigned int height)
{
    ImP12_Readback* r = ImP12_StartRead(texture, x, y, width, height);
    if (r)
        g_P12_Readbacks.push_back(r);
    return (ImPlatform_Readback)r;
}

IMPLATFORM_API int ImPlatform_PollReadback(ImPlatform_Readback readback, void* out_pixels, size_t out_size)
{
    ImP12_Readback* r = (ImP12_Readback*)readback;
    if (!r || !out_pixels || !ImP12_ReadbackValid(r))
        return -1;      // Device lost or recreated since the copy was recorded: it never completes.
    if (!ImP12_Done(r->fence))
        return 0;
    return ImP12_FinishRead(r, out_pixels, out_size) ? 1 : -1;
}

IMPLATFORM_API int ImPlatform_MapReadback(ImPlatform_Readback readback, const void** pixels, size_t* row_pitch)
{
    ImP12_Readback* r = (ImP12_Readback*)readback;
    if (!r || !pixels || !row_pitch || !ImP12_ReadbackValid(r))
        return -1;
    if (!ImP12_Done(r->fence))
        return 0;
    D3D12_RANGE range = { 0, (SIZE_T)r->pitch * r->h };
    if (!r->mapped && FAILED(r->buffer->Map(0, &range, (void**)&r->mapped)))
        return -1;
    *pixels = r->mapped;
    *row_pitch = r->pitch;
    return 1;
}

IMPLATFORM_API void ImPlatform_ReleaseReadback(ImPlatform_Readback readback)
{
    ImP12_Readback* r = (ImP12_Readback*)readback;
    if (!r)
        return;
    g_P12_Readbacks.erase(std::remove(g_P12_Readbacks.begin(), g_P12_Readbacks.end(), r), g_P12_Readbacks.end());
    const UINT64 size = (UINT64)r->pitch * r->h;
    if (!r->buffer)
        ;                                   // Released by device recreation.
    else if (r->generation == g_P12_Generation && size <= readback_pool_cap / 2)
    {
        // Kept for reuse once its copy has completed (the oldest pooled buffers go first beyond the cap).
        g_P12_ReadbackPool.push_back({ r->buffer, size, r->fence, r->mapped });
        g_P12_ReadbackPoolBytes += size;
        while (g_P12_ReadbackPoolBytes > readback_pool_cap)
        {
            ImP12_DeferRelease(g_P12_ReadbackPool.front().buffer);
            g_P12_ReadbackPoolBytes -= g_P12_ReadbackPool.front().size;
            g_P12_ReadbackPool.erase(g_P12_ReadbackPool.begin());
        }
    }
    else if (r->generation == g_P12_Generation)
        ImP12_DeferRelease(r->buffer);      // The copy may still be in flight.
    else
        r->buffer->Release();               // Its device is gone: nothing can still use it.
    delete r;
}

// ---- Compute ----------------------------------------------------------------------------------------------------
IMPLATFORM_API bool ImPlatform_SupportsCompute(void) { return true; }

IMPLATFORM_API ImTextureID ImPlatform_CreateStorageTexture(const void* pixel_data, const ImPlatform_TextureDesc* desc)
{
    const ImTextureID id = ImP12_CreateTexture(desc, D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS, false);     // Committed: starts zeroed.
    ImP12_Texture* t = id ? ImP12_Find(id) : NULL;
    if (t && pixel_data && (ImP12_StepFails(7) || !ImP12_Upload_Region(*t, pixel_data, 0, 0, t->w, t->h)))
    {
        ImPlatform_DestroyTexture(id);      // The caller never receives the ID.
        return NULL;
    }
    return id;
}

IMPLATFORM_API bool ImPlatform_DispatchCompute(ImPlatform_Shader compute_shader, const ImTextureID* inputs, unsigned int input_count,
                                               const ImTextureID* outputs, unsigned int output_count, const void* constants,
                                               unsigned int constants_size, unsigned int groups_x, unsigned int groups_y, unsigned int groups_z)
{
    ImPlatform_ShaderData_DX12* cs = (ImPlatform_ShaderData_DX12*)compute_shader;
    if (!cs || cs->stage != ImPlatform_ShaderStage_Compute || !cs->pBlob || input_count > 8 || output_count > 8 || (input_count && !inputs)
        || (output_count && !outputs) || (constants_size && !constants))
        return false;
    ImP12_ReserveTransient(16);
    ID3D12GraphicsCommandList* list = ImP12_List();
    if (!list)
        return false;
    if (!cs->pComputePSO)
    {
        D3D12_COMPUTE_PIPELINE_STATE_DESC pd = {};
        pd.pRootSignature = g_P12.compute_rs;
        pd.CS = { cs->pBlob->GetBufferPointer(), cs->pBlob->GetBufferSize() };
        if (FAILED(g_GfxData.pDevice->CreateComputePipelineState(&pd, IID_PPV_ARGS(&cs->pComputePSO))))
            return false;
    }
    ImP12_Texture* ins[8] = {};
    ImP12_Texture* outs[8] = {};
    D3D12_CPU_DESCRIPTOR_HANDLE srvs[8], uavs[8];
    for (int i = 0; i < 8; i++)
    {
        srvs[i] = g_P12.null_srv;
        uavs[i] = g_P12.null_uav;
    }
    for (unsigned i = 0; i < input_count; i++)
    {
        ins[i] = ImP12_Find(inputs[i]);
        if (!ins[i])
            return false;
        srvs[i] = ins[i]->srv;
    }
    for (unsigned i = 0; i < output_count; i++)
    {
        outs[i] = ImP12_Find(outputs[i]);
        if (!outs[i] || !outs[i]->uav.ptr)
            return false;       // Not a storage texture.
        uavs[i] = outs[i]->uav;
    }
    ImP12_Upload cb = {};
    if (constants_size)
    {
        if (!ImP12_Alloc((constants_size + 255u) & ~255u, 256, &cb))
            return false;
        memcpy(cb.cpu, constants, constants_size);
    }
    else if (!ImP12_Alloc(256, 256, &cb))
        return false;
    // Outputs already in the UAV state may have been written by an earlier dispatch this one depends on (a state
    // transition orders nothing there): conservative UAV barriers.
    D3D12_RESOURCE_BARRIER uav_barriers[8] = {};
    UINT uav_barrier_count = 0;
    for (unsigned i = 0; i < output_count; i++)
        if (outs[i]->cur == D3D12_RESOURCE_STATE_UNORDERED_ACCESS)
        {
            uav_barriers[uav_barrier_count].Type = D3D12_RESOURCE_BARRIER_TYPE_UAV;
            uav_barriers[uav_barrier_count++].UAV.pResource = outs[i]->res;
        }
    if (uav_barrier_count)
        list->ResourceBarrier(uav_barrier_count, uav_barriers);
    for (unsigned i = 0; i < input_count; i++)
        ImP12_Transition(list, *ins[i], D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE | D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
    for (unsigned i = 0; i < output_count; i++)
        ImP12_Transition(list, *outs[i], D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
    list->SetComputeRootSignature(g_P12.compute_rs);
    list->SetPipelineState(cs->pComputePSO);
    list->SetComputeRootConstantBufferView(0, cb.gpu);
    list->SetComputeRootDescriptorTable(1, ImP12_Table(srvs, 8));
    list->SetComputeRootDescriptorTable(2, ImP12_Table(uavs, 8));
    const bool timed = g_P12_Timer.on && g_P12_Timer.heap && g_P12_Timer.count + 2 <= g_P12_Timer.capacity;
    if (timed)
        list->EndQuery(g_P12_Timer.heap, D3D12_QUERY_TYPE_TIMESTAMP, (UINT)g_P12_Timer.count);
    list->Dispatch(groups_x, groups_y, groups_z);
    if (timed)
    {
        list->EndQuery(g_P12_Timer.heap, D3D12_QUERY_TYPE_TIMESTAMP, (UINT)g_P12_Timer.count + 1);
        g_P12_Timer.labels.push_back(cs->label);
        g_P12_Timer.count += 2;
    }
    return true;        // Textures keep their states for the next dispatch; resting states return at submission.
}

// The fence value of the work list the dispatch was submitted with, on the device generation it belongs to (as
// ImP12_Readback: after device loss or recreation the value says nothing about the dispatch).
struct ImPlatform_ComputeDispatch_t
{
    UINT64 fence;
    UINT64 generation;
};

IMPLATFORM_API ImPlatform_ComputeDispatch ImPlatform_DispatchComputeAsync(ImPlatform_Shader compute_shader, const ImTextureID* inputs,
                                               unsigned int input_count, const ImTextureID* outputs, unsigned int output_count,
                                               const void* constants, unsigned int constants_size, unsigned int groups_x,
                                               unsigned int groups_y, unsigned int groups_z)
{
    if (!ImPlatform_DispatchCompute(compute_shader, inputs, input_count, outputs, output_count, constants, constants_size,
                                    groups_x, groups_y, groups_z))
        return NULL;
    // Submitted now, not with the frame: the GPU starts on it at once, and its fence value is known.
    const UINT64 fence = ImP12_Flush();
    if (!fence)
        return NULL;
    ImPlatform_ComputeDispatch_t* dispatch = new ImPlatform_ComputeDispatch_t();
    dispatch->fence = fence;
    dispatch->generation = g_P12_Generation;
    return dispatch;
}

IMPLATFORM_API int ImPlatform_PollComputeDispatch(ImPlatform_ComputeDispatch dispatch)
{
    if (!dispatch || dispatch->generation != g_P12_Generation || !g_GfxData.pDevice || g_GfxData.pDevice->GetDeviceRemovedReason() != S_OK)
        return -1;
    return ImP12_Done(dispatch->fence) ? 1 : 0;
}

IMPLATFORM_API void ImPlatform_ReleaseComputeDispatch(ImPlatform_ComputeDispatch dispatch)
{
    delete dispatch;
}

IMPLATFORM_API void ImPlatform_GfxDebugGpuTimer(bool enable)
{
    ImP12_Timer& t = g_P12_Timer;
    t.on = enable;
    t.count = 0;
    t.labels.clear();
    if (!enable || t.heap || !g_GfxData.pDevice)
        return;
    D3D12_QUERY_HEAP_DESC qd = {};
    qd.Type = D3D12_QUERY_HEAP_TYPE_TIMESTAMP;
    qd.Count = (UINT)t.capacity;
    D3D12_HEAP_PROPERTIES hp = {};
    hp.Type = D3D12_HEAP_TYPE_READBACK;
    D3D12_RESOURCE_DESC rd = {};
    rd.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER;
    rd.Width = t.capacity * sizeof(UINT64);
    rd.Height = rd.DepthOrArraySize = rd.MipLevels = 1;
    rd.SampleDesc.Count = 1;
    rd.Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;
    if (FAILED(g_GfxData.pDevice->CreateQueryHeap(&qd, IID_PPV_ARGS(&t.heap)))
        || FAILED(g_GfxData.pDevice->CreateCommittedResource(&hp, D3D12_HEAP_FLAG_NONE, &rd, D3D12_RESOURCE_STATE_COPY_DEST, NULL, IID_PPV_ARGS(&t.buffer))))
    {
        if (t.heap) t.heap->Release();
        if (t.buffer) t.buffer->Release();
        t.heap = NULL;
        t.buffer = NULL;
        t.on = false;
    }
}

IMPLATFORM_API size_t ImPlatform_GfxDebugGpuTimings(ImPlatform_GpuTiming* out, size_t max)
{
    ImP12_Timer& t = g_P12_Timer;
    if (!t.heap || !t.count)
        return 0;
    ImP12_ReserveTransient(1);
    ID3D12GraphicsCommandList* list = ImP12_List();
    if (!list)
        return 0;
    list->ResolveQueryData(t.heap, D3D12_QUERY_TYPE_TIMESTAMP, 0, (UINT)t.count, t.buffer, 0);
    ImP12_Wait(ImP12_Flush());
    UINT64 freq = 1;
    g_GfxData.pCommandQueue->GetTimestampFrequency(&freq);
    const UINT64* ts = NULL;
    const D3D12_RANGE range = { 0, t.count * sizeof(UINT64) };
    size_t n = 0;
    t.returned.swap(t.labels);      // Returned labels stay valid; new dispatches start a fresh list.
    t.labels.clear();
    if (SUCCEEDED(t.buffer->Map(0, &range, (void**)&ts)))
    {
        for (size_t k = 0; k + 1 < t.count && n < max; k += 2, n++)
        {
            out[n].label = t.returned[k / 2].c_str();
            out[n].ms = (double)(ts[k + 1] - ts[k]) * 1000.0 / (double)freq;
        }
        const D3D12_RANGE none = { 0, 0 };
        t.buffer->Unmap(0, &none);
    }
    t.count = 0;        // Labels stay valid until the next call or ImPlatform_GfxDebugGpuTimer.
    return n;
}

// ---- Depth-tested drawing ---------------------------------------------------------------------------------------
IMPLATFORM_API bool ImPlatform_GfxDeviceLost(void)
{
    return g_GfxData.pDevice && g_GfxData.pDevice->GetDeviceRemovedReason() != S_OK;
}

IMPLATFORM_API bool ImPlatform_GfxDeviceReady(void)
{
    return g_P12_DeviceReady && g_GfxData.pDevice && g_GfxData.pDevice->GetDeviceRemovedReason() == S_OK;
}

IMPLATFORM_API bool ImPlatform_GfxDebugRemoveDevice(void)
{
    ID3D12Device5* d5 = NULL;
    if (!g_GfxData.pDevice || FAILED(g_GfxData.pDevice->QueryInterface(IID_PPV_ARGS(&d5))))
        return false;
    d5->RemoveDevice();
    d5->Release();
    return true;
}

// The renderer backend's shutdown destroys every platform window; the main window stays, with its platform data.
static void (*g_RecreatePlatformDestroy)(ImGuiViewport*) = nullptr;
static void ImPlatform_DestroySecondaryWindow(ImGuiViewport* viewport)
{
    if (viewport != ImGui::GetMainViewport() && g_RecreatePlatformDestroy)
        g_RecreatePlatformDestroy(viewport);
    else
        viewport->PlatformUserData = nullptr;   // Dear ImGui asserts that a destroyed window has none; the caller puts it back
}

IMPLATFORM_API bool ImPlatform_GfxRecreateDevice(void)
{
    // Everything recorded or owned on the old device goes first (a removed device completes its fences at once).
    g_P12_DeviceReady = false;      // Until the new device's InitGfx succeeds.
    ImPlatform_ReleaseRenderPasses();   // The backend's own program: an object left on the old device keeps it alive, and
                                        // no new device can be created on the adapter while a removed one is.
    ImPlatform_DX12_ReleaseAll();
    if (g_P12_Timer.heap) g_P12_Timer.heap->Release();
    if (g_P12_Timer.buffer) g_P12_Timer.buffer->Release();
    g_P12_Timer = ImP12_Timer();
    g_P12_Generation++;     // Outstanding readbacks of the old device now fail instead of reading the new fence.
    memset(g_P12_FrameFence, 0, sizeof(g_P12_FrameFence));     // The new device's fence starts over.
    g_P12_Frame++;          // Stream buffers of the old device's arena are of an earlier frame now.
    for (ImP12_Readback* r : g_P12_Readbacks)
    {
        r->buffer->Release();
        r->buffer = nullptr;
    }
    g_P12_Readbacks.clear();
    g_CurrentFrameCtx = NULL;
    ImGuiViewport* main_viewport = ImGui::GetMainViewport();
    void* platform_user_data = main_viewport->PlatformUserData;
    void* platform_handle = main_viewport->PlatformHandle;
    void* platform_handle_raw = main_viewport->PlatformHandleRaw;
    ImGuiPlatformIO& platform_io = ImGui::GetPlatformIO();
    g_RecreatePlatformDestroy = platform_io.Platform_DestroyWindow;
    platform_io.Platform_DestroyWindow = ImPlatform_DestroySecondaryWindow;
    ImGui_ImplDX12_Shutdown();
    platform_io.Platform_DestroyWindow = g_RecreatePlatformDestroy;
    main_viewport->PlatformUserData = platform_user_data;
    main_viewport->PlatformHandle = platform_handle;
    main_viewport->PlatformHandleRaw = platform_handle_raw;
#ifdef IMGUI_HAS_VIEWPORT
    g_OriginalRendererRenderWindow = nullptr;   // ImPlatform_GfxViewportPost wraps the new backend's callback again.
#endif
    ImPlatform_Gfx_CleanupDevice_DX12(&g_GfxData);
    g_GfxData = ImPlatform_GfxData_DX12();      // Frame fences restart from zero with the new fence.
    return ImPlatform_InitGfxAPI() && ImPlatform_InitGfx();
}

IMPLATFORM_API void ImPlatform_GfxDebugSetMemoryLimit(size_t bytes)
{
    g_P12_DebugMemoryLimit = bytes;
}

IMPLATFORM_API void ImPlatform_GfxDebugFailTextureStep(int step)
{
    g_P12_DebugFailStep = step;
}

IMPLATFORM_API const char* ImPlatform_GfxAdapterName(void)
{
    return g_P12_AdapterName;
}

IMPLATFORM_API void ImPlatform_GfxDebugLiveCounts(size_t* resources, size_t* descriptors)
{
    if (g_P12.ready)
    {
        ImP12_Wait(ImP12_Flush());
        WaitForPendingOperations();
        for (ImP12_Release& r : g_P12.pending_releases)
            g_P12.releases.push_back(r);
        g_P12.pending_releases.clear();
        ImP12_ProcessReleases();
    }
    if (resources)
        *resources = g_P12.live_resources;
    if (descriptors)
        *descriptors = (size_t)(g_SrvDescHeapAlloc.FreeIndicesCapacity - g_SrvDescHeapAlloc.FreeIndicesCount)
                     + (g_P12.cpu_srv.capacity - g_P12.cpu_srv.free_list.size()) + (g_P12.rtv.capacity - g_P12.rtv.free_list.size())
                     + (g_P12.dsv.capacity - g_P12.dsv.free_list.size());
}

IMPLATFORM_API bool ImPlatform_SupportsDepthDraw(void) { return true; }

// The input layout of a vertex buffer's attributes. A semantic ending in digits gives its index ("TEXCOORD1" -> TEXCOORD,
// 1); otherwise attributes sharing a semantic name are numbered in order, as the Direct3D 11 backend does. 'names' holds
// the strings 'layout' points to.
static void ImP12_InputLayout(const ImPlatform_BufferData_DX12* vb, std::vector<std::pair<std::string, UINT>>& names,
                              std::vector<D3D12_INPUT_ELEMENT_DESC>& layout)
{
    names.clear();
    layout.clear();
    for (size_t i = 0; i < vb->attributes.size(); i++)
    {
        std::string s = vb->semantics[i];
        UINT index = 0;
        while (!s.empty() && s.back() >= '0' && s.back() <= '9')
            s.pop_back();
        if (s.size() < vb->semantics[i].size())
            index = (UINT)atoi(vb->semantics[i].c_str() + s.size());
        else
            for (size_t j = 0; j < i; j++)
                index += vb->semantics[j] == vb->semantics[i] ? 1u : 0u;
        names.push_back({ s, index });
    }
    for (size_t i = 0; i < vb->attributes.size(); i++)
    {
        DXGI_FORMAT f = DXGI_FORMAT_R32G32B32_FLOAT;
        switch (vb->attributes[i].format)
        {
        case ImPlatform_VertexFormat_Float: f = DXGI_FORMAT_R32_FLOAT; break;
        case ImPlatform_VertexFormat_Float2: f = DXGI_FORMAT_R32G32_FLOAT; break;
        case ImPlatform_VertexFormat_Float3: f = DXGI_FORMAT_R32G32B32_FLOAT; break;
        case ImPlatform_VertexFormat_Float4: f = DXGI_FORMAT_R32G32B32A32_FLOAT; break;
        case ImPlatform_VertexFormat_UByte4: f = DXGI_FORMAT_R8G8B8A8_UINT; break;
        case ImPlatform_VertexFormat_UByte4N: f = DXGI_FORMAT_R8G8B8A8_UNORM; break;
        default: break;
        }
        layout.push_back({ names[i].first.c_str(), names[i].second, f, 0, vb->attributes[i].offset, D3D12_INPUT_CLASSIFICATION_PER_VERTEX_DATA, 0 });
    }
}

IMPLATFORM_API bool ImPlatform_DrawMesh(const ImPlatform_DrawMeshDesc* desc)
{
    if (!desc || !desc->program || !desc->vertices || !desc->indices || desc->texture_count > 4 || (desc->texture_count && !desc->textures)
        || !g_P12.active_rt)
        return false;
    ImPlatform_ShaderProgramData_DX12* prog = (ImPlatform_ShaderProgramData_DX12*)desc->program;
    ImPlatform_BufferData_DX12* vb = (ImPlatform_BufferData_DX12*)desc->vertices;
    ImPlatform_BufferData_DX12* ib = (ImPlatform_BufferData_DX12*)desc->indices;
    if (!prog->pVSBlob || !prog->pPSBlob || vb->is_index || !ib->is_index || desc->index_count > ib->ib_desc.index_count
        || !ImP12_BufferDrawn(vb) || !ImP12_BufferDrawn(ib))
        return false;
    ImP12_ReserveTransient(4);
    ID3D12GraphicsCommandList* list = ImP12_List();
    if (!list)
        return false;
    // Pipeline per (layout, target format, depth, blend, cull), owned by the program: released with it, so a pipeline
    // never outlives its program or the device the program was created on.
    ImP12_Texture& rt = *g_P12.active_rt;
    char key[256];
    snprintf(key, sizeof(key), "%u|%d|%d%d%d%d|%d", vb->vb_desc.vertex_stride, (int)rt.format, desc->depth_test, desc->depth_write,
             desc->alpha_blend, desc->cull_back, rt.dsv.ptr != 0);
    std::string k = key;
    for (size_t i = 0; i < vb->attributes.size(); i++)     // The whole input layout: format, offset and semantic.
        k += "|" + std::to_string((int)vb->attributes[i].format) + ":" + std::to_string(vb->attributes[i].offset) + ":" + vb->semantics[i];
    ID3D12PipelineState*& pso = prog->meshPSOs[k];
    if (!pso)
    {
        std::vector<D3D12_INPUT_ELEMENT_DESC> layout;
        std::vector<std::pair<std::string, UINT>> names;
        ImP12_InputLayout(vb, names, layout);
        D3D12_GRAPHICS_PIPELINE_STATE_DESC pd = {};
        pd.pRootSignature = g_P12.graphics_rs;
        pd.VS = { prog->pVSBlob->GetBufferPointer(), prog->pVSBlob->GetBufferSize() };
        pd.PS = { prog->pPSBlob->GetBufferPointer(), prog->pPSBlob->GetBufferSize() };
        pd.InputLayout = { layout.data(), (UINT)layout.size() };
        pd.PrimitiveTopologyType = D3D12_PRIMITIVE_TOPOLOGY_TYPE_TRIANGLE;
        pd.NumRenderTargets = 1;
        pd.RTVFormats[0] = rt.format;
        pd.DSVFormat = rt.dsv.ptr ? DXGI_FORMAT_D32_FLOAT : DXGI_FORMAT_UNKNOWN;
        pd.SampleDesc.Count = 1;
        pd.SampleMask = UINT_MAX;
        pd.RasterizerState.FillMode = D3D12_FILL_MODE_SOLID;
        pd.RasterizerState.CullMode = desc->cull_back ? D3D12_CULL_MODE_BACK : D3D12_CULL_MODE_NONE;
        pd.RasterizerState.FrontCounterClockwise = TRUE;
        pd.RasterizerState.DepthClipEnable = TRUE;
        D3D12_RENDER_TARGET_BLEND_DESC& b = pd.BlendState.RenderTarget[0];
        b.BlendEnable = desc->alpha_blend;
        b.SrcBlend = D3D12_BLEND_SRC_ALPHA;
        b.DestBlend = D3D12_BLEND_INV_SRC_ALPHA;
        b.BlendOp = D3D12_BLEND_OP_ADD;
        b.SrcBlendAlpha = D3D12_BLEND_ONE;
        b.DestBlendAlpha = D3D12_BLEND_INV_SRC_ALPHA;
        b.BlendOpAlpha = D3D12_BLEND_OP_ADD;
        b.LogicOp = D3D12_LOGIC_OP_NOOP;
        b.RenderTargetWriteMask = D3D12_COLOR_WRITE_ENABLE_ALL;
        pd.DepthStencilState.DepthEnable = rt.dsv.ptr && (desc->depth_test || desc->depth_write);
        pd.DepthStencilState.DepthWriteMask = desc->depth_write ? D3D12_DEPTH_WRITE_MASK_ALL : D3D12_DEPTH_WRITE_MASK_ZERO;
        pd.DepthStencilState.DepthFunc = desc->depth_test ? D3D12_COMPARISON_FUNC_LESS_EQUAL : D3D12_COMPARISON_FUNC_ALWAYS;
        if (FAILED(g_GfxData.pDevice->CreateGraphicsPipelineState(&pd, IID_PPV_ARGS(&pso))))
        {
            pso = NULL;
            prog->meshPSOs.erase(k);
            return false;
        }
    }
    ImP12_Upload vcb = {}, pcb = {};
    if (!ImP12_Alloc((std::max)(256u, (desc->vs_constants_size + 255u) & ~255u), 256, &vcb) || !ImP12_Alloc((std::max)(256u, (desc->ps_constants_size + 255u) & ~255u), 256, &pcb))
        return false;
    if (desc->vs_constants_size)
        memcpy(vcb.cpu, desc->vs_constants, desc->vs_constants_size);
    if (desc->ps_constants_size)
        memcpy(pcb.cpu, desc->ps_constants, desc->ps_constants_size);
    D3D12_CPU_DESCRIPTOR_HANDLE srvs[4] = { g_P12.null_srv, g_P12.null_srv, g_P12.null_srv, g_P12.null_srv };
    for (unsigned i = 0; i < desc->texture_count; i++)
    {
        ImP12_Texture* t = ImP12_Find(desc->textures[i]);
        if (!t || t == &rt)
            return false;
        ImP12_Transition(list, *t, D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE | D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
        srvs[i] = t->srv;
    }
    list->SetGraphicsRootSignature(g_P12.graphics_rs);
    list->SetPipelineState(pso);
    list->SetGraphicsRootConstantBufferView(0, vcb.gpu);
    list->SetGraphicsRootConstantBufferView(1, pcb.gpu);
    list->SetGraphicsRootDescriptorTable(2, ImP12_Table(srvs, 4));
    D3D12_VERTEX_BUFFER_VIEW vbv = { vb->mem.gpu, (UINT)vb->size, vb->vb_desc.vertex_stride };
    D3D12_INDEX_BUFFER_VIEW ibv = { ib->mem.gpu, (UINT)ib->size,
                                    ib->ib_desc.format == ImPlatform_IndexFormat_UInt16 ? DXGI_FORMAT_R16_UINT : DXGI_FORMAT_R32_UINT };
    list->IASetVertexBuffers(0, 1, &vbv);
    list->IASetIndexBuffer(&ibv);
    list->IASetPrimitiveTopology(D3D_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
    list->DrawIndexedInstanced(desc->index_count, 1, 0, 0, 0);
    return true;
}

// Releases everything the resource layer still holds (after the GPU is idle, at shutdown).
static void ImPlatform_DX12_ReleaseAll()
{
    if (!g_P12.ready)
        return;
    ImP12_ReleaseReadbackPool();        // Pooled buffers' copies completed before reuse; idle by now.
    for (ImP12_Release& r : g_P12.pending_releases)
        g_P12.releases.push_back(r);
    g_P12.pending_releases.clear();
    for (ImP12_Release& r : g_P12.releases)
        r.fence = 0;
    ImP12_ProcessReleases();
    for (auto& kv : g_P12.textures)
    {
        if (kv.second.res) kv.second.res->Release();
        if (kv.second.depth) kv.second.depth->Release();
    }
    g_P12.textures.clear();
    for (auto& p : g_P12.pages)
        p.res->Release();
    g_P12.pages.clear();
    for (auto& p : g_P12.frame_pages)
        p.res->Release();
    g_P12.frame_pages.clear();
    for (auto& a : g_P12.allocators)
        if (a) a->Release();
    if (g_P12.list) g_P12.list->Release();
    if (g_P12.transient) g_P12.transient->Release();
    for (ImP12_Simple_Alloc* h : { &g_P12.cpu_srv, &g_P12.rtv, &g_P12.dsv })
        if (h->heap) h->heap->Release();
    if (g_P12.compute_rs) g_P12.compute_rs->Release();
    if (g_P12.graphics_rs) g_P12.graphics_rs->Release();
    g_P12 = ImP12_State();
}

// ---- Direct draws from draw callbacks ----------------------------------------------------------------------------
// Draw callbacks record on Dear ImGui's command list (its render state): render targets pushed there, quads and indexed
// draws with custom shaders, constants pushed for them. Their upload memory is fenced per frame (ImP12_EndFrameUploads).
// The work list runs before the frame's lists and leaves every texture in its resting state, so the barriers recorded here
// start from it and return to it.
struct ImP12_Target
{
    ID3D12Resource* res;
    D3D12_RESOURCE_STATES state;        // While the frame's list draws into it.
    D3D12_CPU_DESCRIPTOR_HANDLE rtv;
    UINT w, h;
    ImP12_Texture* tex;                 // Null for the back buffer.
};
static ImVector<ImP12_Texture*> g_P12_PushedTargets;
static ImPlatform_BufferData_DX12* g_P12_VertexBuffer = NULL;
static ImPlatform_BufferData_DX12* g_P12_IndexBuffer = NULL;

// The target draw callbacks render into: the render target pushed last, the running render pass, or the main viewport's
// back buffer. False inside a secondary viewport, whose back buffer belongs to the ImGui backend.
static bool ImP12_CurrentTarget(ImP12_Target* out)
{
    if (!g_P12_PushedTargets.empty())
    {
        ImP12_Texture* t = g_P12_PushedTargets.back();
        *out = { t->res, D3D12_RESOURCE_STATE_RENDER_TARGET, t->rtv, t->w, t->h, t };
        return true;
    }
    if (g_PassRunning)
    {
        *out = { g_PassRunning->res, g_PassRunning->cur, g_PassRunning->rtv, g_PassRunning->w, g_PassRunning->h, g_PassRunning };
        return true;
    }
    const bool rendering = ImGui::GetPlatformIO().Renderer_RenderState != NULL;
    if (!g_GfxData.pSwapChain || (rendering && g_CurrentDrawData && g_CurrentDrawData->OwnerViewport != NULL
                                  && g_CurrentDrawData->OwnerViewport != ImGui::GetMainViewport()))
        return false;
    ImP12_Texture* ui = g_HdrUi ? ImP12_Find(g_HdrUi) : NULL;
    if (ui)
    {
        *out = { ui->res, D3D12_RESOURCE_STATE_RENDER_TARGET, ui->rtv, ui->w, ui->h, NULL };
        return true;
    }
    const UINT back = g_GfxData.pSwapChain->GetCurrentBackBufferIndex();
    ID3D12Resource* res = g_GfxData.pRenderTargetResource[back];
    const D3D12_RESOURCE_DESC desc = res->GetDesc();
    *out = { res, D3D12_RESOURCE_STATE_RENDER_TARGET, g_GfxData.renderTargetDescriptor[back], (UINT)desc.Width, desc.Height, NULL };
    return true;
}

static DXGI_FORMAT ImP12_CurrentTargetFormat()
{
    ImP12_Target target;
    return ImP12_CurrentTarget(&target) ? target.res->GetDesc().Format : DXGI_FORMAT_UNKNOWN;
}

static bool ImP12_PushedTargetSize(UINT* width, UINT* height)
{
    if (g_P12_PushedTargets.empty())
        return false;
    *width = g_P12_PushedTargets.back()->w;
    *height = g_P12_PushedTargets.back()->h;
    return true;
}

static void ImP12_Barrier(ID3D12GraphicsCommandList* list, ID3D12Resource* res, D3D12_RESOURCE_STATES from, D3D12_RESOURCE_STATES to)
{
    if (from == to)
        return;
    D3D12_RESOURCE_BARRIER b = {};
    b.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
    b.Transition.pResource = res;
    b.Transition.Subresource = D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES;
    b.Transition.StateBefore = from;
    b.Transition.StateAfter = to;
    list->ResourceBarrier(1, &b);
}

static void ImP12_SetTarget(ID3D12GraphicsCommandList* list, const ImP12_Target& t)
{
    list->OMSetRenderTargets(1, &t.rtv, FALSE, NULL);
    const D3D12_VIEWPORT vp = { 0.0f, 0.0f, (float)t.w, (float)t.h, 0.0f, 1.0f };
    const D3D12_RECT sc = { 0, 0, (LONG)t.w, (LONG)t.h };
    list->RSSetViewports(1, &vp);
    list->RSSetScissorRects(1, &sc);
}

static ID3D12GraphicsCommandList* ImP12_CallbackList()
{
    ImGui_ImplDX12_RenderState* render_state = (ImGui_ImplDX12_RenderState*)ImGui::GetPlatformIO().Renderer_RenderState;
    return render_state ? render_state->CommandList : NULL;
}

// shortcut: render targets are pushed from draw callbacks only (Dear ImGui's command list records them); outside one this
// returns false. Recording them on the work list as well would serve frame-less use.
IMPLATFORM_API bool ImPlatform_PushRenderTarget(ImTextureID texture, bool clear)
{
    ID3D12GraphicsCommandList* list = ImP12_CallbackList();
    ImP12_Texture* t = ImP12_Find(texture);
    ImP12_Target current;
    if (!list || !t || !t->rtv.ptr || (t->format != DXGI_FORMAT_R8G8B8A8_UNORM && t->format != DXGI_FORMAT_R16G16B16A16_FLOAT)
        || t == g_PassRunning || g_P12_PushedTargets.contains(t)
        || !ImP12_CurrentTarget(&current))
        return false;
    ImP12_Barrier(list, t->res, t->rest, D3D12_RESOURCE_STATE_RENDER_TARGET);
    if (clear)
    {
        const float transparent[4] = { 0, 0, 0, 0 };
        list->ClearRenderTargetView(t->rtv, transparent, 0, NULL);
    }
    g_P12_PushedTargets.push_back(t);
    ImP12_Target pushed;
    ImP12_CurrentTarget(&pushed);
    ImP12_SetTarget(list, pushed);
    return true;
}

IMPLATFORM_API void ImPlatform_PopRenderTarget(void)
{
    ID3D12GraphicsCommandList* list = ImP12_CallbackList();
    if (!list || g_P12_PushedTargets.empty())
        return;
    ImP12_Texture* t = g_P12_PushedTargets.back();
    g_P12_PushedTargets.pop_back();
    ImP12_Barrier(list, t->res, D3D12_RESOURCE_STATE_RENDER_TARGET, t->rest);
    ImP12_Target current;
    if (ImP12_CurrentTarget(&current))
        ImP12_SetTarget(list, current);     // Dear ImGui sets the scissor of each of its draws again.
}

// From a draw callback: copies the target being drawn (a pushed render target, a render pass's texture or the main
// viewport's back buffer) into 'dst' on ImGui's command list, then returns both to their states.
// shortcut: secondary viewports' targets are not copied (returns false), add them when a backdrop needs one there.
IMPLATFORM_API bool ImPlatform_CopyCurrentTarget(ImTextureID dst_id, int src_x, int src_y, int w, int h, int dst_x, int dst_y)
{
    ID3D12GraphicsCommandList* list = ImP12_CallbackList();
    ImP12_Texture* dst = ImP12_Find(dst_id);
    ImP12_Target src;
    if (!list || !dst || dst->format != DXGI_FORMAT_R8G8B8A8_UNORM || !ImP12_CurrentTarget(&src) || src.tex == dst
        || src.res->GetDesc().Format != DXGI_FORMAT_R8G8B8A8_UNORM)
        return false;
    // Clipped to both textures.
    if (src_x < 0) { dst_x -= src_x; w += src_x; src_x = 0; }
    if (src_y < 0) { dst_y -= src_y; h += src_y; src_y = 0; }
    if (dst_x < 0) { src_x -= dst_x; w += dst_x; dst_x = 0; }
    if (dst_y < 0) { src_y -= dst_y; h += dst_y; dst_y = 0; }
    const int max_w = (int)src.w - src_x < (int)dst->w - dst_x ? (int)src.w - src_x : (int)dst->w - dst_x;
    const int max_h = (int)src.h - src_y < (int)dst->h - dst_y ? (int)src.h - src_y : (int)dst->h - dst_y;
    if (w > max_w) w = max_w;
    if (h > max_h) h = max_h;
    if (w <= 0 || h <= 0)
        return false;

    ImP12_Barrier(list, src.res, src.state, D3D12_RESOURCE_STATE_COPY_SOURCE);
    ImP12_Barrier(list, dst->res, dst->rest, D3D12_RESOURCE_STATE_COPY_DEST);
    D3D12_TEXTURE_COPY_LOCATION to = {}, from = {};
    to.pResource = dst->res;
    to.Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX;
    from.pResource = src.res;
    from.Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX;
    const D3D12_BOX box = { (UINT)src_x, (UINT)src_y, 0, (UINT)(src_x + w), (UINT)(src_y + h), 1 };
    list->CopyTextureRegion(&to, (UINT)dst_x, (UINT)dst_y, 0, &from, &box);
    ImP12_Barrier(list, dst->res, D3D12_RESOURCE_STATE_COPY_DEST, dst->rest);
    ImP12_Barrier(list, src.res, D3D12_RESOURCE_STATE_COPY_SOURCE, src.state);
    return true;
}

IMPLATFORM_API void ImPlatform_GetCurrentTargetSize(unsigned int* width, unsigned int* height)
{
    ImP12_Target t;
    const bool ok = ImP12_CurrentTarget(&t);
    if (width) *width = ok ? t.w : 0;
    if (height) *height = ok ? t.h : 0;
}

// A copy of a program's parameters for one bind, in upload memory kept until the frame completes (0 when out of memory).
static UINT64 ImP12_FrameConstants(const void* data, size_t size)
{
    ImP12_Upload up = {};
    if (!data || size == 0 || !ImP12_Alloc((std::max)((UINT64)256, ((UINT64)size + 255) & ~(UINT64)255), 256, &up, true))
        return 0;
    memcpy(up.cpu, data, size);
    return up.gpu;
}

// b1 for the draws that follow in this draw callback, and for Dear ImGui's draws after it until a program is bound again
// (as the Direct3D 11 backend leaves it bound). The handle needs no release: the copy lives until the frame completes.
IMPLATFORM_API void* ImPlatform_PushShaderConstants(const void* data, unsigned int size)
{
    ID3D12GraphicsCommandList* list = ImP12_CallbackList();
    ImP12_Upload up = {};
    if (!list || !data || size == 0 || !ImP12_Alloc((std::max)(256u, (size + 255u) & ~255u), 256, &up, true))
        return nullptr;
    memcpy(up.cpu, data, size);
    g_P12_PushedConstants = up.gpu;
    if (g_P12_Program)
        ImP12_BindProgram(list, g_P12_Program, g_CurrentDrawData ? g_CurrentDrawData : ImGui::GetDrawData(), 0);
    return (void*)(uintptr_t)up.gpu;
}

IMPLATFORM_API void ImPlatform_PopShaderConstants(void* handle)
{
    if (handle && (UINT64)(uintptr_t)handle == g_P12_PushedConstants)
        g_P12_PushedConstants = 0;
}

// Draws dst_rect (current target pixels) with the program, t0 its slot 0 texture, into the current target.
IMPLATFORM_API void ImPlatform_DrawQuadNow(ImPlatform_ShaderProgram program, ImVec4 dst_rect, ImVec4 uv_rect)
{
    ImPlatform_ShaderProgramData_DX12* program_data = (ImPlatform_ShaderProgramData_DX12*)program;
    ID3D12GraphicsCommandList* list = ImP12_CallbackList();
    ImP12_Target target;
    ImP12_Upload up = {};
    if (!program_data || !program_data->pPSO || !list || !ImP12_CurrentTarget(&target)
        || !ImP12_Alloc(4 * sizeof(ImDrawVert) + 6 * sizeof(UINT16), 16, &up, true))
        return;
    ImDrawVert* v = (ImDrawVert*)up.cpu;
    const ImU32 white = IM_COL32_WHITE;
    v[0].pos = ImVec2(dst_rect.x, dst_rect.y); v[0].uv = ImVec2(uv_rect.x, uv_rect.y); v[0].col = white;
    v[1].pos = ImVec2(dst_rect.z, dst_rect.y); v[1].uv = ImVec2(uv_rect.z, uv_rect.y); v[1].col = white;
    v[2].pos = ImVec2(dst_rect.z, dst_rect.w); v[2].uv = ImVec2(uv_rect.z, uv_rect.w); v[2].col = white;
    v[3].pos = ImVec2(dst_rect.x, dst_rect.w); v[3].uv = ImVec2(uv_rect.x, uv_rect.w); v[3].col = white;
    const UINT16 indices[6] = { 0, 1, 2, 0, 2, 3 };
    memcpy(up.cpu + 4 * sizeof(ImDrawVert), indices, sizeof(indices));

    ImP12_BindProgram(list, program_data, g_CurrentDrawData ? g_CurrentDrawData : ImGui::GetDrawData(), 0);
    // b0 in the target's pixels, as the Direct3D 11 backend projects it
    const float R = (float)target.w, B = (float)target.h;
    const float mvp[4][4] =
    {
        { 2.0f / R, 0.0f,      0.0f, 0.0f },
        { 0.0f,     -2.0f / B, 0.0f, 0.0f },
        { 0.0f,     0.0f,      0.5f, 0.0f },
        { -1.0f,    1.0f,      0.5f, 1.0f },
    };
    list->SetGraphicsRoot32BitConstants(0, 16, mvp, 0);
    const D3D12_VERTEX_BUFFER_VIEW vbv = { up.gpu, 4 * sizeof(ImDrawVert), sizeof(ImDrawVert) };
    const D3D12_INDEX_BUFFER_VIEW ibv = { up.gpu + 4 * sizeof(ImDrawVert), sizeof(indices), DXGI_FORMAT_R16_UINT };
    list->IASetVertexBuffers(0, 1, &vbv);
    list->IASetIndexBuffer(&ibv);
    list->IASetPrimitiveTopology(D3D_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
    list->DrawIndexedInstanced(6, 1, 0, 0, 0);
}

IMPLATFORM_API void ImPlatform_BindVertexBuffer(ImPlatform_VertexBuffer vertex_buffer) { g_P12_VertexBuffer = (ImPlatform_BufferData_DX12*)vertex_buffer; }
IMPLATFORM_API void ImPlatform_BindIndexBuffer(ImPlatform_IndexBuffer index_buffer) { g_P12_IndexBuffer = (ImPlatform_BufferData_DX12*)index_buffer; }
IMPLATFORM_API void ImPlatform_BindBuffers(ImPlatform_VertexBuffer vertex_buffer, ImPlatform_IndexBuffer index_buffer)
{
    ImPlatform_BindVertexBuffer(vertex_buffer);
    ImPlatform_BindIndexBuffer(index_buffer);
}

// Draws the bound buffers inside a draw callback with the program bound last there (ImPlatform_BeginCustomShader,
// ImPlatform_BeginCustomShader_Render, ImPlatform_SetShaderTexture) and its blending, into the current target. The
// pipeline for the buffer's vertex layout is created on first use and kept by the program. primitive_type: 0 triangles,
// 1 lines, 2 points. Offline drawing into a render texture uses ImPlatform_DrawMesh.
IMPLATFORM_API void ImPlatform_DrawIndexed(unsigned int primitive_type, unsigned int index_count, unsigned int start_index)
{
    ImPlatform_ShaderProgramData_DX12* prog = g_P12_Program;
    ImPlatform_BufferData_DX12* vb = g_P12_VertexBuffer;
    ImPlatform_BufferData_DX12* ib = g_P12_IndexBuffer;
    ID3D12GraphicsCommandList* list = ImP12_CallbackList();
    if (!list || !prog || !prog->pVSBlob || !prog->pPSBlob || !vb || vb->is_index || !ib || !ib->is_index || primitive_type > 2
        || start_index > ib->ib_desc.index_count)
        return;
    if (index_count == 0)
        index_count = ib->ib_desc.index_count - start_index;    // The rest of the buffer
    if ((UINT64)start_index + index_count > ib->ib_desc.index_count || !ImP12_BufferDrawn(vb) || !ImP12_BufferDrawn(ib))
        return;
    DXGI_FORMAT format = ImP12_CurrentTargetFormat();
    if (format == DXGI_FORMAT_UNKNOWN)
        format = DXGI_FORMAT_R8G8B8A8_UNORM;
    std::string key = "callback|" + std::to_string(prog->blend) + "|" + std::to_string(primitive_type) + "|" + std::to_string(vb->vb_desc.vertex_stride)
                    + "|" + std::to_string((int)format);
    for (size_t i = 0; i < vb->attributes.size(); i++)
        key += "|" + std::to_string((int)vb->attributes[i].format) + ":" + std::to_string(vb->attributes[i].offset) + ":" + vb->semantics[i];
    ID3D12PipelineState*& pso = prog->meshPSOs[key];
    if (!pso)
    {
        std::vector<D3D12_INPUT_ELEMENT_DESC> layout;
        std::vector<std::pair<std::string, UINT>> names;
        ImP12_InputLayout(vb, names, layout);
        D3D12_GRAPHICS_PIPELINE_STATE_DESC pd = {};
        pd.pRootSignature = prog->pRootSignature;
        pd.VS = { prog->pVSBlob->GetBufferPointer(), prog->pVSBlob->GetBufferSize() };
        pd.PS = { prog->pPSBlob->GetBufferPointer(), prog->pPSBlob->GetBufferSize() };
        pd.InputLayout = { layout.data(), (UINT)layout.size() };
        const D3D12_PRIMITIVE_TOPOLOGY_TYPE types[3] = { D3D12_PRIMITIVE_TOPOLOGY_TYPE_TRIANGLE, D3D12_PRIMITIVE_TOPOLOGY_TYPE_LINE,
                                                         D3D12_PRIMITIVE_TOPOLOGY_TYPE_POINT };
        pd.PrimitiveTopologyType = types[primitive_type];
        pd.NumRenderTargets = 1;
        pd.RTVFormats[0] = format;
        pd.SampleDesc.Count = 1;
        pd.SampleMask = UINT_MAX;
        pd.RasterizerState.FillMode = D3D12_FILL_MODE_SOLID;
        pd.RasterizerState.CullMode = D3D12_CULL_MODE_NONE;
        pd.RasterizerState.DepthClipEnable = TRUE;
        ImP12_ProgramBlend(pd.BlendState.RenderTarget[0], prog->blend);
        if (FAILED(g_GfxData.pDevice->CreateGraphicsPipelineState(&pd, IID_PPV_ARGS(&pso))))
        {
            pso = NULL;
            prog->meshPSOs.erase(key);
            return;
        }
    }
    ImP12_BindProgram(list, prog, g_CurrentDrawData ? g_CurrentDrawData : ImGui::GetDrawData(), 0);
    list->SetPipelineState(pso);
    const D3D12_VERTEX_BUFFER_VIEW vbv = { vb->mem.gpu, (UINT)vb->size, vb->vb_desc.vertex_stride };
    const D3D12_INDEX_BUFFER_VIEW ibv = { ib->mem.gpu, (UINT)ib->size,
                                          ib->ib_desc.format == ImPlatform_IndexFormat_UInt16 ? DXGI_FORMAT_R16_UINT : DXGI_FORMAT_R32_UINT };
    list->IASetVertexBuffers(0, 1, &vbv);
    list->IASetIndexBuffer(&ibv);
    const D3D_PRIMITIVE_TOPOLOGY topologies[3] = { D3D_PRIMITIVE_TOPOLOGY_TRIANGLELIST, D3D_PRIMITIVE_TOPOLOGY_LINELIST, D3D_PRIMITIVE_TOPOLOGY_POINTLIST };
    list->IASetPrimitiveTopology(topologies[primitive_type]);
    list->DrawIndexedInstanced(index_count, 1, start_index, 0, 0);
}

// ============================================================================
// HDR output - DirectX 12 Implementation
// ============================================================================

static void ImPlatform_DX12_CreateHdrPlanes(UINT width, UINT height)
{
    ImPlatform_TextureDesc desc = ImPlatform_TextureDesc_Default(width, height);
    desc.format = ImPlatform_PixelFormat_RGBA8;
    g_HdrUi = ImPlatform_CreateRenderTexture(&desc);
    desc.format = ImPlatform_PixelFormat_RGBA16F;
    g_HdrContent = ImPlatform_CreateRenderTexture(&desc);
}

static void ImPlatform_DX12_DestroyHdrPlanes()
{
    if (g_HdrUi)      ImPlatform_DestroyTexture(g_HdrUi);
    if (g_HdrContent) ImPlatform_DestroyTexture(g_HdrContent);
    g_HdrUi = g_HdrContent = 0;
}

// The swap chain's format for an output: 8-bit for Off and SDR
static DXGI_FORMAT ImPlatform_DX12_HdrFormat(ImPlatform_HdrOutput output)
{
    return output == ImPlatform_HdrOutput_HDR10 ? DXGI_FORMAT_R10G10B10A2_UNORM
         : output == ImPlatform_HdrOutput_scRGB ? DXGI_FORMAT_R16G16B16A16_FLOAT : DXGI_FORMAT_R8G8B8A8_UNORM;
}

// The final pass: root constants b0 (ImPlatform_HdrConstants), t0 the content plane, t1 the UI plane, one pipeline for
// the swap chain's format
static bool ImPlatform_DX12_CreateHdrPass(DXGI_FORMAT format)
{
    ID3D12Device* device = g_GfxData.pDevice;
    if (!g_HdrRoot)
    {
        D3D12_DESCRIPTOR_RANGE ranges[2] = {};
        D3D12_ROOT_PARAMETER params[3] = {};
        params[0].ParameterType = D3D12_ROOT_PARAMETER_TYPE_32BIT_CONSTANTS;
        params[0].Constants.ShaderRegister = 0;
        params[0].Constants.Num32BitValues = sizeof(ImPlatform_HdrConstants) / 4;
        params[0].ShaderVisibility = D3D12_SHADER_VISIBILITY_PIXEL;
        for (UINT i = 0; i < 2; i++)
        {
            ranges[i].RangeType = D3D12_DESCRIPTOR_RANGE_TYPE_SRV;
            ranges[i].NumDescriptors = 1;
            ranges[i].BaseShaderRegister = i;
            params[1 + i].ParameterType = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE;
            params[1 + i].DescriptorTable.NumDescriptorRanges = 1;
            params[1 + i].DescriptorTable.pDescriptorRanges = &ranges[i];
            params[1 + i].ShaderVisibility = D3D12_SHADER_VISIBILITY_PIXEL;
        }
        D3D12_ROOT_SIGNATURE_DESC desc = {};
        desc.NumParameters = 3;
        desc.pParameters = params;
        ID3DBlob* blob = NULL;
        ID3DBlob* errors = NULL;
        if (SUCCEEDED(D3D12SerializeRootSignature(&desc, D3D_ROOT_SIGNATURE_VERSION_1, &blob, &errors)))
            device->CreateRootSignature(0, blob->GetBufferPointer(), blob->GetBufferSize(), IID_PPV_ARGS(&g_HdrRoot));
        if (blob)   blob->Release();
        if (errors) errors->Release();
        if (!g_HdrRoot)
            return false;
    }
    if (g_HdrPSO && g_HdrPSOFormat == format)
        return true;
    if (g_HdrPSO)
        ImPlatform_DX12_DeferRelease(g_HdrPSO);     // Frames in flight may still draw with it
    g_HdrPSO = NULL;
    const char* source = ImPlatform_Hdr_HLSL();
    const char* entries[2] = { "vs_main", "ps_main" };
    const char* targets[2] = { "vs_5_0", "ps_5_0" };
    ID3DBlob* code[2] = {};
    for (int i = 0; i < 2; i++)
    {
        ID3DBlob* errors = NULL;
        D3DCompile(source, strlen(source), "ImPlatform_hdr", NULL, NULL, entries[i], targets[i], 0, 0, &code[i], &errors);
        if (errors)
        {
            fprintf(stderr, "[ImPlatform HDR] %s\n", (const char*)errors->GetBufferPointer());
            errors->Release();
        }
    }
    if (code[0] && code[1])
    {
        D3D12_GRAPHICS_PIPELINE_STATE_DESC pd = {};
        pd.pRootSignature = g_HdrRoot;
        pd.VS = { code[0]->GetBufferPointer(), code[0]->GetBufferSize() };
        pd.PS = { code[1]->GetBufferPointer(), code[1]->GetBufferSize() };
        pd.BlendState.RenderTarget[0].RenderTargetWriteMask = D3D12_COLOR_WRITE_ENABLE_ALL;
        pd.SampleMask = UINT_MAX;
        pd.RasterizerState.FillMode = D3D12_FILL_MODE_SOLID;
        pd.RasterizerState.CullMode = D3D12_CULL_MODE_NONE;
        pd.RasterizerState.DepthClipEnable = TRUE;
        pd.PrimitiveTopologyType = D3D12_PRIMITIVE_TOPOLOGY_TYPE_TRIANGLE;
        pd.NumRenderTargets = 1;
        pd.RTVFormats[0] = format;
        pd.SampleDesc.Count = 1;
        if (FAILED(device->CreateGraphicsPipelineState(&pd, IID_PPV_ARGS(&g_HdrPSO))))
            g_HdrPSO = NULL;
    }
    for (int i = 0; i < 2; i++)
        if (code[i])
            code[i]->Release();
    g_HdrPSOFormat = g_HdrPSO ? format : DXGI_FORMAT_UNKNOWN;
    return g_HdrPSO != NULL;
}

// The back buffers in the output's format and color space (a flip model swap chain changes format on ResizeBuffers).
// False when the output's cannot be had: the swap chain is 8-bit then.
static bool ImPlatform_DX12_SetSwapChainFormat(ImPlatform_HdrOutput output)
{
    IDXGISwapChain3* swap_chain = g_GfxData.pSwapChain;
    DXGI_SWAP_CHAIN_DESC1 desc = {};
    swap_chain->GetDesc1(&desc);
    const ImPlatform_HdrOutput attempts[2] = { output, ImPlatform_HdrOutput_SDR };
    for (int i = 0; i < 2; i++)
    {
        const DXGI_COLOR_SPACE_TYPE space = attempts[i] == ImPlatform_HdrOutput_HDR10 ? DXGI_COLOR_SPACE_RGB_FULL_G2084_NONE_P2020
                                          : attempts[i] == ImPlatform_HdrOutput_scRGB ? DXGI_COLOR_SPACE_RGB_FULL_G10_NONE_P709
                                          : DXGI_COLOR_SPACE_RGB_FULL_G22_NONE_P709;
        if (SUCCEEDED(swap_chain->ResizeBuffers(0, 0, 0, ImPlatform_DX12_HdrFormat(attempts[i]), desc.Flags))
            && SUCCEEDED(swap_chain->SetColorSpace1(space)))
            return i == 0;
    }
    return false;
}

static void ImPlatform_DX12_ApplyHdr()
{
    float paper_white = 0.0f, peak = 0.0f;
    ImPlatform_HdrOutput output = ImPlatform_Hdr_Resolve(&paper_white, &peak);
    if (output == g_HdrOutput)
    {
        // Same swap chain and planes (Auto resolving to what runs, paper white or peak changed): the constants only
        ImPlatform_Hdr_Constants(output, paper_white, peak, &g_HdrConstants);
        return;
    }
    CleanupRenderTarget();      // Waits for the GPU: no back buffer or plane is in use
    if (ImPlatform_DX12_HdrFormat(g_HdrOutput) != ImPlatform_DX12_HdrFormat(output) && !ImPlatform_DX12_SetSwapChainFormat(output))
    {
        fprintf(stderr, "[ImPlatform HDR] no swap chain for the output %d: SDR\n", (int)output);
        if (output != ImPlatform_HdrOutput_Off)
            output = ImPlatform_HdrOutput_SDR;
        peak = paper_white;
    }
    if (output != ImPlatform_HdrOutput_Off && !ImPlatform_DX12_CreateHdrPass(ImPlatform_DX12_HdrFormat(output)))
    {
        if (ImPlatform_DX12_HdrFormat(output) != DXGI_FORMAT_R8G8B8A8_UNORM)
            ImPlatform_DX12_SetSwapChainFormat(ImPlatform_HdrOutput_Off);
        output = ImPlatform_HdrOutput_Off;
    }
    g_HdrOutput = output;
    ImPlatform_Hdr_Constants(output, paper_white, peak, &g_HdrConstants);
    CreateRenderTarget();       // And the planes, while HDR runs
}

// At the frame's clear: the UI plane becomes the main target, the content plane is cleared on the work list, which runs
// before the frame's list (so copies recorded there into the plane later in the frame are kept)
static void ImPlatform_DX12_HdrBegin(ID3D12GraphicsCommandList* list)
{
    ImP12_Texture* ui = ImP12_Find(g_HdrUi);
    ImP12_Texture* content = ImP12_Find(g_HdrContent);
    ID3D12GraphicsCommandList* work = content ? ImP12_List() : NULL;
    if (!ui || !work)
        return;
    const float transparent[4] = { 0, 0, 0, 0 };
    ImP12_Barrier(list, ui->res, ui->rest, D3D12_RESOURCE_STATE_RENDER_TARGET);
    list->ClearRenderTargetView(ui->rtv, transparent, 0, NULL);
    list->OMSetRenderTargets(1, &ui->rtv, FALSE, NULL);
    ImP12_Transition(work, *content, D3D12_RESOURCE_STATE_RENDER_TARGET);
    work->ClearRenderTargetView(content->rtv, transparent, 0, NULL);
}

static void ImPlatform_DX12_HdrPass(ID3D12GraphicsCommandList* list, UINT back_buffer)
{
    ImP12_Texture* ui = ImP12_Find(g_HdrUi);
    ImP12_Texture* content = ImP12_Find(g_HdrContent);
    if (!ui || !content || !g_HdrPSO)
        return;
    ImP12_Barrier(list, ui->res, D3D12_RESOURCE_STATE_RENDER_TARGET, ui->rest);
    list->OMSetRenderTargets(1, &g_GfxData.renderTargetDescriptor[back_buffer], FALSE, NULL);
    const D3D12_VIEWPORT viewport = { 0.0f, 0.0f, (float)g_ImPlatform_BackbufferW, (float)g_ImPlatform_BackbufferH, 0.0f, 1.0f };
    const D3D12_RECT scissor = { 0, 0, (LONG)g_ImPlatform_BackbufferW, (LONG)g_ImPlatform_BackbufferH };
    list->RSSetViewports(1, &viewport);
    list->RSSetScissorRects(1, &scissor);
    list->SetDescriptorHeaps(1, &g_GfxData.pSrvDescHeap);
    list->SetGraphicsRootSignature(g_HdrRoot);
    list->SetPipelineState(g_HdrPSO);
    list->SetGraphicsRoot32BitConstants(0, sizeof(ImPlatform_HdrConstants) / 4, &g_HdrConstants, 0);
    list->SetGraphicsRootDescriptorTable(1, content->srv_vis_gpu);
    list->SetGraphicsRootDescriptorTable(2, ui->srv_vis_gpu);
    list->IASetPrimitiveTopology(D3D_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
    list->DrawInstanced(3, 1, 0, 0);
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

// After ImPlatform_GfxAPIRender: the back buffer the frame presents, copied on the work list, which is submitted before
// the present
IMPLATFORM_API bool ImPlatform_CopyHdrOutput(ImTextureID dst)
{
    ImP12_Texture* t = ImP12_Find(dst);
    if (!t || !g_GfxData.pSwapChain)
        return false;
    ID3D12Resource* back = g_GfxData.pRenderTargetResource[g_GfxData.pSwapChain->GetCurrentBackBufferIndex()];
    ID3D12GraphicsCommandList* list = back ? ImP12_List() : NULL;
    if (!list || back->GetDesc().Format != t->format)
        return false;
    ImP12_Transition(list, *t, D3D12_RESOURCE_STATE_COPY_DEST);
    ImP12_Barrier(list, back, D3D12_RESOURCE_STATE_PRESENT, D3D12_RESOURCE_STATE_COPY_SOURCE);
    list->CopyResource(t->res, back);
    ImP12_Barrier(list, back, D3D12_RESOURCE_STATE_COPY_SOURCE, D3D12_RESOURCE_STATE_PRESENT);
    return true;
}

#endif // IM_GFX_DIRECTX12
