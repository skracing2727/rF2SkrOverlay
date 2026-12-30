// See GearDisplay.h for what this is and which thread calls what. In order:
// the saved files, Update() (all detection and learning), the save and knob
// functions, then the three draw functions.
#include "GearDisplay.h"
#include <initializer_list>
#include "FfbGraph.h"
#include "InternalsPlugin.hpp"
#include "Renderer.h"
#include "Config.h"
#include "Layout.h"
#include "RealtimeState.h"
#include "PedalTrace.h"
#include "TrackAlerts.h"
#include "Shortcuts.h"
#include "Log.h"
#include "RenderThrottle.h"
#include "StoreFile.h"
#include "Persist.h"
#include "TyreWear.h"
#include "PenaltyReplay.h"
#include "TrackAiw.h"
#include <cstdio>
#include <cstring>
#include <cmath>
#include <algorithm>

GearDisplayStore g_gearDisplay;

namespace
{
    // review F390: sprintf_s ends the process when the text does not fit, so
    // an over-long install path or car/track name must fail the read or write
    // instead. Returns false (and logs) when the path did not fit.
    bool MakeStorePath(char* out, size_t outSize, const char* dir, const char* key)
    {
        if (_snprintf_s(out, outSize, _TRUNCATE, "%s\\%s.txt", dir, key) < 0)
        {
            out[0] = '\0';
            Log::Write("GearDisplay: path too long, file skipped (%s)", key);
            return false;
        }
        return true;
    }

    // review F269: learned files are hand-editable; only sane values reach
    // the cue. Same limits as the learner's clamp.
    constexpr double kCueCorrMin = -0.05;
    constexpr double kCueCorrMax = 0.10;
    double SaneTarget(double t) { return (std::isfinite(t) && t >= 0.5 && t <= 1.0) ? t : 0.0; }
    double SaneCorr(double c) { return (std::isfinite(c) && c >= kCueCorrMin && c <= kCueCorrMax) ? c : 0.0; }

    // Same DLL-relative-path resolution used elsewhere (Config.cpp,
    // LapDelta.cpp), so the saved pit-limit files live next to the INI.
    void GetPitLimitDir(char* out, size_t outSize)
    {
        char dllPath[MAX_PATH] = {};
        HMODULE hModule = nullptr;
        GetModuleHandleExA(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS,
                           reinterpret_cast<LPCSTR>(&GetPitLimitDir), &hModule);
        GetModuleFileNameA(hModule, dllPath, MAX_PATH);

        char* lastSlash = strrchr(dllPath, '\\');
        if (lastSlash) *(lastSlash + 1) = '\0';

        _snprintf_s(out, outSize, _TRUNCATE, "%sPitLimits", dllPath);
    }

    void GetShiftPointDir(char* out, size_t outSize)
    {
        char dllPath[MAX_PATH] = {};
        HMODULE hModule = nullptr;
        GetModuleHandleExA(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS,
                           reinterpret_cast<LPCSTR>(&GetShiftPointDir), &hModule);
        GetModuleFileNameA(hModule, dllPath, MAX_PATH);

        char* lastSlash = strrchr(dllPath, '\\');
        if (lastSlash) *(lastSlash + 1) = '\0';

        _snprintf_s(out, outSize, _TRUNCATE, "%sShiftPoints", dllPath);
    }

    bool GetPitLaneLimitPath(const char* key, char* out, size_t outSize, bool makeDir)
    {
        char dllPath[MAX_PATH] = {};
        HMODULE hModule = nullptr;
        GetModuleHandleExA(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS,
                           reinterpret_cast<LPCSTR>(&GetPitLaneLimitPath), &hModule);
        GetModuleFileNameA(hModule, dllPath, MAX_PATH);
        char* lastSlash = strrchr(dllPath, '\\');
        if (lastSlash) *(lastSlash + 1) = '\0';
        char dir[MAX_PATH];
        _snprintf_s(dir, sizeof(dir), _TRUNCATE, "%sPitLaneLimits", dllPath);
        if (makeDir)
            CreateDirectoryA(dir, nullptr);
        return MakeStorePath(out, outSize, dir, key);
    }

    // maxLen bounds the scan to the SDK's own fixed buffer size (see the call
    // sites) -- mVehicleName/mTrackName are plain char[64] fields with no
    // documented guarantee of null-termination if a name exactly fills the
    // buffer, so scanning for a '\0' without a bound could read past the end
    // of the struct.
    std::string Sanitize(const char* s, size_t maxLen)
    {
        return StoreFile::SafeName(s, maxLen); // shared rule, review F420
    }

    // The saved files, read and written OUTSIDE m_lock: reads from Update()
    // before it takes the lock, writes from FlushIfDirty() (the save thread)
    // after it has let go -- so neither the telemetry callback's own work nor
    // the render thread's Read() ever waits behind the disk.

    // 0 = nothing saved (or an implausible saved value).
    // legacyKey: the old per-class name, read once if the car has no file.
    double ReadPitLimitFile(const char* key, const char* legacyKey, const char* vehicleName, const char* trackName)
    {
        char dir[MAX_PATH];
        GetPitLimitDir(dir, sizeof(dir));
        char path[MAX_PATH];
        if (!MakeStorePath(path, sizeof(path), dir, key))
            return 0.0;
        char legacy[MAX_PATH];
        if (!StoreFile::Exists(path) && legacyKey && legacyKey[0] && strcmp(legacyKey, key) != 0
            && MakeStorePath(legacy, sizeof(legacy), dir, legacyKey) && StoreFile::Exists(legacy))
        {
            strcpy_s(path, legacy);
            Log::Write("GearDisplay: no pit limit yet for %s -- seeding from old class file %s", key, legacyKey);
        }

        FILE* f = nullptr;
        if (fopen_s(&f, path, "r") != 0 || !f)
        {
            Log::Write("GearDisplay: no saved pit limit yet for %s / %s", vehicleName, trackName);
            return 0.0;
        }
        char line[64];
        const double loaded = fgets(line, sizeof(line), f) ? atof(line) : 0.0;
        fclose(f);

        // Guards against a previously-saved bogus reading (e.g. the limiter
        // being toggled while stationary, before this was fixed at the source in
        // Update()) -- no real pit limit is this low, so treat it the same as
        // "nothing saved yet" rather than propagating garbage forever.
        constexpr double kMinPlausiblePitLimitKmh = 20.0;
        // review F269: written so NaN fails too; nothing real is over 400.
        if (!(loaded >= kMinPlausiblePitLimitKmh && loaded <= 400.0))
        {
            Log::Write("GearDisplay: ignoring implausible saved pit limit %.2f km/h for %s / %s", loaded, vehicleName, trackName);
            return 0.0;
        }
        Log::Write("GearDisplay: loaded pit limit %.1f km/h for %s / %s", loaded, vehicleName, trackName);
        return loaded;
    }

    // The pit-lane limit set for a track; 0 = none set.
    double ReadPitLaneLimitFile(const char* key)
    {
        char path[MAX_PATH];
        if (!GetPitLaneLimitPath(key, path, sizeof(path), false))
            return 0.0;
        FILE* f = nullptr;
        if (fopen_s(&f, path, "r") != 0 || !f)
            return 0.0;
        char line[64];
        const double kmh = fgets(line, sizeof(line), f) ? atof(line) : 0.0;
        fclose(f);
        if (!(kmh >= 10.0 && kmh <= 400.0))   // NaN fails too (review F269)
            return 0.0;
        Log::Write("GearDisplay: pit lane limit for %s is %.0f km/h (set)", key, kmh);
        return kmh;
    }

    // The three writers return false when the disk refused, so that the save
    // is tried again at the next pass (three times, see FlushIfDirty). A path
    // that is too long returns true: it would never fit.

    // kmh <= 0 removes the track's file (back to the learned limit).
    bool WritePitLaneLimitFile(const char* key, double kmh)
    {
        char path[MAX_PATH];
        if (!GetPitLaneLimitPath(key, path, sizeof(path), kmh > 0.0))
            return true;
        if (kmh <= 0.0)
        {
            if (!DeleteFileA(path) && GetLastError() != ERROR_FILE_NOT_FOUND && GetLastError() != ERROR_PATH_NOT_FOUND)
            {
                Log::Write("GearDisplay: could not delete %s", path);
                return false;
            }
            Log::Write("GearDisplay: pit lane limit for %s cleared", key);
            return true;
        }
        char tmp[StoreFile::kTmpPathSize];
        FILE* f = StoreFile::Begin(path, tmp, sizeof(tmp), "w");
        if (!f || (fprintf(f, "%.1f\n", kmh), !StoreFile::Commit(f, tmp, path)))
        {
            Log::Write("GearDisplay: failed to save pit lane limit to %s", path);
            return false;
        }
        Log::Write("GearDisplay: saved pit lane limit %.0f km/h to %s", kmh, path);
        return true;
    }

    bool WritePitLimitFile(const char* key, double kmh)
    {
        char dir[MAX_PATH];
        GetPitLimitDir(dir, sizeof(dir));
        CreateDirectoryA(dir, nullptr); // no-op (ERROR_ALREADY_EXISTS) if it's already there

        char path[MAX_PATH];
        if (!MakeStorePath(path, sizeof(path), dir, key))
            return true;

        char tmp[StoreFile::kTmpPathSize];
        FILE* f = StoreFile::Begin(path, tmp, sizeof(tmp), "w");
        if (!f)
        {
            Log::Write("GearDisplay: failed to save pit limit to %s", path);
            return false;
        }
        fprintf(f, "%.2f\n", kmh);
        if (!StoreFile::Commit(f, tmp, path))
        {
            Log::Write("GearDisplay: failed to save pit limit to %s", path);
            return false;
        }
        Log::Write("GearDisplay: saved pit limit %.1f km/h to %s", kmh, path);
        return true;
    }

    // Shift targets, one file per car (ShiftTargets\<class>__<car>.txt):
    // line 1 the target fraction of max RPM, then one line per gear (from
    // 1st) with that gear's learned cue correction. A car with no file yet
    // starts from the old per-CLASS learned shift point (ShiftPoints\
    // <class>.txt line 1, rounded to whole percent) and no corrections.
    void GetShiftTargetDir(char* out, size_t outSize)
    {
        char dir[MAX_PATH];
        GetShiftPointDir(dir, sizeof(dir));
        char* slash = strrchr(dir, '\\');
        if (slash) *(slash + 1) = '\0';
        _snprintf_s(out, outSize, _TRUNCATE, "%sShiftTargets", dir);
    }

    // One ShiftTargets file; false if it does not exist. Values are range-
    // checked (review F269): a bad line reads as "not set" (0).
    bool ReadShiftTargetFileAt(const char* path, double& target,
                               double corr[GearDisplayStore::State::kMaxGears])
    {
        FILE* f = nullptr;
        if (fopen_s(&f, path, "r") != 0 || !f)
            return false;
        char line[64];
        target = SaneTarget(fgets(line, sizeof(line), f) ? atof(line) : 0.0);
        for (int g = 1; g < GearDisplayStore::State::kMaxGears; ++g)
        {
            if (!fgets(line, sizeof(line), f)) break;
            corr[g] = SaneCorr(atof(line));
        }
        fclose(f);
        return true;
    }

    // key = class__car (per car model since 2026-11-24; review F419: names
    // alone clash across mods). Seeds, in order, read once: entryKey = the
    // previous class__entry name, legacyKey = the old entry-only name, then
    // the per-class ShiftPoints file.
    void ReadShiftTargetFile(const char* key, const char* entryKey, const char* legacyKey, const char* classKey,
                             double& target, double corr[GearDisplayStore::State::kMaxGears])
    {
        target = 0.0;
        for (int g = 0; g < GearDisplayStore::State::kMaxGears; ++g) corr[g] = 0.0;
        char dir[MAX_PATH], path[MAX_PATH];
        GetShiftTargetDir(dir, sizeof(dir));
        if (MakeStorePath(path, sizeof(path), dir, key) && ReadShiftTargetFileAt(path, target, corr))
        {
            Log::Write("GearDisplay: shift target %.0f%% of max RPM for %s%s", target * 100.0, key,
                       target > 0.0 ? "" : " (INI default)");
            return;
        }
        if (entryKey && entryKey[0] && strcmp(entryKey, key) != 0
            && MakeStorePath(path, sizeof(path), dir, entryKey) && ReadShiftTargetFileAt(path, target, corr))
        {
            Log::Write("GearDisplay: shift target for %s seeded from old file %s", key, entryKey);
            return;
        }
        if (legacyKey && legacyKey[0] && strcmp(legacyKey, key) != 0
            && MakeStorePath(path, sizeof(path), dir, legacyKey) && ReadShiftTargetFileAt(path, target, corr))
        {
            Log::Write("GearDisplay: shift target for %s seeded from old file %s", key, legacyKey);
            return;
        }
        // Seed from the old per-class file.
        FILE* f = nullptr;
        char line[64];
        GetShiftPointDir(dir, sizeof(dir));
        if (MakeStorePath(path, sizeof(path), dir, classKey) && fopen_s(&f, path, "r") == 0 && f)
        {
            const double old = fgets(line, sizeof(line), f) ? atof(line) : 0.0;
            fclose(f);
            if (old > 0.5 && old <= 1.0)
                target = floor(old * 100.0 + 0.5) / 100.0;
        }
        Log::Write("GearDisplay: no shift target yet for %s -- starting at %.0f%%", key,
                   (target > 0.0 ? target : g_gearDisplayConfig.revLimiterRpmFraction) * 100.0);
    }

    bool WriteShiftTargetFile(const char* key, double target, const double corr[GearDisplayStore::State::kMaxGears])
    {
        char dir[MAX_PATH];
        GetShiftTargetDir(dir, sizeof(dir));
        CreateDirectoryA(dir, nullptr); // no-op (ERROR_ALREADY_EXISTS) if it's already there
        char path[MAX_PATH];
        if (!MakeStorePath(path, sizeof(path), dir, key))
            return true;
        char tmp[StoreFile::kTmpPathSize];
        FILE* f = StoreFile::Begin(path, tmp, sizeof(tmp), "w");
        if (!f)
        {
            Log::Write("GearDisplay: failed to save shift target to %s", path);
            return false;
        }
        fprintf(f, "%.4f\n", target);
        for (int g = 1; g < GearDisplayStore::State::kMaxGears; ++g)
            fprintf(f, "%.4f\n", corr[g]);
        if (StoreFile::Commit(f, tmp, path))
            return true;
        Log::Write("GearDisplay: failed to save shift target to %s", path);
        return false;
    }
}

void GearDisplayStore::Init()
{
    if (m_ready)
        return;
    InitializeCriticalSection(&m_lock);

    m_ready = true;
}

