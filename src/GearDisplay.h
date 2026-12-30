#pragma once
#include <Windows.h>
#include <atomic>
#include <string>

// In: the player's own telemetry (Update). Out: the drawn boxes, the learned
// files in PitLimits\, PitLaneLimits\ and ShiftTargets\ next to the DLL, and
// State, which other modules may Read() too.
// Threads: Update = telemetry callback. Draw/DrawExtras/DrawAlerts and the
// two knob functions = render thread. FlushIfDirty/FlushSettingsIfDirty =
// save thread. m_lock guards m_state and the save slots; no disk work is
// ever done while holding it.
//
// Dashboard: current gear + speed on a dark panel (styled after the native
// in-game HUD's digital display, positioned lower on screen instead), plus a
// separate pit-limiter indicator drawn beside it.
//
// The gear box flashes blue as the "shift now" cue and purple close to the
// physical rev limiter. The SDK has no "best shift RPM" field, so the shift
// point is a share of the engine's rev limit.
//
// The blue cue is NOT tied to the physical rev limiter: it fires for a
// TARGET RPM that you set (the "Shift point" knob, State::shiftTargetFraction),
// LED BACK by your own measured reaction time so that by the time you
// actually pull the paddle, the shift lands ON the target instead of past
// it. Only the TIMING is learned, never the target: the reaction (gap from
// the cue turning on to the upshift, averaged over the last 20, see
// State::shiftReactionAvgSeconds) and a small correction per gear (see
// State::cueCorrectionByGear). The target itself was learned until
// 2026-11-24; it then simply followed the driver's habit.
class GearDisplayStore
{
public:
    void Init();
    // Called from the game's telemetry callback (player car only).
    void Update(const struct TelemInfoV01& info);
    // Forgets in-memory pit-limit learning state (not the saved file) --
    // called on session end, so a stale in-progress episode doesn't leak
    // into a new session.
    void Clear();
    // Writes any learned value changed since the last flush. Called from the
    // save thread (Persist.cpp) at any moment, while telemetry and drawing
    // carry on: it only copies under m_lock and writes after releasing it.
    // Update() itself never touches disk for a save; a learning event just
    // sets the matching dirty flag below, so the game's telemetry thread
    // can't be stalled by a slow disk or an antivirus scan.
    void FlushIfDirty();
    // The pit-lane limit set for this track (wheel knob "Pit lane limit"):
    // a setting, so it is written only out of the car (the disk rule,
    // Persist.cpp) -- this is called from that pass only.
    void FlushSettingsIfDirty();
    // Render thread (the knob). kmh <= 0 clears it (back to the learned limit).
    void SetPitLaneLimit(double kmh);
    // The "Shift point" knob: moves this car's target by whole percent
    // (70-100% of max RPM). Saved at the next line crossing. Any thread.
    void AdjustShiftTarget(int steps);

    // Snapshot for drawing.
    struct State
    {
        int gear = 0;              // -1 reverse, 0 neutral, 1+ forward
        double rpm = 0.0;
        double maxRpm = 0.0;
        double speedMs = 0.0;       // world speed, meters/sec
        bool speedLimiterOn = false;
        // The SDK doesn't expose the actual numeric pit-lane limit, but the
        // limiter itself holds the car AT that limit -- so a stretch of
        // steady speed at full throttle with the limiter on IS the limit
        // (see "Pit-limit learning" in GearDisplay.cpp). Such a stretch is
        // trusted both up and down. Saved per car+track. km/h; 0 until a
        // value has been learned or loaded. (Until review F32 the highest
        // speed was used and only ever lowered; that kept wrong values.)
        double learnedPitLimitKmh = 0.0;
        // The pit-lane limit you set for this TRACK, km/h, 0 = none (use
        // the learned one). Needed because the learned value is where the
        // car's limiter holds it, which is not the lane's limit when the
        // limiter is set higher than the lane allows -- exactly when the
        // OVER SPEED warning matters. Saved per track in PitLaneLimits.
        double pitLaneLimitKmh = 0.0;
        // The RPM you want to shift AT, as a fraction of maxRpm -- set by you
        // (the "Shift point" knob setting, 1% a click), saved per car entry.
        // The blue cue fires EARLIER than this, by the reaction lead plus the
        // learned per-gear correction below, so that your actual shift lands
        // on it. 0 = never set for this car (or not loaded yet);
        // GearDisplayConfig::revLimiterRpmFraction is used then. (Until 2026-11-24 this was itself "learned" from where you
        // shifted, so it followed your habit instead of a target.)
        double shiftTargetFraction = 0.0;

