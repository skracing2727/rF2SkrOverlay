#include "TyreSave.h"
#include <initializer_list>
#include "PitWindow.h"
#include "TyreWear.h"
#include "FuelStore.h"
#include "Renderer.h"
#include "Config.h"
#include "Layout.h"
#include "Log.h"
#include "Persist.h"
#include "RenderThrottle.h"
#include "StoreFile.h"
#include <atomic>
#include <cmath>
#include <cstdio>
#include <cstring>

// The bookkeeping (Update) runs on the scoring thread and Draw on the render
// thread; neither opens the profile file itself: loading and saving are
// handed to the save thread (TyreSave::FlushIfDirty, run by Persist.cpp) and
// the result picked up on a later update -- the same hand-over as FuelSave.cpp.
namespace
{
    const int kBins = 50;
    float s_profile[4][kBins + 1] = {};   // per tyre: cumulative share of a lap's wear, 0..1
    bool s_haveProfile[4] = {};
    char s_profilePath[MAX_PATH] = "";
    char s_fuelProfilePath[MAX_PATH] = "";
    char s_seedPath[MAX_PATH] = "";       // old per-class profile, read if s_profilePath is missing

    float s_lapWorn[4][kBins + 1];        // this lap: wear % on reaching each bin, -1 = not reached
    bool s_lapClean = false;
    bool s_lapDriven = false;   // driven by you all lap: gates learning only (review F252)

    long s_lap = -1;
    double s_wornAtLapStart[4] = { -1, -1, -1, -1 }; // wear % (0 = fresh) at the current lap's start
    double s_prevRemaining[4] = { -1, -1, -1, -1 };
    double s_target[4] = { -1, -1, -1, -1 };          // required wear %/lap, this lap
    double s_lastLap[4] = { -1, -1, -1, -1 };         // last lap's wear %
    double s_lastLapTarget[4] = { -1, -1, -1, -1 };   // what was required on that lap
    double s_wearSum[4] = {};             // this set: summed wear % of completed laps
    int s_wearLaps[4] = {};               //            and how many laps
    // Driving time on each wheel's set: a fronts-only stop restarts only the
    // fronts' clocks (review F25).
    double s_setSeconds[4] = {};
    double s_driveSeconds = 0.0;          // driving time, never reset
    double s_driveAtLapStart = -1.0;
    double s_pace = 0.0;                  // clean-lap pace for laps left (review F21)
    float s_cfgMinutes = -1.0f, s_cfgWear = -1.0f; // target settings the targets were worked from
    bool s_fracSettle = false;            // lap changed, scoring lapFrac not yet in the new lap (F26)
    std::atomic<bool> s_resetRequested{ false };
    double s_lapFracNow = 0.0;            // settled lap fraction, for Draw's live tint

    // Everything above: written by Update (scoring thread, exclusive), read
    // by Draw (render thread, shared). Review F25.
    SRWLOCK s_stateLock = SRWLOCK_INIT;

    // Hand-over between Update (scoring thread) and FlushIfDirty (save thread).
    // s_ioLock is only ever held to copy these, never across file I/O.
    SRWLOCK s_ioLock = SRWLOCK_INIT;
    struct ProfileIo
    {
        bool saveDirty = false;               // a learned profile is waiting to be written
        char savePath[MAX_PATH] = "";
        float save[4][kBins + 1] = {};
        bool loadPending = false;             // Update wants loadPath read
        char loadPath[MAX_PATH] = "";
        char seedPath[MAX_PATH] = "";
        bool loadDone = false;                // read: result below, for loadPath
        bool loadOk = false;
        float loaded[4][kBins + 1] = {};
    } s_io;
    std::atomic<bool> s_loadReady{ false };      // loadDone, checked without the lock
    bool s_loadWaiting = false;                  // scoring thread: s_profilePath's file not applied yet (nothing is learned until it is)

    // Update: a new car+track's profile (s_profilePath already set).
    // Until it arrives each tyre's share is the plain distance fraction,
    // exactly as for a car+track with no profile yet.
    void RequestLoad()
    {
        for (int w = 0; w < 4; ++w) s_haveProfile[w] = false;
        s_loadWaiting = true;
        AcquireSRWLockExclusive(&s_ioLock);
        strcpy_s(s_io.loadPath, s_profilePath);
        strcpy_s(s_io.seedPath, s_seedPath);
        s_io.loadPending = true;
        s_io.loadDone = false;
        s_loadReady.store(false);
        ReleaseSRWLockExclusive(&s_ioLock);
        // Load only: a car change mid-lap must not write anything (review F275).
        Persist::RequestLoad();
    }

    // Update, each call while a load is outstanding.
    void ApplyLoadIfReady()
    {
        if (!s_loadWaiting || !s_loadReady.load())
            return;
        AcquireSRWLockExclusive(&s_ioLock);
        const bool mine = s_io.loadDone && strcmp(s_io.loadPath, s_profilePath) == 0;
        if (mine)
        {
            if (s_io.loadOk)
                memcpy(s_profile, s_io.loaded, sizeof(s_profile));
            for (int w = 0; w < 4; ++w) s_haveProfile[w] = s_io.loadOk;
        }
        s_io.loadDone = false;
        s_loadReady.store(false);
        ReleaseSRWLockExclusive(&s_ioLock);
        if (mine)
            s_loadWaiting = false;
    }

    // Update, after learning a lap: written by the next save pass.
    void QueueSave()
    {
        if (!s_profilePath[0]) return;
        for (int w = 0; w < 4; ++w) if (!s_haveProfile[w]) return;
        AcquireSRWLockExclusive(&s_ioLock);
        strcpy_s(s_io.savePath, s_profilePath);
        memcpy(s_io.save, s_profile, sizeof(s_io.save));
        s_io.saveDirty = true;
        ReleaseSRWLockExclusive(&s_ioLock);
        // Learned at the line, but a frame or more after the line's own
        // save request may already have been served.
        Persist::RequestLearned();
    }

