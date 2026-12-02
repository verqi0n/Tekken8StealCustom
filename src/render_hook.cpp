#include "render_hook.h"

#include <d3d12.h>
#include <dxgi1_4.h>
#include <windows.h>

#include <atomic>
#include <mutex>
#include <set>
#include <string>
#include <vector>

#include <MinHook.h>
#include <imgui.h>
#include <imgui_impl_dx12.h>
#include <imgui_impl_win32.h>

#include "config.h"
#include "log.h"
#include "memory.h"
#include "ui.h"

extern IMGUI_IMPL_API LRESULT ImGui_ImplWin32_WndProcHandler(HWND hWnd, UINT msg, WPARAM wParam, LPARAM lParam);

namespace render {
namespace {

using PresentFn = HRESULT(STDMETHODCALLTYPE*)(IDXGISwapChain3*, UINT, UINT);
using Present1Fn = HRESULT(STDMETHODCALLTYPE*)(IDXGISwapChain3*, UINT, UINT, const DXGI_PRESENT_PARAMETERS*);
using ResizeBuffersFn = HRESULT(STDMETHODCALLTYPE*)(IDXGISwapChain3*, UINT, UINT, UINT, DXGI_FORMAT, UINT);
using ExecuteCommandListsFn = void(STDMETHODCALLTYPE*)(ID3D12CommandQueue*, UINT, ID3D12CommandList* const*);

PresentFn oPresent = nullptr;
Present1Fn oPresent1 = nullptr;
ResizeBuffersFn oResizeBuffers = nullptr;
ExecuteCommandListsFn oExecuteCommandLists = nullptr;
void* g_targets[4] = {};

struct FrameContext {
    ID3D12CommandAllocator* allocator = nullptr;
    ID3D12Resource* backBuffer = nullptr;
    D3D12_CPU_DESCRIPTOR_HANDLE rtv{};
    UINT64 fenceValue = 0;
};

std::atomic<ID3D12CommandQueue*> g_queue{nullptr};
ID3D12Device* g_device = nullptr;
IDXGISwapChain3* g_swapChain = nullptr;  // not owned
ID3D12DescriptorHeap* g_rtvHeap = nullptr;
ID3D12DescriptorHeap* g_srvHeap = nullptr;
ID3D12GraphicsCommandList* g_commandList = nullptr;
ID3D12Fence* g_fence = nullptr;
HANDLE g_fenceEvent = nullptr;
UINT64 g_fenceCounter = 0;
std::vector<FrameContext> g_frames;
DXGI_FORMAT g_format = DXGI_FORMAT_R8G8B8A8_UNORM;
HWND g_hwnd = nullptr;
WNDPROC oWndProc = nullptr;
bool g_subclassed = false;
bool g_imguiReady = false;
bool g_failed = false;
std::string g_iniPath;

// ---------------------------------------------------------------------------
// Command queue
// ---------------------------------------------------------------------------
// The overlay must be drawn through the queue the swap chain was created with; drawing to a
// back buffer through any other queue removes the device. DXGI has no call that returns that
// queue, so ExecuteCommandLists records every direct queue it sees and Present picks the one
// whose address is stored inside the swap chain object. The first queue seen is not good
// enough: other overlays run direct queues of their own on the game's device (an ImGui
// backend that uploads its textures through a private queue, for example).
struct QueueCandidate {
    ID3D12CommandQueue* queue = nullptr;  // compared by address only, it may be gone already
    UINT64 calls = 0;
};

constexpr size_t kMaxQueueCandidates = 8;
constexpr size_t kSwapChainScanBytes = 0x400;
// Presented frames to wait for a verified queue before settling for the busiest one.
constexpr int kUnverifiedQueueFrames = 120;

std::mutex g_candidatesMutex;
QueueCandidate g_candidates[kMaxQueueCandidates];
size_t g_candidateCount = 0;
bool g_queueVerified = false;
int g_unverifiedFrames = 0;

void RecordQueue(ID3D12CommandQueue* queue) {
    std::lock_guard lock(g_candidatesMutex);
    for (size_t i = 0; i < g_candidateCount; ++i) {
        if (g_candidates[i].queue == queue) {
            ++g_candidates[i].calls;
            return;
        }
    }
    if (g_candidateCount == kMaxQueueCandidates) return;
    if (queue->GetDesc().Type != D3D12_COMMAND_LIST_TYPE_DIRECT) return;
    g_candidates[g_candidateCount++] = {queue, 1};
}

// True when the swap chain object stores the address of `queue`.
bool SwapChainHolds(IDXGISwapChain3* sc, const ID3D12CommandQueue* queue) {
    const auto* words = reinterpret_cast<const uintptr_t*>(sc);
    for (size_t i = 0; i < kSwapChainScanBytes / sizeof(uintptr_t); ++i) {
        uintptr_t word = 0;
        if (!mem::SafeRead(&words[i], word)) return false;
        if (word == reinterpret_cast<uintptr_t>(queue)) return true;
    }
    return false;
}

// Picks the queue of `sc` among the recorded ones. False while it is not known yet.
bool ResolveQueue(IDXGISwapChain3* sc) {
    if (g_queue.load()) return true;

    QueueCandidate candidates[kMaxQueueCandidates];
    size_t count = 0;
    {
        std::lock_guard lock(g_candidatesMutex);
        count = g_candidateCount;
        for (size_t i = 0; i < count; ++i) candidates[i] = g_candidates[i];
    }
    if (count == 0) return false;

    for (size_t i = 0; i < count; ++i) {
        if (!SwapChainHolds(sc, candidates[i].queue)) continue;
        g_queueVerified = true;
        g_queue.store(candidates[i].queue);
        LOG("Found the swap chain's command queue (%u direct queue%s seen)", static_cast<unsigned>(count),
            count == 1 ? "" : "s");
        return true;
    }

    // The swap chain layout is not the expected one. The game submits to its queue all the
    // time, a queue owned by another overlay only now and then.
    if (++g_unverifiedFrames < kUnverifiedQueueFrames) return false;
    const QueueCandidate* busiest = &candidates[0];
    for (size_t i = 1; i < count; ++i) {
        if (candidates[i].calls > busiest->calls) busiest = &candidates[i];
    }
    g_queue.store(busiest->queue);
    LOG("The swap chain's command queue could not be verified; using the busiest of %u direct queue%s",
        static_cast<unsigned>(count), count == 1 ? "" : "s");
    return true;
}

// ---------------------------------------------------------------------------
// Back buffer management
// ---------------------------------------------------------------------------
void WaitForGpu() {
    if (!g_fence || !g_queue.load()) return;
    const UINT64 value = ++g_fenceCounter;
    if (SUCCEEDED(g_queue.load()->Signal(g_fence, value)) && g_fence->GetCompletedValue() < value) {
        g_fence->SetEventOnCompletion(value, g_fenceEvent);
        WaitForSingleObject(g_fenceEvent, 2000);
    }
}

void ReleaseBackBuffers() {
    WaitForGpu();
    for (auto& f : g_frames) {
        if (f.backBuffer) f.backBuffer->Release();
        f.backBuffer = nullptr;
    }
}

void ReleaseFrames() {
    ReleaseBackBuffers();
    for (auto& f : g_frames) {
        if (f.allocator) f.allocator->Release();
    }
    g_frames.clear();
    if (g_rtvHeap) g_rtvHeap->Release();
    g_rtvHeap = nullptr;
}

bool CreateFrames(IDXGISwapChain3* sc) {
    DXGI_SWAP_CHAIN_DESC desc{};
    if (FAILED(sc->GetDesc(&desc)) || desc.BufferCount == 0) return false;

    g_frames.resize(desc.BufferCount);
    D3D12_DESCRIPTOR_HEAP_DESC heap{};
    heap.Type = D3D12_DESCRIPTOR_HEAP_TYPE_RTV;
    heap.NumDescriptors = desc.BufferCount;
    if (FAILED(g_device->CreateDescriptorHeap(&heap, IID_PPV_ARGS(&g_rtvHeap)))) return false;

    const UINT rtvSize = g_device->GetDescriptorHandleIncrementSize(D3D12_DESCRIPTOR_HEAP_TYPE_RTV);
    D3D12_CPU_DESCRIPTOR_HANDLE handle = g_rtvHeap->GetCPUDescriptorHandleForHeapStart();
    for (UINT i = 0; i < desc.BufferCount; ++i) {
        FrameContext& f = g_frames[i];
        if (FAILED(g_device->CreateCommandAllocator(D3D12_COMMAND_LIST_TYPE_DIRECT, IID_PPV_ARGS(&f.allocator))))
            return false;
        f.rtv = handle;
        handle.ptr += rtvSize;
    }
    return true;
}

bool AcquireBackBuffers(IDXGISwapChain3* sc) {
    for (UINT i = 0; i < g_frames.size(); ++i) {
        FrameContext& f = g_frames[i];
        if (FAILED(sc->GetBuffer(i, IID_PPV_ARGS(&f.backBuffer)))) return false;
        D3D12_RENDER_TARGET_VIEW_DESC rtvDesc{};
        rtvDesc.Format = g_format;
        rtvDesc.ViewDimension = D3D12_RTV_DIMENSION_TEXTURE2D;
        g_device->CreateRenderTargetView(f.backBuffer, &rtvDesc, f.rtv);
    }
    return true;
}

// ---------------------------------------------------------------------------
// Input
// ---------------------------------------------------------------------------
bool IsInputMessage(UINT msg) {
    return (msg >= WM_MOUSEFIRST && msg <= WM_MOUSELAST) || (msg >= WM_KEYFIRST && msg <= WM_KEYLAST) ||
           msg == WM_INPUT;
}

LRESULT CALLBACK HkWndProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam) {
    if (hwnd == g_hwnd && g_imguiReady && ui::IsVisible()) {
        ImGui_ImplWin32_WndProcHandler(hwnd, msg, wParam, lParam);
        if (msg == WM_INPUT) return DefWindowProcW(hwnd, msg, wParam, lParam);
        if (IsInputMessage(msg)) return 0;
        if (msg == WM_SETCURSOR && LOWORD(lParam) == HTCLIENT) return TRUE;
    }
    return CallWindowProcW(oWndProc, hwnd, msg, wParam, lParam);
}

// Detours the procedure of the game's window class. Subclassing the window does not survive
// next to other overlays: they subclass it too, and whenever they reinitialize they put back
// the procedure they found, which drops every subclass installed after theirs. The class
// procedure is game code that all of those chains end in.
void HookWindowProc(HWND hwnd) {
    void* classProc = reinterpret_cast<void*>(GetClassLongPtrW(hwnd, GCLP_WNDPROC));
    if (classProc && MH_CreateHook(classProc, &HkWndProc, reinterpret_cast<void**>(&oWndProc)) == MH_OK &&
        MH_EnableHook(classProc) == MH_OK) {
        return;
    }
    LOG("The window class procedure could not be hooked; subclassing the window instead");
    g_subclassed = true;
    oWndProc = reinterpret_cast<WNDPROC>(
        SetWindowLongPtrW(hwnd, GWLP_WNDPROC, reinterpret_cast<LONG_PTR>(&HkWndProc)));
}

// ---------------------------------------------------------------------------
// ImGui setup
// ---------------------------------------------------------------------------
float PickScale(HWND hwnd) {
    if (config::Get().uiScale > 0.0f) return config::Get().uiScale;
    RECT rc{};
    GetClientRect(hwnd, &rc);
    const float h = static_cast<float>(rc.bottom - rc.top);
    float s = h / 1080.0f;
    if (s < 1.0f) s = 1.0f;
    if (s > 3.0f) s = 3.0f;
    return s;
}

// ---------------------------------------------------------------------------
// Fonts
// ---------------------------------------------------------------------------
// The base font covers Latin, Greek and Cyrillic. Text in other scripts (item names in
// Japanese, Chinese, Korean, Thai...) adds its characters on demand and the atlas is rebuilt
// with Windows fonts that contain them.
float g_fontScale = 1.0f;
std::set<ImWchar> g_extraGlyphs;
bool g_fontsDirty = false;
ImVector<ImWchar> g_glyphRanges;
ImVector<ImWchar> g_extraRanges;

constexpr ImWchar kBaseRanges[] = {
    0x0020, 0x024F,  // Latin, Latin-1, Latin Extended-A/B
    0x0370, 0x03FF,  // Greek
    0x0400, 0x052F,  // Cyrillic
    0x2000, 0x206F,  // General punctuation
    0x20A0, 0x20CF,  // Currency
    0x2100, 0x214F,  // Letterlike symbols
    0,
};

bool InBaseRanges(ImWchar c) {
    for (int i = 0; kBaseRanges[i]; i += 2) {
        if (c >= kBaseRanges[i] && c <= kBaseRanges[i + 1]) return true;
    }
    return false;
}

bool FontExists(const char* path) { return GetFileAttributesA(path) != INVALID_FILE_ATTRIBUTES; }

void BuildFonts() {
    ImGuiIO& io = ImGui::GetIO();
    io.Fonts->Clear();

    ImFontGlyphRangesBuilder builder;
    builder.AddRanges(kBaseRanges);
    for (ImWchar c : g_extraGlyphs) builder.AddChar(c);
    g_glyphRanges.clear();
    builder.BuildRanges(&g_glyphRanges);

    const float size = 18.0f * g_fontScale;
    ImFontConfig cfg;
    cfg.OversampleH = 2;
    if (FontExists("C:\\Windows\\Fonts\\segoeui.ttf")) {
        io.Fonts->AddFontFromFileTTF("C:\\Windows\\Fonts\\segoeui.ttf", size, &cfg, g_glyphRanges.Data);
    } else {
        cfg.SizePixels = 13.0f * g_fontScale;
        io.Fonts->AddFontDefault(&cfg);
    }

    if (!g_extraGlyphs.empty()) {
        ImFontGlyphRangesBuilder extra;
        for (ImWchar c : g_extraGlyphs) extra.AddChar(c);
        g_extraRanges.clear();
        extra.BuildRanges(&g_extraRanges);
        // Glyphs already provided by an earlier font are skipped by ImGui.
        const char* fallbacks[] = {
            "C:\\Windows\\Fonts\\YuGothM.ttc", "C:\\Windows\\Fonts\\msyh.ttc", "C:\\Windows\\Fonts\\malgun.ttf",
            "C:\\Windows\\Fonts\\LeelawUI.ttf", "C:\\Windows\\Fonts\\seguisym.ttf",
        };
        for (const char* path : fallbacks) {
            if (!FontExists(path)) continue;
            ImFontConfig merge;
            merge.MergeMode = true;
            merge.OversampleH = 1;
            io.Fonts->AddFontFromFileTTF(path, size, &merge, g_extraRanges.Data);
        }
    }
    g_fontsDirty = false;
}

void RebuildFontsIfNeeded() {
    if (!g_fontsDirty) return;
    WaitForGpu();
    ImGui_ImplDX12_InvalidateDeviceObjects();  // recreated by the next ImGui_ImplDX12_NewFrame
    BuildFonts();
    LOG("Font atlas rebuilt with %u extra glyphs", static_cast<unsigned>(g_extraGlyphs.size()));
}

bool InitImGui(IDXGISwapChain3* sc) {
    if (FAILED(sc->GetDevice(IID_PPV_ARGS(&g_device)))) return false;

    DXGI_SWAP_CHAIN_DESC desc{};
    sc->GetDesc(&desc);
    g_hwnd = desc.OutputWindow;
    g_format = desc.BufferDesc.Format;

    D3D12_DESCRIPTOR_HEAP_DESC srv{};
    srv.Type = D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV;
    srv.NumDescriptors = 1;
    srv.Flags = D3D12_DESCRIPTOR_HEAP_FLAG_SHADER_VISIBLE;
    if (FAILED(g_device->CreateDescriptorHeap(&srv, IID_PPV_ARGS(&g_srvHeap)))) return false;
    if (FAILED(g_device->CreateFence(0, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(&g_fence)))) return false;
    g_fenceEvent = CreateEventW(nullptr, FALSE, FALSE, nullptr);

    if (!CreateFrames(sc) || !AcquireBackBuffers(sc)) return false;
    if (FAILED(g_device->CreateCommandList(0, D3D12_COMMAND_LIST_TYPE_DIRECT, g_frames[0].allocator, nullptr,
                                           IID_PPV_ARGS(&g_commandList))))
        return false;
    g_commandList->Close();

    IMGUI_CHECKVERSION();
    ImGui::CreateContext();
    ImGuiIO& io = ImGui::GetIO();
    g_iniPath = (config::DataDir() / L"imgui.ini").string();
    io.IniFilename = g_iniPath.c_str();
    io.ConfigFlags |= ImGuiConfigFlags_NavEnableKeyboard;

    const float scale = PickScale(g_hwnd);
    g_fontScale = scale;
    BuildFonts();
    ui::ApplyStyle(scale);

    ImGui_ImplWin32_Init(g_hwnd);
    ImGui_ImplDX12_InitInfo info;
    info.Device = g_device;
    info.CommandQueue = g_queue.load();
    info.NumFramesInFlight = static_cast<int>(g_frames.size());
    info.RTVFormat = g_format;
    info.SrvDescriptorHeap = g_srvHeap;
    info.LegacySingleSrvCpuDescriptor = g_srvHeap->GetCPUDescriptorHandleForHeapStart();
    info.LegacySingleSrvGpuDescriptor = g_srvHeap->GetGPUDescriptorHandleForHeapStart();
    if (!ImGui_ImplDX12_Init(&info)) return false;

    HookWindowProc(g_hwnd);

    g_swapChain = sc;
    g_imguiReady = true;
    LOG("ImGui initialized (%u back buffers, format %d, scale %.2f)", static_cast<unsigned>(g_frames.size()),
        static_cast<int>(g_format), scale);
    return true;
}

// ---------------------------------------------------------------------------
// Per-frame rendering
// ---------------------------------------------------------------------------
void RenderOverlay(IDXGISwapChain3* sc) {
    if (g_failed || !ResolveQueue(sc)) return;
    if (!g_imguiReady) {
        if (!InitImGui(sc)) {
            LOG("ImGui initialization failed; the overlay is disabled");
            g_failed = true;
            return;
        }
    }

    // The game recreated its swap chain (e.g. display mode change).
    if (sc != g_swapChain) {
        if (g_queueVerified && !SwapChainHolds(sc, g_queue.load())) {
            LOG("The new swap chain uses another command queue; the overlay is disabled");
            g_failed = true;
            return;
        }
        ReleaseFrames();
        if (!CreateFrames(sc) || !AcquireBackBuffers(sc)) {
            g_failed = true;
            return;
        }
        g_swapChain = sc;
    }
    if (g_frames.empty() || !g_frames[0].backBuffer) {
        if (!AcquireBackBuffers(sc)) return;
    }

    ui::Tick();
    if (!ui::WantsRender()) return;

    RebuildFontsIfNeeded();
    ImGui::GetIO().MouseDrawCursor = ui::IsVisible();
    ImGui_ImplDX12_NewFrame();
    ImGui_ImplWin32_NewFrame();
    ImGui::NewFrame();
    ui::Draw();
    ImGui::Render();

    const UINT idx = sc->GetCurrentBackBufferIndex();
    if (idx >= g_frames.size()) return;
    FrameContext& f = g_frames[idx];
    if (g_fence->GetCompletedValue() < f.fenceValue) {
        g_fence->SetEventOnCompletion(f.fenceValue, g_fenceEvent);
        WaitForSingleObject(g_fenceEvent, 1000);
    }

    f.allocator->Reset();
    g_commandList->Reset(f.allocator, nullptr);

    D3D12_RESOURCE_BARRIER barrier{};
    barrier.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
    barrier.Transition.pResource = f.backBuffer;
    barrier.Transition.Subresource = D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES;
    barrier.Transition.StateBefore = D3D12_RESOURCE_STATE_PRESENT;
    barrier.Transition.StateAfter = D3D12_RESOURCE_STATE_RENDER_TARGET;
    g_commandList->ResourceBarrier(1, &barrier);
    g_commandList->OMSetRenderTargets(1, &f.rtv, FALSE, nullptr);
    g_commandList->SetDescriptorHeaps(1, &g_srvHeap);
    ImGui_ImplDX12_RenderDrawData(ImGui::GetDrawData(), g_commandList);
    barrier.Transition.StateBefore = D3D12_RESOURCE_STATE_RENDER_TARGET;
    barrier.Transition.StateAfter = D3D12_RESOURCE_STATE_PRESENT;
    g_commandList->ResourceBarrier(1, &barrier);
    g_commandList->Close();

    ID3D12CommandList* lists[] = {g_commandList};
    ID3D12CommandQueue* queue = g_queue.load();
    oExecuteCommandLists(queue, 1, lists);
    f.fenceValue = ++g_fenceCounter;
    queue->Signal(g_fence, f.fenceValue);
}

// ---------------------------------------------------------------------------
// Hooks
// ---------------------------------------------------------------------------
// Present may be implemented on top of Present1 (or the other way round); draw only once.
thread_local bool t_inPresent = false;

HRESULT STDMETHODCALLTYPE HkPresent(IDXGISwapChain3* sc, UINT sync, UINT flags) {
    if (t_inPresent) return oPresent(sc, sync, flags);
    t_inPresent = true;
    if (!(flags & DXGI_PRESENT_TEST)) RenderOverlay(sc);
    const HRESULT hr = oPresent(sc, sync, flags);
    t_inPresent = false;
    return hr;
}

HRESULT STDMETHODCALLTYPE HkPresent1(IDXGISwapChain3* sc, UINT sync, UINT flags, const DXGI_PRESENT_PARAMETERS* params) {
    if (t_inPresent) return oPresent1(sc, sync, flags, params);
    t_inPresent = true;
    if (!(flags & DXGI_PRESENT_TEST)) RenderOverlay(sc);
    const HRESULT hr = oPresent1(sc, sync, flags, params);
    t_inPresent = false;
    return hr;
}

HRESULT STDMETHODCALLTYPE HkResizeBuffers(IDXGISwapChain3* sc, UINT count, UINT w, UINT h, DXGI_FORMAT fmt, UINT flags) {
    if (g_imguiReady && sc == g_swapChain) {
        ReleaseBackBuffers();
        const HRESULT hr = oResizeBuffers(sc, count, w, h, fmt, flags);
        if (SUCCEEDED(hr)) {
            DXGI_SWAP_CHAIN_DESC desc{};
            sc->GetDesc(&desc);
            g_format = desc.BufferDesc.Format;
            if (desc.BufferCount != g_frames.size()) {
                ReleaseFrames();
                if (!CreateFrames(sc)) g_failed = true;
            }
        }
        return hr;
    }
    return oResizeBuffers(sc, count, w, h, fmt, flags);
}

void STDMETHODCALLTYPE HkExecuteCommandLists(ID3D12CommandQueue* queue, UINT count, ID3D12CommandList* const* lists) {
    if (!g_queue.load()) RecordQueue(queue);
    oExecuteCommandLists(queue, count, lists);
}

// Creates throwaway D3D12/DXGI objects to read the vtables we want to hook.
bool ResolveTargets() {
    WNDCLASSEXW wc{sizeof(wc)};
    wc.lpfnWndProc = DefWindowProcW;
    wc.hInstance = GetModuleHandleW(nullptr);
    wc.lpszClassName = L"StealCustomDummy";
    RegisterClassExW(&wc);
    HWND hwnd = CreateWindowExW(0, wc.lpszClassName, L"", WS_OVERLAPPEDWINDOW, 0, 0, 64, 64, nullptr, nullptr,
                                wc.hInstance, nullptr);

    bool ok = false;
    ID3D12Device* device = nullptr;
    ID3D12CommandQueue* queue = nullptr;
    IDXGIFactory2* factory = nullptr;
    IDXGISwapChain1* sc = nullptr;
    do {
        if (FAILED(D3D12CreateDevice(nullptr, D3D_FEATURE_LEVEL_11_0, IID_PPV_ARGS(&device)))) break;
        D3D12_COMMAND_QUEUE_DESC qd{};
        qd.Type = D3D12_COMMAND_LIST_TYPE_DIRECT;
        if (FAILED(device->CreateCommandQueue(&qd, IID_PPV_ARGS(&queue)))) break;
        if (FAILED(CreateDXGIFactory1(IID_PPV_ARGS(&factory)))) break;
        DXGI_SWAP_CHAIN_DESC1 sd{};
        sd.Width = 64;
        sd.Height = 64;
        sd.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
        sd.SampleDesc.Count = 1;
        sd.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT;
        sd.BufferCount = 2;
        sd.SwapEffect = DXGI_SWAP_EFFECT_FLIP_DISCARD;
        if (FAILED(factory->CreateSwapChainForHwnd(queue, hwnd, &sd, nullptr, nullptr, &sc))) break;

        void** scVtbl = *reinterpret_cast<void***>(sc);
        void** queueVtbl = *reinterpret_cast<void***>(queue);
        g_targets[0] = scVtbl[8];     // IDXGISwapChain::Present
        g_targets[1] = scVtbl[13];    // IDXGISwapChain::ResizeBuffers
        g_targets[2] = queueVtbl[10]; // ID3D12CommandQueue::ExecuteCommandLists
        g_targets[3] = scVtbl[22];    // IDXGISwapChain1::Present1
        ok = true;
    } while (false);

    if (sc) sc->Release();
    if (factory) factory->Release();
    if (queue) queue->Release();
    if (device) device->Release();
    DestroyWindow(hwnd);
    UnregisterClassW(wc.lpszClassName, wc.hInstance);
    return ok;
}
}  // namespace

