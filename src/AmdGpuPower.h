#pragma once

// AMD GPU power draw via AMD's public ADL2 API (atiadlxx.dll, already
// installed by the AMD driver -- loaded dynamically here, no SDK/link-time
// dependency, so this is a silent no-op on a non-AMD system).
//
// Unlike the CPU/GPU frame times (any GPU vendor), real power-draw numbers
// only exist behind each GPU vendor's own proprietary API (ADL for AMD, NVAPI
// for NVIDIA) -- there is no vendor-neutral D3D/DXGI call for this. AMD-only
// by design, and only shown when rF2 itself draws on an AMD card.
//
// PMLog sensor coverage varies by GPU generation and driver version -- this
// reads the first of ASIC, board, graphics (GFX) and SOC power the driver
// reports as supported, in that order. The numbers are therefore not the same
// thing on every card. An RX 9070 XT gives board power (log, 2026-12-29).
//
// Threads: Init and Shutdown on the plugin's Startup/Shutdown, Sample on the
// stats poller (PerfStats.cpp), GetPowerWatts on the render thread.
namespace AmdGpuPower
{
    // Loads atiadlxx.dll and creates an ADL2 context. Safe to call multiple
    // times; a second call is a no-op if already initialized. Returns false
    // (silently) if the DLL isn't present or no AMD adapter responds --
    // that's the expected, non-error outcome on non-AMD hardware.
    bool Init();

    void Shutdown();

    // Current GPU power draw in watts. False if Init() wasn't called, found
    // no usable adapter/sensor, or the query failed this time.
    bool GetPowerWatts(double& outWatts);
    // The ADL query itself, run on the stats poller thread (PerfStats); the
    // render thread only reads what it cached via GetPowerWatts.
    void Sample();
}
