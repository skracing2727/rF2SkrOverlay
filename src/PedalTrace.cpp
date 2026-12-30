// See PedalTrace.h. Update() does all the detection (telemetry thread), Draw()
// the graph (render thread, every frame).
#include "PedalTrace.h"
#include "FfbGraph.h"
#include "InternalsPlugin.hpp"
#include "Renderer.h"
#include "Config.h"
#include "Layout.h"
#include "RenderThrottle.h"
#include "Log.h"
#include <algorithm>
#include <cmath>
#include <cstring>
#include <cstdio>

PedalTraceStore g_pedalTrace;

namespace
{
    // Layout, colors, and slip thresholds now live in g_pedalConfig
    // (Config.h/.cpp), loaded from the INI next to the DLL. Sample
    // limit stays here since the history buffer's fixed size (PedalTrace.h) is
    // tied to it at compile time.

    // At most this many samples a second, matched to a 144Hz screen. At rF2's
    // usual ~100 calls a second every call becomes one sample, so the real
    // rate is measured and used for the time axis (SampleHz()). Filling up to
    // an even 144 instead would add 1 or 2 samples a call in turns, and the
    // line would scroll unevenly.
    const double kSampleIntervalSec = 1.0 / 144.0;
}

void PedalTraceStore::Init()
{
    if (m_ready)
        return;
    InitializeCriticalSection(&m_lock);
    QueryPerformanceFrequency(&m_freq);
    m_ready = true;
}

