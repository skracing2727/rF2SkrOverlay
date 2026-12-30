// Time left to start one more flying lap: see LastFlyer.h.
#include "LastFlyer.h"
#include "InternalsPlugin.hpp"
#include <windows.h>
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <vector>
#include "Log.h"
#include "Persist.h"

namespace
{
    const double kShowSeconds = 300.0;     // the last 5 minutes (user, 2026-12-13)

    struct Point { double dist, time; };   // metres and seconds since leaving the garage
    struct OutLap { std::vector<Point> trace; double dist = 0.0, time = 0.0; };

    // Scoring thread only.
    OutLap s_best;                 // the measured out lap (time 0 = none)
    OutLap s_now;                  // the one being driven
    char s_key[160] = "";          // track + car the measured one belongs to
    bool s_running = false;        // s_now started at the garage and is still whole
    bool s_leftPits = false;       // ... and has left the pit lane
    bool s_driven = false;         // ... and driven by you all the way
    double s_leftET = 0.0;
    double s_lastET = -1.0, s_lastDist = -1.0;

    SRWLOCK s_lock = SRWLOCK_INIT;
    LastFlyer::State s_state;

    // Seconds into the measured out lap at this distance from the garage.
    double TimeAt(const OutLap& o, double dist)
    {
        if (o.trace.empty() || dist <= o.trace.front().dist) return 0.0;
        if (dist >= o.dist) return o.time;
        const auto it = std::lower_bound(o.trace.begin(), o.trace.end(), dist,
                                         [](const Point& p, double d) { return p.dist < d; });
        const Point b = it == o.trace.end() ? Point{ o.dist, o.time } : *it;
        const Point a = it == o.trace.begin() ? b : *(it - 1);
        return b.dist - a.dist > 0.01 ? a.time + (b.time - a.time) * (dist - a.dist) / (b.dist - a.dist) : a.time;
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
        s_running = false;
        s_lastET = -1.0;
        Publish(st);
        return;
    }

    char key[160];
    _snprintf_s(key, _TRUNCATE, "%.64s|%.64s", info.mTrackName, me->mVehicleName);
    if (strcmp(key, s_key) != 0)
    {
        strcpy_s(s_key, key);
        s_best = OutLap{};
        s_running = false;
        s_lastET = -1.0;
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
        if (dt < 0.0 || dt > 1.5 || (!inPits && fabs(step) > 250.0)) { s_running = false; crossed = false; }
    }
    s_lastET = et;
    s_lastDist = dist;

    if (inPits && still && (me->mInGarageStall || me->mPitState == 3))
    {
        // In the garage (or the pit box): the clock starts when the car moves.
        s_now = OutLap{};
        s_running = s_driven = true;
        s_leftPits = false;
    }
    else if (s_running)
    {
        if (!g_localPlayerDriving.load(std::memory_order_relaxed)) s_driven = false;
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
            // The newest one replaces it, unless it is over a quarter slower
            // (a spin, traffic).
            if (s_driven && s_now.time > 5.0 && (s_best.time <= 0.0 || s_now.time < s_best.time * 1.25))
            {
                s_best = s_now;
                Log::Write("LastFlyer: garage to the line %.1f s", s_best.time);
            }
        }
    }

    const double left = info.mEndET > 0.0 && info.mEndET < 1.0e8 ? info.mEndET - et : -1.0;
    if (info.mSession >= 5 && info.mSession <= 8 && info.mGamePhase < 8 && left > 0.0)
    {
        const double pace = me->mBestLapTime > 5.0 ? me->mBestLapTime : me->mEstimatedLapTime;
        double need = -1.0;            // seconds from here to the line
        const bool outLap = inPits || s_running;
        if (outLap && s_best.time > 0.0)
            need = s_running ? (std::max)(0.0, s_best.time - TimeAt(s_best, s_now.dist)) : s_best.time;
        else if (pace > 5.0)
        {
            double metres = len - dist;
            if (outLap)
            {
                // Garage before the line, pit exit after it: a whole lap more.
                if (inPits && dist > len * 0.5) metres += len;
                // Guesses, used only until an out lap was measured: an out lap
                // is 20 % slower than a flying one, the pit lane costs 20 s.
                need = pace * 1.2 * metres / len + (inPits ? 20.0 : 0.0);
                st.estimate = true;
            }
            else
                need = pace * metres / len;
        }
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
