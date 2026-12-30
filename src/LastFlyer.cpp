// Time left to start one more flying lap: see LastFlyer.h.
#include "LastFlyer.h"
#include "InternalsPlugin.hpp"
#include <windows.h>
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <vector>
#include "LapDelta.h"
#include "Log.h"
#include "Persist.h"

namespace
{
    const double kShowSeconds = 300.0;     // the last 5 minutes (user, 2026-12-13)

    // Guesses, used until an out lap was measured. From the user's recordings
    // of 2026-12-20 to -30 (five tracks, about 40 out laps): an out lap is
    // about 5 % slower than a flying one, the garage to the pit exit takes 2 to
    // 18 s. It was 20 % and 20 s, which came out 20 to 40 s too long.
    const double kOutLapFactor = 1.05;
    const double kPitLaneSeconds = 10.0;
    // A measured out lap this far from the guess does not count: a spin,
    // traffic, a look around the track, or a car already near the pit exit.
    const double kOutLapSlow = 1.15, kOutLapFast = 0.85;
    // Out laps: the middle one of the last few that count (the slower of two);
    // the fastest was some seconds too hopeful. Flying laps: the fastest of the
    // last few, so rain counts after a few laps.
    const size_t kKeepOuts = 3, kKeepLaps = 5;

    struct Point { double dist, time; };   // metres and seconds since the start of the run
    // An out lap (from the garage) or a flying lap (from the line).
    struct Run { std::vector<Point> trace; double dist = 0.0, time = 0.0, startDist = 0.0; };

    // Scoring thread only.
    std::vector<Run> s_outs;       // measured out laps, newest last
    std::vector<Run> s_laps;       // whole flying laps, timed here: some servers give no lap times
    Run s_now;                     // the out lap being driven
    Run s_lap;                     // the flying lap being driven
    bool s_lapRunning = false;     // s_lap started at the line and is still whole
    char s_key[160] = "";          // track + car the measured one belongs to
    bool s_running = false;        // s_now started at the garage and is still whole
    bool s_leftPits = false;       // ... and has left the pit lane
    bool s_driven = false;         // ... and driven by you all the way
    double s_leftET = 0.0;
    double s_lastET = -1.0, s_lastDist = -1.0;

    SRWLOCK s_lock = SRWLOCK_INIT;
    LastFlyer::State s_state;

    // Seconds into the run at this distance from its start.
    double TimeAt(const Run& o, double dist)
    {
        if (o.trace.empty() || dist <= o.trace.front().dist) return 0.0;
        if (dist >= o.dist) return o.time;
        const auto it = std::lower_bound(o.trace.begin(), o.trace.end(), dist,
                                         [](const Point& p, double d) { return p.dist < d; });
        const Point b = it == o.trace.end() ? Point{ o.dist, o.time } : *it;
        const Point a = it == o.trace.begin() ? b : *(it - 1);
        return b.dist - a.dist > 0.01 ? a.time + (b.time - a.time) * (dist - a.dist) / (b.dist - a.dist) : a.time;
    }

    void Keep(std::vector<Run>& runs, const Run& r, size_t most)
    {
        runs.push_back(r);
        if (runs.size() > most) runs.erase(runs.begin());
    }

    const Run* Fastest(const std::vector<Run>& runs)
    {
        const Run* f = nullptr;
        for (const Run& r : runs)
            if (!f || r.time < f->time) f = &r;
        return f;
    }

    void Forget()
    {
        s_outs.clear();
        s_laps.clear();
        s_running = s_lapRunning = false;
        s_lastET = -1.0;
    }

    void Publish(const LastFlyer::State& st)
    {
        AcquireSRWLockExclusive(&s_lock);
        s_state = st;
        ReleaseSRWLockExclusive(&s_lock);
    }
}

