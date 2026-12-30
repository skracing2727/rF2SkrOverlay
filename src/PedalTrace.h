#pragma once
#include <Windows.h>
#include <atomic>

// Scrolling pedal trace: throttle and brake over time, plus wheel lockup and
// wheel spin markers.
//
// Two lines are drawn per pedal:
//   * raw    - what the driver actually pressed
//   * actual - what the car ended up with after TC (throttle) or ABS (brake)
// The gap between them is the electronics intervening.
//
// This file is also where wheel slip and "is the car in use" are worked out
// for others: ReadSlip() feeds the speed box colours and the lockup box,
// SecondsSinceActive() the idle fade of the gear row.
// In: the player's telemetry. Nothing on disk; what is learned (brake
// pressure per pedal level, driven axle) starts again at every Clear().
// Threads: Update and Clear = game callbacks (telemetry); ReadNew,
// SecondsSinceActive and Draw = render thread; ReadSlip = both (GearDisplay's
// Update on telemetry, its lockup box on render). m_lock guards what is shared.
class PedalTraceStore
{
public:
    void Init();
    // Called from the game's telemetry callback (player car only).
    void Update(const struct TelemInfoV01& info);
    void Clear();

    struct Sample
    {
        float throttleRaw;
        float throttleActual;   // after traction control
        float brakeRaw;
        float brakeActual;      // after ABS
        float lockup;           // 0..1, worst wheel
        float spin;             // 0..1, worst wheel
        float ffb;              // -1..1, force feedback: + = pushing the wheel right
    };

    // Brings the caller's own copy of the history up to date, copying under
    // the telemetry lock only the samples committed since its last call --
    // one or two a frame, not the whole 20 s. 'ring' holds kHistory samples,
    // each at (absolute sample number % kHistory); 'total' is the caller's
    // count of samples copied so far (0 the first time) and comes back as
    // the number ever committed, so the newest sample is number total - 1.
    // Returns how many of the newest samples the ring now holds -- the
    // valid ones are numbers total - n .. total - 1.
    int ReadNew(Sample* ring, long long& total);

    // RAW slip ratios, for consumers that need to judge slip against their
    // own thresholds rather than the trace's display scaling. Sample::lockup
    // and ::spin above are already normalised through slipDeadzone /
    // slipFullScale for drawing a bar, which throws away the actual number --
    // fine for a VU meter, useless for deciding whether braking is at the
    // grip peak or past it.
    struct SlipState
    {
        bool valid = false;
        // Most negative slip anywhere on the car, as a POSITIVE magnitude.
        // Any single wheel locking matters, so this is the worst of four.
        double worstLock = 0.0;
        // Front-axle average, same sign convention. Used for the "at the
        // grip peak" judgement, where the worst wheel would be wrong: one
        // wheel nudging past peak while the other three are fine is not the
        // car being over the limit.
        double frontAvgLock = 0.0;
        // Largest positive slip on the DRIVEN axle only.
        double worstSpin = 0.0;
        double brakeInput = 0.0;
        // Per-wheel locking, same raw-magnitude convention as worstLock
        // above but kept separate per corner rather than reduced to the
        // single worst one -- for the 4-corner lockup box, which needs to
        // know WHICH wheel(s), not just how bad the worst one is. Order is
        // the SDK's fixed wheel order: 0=FL, 1=FR, 2=RL, 3=RR.
        double perWheelLock[4] = { 0.0, 0.0, 0.0, 0.0 };
    };
    SlipState ReadSlip();

    // Wall-clock seconds since the car was last NOT (stationary AND off both
    // pedals) -- i.e. since it was last actually moving or a pedal was in use.
    // Deliberately wall-clock rather than tied to telemetry ticks, so this
    // keeps growing correctly even if Update() stops being called entirely
    // (e.g. back at the menu).
    double SecondsSinceActive();

    // History length = 20 s, the longest [PedalTrace] WindowSeconds, at the
    // highest sample rate (kSampleIntervalSec in PedalTrace.cpp).
    static const int kHistory = 2880;  // 20 seconds at 144Hz
    static const int kMaxSampleHz = 144;

    // Samples really added per second, for turning seconds into samples: one
    // per telemetry call, which rF2 makes about 100 times a second while
    // driving (logged 101 and 113). Measured; 100 until it is known.
    float SampleHz() const { return m_sampleHz.load(std::memory_order_relaxed); }

private:
    CRITICAL_SECTION m_lock;
    bool m_ready = false;

