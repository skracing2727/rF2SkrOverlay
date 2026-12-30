// Puts the HUD into the game's own frame: the game's calls to
// IDXGISwapChain::Present and ResizeBuffers come through here first.
//
// Why a hook: a separate window on top of the game, even a click-through one,
// takes Windows out of independent flip. That breaks variable refresh rate and
// adds about 10 ms of delay (measured with CapFrameX, 2026-08-31).
//
// How: all swapchains made by DXGI share one table of function pointers (the
// vtable). A throwaway swapchain is made to find it, then two entries are
// replaced. Only Present and ResizeBuffers are hooked; Present1 and
// ResizeBuffers1 are not (Overlay.cpp's BindTo holds nothing between frames
// for that reason).
//
// Threads: Install/Uninstall on the game's callback thread (StartSession and
// Shutdown in Plugin.cpp), HookedPresent and HookedResizeBuffers on the
// game's render thread, for EVERY swapchain in the process, not only the
// game view.
#include "Hook.h"
#include "Overlay.h"
#include "FrameLatency.h"
#include "FrameRate.h"
#include "PerfStats.h"
#include "Benchmark.h"
#include "Log.h"
#include <d3d11.h>
#include <atomic>
#include <cstdio>

#pragma comment(lib, "d3d11.lib")
#pragma comment(lib, "dxgi.lib")

typedef HRESULT(STDMETHODCALLTYPE* PresentFn)(IDXGISwapChain*, UINT, UINT);
typedef HRESULT(STDMETHODCALLTYPE* ResizeBuffersFn)(IDXGISwapChain*, UINT, UINT, UINT, DXGI_FORMAT, UINT);

static PresentFn s_originalPresent = nullptr;
static ResizeBuffersFn s_originalResizeBuffers = nullptr;
static void** s_vtable = nullptr;
static std::atomic<bool> s_active{ false };   // between Install and Uninstall

static HRESULT STDMETHODCALLTYPE HookedPresent(IDXGISwapChain* pSwapChain, UINT SyncInterval, UINT Flags)
{
    // Drawing happens before the real Present so it's included in what's
    // shown. Latency is timed around the real call itself, so the number
    // drawn this frame reflects the last fully-measured present, one or two
    // frames behind -- normal for this kind of live readout.
    // A test present shows nothing: drawing into it would blend the HUD a
    // second time onto the next real frame, and counting it would inflate the
    // FPS (review F337).
    // Not active: after Uninstall another program's hook may still call this.
    if ((Flags & DXGI_PRESENT_TEST) || !s_active.load(std::memory_order_relaxed))
        return s_originalPresent(pSwapChain, SyncInterval, Flags);

    Overlay::OnPresent(pSwapChain);

    // Frame stats follow the game view's swapchain only (decided after
    // OnPresent, which binds it): any other swapchain presenting in between
    // would otherwise count as an extra frame -- halving the frame time and
    // the per-frame CPU time -- and its GetFrameStatistics would be mixed in.
    const bool mainSwapChain = Overlay::IsMainSwapChain(pSwapChain);

    if (mainSwapChain)
    {
        FrameRate::OnFrameTick();
        FrameLatency::OnBeforePresent();
        PerfStats::OnBeforePresent();
    }
    const HRESULT hr = s_originalPresent(pSwapChain, SyncInterval, Flags);
    if (mainSwapChain)
    {
        FrameLatency::OnAfterPresent(pSwapChain);

        // Right after Present, same as FrameLatency above -- CPU thread time
        // wants to bracket the real Present() call itself.
        PerfStats::OnFrame();
        // After OnFrame, so this frame's CPU time is ready to sample.
        Benchmark::OnFrameEnd();
    }

    return hr;
}

static HRESULT STDMETHODCALLTYPE HookedResizeBuffers(IDXGISwapChain* pSwapChain, UINT BufferCount, UINT Width, UINT Height, DXGI_FORMAT NewFormat, UINT SwapChainFlags)
{
    Overlay::OnResize();
    return s_originalResizeBuffers(pSwapChain, BufferCount, Width, Height, NewFormat, SwapChainFlags);
}