void LastFlyer::OnScoring(const ScoringInfoV01& info)
{
    State st;
    const VehicleScoringInfoV01* me = nullptr;
    for (long i = 0; info.mVehicle && i < info.mNumVehicles && !me; ++i)
        if (info.mVehicle[i].mIsPlayer) me = &info.mVehicle[i];
    const double len = info.mLapDist;
    if (!me || len < 100.0)
    {
        s_running = s_lapRunning = false;
        s_lastET = -1.0;
        Publish(st);
        return;
    }

    char key[160];
    _snprintf_s(key, _TRUNCATE, "%.64s|%.64s", info.mTrackName, me->mVehicleName);
    if (strcmp(key, s_key) != 0)
    {
        strcpy_s(s_key, key);
        Forget();
    }

    const double et = info.mCurrentET, dist = me->mLapDist;
    const bool inPits = me->mInPits || me->mInGarageStall;
    const double speed = sqrt(me->mLocalVel.x * me->mLocalVel.x + me->mLocalVel.y * me->mLocalVel.y
                              + me->mLocalVel.z * me->mLocalVel.z);
    const bool still = speed < 0.28;   // 1 km/h

    double dt = 0.0, step = 0.0;
    bool crossed = false;              // over the line since the last update, forwards
    if (s_lastET >= 0.0)
    {
        dt = et - s_lastET;
        step = dist - s_lastDist;
        if (step < -len * 0.5) { step += len; crossed = true; }
        else if (step > len * 0.5) step -= len;
        // Session restarted, the HUD was off for a while, or the car was moved.
        if (dt < 0.0 || dt > 1.5 || (!inPits && fabs(step) > 250.0)) { s_running = s_lapRunning = false; crossed = false; }
    }
    s_lastET = et;
    s_lastDist = dist;

    // Flying laps, line to line without the pits.
    const bool driving = g_localPlayerDriving.load(std::memory_order_relaxed);
    if (inPits || !driving) s_lapRunning = false;
    if (s_lapRunning)
    {
        s_lap.time += dt;
        s_lap.dist += step;
        if (crossed)
        {
            if (s_lap.time > 5.0) Keep(s_laps, s_lap, kKeepLaps);
            s_lapRunning = false;
        }
        else if (s_lap.trace.empty() || s_lap.dist > s_lap.trace.back().dist + 1.0)
            s_lap.trace.push_back({ s_lap.dist, s_lap.time });
    }
    if (crossed && !inPits && driving)
    {
        s_lap = Run{};
        s_lap.dist = dist;             // the line was a moment ago
        s_lap.time = speed > 1.0 ? (std::min)(dist / speed, 1.0) : 0.0;
        s_lapRunning = true;
    }

    if (inPits && still && (me->mInGarageStall || me->mPitState == 3))
    {
        // In the garage (or the pit box): the clock starts when the car moves.
        s_now = Run{};
        s_now.startDist = dist;
        s_running = s_driven = true;
        s_leftPits = false;
    }
    else if (s_running)
    {
        if (!driving) s_driven = false;
        // Waiting at the pit exit (a red light, a queue) is not driving time.
        if (!(inPits && still)) s_now.time += dt;
        s_now.dist += step;
        if (s_now.trace.empty() || s_now.dist > s_now.trace.back().dist + 1.0)
            s_now.trace.push_back({ s_now.dist, s_now.time });
        if (!inPits && !s_leftPits) { s_leftPits = true; s_leftET = et; }
        if (inPits && s_leftPits && et - s_leftET > 3.0)
            s_running = false;         // back in the pits without reaching the line
        else if (crossed && !inPits && s_leftPits)
        {
            s_running = false;
            if (s_driven && s_now.time > 5.0)
            {
                Keep(s_outs, s_now, kKeepOuts);
                Log::Write("LastFlyer: garage to the line %.1f s", s_now.time);
            }
        }
    }

    const double left = info.mEndET > 0.0 && info.mEndET < 1.0e8 ? info.mEndET - et : -1.0;
    if (info.mSession >= 5 && info.mSession <= 8 && info.mGamePhase < 8 && left > 0.0)
    {
        // A flying lap: your own from this session at the track, else rF2's best
        // of the session, else your personal best, else rF2's own estimate.
        const Run* lap = Fastest(s_laps);
        const double pb = g_lapDelta.PersonalBestSeconds();
        const double pace = lap ? lap->time : me->mBestLapTime > 5.0 ? me->mBestLapTime : pb > 5.0 ? pb : me->mEstimatedLapTime;
        // Seconds from there to the line at that pace.
        const auto flying = [&](double from) { return lap ? lap->time - TimeAt(*lap, from) : pace * (len - from) / len; };
        // The guess for an out lap from a place in the pit lane. Garage before
        // the line, pit exit after it: a whole lap more.
        const auto guess = [&](double from, double pitLane)
        {
            return (flying(from) + (from > len * 0.5 ? pace : 0.0)) * kOutLapFactor + pitLane;
        };
        double need = -1.0;            // seconds from here to the line
        const bool outLap = inPits || s_running;
        const Run* fit[kKeepOuts];
        size_t fits = 0;
        for (const Run& r : s_outs)
        {
            const double g = pace > 5.0 ? guess(r.startDist, kPitLaneSeconds) : 0.0;
            if (g <= 0.0 || (r.time < g * kOutLapSlow && r.time > g * kOutLapFast)) fit[fits++] = &r;
        }
        std::sort(fit, fit + fits, [](const Run* a, const Run* b) { return a->time < b->time; });
        const Run* out = fits ? fit[fits / 2] : nullptr;
        if (outLap && out)
        {
            // By the distance still to go: the garage is not always the same one.
            double toGo = len - dist;
            if (inPits && dist > len * 0.5 && out->dist > len * 0.5) toGo += len;
            need = (std::max)(0.0, out->time - TimeAt(*out, out->dist - toGo));
        }
        else if (outLap && pace > 5.0)
        {
            need = inPits ? guess(dist, (std::max)(0.0, kPitLaneSeconds - (s_running ? s_now.time : 0.0)))
                          : flying(dist) * kOutLapFactor;
            st.estimate = true;
        }
        else if (pace > 5.0)
            need = flying(dist);
        if (need >= 0.0)
        {
            st.seconds = left - need;
            st.toLine = need;
            st.onFlyer = !outLap;
            st.onOutLap = s_running && s_now.time > 0.0;
            // Earlier where the out lap itself takes most of 5 minutes.
            st.show = left <= (std::max)(kShowSeconds, need + 60.0);
        }
    }
    Publish(st);
}

LastFlyer::State LastFlyer::Read()
{
    AcquireSRWLockShared(&s_lock);
    const State st = s_state;
    ReleaseSRWLockShared(&s_lock);
    return st;
}
