#pragma once

class Renderer;

// Tyre-wear target panel, the tyre counterpart of FuelSave: a target maximum
// wear (e.g. 70%) to reach no sooner than a target time on the current set
// (e.g. 100 minutes). At every lap start each tyre's required average wear
// per lap is re-worked from its wear so far and the laps left in that time.
// One small box per corner shows last lap's wear (green = under that lap's
// requirement, red = over) and the current requirement; the box itself is
// tinted live through the lap by wear so far against the requirement's share
// for the distance covered, using a learned per-tyre wear profile.
// Each wheel's clock restarts when a fresh tyre is detected on it, so a
// fronts-only stop leaves the rears' clock running.
//
// In: g_tyreWear, g_fuelStore and the [TyreSave] settings. File: the learned
// wear curve, FuelStats\<car>__<track>_tyreprofile.txt, 51 lines of FL FR RL RR.
namespace TyreSave
{
    // Render thread: reads what Update worked out. False if nothing was drawn.
    bool Draw(Renderer& renderer, int screenWidth, int screenHeight);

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