void PedalTraceStore::Update(const TelemInfoV01& info)
{
    if (!m_ready)
        return;

    LARGE_INTEGER now;
    QueryPerformanceCounter(&now);

    // Diagnostic: measure the real telemetry callback rate over the first
    // second, logged once, so the accumulation window below is based on a
    // measured fact rather than an assumption about physics rate.
    if (!m_rateLogged)
    {
        if (m_rateLogStart.QuadPart == 0)
            m_rateLogStart = now;
        ++m_rateLogCallCount;
        const double elapsed = static_cast<double>(now.QuadPart - m_rateLogStart.QuadPart) / static_cast<double>(m_freq.QuadPart);
        if (elapsed >= 1.0)
        {
            Log::Write("PedalTrace: measured telemetry callback rate = %.1f Hz (vs %.0fHz commit rate)",
                       m_rateLogCallCount / elapsed, 1.0 / kSampleIntervalSec);
            m_rateLogged = true;
        }
    }

    const double lockDeadzone = g_pedalConfig.slipDeadzone;
    const double lockFullScale = g_pedalConfig.slipFullScale;
    const double spinDeadzone = g_pedalConfig.spinDeadzone;
    const double spinFullScale = g_pedalConfig.spinFullScale;
    const double minSpeedForSlip = g_pedalConfig.minSpeedForSlipMs;
    // Driven axle: learned per car from tyre force under throttle so FWD and
    // AWD cars get spin detection too (review F68); INI/default until known.
    if (m_learnedSpinAxle < 0 && info.mUnfilteredThrottle > 0.5 && info.mUnfilteredBrake < 0.05
        && fabs(info.mLocalVel.z) > 5.0)
    {
        for (int w = 0; w < 4; ++w)
        {
            if (info.mWheel[w].mFlat || info.mWheel[w].mDetached) continue;
            const double f = fabs(info.mWheel[w].mLongitudinalForce);
            if (w < 2) m_driveForceFront += f; else m_driveForceRear += f;
        }
        // 1000 samples = about 10 s flat out, so one bump or gear change does
        // not decide it. Under 20% of the force at the front = rear drive,
        // over 80% = front drive, between = all four.
        if (++m_driveSamples >= 1000)
        {
            const double total = m_driveForceFront + m_driveForceRear;
            if (total > 1.0)
            {
                const double frontShare = m_driveForceFront / total;
                m_learnedSpinAxle = (frontShare < 0.2) ? 1 : (frontShare > 0.8) ? 2 : 0;
                Log::Write("PedalTrace: driven axle worked out as %s (front share of drive force %.2f)",
                           m_learnedSpinAxle == 1 ? "rear" : m_learnedSpinAxle == 2 ? "front" : "all",
                           frontShare);
            }
            else
            {
                m_driveForceFront = m_driveForceRear = 0.0;
                m_driveSamples = 0;
            }
        }
    }
    const int spinAxle = (m_learnedSpinAxle >= 0) ? m_learnedSpinAxle : g_pedalConfig.spinAxle;

    // Worst-wheel lockup and spin for THIS callback.
    double worstLock = 0.0;
    double worstSpin = 0.0;

    // Raw (unscaled) slip alongside, for SlipState -- see PedalTrace.h.
    double rawWorstLock = 0.0;
    double rawWorstSpin = 0.0;
    double rawFrontLockSum = 0.0;
    int rawFrontCount = 0;
    bool anyWheelMeasured = false;
    double rawLockByWheel[4] = { 0.0, 0.0, 0.0, 0.0 };
    for (int w = 0; w < 4; ++w)
    {
        const TelemWheelV01& wheel = info.mWheel[w];

        // A flat or detached wheel's rotation says nothing about grip; it
        // would hold spin/lock (and the lockup sound) on until the pits (review F69).
        if (wheel.mFlat || wheel.mDetached)
            continue;

        const double radius = static_cast<double>(wheel.mStaticUndeflectedRadius) * 0.01; // cm -> m
        if (radius <= 0.0)
            continue;

        const double ground = fabs(wheel.mLongitudinalGroundVel);
        if (ground < minSpeedForSlip)
            continue;

        const double wheelSurface = fabs(wheel.mRotation) * radius;
        const double slip = (wheelSurface - ground) / ground;

        anyWheelMeasured = true;
        {
            const bool isRearWheel = (w >= 2);
            if (slip < 0.0)
            {
                rawLockByWheel[w] = -slip;
                if (-slip > rawWorstLock) rawWorstLock = -slip;
                if (!isRearWheel) { rawFrontLockSum += -slip; ++rawFrontCount; }
            }
            else if (!isRearWheel)
            {
                // A front wheel not locking still counts toward the front
                // average -- otherwise one wheel with a trace of lock would
                // read as the whole axle being at that level.
                ++rawFrontCount;
            }
            const bool drivenWheel = (spinAxle == 0)
                                  || (spinAxle == 1 && isRearWheel)
                                  || (spinAxle == 2 && !isRearWheel);
            if (drivenWheel && slip > rawWorstSpin) rawWorstSpin = slip;
        }

        const double intensityMul = g_pedalConfig.slipIntensityMultiplier;
        if (slip < -lockDeadzone)
        {
            // Wheel turning slower than the road under it -> locking. Every
            // wheel is checked: any of them can lock under braking.
            const double span = (lockFullScale - lockDeadzone);
            if (span > 0.0)
            {
                const double mag = (-slip - lockDeadzone) / span * intensityMul;
                if (mag > worstLock) worstLock = mag;
            }
        }
        else if (slip > spinDeadzone)
        {
            // Wheel turning faster than the road -> spinning. Only the DRIVEN
            // axle can do this under power, so an undriven wheel reading
            // positive slip is measurement noise, not wheelspin. Wheel order
            // is fixed by the SDK: 0=FL, 1=FR, 2=RL, 3=RR.
            const bool isRear = (w >= 2);
            const bool driven = (spinAxle == 0) || (spinAxle == 1 && isRear) || (spinAxle == 2 && !isRear);
            const double span = (spinFullScale - spinDeadzone);
            if (driven && span > 0.0)
            {
                const double mag = (slip - spinDeadzone) / span * intensityMul;
                if (mag > worstSpin) worstSpin = mag;
            }
        }
    }
    if (worstLock > 1.0) worstLock = 1.0;
    if (worstSpin > 1.0) worstSpin = 1.0;

    // "Active" = moving OR a pedal is pressed. Requiring BOTH stationary AND
    // off-pedals to count as idle means a normal lift-and-coast mid-corner
    // (moving, no pedal input) never triggers the fade -- only a genuine stop
    // (pits, off track, back at the menu) does.
    const double kPedalDeadzone = 0.02;
    const double kStationarySpeedMs = 0.3;
    const double speed = sqrt(info.mLocalVel.x * info.mLocalVel.x +
                              info.mLocalVel.y * info.mLocalVel.y +
                              info.mLocalVel.z * info.mLocalVel.z);
    const bool moving = speed > kStationarySpeedMs;
    const bool pedalPressed = (info.mUnfilteredThrottle > kPedalDeadzone) || (info.mUnfilteredBrake > kPedalDeadzone);

    EnterCriticalSection(&m_lock);

    if (moving || pedalPressed)
        m_lastActiveTime = now;

    m_slip.valid = anyWheelMeasured;
    m_slip.worstLock = rawWorstLock;
    m_slip.frontAvgLock = (rawFrontCount > 0) ? (rawFrontLockSum / rawFrontCount) : 0.0;
    m_slip.worstSpin = rawWorstSpin;
    m_slip.brakeInput = info.mUnfilteredBrake;
    for (int w = 0; w < 4; ++w) m_slip.perWheelLock[w] = rawLockByWheel[w];

    // Fold this callback into the running window. Averaged for the pedal
    // channels; peak-held for lockup/spin so a brief slip event between
    // 144Hz commits can't be missed entirely.
    m_accThrottleRaw += info.mUnfilteredThrottle;
    // No ABS/TC below ~5 km/h (reported by a tester, 2026-12-05: pink ABS marks while
    // rolling backwards in neutral at 0-1 km/h). The aids do nothing there and
    // brake pressure lagging the pedal read as ABS: draw actual = raw.
    const double kAidMinSpeedMs = 1.4;
    const bool aidsPossible = speed > kAidMinSpeedMs;
    m_accThrottleActual += aidsPossible ? info.mFilteredThrottle : info.mUnfilteredThrottle;
    m_accBrakeRaw += info.mUnfilteredBrake;
    {
        // Brake after ABS (reworked 2026-12-14 after a tester's report), from the wheel brake pressure. The pressure/pedal
        // ratio is learned per pedal level (m_presRatio) with the pedal held
        // steady; ABS shows as the pressure falling below what that pedal
        // level normally gives. While the pedal is still rising the pressure
        // lags it, which must not read as ABS, so that moment is skipped.
        //
        // It is a guess and still gives false alarms: rF2 reports no ABS at
        // all. In a simulation of cars without ABS the old single ratio was
        // wrong for 59-94% of the braking time, this one for 21-66%, at the
        // price of catching 74% of real ABS instead of 100%. The per-car
        // "AbsTrace" switch turns it off.
        // When the pedal is let go the pressure falls WITH it, faster than
        // m_brakeLag, so the pressure is compared with the lower of the two
        // (2026-12-30; before, every release was marked). Checked on the
        // user's recordings of nine cars: marks during a release went from
        // 5-25% of the braking time to 0-4%, those with the pedal held (the
        // real ABS) stayed as they were.
        const double raw = info.mUnfilteredBrake;
        double pres = 0.0;
        for (int w = 0; w < 4; ++w) pres += info.mWheel[w].mBrakePressure;
        double actual = raw;   // until something can be said about it

        double dt = info.mDeltaTime;
        if (!(dt > 0.001)) dt = 0.001;
        if (dt > 0.05) dt = 0.05;
        // 0.08 s stands for the hydraulic lag between pedal and pressure;
        // 0.05 s smooths the pressure to see whether it is rising. How the
        // two were chosen: reason not found. They are not learned per car.
        m_brakeLag += (raw - m_brakeLag) * (1.0 - exp(-dt / 0.08));
        m_presSlow += (pres - m_presSlow) * (1.0 - exp(-dt / 0.05));

        if (aidsPossible && raw > 0.05 && pres > 0.0)
        {
            const int bin = (std::min)(kPresBins - 1, static_cast<int>(raw * kPresBins));
            const double ratio = pres / raw;
            const bool steady = fabs(raw - m_brakeLag) < 0.02;
            if (steady && ratio > m_presRatio[bin])
                m_presRatio[bin] = ratio;

            // Pressure still catching up with the pedal (rising pedal, or
            // pressure still climbing) is the hydraulic lag, not ABS: ABS is
            // the pressure FALLING, or held low, while the pedal is held.
            const bool rising = raw - m_brakeLag > 0.04
                             || pres - m_presSlow > 0.01 * (std::max)(pres, 0.05);
            if (!rising)
            {
                // Ratio for this pedal level: its own band, else the nearest
                // band learned so far.
                const double level = (std::min)(raw, m_brakeLag);
                const int lagBin = (std::min)(kPresBins - 1, static_cast<int>(level * kPresBins));
                double ref = m_presRatio[lagBin];
                for (int d = 1; ref <= 0.0 && d < kPresBins; ++d)
                {
                    if (lagBin - d >= 0 && m_presRatio[lagBin - d] > 0.0) ref = m_presRatio[lagBin - d];
                    else if (lagBin + d < kPresBins && m_presRatio[lagBin + d] > 0.0) ref = m_presRatio[lagBin + d];
                }
                if (ref > 0.0 && level > 0.02)
                {
                    const double q = pres / (ref * level);
                    if (q < 1.0) actual = raw * q;
                    if (raw - actual < 0.01) actual = raw;
                    if (m_absLogCount < 6 && raw - actual > 0.15)
                    {
                        ++m_absLogCount;
                        Log::Write("PedalTrace: ABS-like drop -- pedal %.2f, pressure at %.0f%% of the usual for this pedal level (%d/6 logged)",
                                   raw, q * 100.0, m_absLogCount);
                    }
                }
            }
        }
        m_accBrakeActual += actual;
    }
    if (worstLock > m_accLockupPeak) m_accLockupPeak = worstLock;
    if (worstSpin > m_accSpinPeak) m_accSpinPeak = worstSpin;
    {
        const double ffb = g_ffbSpectrum.Latest();
        const double steer = info.mUnfilteredSteering;
        // Steering is a fraction of full lock: fast corners only need
        // 0.02-0.05, so the threshold has to sit well under that.
        if (fabs(steer) > 0.01 && fabs(ffb) > 0.05)
        {
            m_ffbSignEvidence += steer * ffb;
            // Clamped so a later car or FFB setting with the other sign can
            // overturn it within seconds, not hours (review F360).
            if (m_ffbSignEvidence > 200.0) m_ffbSignEvidence = 200.0;
            if (m_ffbSignEvidence < -200.0) m_ffbSignEvidence = -200.0;
            // Adopted only once the evidence is clear -- near zero it flips
            // sample to sample, which flipped the trace with it.
            if (fabs(m_ffbSignEvidence) > 50.0)
            {
                const float sign = (m_ffbSignEvidence > 0.0) ? -1.0f : 1.0f;
                if (!m_ffbSignLogged || sign != m_ffbSign)
                {
                    m_ffbSignLogged = true;
                    Log::Write("PedalTrace: FFB sign worked out as %s (steering x force evidence %.0f)",
                               sign > 0.0f ? "as-is" : "inverted", m_ffbSignEvidence);
                }
                m_ffbSign = sign;
            }
        }
        m_accFfb += ffb * m_ffbSign;
    }
    ++m_accCount;

    // Commit at most 144 times a second however much faster the game
    // actually calls this -- everything accumulated since the last commit
    // gets folded into one sample rather than discarded.
    bool shouldCommit = true;
    if (m_lastSample.QuadPart != 0 && m_freq.QuadPart != 0)
    {
        const double dt = static_cast<double>(now.QuadPart - m_lastSample.QuadPart) / static_cast<double>(m_freq.QuadPart);
        shouldCommit = dt >= kSampleIntervalSec;

        // The real sample rate, over 5 s of samples without a pause. Taken
        // over only when it is clearly different twice running, with the same
        // outcome: a change rescales the whole line on screen, and one
        // stutter must not do that.
        if (shouldCommit && dt < 0.1)
        {
            m_rateSeconds += dt;
            ++m_rateSamples;
            if (m_rateSeconds >= 5.0)
            {
                const float hz = static_cast<float>(m_rateSamples / m_rateSeconds);
                const float old = m_sampleHz.load(std::memory_order_relaxed);
                const bool differs = hz >= 30.0f && fabsf(hz - old) > old * 0.06f;
                const bool again = m_rateCandidate > 0.0f && fabsf(hz - m_rateCandidate) < hz * 0.03f;
                m_rateCandidate = differs ? hz : 0.0f;
                if (differs && again)
                {
                    m_rateCandidate = 0.0f;
                    m_sampleHz.store((std::min)(hz, static_cast<float>(kMaxSampleHz)), std::memory_order_relaxed);
                    Log::Write("PedalTrace: %.0f samples a second, used for the time axis (was %.0f)", hz, old);
                }
                m_rateSeconds = 0.0;
                m_rateSamples = 0;
            }
        }
    }

    if (shouldCommit && m_accCount > 0)
    {
        m_lastSample = now;

        Sample& s = m_samples[m_head];
        s.throttleRaw = static_cast<float>(m_accThrottleRaw / m_accCount);
        s.throttleActual = static_cast<float>(m_accThrottleActual / m_accCount);
        s.brakeRaw = static_cast<float>(m_accBrakeRaw / m_accCount);
        s.brakeActual = static_cast<float>(m_accBrakeActual / m_accCount);
        s.lockup = static_cast<float>(m_accLockupPeak);
        s.spin = static_cast<float>(m_accSpinPeak);
        s.ffb = static_cast<float>(m_accFfb / m_accCount);

        m_head = (m_head + 1) % kHistory;
        ++m_total;
        if (m_count < kHistory)
            ++m_count;

        m_accThrottleRaw = m_accThrottleActual = m_accBrakeRaw = m_accBrakeActual = 0.0;
        m_accLockupPeak = m_accSpinPeak = 0.0;
        m_accFfb = 0.0;
        m_accCount = 0;
    }

    LeaveCriticalSection(&m_lock);
}