        // Learned per gear (indexed by the gear shifted OUT of): how much
        // earlier than the reaction-time estimate the cue has to fire, as a
        // fraction of maxRpm, for your shift to land on the target. Positive
        // = fire earlier (you were landing late), negative = later. Learned
        // only from full-throttle upshifts made in response to the cue.
        static const int kMaxGears = 10; // gears 1..9, index 0 unused
        double cueCorrectionByGear[kMaxGears] = {};
        // Per-gear counterpart of shiftAvgPercent below, so the on-screen
        // readout can show how the gear you are actually in is being shifted
        // rather than only the car-wide average.
        double shiftAvgPercentByGear[kMaxGears] = {};
        int shiftSampleCountByGear[kMaxGears] = {};

        // Rolling stats on your actual upshifts, as a percentage of maxRpm --
        // average, and the 1st percentile (the low end of your shifts: how
        // early your earliest-shifting outliers are, not just the typical
        // one). 0 samples until at least one upshift has been observed.
        double shiftAvgPercent = 0.0;
        double shiftP1Percent = 0.0;
        int shiftSampleCount = 0;

        // True while the blue "shift now" cue should be showing -- computed
        // in Update() (telemetry thread) rather than at draw time, since
        // arming/clearing it is also what the reaction-time measurement
        // below hangs off of, and that bookkeeping needs to happen exactly
        // once per edge, not once per frame.
        bool shiftCueActive = false;

        // How long it actually takes you to react to the cue and pull the
        // shift, measured the same way BrakeCue measures its reaction: the
        // gap from the cue arming to the upshift actually registering,
        // rolling-averaged. This is what LEADS the cue ahead of the target
        // RPM (see GearDisplay.cpp) -- without it, the cue would fire AT the
        // target and your own reaction delay would push every real shift
        // past it, which is exactly the "it just flashes at the rev
        // limiter" complaint this replaced. -1 / 0 until at least one
        // reaction has been measured.
        double shiftReactionAvgSeconds = -1.0;
        double shiftReactionLatestSeconds = -1.0;
        int shiftReactionSampleCount = 0;

        // True while ABS / TC seems to be intervening. rF2 has no telemetry
        // field for either, so both are worked out: TC from the filtered
        // throttle sitting below the raw pedal, ABS from the brake pressure
        // per wheel (see Update() for both, and for the false alarms).
        // Tracked separately because they are worth naming individually
        // on screen. Drawn as their own small box beside the gear digit --
        // this used to flash the SPEED box yellow, which now carries the
        // slip feedback below instead.
        bool absActive = false;
        bool tcActive = false;

        // What the tyres are doing longitudinally, for the speed box's
        // background: 0 = nothing to report, 1 = locking, 2 = wheelspin.
        // Resolved in GearDisplay.cpp against the configurable slip
        // thresholds, with a dwell before it shows and a minimum hold once
        // it does.
        int slipState = 0;

        bool valid = false;        // false until the first telemetry update arrives
    };
    State Read();

private:
    CRITICAL_SECTION m_lock;
    bool m_ready = false;
    State m_state;

