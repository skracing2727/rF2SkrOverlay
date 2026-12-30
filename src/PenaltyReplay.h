#pragma once

struct ScoringInfoV01;

// Your own penalties' kind, stop time and reason, from the replay rF2 is
// recording.
//
// rF2 tells a plugin only how many penalties a car has (mNumPenalties), but
// the replay of the session in progress (UserData\Replays\_vcr<n>.tmp) keeps
// each one, and can be read while rF2 writes it. Worked out against rF2's
// results files (every penalty in 11 replays matched). A penalty given
// (class 2 type 5, or type 6 from an admin) carries one byte: bit 0x40 =
// drive-through, else stop/go, low 6 bits = the stop's seconds; then 2 bytes,
// then the reason text. Type 7 = one served (0 = a stop/go, 1 = a
// drive-through). Kept for every car.
//
// Needs "Record Replays" on and "Record To Memory" off in rF2; without, the
// PENALTY line shows just the count. INI [GearDisplay] ShowPenaltyKind.
//
// Reads only. Poll() runs on the stats poller thread; the file is opened, read
// from where the last read stopped, and closed again within one call.
namespace PenaltyReplay
{
    void Poll();                                   // stats poller thread
    void OnScoring(const ScoringInfoV01& info);    // scoring thread
    void Clear();                                  // EndSession; on return the file is not open

    struct Penalty
    {
        bool driveThrough = false;
        int seconds = 0;                 // the stop's length; 0 for a drive-through
        char reason[48] = {};            // e.g. "Speeding In Pitlane"; "" from an admin
    };
    // Your penalties still to serve, oldest first. Returns how many were
    // written to 'out'. These three calls only take a short lock, so any
    // thread may use them (the render thread does).
    int Penalties(Penalty* out, int max);
    // The same for any car (2026-12-12). rF2's count decides what is still
    // listed, as for your own.
    int Penalties(long carId, Penalty* out, int max);

    // Other cars' penalties given in the last 'seconds', newest first.
    struct Given
    {
        char driver[32] = {};
        Penalty pen;
        unsigned long long shownAt = 0;  // GetTickCount64 when read
    };
    int News(Given* out, int max, double seconds);
}