    Sample m_samples[kHistory] = {};
    int m_head = 0;        // next write slot
    int m_count = 0;
    long long m_total = 0; // samples ever committed (for stable thinning buckets)

    LARGE_INTEGER m_lastSample = {};
    std::atomic<float> m_sampleHz{ 100.0f };   // see SampleHz()
    double m_rateSeconds = 0.0;                 // the measurement under way
    int m_rateSamples = 0;
    float m_rateCandidate = 0.0f;               // a clearly different rate seen in the last 5 s, 0 = none
    LARGE_INTEGER m_freq = {};

    // Updated in Update() whenever the car is moving OR a pedal is pressed;
    // read (wall-clock, wait-free of new samples) via SecondsSinceActive().
    LARGE_INTEGER m_lastActiveTime = {};

    // When the telemetry callback fires faster than the 144Hz commit rate
    // below (about 700 a second were logged in an in-session replay; normal
    // driving is ~100, one call per sample), the extra calls are not
    // discarded but accumulated here and folded into the next committed sample: averaged for
    // the pedal channels (so ABS/TC pulsing faster than 144Hz shows as a smooth
    // partial value instead of whichever instant happened to land on the
    // sample tick), peak-held for lockup/spin (so a brief slip event between
    // sample ticks can't be missed entirely).
    double m_accThrottleRaw = 0.0, m_accThrottleActual = 0.0;
    double m_accBrakeRaw = 0.0, m_accBrakeActual = 0.0;
    double m_accLockupPeak = 0.0, m_accSpinPeak = 0.0;

    // Raw slip, published every callback rather than at the 144Hz commit
    // rate -- a lockup lasting less than one commit interval still matters
    // to whoever is watching for it.
    SlipState m_slip;
    double m_accFfb = 0.0;
    // The FFB channel is still collected but no longer drawn: the line was
    // taken out on 2026-11-27 (user: pedals only).
    // rF2's own sign for the FFB value isn't documented. It is worked out
    // from the data instead: the self-aligning force pushes the wheel back
    // AGAINST the steering, so steering x force summed over real steering
    // inputs comes out negative when + already means "pushing right".
    double m_ffbSignEvidence = 0.0;
    float m_ffbSign = 1.0f;
    bool m_ffbSignLogged = false;
    // Brake 'actual' from wheel brake pressure (mFilteredBrake is not lowered
    // by ABS -- review F66). The pressure/pedal relation is NOT a straight
    // line (pressure saturates, servo, brake curve), so one ratio for the
    // whole pedal travel read the difference as ABS on cars without any. The
    // ratio is therefore learned PER PEDAL LEVEL: the largest pressure-sum /
    // pedal ratio seen with the pedal held steady in each 5% band (ABS only
    // ever lowers pressure, so the maximum is the un-intervened value).
    // 0 = band not learned yet. Reset per car in Clear().
    static const int kPresBins = 20;
    double m_presRatio[kPresBins] = {};
    double m_brakeLag = 0.0;   // pedal low-passed to the hydraulic lag (~80 ms)
    double m_presSlow = 0.0;   // brake pressure low-passed (~50 ms), to tell a rise from a drop
    int m_absLogCount = 0;
    // Driven axle learned from tyre drive force under throttle (review F68):
    // -1 = not yet known (use g_pedalConfig.spinAxle), else 0 all, 1 rear, 2 front.
    double m_driveForceFront = 0.0, m_driveForceRear = 0.0;
    int m_driveSamples = 0;
    int m_learnedSpinAxle = -1;
    int m_accCount = 0;

    // Diagnostic only: measures the real telemetry callback rate so the
    // averaging window size is based on fact, not assumption. Logged once.
    int m_rateLogCallCount = 0;
    LARGE_INTEGER m_rateLogStart = {};
    bool m_rateLogged = false;
};

extern PedalTraceStore g_pedalTrace;

// Must be declared at global scope: declaring it inside the namespace below
// would create a distinct PedalTrace::Renderer type instead of referring to
// the real one.
class Renderer;

namespace PedalTrace
{
    // Draws into the current frame. Returns false if there is nothing to show.
    bool Draw(Renderer& renderer, int screenWidth, int screenHeight);
}