int PedalTraceStore::ReadNew(Sample* ring, long long& total)
{
    if (!m_ready)
        return 0;

    EnterCriticalSection(&m_lock);

    const long long newest = m_total;
    const int count = m_count;
    // Held now: numbers newest - count .. newest - 1, the last at slot
    // m_head - 1. Anything the caller has from before that range is gone
    // from here anyway (a Clear, or more than kHistory samples since).
    const long long oldest = newest - count;
    long long from = total;
    if (from < oldest || from > newest)
        from = oldest;
    int slot = static_cast<int>((m_head - (newest - from) + kHistory * 2) % kHistory);
    int dst = static_cast<int>(from % kHistory);
    for (long long t = from; t < newest; ++t)
    {
        ring[dst] = m_samples[slot];
        if (++slot == kHistory) slot = 0;
        if (++dst == kHistory) dst = 0;
    }

    LeaveCriticalSection(&m_lock);
    total = newest;
    return count;
}

PedalTraceStore::SlipState PedalTraceStore::ReadSlip()
{
    SlipState copy;
    if (!m_ready) return copy;
    EnterCriticalSection(&m_lock);
    copy = m_slip;
    LeaveCriticalSection(&m_lock);
    return copy;
}

double PedalTraceStore::SecondsSinceActive()
{
    if (!m_ready)
        return 1e9; // never initialized -- treat as long since active

    EnterCriticalSection(&m_lock);
    const LARGE_INTEGER lastActive = m_lastActiveTime;
    LeaveCriticalSection(&m_lock);

    if (lastActive.QuadPart == 0 || m_freq.QuadPart == 0)
        return 1e9; // never been active yet

    LARGE_INTEGER now;
    QueryPerformanceCounter(&now);
    return static_cast<double>(now.QuadPart - lastActive.QuadPart) / static_cast<double>(m_freq.QuadPart);
}

