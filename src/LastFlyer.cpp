// Time left to start one more flying lap: see LastFlyer.h.
#include "LastFlyer.h"
#include "InternalsPlugin.hpp"
#include <windows.h>
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <string>
#include <vector>
#include "LapDelta.h"
#include "Log.h"
#include "Persist.h"
#include "StoreFile.h"

namespace
{
    const double kShowSeconds = 300.0;     // the last 5 minutes (user, 2026-12-13)

    // Guesses, used until an out lap was measured. From the user's recordings
    // of 2026-12-20 to -30 (five tracks, about 40 out laps): an out lap is
    // about 5 % slower than a flying one, the garage to the pit exit takes 2 to
    // 18 s. It was 20 % and 20 s, which came out 20 to 40 s too long.
    const double kOutLapFactor = 1.05;
    const double kPitLaneSeconds = 10.0;
    const double kPitLaneSpeed = 16.0;     // m/s, a 60 km/h limit
    // A measured out lap this far from the guess does not count: a spin,
    // traffic, a look around the track, or a car already near the pit exit.
    const double kOutLapSlow = 1.15, kOutLapFast = 0.85;
    // Out laps: the fastest ones are kept on disk, and the fastest that counts
    // is used, with a margin to leave the pits by (user, 2026-12-30). Flying
    // laps: the fastest of the last few, so rain counts after a few laps.
    const size_t kKeepOuts = 10, kKeepLaps = 5;
    const double kMarginSeconds = 5.0;
    const double kSavedStepMeters = 25.0;  // between the points in the file

    struct Point { double dist, time; };   // metres and seconds since the start of the run
    // An out lap (from the garage) or a flying lap (from the line).
    struct Run { std::vector<Point> trace; double dist = 0.0, time = 0.0, startDist = 0.0; std::string date; };

    // Scoring thread only.
    std::vector<Run> s_outs;       // the record of out laps, fastest first
    std::vector<Run> s_laps;       // whole flying laps, timed here: some servers give no lap times
    Run s_now;                     // the out lap being driven
    Run s_lap;                     // the flying lap being driven
    bool s_lapRunning = false;     // s_lap started at the line and is still whole
    std::string s_key;             // car + track they belong to (LapDelta's file key)
    bool s_running = false;        // s_now started at the garage and is still whole
    bool s_leftPits = false;       // ... and has left the pit lane
    bool s_driven = false;         // ... and driven by you all the way
    double s_leftET = 0.0;
    double s_lastET = -1.0, s_lastDist = -1.0;

    SRWLOCK s_lock = SRWLOCK_INIT;
    LastFlyer::State s_state;

    // Scoring thread <-> save thread, under s_fileLock. No file work under it.
    SRWLOCK s_fileLock = SRWLOCK_INIT;
    std::string s_loadKey, s_saveKey;      // empty = nothing asked for
    std::vector<Run> s_saveRuns;
    std::string s_loadedKey;               // s_loadedRuns is what this file held
    std::vector<Run> s_loadedRuns;
    bool s_loadedReady = false;
    bool s_haveFile = false;               // scoring thread: the file has been read, so it may be written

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

    // Into the record, fastest first; false if it is too slow for it.
    bool Record(const Run& r)
    {
        const auto at = std::upper_bound(s_outs.begin(), s_outs.end(), r,
                                         [](const Run& a, const Run& b) { return a.time < b.time; });
        if (at == s_outs.end() && s_outs.size() >= kKeepOuts) return false;
        s_outs.insert(at, r);
        if (s_outs.size() > kKeepOuts) s_outs.pop_back();
        return true;
    }

    void RequestSave()
    {
        AcquireSRWLockExclusive(&s_fileLock);
        s_saveKey = s_key;
        s_saveRuns = s_outs;
        ReleaseSRWLockExclusive(&s_fileLock);
        Persist::RequestLearned();
    }