bool Install() {
    if (!ResolveTargets()) {
        LOG("Could not create the dummy D3D12 swap chain");
        return false;
    }
    if (MH_Initialize() != MH_OK) {
        LOG("MinHook initialization failed");
        return false;
    }
    const bool ok =
        MH_CreateHook(g_targets[0], &HkPresent, reinterpret_cast<void**>(&oPresent)) == MH_OK &&
        MH_CreateHook(g_targets[1], &HkResizeBuffers, reinterpret_cast<void**>(&oResizeBuffers)) == MH_OK &&
        MH_CreateHook(g_targets[2], &HkExecuteCommandLists, reinterpret_cast<void**>(&oExecuteCommandLists)) == MH_OK &&
        MH_CreateHook(g_targets[3], &HkPresent1, reinterpret_cast<void**>(&oPresent1)) == MH_OK &&
        MH_EnableHook(MH_ALL_HOOKS) == MH_OK;
    LOG(ok ? "Render hooks installed" : "Failed to install render hooks");
    return ok;
}

void RequestGlyphs(const std::string& utf8) {
    const auto* s = reinterpret_cast<const unsigned char*>(utf8.data());
    const size_t n = utf8.size();
    for (size_t i = 0; i < n;) {
        uint32_t cp = s[i];
        int len = 1;
        if (cp >= 0xF0) {
            len = 4;
            cp &= 0x07;
        } else if (cp >= 0xE0) {
            len = 3;
            cp &= 0x0F;
        } else if (cp >= 0xC0) {
            len = 2;
            cp &= 0x1F;
        }
        if (i + len > n) break;
        for (int k = 1; k < len; ++k) cp = (cp << 6) | (s[i + k] & 0x3F);
        i += len;
        if (cp > 0xFFFF) continue;  // ImWchar is 16-bit
        const ImWchar c = static_cast<ImWchar>(cp);
        if (InBaseRanges(c) || g_extraGlyphs.count(c)) continue;
        g_extraGlyphs.insert(c);
        g_fontsDirty = true;
    }
}

void Uninstall() {
    MH_DisableHook(MH_ALL_HOOKS);
    if (g_subclassed && oWndProc && g_hwnd) {
        SetWindowLongPtrW(g_hwnd, GWLP_WNDPROC, reinterpret_cast<LONG_PTR>(oWndProc));
    }
}
}  // namespace render
