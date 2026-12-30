#pragma once
// The D3D11 Present hook: how the HUD gets into the game's own picture.
// The main comment is at the top of Hook.cpp.
#include <dxgi.h>
#include <d3d11.h>

// Hooks IDXGISwapChain::Present process-wide by patching the shared DXGI vtable,
// the same technique tools like ReShade/RTSS's OSD use. This lets us draw
// directly into the game's own back buffer -- no separate window involved,
// so it cannot conflict with DWM/Independent-Flip the way a normal overlay does.
namespace Hook
{
    // Called at every StartSession (Plugin.cpp); does nothing once installed.
    // Not from DllMain, and not at plugin start: the game may still be
    // switching to full screen then (see Startup in Plugin.cpp). False if the
    // probe device could not be made; the next session tries again.
    bool Install();
    void Uninstall();
}