// Creates a throwaway device+swapchain purely to read the real vtable pointers.
// The vtable itself lives in the DXGI/D3D11 runtime, not in our dummy objects,
// so it stays valid after we tear the dummy objects down.
static bool GetRealVTable(void*** outVTable)
{
    WNDCLASSEXA wc = {};
    wc.cbSize = sizeof(wc);
    wc.lpfnWndProc = DefWindowProcA;
    wc.hInstance = GetModuleHandleA(nullptr);
    wc.lpszClassName = "rF2RadarDummyWndClass";
    RegisterClassExA(&wc);

    HWND hWnd = CreateWindowExA(0, wc.lpszClassName, "dummy", WS_OVERLAPPEDWINDOW,
        0, 0, 100, 100, nullptr, nullptr, wc.hInstance, nullptr);
    if (!hWnd)
        return false;

    DXGI_SWAP_CHAIN_DESC scDesc = {};
    scDesc.BufferCount = 1;
    scDesc.BufferDesc.Width = 100;
    scDesc.BufferDesc.Height = 100;
    scDesc.BufferDesc.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
    scDesc.BufferDesc.RefreshRate.Numerator = 60;
    scDesc.BufferDesc.RefreshRate.Denominator = 1;
    scDesc.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT;
    scDesc.OutputWindow = hWnd;
    scDesc.SampleDesc.Count = 1;
    scDesc.Windowed = TRUE;

    ID3D11Device* device = nullptr;
    ID3D11DeviceContext* context = nullptr;
    IDXGISwapChain* swapChain = nullptr;

    D3D_FEATURE_LEVEL levels[] = { D3D_FEATURE_LEVEL_11_0 };
    HRESULT hr = D3D11CreateDeviceAndSwapChain(
        nullptr, D3D_DRIVER_TYPE_HARDWARE, nullptr, 0,
        levels, 1, D3D11_SDK_VERSION,
        &scDesc, &swapChain, &device, nullptr, &context);

    bool ok = false;
    if (SUCCEEDED(hr) && swapChain)
    {
        void** vtable = *reinterpret_cast<void***>(swapChain);
        *outVTable = vtable;
        ok = true;
    }

    if (swapChain) swapChain->Release();
    if (context) context->Release();
    if (device) device->Release();
    DestroyWindow(hWnd);
    UnregisterClassA(wc.lpszClassName, wc.hInstance);

    return ok;
}

// The table is read-only memory, so it is made writable for the one write.
// *outOriginal is filled before the entry changes: the game can call the new
// function at once, and that function calls the original.
static void PatchVTableEntry(void** vtable, int index, void* newFn, void** outOriginal)
{
    DWORD oldProtect;
    VirtualProtect(&vtable[index], sizeof(void*), PAGE_READWRITE, &oldProtect);
    *outOriginal = vtable[index];
    vtable[index] = newFn;
    VirtualProtect(&vtable[index], sizeof(void*), oldProtect, &oldProtect);
}

// The two entries this plugin replaces, with their function and the saved one.
struct HookSlot { int index; void* ours; void** original; };
static const HookSlot kSlots[2] = {
    { 8, reinterpret_cast<void*>(&HookedPresent), reinterpret_cast<void**>(&s_originalPresent) },
    { 13, reinterpret_cast<void*>(&HookedResizeBuffers), reinterpret_cast<void**>(&s_originalResizeBuffers) },
};

bool Hook::Install()
{
    if (s_active.load())
        return true; // already installed
    if (s_vtable)
    {
        // Back after Uninstall (Shutdown, then Startup in the same process).
        // Only where the saved function is in place again: where another
        // program hooked on top, ours was left in and is still called.
        for (const HookSlot& s : kSlots)
        {
            void* saved = nullptr;
            if (s_vtable[s.index] == *s.original) PatchVTableEntry(s_vtable, s.index, s.ours, &saved);
        }
        s_active.store(true);
        Log::Write("Hook::Install: hooked again");
        return true;
    }

    void** vtable = nullptr;
    if (!GetRealVTable(&vtable))
    {
        Log::Write("Hook::Install: could not create probe device/swapchain yet");
        return false;
    }

    Log::Write("Hook::Install: got DXGI vtable at %p", vtable);
    s_vtable = vtable;

    // IDXGISwapChain vtable layout: 0-2 IUnknown, 3-6 IDXGIObject, 7 GetDevice,
    // 8 Present, 9 GetBuffer, 10 SetFullscreenState, 11 GetFullscreenState,
    // 12 GetDesc, 13 ResizeBuffers, ...
    for (const HookSlot& s : kSlots)
        PatchVTableEntry(vtable, s.index, s.ours, s.original);
    s_active.store(true);

    Log::Write("Hook::Install: Present/ResizeBuffers hooked (orig Present=%p)", s_originalPresent);
    return true;
}

// Puts the saved pointers back; Install() can hook again after it. It does not
// wait for a Present that is running right now. An entry that no longer holds
// our function was hooked by another program after us (ReShade, an overlay):
// putting the old pointer back would switch that program off, so it is left,
// ours only passes the call on, and the DLL stays loaded because it is still
// called.
void Hook::Uninstall()
{
    if (!s_active.exchange(false))
        return;

    for (const HookSlot& s : kSlots)
    {
        if (s_vtable[s.index] == s.ours)
        {
            void* replaced = nullptr;
            PatchVTableEntry(s_vtable, s.index, *s.original, &replaced);
            continue;
        }
        HMODULE self = nullptr;
        GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_PIN,
                           reinterpret_cast<LPCWSTR>(&HookedPresent), &self);
        Log::Write("Hook::Uninstall: entry %d was hooked by another program too -- left as it is, DLL pinned", s.index);
    }
}