void PedalTraceStore::Clear()
{
    if (!m_ready)
        return;
    EnterCriticalSection(&m_lock);
    m_head = 0;
    m_count = 0;
    // Per-car learning starts again (car may change across sessions).
    m_ffbSignEvidence = 0.0;
    for (double& ratio : m_presRatio) ratio = 0.0;
    m_brakeLag = 0.0;
    m_presSlow = 0.0;
    m_absLogCount = 0;
    m_driveForceFront = m_driveForceRear = 0.0;
    m_driveSamples = 0;
    m_learnedSpinAxle = -1;
    LeaveCriticalSection(&m_lock);
}

namespace
{
    // 0 throttle raw, 1 throttle actual, 2 brake raw, 3 brake actual.
    float ChannelValue(const PedalTraceStore::Sample& s, int channel)
    {
        switch (channel)
        {
        case 0: return s.throttleRaw;
        case 1: return s.throttleActual;
        case 2: return s.brakeRaw;
        default: return s.brakeActual;
        }
    }

    // The shaded area between a pedal line and the floor of the graph, strongest
    // at the line and fading to nothing at the floor. With 'state', the stretches
    // where ABS/TC works take (sr,sg,sb), like the line itself.
    void DrawFill(Renderer& renderer, const float* xs, const float* ys, const unsigned char* state,
                  int count, float floorY, float r, float g, float b, float a,
                  float sr, float sg, float sb)
    {
        static float xy[PedalTraceStore::kHistory * 2];
        static float rgb[PedalTraceStore::kHistory * 3];
        for (int i = 0; i < count; ++i)
        {
            const bool on = state && state[i];
            xy[i * 2] = xs[i];
            xy[i * 2 + 1] = ys[i];
            rgb[i * 3] = on ? sr : r;
            rgb[i * 3 + 1] = on ? sg : g;
            rgb[i * 3 + 2] = on ? sb : b;
        }
        renderer.AddAreaGradient(xy, count, floorY, r, g, b, a, a * 0.06f, state ? rgb : nullptr);
    }