    void OutLapPath(const std::string& key, char* out, size_t outSize)
    {
        char dir[MAX_PATH];
        LapDeltaStore::SaveDir(dir, sizeof(dir));
        _snprintf_s(out, outSize, _TRUNCATE, "%s\\%s.outlaps", dir, key.c_str());
    }

    // Save thread. "outlaps 1", then per lap a line
    // "lap,<seconds>,<metres>,<start distance>,<date>,<points>" and its points.
    bool WriteOutLaps(const std::string& key, const std::vector<Run>& runs)
    {
        char path[MAX_PATH], tmp[StoreFile::kTmpPathSize];
        OutLapPath(key, path, sizeof(path));
        FILE* f = StoreFile::Begin(path, tmp, sizeof(tmp), "w");
        if (!f) return false;
        fputs("outlaps 1\n", f);
        for (const Run& r : runs)
        {
            std::vector<Point> thin;
            for (const Point& p : r.trace)
                if (thin.empty() || p.dist >= thin.back().dist + kSavedStepMeters) thin.push_back(p);
            fprintf(f, "lap,%.3f,%.1f,%.1f,%s,%d\n", r.time, r.dist, r.startDist, r.date.c_str(), static_cast<int>(thin.size()));
            for (const Point& p : thin) fprintf(f, "%.1f,%.3f\n", p.dist, p.time);
        }
        return StoreFile::Commit(f, tmp, path);
    }