    // Save thread only.
    bool ReadProfile(const char* path, float out[4][kBins + 1])
    {
        FILE* f = nullptr;
        if (!path[0] || fopen_s(&f, path, "r") != 0 || !f) return false;
        int n = 0;
        for (; n <= kBins; ++n)
            if (fscanf_s(f, "%f %f %f %f", &out[0][n], &out[1][n], &out[2][n], &out[3][n]) != 4) break;
        fclose(f);
        if (n != kBins + 1) return false;
        // Hand-edited file: reject nan/inf, then clamp and order it the way
        // LearnLap would (review F388).
        for (int w = 0; w < 4; ++w)
        {
            for (int i = 0; i <= kBins; ++i)
                if (!std::isfinite(out[w][i])) return false;
            out[w][0] = 0.0f;
            out[w][kBins] = 1.0f;
            for (int i = 1; i < kBins; ++i)
            {
                float v = out[w][i];
                if (v < out[w][i - 1]) v = out[w][i - 1];
                if (v > 1.0f) v = 1.0f;
                out[w][i] = v;
            }
        }
        return true;
    }

    bool WriteProfile(const char* path, const float profile[4][kBins + 1])
    {
        char tmp[StoreFile::kTmpPathSize];
        FILE* f = StoreFile::Begin(path, tmp, sizeof(tmp), "w");
        if (!f) { Log::Write("TyreSave: cannot write %s", path); return false; }
        for (int i = 0; i <= kBins; ++i)
            fprintf(f, "%.5f %.5f %.5f %.5f\n", profile[0][i], profile[1][i], profile[2][i], profile[3][i]);
        if (!StoreFile::Commit(f, tmp, path))
        {
            Log::Write("TyreSave: cannot write %s", path);
            return false;
        }
        return true;
    }

    void LearnLap(int w, double lapTotal)
    {
        if (lapTotal < 0.02) return;
        float share[kBins + 1];
        share[0] = 0.0f;
        share[kBins] = 1.0f;
        int missing = 0;
        for (int i = 1; i < kBins; ++i)
        {
            if (s_lapWorn[w][i] < 0.0f) { ++missing; share[i] = -1.0f; continue; }
            share[i] = static_cast<float>(s_lapWorn[w][i] / lapTotal);
        }
        if (missing > kBins / 10) return;
        for (int i = 1; i < kBins; ++i)
        {
            if (share[i] >= 0.0f) continue;
            int j = i + 1;
            while (j < kBins && share[j] < 0.0f) ++j;
            const float a = share[i - 1], b = share[j];
            share[i] = a + (b - a) / static_cast<float>(j - (i - 1));
        }
        for (int i = 1; i <= kBins; ++i)
        {
            if (share[i] < share[i - 1]) share[i] = share[i - 1];
            if (share[i] > 1.0f) share[i] = 1.0f;
        }
        if (!s_haveProfile[w])
            for (int i = 0; i <= kBins; ++i) s_profile[w][i] = share[i];
        else
            for (int i = 0; i <= kBins; ++i) s_profile[w][i] = 0.7f * s_profile[w][i] + 0.3f * share[i];
        s_haveProfile[w] = true;
    }

    double ShareAt(int w, double frac)
    {
        if (frac <= 0.0) return 0.0;
        if (frac >= 1.0) return 1.0;
        if (!s_haveProfile[w]) return frac;
        const double x = frac * kBins;
        const int i = static_cast<int>(x);
        const double t = x - i;
        return s_profile[w][i] + (s_profile[w][i + 1] - s_profile[w][i]) * t;
    }

    void ResetLapTrace()
    {
        for (int w = 0; w < 4; ++w)
        {
            for (int i = 0; i <= kBins; ++i) s_lapWorn[w][i] = -1.0f;
            s_lapWorn[w][0] = 0.0f;
        }
    }

    // mask: bit per wheel that got fresh tyres.
    void NewSet(unsigned mask = 0xF)
    {
        for (int w = 0; w < 4; ++w)
        {
            if (!(mask & (1u << w))) continue;
            s_setSeconds[w] = 0.0;
            s_target[w] = -1.0; s_lastLap[w] = -1.0; s_lastLapTarget[w] = -1.0; s_wearSum[w] = 0.0; s_wearLaps[w] = 0;
        }
        s_lapClean = false;
        Log::Write("TyreSave: fresh tyres (mask %X), set clock restarted", mask);
    }

    // Required wear per lap: what is left to the target wear (from the lap
    // start), over the laps that still fit in each set's target time.
    // 0 = already at/over the max wear with time left.
    void ComputeTargets(const TyreSaveConfig& cfg, double fallbackLapTime)
    {
        s_cfgMinutes = cfg.targetMinutes;
        s_cfgWear = cfg.targetWearPercent;
        const double lapTime = s_pace > 5.0 ? s_pace : fallbackLapTime;
        if (!(lapTime > 5.0) || s_wornAtLapStart[0] < 0.0) return;
        double lapsLeft[4];
        for (int w = 0; w < 4; ++w)
        {
            lapsLeft[w] = (cfg.targetMinutes * 60.0 - s_setSeconds[w]) / lapTime;
            const double left = cfg.targetWearPercent - s_wornAtLapStart[w];
            s_target[w] = (lapsLeft[w] > 0.5) ? (left > 0.0 ? left / lapsLeft[w] : 0.0) : -1.0;
        }
        Log::Write("TyreSave: lap targets %.3f %.3f %.3f %.3f %%/lap (%.1f laps left FL, pace %.1f s)",
                   s_target[0], s_target[1], s_target[2], s_target[3], lapsLeft[0], lapTime);
    }