    // ---- Continuous line ----------------------------------------------------
    // Draws the kept points as one ribbon (Renderer::AddPolylineSmooth: shared
    // mitred corners, feathered edges), so there are no bumps at the joints.
    // state: per point, ABS/TC working -- drawn in (sr,sg,sb). onlyState: draw
    // only the stretches where it is (the after-ABS/TC line).
    void DrawCurve(Renderer& renderer, const float* xs, const float* ys, const unsigned char* state,
                   int count, float thickness, float r, float g, float b, float a,
                   float sr, float sg, float sb, bool onlyState)
    {
        static float xy[PedalTraceStore::kHistory * 2];
        static float rgb[PedalTraceStore::kHistory * 3];
        int n = 0;
        for (int i = 0; i < count; ++i)
        {
            if (onlyState)
            {
                const bool wanted = state[i] || (i > 0 && state[i - 1]) || (i + 1 < count && state[i + 1]);
                if (!wanted)
                {
                    renderer.AddPolylineSmooth(xy, n, false, thickness, r, g, b, a);
                    n = 0;
                    continue;
                }
            }
            const bool on = state && state[i];
            // A point in the middle of a flat run adds nothing but vertices.
            if (n > 0 && i + 1 < count && ys[i] == xy[n * 2 - 1] && ys[i + 1] == ys[i]
                && (!state || (state[i - 1] == state[i] && state[i + 1] == state[i])))
                continue;
            xy[n * 2] = xs[i];
            xy[n * 2 + 1] = ys[i];
            rgb[n * 3] = on ? sr : r;
            rgb[n * 3 + 1] = on ? sg : g;
            rgb[n * 3 + 2] = on ? sb : b;
            ++n;
        }
        renderer.AddPolylineSmooth(xy, n, false, thickness, r, g, b, a,
                                   (state && !onlyState) ? rgb : nullptr);
    }
}