void GearDisplayStore::Update(const TelemInfoV01& info)
{
    if (!m_ready)
        return;

    // review F34: one NaN/inf tick (physics blow-up, loading) must not reach
    // the text buffers in Draw or the smoothed RPM rate -- 0 and clamped.
    auto finiteClamp = [](double v, double hi) { return (std::isfinite(v) && v > 0.0) ? (v < hi ? v : hi) : 0.0; };
    const double speed = finiteClamp(sqrt(info.mLocalVel.x * info.mLocalVel.x +
                                          info.mLocalVel.y * info.mLocalVel.y +
                                          info.mLocalVel.z * info.mLocalVel.z), 200.0);
    const double rpmNow = finiteClamp(info.mEngineRPM, 50000.0);
    const double maxRpmNow = finiteClamp(info.mEngineMaxRPM, 50000.0);
    const bool limiterOn = info.mSpeedLimiter != 0 && !g_playerAiControl.load(std::memory_order_relaxed);

    // Car/track change. The raw names are compared with last tick's copies
    // first, so an ordinary tick builds no strings at all; the sanitized keys
    // are only worked out on an actual change, and the saved files read here,
    // BEFORE m_lock -- the render thread's Read() takes that lock every frame.
    // m_currentKey/m_shiftKey are only ever written by this thread (under the
    // lock, for FlushIfDirty), so reading them here without it is safe.
    // CAR key, shared from the scoring thread -- see RealtimeState.h.
    char vehKey[64];
    VehicleKey::Get(vehKey, sizeof(vehKey));
    const bool rekeyAfterClear = m_keysInvalidated.exchange(false);
    bool pitKeyChanged = false, shiftKeyChanged = false, laneKeyChanged = false;
    std::string newPitKey, newShiftKey, newLaneKey;
    double loadedPitLimitKmh = 0.0, loadedLaneLimitKmh = 0.0;
    double loadedShiftTarget = 0.0;
    double loadedShiftCorr[State::kMaxGears] = {};
    if (rekeyAfterClear || !m_haveRawNames
        || strncmp(vehKey, m_rawVehKey, sizeof(m_rawVehKey)) != 0
        || strncmp(info.mTrackName, m_rawTrackName, sizeof(m_rawTrackName)) != 0
        || strncmp(info.mVehicleName, m_rawEntryName, sizeof(m_rawEntryName)) != 0)
    {
        memcpy(m_rawVehKey, vehKey, sizeof(m_rawVehKey));
        memcpy(m_rawTrackName, info.mTrackName, sizeof(m_rawTrackName));
        memcpy(m_rawEntryName, info.mVehicleName, sizeof(m_rawEntryName));
        m_haveRawNames = true;
        // Shift targets and the pit limit are per car MODEL (2026-11-24: one
        // class holds cars with very different engines); the pit-lane limit
        // below is the track's. Old per-class/per-entry files seed a car's
        // first file.
        char classRaw[64];
        VehicleKey::GetClass(classRaw, sizeof(classRaw));
        const std::string classKey = Sanitize(classRaw, sizeof(classRaw));
        const std::string carKey = Sanitize(vehKey, sizeof(vehKey));
        const std::string trackKey = Sanitize(info.mTrackName, sizeof(info.mTrackName));
        // class__car (review F419): names alone let unrelated cars share one
        // file. With no REST answer the car key is the entry name, so this is
        // the earlier class__entry file name.
        const std::string legacyShiftKey = info.mVehicleName[0] ? Sanitize(info.mVehicleName, sizeof(info.mVehicleName)) : std::string();
        const std::string entryShiftKey = legacyShiftKey.empty() ? classKey : classKey + "__" + legacyShiftKey;
        newShiftKey = classKey + "__" + carKey;
        newPitKey = carKey + "__" + trackKey;
        // Clear() forgets the pit-limit key, so the next tick reloads it
        // even for the same car and track.
        pitKeyChanged = rekeyAfterClear || newPitKey != m_currentKey;
        shiftKeyChanged = newShiftKey != m_shiftKey;
        if (pitKeyChanged)
        {
            const std::string legacyPitKey = classKey + "__" + trackKey;
            loadedPitLimitKmh = ReadPitLimitFile(newPitKey.c_str(), legacyPitKey.c_str(), vehKey, info.mTrackName);
        }
        // The set pit-lane limit is the track's, whatever the car.
        newLaneKey = Sanitize(info.mTrackName, sizeof(info.mTrackName));
        laneKeyChanged = rekeyAfterClear || newLaneKey != m_laneKey;
        if (laneKeyChanged)
            loadedLaneLimitKmh = ReadPitLaneLimitFile(newLaneKey.c_str());
        if (shiftKeyChanged)
            ReadShiftTargetFile(newShiftKey.c_str(), entryShiftKey.c_str(), legacyShiftKey.c_str(), classKey.c_str(),
                                loadedShiftTarget, loadedShiftCorr);
    }

    EnterCriticalSection(&m_lock);

    // review F248: the sim clock restarts each session. A stamp from a later
    // time than now belongs to the old session and would hold its timers.
    if (m_lastTimeForRate > info.mElapsedTime + 0.5)
        ResetTimedStateLocked();

    if (pitKeyChanged)
    {
        m_currentKey = newPitKey;
        m_state.learnedPitLimitKmh = loadedPitLimitKmh;
        m_lastSpeedLimiterOn = false;
        m_episodeMaxKmh = 0.0;
        m_plateauStartET = -1.0;
    }
    if (laneKeyChanged)
    {
        m_laneKey = newLaneKey;
        m_state.pitLaneLimitKmh = loadedLaneLimitKmh;
    }
    if (shiftKeyChanged)
    {
        m_shiftKey = newShiftKey;
        m_state.shiftTargetFraction = loadedShiftTarget;
        for (int g = 0; g < State::kMaxGears; ++g)
            m_state.cueCorrectionByGear[g] = loadedShiftCorr[g];
        m_hasLastShiftSample = false;
        // Per-gear averages are per-car observations, not persisted values
        // -- a new car starts them empty.
        for (int g = 0; g < State::kMaxGears; ++g)
        {
            m_shiftSumByGear[g] = 0.0;
            m_shiftCountByGear[g] = 0;
            m_state.shiftAvgPercentByGear[g] = 0.0;
            m_state.shiftSampleCountByGear[g] = 0;
        }
        // review F344: the car-wide Avg / 1% are this car's too. Reaction
        // history is kept on purpose: it is the driver's, not the car's.
        m_shiftHistoryCount = 0;
        m_shiftHistoryNext = 0;
        m_state.shiftAvgPercent = 0.0;
        m_state.shiftP1Percent = 0.0;
        m_state.shiftSampleCount = 0;
        m_shiftCueLatched = false;
        m_shiftCuePending = false;
        m_shiftCueExpired = false;
    }

    m_state.gear = (info.mGear < -1) ? -1 : (info.mGear > 99 ? 99 : static_cast<int>(info.mGear));   // review F34
    m_state.rpm = rpmNow;
    m_state.maxRpm = maxRpmNow;
    m_state.speedMs = speed;
    m_state.speedLimiterOn = limiterOn;

    // RPM rate-of-climb, from consecutive samples' own elapsed time -- the
    // only thing this feeds is turning the "shift now" cue's reaction-time
    // lead (seconds) into an RPM offset below. Only the climbing case
    // matters (a lift, engine braking or overrun should never make the cue
    // fire EARLIER), so a negative rate is floored to zero before it is
    // smoothed -- which also stops the RPM drop through a gear change from
    // dragging the smoothed value negative and leaving the next gear's cue
    // with no lead at all.
    if (m_lastTimeForRate >= 0.0)
    {
        const double dtRate = info.mElapsedTime - m_lastTimeForRate;
        if (dtRate > 0.0001 && dtRate < 1.0)
        {
            double rawRate = (rpmNow - m_lastRpmForRate) / dtRate;
            if (rawRate < 0.0) rawRate = 0.0;
            // ~5 samples, about 0.05 s at rF2's ~100 telemetry calls a second.
            constexpr double kRateSmoothing = 0.2;
            m_rpmRateSmoothed = m_rpmRateSmoothed * (1.0 - kRateSmoothing) + rawRate * kRateSmoothing;
        }
    }
    m_lastRpmForRate = rpmNow;
    m_lastTimeForRate = info.mElapsedTime;
    const double rpmRate = (m_rpmRateSmoothed > 0.0) ? m_rpmRateSmoothed : 0.0;

    // ABS/TC "active right now" isn't a direct telemetry field -- inferred
    // from the filtered (post-electronics) brake/throttle sitting
    // meaningfully below what was actually pressed (absTcThreshold, 0.05 =
    // 5% of the pedal travel; where that number came from: reason not found).
    // The brake half only ever sees the game's own ABS driving aid; a car's
    // built-in ABS needs the pressure check below.
    const double absCut = info.mUnfilteredBrake - info.mFilteredBrake;
    const double tcCut = info.mUnfilteredThrottle - info.mFilteredThrottle;

    // rF2 cuts throttle through this SAME filtered channel to make a gear
    // change (the auto-lift / ignition cut), which is indistinguishable from
    // TC intervening -- so this used to flash yellow on every single upshift.
    // Ignore the throttle half briefly after any gear change. The brake half
    // (real ABS) is never suppressed: shifting does not touch it.
    if (info.mGear != m_lastGearForTcCut)
    {
        m_lastGearForTcCut = info.mGear;
        m_lastGearChangeET = info.mElapsedTime;
    }
    const double sinceShift = info.mElapsedTime - m_lastGearChangeET;
    const bool tcTrustworthy = (m_lastGearChangeET < 0.0)
                             || (sinceShift > g_gearDisplayConfig.tcIgnoreAfterShiftSeconds);

    // ABS: rF2 does not apply it to the filtered pedal (absCut above stays
    // ~0), it releases brake PRESSURE at the locking wheel. Each wheel's
    // pressure is normally exactly pedal x its share of the brake bias; ABS
    // shows as one wheel dipping well under that while another wheel is
    // still at its normal level. (All four lagging together is just the
    // pressure catching up with a fast pedal stab, not ABS.) Confirmed from
    // a logged test, 2026-10-21: dips to 10-30% of expected under ABS.
    // So one wheel under 85% while another is over 95% is well clear of
    // both. It stays a guess: it also needs mBrakePressure and the bias to be
    // linear, which not every car's brakes are, and false alarms were
    // reported on a car with ABS (2026-12-15). Hence the "ABS detection"
    // switch (absFromPressure); off, only the driving aid above counts.
    // PedalTrace.cpp has its own, different ABS check for the brake trace.
    bool absFromPressure = false;
    if (g_gearDisplayConfig.absFromPressure && info.mUnfilteredBrake > 0.05)
    {
        const double bias = info.mRearBrakeBias;
        double ratio[4];
        for (int w = 0; w < 4; ++w)
        {
            const double share = (w < 2) ? (1.0 - bias) : bias;
            const double expected = info.mUnfilteredBrake * share;
            // Under 2% expected pressure the ratio is mostly noise: call it normal.
            ratio[w] = (expected > 0.02) ? info.mWheel[w].mBrakePressure / expected : 1.0;
        }
        double lo = ratio[0], hi = ratio[0];
        for (int w = 1; w < 4; ++w) { lo = (std::min)(lo, ratio[w]); hi = (std::max)(hi, ratio[w]); }
        absFromPressure = lo < 0.85 && hi > 0.95;
    }
    m_state.absActive = absFromPressure || (absCut > g_gearDisplayConfig.absTcThreshold);

    m_state.tcActive = (tcTrustworthy && tcCut > g_gearDisplayConfig.absTcThreshold);

    // --- Slip feedback for the speed box ---
    {
        const GearDisplayConfig& gc = g_gearDisplayConfig;
        const PedalTraceStore::SlipState slip = g_pedalTrace.ReadSlip();

        int candidate = 0;
        if (gc.slipFeedbackEnabled && slip.valid)
        {
            // Spin is tested first, and independently of the brake gate: it
            // happens under power, where the brake is by definition not
            // pressed.
            if (slip.worstSpin > gc.spinSlipThreshold)
                candidate = 2;
            else if (slip.brakeInput > gc.slipFeedbackBrakeInput
                     && slip.worstLock > gc.lockSlipThreshold)
                candidate = 1;
        }

        const double nowET = info.mElapsedTime;
        if (candidate != m_slipCandidate)
        {
            m_slipCandidate = candidate;
            m_slipCandidateSince = nowET;
        }

        const bool dwellMet = (m_slipCandidateSince >= 0.0)
                           && (nowET - m_slipCandidateSince >= gc.slipFeedbackDwellSeconds);
        const bool holdExpired = (m_slipShownSince < 0.0)
                              || (nowET - m_slipShownSince >= gc.slipFeedbackHoldSeconds);

        if (dwellMet && candidate != m_slipShown && (holdExpired || candidate != 0))
        {
            // Entering a fault does not wait for the previous state's hold to
            // finish -- that is exactly the moment the driver needs to know.
            // Only CLEARING waits, so a brief lockup stays visible.
            m_slipShown = candidate;
            m_slipShownSince = nowET;
        }
        m_state.slipState = m_slipShown;
    }

    // Pit-limit learning (review F32). The limiter holds the car AT its cap,
    // so the value is read from a PLATEAU: limiter on, flat on the throttle,
    // off the brake, speed steady within kPlateauBandKmh for kPlateauSeconds.
    // The episode's peak speed is not used any more: it could be the speed
    // the limiter caught you at while braking in, or a garage exit cut short.
    // An episode with no plateau teaches nothing; one with a plateau is the
    // cap itself and is trusted up or down. m_episodeMaxKmh holds the highest
    // plateau of the current episode (0 = none yet).
    const double speedKmh = speed * 3.6;
    constexpr double kMinPlausiblePitLimitKmh = 20.0;
    if (limiterOn)
    {
        // Chosen with review F32, not measured. The band keeps out a car that
        // is still slowing down to the limit; wider or shorter would let the
        // old wrong values back in.
        constexpr double kPlateauBandKmh = 0.3;
        constexpr double kPlateauSeconds = 0.75;
        const bool pushing = info.mUnfilteredThrottle >= 0.95 && info.mUnfilteredBrake < 0.01;
        const double nowET = info.mElapsedTime;
        if (!pushing || m_plateauStartET < 0.0 || nowET < m_plateauStartET
            || fabs(speedKmh - m_plateauRefKmh) > kPlateauBandKmh)
        {
            m_plateauStartET = pushing ? nowET : -1.0;
            m_plateauRefKmh = speedKmh;
            m_plateauMaxKmh = speedKmh;
        }
        else
        {
            if (speedKmh > m_plateauMaxKmh) m_plateauMaxKmh = speedKmh;
            if (nowET - m_plateauStartET >= kPlateauSeconds && m_plateauMaxKmh > m_episodeMaxKmh)
                m_episodeMaxKmh = m_plateauMaxKmh;
        }
    }
    else
    {
        m_plateauStartET = -1.0;
    }
    if (!limiterOn && m_lastSpeedLimiterOn && m_episodeMaxKmh > 0.0)
    {
        // A plateau near standstill is noise, not a limit (this once saved a
        // ~0.01 km/h "limit").
        // Only from your own driving (review F167/F252).
        if (m_episodeMaxKmh >= kMinPlausiblePitLimitKmh && m_episodeMaxKmh <= 400.0
            && g_localPlayerDriving.load(std::memory_order_relaxed))
        {
            if (fabs(m_episodeMaxKmh - m_state.learnedPitLimitKmh) > 0.05)
            {
                m_state.learnedPitLimitKmh = m_episodeMaxKmh;
                // Written later by FlushIfDirty() on the save thread, at the
                // next line crossing. Key and value are copied now, so a
                // car/track change before then still saves to the right file.
                strncpy_s(m_pitSaveKey, m_currentKey.c_str(), _TRUNCATE);
                m_pitSaveKmh = m_episodeMaxKmh;
                m_pitLimitDirty = true;
            }
        }
        m_episodeMaxKmh = 0.0;
    }
    m_lastSpeedLimiterOn = limiterOn;

    // Shift-point learning (the vehicle-only key and its file are handled
    // at the top of Update(), with the pit limit's).
    const int gear = m_state.gear;
    // review F30/F258: learn only from shifts the local driver made -- not
    // with the AI driving the car (ESC offline), not on the pit limiter (a
    // short-shift out of the box), and only in realtime. Also not while
    // riding along, in the pit lane, or with the auto-upshift aid on.
    const int autoShift = g_autoShift.load(std::memory_order_relaxed);
    const bool learnFromShift = !g_playerAiControl.load(std::memory_order_relaxed)
                             && g_localPlayerDriving.load(std::memory_order_relaxed)
                             && autoShift != 1 && autoShift != 3
                             && !g_tyreWear.PlayerInPits()
                             && info.mSpeedLimiter == 0
                             && g_inRealtime.load(std::memory_order_relaxed);
    const bool isUpshift = m_hasLastShiftSample && gear > m_lastGearForShift && m_lastGearForShift >= 1 && m_state.maxRpm > 100.0;
    if (isUpshift && !learnFromShift)
    {
        m_shiftCuePending = false;
    }
    else if (isUpshift)
    {
        // m_lastRpmForShift is the RPM from the sample just BEFORE the gear
        // change registered -- i.e. the RPM you actually changed gear at.
        const double shiftRpm = m_lastRpmForShift;
        // The gear this upshift left -- the one whose cue needs to fire, and
        // so the one that learns from this sample.
        const int fromGear = (m_lastGearForShift < State::kMaxGears) ? m_lastGearForShift : (State::kMaxGears - 1);
        // Where this shift landed vs the target you set: + = later (higher
        // RPM) than the target, - = earlier.
        const double actualFraction = shiftRpm / m_state.maxRpm;
        const double target = (m_state.shiftTargetFraction > 0.0)
                            ? m_state.shiftTargetFraction
                            : g_gearDisplayConfig.revLimiterRpmFraction;
        const double gearError = actualFraction - target;
        // Only a shift made in response to the cue says anything about the
        // cue's timing: shifting before it lit up is your own choice. Also
        // counts a shift just after the cue went out -- lifting to shift
        // drops it (wantsToAccelerate) a moment before the gear changes.
        // Not if the cue timed out first (review F31): a shift after holding
        // the limiter is not a reaction to it.
        // Known gap: m_shiftCueArmedET is not cleared by a gear change, so a
        // second upshift within shiftReactionMaxSeconds of the first cue
        // still counts as cued.
        const bool wasCued = m_shiftCuePending
            || (!m_shiftCueExpired && m_shiftCueArmedET > 0.0 && info.mElapsedTime - m_shiftCueArmedET >= 0.0
                && info.mElapsedTime - m_shiftCueArmedET <= g_gearDisplayConfig.shiftReactionMaxSeconds);

        // If the "shift now" cue was armed and waiting, this upshift IS the
        // reaction to it -- measure the gap and feed it into the rolling
        // average that sets the cue's own lead time going forward.
        if (m_shiftCuePending)
        {
            const double reaction = info.mElapsedTime - m_shiftCueArmedET;
            if (reaction >= g_gearDisplayConfig.shiftReactionMinSeconds
                && reaction <= g_gearDisplayConfig.shiftReactionMaxSeconds)
            {
                RecordShiftReaction(reaction);
            }
            m_shiftCuePending = false;
        }

        // Full-throttle gate: only an upshift taken with the driver actually
        // flat out says anything about the optimal shift point. A
        // deliberate short-shift into a corner is off-throttle by
        // definition -- checked on the RAW pedal from the sample just
        // before the gear change, since that is what the DRIVER did, not
        // what TC left the engine with. This is stronger than the outlier
        // band below: a short-shift landing only just under the current
        // target (e.g. 9% low against a 10% band) would otherwise sail
        // straight through the outlier check and get learned as a real
        // correction. Excluded from the on-screen stats too, not just
        // learning -- it isn't data about the upshift point at all.
        if (m_lastThrottleForShift >= g_gearDisplayConfig.gearLearnMinThrottle)
        {
            // Rolling stats track every full-throttle shift, regardless of
            // the tolerance gate below -- these are a "how am I actually
            // doing" readout, not the adaptive control value.
            m_shiftHistory[m_shiftHistoryNext] = (shiftRpm / m_state.maxRpm) * 100.0;
            m_shiftHistoryNext = (m_shiftHistoryNext + 1) % kShiftHistorySize;
            if (m_shiftHistoryCount < kShiftHistorySize) ++m_shiftHistoryCount;
            RecomputeShiftStats();

            m_shiftSumByGear[fromGear] += (shiftRpm / m_state.maxRpm) * 100.0;
            ++m_shiftCountByGear[fromGear];
            m_state.shiftAvgPercentByGear[fromGear] = m_shiftSumByGear[fromGear] / m_shiftCountByGear[fromGear];
            m_state.shiftSampleCountByGear[fromGear] = m_shiftCountByGear[fromGear];

            // Outlier gate: a shift this far off the target is a different
            // event (missed gear, lifting off a spinning wheel ...). The band
            // is a share of max RPM (0.10 = 10%); 0 switches the gate off.
            const double outlierBand = g_gearDisplayConfig.shiftLearnOutlierBand;
            if (!wasCued)
            {
                Log::Write("GearDisplay: shift out of gear %d at %.1f%% (target %.0f%%) -- before the cue, timing not learned",
                           fromGear, actualFraction * 100.0, target * 100.0);
            }
            else if (outlierBand > 0.0 && fabs(gearError) > outlierBand)
            {
                Log::Write("GearDisplay: shift out of gear %d at %.1f%% (target %.0f%%) -- OUTLIER, not learned",
                           fromGear, actualFraction * 100.0, target * 100.0);
            }
            else
            {
                // Landed late -> fire earlier next time, and the reverse.
                // A fraction of the error each time, so one odd shift does
                // not swing it; within ~0.3% is on target. Why these
                // two values: reason not found.
                // Clamped to -5%..+10% of max RPM (kCueCorrMin/Max).
                constexpr double kToleranceFraction = 0.003;
                constexpr double kLearnRate = 0.3;
                double& corr = m_state.cueCorrectionByGear[fromGear];
                if (fabs(gearError) > kToleranceFraction)
                {
                    corr += kLearnRate * gearError;
                    // Written so a NaN is caught too (review F269).
                    if (!(corr >= kCueCorrMin)) corr = kCueCorrMin;
                    if (!(corr <= kCueCorrMax)) corr = kCueCorrMax;
                    strncpy_s(m_shiftSaveKey, m_shiftKey.c_str(), _TRUNCATE);
                    // The target as SET (0 = INI default), not the resolved
                    // one -- else the INI default froze into the car's file
                    // and later INI changes never reached it (review F391).
                    m_shiftSaveTarget = m_state.shiftTargetFraction;
                    memcpy(m_shiftSaveCorr, m_state.cueCorrectionByGear, sizeof(m_shiftSaveCorr));
                    m_shiftPointDirty = true;
                }
                Log::Write("GearDisplay: shift out of gear %d at %.1f%% (target %.0f%%, %s) -- gear %d cue correction now %+.3f",
                           fromGear, actualFraction * 100.0, target * 100.0,
                           gearError > kToleranceFraction ? "late" : gearError < -kToleranceFraction ? "early" : "on target",
                           fromGear, corr);
            }
        }
        else
        {
            Log::Write("GearDisplay: shift out of gear %d at %.0f/%.0f RPM -- off-throttle (%.0f%%), not counted",
                       fromGear, shiftRpm, m_state.maxRpm, m_lastThrottleForShift * 100.0);
        }
    }
    // Neutral is skipped rather than tracked as "the last gear" -- a manual/
    // clutch car genuinely passes through it for the length of every shift,
    // and if a telemetry sample happens to land exactly there, treating it
    // as the last-seen gear would erase which forward gear was actually left
    // (and the RPM it was left at) right before the very transition this
    // state exists to catch -- silently dropping that upshift from learning
    // entirely, since 0 fails the ">= 1" check above. Holding both values
    // from the last real gear across a neutral blip lets a 2 -> 0 -> 3
    // sequence still register correctly as an upshift out of 2, at the RPM
    // it was actually turning at in 2nd -- not whatever the engine happened
    // to show mid-shift with the clutch in.
    if (gear != 0)
    {
        m_lastGearForShift = gear;
        m_lastRpmForShift = m_state.rpm;
        m_lastThrottleForShift = info.mUnfilteredThrottle;
    }
    m_hasLastShiftSample = true; // from the NEXT sample onward, there's a previous one to compare against

    // --- "Shift now" cue ---
    //
    // Fires LED BACK from the target RPM by the reaction-time lead, so the
    // actual shift (after you react) lands ON the target instead of past
    // it -- see the class comment in GearDisplay.h for why this replaced a
    // straight "flash at the target" trigger. Recomputed AFTER the upshift
    // handling above, using this tick's (possibly just-changed) gear/RPM.
    {
        const double targetFraction = (m_state.shiftTargetFraction > 0.0)
                                    ? m_state.shiftTargetFraction
                                    : g_gearDisplayConfig.revLimiterRpmFraction;
        const double gearCorr = (gear >= 1 && gear < State::kMaxGears) ? m_state.cueCorrectionByGear[gear] : 0.0;

        // Only means anything while genuinely trying to accelerate -- a
        // rev-matched downshift's RPM blip happens with the driver already
        // OFF the power and about to brake, and without this gate it could
        // both light the cue and then LATCH it on for the whole braking
        // zone (the latch below only releases on an RPM drop, which engine
        // braking may not deliver quickly). Checked every tick, including
        // while latched, so lifting off the throttle releases it
        // immediately rather than waiting on the RPM hysteresis.
        const bool wantsToAccelerate = info.mUnfilteredThrottle >= g_gearDisplayConfig.shiftCueMinThrottle;

        // Nothing to shift into in top gear (mMaxGears = the car's forward
        // gears; 0 = not reported, then no limit). Asked for 2026-11-23.
        const bool topGear = info.mMaxGears > 0 && gear >= static_cast<int>(info.mMaxGears);

        // review F37: a gear change ends the old gear's cue. Its latch was
        // held against the OLD gear's arm RPM, so it could light all of the
        // next gear and pair its upshift with a stale arm time.
        if (gear != 0 && gear != m_shiftCueGear)   // neutral mid-shift is not a gear change
        {
            m_shiftCueGear = gear;
            m_shiftCueLatched = false;
            m_shiftCuePending = false;
            m_shiftCueExpired = false;
        }
        // Nor re-arm in the first ticks after a shift, before rF2's RPM has
        // dropped to the new gear.
        constexpr double kCueHoldOffAfterShiftSeconds = 0.15;
        const bool justShifted = m_lastGearChangeET >= 0.0
                              && info.mElapsedTime - m_lastGearChangeET < kCueHoldOffAfterShiftSeconds;
        // review F35: no arming during wheelspin -- the RPM climb rate is the
        // tyres, not the engine, and would drag the cue far below target.
        const bool spinning = m_slipCandidate == 2 || m_slipShown == 2;

        bool cueActive = false;
        // Not on the pit limiter (review F258).
        if (gear >= 1 && !topGear && m_state.maxRpm > 1.0 && wantsToAccelerate && info.mSpeedLimiter == 0)
        {
            if (m_shiftCueLatched)
            {
                // Already showing: hold it against the RPM it first fired
                // at, NOT against a freshly recomputed trigger (which rises
                // as the climb rate tapers and would flick the cue off --
                // see m_shiftCueLatched in the header). Released only by a
                // genuine RPM drop: the shift itself, or a real lift.
                constexpr double kReleaseHysteresisFraction = 0.02; // 2% of maxRpm below where it armed
                const double releaseRpm = m_shiftCueArmRpm - m_state.maxRpm * kReleaseHysteresisFraction;
                cueActive = m_state.rpm >= releaseRpm;
            }
            else if (!justShifted && !spinning)
            {
                const double targetRpm = m_state.maxRpm * targetFraction;
                // Capped (review F35): a lead past ~6% of max RPM is a rate
                // spike, not the engine.
                constexpr double kMaxLeadFraction = 0.06;
                double leadRpm = ShiftReactionLeadTimeSeconds() * rpmRate;
                if (leadRpm > m_state.maxRpm * kMaxLeadFraction) leadRpm = m_state.maxRpm * kMaxLeadFraction;
                // Reaction-time lead, plus this gear's learned correction so
                // the shift actually lands on the target.
                // Never below half of max RPM, whatever the numbers say.
                double cueRpm = targetRpm - leadRpm - gearCorr * m_state.maxRpm;
                if (cueRpm < m_state.maxRpm * 0.5) cueRpm = m_state.maxRpm * 0.5;
                cueActive = m_state.rpm >= cueRpm;
                if (cueActive)
                    m_shiftCueArmRpm = cueRpm;
            }
        }
        m_shiftCueLatched = cueActive;

        // Once timed out, it stays un-armed until the cue releases or the
        // gear changes (review F31): re-arming every tick restarted the
        // measurement each ~2 s and learned a fake reaction.
        if (cueActive && !m_shiftCuePending && !m_shiftCueExpired)
        {
            m_shiftCuePending = true;
            m_shiftCueArmedET = info.mElapsedTime;
        }
        else if (!cueActive)
        {
            m_shiftCuePending = false;
            m_shiftCueExpired = false;
        }
        // Still active but nothing has happened for a long time (e.g.
        // deliberately holding it against the limiter) -- abandon the
        // pending reaction measurement rather than letting a much later
        // upshift pair with a stale armed time.
        if (m_shiftCuePending && (info.mElapsedTime - m_shiftCueArmedET) > g_gearDisplayConfig.shiftReactionTimeoutSeconds)
        {
            m_shiftCuePending = false;
            m_shiftCueExpired = true;
        }

        m_state.shiftCueActive = cueActive;
    }

    m_state.valid = true;
    LeaveCriticalSection(&m_lock);
}