    // Save thread. Whole laps only: a damaged one ends the reading.
    void ReadOutLaps(const std::string& key, std::vector<Run>& runs)
    {
        char path[MAX_PATH], line[160];
        OutLapPath(key, path, sizeof(path));
        FILE* f = nullptr;
        if (fopen_s(&f, path, "r") != 0 || !f) return;
        if (fgets(line, sizeof(line), f) && strncmp(line, "outlaps 1", 9) == 0)
            while (runs.size() < kKeepOuts && fgets(line, sizeof(line), f))
            {
                Run r;
                char date[32] = "";
                int points = 0;
                if (sscanf_s(line, "lap,%lf,%lf,%lf,%31[^,],%d", &r.time, &r.dist, &r.startDist, date,
                             static_cast<unsigned>(sizeof(date)), &points) != 5) break;
                bool ok = r.time > 5.0 && r.time < 3600.0 && r.dist > 100.0 && r.dist < 1.0e5 && points > 0 && points < 10000;
                r.date = date;
                for (int i = 0; ok && i < points; ++i)
                {
                    Point p{};
                    ok = fgets(line, sizeof(line), f) && sscanf_s(line, "%lf,%lf", &p.dist, &p.time) == 2
                         && std::isfinite(p.dist) && std::isfinite(p.time)
                         && (r.trace.empty() || (p.dist > r.trace.back().dist && p.time >= r.trace.back().time));
                    if (ok) r.trace.push_back(p);
                }
                if (!ok) break;
                runs.push_back(r);
            }
        fclose(f);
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

    if (g_lapDelta.CurrentKey() != s_key)
    {
        s_key = g_lapDelta.CurrentKey();
        Forget();
        s_haveFile = false;
        AcquireSRWLockExclusive(&s_fileLock);
        s_loadKey = s_key;
        s_loadedReady = false;
        ReleaseSRWLockExclusive(&s_fileLock);
        if (!s_key.empty()) Persist::RequestLoad();
    }
    if (!s_haveFile)
    {
        std::vector<Run> loaded;
        AcquireSRWLockExclusive(&s_fileLock);
        if (s_loadedReady && s_loadedKey == s_key)
        {
            loaded.swap(s_loadedRuns);
            s_loadedReady = false;
            s_haveFile = true;
        }
        ReleaseSRWLockExclusive(&s_fileLock);
        const bool own = !s_outs.empty();      // driven before the file was read
        for (const Run& r : loaded) Record(r);
        if (s_haveFile && own) RequestSave();
        if (!loaded.empty()) Log::Write("LastFlyer: %d out laps on record, fastest %.1f s", static_cast<int>(loaded.size()), s_outs.front().time);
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
            // Only whole ones: as long as from the garage to the line, or a lap
            // more. A gap in the data gave one that looked very fast.
            const double whole = len - s_now.startDist;
            const bool complete = fabs(s_now.dist - whole) < 150.0 || fabs(s_now.dist - whole - len) < 150.0;
            if (s_driven && complete && s_now.time > 5.0)
            {
                SYSTEMTIME now;
                GetLocalTime(&now);
                char date[32];
                _snprintf_s(date, _TRUNCATE, "%04d-%02d-%02d %02d:%02d", now.wYear, now.wMonth, now.wDay, now.wHour, now.wMinute);
                s_now.date = date;
                const bool kept = Record(s_now);
                Log::Write("LastFlyer: garage to the line %.1f s%s", s_now.time, kept ? "" : " (too slow for the record)");
                if (kept && s_haveFile) RequestSave();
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
        // From here at the pace of the fastest out lap on record that counts. By
        // the distance still to go: the garage is not always the same one. What
        // a lap that began nearer the pit exit lacks is driven at pit lane speed.
        for (const Run& r : s_outs)
        {
            if (!outLap) break;
            const double g = pace > 5.0 ? guess(r.startDist, kPitLaneSeconds) : 0.0;
            if (g > 0.0 && (r.time > g * kOutLapSlow || r.time < g * kOutLapFast)) continue;
            double toGo = len - dist;
            if (inPits && dist > len * 0.5 && r.dist > len * 0.5) toGo += len;
            const double from = r.dist - toGo;
            const double n = (std::max)(0.0, r.time - TimeAt(r, from)) + (from < 0.0 ? -from / kPitLaneSpeed : 0.0);
            if (need < 0.0 || n < need) need = n;
        }
        if (need < 0.0 && outLap && pace > 5.0)
        {
            need = inPits ? guess(dist, (std::max)(0.0, kPitLaneSeconds - (s_running ? s_now.time : 0.0)))
                          : flying(dist) * kOutLapFactor;
            st.estimate = true;
        }
        else if (!outLap && pace > 5.0)
            need = flying(dist);
        if (need >= 0.0)
        {
            // The margin is for leaving the pits; once on the track it is the
            // real time to spare.
            st.seconds = left - need - (inPits ? kMarginSeconds : 0.0);
            st.toLine = need;
            st.onFlyer = !outLap;
            st.onOutLap = s_running && s_now.time > 0.0;
            // Earlier where the out lap itself takes most of 5 minutes.
            st.show = left <= (std::max)(kShowSeconds, need + 60.0);
        }
    }
    Publish(st);
}

void LastFlyer::FlushIfDirty(bool loadOnly)
{
    std::string load, save;
    std::vector<Run> runs;
    AcquireSRWLockExclusive(&s_fileLock);
    load.swap(s_loadKey);
    if (!loadOnly) { save.swap(s_saveKey); runs.swap(s_saveRuns); }
    ReleaseSRWLockExclusive(&s_fileLock);
    if (!save.empty())
    {
        static int s_failures = 0;             // in a row
        if (WriteOutLaps(save, runs)) s_failures = 0;
        else if (++s_failures <= 3)
        {
            AcquireSRWLockExclusive(&s_fileLock);
            if (s_saveKey.empty()) { s_saveKey = save; s_saveRuns.swap(runs); }   // again next pass
            ReleaseSRWLockExclusive(&s_fileLock);
        }
    }
    if (!load.empty())
    {
        std::vector<Run> read;
        ReadOutLaps(load, read);
        AcquireSRWLockExclusive(&s_fileLock);
        if (s_loadKey.empty())                 // else the car has changed again
        {
            s_loadedKey = load;
            s_loadedRuns.swap(read);
            s_loadedReady = true;
        }
        ReleaseSRWLockExclusive(&s_fileLock);
    }
}

LastFlyer::State LastFlyer::Read()
{
    AcquireSRWLockShared(&s_lock);
    const State st = s_state;
    ReleaseSRWLockShared(&s_lock);
    return st;
}