bool PedalTrace::Draw(Renderer& renderer, int screenWidth, int screenHeight)
{
    if (!g_pedalConfig.enabled)
        return false;

    // Not throttled (RenderThrottle) like the FFB graph: a scrolling trace
    // replayed between rebuilds moves in uneven steps at 144 fps, which read
    // as the lines jumping and flickering (tried in 26.11.22.5/.6).

    // The render thread's own copy of the history, kept between frames so
    // each frame copies under the telemetry lock only what is new (it used to
    // copy all of it every frame). Sample number n is at ring[n % kHistory].
    static PedalTraceStore::Sample ring[PedalTraceStore::kHistory];
    static long long s_total = 0;
    int rawCount = g_pedalTrace.ReadNew(ring, s_total);
    const long long total = s_total;
    if (rawCount < 2)
        return false;

    const PedalConfig& cfg = g_pedalConfig;

    // Only the newest WindowSeconds are drawn (user, 2026-12-03), 3..20 s.
    {
        float win = cfg.windowSeconds;
        if (win < 3.0f) win = 3.0f;
        if (win > 20.0f) win = 20.0f;
        const int want = static_cast<int>(win * g_pedalTrace.SampleHz() + 0.5f);
        if (rawCount > want) rawCount = want;
    }

    // Slip bars only: thinned to about one bar per PointSpacingPixels of plot
    // width. Buckets are fixed to ABSOLUTE sample numbers so a bar keeps its
    // shape as it scrolls left; each takes the bucket's peak so a brief slip
    // still shows. (The pedal lines below use every sample.)
    static PedalTraceStore::Sample samples[PedalTraceStore::kHistory];
    static int rawIdx[PedalTraceStore::kHistory];
    int count = 0;
    int stride = 1;
    {
        const float plotW = screenWidth * cfg.widthFraction * cfg.scale;
        const float spacing = cfg.pointSpacingPx > 0.5f ? cfg.pointSpacingPx : 0.5f;
        const int maxPoints = (std::max)(2, static_cast<int>(plotW / spacing) + 1);
        const int windowSamples = (std::max)(2, static_cast<int>((cfg.windowSeconds < 3.0f ? 3.0f : cfg.windowSeconds > 20.0f ? 20.0f : cfg.windowSeconds) * g_pedalTrace.SampleHz() + 0.5f));
        stride = (std::max)(1, (windowSamples + maxPoints - 1) / maxPoints);
        // Raw sample i (0 = oldest held) is absolute number first + i, at
        // ring[ri]; 'phase' is (first + i + 1) % stride, kept by counting
        // rather than dividing for every sample.
        const long long first = total - rawCount;
        int ri = static_cast<int>(first % PedalTraceStore::kHistory);
        int phase = static_cast<int>((first + 1) % stride);
        PedalTraceStore::Sample acc = ring[ri];
        for (int i = 0; i < rawCount; ++i)
        {
            const PedalTraceStore::Sample& s = ring[ri];
            const int next = (ri + 1 == PedalTraceStore::kHistory) ? 0 : ri + 1;
            const bool bucketEnd = phase == 0 || i == rawCount - 1;
            phase = (phase + 1 == stride) ? 0 : phase + 1;
            ri = next;
            if (s.lockup > acc.lockup) acc.lockup = s.lockup;
            if (s.spin > acc.spin) acc.spin = s.spin;
            if (!bucketEnd) continue;
            PedalTraceStore::Sample out = s;
            out.lockup = acc.lockup;
            out.spin = acc.spin;
            samples[count] = out;
            rawIdx[count] = i;
            ++count;
            if (i + 1 < rawCount) acc = ring[next];
        }
        if (count < 2)
            return false;
    }

    // Idle fade: render-thread-local state, advanced by real wall-clock time so
    // it keeps fading even if Update() stops being called entirely (menu).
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
        if (frameDt < 0.0 || frameDt > 1.0) frameDt = 0.0; // sanity clamp (pause, first call)
    }
    s_lastDrawTime = now;

    // "Currently active" = the most recent sample was moving or on the pedals.
    // A couple of sample-intervals' worth of tolerance avoids flicker between
    // the ~144Hz sample ticks.
    const bool currentlyActive = g_pedalTrace.SecondsSinceActive() < 0.05;
    // A panel you cannot see is a panel you cannot grab, so the idle fade is
    // held off entirely while layout mode is on -- and SNAPPED rather than
    // eased, so it is ready the instant the mode is entered instead of a
    // second later.
    const bool suppressFade = Layout::SuppressFade();
    const float target = (currentlyActive || suppressFade || !cfg.idleFadeEnabled) ? 1.0f : 0.0f;
    if (suppressFade)
        s_displayAlpha = 1.0f;
    const float fadeSeconds = (cfg.idleFadeSeconds > 0.01f) ? cfg.idleFadeSeconds : 0.01f;
    const float step = static_cast<float>(frameDt) / fadeSeconds;

    if (s_displayAlpha < target)
        s_displayAlpha = (s_displayAlpha + step < target) ? s_displayAlpha + step : target;
    else if (s_displayAlpha > target)
        s_displayAlpha = (s_displayAlpha - step > target) ? s_displayAlpha - step : target;

    if (s_displayAlpha <= 0.004f && !suppressFade)
        return false; // fully faded -- nothing to draw

    // cfg.scale is the layout-mode corner-handle multiplier. Folding it
    // in HERE rather than applying it to the drawn box means every pixel
    // value downstream -- text height, padding, gaps, corner radii --
    // scales with it in exact proportion, because they all already
    // derive from this one value.
    const float uiScale = static_cast<float>(screenHeight) / 2160.0f * cfg.scale;
    const float bgCornerRadiusPx = cfg.bgCornerRadiusPx * uiScale;
    const float borderThicknessPx = cfg.borderThicknessPx * uiScale;

    // Whole pixels, so the line's pixel columns sit on the screen's grid.
    const float w = floorf(screenWidth * cfg.widthFraction * cfg.scale + 0.5f);
    const float h = screenHeight * cfg.heightFraction * cfg.scale;
    const float centerX = screenWidth * cfg.centerXFraction;
    const float centerY = screenHeight * cfg.centerYFraction;
    const float x0 = floorf(centerX - w * 0.5f + 0.5f);
    const float y0 = centerY - h * 0.5f;
    const float y1 = centerY + h * 0.5f;

    // Reserve thin strips at the top for the lockup / spin indicators.
    const float stripH = h * 0.11f;
    const float plotTop = y0 + stripH * 2.0f;
    const float plotH = (y1 - plotTop) * 0.94f;
    const float yBottom = y1 - (y1 - plotTop) * 0.03f;

    // Background: spans exactly the 0-100% pedal plot area (yBottom = 0%,
    // plotTop = 100%), not the strips above it, so the gray directly represents
    // the pedal-press scale rather than an arbitrary panel height.
    const float bgCenterX = x0 + w * 0.5f;
    const float bgCenterY = (plotTop + yBottom) * 0.5f;
    const float bgHalfW = w * 0.5f;
    const float bgHalfH = (yBottom - plotTop) * 0.5f;
    // LineThickness and ValueTextSize are pixels on a 1440-line screen, scaled
    // with the screen like the rest of the panel.
    const float pxScale = static_cast<float>(screenHeight) / 1440.0f * cfg.scale;
    // Room for the pedal % beside the graph: left of it, or right where the
    // screen's left edge leaves none.
    const float valueH = cfg.valueTextSize > 0.0f ? floorf(cfg.valueTextSize * pxScale + 0.5f) : 0.0f;
    const float valueW = valueH > 0.0f ? renderer.MeasureText("100%", valueH) + valueH * 0.3f : 0.0f;
    const bool valueLeft = floorf(x0 - valueW) >= 0.0f;
    // Registered with the FULL panel box (strips and % included), not the
    // plot-only background above -- they are part of what you are dragging,
    // and nothing else should be placed over them.
    Layout::Register("Pedal trace", "PedalTrace", "CenterXFraction", "CenterYFraction",
                     &g_pedalConfig.centerXFraction, &g_pedalConfig.centerYFraction,
                     centerX + (valueLeft ? -0.5f : 0.5f) * valueW, centerY, (w + valueW) * 0.5f, h * 0.5f,
                     &g_pedalConfig.scale, "Scale");
    Layout::AddStretch(&g_pedalConfig.centerXFraction, &g_pedalConfig.centerYFraction,
                       &g_pedalConfig.widthFraction, "WidthFraction",
                       &g_pedalConfig.heightFraction, "HeightFraction");

    renderer.AddFilledRoundedRect(bgCenterX, bgCenterY, bgHalfW, bgHalfH, bgCornerRadiusPx, 0.0f,
                                  cfg.bgR, cfg.bgG, cfg.bgB, cfg.bgA * s_displayAlpha);
    if (cfg.borderEnabled && !Layout::Moving())
    {
        renderer.AddRectOutline(bgCenterX, bgCenterY, bgHalfW, bgHalfH, borderThicknessPx,
                                cfg.borderR, cfg.borderG, cfg.borderB, s_displayAlpha);
    }

    const float dxRaw = w / static_cast<float>(rawCount - 1);
    const float dx = dxRaw * stride;   // width of one bucket, for the slip bars
    static float xs[PedalTraceStore::kHistory];
    // Whole-pixel scrolling (2026-12-04): a sample is ~0.7 px wide, so placing
    // the window at x0 every frame moved every point by a fraction of a pixel
    // per frame and thin lines shimmered. Each sample now has a fixed position
    // on an absolute scale (its sample number x dxRaw) and only the whole
    // trace moves, by whole pixels (0 or 1 per frame): points never move
    // relative to each other or to the pixel grid between steps.
    const double base = static_cast<double>(total - 1) * dxRaw;   // newest sample, absolute
    const double shift = ceil(base);                               // whole pixels; newest ends <= right edge
    const long long firstAbs = total - rawCount;
    for (int i = 0; i < count; ++i)
        xs[i] = static_cast<float>(x0 + w - shift + static_cast<double>(firstAbs + rawIdx[i]) * dxRaw);

    // Lockup strip (top) and spin strip (just below it). Each bar grows
    // upward from the floor of its strip as magnitude increases -- like a VU
    // meter -- rather than a fixed-size patch that only changes opacity, so
    // "how much" is readable from shape as well as color intensity.
    const float maxBarHalfH = stripH * 0.42f * cfg.slipBarHeightScale;
    const float lockupFloorY = y0 + stripH * 0.92f;
    const float spinFloorY = y0 + stripH * 1.92f;
    for (int i = 0; i < count; ++i)
    {
        const float x = xs[i];
        if (samples[i].lockup > 0.0f)
        {
            const float halfH = maxBarHalfH * samples[i].lockup;
            renderer.AddFilledRect(x, lockupFloorY - halfH, dx * 0.6f, halfH, 0.0f,
                                   cfg.absR, cfg.absG, cfg.absB, samples[i].lockup * s_displayAlpha);
        }
        if (samples[i].spin > 0.0f)
        {
            const float halfH = maxBarHalfH * samples[i].spin;
            renderer.AddFilledRect(x, spinFloorY - halfH, dx * 0.6f, halfH, 0.0f,
                                   cfg.tcR, cfg.tcG, cfg.tcB, samples[i].spin * s_displayAlpha);
        }
    }

    // Pedal lines, continuous, coloured where ABS (brake) or TC (throttle) is
    // cutting in; the after-electronics line underneath only where it differs.
    const float thickness = (std::max)(1.0f, cfg.lineThickness * pxScale);
    const float resultThickness = (std::max)(1.0f, cfg.resultLineThickness * pxScale);

    const float gapMin = cfg.electronicsMinGap > 0.005f ? cfg.electronicsMinGap : 0.005f;
    // Line points about 2 px apart (more for thick lines): closer ones make
    // the ribbon's corners fold over each other. Chosen by ABSOLUTE sample
    // number, so the same samples are used while the line scrolls.
    const float pointGap = (std::max)(2.0f, thickness * 0.4f);
    const int lineStep = (std::max)(1, static_cast<int>(ceilf(pointGap / dxRaw)));

    static float lineX[PedalTraceStore::kHistory];
    static float lineY[4][PedalTraceStore::kHistory];
    static unsigned char absOn[PedalTraceStore::kHistory], tcOn[PedalTraceStore::kHistory];
    const int firstSlot = static_cast<int>(firstAbs % PedalTraceStore::kHistory);
    int points = 0;
    bool abs = false, tc = false;
    for (int i = 0; i < rawCount; ++i)
    {
        const PedalTraceStore::Sample& s = ring[(firstSlot + i) % PedalTraceStore::kHistory];
        if (cfg.absTrace && s.brakeRaw - s.brakeActual > gapMin) abs = true;
        if (s.throttleRaw - s.throttleActual > gapMin) tc = true;
        const bool newest = (i == rawCount - 1);
        if (i != 0 && !newest && (firstAbs + i) % lineStep != 0)
            continue;

        // Light smoothing: weighted average of the neighbouring samples
        // (nearest weigh most), which rounds off the telemetry's small steps.
        float sum[4] = {};
        float weights = 0.0f;
        for (int k = -cfg.lineSmoothing; k <= cfg.lineSmoothing; ++k)
        {
            int n = i + k;
            if (n < 0) n = 0;
            if (n >= rawCount) n = rawCount - 1;
            const PedalTraceStore::Sample& q = ring[(firstSlot + n) % PedalTraceStore::kHistory];
            const float weight = static_cast<float>(cfg.lineSmoothing + 1 - (k < 0 ? -k : k));
            for (int ch = 0; ch < 4; ++ch) sum[ch] += ChannelValue(q, ch) * weight;
            weights += weight;
        }

        const float x = static_cast<float>(x0 + w - shift + static_cast<double>(firstAbs + i) * dxRaw);
        // The newest sample can land right on the previous point: replace it.
        if (newest && points > 1 && x - lineX[points - 1] < 1.0f)
        {
            --points;
            abs = abs || absOn[points];
            tc = tc || tcOn[points];
        }
        lineX[points] = x;
        for (int ch = 0; ch < 4; ++ch) lineY[ch][points] = yBottom - sum[ch] / weights * plotH;
        absOn[points] = abs ? 1 : 0;
        tcOn[points] = tc ? 1 : 0;
        abs = tc = false;
        ++points;
    }

    // Shaded areas first, so both pedals' lines are drawn on top of them.
    if (cfg.fillAlpha > 0.001f)
    {
        DrawFill(renderer, lineX, lineY[0], cfg.showElectronicsColour ? tcOn : nullptr, points, yBottom,
                 cfg.throttleRawR, cfg.throttleRawG, cfg.throttleRawB, s_displayAlpha * cfg.fillAlpha,
                 cfg.tcR, cfg.tcG, cfg.tcB);
        DrawFill(renderer, lineX, lineY[2], cfg.showElectronicsColour ? absOn : nullptr, points, yBottom,
                 cfg.brakeRawR, cfg.brakeRawG, cfg.brakeRawB, s_displayAlpha * cfg.fillAlpha,
                 cfg.absR, cfg.absG, cfg.absB);
    }

    const float kResultAlpha = 0.4f;
    if (cfg.showElectronicsLine)
    {
        DrawCurve(renderer, lineX, lineY[1], tcOn, points, resultThickness,
                  cfg.throttleRawR, cfg.throttleRawG, cfg.throttleRawB, s_displayAlpha * kResultAlpha,
                  cfg.throttleRawR, cfg.throttleRawG, cfg.throttleRawB, true);
        DrawCurve(renderer, lineX, lineY[3], absOn, points, resultThickness,
                  cfg.brakeRawR, cfg.brakeRawG, cfg.brakeRawB, s_displayAlpha * kResultAlpha,
                  cfg.brakeRawR, cfg.brakeRawG, cfg.brakeRawB, true);
    }
    const bool col = cfg.showElectronicsColour;
    DrawCurve(renderer, lineX, lineY[0], col ? tcOn : nullptr, points, thickness,
              cfg.throttleRawR, cfg.throttleRawG, cfg.throttleRawB, s_displayAlpha,
              cfg.tcR, cfg.tcG, cfg.tcB, false);
    DrawCurve(renderer, lineX, lineY[2], col ? absOn : nullptr, points, thickness,
              cfg.brakeRawR, cfg.brakeRawG, cfg.brakeRawB, s_displayAlpha,
              cfg.absR, cfg.absG, cfg.absB, false);

    // Current pedal positions, left of the graph: throttle at the top, brake at
    // the bottom, each in its line's colour. Newest sample, not smoothed. To
    // the right of it instead where the screen's left edge leaves no room.
    if (valueH > 0.0f)
    {
        const PedalTraceStore::Sample& latest = ring[(total - 1) % PedalTraceStore::kHistory];
        const float textH = valueH;
        const float right = floorf(valueLeft ? x0 - textH * 0.3f : x0 + w + valueW);
        char text[8];
        snprintf(text, sizeof(text), "%d%%", static_cast<int>(latest.throttleRaw * 100.0f + 0.5f));
        renderer.AddText(right, floorf(plotTop), text, textH,
                         cfg.throttleRawR, cfg.throttleRawG, cfg.throttleRawB, s_displayAlpha,
                         Renderer::HAlign::Right);
        snprintf(text, sizeof(text), "%d%%", static_cast<int>(latest.brakeRaw * 100.0f + 0.5f));
        renderer.AddText(right, floorf(yBottom - textH), text, textH,
                         cfg.brakeRawR, cfg.brakeRawG, cfg.brakeRawB, s_displayAlpha,
                         Renderer::HAlign::Right);
    }

    // The FFB line was removed (user, 2026-11-27): pedals only.

    return true;
}