void GearDisplayStore::RecomputeShiftStats()
{
    // Called with m_lock already held (from Update()).
    double sorted[kShiftHistorySize];
    std::copy(m_shiftHistory, m_shiftHistory + m_shiftHistoryCount, sorted);
    std::sort(sorted, sorted + m_shiftHistoryCount);

    double sum = 0.0;
    for (int i = 0; i < m_shiftHistoryCount; ++i) sum += sorted[i];
    m_state.shiftAvgPercent = sum / m_shiftHistoryCount;

    // Nearest-rank 1st percentile -- with few samples this is just the
    // minimum, which is the right behaviour (not enough data yet for a real
    // percentile, but "your earliest shift so far" is still meaningful).
    int p1Index = static_cast<int>(0.01 * m_shiftHistoryCount);
    if (p1Index >= m_shiftHistoryCount) p1Index = m_shiftHistoryCount - 1;
    m_state.shiftP1Percent = sorted[p1Index];
    m_state.shiftSampleCount = m_shiftHistoryCount;
}

double GearDisplayStore::ShiftReactionLeadTimeSeconds() const
{
    // m_avgShiftReactionSeconds is owned by this (the telemetry) thread, so
    // no lock is needed to read it here.
    double lead = g_gearDisplayConfig.shiftReactionDefaultSeconds;
    if (g_gearDisplayConfig.shiftReactionAdaptiveEnabled && m_avgShiftReactionSeconds > 0.0)
        lead = m_avgShiftReactionSeconds;

    if (lead < g_gearDisplayConfig.shiftReactionMinSeconds) lead = g_gearDisplayConfig.shiftReactionMinSeconds;
    if (lead > g_gearDisplayConfig.shiftReactionMaxSeconds) lead = g_gearDisplayConfig.shiftReactionMaxSeconds;
    return lead;
}

