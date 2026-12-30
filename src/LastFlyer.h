#pragma once

struct ScoringInfoV01;

// Qualifying: how long is left before it is too late to start one more flying
// lap (the session clock minus the time from here to the start line). The time
// from the garage to the line is measured on your own out laps, in any
// session. The ten fastest per car and track are kept in
// BestLaps\<car>__<track>.outlaps, and the fastest is used, unless it is far off
// today's lap times. Until there is one it is estimated from the lap time. In
// the pits 5 s are taken off as a margin. The time is the one to leave the
// GARAGE by: the drive down the pit lane is part of the out lap.
//
// Drawn by RelativeTiming in the standings' header. Read() may be called from
// any thread. All times in seconds.
namespace LastFlyer
{
    struct State
    {
        bool show = false;       // qualifying, last 5 minutes, and a figure to show
        double seconds = 0.0;    // time to spare (in the pits less the margin); 0 or less = too late
        double toLine = 0.0;     // time from here to the line
        bool estimate = false;   // no usable out lap measured yet
        bool onOutLap = false;   // the car has left the garage
        bool onFlyer = false;    // already on a flying lap: the figure is for one more after it
    };
    void OnScoring(const ScoringInfoV01& info);   // scoring thread
    State Read();
    // Save thread: writes the record if it changed, reads the one asked for.
    void FlushIfDirty(bool loadOnly = false);
}
