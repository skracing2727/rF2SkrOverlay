#pragma once

class Renderer;

// Tyre-wear target panel, the tyre counterpart of FuelSave: a target maximum
// wear (e.g. 70%) to reach no sooner than a target time on the current set
// (e.g. 100 minutes). At every lap start each tyre's required average wear
// per lap is re-worked from its wear so far and the laps left in that time.
// View 0 draws one box per tyre with all its values, view 1 one box per value
// (remain, laps or time remain, last lap, target) with the four tyres in its corners.
// Last lap is the difference to that lap's requirement: green under, red over;
// "Target" is the current requirement. The tyre life left is a bar. Each tyre's
// box or corner is tinted live through the lap by wear so far against the
// requirement's share for the distance covered, using a learned per-tyre wear profile.
// In a race (or with a race length set) the pit window for tyres is under the
// boxes, see PitWindow.h.
// Each wheel's clock restarts when a fresh tyre is detected on it, so a
// fronts-only stop leaves the rears' clock running.
//
// In: g_tyreWear, g_fuelStore and the [TyreSave] settings. File: the learned
// wear curve, FuelStats\<car>__<track>_tyreprofile.txt, 51 lines of FL FR RL RR.
namespace TyreSave
{
    // Render thread: reads what Update worked out. False if nothing was drawn.
    bool Draw(Renderer& renderer, int screenWidth, int screenHeight);

    // Render thread: laps until the first tyre reaches the target max wear
    // (now), and on a new set (fresh), at this set's average wear. False
    // until every tyre has a clean lap. For the fuel box's tyre mark.
    bool LapsToTarget(double& now, double& fresh);

    // Scoring thread, after g_fuelStore/g_tyreWear.OnScoring: set clock, lap
    // bookkeeping and targets, kept running while the panel is hidden (F25).
    void Update();

    // Save thread (Persist.cpp), any time: writes the tyre-wear profile if a
    // lap was learned since the last call, and reads a new car+track's
    // profile that Update asked for (picked up on a later update).
    // loadOnly: just the pending profile read (Persist::RequestLoad, review F275).
    void FlushIfDirty(bool loadOnly = false);

    // Any thread (EndSession): forget the current set; Update acts on it on
    // its next call, so the next session starts a fresh set clock (review F353).
    void RequestReset();
}