void GearDisplayStore::RecordShiftReaction(double reactionSeconds)
{
    // Called with m_lock already held (from Update()).
    m_shiftReactionHistory[m_shiftReactionHistoryNext] = reactionSeconds;
    m_shiftReactionHistoryNext = (m_shiftReactionHistoryNext + 1) % kShiftReactionHistorySize;
    if (m_shiftReactionHistoryCount < kShiftReactionHistorySize) ++m_shiftReactionHistoryCount;

    double sum = 0.0;
    for (int i = 0; i < m_shiftReactionHistoryCount; ++i) sum += m_shiftReactionHistory[i];
    m_avgShiftReactionSeconds = sum / m_shiftReactionHistoryCount;

    m_state.shiftReactionAvgSeconds = m_avgShiftReactionSeconds;
    m_state.shiftReactionLatestSeconds = reactionSeconds;
    m_state.shiftReactionSampleCount = m_shiftReactionHistoryCount;

    Log::Write("GearDisplay: shift reaction %.0fms (avg %.0fms over %d), cue lead now %.0fms",
               reactionSeconds * 1000.0, m_avgShiftReactionSeconds * 1000.0,
               m_shiftReactionHistoryCount, ShiftReactionLeadTimeSeconds() * 1000.0);
}

void GearDisplayStore::ResetTimedStateLocked()
{
    // review F248: everything stamped with mElapsedTime. That clock restarts
    // near 0 each session, so old stamps would hold e.g. the slip colour
    // until the new clock caught up. Called with m_lock held.
    m_slipCandidate = 0;
    m_slipCandidateSince = -1.0;
    m_slipShown = 0;
    m_slipShownSince = -1.0;
    m_state.slipState = 0;
    m_lastGearForTcCut = -999;
    m_lastGearChangeET = -1.0;
    m_shiftCuePending = false;
    m_shiftCueExpired = false;
    m_shiftCueLatched = false;
    m_shiftCueArmedET = -1.0;
    m_lastTimeForRate = -1.0;
    m_rpmRateSmoothed = 0.0;
    m_plateauStartET = -1.0;
}

void GearDisplayStore::Clear()
{
    if (!m_ready)
        return;
    EnterCriticalSection(&m_lock);
    // Callers flush (Persist::FlushAllNow) before Clear() -- see Plugin.cpp.
    // A save still waiting regardless (that flush timed out) is kept rather
    // than dropped: the save slots carry their own key and values, so they
    // can no longer end up written under a cleared key, which is why they
    // used to be dropped here.
    m_lastSpeedLimiterOn = false;
    m_episodeMaxKmh = 0.0;
    ResetTimedStateLocked();
    LeaveCriticalSection(&m_lock);
    // The pit-limit key is forgotten, so the next session reloads it from
    // disk even for the same car and track. Only Update() (telemetry) touches
    // the key, so it is told to rather than the key being cleared from here.
    m_keysInvalidated.store(true);
}

void GearDisplayStore::AdjustShiftTarget(int steps)
{
    if (!m_ready || steps == 0)
        return;
    EnterCriticalSection(&m_lock);
    double t = m_state.shiftTargetFraction > 0.0 ? m_state.shiftTargetFraction : g_gearDisplayConfig.revLimiterRpmFraction;
    int pct = static_cast<int>(floor(t * 100.0 + 0.5)) + steps;
    if (pct < 70) pct = 70;
    if (pct > 100) pct = 100;
    m_state.shiftTargetFraction = pct / 100.0;
    if (!m_shiftKey.empty())
    {
        strncpy_s(m_shiftSaveKey, m_shiftKey.c_str(), _TRUNCATE);
        m_shiftSaveTarget = m_state.shiftTargetFraction;
        memcpy(m_shiftSaveCorr, m_state.cueCorrectionByGear, sizeof(m_shiftSaveCorr));
        m_shiftPointDirty = true;
    }
    LeaveCriticalSection(&m_lock);
}

void GearDisplayStore::FlushIfDirty()
{
    if (!m_ready)
        return;
    // Save thread, any time. Copy what is dirty under the lock, write after
    // letting go: Update() (telemetry) and Read() (render, every frame) both
    // take m_lock.
    bool savePit = false, saveShift = false;
    char pitKey[sizeof(m_pitSaveKey)], shiftKey[sizeof(m_shiftSaveKey)];
    double pitKmh = 0.0, shiftTarget = 0.0;
    double shiftCorr[State::kMaxGears] = {};
    EnterCriticalSection(&m_lock);
    if (m_pitLimitDirty)
    {
        memcpy(pitKey, m_pitSaveKey, sizeof(pitKey));
        pitKmh = m_pitSaveKmh;
        m_pitLimitDirty = false;
        savePit = pitKey[0] != '\0';
    }
    if (m_shiftPointDirty)
    {
        memcpy(shiftKey, m_shiftSaveKey, sizeof(shiftKey));
        shiftTarget = m_shiftSaveTarget;
        memcpy(shiftCorr, m_shiftSaveCorr, sizeof(shiftCorr));
        m_shiftPointDirty = false;
        saveShift = shiftKey[0] != '\0';
    }
    LeaveCriticalSection(&m_lock);

    // A failed write is queued again, a few times in a row only, and only if
    // nothing newer is waiting. The slot still holds the same key and value:
    // it changes only together with its dirty flag.
    static int s_pitFails = 0, s_shiftFails = 0;
    if (savePit)
    {
        if (WritePitLimitFile(pitKey, pitKmh)) s_pitFails = 0;
        else if (++s_pitFails <= 3)
        {
            EnterCriticalSection(&m_lock);
            m_pitLimitDirty = true;
            LeaveCriticalSection(&m_lock);
        }
    }
    if (saveShift)
    {
        if (WriteShiftTargetFile(shiftKey, shiftTarget, shiftCorr)) s_shiftFails = 0;
        else if (++s_shiftFails <= 3)
        {
            EnterCriticalSection(&m_lock);
            m_shiftPointDirty = true;
            LeaveCriticalSection(&m_lock);
        }
    }
}

void GearDisplayStore::FlushSettingsIfDirty()
{
    if (!m_ready)
        return;
    char key[sizeof(m_laneSaveKey)];
    double kmh = 0.0;
    EnterCriticalSection(&m_lock);
    const bool save = m_laneLimitDirty && m_laneSaveKey[0] != '\0';
    m_laneLimitDirty = false;
    memcpy(key, m_laneSaveKey, sizeof(key));
    kmh = m_laneSaveKmh;
    LeaveCriticalSection(&m_lock);
    static int s_fails = 0;
    if (!save)
        return;
    if (WritePitLaneLimitFile(key, kmh)) s_fails = 0;
    else if (++s_fails <= 3)   // again next pass, as in FlushIfDirty
    {
        EnterCriticalSection(&m_lock);
        m_laneLimitDirty = true;
        LeaveCriticalSection(&m_lock);
    }
}

void GearDisplayStore::SetPitLaneLimit(double kmh)
{
    if (!m_ready)
        return;
    if (kmh < 0.0) kmh = 0.0;
    EnterCriticalSection(&m_lock);
    // Copied with its track now, so leaving the track before the save still
    // writes it to the right file.
    if (!m_laneKey.empty())
    {
        m_state.pitLaneLimitKmh = kmh;
        strncpy_s(m_laneSaveKey, m_laneKey.c_str(), _TRUNCATE);
        m_laneSaveKmh = kmh;
        m_laneLimitDirty = true;
    }
    LeaveCriticalSection(&m_lock);
}

GearDisplayStore::State GearDisplayStore::Read()
{
    State copy;
    if (!m_ready)
        return copy;

    EnterCriticalSection(&m_lock);
    copy = m_state;
    LeaveCriticalSection(&m_lock);
    return copy;
}

namespace
{
    // Wall-clock seconds (QPC), render thread.
    double BlinkNowSeconds()
    {
        static LARGE_INTEGER s_freq = {};
        if (s_freq.QuadPart == 0)
            QueryPerformanceFrequency(&s_freq);
        LARGE_INTEGER now;
        QueryPerformanceCounter(&now);
        return s_freq.QuadPart ? static_cast<double>(now.QuadPart) / static_cast<double>(s_freq.QuadPart) : 0.0;
    }

    // Blink phase 0..1 (< 0.5 = on), worked out from an absolute clock so
    // each caller's period really applies (review F39/F46: one shared
    // accumulated phase made every caller blink at the first one's rate).
    // sinceSeconds starts the cycle at a given moment, "on" half first.
    float TickBlink(double periodSeconds, double sinceSeconds = 0.0)
    {
        const double period = (periodSeconds > 0.02) ? periodSeconds : 0.02;
        double t = BlinkNowSeconds() - sinceSeconds;
        if (t < 0.0) t = 0.0;
        return static_cast<float>(fmod(t / period, 1.0));
    }

    // The idle fade of the gear row and the boxes that belong to it, 0..1.
    // Shares the pedal trace's own "moving or on the pedals" activity clock,
    // so they all agree on what counts as idle. Wall-clock driven so it keeps
    // fading even if telemetry stops (e.g. back at the menu). Any number of
    // calls a frame.
    float IdleFade(float idleFadeSeconds)
    {
        static float s_displayAlpha = 0.0f;
        static LARGE_INTEGER s_lastDrawTime = {};
        static LARGE_INTEGER s_freq = {};
        if (s_freq.QuadPart == 0)
            QueryPerformanceFrequency(&s_freq);

        LARGE_INTEGER now;
        QueryPerformanceCounter(&now);
        double frameDt = 0.0;
        if (s_lastDrawTime.QuadPart != 0 && s_freq.QuadPart != 0)
        {
            frameDt = static_cast<double>(now.QuadPart - s_lastDrawTime.QuadPart) / static_cast<double>(s_freq.QuadPart);
            if (frameDt < 0.0 || frameDt > 1.0) frameDt = 0.0;
        }
        s_lastDrawTime = now;

        // A panel you cannot see is a panel you cannot grab: held (and snapped,
        // not eased) at full in layout mode.
        if (Layout::SuppressFade())
            return s_displayAlpha = 1.0f;
        const float target = g_pedalTrace.SecondsSinceActive() < 0.05 ? 1.0f : 0.0f;
        const float step = static_cast<float>(frameDt) / (idleFadeSeconds > 0.01f ? idleFadeSeconds : 0.01f);
        if (s_displayAlpha < target)
            s_displayAlpha = (std::min)(s_displayAlpha + step, target);
        else
            s_displayAlpha = (std::max)(s_displayAlpha - step, target);
        return s_displayAlpha;
    }
}

