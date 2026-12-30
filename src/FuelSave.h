#pragma once

class Renderer;

// The fuel save box, for long races run in stints (e.g. a 24h race on
// 50-minute stints). The target litres/lap is whatever makes the current
// tank last until the stint's target length, or to the flag if that comes
// first; re-worked at every lap start from the fuel in the tank, the time
// left and the clean-lap pace. The bar shows, live through the lap, fuel used
// so far against the target's share for the distance covered (green = under,
// red = over). Under it a 7-row table: what is left to drive, how long the
// fuel lasts, what is needed, stops, fuel per stop. A simple start/now table
// can be shown instead (FuelBoxMode=0).
//
// In: FuelStore::Read() and the [FuelSave] settings. File: the learned
// fuel-use curve, FuelStats\<car>__<track>_profile.txt, 51 lines.
namespace FuelSave
{
    // Render thread. Also does the lap and stint bookkeeping, so nothing is
    // learned while the box is off (review F292, left like that on purpose:
    // moving it out was judged too big for its small effect).
    // Returns false if nothing was drawn.
    bool Draw(Renderer& renderer, int screenWidth, int screenHeight);

    // Save thread (Persist.cpp), any time: writes the fuel-use profile if a
    // lap was learned since the last call, and reads a new car+track's
    // profile that Draw asked for (Draw picks it up on a later frame).
    // loadOnly: just the pending profile read (Persist::RequestLoad, review F275).
    void FlushIfDirty(bool loadOnly = false);
}
