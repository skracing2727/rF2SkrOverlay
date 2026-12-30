#pragma once

// Global scope: see the note in DriverAbbrev.h.
struct TelemInfoV01;

// Per-car body damage for the timing tower (user, 2026-12-12): rF2's
// TelemInfoV01::mDentSeverity[8], 0 none / 1 some / 2 more, for every car
// including remote online ones (needs all-vehicle telemetry). Index ->
// location, TinyPedal's mapping (adapter/rf2_reader.py): 0 front centre,
// 1 front left, 7 front right, 2 left side, 6 right side, 3 rear left,
// 4 rear centre, 5 rear right.
//
// Lock-free: one atomic word per car ID, written by the telemetry thread,
// read when the timing rows are published (RelativeTiming.cpp). Car IDs from
// 256 up are ignored. Cleared by Plugin.cpp at the end of a session and when
// the HUD is switched back on.
namespace DamageStore
{
    void OnTelemetry(const TelemInfoV01& info);
    // False when the car has sent no telemetry. dents gets 8 values 0-2.
    bool Get(long id, unsigned char dents[8]);
    void Clear();
}