bool GearDisplay::Draw(Renderer& renderer, int screenWidth, int screenHeight)
{
    // Medium tier (~25Hz): gear/speed text can't be read faster than this
    // anyway, so skip past all the layout/formatting work below on frames
    // that aren't due and just replay what was drawn last time. Bypassed
    // while layout mode is active so dragging/resizing this panel stays at
    // full responsiveness.
    static RenderThrottle s_throttle(0.04);
    // review F42/F285: the shift cue is timing-critical. Its blink restarts
    // ("on" first) the moment it arms, and a replayed frame is only allowed
    // while nothing that matters changed -- gear, cue, limiter, ABS/TC, slip
    // and every blink edge force a fresh frame at once.
    static double s_cueOnSince = -1.0;
    bool cueBlinkOn = false;
    {
        const GearDisplayStore::State ks = g_gearDisplay.Read();
        if (ks.shiftCueActive) { if (s_cueOnSince < 0.0) s_cueOnSince = BlinkNowSeconds(); }
        else s_cueOnSince = -1.0;
        const double period = g_gearDisplayConfig.blinkPeriodSeconds;
        cueBlinkOn = s_cueOnSince >= 0.0 && TickBlink(period, s_cueOnSince) < 0.5f;
        const unsigned key = static_cast<unsigned>(ks.gear + 2)
            | (ks.shiftCueActive ? 1u << 8 : 0u) | (cueBlinkOn ? 1u << 9 : 0u)
            | (ks.speedLimiterOn ? 1u << 10 : 0u) | (ks.absActive ? 1u << 11 : 0u)
            | (ks.tcActive ? 1u << 12 : 0u) | (static_cast<unsigned>(ks.slipState & 3) << 13)
            | (TickBlink(period) < 0.5f ? 1u << 15 : 0u) | (TickBlink(period * 0.5) < 0.5f ? 1u << 16 : 0u)
            | (ks.valid ? 1u << 17 : 0u);
        static unsigned s_lastKey = 0xFFFFFFFFu;
        const bool changed = key != s_lastKey;
        s_lastKey = key;
        if (!changed && !Layout::Active() && s_throttle.TryReplay(renderer))
            return true;
    }
    RenderThrottle::Capture throttleCapture(s_throttle, renderer);

    // This widget paints its own background panel, so the renderer's
    // per-string text plate would just double-darken over it. Restored on
    // every exit path by the scope guard, since Draw() returns from several
    // places.
    struct TextBgGuard
    {
        Renderer& r; bool prev;
        explicit TextBgGuard(Renderer& rr) : r(rr), prev(rr.TextBackgroundEnabled()) { r.SetTextBackground(false); }
        ~TextBgGuard() { r.SetTextBackground(prev); }
    } textBgGuard(renderer);

    const GearDisplayConfig& cfg = g_gearDisplayConfig;
    const PitLimiterConfig& plCfg = g_pitLimiterConfig;

    if (!cfg.enabled)
        return false;

    const GearDisplayStore::State state = g_gearDisplay.Read();
    if (!state.valid)
        return false;

    const float fade = IdleFade(cfg.idleFadeSeconds);
    if (fade <= 0.004f)
        return false; // fully faded -- nothing to draw

    const float phase = TickBlink(cfg.blinkPeriodSeconds);
    const bool blinkOn = phase < 0.5f;

    // Three states, in priority order -- you can only usefully be told the
    // most urgent one at a time:
    //   purple: genuinely about to hit the PHYSICAL rev limiter. Checked
    //     directly against maxRpm, never against the shift target, so it
    //     can't be tuned away by the setting that drives the blue cue -- if
    //     the target leaves too little margin, or you're holding a gear on
    //     purpose, this still fires.
    //   blue: the "shift now" cue. shiftCueActive is computed in
    //     GearDisplayStore::Update() (the telemetry thread), NOT from a
    //     fixed RPM fraction checked here: it fires LED BACK from the
    //     target RPM you set by your own measured reaction time, so the
    //     actual shift lands ON the target once you react to it (see
    //     GearDisplay.h's class comment).
    //   neutral / first gear: solid warning colours, see below.
    // Flashes the GEAR PANEL'S BACKGROUND, not the digit itself -- the
    // number stays a plain, always-legible white; the box is what flags it.
    float gearBgR = cfg.bgR, gearBgG = cfg.bgG, gearBgB = cfg.bgB;
    // The neutral warning takes priority over the RPM-based ones below (the
    // first-gear one no longer does, see the order further down): being in
    // neutral or first gear is itself worth flagging
    // regardless of what the RPM happens to be doing (idling in neutral is
    // never near the limiter, so the checks below would never fire for it
    // anyway) -- e.g. an accidental downshift to neutral, or forgetting
    // you're still in first on a standing start. Solid, not blinking: this
    // is a state readout, not a one-off alert to react to and dismiss.
    // Neutral only turns red once it has held for 0.2 s: a quick upshift
    // passes through neutral for a frame or two, which flashed the box red
    // on every gear change.
    bool neutralHeld = false;
    {
        static LARGE_INTEGER s_neutralSince = {};
        static LARGE_INTEGER s_nFreq = {};
        if (s_nFreq.QuadPart == 0) QueryPerformanceFrequency(&s_nFreq);
        if (state.gear == 0)
        {
            LARGE_INTEGER nowN;
            QueryPerformanceCounter(&nowN);
            if (s_neutralSince.QuadPart == 0) s_neutralSince = nowN;
            neutralHeld = static_cast<double>(nowN.QuadPart - s_neutralSince.QuadPart)
                        / static_cast<double>(s_nFreq.QuadPart) >= 0.2;
        }
        else
        {
            s_neutralSince.QuadPart = 0;
        }
    }
    // Order (review F41/F33): neutral, then the purple limiter warning and
    // the blue cue, and only then the first-gear tint -- the tint used to
    // hide both in 1st while the cue was still armed and learned from.
    // In 1st the off half of the blink shows the tint, not the plain plate.
    const bool firstGearTint = cfg.firstGearWarnEnabled && state.gear == 1;
    if (cfg.neutralWarnEnabled && state.gear == 0 && neutralHeld)
    {
        gearBgR = cfg.neutralWarnR; gearBgG = cfg.neutralWarnG; gearBgB = cfg.neutralWarnB;
    }
    else if (state.maxRpm > 1.0 && state.rpm >= state.maxRpm * cfg.trueLimiterWarnFraction)
    {
        if (blinkOn) { gearBgR = cfg.trueLimiterR; gearBgG = cfg.trueLimiterG; gearBgB = cfg.trueLimiterB; }
        else if (firstGearTint) { gearBgR = cfg.firstGearWarnR; gearBgG = cfg.firstGearWarnG; gearBgB = cfg.firstGearWarnB; }
    }
    else if (state.shiftCueActive)
    {
        if (cueBlinkOn) { gearBgR = cfg.revLimiterR; gearBgG = cfg.revLimiterG; gearBgB = cfg.revLimiterB; }
        else if (firstGearTint) { gearBgR = cfg.firstGearWarnR; gearBgG = cfg.firstGearWarnG; gearBgB = cfg.firstGearWarnB; }
    }
    else if (firstGearTint)
    {
        gearBgR = cfg.firstGearWarnR; gearBgG = cfg.firstGearWarnG; gearBgB = cfg.firstGearWarnB;
    }
    // The solid-red "getting close, nothing urgent yet" state that used to
    // sit here (cfg.shiftRpmFraction/cfg.shiftR) has been removed at
    // the user's request: the blue "shift now" cue above is the only timing
    // aid wanted, and the extra red state ahead of it was just noise. The
    // purple true-limiter and the neutral/first-gear warnings above are
    // unrelated states, kept as they were.

    // Same convention as the gear panel above: colour the BOX, never the
    // digits, so the number stays plain and always legible.
    float speedBgR = cfg.bgR, speedBgG = cfg.bgG, speedBgB = cfg.bgB;
    // Longitudinal tyre state, replacing the ABS/TC yellow this box used to
    // flash (that has moved to its own box beside the gear digit). Solid
    // rather than blinking: it is a readout of what the tyres are doing, not
    // an alert to be noticed once and dismissed.
    if (state.slipState == 1)      { speedBgR = cfg.lockSlipR; speedBgG = cfg.lockSlipG; speedBgB = cfg.lockSlipB; }
    else if (state.slipState == 2) { speedBgR = cfg.spinSlipR; speedBgG = cfg.spinSlipG; speedBgB = cfg.spinSlipB; }

    // Sized and clamped so no value can overflow (review F34/F43: an
    // overflowing sprintf_s ends the game).
    char gearBuf[16];
    if (state.gear < 0) strcpy_s(gearBuf, "R");
    else if (state.gear == 0) strcpy_s(gearBuf, "N");
    else sprintf_s(gearBuf, "%d", (std::min)(state.gear, 99));

    char speedBuf[16] = "";
    if (cfg.speedEnabled)
    {
        double speedDisplay = cfg.speedUnitsKmh ? (state.speedMs * 3.6) : (state.speedMs * 2.23694);
        if (!std::isfinite(speedDisplay) || speedDisplay < 0.0) speedDisplay = 0.0;
        if (speedDisplay > 999.0) speedDisplay = 999.0;
        sprintf_s(speedBuf, "%d", static_cast<int>(speedDisplay + 0.5));
    }

    const float panelCenterX = screenWidth * cfg.centerXFraction;
    const float panelCenterY = screenHeight * cfg.centerYFraction;

    // cfg.scale is the layout-mode corner-handle multiplier. Folding it
    // in HERE rather than applying it to the drawn box means every pixel
    // value downstream -- text height, padding, gaps, corner radii --
    // scales with it in exact proportion, because they all already
    // derive from this one value.
    const float uiScale = static_cast<float>(screenHeight) / 2160.0f * cfg.scale;
    const float gearTextHeightPx = cfg.gearTextHeightPx * uiScale;
    const float speedTextHeightPx = cfg.speedTextHeightPx * uiScale;
    const float bgPaddingPx = cfg.bgPaddingPx * uiScale;
    const float bgCornerRadiusPx = cfg.bgCornerRadiusPx * uiScale;
    const float gapPx = cfg.gapPx * uiScale;
    const float borderThicknessPx = cfg.borderThicknessPx * uiScale;
    const float plTextHeightPx = g_pitLimiterConfig.textHeightPx * uiScale;
    const float plInfoTextHeightPx = g_pitLimiterConfig.infoTextHeightPx * uiScale;
    const float plDeltaTextHeightPx = g_pitLimiterConfig.deltaTextHeightPx * uiScale;
    const float plPaddingPx = g_pitLimiterConfig.paddingPx * uiScale;

    // Widest of N/R/8 (user, 2026-12-01): the panel and everything anchored to
    // it no longer shifts between gears.
    const float gearW = (std::max)({ renderer.MeasureText(gearBuf, gearTextHeightPx), renderer.MeasureText("8", gearTextHeightPx),
                                     renderer.MeasureText("N", gearTextHeightPx), renderer.MeasureText("R", gearTextHeightPx) });
    // At least three digits wide (review F40), so the box -- and everything
    // anchored to its right edge (tyre lockup box, PIT box, alert line) -- does
    // not move as the speed goes from 9 to 10 to 100.
    const float speedW = cfg.speedEnabled
        ? (std::max)(renderer.MeasureText(speedBuf, speedTextHeightPx), renderer.MeasureText("000", speedTextHeightPx))
        : 0.0f;

    // Gear and speed each get their own panel, same height, side by side with
    // a gap -- matching the reference HUD's two separate segment displays
    // rather than one shared box.
    const float gearPanelW = gearW + bgPaddingPx * 2.0f;
    const float speedPanelW = cfg.speedEnabled ? (speedW + bgPaddingPx * 2.0f) : 0.0f;
    const float tallestTextH = (cfg.speedEnabled && speedTextHeightPx > gearTextHeightPx)
                              ? speedTextHeightPx : gearTextHeightPx;
    const float panelH = tallestTextH + bgPaddingPx * 2.0f;

    // The GEAR panel's own centre sits on screen centre (centerXFraction) --
    // the speed panel extends to its right, rather than the pair being
    // centred as a combined unit (which would push the gear number off
    // centre to make room for the speed panel).
    const float gearPanelCenterX = panelCenterX;
    const float speedPanelCenterX = panelCenterX + gearPanelW * 0.5f + gapPx + speedPanelW * 0.5f;

    // --- ABS / TC box, immediately LEFT of the gear digit ---
    //
    // Drawn only while something is actually intervening, so it costs no
    // screen space the rest of the time. It hangs off the left rather than
    // displacing anything: the gear digit stays exactly on the panel's
    // anchor whether this is showing or not, so the dashboard does not
    // shuffle sideways every time ABS bites.
    // Each can be switched off from the shortcut list (cfg.showAbs/showTc).
    const bool absOn = state.absActive && cfg.showAbs;
    const bool tcOn = state.tcActive && cfg.showTc;
    char absTcBuf[20] = "";
    if (absOn && tcOn) strcpy_s(absTcBuf, "ABS TC");
    else if (absOn) strcpy_s(absTcBuf, "ABS");
    else if (tcOn) strcpy_s(absTcBuf, "TC");
    // Pit limiter on: the box shows the whole time it is engaged (coloured
    // by speed vs the pit-lane limit, see below), not only during a cut.
    // The pit-lane limit, km/h: yours for this track, else the track's own (its .gdb, TrackAiw.h),
    // else where the limiter has been seen to hold.
    const double trackPitKmh = TrackAiw::PitLimitKmh();
    const double pitLimitKmh = state.pitLaneLimitKmh > 0.0 ? state.pitLaneLimitKmh
                             : trackPitKmh > 0.0 ? trackPitKmh : state.learnedPitLimitKmh;
    // OVER SPEED also in the pit lane with the limiter off (review F48). The
    // player's mInPits, not speed alone, so the pit-entry road before the lane
    // proper does not flash it.
    const bool inPitLane = g_tyreWear.PlayerInPits();
    // 0.5 km/h of tolerance, so sitting right at the limit does not flash.
    const bool pitOverSpeed = (state.speedLimiterOn || inPitLane) && pitLimitKmh > 0.0 && state.speedMs * 3.6 > pitLimitKmh + 0.5;
    const bool pitBox = state.speedLimiterOn || pitOverSpeed;
    // "PIT LIMITER ON" spelled out (user, 2026-11-25; was just "PIT").
    if (pitBox) strcpy_s(absTcBuf, pitOverSpeed ? "OVER SPEED" : "PIT LIMITER ON");

    // Forced visible (with a placeholder) in layout mode -- otherwise a box
    // that only ever appears while ABS/TC is actively cutting could never be
    // seen, let alone dragged into place, during a normal setup session.
    const bool absTcPlaceholder = Layout::Preview() && absTcBuf[0] == 0;
    if (absTcPlaceholder)
        strcpy_s(absTcBuf, "ABS TC");
    const bool showAbsTc = cfg.absTcBoxEnabled && absTcBuf[0] != 0;
    const float absTcGapPx = cfg.absTcBoxGapPx * uiScale;
    // Half the gear digit's own text size -- this box just names which
    // system is intervening, it doesn't need to be as loud as the gear
    // number itself, and the user asked for the box itself narrower.
    const float absTcTextHeightPx = gearTextHeightPx * 0.5f;
    // Sized to the widest string it can ever hold, not to the live text, so
    // the box does not change width as ABS and TC come and go.
    // OVER SPEED is wider: the box grows (to the left, away from the gear
    // digit) only while it says that.
    const float absTcTextW = renderer.MeasureText(pitBox ? absTcBuf : "ABS TC", absTcTextHeightPx);   // pit text sets its own width
    const float absTcPanelW = absTcTextW + bgPaddingPx * 2.0f;
    const float absTcCenterX = gearPanelCenterX - gearPanelW * 0.5f - absTcGapPx - absTcPanelW * 0.5f;

    // One draggable unit spanning both boxes -- grabbing the speed readout
    // and having only the gear digit move would be surprising.
    {
        // Registered at its biggest size (user, 2026-12-01): always room for
        // the ABS/TC box at its widest text ("PIT LIMITER ON"), whether it is
        // showing right now or not, so the placed box never grows.
        float absTcMaxTextW = renderer.MeasureText("ABS TC", absTcTextHeightPx);
        absTcMaxTextW = (std::max)(absTcMaxTextW, renderer.MeasureText("OVER SPEED", absTcTextHeightPx));
        absTcMaxTextW = (std::max)(absTcMaxTextW, renderer.MeasureText("PIT LIMITER ON", absTcTextHeightPx));
        const float absTcMaxPanelW = absTcMaxTextW + bgPaddingPx * 2.0f;
        const float gearLeft = gearPanelCenterX - gearPanelW * 0.5f;
        const float unitLeft = cfg.absTcBoxEnabled ? (gearLeft - absTcGapPx - absTcMaxPanelW) : gearLeft;
        const float unitRight = cfg.speedEnabled ? (speedPanelCenterX + speedPanelW * 0.5f)
                                                 : (gearPanelCenterX + gearPanelW * 0.5f);
        Layout::Register("Gear / speed", "GearDisplay", "CenterXFraction", "CenterYFraction",
                         &g_gearDisplayConfig.centerXFraction, &g_gearDisplayConfig.centerYFraction,
                         (unitLeft + unitRight) * 0.5f, panelCenterY,
                         (unitRight - unitLeft) * 0.5f, panelH * 0.5f,
                         &g_gearDisplayConfig.scale, "Scale");
    }

    // The full-width PIT LIMITER bar that used to cover this whole row is
    // retired (2026-11-21): the limiter now shows only as "PIT LIMITER ON" /
    // "OVER SPEED" flashing in the ABS/TC box, so gear and speed stay visible.
    // pitSquare is therefore always false and everything below that depends on
    // it (and on pitBarPlaceholder) never runs. Left in, not needed.
    const bool pitSquare = false;
    if (pitSquare) {}
    else if (showAbsTc)
    {
        // The lit colour of this box, kept for the text when backgrounds are
        // off (review F47: dark text with no plate under it was unreadable).
        float litR = 1.0f, litG = 1.0f, litB = 1.0f;
        {
            if (absTcPlaceholder) {}
            else if (pitBox)
            {
                if (pitOverSpeed) { litR = 0.95f; litG = 0.12f; litB = 0.10f; }
                else if (pitLimitKmh > 0.0) { litR = 0.15f; litG = 0.85f; litB = 0.25f; }
                else { litR = 1.0f; litG = 0.65f; litB = 0.1f; }
            }
            else
            {
                const PedalConfig& pc = g_pedalConfig;
                const bool useAbs = absOn && (!tcOn || blinkOn);
                litR = useAbs ? pc.brakeRawR : pc.throttleRawR;
                litG = useAbs ? pc.brakeRawG : pc.throttleRawG;
                litB = useAbs ? pc.brakeRawB : pc.throttleRawB;
            }
        }
        if (cfg.backgroundEnabled)
        {
            // The placeholder shown for positioning in layout mode gets the
            // normal panel plate rather than the lit flash colour -- that
            // flash means "intervening right now", which isn't true here.
            if (absTcPlaceholder)
                renderer.AddFilledRoundedRect(absTcCenterX, panelCenterY, absTcPanelW * 0.5f, panelH * 0.5f,
                                              bgCornerRadiusPx, 0.0f, gearBgR, gearBgG, gearBgB, cfg.bgA * fade);
            else if (pitBox)
            {
                // Pit limiter on: green at or under the pit-lane limit, red
                // reading OVER SPEED above it; amber while no limit is known.
                // Where the limit comes from: see pitLimitKmh above.
                // Flashes the whole time the limiter is on; twice as fast
                // while over the limit.
                const bool fastBlink = TickBlink(cfg.blinkPeriodSeconds * 0.5) < 0.5f;
                float r = 1.0f, g = 0.65f, b = 0.1f, a = cfg.bgA * fade * (blinkOn ? 1.0f : 0.3f); // amber: limit unknown
                if (pitOverSpeed)
                { r = 0.95f; g = 0.12f; b = 0.10f; a = cfg.bgA * fade * (fastBlink ? 1.0f : 0.25f); }
                else if (pitLimitKmh > 0.0)
                { r = 0.15f; g = 0.85f; b = 0.25f; }
                renderer.AddFilledRoundedRect(absTcCenterX, panelCenterY, absTcPanelW * 0.5f, panelH * 0.5f,
                                              bgCornerRadiusPx, 0.0f, r, g, b, a);
            }
            else
            {
                // Same colours as the pedal trace: ABS in the brake trace's
                // amber, TC in the throttle trace's cyan, flashing. With both
                // cutting at once the flash alternates between the two.
                const PedalConfig& pc = g_pedalConfig;
                const bool useAbs = absOn && (!tcOn || blinkOn);
                const float r = useAbs ? pc.brakeRawR : pc.throttleRawR;
                const float g = useAbs ? pc.brakeRawG : pc.throttleRawG;
                const float b = useAbs ? pc.brakeRawB : pc.throttleRawB;
                const bool both = absOn && tcOn;
                const float a = (both || blinkOn ? 1.0f : 0.35f) * cfg.bgA * fade;
                renderer.AddFilledRoundedRect(absTcCenterX, panelCenterY, absTcPanelW * 0.5f, panelH * 0.5f,
                                              bgCornerRadiusPx, 0.0f, r, g, b, a);
            }
        }
        // Dark text on the lit background: this box only exists while it is
        // saying something, so the whole box lights up rather than just the
        // letters. The layout-mode placeholder dims the text instead, since
        // there is no lit background under it to read dark text against.
        if (absTcPlaceholder)
            renderer.AddText(absTcCenterX, panelCenterY - absTcTextHeightPx * 0.5f, absTcBuf, absTcTextHeightPx,
                             0.5f, 0.5f, 0.5f, fade, Renderer::HAlign::Center);
        else if (cfg.backgroundEnabled)
            renderer.AddText(absTcCenterX, panelCenterY - absTcTextHeightPx * 0.5f, absTcBuf, absTcTextHeightPx,
                             0.05f, 0.05f, 0.05f, fade, Renderer::HAlign::Center);
        else
            renderer.AddText(absTcCenterX, panelCenterY - absTcTextHeightPx * 0.5f, absTcBuf, absTcTextHeightPx,
                             litR, litG, litB, fade, Renderer::HAlign::Center);
    }

    // While the PIT LIMITER bar sits over this row, the gear and speed
    // panels are not drawn at all: text is layered above every filled box,
    // so the digits would otherwise show through the bar. Moved clear of
    // the row, the bar leaves them alone.
    bool hideRowForPitBar = false;
    if (pitSquare)
    {
        const PitLimiterConfig& pl = g_pitLimiterConfig;
        if (pl.barXFraction < 0.0f || pl.barYFraction < 0.0f)
            hideRowForPitBar = true;
        else
        {
            const float rowLeft = cfg.absTcBoxEnabled ? (absTcCenterX - absTcPanelW * 0.5f) : (gearPanelCenterX - gearPanelW * 0.5f);
            const float rowRight = cfg.speedEnabled ? (speedPanelCenterX + speedPanelW * 0.5f) : (gearPanelCenterX + gearPanelW * 0.5f);
            const float bs = (pl.barScale > 0.05f) ? pl.barScale : 0.05f;
            const float bhw = (rowRight - rowLeft) * 0.5f * bs, bhh = panelH * 0.5f * bs;
            const float bx = screenWidth * pl.barXFraction, by = screenHeight * pl.barYFraction;
            hideRowForPitBar = bx - bhw < rowRight && bx + bhw > rowLeft
                            && by - bhh < panelCenterY + panelH * 0.5f && by + bhh > panelCenterY - panelH * 0.5f;
        }
    }
    if (!hideRowForPitBar)
    {
    if (cfg.backgroundEnabled)
    {
        renderer.AddFilledRoundedRect(gearPanelCenterX, panelCenterY, gearPanelW * 0.5f, panelH * 0.5f,
                                      bgCornerRadiusPx, 0.0f, gearBgR, gearBgG, gearBgB, cfg.bgA * fade);
        if (cfg.speedEnabled)
        {
            renderer.AddFilledRoundedRect(speedPanelCenterX, panelCenterY, speedPanelW * 0.5f, panelH * 0.5f,
                                          bgCornerRadiusPx, 0.0f, speedBgR, speedBgG, speedBgB, cfg.bgA * fade);
        }
    }
    if (cfg.borderEnabled && !Layout::Moving())
    {
        renderer.AddRectOutline(gearPanelCenterX, panelCenterY, gearPanelW * 0.5f, panelH * 0.5f,
                                borderThicknessPx, cfg.borderR, cfg.borderG, cfg.borderB, fade);
        if (cfg.speedEnabled)
        {
            renderer.AddRectOutline(speedPanelCenterX, panelCenterY, speedPanelW * 0.5f, panelH * 0.5f,
                                    borderThicknessPx, cfg.borderR, cfg.borderG, cfg.borderB, fade);
        }
    }

    const float gearY = panelCenterY - gearTextHeightPx * 0.5f;
    renderer.AddText(gearPanelCenterX, gearY, gearBuf, gearTextHeightPx, cfg.normalR, cfg.normalG, cfg.normalB, fade, Renderer::HAlign::Center);

    if (cfg.speedEnabled)
    {
        const float speedY = panelCenterY - speedTextHeightPx * 0.5f;
        renderer.AddText(speedPanelCenterX, speedY, speedBuf, speedTextHeightPx, cfg.speedR, cfg.speedG, cfg.speedB, fade, Renderer::HAlign::Center);

    }

    } // !hideRowForPitBar

    // Warning lines above the dashboard: GearDisplay::DrawAlerts, called on
    // its own so they show with this panel hidden (review F47).

    // RETIRED, never drawn (see pitSquare above).
    // Pit limiter engaged: one red-orange bar laid across the whole
    // ABS/TC + gear + speed row (in the line of sight, unlike a side box),
    // reading "PIT LIMITER" and speed minus the pit-lane limit. Flashes once
    // more than half a km/h over the limit.
    const bool pitBarPlaceholder = false;   // bar retired, see pitSquare
    if (pitSquare || pitBarPlaceholder)
    {
        PitLimiterConfig& pl = g_pitLimiterConfig;
        const double limitKmh = (state.learnedPitLimitKmh > 0.0) ? state.learnedPitLimitKmh : pl.speedLimitKmh;
        const double speedKmhNow = state.speedMs * 3.6;
        const double unitDiv = cfg.speedUnitsKmh ? 1.0 : 1.60934;
        char barBuf[40];
        // Gear and speed rather than speed-over-limit: the bar covers the
        // gear/speed row, so it carries them itself.
        (void)limitKmh;
        sprintf_s(barBuf, "PIT   %s   %.0f", gearBuf, speedKmhNow / unitDiv);

        const float left = cfg.absTcBoxEnabled ? (absTcCenterX - absTcPanelW * 0.5f)
                                               : (gearPanelCenterX - gearPanelW * 0.5f);
        const float right = cfg.speedEnabled ? (speedPanelCenterX + speedPanelW * 0.5f)
                                             : (gearPanelCenterX + gearPanelW * 0.5f);
        // Default size is the dashboard row; BarScale grows/shrinks it, and
        // BarX/YFraction move it (-1 = auto, over the row, resolved to real
        // fractions the first time so a drag starts from where it is).
        if (pl.barXFraction < 0.0f || pl.barYFraction < 0.0f)
        {
            pl.barXFraction = ((left + right) * 0.5f) / screenWidth;
            pl.barYFraction = panelCenterY / screenHeight;
        }
        const float bs = (pl.barScale > 0.05f) ? pl.barScale : 0.05f;
        const float barHalfW = (right - left) * 0.5f * bs;
        const float barHalfH = panelH * 0.5f * bs;
        const float cx = screenWidth * pl.barXFraction;
        const float cy = screenHeight * pl.barYFraction;
        Layout::Register("Pit limiter bar", "PitLimiter", "BarXFraction", "BarYFraction",
                         &g_pitLimiterConfig.barXFraction, &g_pitLimiterConfig.barYFraction,
                         cx, cy, barHalfW, barHalfH, &g_pitLimiterConfig.barScale, "BarScale");
        float textH = barHalfH;
        const float avail = barHalfW * 2.0f - bgPaddingPx * 2.0f * bs;
        const float w = renderer.MeasureText(barBuf, textH);
        if (w > avail && w > 0.0f) textH *= avail / w;
        const bool over = pitSquare && speedKmhNow > limitKmh + 0.5;
        const float a = (over && !blinkOn) ? 0.4f * fade : fade;
        renderer.AddFilledRoundedRect(cx, cy, barHalfW, barHalfH,
                                      bgCornerRadiusPx, 0.0f, 1.0f, 0.32f, 0.05f, pitBarPlaceholder ? 0.5f * fade : a);
        renderer.AddText(cx, cy - textH * 0.5f, barBuf, textH,
                         1.0f, 1.0f, 1.0f, fade, Renderer::HAlign::Center);
    }

    // Pit limiter: only drawn while actually engaged. Flush against the
    // right edge of the speed panel (or the gear panel, if speed is
    // disabled) using the same gap convention as between gear and speed, and
    // the same row height, so it reads as part of one continuous dashboard
    // rather than a separately floating box.
    if (plCfg.enabled && state.speedLimiterOn)
    {
        const char* pitText = "PIT";

        // Green at/under the pit-lane limit, fading through orange toward
        // red as you get further over it, blinking once you're WAY over
        // (past OverLimitFarKmh) rather than just past it -- a small,
        // momentary excess barely tints the box, while a serious overspeed
        // is unmistakable. The SDK doesn't expose the actual numeric limit,
        // but prefers the value LEARNED from the limiter's own cap (see
        // GearDisplayStore) once available -- persisted across sessions, and
        // only falls back to the configured default before one's been
        // learned or loaded for this car+track.
        // The set per-track limit first, as in the ABS/TC box (review F301).
        const double effectiveLimitKmh = pitLimitKmh > 0.0 ? pitLimitKmh : plCfg.speedLimitKmh;
        const double speedKmh = state.speedMs * 3.6;
        const double overKmh = speedKmh - effectiveLimitKmh;

        float pitFillR = plCfg.fillR, pitFillG = plCfg.fillG, pitFillB = plCfg.fillB; // green
        if (overKmh > 0.0)
        {
            const double farSpan = (plCfg.overLimitFarKmh > 0.1) ? plCfg.overLimitFarKmh : 0.1;
            const double severity = (overKmh < farSpan) ? (overKmh / farSpan) : 1.0; // 0..1
            if (severity <= 0.5)
            {
                const float t = static_cast<float>(severity / 0.5);
                pitFillR = plCfg.fillR + (plCfg.midR - plCfg.fillR) * t;
                pitFillG = plCfg.fillG + (plCfg.midG - plCfg.fillG) * t;
                pitFillB = plCfg.fillB + (plCfg.midB - plCfg.fillB) * t;
            }
            else
            {
                const float t = static_cast<float>((severity - 0.5) / 0.5);
                pitFillR = plCfg.midR + (plCfg.overLimitR - plCfg.midR) * t;
                pitFillG = plCfg.midG + (plCfg.overLimitG - plCfg.midG) * t;
                pitFillB = plCfg.midB + (plCfg.overLimitB - plCfg.midB) * t;
            }

            if (overKmh >= farSpan)
            {
                const float pitPhase = TickBlink(plCfg.overLimitFlashPeriodSeconds);
                if (pitPhase >= 0.5f) { pitFillR *= 0.3f; pitFillG *= 0.3f; pitFillB *= 0.3f; }
            }
        }

        // Limit and delta (current - limit; positive = still over, negative
        // = under), in the same units as the main speed readout.
        const double unitDiv = cfg.speedUnitsKmh ? 1.0 : 1.60934;
        const double limitDisplay = effectiveLimitKmh / unitDiv;
        const double speedDisplay = speedKmh / unitDiv;
        const double delta = speedDisplay - limitDisplay;

        char limitBuf[24];
        sprintf_s(limitBuf, "Limit %.0f", limitDisplay);
        char deltaBuf[24];
        sprintf_s(deltaBuf, "%+.1f", delta);

        const float pitTextW = renderer.MeasureText(pitText, plTextHeightPx);
        float contentW = pitTextW;
        float contentH = plTextHeightPx;
        const float lineGap = plInfoTextHeightPx * 0.3f;
        if (plCfg.showLimitAndDelta)
        {
            const float limitTextW = renderer.MeasureText(limitBuf, plInfoTextHeightPx);
            const float deltaTextW = renderer.MeasureText(deltaBuf, plDeltaTextHeightPx);
            if (limitTextW > contentW) contentW = limitTextW;
            if (deltaTextW > contentW) contentW = deltaTextW;
            contentH += lineGap + plInfoTextHeightPx + lineGap + plDeltaTextHeightPx;
        }

        const float pitHalfW = contentW * 0.5f + plPaddingPx;
        // Never shrinks below the dashboard row height, so a PIT box with no
        // extra info still lines up with gear/speed -- only grows taller
        // when the limit/delta lines don't fit within that height.
        float pitHalfH = contentH * 0.5f + plPaddingPx;
        if (pitHalfH < panelH * 0.5f) pitHalfH = panelH * 0.5f;

        const float dashboardRightEdge = cfg.speedEnabled ? (speedPanelCenterX + speedPanelW * 0.5f)
                                                            : (gearPanelCenterX + gearPanelW * 0.5f);
        const float pitCenterX = dashboardRightEdge + gapPx + pitHalfW;
        const float pitCenterY = panelCenterY + screenHeight * plCfg.offsetYFraction;

        renderer.AddFilledRoundedRect(pitCenterX, pitCenterY, pitHalfW, pitHalfH, bgCornerRadiusPx, 0.0f,
                                      pitFillR, pitFillG, pitFillB, fade);

        float lineY = pitCenterY - contentH * 0.5f;
        renderer.AddText(pitCenterX, lineY, pitText, plTextHeightPx,
                         plCfg.textR, plCfg.textG, plCfg.textB, fade, Renderer::HAlign::Center);
        if (plCfg.showLimitAndDelta)
        {
            lineY += plTextHeightPx + lineGap;
            renderer.AddText(pitCenterX, lineY, limitBuf, plInfoTextHeightPx,
                             plCfg.textR, plCfg.textG, plCfg.textB, fade, Renderer::HAlign::Center);
            lineY += plInfoTextHeightPx + lineGap;
            // Plain white, deliberately large -- the box's own fill colour
            // already carries the over/under-limit signal (red/green), so
            // coloring the delta the same way just makes it disappear into
            // the box whenever it matches (e.g. green text on a green box).
            renderer.AddText(pitCenterX, lineY, deltaBuf, plDeltaTextHeightPx,
                             plCfg.textR, plCfg.textG, plCfg.textB, fade, Renderer::HAlign::Center);
        }
    }

    return true;
}