    std::string m_currentKey;      // sanitized "vehicle__track", identifies which save file applies
    // Telemetry thread only: the raw names the keys were last worked out
    // from, so Update() can tell "nothing changed" without building any
    // strings. Clear() asks for a re-key through m_keysInvalidated instead
    // of touching the keys itself.
    char m_rawVehKey[64] = {};
    char m_rawTrackName[64] = {};
    char m_rawEntryName[64] = {};   // the car entry: shift targets are per entry
    bool m_haveRawNames = false;
    std::atomic<bool> m_keysInvalidated{ false };
    bool m_lastSpeedLimiterOn = false;
    double m_episodeMaxKmh = 0.0;        // highest speed PLATEAU of the current limiter episode, 0 = none (review F32)
    double m_plateauStartET = -1.0;      // start of the current steady-speed run, -1 = none
    double m_plateauRefKmh = 0.0;        // speed the run started at (the band is around this)
    double m_plateauMaxKmh = 0.0;        // highest speed within the run
    // Set instead of saving directly whenever a learned value changes;
    // cleared by FlushIfDirty() once copied out for writing. The key and
    // values to write are copied alongside at that moment (under m_lock), so
    // what gets saved is what was learned, for the car it was learned on.
    bool m_pitLimitDirty = false;
    bool m_shiftPointDirty = false;
    char m_pitSaveKey[160] = {};
    double m_pitSaveKmh = 0.0;
    char m_shiftSaveKey[160] = {};   // class__entry, up to ~130 chars (review F419)
    double m_shiftSaveTarget = 0.0;
    double m_shiftSaveCorr[State::kMaxGears] = {};

    // The set pit-lane limit's track key (sanitized track name) and its
    // save slot, same pattern as the learned values above.
    std::string m_laneKey;
    bool m_laneLimitDirty = false;
    char m_laneSaveKey[96] = {};
    double m_laneSaveKmh = 0.0;

    // Shift targets: keyed by "class__car", no track (where to shift is a car
    // property, not a track one), separate from m_currentKey above.
    std::string m_shiftKey;
    // Gear-change edge for the ABS/TC flash suppression -- separate from the
    // shift-point learning's own edge tracking below, which only fires on
    // UPshifts and only once a sample is complete.
    int m_lastGearForTcCut = -999;
    double m_lastGearChangeET = -1.0;

    // Slip-feedback debounce. A candidate state has to persist for the dwell
    // before it is shown, and the shown state then survives for at least the
    // hold -- so neither a single noisy sample nor a genuinely brief lockup
    // is mishandled. Timed off the sim clock so it stops when the sim does.
    int m_slipCandidate = 0;
    double m_slipCandidateSince = -1.0;
    int m_slipShown = 0;
    double m_slipShownSince = -1.0;

    // Running sum/count per gear behind State::shiftAvgPercentByGear. A
    // plain mean rather than the sorted history the car-wide stats keep,
    // since no percentile is wanted per gear -- just "where do I typically
    // change out of this one".
    double m_shiftSumByGear[State::kMaxGears] = {};
    int m_shiftCountByGear[State::kMaxGears] = {};

    bool m_hasLastShiftSample = false;
    int m_lastGearForShift = 0;
    double m_lastRpmForShift = 0.0;
    // RAW (unfiltered -- what the driver actually pressed, not post-TC)
    // throttle from the sample just before the gear change, same convention
    // as m_lastRpmForShift. Gates the learner: only a shift taken at
    // genuine full throttle says anything about where the optimal upshift
    // point is. Without this, a deliberate short-shift into a corner (which
    // is BY DEFINITION off-throttle -- you are about to brake, not power
    // through) reads as "shifted early" and drags the target down to match
    // it, even though nothing was wrong with the earlier, full-throttle
    // shifts either side of it.
    double m_lastThrottleForShift = 0.0;