    // s_stateLock held. See TyreSave::LapsToTarget.
    bool WorstLife(const TyreWearStore::State& tyres, double& now, double& fresh)
    {
        now = fresh = 1e9;
        if (!tyres.valid) return false;
        for (int w = 0; w < 4; ++w)
        {
            const double avg = s_wearLaps[w] > 0 ? s_wearSum[w] / s_wearLaps[w] : 0.0;
            if (!(avg > 0.001)) return false;
            const double worn = 100.0 - tyres.wheel[w].remainingPercent;
            now = (std::min)(now, (std::max)(0.0, g_tyreSaveConfig.targetWearPercent - worn) / avg);
            fresh = (std::min)(fresh, g_tyreSaveConfig.targetWearPercent / avg);
        }
        return fresh > 0.0;
    }

    // amber on target -> green under / red over; t in -1..1
    void DeltaColour(double t, float& r, float& g, float& b)
    {
        if (t > 1.0) t = 1.0;
        if (t < -1.0) t = -1.0;
        const float ar = 1.0f, ag = 0.75f, ab = 0.15f;
        if (t >= 0.0)
        {
            const float k = static_cast<float>(t);
            r = ar + (0.95f - ar) * k; g = ag + (0.25f - ag) * k; b = ab + (0.2f - ab) * k;
        }
        else
        {
            const float k = static_cast<float>(-t);
            r = ar + (0.2f - ar) * k; g = ag + (0.85f - ag) * k; b = ab + (0.3f - ab) * k;
        }
    }
}

bool TyreSave::LapsToTarget(double& now, double& fresh)
{
    const TyreWearStore::State tyres = g_tyreWear.Read();
    AcquireSRWLockShared(&s_stateLock);
    const bool ok = WorstLife(tyres, now, fresh);
    ReleaseSRWLockShared(&s_stateLock);
    return ok;
}

void TyreSave::RequestReset()
{
    s_resetRequested.store(true);
}

void TyreSave::FlushIfDirty(bool loadOnly)
{
    // Save thread, any time (see Persist.cpp): copy out under s_ioLock,
    // touch the disk after letting go. Writes before reading, so a profile
    // saved and then asked for again comes back as saved.
    bool doSave = false, doLoad = false;
    char savePath[MAX_PATH] = "", loadPath[MAX_PATH] = "", seedPath[MAX_PATH] = "";
    float save[4][kBins + 1];
    AcquireSRWLockExclusive(&s_ioLock);
    if (!loadOnly && s_io.saveDirty)
    {
        strcpy_s(savePath, s_io.savePath);
        memcpy(save, s_io.save, sizeof(save));
        s_io.saveDirty = false;
        doSave = true;
    }
    if (s_io.loadPending)
    {
        strcpy_s(loadPath, s_io.loadPath);
        strcpy_s(seedPath, s_io.seedPath);
        s_io.loadPending = false;
        doLoad = true;
    }
    ReleaseSRWLockExclusive(&s_ioLock);

    // A failed write is queued again (review F278), unless a newer save
    // replaced it; a few tries only, so a read-only folder can't spin.
    static int s_saveFailures = 0;
    if (doSave)
    {
        if (WriteProfile(savePath, save))
            s_saveFailures = 0;
        else if (++s_saveFailures <= 3)
        {
            AcquireSRWLockExclusive(&s_ioLock);
            if (!s_io.saveDirty)
            {
                strcpy_s(s_io.savePath, savePath);
                memcpy(s_io.save, save, sizeof(s_io.save));
                s_io.saveDirty = true;
            }
            ReleaseSRWLockExclusive(&s_ioLock);
        }
    }
    if (doLoad)
    {
        float loaded[4][kBins + 1] = {};
        bool ok = ReadProfile(loadPath, loaded);
        // Per-car keys (2026-11-24): seeded once from the old per-class file.
        if (!ok && seedPath[0] && !StoreFile::Exists(loadPath) && ReadProfile(seedPath, loaded))
        {
            ok = true;
            Log::Write("TyreSave: no tyre profile yet at %s -- seeded from old class file %s", loadPath, seedPath);
        }
        AcquireSRWLockExclusive(&s_ioLock);
        // Dropped if Update has asked for another file in the meantime.
        if (!s_io.loadPending && strcmp(s_io.loadPath, loadPath) == 0)
        {
            memcpy(s_io.loaded, loaded, sizeof(s_io.loaded));
            s_io.loadOk = ok;
            s_io.loadDone = true;
            s_loadReady.store(true);
        }
        ReleaseSRWLockExclusive(&s_ioLock);
    }
}