// The tyre lockup and shift stats boxes. Each has its own switch, place and
// size, so they are drawn on their own and show with the Gear panel hidden.
bool GearDisplay::DrawExtras(Renderer& renderer, int screenWidth, int screenHeight)
{
    const GearDisplayConfig& cfg = g_gearDisplayConfig;
    const bool showLockup = cfg.tyreLockupBoxEnabled && Shortcuts::Visible(Shortcuts::TyreLockup);
    const bool showStats = cfg.showShiftStats && Shortcuts::Visible(Shortcuts::ShiftStats);
    if (!showLockup && !showStats)
        return false;

    // The lockup peaks, every frame: a rebuild only comes at 25 Hz.
    static double s_wheelPeak[4] = { 0.0, 0.0, 0.0, 0.0 };
    if (showLockup)
    {
        const PedalTraceStore::SlipState slip = g_pedalTrace.ReadSlip();
        static bool s_wasBraking = false;

        const bool isBraking = slip.valid && slip.brakeInput > 0.05;
        if (isBraking && !s_wasBraking)
        {
            for (int w = 0; w < 4; ++w) s_wheelPeak[w] = 0.0;
        }
        s_wasBraking = isBraking;

        if (slip.valid)
        {
            for (int w = 0; w < 4; ++w)
            {
                if (slip.perWheelLock[w] > s_wheelPeak[w]) s_wheelPeak[w] = slip.perWheelLock[w];
            }
        }
    }

    static RenderThrottle s_throttle(0.04);
    if (!Layout::Active() && s_throttle.TryReplay(renderer))
        return true;
    RenderThrottle::Capture throttleCapture(s_throttle, renderer);

    struct TextBgGuard
    {
        Renderer& r; bool prev;
        explicit TextBgGuard(Renderer& rr) : r(rr), prev(rr.TextBackgroundEnabled()) { r.SetTextBackground(false); }
        ~TextBgGuard() { r.SetTextBackground(prev); }
    } textBgGuard(renderer);

    const GearDisplayStore::State state = g_gearDisplay.Read();
    if (!state.valid)
        return false;
    const float fade = IdleFade(cfg.idleFadeSeconds);
    if (fade <= 0.004f)
        return false; // fully faded -- nothing to draw

    const float uiScale = static_cast<float>(screenHeight) / 2160.0f * cfg.scale;
    const float gearTextHeightPx = cfg.gearTextHeightPx * uiScale;
    const float bgPaddingPx = cfg.bgPaddingPx * uiScale;
    const float bgCornerRadiusPx = cfg.bgCornerRadiusPx * uiScale;
    // The gear row, as in Draw(): only to place a box that has never been placed.
    const float speedTextHeightPx = cfg.speedTextHeightPx * uiScale;
    const float panelCenterX = screenWidth * cfg.centerXFraction;
    const float panelCenterY = screenHeight * cfg.centerYFraction;
    const float panelH = ((cfg.speedEnabled && speedTextHeightPx > gearTextHeightPx) ? speedTextHeightPx : gearTextHeightPx)
                       + bgPaddingPx * 2.0f;

    // --- Tyre lockup box, 2x2 grid immediately RIGHT of the speed panel ---
    //
    // Always drawn (all 4 cells, even at zero slip) so it reads as a fixed
    // instrument rather than something that only appears when things go
    // wrong. Each cell's colour intensity and its printed percentage are
    // the PEAK slip magnitude reached since the brake was last pressed --
    // held indefinitely once off the brake, so a lockup on corner entry is
    // still readable deep into the next straight, not just for a few
    // seconds. A fresh brake application resets that corner's peak and
    // starts tracking the new braking zone. Gated by its own shortcut
    // (Ctrl+Shift+L by default) as well as the INI enable, so it can be
    // turned off entirely like every other panel.
    if (showLockup)
    {
        const float lockupGapPx = cfg.absTcBoxGapPx * uiScale;
        const float lockupUiScale = uiScale * cfg.tyreLockupScale;
        // Each cell is half the gear digit's height, matching the ABS/TC
        // box's "not as loud as the gear number" sizing convention.
        const float cellH = gearTextHeightPx * 0.5f * cfg.tyreLockupScale;
        const float cellW = cellH * 1.3f;
        const float cellGapPx = 3.0f * lockupUiScale;
        const float boxW = cellW * 2.0f + cellGapPx;
        const float boxH = cellH * 2.0f + cellGapPx;

        // Sentinel auto-anchor: resolves to just right of the speed panel
        // the first time this draws, then independently draggable/
        // resizable from there.
        if (cfg.tyreLockupPosXFraction < 0.0f || cfg.tyreLockupPosYFraction < 0.0f)
        {
            const float gearPanelW = (std::max)({ renderer.MeasureText("8", gearTextHeightPx), renderer.MeasureText("N", gearTextHeightPx),
                                                  renderer.MeasureText("R", gearTextHeightPx) }) + bgPaddingPx * 2.0f;
            const float speedPanelW = cfg.speedEnabled ? (renderer.MeasureText("000", speedTextHeightPx) + bgPaddingPx * 2.0f) : 0.0f;
            const float initCenterX = panelCenterX + gearPanelW * 0.5f + cfg.gapPx * uiScale + speedPanelW
                                    + lockupGapPx + boxW * 0.5f;
            g_gearDisplayConfig.tyreLockupPosXFraction = initCenterX / screenWidth;
            g_gearDisplayConfig.tyreLockupPosYFraction = panelCenterY / screenHeight;
        }
        const float boxCenterX = screenWidth * cfg.tyreLockupPosXFraction;
        const float boxCenterY = screenHeight * cfg.tyreLockupPosYFraction;

        Layout::Register("Tyre lockup", "GearDisplay", "TyreLockupPosXFraction", "TyreLockupPosYFraction",
                         &g_gearDisplayConfig.tyreLockupPosXFraction, &g_gearDisplayConfig.tyreLockupPosYFraction,
                         boxCenterX, boxCenterY, boxW * 0.5f, boxH * 0.5f,
                         &g_gearDisplayConfig.tyreLockupScale, "TyreLockupScale");

        // FL top-left, FR top-right, RL bottom-left, RR bottom-right --
        // same physical-layout convention as FuelTyrePanel's tyre grid.
        const float cellCenters[4][2] = {
            { boxCenterX - cellW * 0.5f - cellGapPx * 0.5f, boxCenterY - cellH * 0.5f - cellGapPx * 0.5f }, // FL
            { boxCenterX + cellW * 0.5f + cellGapPx * 0.5f, boxCenterY - cellH * 0.5f - cellGapPx * 0.5f }, // FR
            { boxCenterX - cellW * 0.5f - cellGapPx * 0.5f, boxCenterY + cellH * 0.5f + cellGapPx * 0.5f }, // RL
            { boxCenterX + cellW * 0.5f + cellGapPx * 0.5f, boxCenterY + cellH * 0.5f + cellGapPx * 0.5f }, // RR
        };

        const float numTextHeightPx = cellH * 0.5f;

        for (int w = 0; w < 4; ++w)
        {
            // From the lock threshold, not from zero (review F44): normal
            // peak-grip slip (~0.1) is not a lock and no longer lights a cell.
            const double range = cfg.tyreLockupFullScale;
            float intensity = (range > 0.0001)
                ? static_cast<float>((s_wheelPeak[w] - cfg.lockSlipThreshold) / range) : 0.0f;
            if (intensity > 1.0f) intensity = 1.0f;
            if (intensity < 0.0f) intensity = 0.0f;

            // Faint fixed outline so the box's position and shape read
            // clearly even at zero slip.
            renderer.AddFilledRoundedRect(cellCenters[w][0], cellCenters[w][1], cellW * 0.5f, cellH * 0.5f,
                                          bgCornerRadiusPx * 0.5f, 0.0f, 0.12f, 0.12f, 0.12f, 0.55f * fade);
            if (intensity > 0.001f)
            {
                renderer.AddFilledRoundedRect(cellCenters[w][0], cellCenters[w][1], cellW * 0.5f, cellH * 0.5f,
                                              bgCornerRadiusPx * 0.5f, 0.0f,
                                              cfg.tyreLockupR, cfg.tyreLockupG, cfg.tyreLockupB,
                                              intensity * fade);
            }

            char pctBuf[8];
            sprintf_s(pctBuf, "%.0f%%", s_wheelPeak[w] * 100.0);
            renderer.AddText(cellCenters[w][0], cellCenters[w][1] - numTextHeightPx * 0.5f, pctBuf, numTextHeightPx,
                             1.0f, 1.0f, 1.0f, fade, Renderer::HAlign::Center);
        }
    }

    // Rolling "how am I actually shifting" readout, below the whole
    // dashboard -- needs at least one observed upshift to show anything.
    // Gated by its own shortcut (Ctrl+Shift+V by default) as well as the INI
    // enable, same convention as the tyre lockup box.
    // Forced visible (with a placeholder) in layout mode too -- otherwise a
    // box that needs an observed upshift to show anything could never be
    // seen, let alone positioned, before you had actually driven this
    // session.
    if (showStats
        && (state.shiftSampleCount > 0 || Layout::Preview()))
    {
        // Car-wide average and 1st percentile, plus -- once the gear
        // currently engaged has shifts of its own on record -- that gear's
        // own average (what you did, not what the cue aims at: that is the
        // target you set plus the learned timing).
        // The gear part is always there, so the line does not change length
        // (and the box size) at every gear change: in neutral -- which every
        // shift passes through -- it keeps the last gear's figure, and a
        // gear with no shifts on record yet shows "--".
        char statsBuf[128];
        static char s_gearPart[32] = "";
        // Width only ever grows (reset when the box is resized), so it does
        // not twitch as the numbers change; the text is left-aligned in it.
        static float s_statsW = 0.0f, s_statsPx = 0.0f;
        // Stats reset (new car): drop the old gear figure and the old width
        // too (review F355/F357).
        static int s_lastSampleCount = 0;
        if (state.shiftSampleCount < s_lastSampleCount) { s_gearPart[0] = '\0'; s_statsW = 0.0f; }
        s_lastSampleCount = state.shiftSampleCount;
        if (state.gear >= 1 && state.gear < GearDisplayStore::State::kMaxGears)
        {
            if (state.shiftSampleCountByGear[state.gear] > 0)
                sprintf_s(s_gearPart, " | G%d %.1f%%", state.gear, state.shiftAvgPercentByGear[state.gear]);
            else
                sprintf_s(s_gearPart, " | G%d --", state.gear);
        }
        if (state.shiftSampleCount == 0)
        {
            strcpy_s(statsBuf, "Shift Avg -- | 1% --");
        }
        else
        {
            sprintf_s(statsBuf, "Target %.0f%% | Avg %.1f%% | 1%% %.1f%%%s",
                      (state.shiftTargetFraction > 0.0 ? state.shiftTargetFraction : cfg.revLimiterRpmFraction) * 100.0,
                      state.shiftAvgPercent, state.shiftP1Percent, s_gearPart);
        }
        // Reaction time is what actually sets the cue's lead -- shown
        // alongside the RPM stats once at least one has been measured, as
        // "avg | last".
        if (state.shiftReactionSampleCount > 0)
        {
            char reactBuf[48];
            sprintf_s(reactBuf, " | React %.0fms | %.0fms",
                      state.shiftReactionAvgSeconds * 1000.0, state.shiftReactionLatestSeconds * 1000.0);
            strcat_s(statsBuf, reactBuf);
        }

        // Own independent scale/position -- resolved from the sentinel (-1,
        // -1) into an absolute fraction just below the gear panel the first
        // time this draws, then draggable/resizable on its own from there,
        // same convention as the shortcut list's own auto-anchor sentinel.
        if (cfg.shiftStatsPosXFraction < 0.0f || cfg.shiftStatsPosYFraction < 0.0f)
        {
            g_gearDisplayConfig.shiftStatsPosXFraction = panelCenterX / screenWidth;
            g_gearDisplayConfig.shiftStatsPosYFraction =
                (panelCenterY + panelH * 0.5f + cfg.shiftStatsGapPx * uiScale) / screenHeight;
        }
        const float shiftStatsUiScale = static_cast<float>(screenHeight) / 2160.0f * cfg.shiftStatsScale;
        const float shiftStatsTextHeightPxScaled = cfg.shiftStatsTextHeightPx * shiftStatsUiScale;
        const float shiftStatsBgPaddingPxScaled = cfg.shiftStatsBgPaddingPx * shiftStatsUiScale;
        const float shiftStatsBgCornerRadiusPxScaled = cfg.shiftStatsBgCornerRadiusPx * shiftStatsUiScale;
        const float statsX = screenWidth * cfg.shiftStatsPosXFraction;
        const float statsY = screenHeight * cfg.shiftStatsPosYFraction;
        // Registered at its biggest size (user, 2026-12-01): the width is a
        // worst-case template measured once per text size, not the live text,
        // so the placed box never grows; the text stays left-aligned in it.
        if (s_statsPx != shiftStatsTextHeightPxScaled || s_statsW <= 0.0f)
        {
            s_statsPx = shiftStatsTextHeightPxScaled;
            s_statsW = renderer.MeasureText("Target 888% | Avg 888.8% | 1% 888.8% | G88 888.8% | React 888ms | 888ms",
                                            shiftStatsTextHeightPxScaled);
        }
        const float statsHalfW = s_statsW * 0.5f + shiftStatsBgPaddingPxScaled;
        const float statsHalfH = shiftStatsTextHeightPxScaled * 0.5f + shiftStatsBgPaddingPxScaled;

        Layout::Register("Shift stats", "GearDisplay", "ShiftStatsPosXFraction", "ShiftStatsPosYFraction",
                         &g_gearDisplayConfig.shiftStatsPosXFraction, &g_gearDisplayConfig.shiftStatsPosYFraction,
                         statsX, statsY, statsHalfW, statsHalfH,
                         &g_gearDisplayConfig.shiftStatsScale, "ShiftStatsScale");

        // Same dark translucent plate every other readout box uses --
        // this used to draw bare text straight over whatever's behind it.
        if (cfg.shiftStatsBgEnabled)
        {
            renderer.AddFilledRoundedRect(statsX, statsY, statsHalfW, statsHalfH,
                                          shiftStatsBgCornerRadiusPxScaled, 0.0f,
                                          cfg.shiftStatsBgR, cfg.shiftStatsBgG, cfg.shiftStatsBgB, cfg.shiftStatsBgA * fade);
        }

        renderer.AddText(statsX - s_statsW * 0.5f, statsY - shiftStatsTextHeightPxScaled * 0.5f, statsBuf,
                         shiftStatsTextHeightPxScaled,
                         cfg.shiftStatsR, cfg.shiftStatsG, cfg.shiftStatsB, fade, Renderer::HAlign::Left);
    }

    return true;
}

