#pragma once

class Renderer;

// Small FFB strength box: the force rF2 is sending the wheel right now (as a
// % of full scale, falling back slowly so it is readable), this lap's maximum
// so far, and the previous lap's maximum plus how much of that lap was at
// 100% (clipping). Fed from the ForceFeedback() hook's -1..+1 value. With
// [FfbLevel] Vertical=1 an upright box that also shows how the lap's force is
// spread. Lock-free: OnForce writes atomics, Draw (render thread) reads them,
// because the force callback must never wait. Nothing on disk.
namespace FfbLevel
{
    void OnForce(double value);   // FFB thread, ~400 Hz
    void OnSpeed(double mps);     // telemetry callback, player car; the lap spread only counts while it moves
    // Session end: forget the lap figures. Applied by OnForce on its next
    // sample, so only the FFB thread writes them (review F143).
    void Reset();
    bool Draw(Renderer& renderer, int screenWidth, int screenHeight);
}
