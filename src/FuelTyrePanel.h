#pragma once

// Three car-data boxes, each placed and sized on its own: Fuel (time and
// laps left), Tyres (wear per tyre) and Brake bias. Top-left by default:
// top-right is for timing (RelativeTiming, LapDelta). In: g_fuelStore,
// g_tyreWear and SetupInfo, all as copies.
class Renderer;

namespace FuelTyrePanel
{
    // Render thread. Draws into the current frame. Returns false if there is
    // nothing to show. Also raises the fuel-short and tyre-wear messages.
    bool Draw(Renderer& renderer, int screenWidth, int screenHeight);

    // Screen Y of the panel's own bottom edge as it was LAST DRAWN, padding
    // included -- so anything stacked underneath follows the panel's real
    // height instead of guessing at a fixed fraction. The panel's height
    // varies with how many rows apply (race vs practice, tyre data available
    // or not), which is exactly why a fixed fraction gets overlapped.
    // Falls back to the panel's top anchor when it has not drawn this
    // session, so a caller never lands off the top of the screen.
    float BottomEdgeY(int screenWidth, int screenHeight);
}