// Warning lines above the gear/speed boxes (TrackAlerts.h), drawn on their
// own so they still show with the Gear panel hidden or idle-faded (review
// F47). The row geometry is worked out the same way as in Draw() above, so
// the lines sit exactly where they did; keep the two in step.
// Bottom up: the pit-lane limit (over the speed box), then centred on gear +
// speed: stopped car / sector yellows, the full-course yellow stage (amber),
// blue flag (blue), penalty (red).
bool GearDisplay::DrawAlerts(Renderer& renderer, int screenWidth, int screenHeight)
{
    const GearDisplayConfig& cfg = g_gearDisplayConfig;
    const TrackAlertConfig& ta = g_trackAlertConfig;
    if (!ta.enabled)
        return false;
    const TrackAlertStore::State al = g_trackAlerts.Read();
    if (!al.valid)
        return false;
    // 10 Hz rebuild, replayed in between (2026-11-24 throttle pass); the
    // blink period is far longer than 0.1 s.
    static RenderThrottle s_alertThrottle(0.1);
    if (!Layout::Active() && s_alertThrottle.TryReplay(renderer))
        return true;
    RenderThrottle::Capture throttleCapture(s_alertThrottle, renderer);
    const GearDisplayStore::State state = g_gearDisplay.Read();

    struct TextBgGuard
    {
        Renderer& r; bool prev;
        explicit TextBgGuard(Renderer& rr) : r(rr), prev(rr.TextBackgroundEnabled()) { r.SetTextBackground(false); }
        ~TextBgGuard() { r.SetTextBackground(prev); }
    } textBgGuard(renderer);

    // --- Row geometry, as in Draw() ---
    char gearBuf[16];
    if (!state.valid || state.gear == 0) strcpy_s(gearBuf, "N");
    else if (state.gear < 0) strcpy_s(gearBuf, "R");
    else sprintf_s(gearBuf, "%d", (std::min)(state.gear, 99));
    const float uiScale = static_cast<float>(screenHeight) / 2160.0f * cfg.scale;
    const float gearTextHeightPx = cfg.gearTextHeightPx * uiScale;
    const float speedTextHeightPx = cfg.speedTextHeightPx * uiScale;
    const float bgPaddingPx = cfg.bgPaddingPx * uiScale;
    const float bgCornerRadiusPx = cfg.bgCornerRadiusPx * uiScale;
    const float gapPx = cfg.gapPx * uiScale;
    const float gearPanelW = (std::max)({ renderer.MeasureText(gearBuf, gearTextHeightPx), renderer.MeasureText("8", gearTextHeightPx),
                                          renderer.MeasureText("N", gearTextHeightPx), renderer.MeasureText("R", gearTextHeightPx) }) + bgPaddingPx * 2.0f;
    const float speedPanelW = cfg.speedEnabled ? (renderer.MeasureText("000", speedTextHeightPx) + bgPaddingPx * 2.0f) : 0.0f;
    const float tallestTextH = (cfg.speedEnabled && speedTextHeightPx > gearTextHeightPx) ? speedTextHeightPx : gearTextHeightPx;
    const float panelH = tallestTextH + bgPaddingPx * 2.0f;
    const float gearPanelCenterX = screenWidth * cfg.centerXFraction;
    const float panelCenterY = screenHeight * cfg.centerYFraction;
    const float speedPanelCenterX = gearPanelCenterX + gearPanelW * 0.5f + gapPx + speedPanelW * 0.5f;

    const bool blinkOn = TickBlink(cfg.blinkPeriodSeconds) < 0.5f;
    const float taTextPx = ta.textHeightPx * uiScale;
    const float taGapPx = ta.gapPx * uiScale;
    float lineBottom = panelCenterY - panelH * 0.5f - taGapPx;   // bottom edge of the next line up
    const double unitDiv = cfg.speedUnitsKmh ? 1.0 : 1.60934;
    const char* unitName = cfg.speedUnitsKmh ? "km/h" : "mph";
    auto drawLine = [&](float cx, const char* text, bool visible, float r, float g, float b)
    {
        const float w = renderer.MeasureText(text, taTextPx);
        const float cy = lineBottom - bgPaddingPx * 0.5f - taTextPx * 0.5f;
        if (visible)
        {
            if (cfg.backgroundEnabled)
                renderer.AddFilledRoundedRect(cx, cy, w * 0.5f + bgPaddingPx * 0.5f, taTextPx * 0.5f + bgPaddingPx * 0.5f,
                                              bgCornerRadiusPx, 0.0f, cfg.bgR, cfg.bgG, cfg.bgB, cfg.bgA);
            renderer.AddText(cx, cy - taTextPx * 0.5f, text, taTextPx, r, g, b, 1.0f, Renderer::HAlign::Center);
        }
        lineBottom = cy - taTextPx * 0.5f - bgPaddingPx * 0.5f - taGapPx;
    };
    const float left = gearPanelCenterX - gearPanelW * 0.5f;
    const float right = cfg.speedEnabled ? (speedPanelCenterX + speedPanelW * 0.5f) : (gearPanelCenterX + gearPanelW * 0.5f);
    const float midX = (left + right) * 0.5f;

    // Your penalties' kind and stop time, from rF2's live replay
    // (PenaltyReplay.h); none known yet (or no replay being recorded): just
    // the count.
    PenaltyReplay::Penalty pens[4];
    const int knownPens = al.penalties > 0 && cfg.showPenaltyKind ? PenaltyReplay::Penalties(pens, 4) : 0;
    auto penaltyText = [&](const PenaltyReplay::Penalty& p, char* out, size_t n)
    {
        if (p.driveThrough) strcpy_s(out, n, "DRIVE-THROUGH");
        else if (p.seconds > 0) sprintf_s(out, n, "STOP/GO %d s", p.seconds);
        else strcpy_s(out, n, "STOP/GO");
    };

    // The PIT box takes over once the limiter is on.
    if (ta.showPitLimitReminder && al.pitRequested && !state.speedLimiterOn)
    {
        char pitBuf[96];
        const double trackPitKmh = TrackAiw::PitLimitKmh();
        if (state.pitLaneLimitKmh > 0.0)
            sprintf_s(pitBuf, "PIT LIMIT %.0f %s", state.pitLaneLimitKmh / unitDiv, unitName);
        else if (trackPitKmh > 0.0)
            sprintf_s(pitBuf, "PIT LIMIT %.0f %s", trackPitKmh / unitDiv, unitName);
        else if (state.learnedPitLimitKmh > 0.0)
            sprintf_s(pitBuf, "PIT LIMIT ~%.0f %s", state.learnedPitLimitKmh / unitDiv, unitName);
        else
            strcpy_s(pitBuf, "PIT LIMIT");
        // Coming in with a penalty to serve: which one this stop serves.
        if (al.penalties > 0)
        {
            char kind[32] = "PENALTY";
            if (knownPens > 0) penaltyText(pens[0], kind, sizeof(kind));
            char tail[48];
            sprintf_s(tail, "  -  SERVE %s", kind);
            strcat_s(pitBuf, tail);
        }
        drawLine(cfg.speedEnabled ? speedPanelCenterX : gearPanelCenterX, pitBuf, true, ta.r, ta.g, ta.b);
    }

    {
        char alertBuf[128] = "";
        if (ta.showSectorYellow)
        {
            for (int i = 0; i < 3; ++i)
            {
                if (!al.sectorYellow[i]) continue;
                char part[16];   // "YELLOW S1" is 9 characters + the terminator
                sprintf_s(part, alertBuf[0] ? " S%d" : "YELLOW S%d", i + 1);
                strcat_s(alertBuf, part);
            }
        }
        if (al.haveCar)
        {
            const double d = TrackAlertStore::DistanceNow(al);
            char part[64], count[16] = "";
            if (al.carCount > 1)
                sprintf_s(count, " (%d cars)", al.carCount);
            sprintf_s(part, "%sSTOPPED %.0f m%s%s", alertBuf[0] ? "   " : "",
                      d, count, al.carOffTrack ? " OFF TRACK" : "");
            strcat_s(alertBuf, part);
        }
        if (alertBuf[0])
            drawLine(midX, alertBuf, true, ta.r, ta.g, ta.b);   // steady, no flashing (user, 2026-11-25)
    }

    // Full-course yellow, by stage (ScoringInfoV01::mYellowFlagState).
    // 1 is FCY called with the safety car not out yet; 2 is named "pits
    // closed" in the SDK but CrewChief treats it as pits open under standard
    // rules, so it only says the safety car is out; 6 (resume) is already
    // green and TrackAlerts ends the FCY there (CrewChief review 2026-11-24).
    if (al.fullCourseYellow && al.yellowStage != 6)
    {
        const char* fcy = "FULL COURSE YELLOW";
        switch (al.yellowStage)
        {
        case 1: fcy = "FCY  PENDING"; break;
        case 2: fcy = "FCY  SC OUT"; break;
        case 3: fcy = "FCY  PITS OPEN (LEAD LAP)"; break;
        case 4: fcy = "FCY  PITS OPEN"; break;
        case 5: fcy = "FCY  LAST LAP"; break;
        case 7: fcy = "RACE HALTED"; break;
        default: break;
        }
        drawLine(midX, fcy, true, 1.0f, 0.6f, 0.0f);
    }

    if (al.blueFlag)
        drawLine(midX, "BLUE FLAG", true, 0.25f, 0.55f, 1.0f);

    // Penalty (user, 2026-11-24: the full line sat in the view for laps):
    // the PENALTY line shows for 8 s when the count first appears or rises
    // (it was 5 s until the kind and reason were added to the line),
    // then shrinks to a small red "P" / "P2" tag on the gear box's top-right
    // corner until it is served. Render thread only, so plain statics.
    {
        static int s_lastPenalties = 0, s_lastKnown = 0;
        static ULONGLONG s_penaltyShownMs = 0;
        const ULONGLONG nowMs = GetTickCount64();
        // Shown again when the kind becomes known (the replay record comes a
        // second or few after the count).
        if (al.penalties > s_lastPenalties || knownPens > s_lastKnown)
            s_penaltyShownMs = nowMs;
        s_lastPenalties = al.penalties;
        s_lastKnown = knownPens;
        if (al.penalties > 0)
        {
            // rF2 gives a plugin only the count (CrewChief too reads only
            // mNumPenalties); the kind and reason come from the live replay.
            if (nowMs - s_penaltyShownMs < 8000)
            {
                char penBuf[128];
                if (al.penalties > 1)
                    sprintf_s(penBuf, "PENALTY x%d", (std::min)(al.penalties, 99));
                else
                    strcpy_s(penBuf, "PENALTY");
                if (knownPens > 0)
                {
                    // The newest one: the one just given.
                    const PenaltyReplay::Penalty& p = pens[knownPens - 1];
                    char kind[32];
                    penaltyText(p, kind, sizeof(kind));
                    char tail[96];
                    if (p.reason[0]) sprintf_s(tail, ": %s  (%s)", kind, p.reason);
                    else sprintf_s(tail, ": %s", kind);
                    strcat_s(penBuf, tail);
                }
                drawLine(midX, penBuf, true, 1.0f, 0.15f, 0.1f);
            }
            else
            {
                char tag[8];
                if (al.penalties > 1) sprintf_s(tag, "P%d", (std::min)(al.penalties, 99));
                else strcpy_s(tag, "P");
                const float tagPx = taTextPx * 0.6f;
                const float tw = renderer.MeasureText(tag, tagPx);
                const float pad = bgPaddingPx * 0.25f;
                const float tcx = gearPanelCenterX + gearPanelW * 0.5f - tw * 0.5f - pad;
                const float tcy = panelCenterY - panelH * 0.5f + tagPx * 0.5f + pad;
                renderer.AddFilledRoundedRect(tcx, tcy, tw * 0.5f + pad, tagPx * 0.5f + pad * 0.5f,
                                              bgCornerRadiusPx * 0.5f, 0.0f, 0.75f, 0.08f, 0.05f, 0.9f);
                renderer.AddText(tcx, tcy - tagPx * 0.5f, tag, tagPx, 1.0f, 1.0f, 1.0f, 1.0f, Renderer::HAlign::Center);
            }
        }
    }

    // Another car's penalty just given (user, 2026-12-12): in white, so it is
    // not taken for your own red line.
    if (ta.showOthersPenalties)
    {
        PenaltyReplay::Given given[3];
        const int n = PenaltyReplay::News(given, 3, ta.othersPenaltySeconds);
        for (int i = 0; i < n; ++i)
        {
            char kind[32], line[128];
            penaltyText(given[i].pen, kind, sizeof(kind));
            if (given[i].pen.reason[0])
                sprintf_s(line, "%s: %s  (%s)", given[i].driver, kind, given[i].pen.reason);
            else
                sprintf_s(line, "%s: %s", given[i].driver, kind);
            drawLine(midX, line, true, 0.95f, 0.95f, 0.95f);
        }
    }
    return true;
}