    // RPM rate-of-climb, from consecutive telemetry samples' own elapsed
    // time -- used to convert the reaction-time lead (seconds) into an RPM
    // offset for the cue trigger point. -1 sentinel on m_lastTimeForRate
    // means no previous sample yet, so the very first tick doesn't compute
    // a rate against a bogus baseline.
    double m_lastRpmForRate = 0.0;
    double m_lastTimeForRate = -1.0;
    // EMA of the above. The raw per-sample rate is noisy and occasionally
    // unavailable (two telemetry samples carrying the same elapsed time),
    // and a rate that momentarily reads zero would collapse the cue's RPM
    // lead to nothing -- flicking the cue off and back on, which in turn
    // re-arms the reaction timer mid-cue and measures a falsely short
    // reaction. Smoothing keeps the lead steady across those gaps.
    double m_rpmRateSmoothed = 0.0;

    // "Shift now" cue arming, for reaction-time measurement. Armed the instant the cue turns on; consumed (reaction
    // recorded) by the next upshift; abandoned if the cue turns back off
    // first (lifted off, didn't shift) or nothing happens within the
    // timeout.
    bool m_shiftCuePending = false;
    double m_shiftCueArmedET = -1.0;
    // The pending measurement timed out (cue held, e.g. on the limiter): no
    // re-arm until the cue releases or the gear changes (review F31).
    bool m_shiftCueExpired = false;
    // The gear the cue state belongs to; a change clears it (review F37).
    int m_shiftCueGear = -999;
    // Resets every mElapsedTime stamp (new session clock, review F248).
    void ResetTimedStateLocked();
    // The cue LATCHES once shown, and the RPM it first triggered at is kept
    // so it can be released against a fixed point. Re-testing the live
    // trigger every tick does not work: the trigger is
    // target - (lead * climb rate), and the climb rate collapses as the
    // engine nears the limit, so the trigger RPM RISES -- sometimes faster
    // than the engine is climbing. The cue then flicks off and re-arms
    // moments later, which both stutters the light and restarts the
    // reaction timer, so the measured reaction comes out below
    // shiftReactionMinSeconds and is thrown away. That is why 530 logged
    // shifts produced zero reaction samples.
    bool m_shiftCueLatched = false;
    double m_shiftCueArmRpm = 0.0;
    static const int kShiftReactionHistorySize = 20;
    double m_shiftReactionHistory[kShiftReactionHistorySize] = {};
    int m_shiftReactionHistoryNext = 0;
    int m_shiftReactionHistoryCount = 0;
    double m_avgShiftReactionSeconds = -1.0; // owned by the telemetry thread; read back only under m_lock via m_state
    void RecordShiftReaction(double reactionSeconds);
    double ShiftReactionLeadTimeSeconds() const;

    // Rolling shift-percentage history for shiftAvgPercent/shiftP1Percent --
    // in-memory only (a live "how am I shifting" stat, not a persisted
    // control value like the per-gear corrections), circular once full.
    static const int kShiftHistorySize = 200;
    double m_shiftHistory[kShiftHistorySize] = {};
    int m_shiftHistoryCount = 0;
    int m_shiftHistoryNext = 0;
    void RecomputeShiftStats();
};

extern GearDisplayStore g_gearDisplay;

class Renderer;

namespace GearDisplay
{
    // Draws the gear+speed panel and the pit-limiter box. Returns false if
    // nothing was drawn (no telemetry yet).
    bool Draw(Renderer& renderer, int screenWidth, int screenHeight);
    // The tyre lockup and shift stats boxes, each behind its own switch, so
    // they show with the Gear panel hidden. Returns false if nothing to draw.
    bool DrawExtras(Renderer& renderer, int screenWidth, int screenHeight);
    // Track-alert lines and the PIT LIMIT reminder above the gear/speed
    // row. Separate from Draw so they show with the Gear panel hidden
    // (review F47). Returns false if nothing to draw.
    bool DrawAlerts(Renderer& renderer, int screenWidth, int screenHeight);
}
