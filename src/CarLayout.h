#pragma once

// One HUD layout per car: which panels are on, and where and how big each
// one is. Kept in rF2SkrOverlayPublic_Layouts.ini beside the DLL, one section per
// car; the live values stay in the main INI as always, and are swapped when
// the car changes.
//
// WHICH CAR. The plugin API only gives a car's class and its entry name (the
// entry changes with livery and team). The car itself is read from rF2's
// player profile, UserData\<player>\<player>.JSON, "Vehicle File" -- the
// folder under Installed\Vehicles\ is the car model, shared by every livery.
// That file may lag the actual choice, so it is only trusted while the folder
// has always come with the same class; otherwise (or if it cannot be read)
// the key falls back to the car's name from rF2's web interface (VehicleKey),
// without its number (one layout for all numbers of a car), then to the class. The key used is logged.
//
// WHEN. The first time a car is seen every box is switched on and laid out in
// rows ([Layout] NewCarTiled=1; with 0 it inherits the layout already on
// screen). From then on, changes made while in it belong to it alone: they
// are saved to its section out of the car (FlushIfDirty), and on switching
// to another car first.
//
// THE RULE (user, 2026-12-22): an update of the plugin never resets or moves a
// saved layout. A layout from an older build is loaded as it is; boxes added
// since are only named in a message, and moved only if they sit on another box
// AND are still at their built-in place.
//
// THREADS. The scoring thread only notes the car. The file work of a car change
// runs on a short-lived worker thread; the render thread starts it and applies
// its result. The Persist thread saves. Lock order: g_fileLock, then g_lock.
struct ScoringInfoV01;

namespace CarLayout
{
    // Scoring thread: notes the player's car (no disk access here).
    void OnScoring(const ScoringInfoV01& info);

    // Render thread, once per frame after Shortcuts::Poll(): on a car change,
    // saves the old car's layout and applies the new one's.
    void Poll();

    // Shortcut list, any thread: open the HUD layouts window (reset to
    // tiled, or use a saved layout for this car) on the next Poll.
    void RequestChooser();

    // Persist thread, out of the car only (the "all" pass, Persist.cpp):
    // saves the current car's layout if anything changed.
    void FlushIfDirty();
    // Plugin shutdown: waits (up to 3 s) for a car-change worker still
    // running, so the DLL is never unloaded under it.
    void Shutdown();
}