void TyreSave::Update()
{
    // Scoring thread (~5 Hz, after the fuel and tyre-wear stores), whether
    // or not the panel shows: the set clock and lap bookkeeping used to run
    // in Draw and stopped while the panel was hidden (review F25).
    const FuelStore::State fuel = g_fuelStore.Read();
    const TyreWearStore::State tyres = g_tyreWear.Read();
    if (!fuel.valid || !tyres.valid)
        return;
    const TyreSaveConfig& cfg = g_tyreSaveConfig;

    AcquireSRWLockExclusive(&s_stateLock);
    double lapFrac = fuel.currentLapFractional - floor(fuel.currentLapFractional);
    if (lapFrac < 0.0) lapFrac = 0.0;
    const double lapTime = fuel.lastLapTimeSeconds;
    // Scoring's lap position lags telemetry's lap change by up to 200 ms:
    // hold it at 0 until it has wrapped into the new lap (review F26).
    if (s_fracSettle)
    {
        if (lapFrac < 0.5) s_fracSettle = false;
        else lapFrac = 0.0;
    }

    double worn[4];
    for (int w = 0; w < 4; ++w) worn[w] = 100.0 - tyres.wheel[w].remainingPercent;

    if (s_resetRequested.exchange(false))
    {
        // Session ended: rF2 fits fresh tyres for the next one (F353).
        NewSet();
        s_lap = -1;
        s_pace = 0.0;
        s_driveAtLapStart = -1.0;
        for (int w = 0; w < 4; ++w) { s_prevRemaining[w] = -1.0; s_wornAtLapStart[w] = -1.0; }
        s_fuelProfilePath[0] = 0;   // re-read the profile below
    }
    // Per car+track profile file, next to the fuel one.
    if (strcmp(fuel.profilePath, s_fuelProfilePath) != 0)
    {
        strcpy_s(s_fuelProfilePath, fuel.profilePath);
        strcpy_s(s_profilePath, fuel.profilePath);
        char* dot = strstr(s_profilePath, "_profile.txt");
        if (dot) strcpy_s(dot, sizeof(s_profilePath) - (dot - s_profilePath), "_tyreprofile.txt");
        else s_profilePath[0] = 0;
        strcpy_s(s_seedPath, fuel.legacyProfilePath);
        char* seedDot = strstr(s_seedPath, "_profile.txt");
        if (seedDot) strcpy_s(seedDot, sizeof(s_seedPath) - (seedDot - s_seedPath), "_tyreprofile.txt");
        else s_seedPath[0] = 0;
        RequestLoad();
        s_lap = -1;
        NewSet();
    }
    ApplyLoadIfReady();

    // Fresh tyres (any wheel's remaining life jumps up): new set.
    // Any rise past noise counts, even after <1% wear (review F387); only
    // the changed wheels restart (F25).
    unsigned fresh = 0;
    for (int w = 0; w < 4; ++w)
    {
        if (s_prevRemaining[w] >= 0.0 && tyres.wheel[w].remainingPercent > s_prevRemaining[w] + 0.05)
            fresh |= 1u << w;
        s_prevRemaining[w] = tyres.wheel[w].remainingPercent;
    }
    if (fresh)
    {
        NewSet(fresh);
        for (int w = 0; w < 4; ++w) if (fresh & (1u << w)) s_wornAtLapStart[w] = worn[w];
    }

    if (fuel.telemLapNumber != s_lap)
    {
        if (s_lap >= 0 && fuel.telemLapNumber == s_lap + 1 && s_wornAtLapStart[0] >= 0.0)
        {
            bool learned = false;
            // Pace from clean laps only: a pit or safety-car lap creeps it
            // up slowly, a faster lap pulls it down quickly (review F21).
            if (s_lapClean)
            {
                double cand = lapTime > 5.0 ? lapTime
                            : (s_driveAtLapStart >= 0.0 ? s_driveSeconds - s_driveAtLapStart : 0.0);
                if (cand > 5.0)
                {
                    if (s_pace <= 5.0) s_pace = cand;
                    else if (cand < s_pace) s_pace = 0.5 * (s_pace + cand);
                    else s_pace += 0.2 * ((cand < s_pace * 1.1 ? cand : s_pace * 1.1) - s_pace);
                }
            }
            for (int w = 0; w < 4; ++w)
            {
                const double used = worn[w] - s_wornAtLapStart[w];
                if (used <= 0.0) continue;
                // Partial out-laps and pit laps are not representative (F20).
                if (s_lapClean)
                {
                    s_wearSum[w] += used;
                    ++s_wearLaps[w];
                }
                // 0 = over the max: keep showing Last, it is over budget (F24).
                if (s_target[w] >= 0.0)
                {
                    s_lastLap[w] = used;
                    s_lastLapTarget[w] = s_target[w];
                }
                // Not while the saved profile is still on its way in:
                // learning onto "none yet" would overwrite it.
                if (s_lapClean && s_lapDriven && !s_loadWaiting) { LearnLap(w, used); learned = true; }
            }
            if (learned) QueueSave();
        }
        s_lap = fuel.telemLapNumber;
        for (int w = 0; w < 4; ++w) s_wornAtLapStart[w] = worn[w];
        ResetLapTrace();
        s_lapClean = !fuel.inPits;
        s_lapDriven = true;
        s_driveAtLapStart = s_driveSeconds;
        if (lapFrac > 0.9) { s_fracSettle = true; lapFrac = 0.0; }
        ComputeTargets(cfg, lapTime);
    }
    else if (cfg.targetMinutes != s_cfgMinutes || cfg.targetWearPercent != s_cfgWear)
        ComputeTargets(cfg, lapTime);   // a knob turned: do not wait for the line (F21)

    // Set clock: only time actually driven on track (lap progress moving,
    // not in the pits). Adding whole lap times instead counted any garage
    // or pit-lane wait inside a lap, which could add hours.
    {
        static LARGE_INTEGER s_clkPrev = {};
        static double s_lastProgress = -1.0;
        LARGE_INTEGER q, qf;
        QueryPerformanceCounter(&q);
        QueryPerformanceFrequency(&qf);
        double cdt = s_clkPrev.QuadPart ? static_cast<double>(q.QuadPart - s_clkPrev.QuadPart) / qf.QuadPart : 0.0;
        s_clkPrev = q;
        const bool moving = s_lastProgress >= 0.0 && fuel.currentLapFractional != s_lastProgress;
        s_lastProgress = fuel.currentLapFractional;
        // Called at ~5 Hz with lap progress: stop once it has stalled for 1 s.
        static double s_stall = 0.0;
        s_stall = moving ? 0.0 : s_stall + (cdt > 0.0 && cdt < 0.5 ? cdt : 1.0);
        if (cdt > 0.0 && cdt < 0.5 && !fuel.inPits && s_stall < 1.0)
        {
            s_driveSeconds += cdt;
            for (int w = 0; w < 4; ++w) s_setSeconds[w] += cdt;
        }
    }

    if (fuel.inPits || fuel.raceStartLap) s_lapClean = false;
    if (!g_localPlayerDriving.load(std::memory_order_relaxed)) s_lapDriven = false;
    const int bin = static_cast<int>(lapFrac * kBins);
    if (bin > 0 && bin < kBins)
        for (int w = 0; w < 4; ++w)
            if (s_lapWorn[w][bin] < 0.0f)
                s_lapWorn[w][bin] = static_cast<float>(worn[w] - s_wornAtLapStart[w]);
    s_lapFracNow = lapFrac;
    ReleaseSRWLockExclusive(&s_stateLock);
}

