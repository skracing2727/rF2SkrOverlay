#pragma once
#include <dxgi.h>
#include <d3d11.h>

// Draws the HUD into one frame of the game. Called only by Hook.cpp, on the
// game's render thread. The main comment is at the top of Overlay.cpp.
namespace Overlay
{
    // Called from the Present hook every frame, for every swapchain; draws
    // only into the game view's.
    void OnPresent(IDXGISwapChain* swapChain);

    // Called from the ResizeBuffers hook, before the real call: the cached
    // swapchain is dropped and looked up again on the next Present.
    void OnResize();

    // The currently bound device context, or null before the first frame is
    // bound. Unused now: it was for GPU timestamps in PerfStats, which were
    // dropped (see GpuEngineUsage.h).
    ID3D11DeviceContext* GetContext();

    // True for the swapchain the overlay draws on (the game view) -- the one
    // whose Present the frame-rate, display-latency and CPU-time stats follow,
    // so another swapchain's Present (the game's UI layer has its own) does
    // not count as a frame. Before anything is bound, every swapchain counts.
    bool IsMainSwapChain(IDXGISwapChain* swapChain);
}