bool TyreSave::Draw(Renderer& renderer, int screenWidth, int screenHeight)
{
    TyreSaveConfig& cfg = g_tyreSaveConfig;
    if (!cfg.enabled || cfg.targetMinutes <= 0.0f)
        return false;

    // Medium tier (~25Hz): the box tint is eased over 1.5 s and the numbers
    // change once a lap (the bookkeeping is in Update). Bypassed in
    // layout mode so dragging/resizing stays smooth.
    static RenderThrottle s_throttle(0.04);
    if (!Layout::Active() && s_throttle.TryReplay(renderer))
        return true;
    RenderThrottle::Capture throttleCapture(s_throttle, renderer);

    const FuelStore::State fuel = g_fuelStore.Read();
    const TyreWearStore::State tyres = g_tyreWear.Read();
    const bool placeholder = Layout::Preview();
    const bool live = fuel.valid && tyres.valid;
    if (!live && !placeholder)
        return false;

    // Bookkeeping is done by Update; only read it here.
    AcquireSRWLockShared(&s_stateLock);
    const double lapFrac = s_lapFracNow;
    double worn[4];
    for (int w = 0; w < 4; ++w) worn[w] = 100.0 - tyres.wheel[w].remainingPercent;

    // Geometry (2160p reference): 2x2 boxes under a header. View 0: one box per
    // tyre, in car order, with all its values. View 1: one box per value, with
    // the four tyres in its corners (user, 2027-01-02).
    const bool byData = cfg.view == 1;
    const bool asTime = cfg.remainIn == 1;   // view 1: how long the tyre lasts as time, not laps
    const float s = static_cast<float>(screenHeight) / 2160.0f * (cfg.scale > 0.05f ? cfg.scale : 0.05f);
    const float gap = 10.0f * s;
    const float textPx = 34.0f * s;
    const float headPx = 40.0f * s;
    const float cornerPx = 36.0f * s;   // view 0: the tyre name and its bar
    const float inset = 6.0f * s;
    const float cellGap = 4.0f * s;     // view 1: between the tyres of one box
    // Sized to the widest text each box can show, so nothing spills out (user,
    // 2026-11-23 and 2026-12-01) and nothing moves when a value gets longer.
    const float numW = renderer.MeasureText("88.88%", textPx);
    const float cellHalfW = (std::max)(numW, renderer.MeasureText("8h 88m", textPx)) * 0.5f + 2.0f * inset;
    const float cellHalfH = textPx * 0.5f + 0.5f * inset;
    const float boxHalfW = byData
        ? (std::max)(2.0f * cellHalfW + cellGap * 0.5f + inset,
                     renderer.MeasureText("Laps remain", textPx) * 0.5f + inset)
        : (std::max)({ renderer.MeasureText("99+ laps 8h 88m", textPx),
                       renderer.MeasureText("Target ", textPx) + numW }) * 0.5f + 2.0f * inset;
    const float boxHalfH = byData ? (textPx + 4.0f * cellHalfH + cellGap) * 0.5f + inset
                                  : (cornerPx + 4.0f * textPx) * 0.5f + inset;
    const float cx = screenWidth * cfg.centerXFraction;
    const float cy = screenHeight * cfg.centerYFraction;
    // Registered as wide as the header too, so layout mode covers it (F27).
    // The header is no wider than the four boxes (user, 2026-12-19: "the text
    // at the top of the box is way wider than the boxes below"): smaller
    // letters where it would be. No "TYRES" in it any more.
    const float gridHalfW = 2.0f * boxHalfW + gap * 0.5f;
    const float headFullW = renderer.MeasureText("Target 88% wear  |  888:88 / 888:88", headPx) + 4.0f * inset;
    const float headDrawPx = headPx * (std::min)(1.0f, 2.0f * gridHalfW / headFullW);
    const float totalHalfW = gridHalfW;
    const float totalHalfH = 2.0f * boxHalfH + gap * 0.5f + (headPx + gap) * 0.5f + inset;
    // The pit window under the boxes, in a race or for a race length set for
    // practice; always there in layout mode, so the box is placed at its full size.
    const bool practiceRace = PitWindow::PracticeRaceSet(fuel);
    const bool showWindow = cfg.pitWindow && (placeholder || practiceRace || (fuel.valid && fuel.isRaceSession));
    const float winBarH = 18.0f * s, winLabelPx = 26.0f * s;
    const float winH = showWindow ? gap + textPx * 1.25f + winBarH + winLabelPx * 1.15f : 0.0f;
    Layout::Register("Tyre wear target", "TyreSave", "CenterXFraction", "CenterYFraction",
                     &cfg.centerXFraction, &cfg.centerYFraction,
                     cx, cy + winH * 0.5f, totalHalfW, totalHalfH + winH * 0.5f, &cfg.scale, "Scale");

    const bool prevBg = renderer.TextBackgroundEnabled();
    renderer.SetTextBackground(false);
    // One shaded plate behind the whole box, header included, so no text is
    // ever outside a shaded area (user, 2026-12-01).
    renderer.AddFilledRoundedRect(cx, cy + winH * 0.5f, totalHalfW, totalHalfH + winH * 0.5f, 8.0f * s, 0.0f, Config::Box("TyreSave").r, Config::Box("TyreSave").g, Config::Box("TyreSave").b, Config::Box("TyreSave").a);

    // Header: target and how far into the set's time.
    const float top = cy - totalHalfH + inset;
    {
        // The oldest set's clock (wheels can differ after a partial change).
        double setNow = 0.0;
        for (int w = 0; w < 4; ++w) if (s_setSeconds[w] > setNow) setNow = s_setSeconds[w];
        const int a = static_cast<int>(setNow), b = static_cast<int>(cfg.targetMinutes * 60.0f + 0.5f);
        char head[96];
        sprintf_s(head, "Target %.0f%% wear  |  %d:%02d / %d:%02d", cfg.targetWearPercent, a / 60, a % 60, b / 60, b % 60);
        renderer.AddText(cx, top + (headPx - headDrawPx) * 0.5f, head, headDrawPx, 0.9f, 0.9f, 0.9f, 1.0f, Renderer::HAlign::Center);
    }

    // Live tint, smoothed like the fuel bar.
    static LARGE_INTEGER s_prevQpc = {};
    static double s_smDelta[4] = {};
    LARGE_INTEGER now, freq;
    QueryPerformanceCounter(&now);
    QueryPerformanceFrequency(&freq);
    double dt = s_prevQpc.QuadPart ? static_cast<double>(now.QuadPart - s_prevQpc.QuadPart) / freq.QuadPart : 0.0;
    s_prevQpc = now;
    if (dt < 0.0 || dt > 1.0) dt = 1.0;

    const float gridTop = top + headPx + gap;
    // The box texts refresh 5x a second (user, 2026-11-24): readable instead
    // of twitching at the 25 Hz rebuild, which stays for the box colours.
    // Layout mode always shows the live values.
    // Bare values, no words: each view adds its own labels.
    struct WheelText { char laps[16], time[16], last[16], avg[16], target[16]; float t[3], a[3]; };
    static WheelText s_wt[4];
    static bool s_wtValid = false;
    static ULONGLONG s_wtMs = 0;
    const ULONGLONG wtNow = GetTickCount64();
    const bool wtDue = !s_wtValid || wtNow - s_wtMs >= 200 || Layout::Active();
    if (wtDue) { s_wtValid = true; s_wtMs = wtNow; }
    float tint[4][3];
    for (int w = 0; w < 4; ++w)
    {
        const bool haveTarget = live && s_target[w] > 0.0;
        const bool overMax = live && s_target[w] == 0.0;   // F24: over budget, not "on plan"
        float r = 0.15f, g = 0.15f, b = 0.15f;
        if (!std::isfinite(s_smDelta[w])) s_smDelta[w] = 0.0;
        if (overMax)
        {
            DeltaColour(1.0, r, g, b);
            r *= 0.55f; g *= 0.55f; b *= 0.55f;
        }
        else if (haveTarget)
        {
            const double used = worn[w] - s_wornAtLapStart[w];
            const double expected = s_target[w] * ShareAt(w, lapFrac);
            // Relative to the lap's requirement; fully coloured at +/-25%.
            const double rel = (used - expected) / (s_target[w] * 0.25);
            s_smDelta[w] += (rel - s_smDelta[w]) * (1.0 - exp(-dt / 1.5));
            DeltaColour(s_smDelta[w], r, g, b);
            r *= 0.55f; g *= 0.55f; b *= 0.55f;
        }
        tint[w][0] = r; tint[w][1] = g; tint[w][2] = b;
        if (!wtDue) continue;

        WheelText& wt = s_wt[w];
        // Last lap: how far over (+, red) or under (-, green) what that lap could
        // afford, not the wear itself, so it reads without the target next to it
        // (user, 2027-01-02). "--" while that lap had no target.
        wt.t[0] = wt.t[1] = wt.t[2] = 1.0f;
        if (live && s_lastLap[w] > 0.0 && s_lastLapTarget[w] >= 0.0)
        {
            const double diff = s_lastLap[w] - s_lastLapTarget[w];
            sprintf_s(wt.last, fabs(diff) < 9.995 ? "%+.2f%%" : "%+.1f%%", diff);
            const bool over = diff > 0.0;
            wt.t[0] = over ? 1.0f : 0.35f; wt.t[1] = over ? 0.35f : 0.95f; wt.t[2] = over ? 0.3f : 0.4f;
        }
        else strcpy_s(wt.last, "--");
        // The wear per lap it can still afford.
        if (haveTarget) sprintf_s(wt.target, "%.2f%%", s_target[w]);
        else strcpy_s(wt.target, overMax ? "Over" : "--");
        // Average wear per lap on this set, green if it is within what is
        // needed now, red if over. From it, how long the tyre lasts to the
        // target max wear: laps, and that as time at the clean-lap pace.
        const double avg = s_wearLaps[w] > 0 ? s_wearSum[w] / s_wearLaps[w] : -1.0;
        wt.a[0] = wt.a[1] = wt.a[2] = 0.95f;
        strcpy_s(wt.avg, "--"); strcpy_s(wt.laps, "--"); strcpy_s(wt.time, "--");
        if (live && avg > 0.0)
        {
            sprintf_s(wt.avg, "%.2f%%", avg);
            if (haveTarget || overMax)
            {
                const bool over = avg > s_target[w];
                wt.a[0] = over ? 1.0f : 0.35f; wt.a[1] = over ? 0.35f : 0.95f; wt.a[2] = over ? 0.3f : 0.4f;
            }
            double laps = (cfg.targetWearPercent - worn[w]) / avg;
            if (laps < 0.0) laps = 0.0;
            if (laps >= 100.0) strcpy_s(wt.laps, "99+");
            else sprintf_s(wt.laps, "%.0f", floor(laps));
            if (s_pace > 5.0)
            {
                const int m = static_cast<int>((std::min)(floor(laps) * s_pace / 60.0, 600.0));
                if (m >= 600) strcpy_s(wt.time, "10h+");
                else sprintf_s(wt.time, "%dh %02dm", m / 60, m % 60);
            }
        }
    }

    // Tyre life left as a bar instead of a number (user, 2027-01-02): full =
    // new, emptying to the left. The colours belong to fixed parts of the bar
    // and stay where they are: red to 25%, orange to 50%, yellow to 80%, green
    // above; wear takes the green away first. White line: the life predicted
    // to be left when the set's time is up, at its average wear per lap (user,
    // 2027-01-02; it marked the target max wear at first). No line until there
    // is an average, and none once the time is up.
    auto lifeBar = [&](int w, float left, float right, float midY)
    {
        const float halfW = (right - left) * 0.5f, halfH = textPx * 0.28f;
        auto share = [](double v) { return static_cast<float>(v < 0.0 ? 0.0 : v > 100.0 ? 1.0 : v / 100.0); };
        const float fill = live ? share(tyres.wheel[w].remainingPercent) : 1.0f;
        double atEnd = -1.0;
        const double secLeft = cfg.targetMinutes * 60.0 - s_setSeconds[w];
        if (live && s_wearLaps[w] > 0 && s_pace > 5.0 && secLeft > 0.0 && s_wornAtLapStart[w] >= 0.0)
        {
            // From the lap's start, so the line stands still through a lap
            // instead of moving with where on the lap the tyre wears.
            const double lapsLeft = secLeft / s_pace + lapFrac;
            atEnd = (std::max)(0.0, 100.0 - s_wornAtLapStart[w] - s_wearSum[w] / s_wearLaps[w] * lapsLeft);
        }
        renderer.NoteArea(left, midY - halfH - 4.0f * s, right, midY + halfH + 4.0f * s, "#tyrelife");
        renderer.AddFilledRect(left + halfW, midY, halfW, halfH, 0.0f, 0.05f, 0.05f, 0.05f, 0.85f);
        struct Zone { float from, to, r, g, b; };
        static const Zone kZones[] =
        {
            { 0.00f, 0.25f, 0.90f, 0.20f, 0.18f }, { 0.25f, 0.50f, 1.00f, 0.55f, 0.10f },
            { 0.50f, 0.80f, 1.00f, 0.87f, 0.20f }, { 0.80f, 1.00f, 0.30f, 0.82f, 0.35f },
        };
        for (const Zone& z : kZones)
        {
            const float to = (std::min)(z.to, fill);
            if (to <= z.from) break;
            renderer.AddFilledRect(left + halfW * (z.from + to), midY, halfW * (to - z.from), halfH, 0.0f, z.r, z.g, z.b, 1.0f);
        }
        const float markHalfW = (std::max)(1.0f, 1.5f * s);
        if (atEnd >= 0.0)
            renderer.AddFilledRect(left + 2.0f * halfW * share(atEnd), midY, markHalfW, halfH + 3.0f * s, 0.0f, 1.0f, 1.0f, 1.0f, 1.0f);
    };

    for (int i = 0; i < 4; ++i)   // a tyre in view 0, a value in view 1
    {
        const float bx = cx + (i % 2 == 0 ? -1.0f : 1.0f) * (boxHalfW + gap * 0.5f);
        const float by = gridTop + boxHalfH + (i / 2) * (2.0f * boxHalfH + gap);
        float y = by - boxHalfH + inset;
        if (byData)
        {
            const char* const kTitle[4] = { "Remain", asTime ? "Time remain" : "Laps remain", "Last lap", "Target" };
            renderer.AddFilledRoundedRect(bx, by, boxHalfW, boxHalfH, 8.0f * s, 0.0f, 0.15f, 0.15f, 0.15f, 0.75f);
            renderer.AddText(bx, y, kTitle[i], textPx, 1.0f, 0.85f, 0.4f, 1.0f, Renderer::HAlign::Center);
            y += textPx;
            for (int w = 0; w < 4; ++w)
            {
                // Front left at the top left, as on the car, on its own tyre's tint.
                const WheelText& wt = s_wt[w];
                const float x = bx + (w % 2 == 0 ? -1.0f : 1.0f) * (cellHalfW + cellGap * 0.5f);
                const float cellY = y + cellHalfH + (w / 2) * (2.0f * cellHalfH + cellGap);
                renderer.AddFilledRoundedRect(x, cellY, cellHalfW, cellHalfH, 6.0f * s, 0.0f, tint[w][0], tint[w][1], tint[w][2], 0.75f);
                if (i == 0)
                {
                    lifeBar(w, x - cellHalfW + 2.0f * inset, x + cellHalfW - 2.0f * inset, cellY);
                    continue;
                }
                const char* const text = i == 1 ? (asTime ? wt.time : wt.laps) : i == 2 ? wt.last : wt.target;
                const bool last = i == 2;
                renderer.AddText(x, cellY - textPx * 0.5f, text, textPx, last ? wt.t[0] : 0.95f, last ? wt.t[1] : 0.95f,
                                 last ? wt.t[2] : 0.95f, 1.0f, Renderer::HAlign::Center);
            }
            continue;
        }
        const WheelText& wt = s_wt[i];
        static const char* const kName[4] = { "FL", "FR", "RL", "RR" };
        renderer.AddFilledRoundedRect(bx, by, boxHalfW, boxHalfH, 8.0f * s, 0.0f, tint[i][0], tint[i][1], tint[i][2], 0.75f);
        // No "Remain" in front of these (user, 2027-01-02: "a lot of text
        // repetition"): the bar is the tyre left, "laps" and "h m" say the rest.
        const float lx = bx - boxHalfW + 2.0f * inset, rx = bx + boxHalfW - 2.0f * inset;
        renderer.AddText(lx, y, kName[i], cornerPx, 1.0f, 0.85f, 0.4f, 1.0f);
        lifeBar(i, lx + renderer.MeasureText("RR ", cornerPx), rx, y + cornerPx * 0.5f); y += cornerPx;
        char line[32];
        sprintf_s(line, "%s laps", wt.laps);
        // Laps and time on one line (user, 2027-01-02).
        renderer.AddText(lx, y, line, textPx, 0.9f, 0.9f, 0.9f, 1.0f);
        renderer.AddText(rx, y, wt.time, textPx, 0.9f, 0.9f, 0.9f, 1.0f, Renderer::HAlign::Right); y += textPx;
        // Wear per lap: labels on the left edge, numbers on the right one.
        renderer.AddText(lx, y, "Last", textPx, 0.9f, 0.9f, 0.9f, 1.0f);
        renderer.AddText(rx, y, wt.last, textPx, wt.t[0], wt.t[1], wt.t[2], 1.0f, Renderer::HAlign::Right); y += textPx;
        renderer.AddText(lx, y, "Avg", textPx, 0.9f, 0.9f, 0.9f, 1.0f);
        renderer.AddText(rx, y, wt.avg, textPx, wt.a[0], wt.a[1], wt.a[2], 1.0f, Renderer::HAlign::Right); y += textPx;
        renderer.AddText(lx, y, "Target", textPx, 0.9f, 0.9f, 0.9f, 1.0f);
        renderer.AddText(rx, y, wt.target, textPx, 0.95f, 0.95f, 0.95f, 1.0f, Renderer::HAlign::Right);
    }

    if (showWindow)
    {
        // When a new set lasts to the end, and when this one is at the target
        // max wear (user, 2027-01-02). The first tyre to get there counts, and
        // a stop is taken to change all four.
        static PitWindow::Keeper s_win;
        static PitWindow::Status s_winText = {};
        const double lapSec = s_pace > 5.0 ? s_pace : fuel.lastLapTimeSeconds;
        double pos = practiceRace ? 0.0 : PitWindow::Position(fuel, s_fracSettle);
        if (!fuel.valid)
        {
            pos = 12.0;
            s_win.plan = PitWindow::Make(pos, 48.5, 22.0, 34.0, 1);
            s_win.Due(-1, -1.0, -1, 0.0, false);   // the next real one starts afresh
        }
        else if (wtDue)
        {
            double life = -1.0, fresh = -1.0;
            const bool known = WorstLife(tyres, life, fresh);
            const double toGo = practiceRace ? PitWindow::PracticeRaceLaps(lapSec)
                              : (fuel.isRaceSession && fuel.racePlanLaps >= 0.0) ? fuel.currentLapFractional + fuel.racePlanLaps - pos : -1.0;
            if (practiceRace) life = fresh;
            // Planned stops when set; else as many as the tyres need.
            const int plannedStops = g_fuelSaveConfig.requiredStops;
            int stops = -1;
            if (known && toGo >= 0.0)
                stops = life >= toGo ? 0
                      : plannedStops > 0 ? (std::max)(0, plannedStops - (practiceRace ? 0 : static_cast<int>(fuel.pitStopsDone)))
                      : static_cast<int>(ceil((toGo - life) / fresh - 1e-6));
            const double inputs = cfg.targetWearPercent + 1000.0 * s_wearLaps[0] + 0.001 * plannedStops;
            if (practiceRace || s_win.Due(fuel.sessionCount, pos, stops, inputs, fuel.inPits))
                s_win.plan = known ? PitWindow::Make(pos, toGo, life, fresh, stops) : PitWindow::Plan();
        }
        if (wtDue) s_winText = PitWindow::Describe(s_win.plan, pos, lapSec, practiceRace, fuel.valid && fuel.inPits, "Tyre window", "tyres");
        const float x0 = cx - gridHalfW + 2.0f * inset, x1 = cx + gridHalfW - 2.0f * inset;
        const float wy = cy + totalHalfH + gap * 0.5f;
        // Smaller letters where the line would be wider than the box.
        const float px = textPx * (std::min)(1.0f, (x1 - x0) / renderer.MeasureText("Tyre window closes  in 88 laps, 888:88", textPx));
        renderer.AddText(x0, wy, s_winText.label, px, 0.9f, 0.9f, 0.9f, 1.0f);
        renderer.AddText(x1, wy, s_winText.value, px, s_winText.r, s_winText.g, s_winText.b, 1.0f, Renderer::HAlign::Right);
        PitWindow::DrawBar(renderer, x0, x1, wy + textPx * 1.25f, winBarH, winLabelPx, s_win.plan, practiceRace ? -1.0 : pos, -1.0, "#tyrewindow");
    }

    renderer.SetTextBackground(prevBg);
    ReleaseSRWLockShared(&s_stateLock);
    return true;
}
