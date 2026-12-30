#include "FuelTyrePanel.h"
#include "FuelStore.h"
#include "TyreWear.h"
#include "SetupInfo.h"
#include "Renderer.h"
#include "Config.h"
#include "Layout.h"
#include "Shortcuts.h"
#include "RenderThrottle.h"
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <initializer_list>
#include <tuple>

// What these boxes are for and where they get their data: see FuelTyrePanel.h.

namespace
{
    void FormatTimeLeft(double seconds, char* out, size_t outSize)
    {
        if (seconds < 0.0) { sprintf_s(out, outSize, "--:--"); return; }
        if (seconds > 5999.0) { sprintf_s(out, outSize, ">99:59"); return; }
        const int totalSeconds = static_cast<int>(seconds + 0.5);
        sprintf_s(out, outSize, "%d:%02d", totalSeconds / 60, totalSeconds % 60);
    }

    // Tyre life spans (both remaining and full 100%->0%) can run well past
    // an hour on a light-wear set -- plain minutes reads more easily than
    // MM:SS at that scale.
    void FormatMinutes(double seconds, char* out, size_t outSize)
    {
        if (seconds < 0.0) { sprintf_s(out, outSize, "-- min"); return; }
        const double minutes = seconds / 60.0;
        if (minutes > 999.0) { sprintf_s(out, outSize, ">999 min"); return; }
        sprintf_s(out, outSize, "%.0f min", minutes);
    }

    // One "label ......... value" row, value right-aligned -- used for both
    // groups so the whole panel reads as one consistent little table rather
    // than free-form sentences.
    // 'alert' is the existing two-state (normal / red) flag. 'status' is
    // the separate three-state fuel-versus-race verdict, which overrides it
    // where it applies.
    enum class RowStatus { Plain, Good, Marginal, Short };

    struct Row
    {
        char label[32];
        char value[40];
        bool alert;
        RowStatus status = RowStatus::Plain;
    };

    // The level a warning message was last shown for. A worse level shows at
    // once; a better one is only taken over after it has held for a full lap,
    // or when 'level' (fuel, tread) went up, so sitting right on the limit does
    // not bring the same message back again and again.
    struct AlertLatch
    {
        int tier = 0;
        int heldWorst = 0;        // worst level since it got better
        long betterLap = -1;      // lap it got better on, -1 = it has not
        double low = 1.0e9;       // lowest 'level' since the last rise
        bool rose = false;
        int session = -1;

        // True when the message is due.
        bool Update(int now, long lap, double level, double riseStep, int sessionCount)
        {
            if (sessionCount != session) { *this = AlertLatch{}; session = sessionCount; }
            if (level > low + riseStep) { rose = true; low = level; }
            low = (std::min)(low, level);
            if (now > tier)
            {
                tier = now;
                betterLap = -1;
                rose = false;
                return true;
            }
            if (now == tier) { betterLap = -1; return false; }
            if (rose) { tier = now; betterLap = -1; rose = false; return false; }
            if (betterLap < 0 || lap < betterLap) { betterLap = lap; heldWorst = now; }
            heldWorst = (std::max)(heldWorst, now);
            if (lap >= betterLap + 2) { tier = heldWorst; betterLap = -1; }
            return false;
        }
    };
}

namespace
{
    // Bottom edge of the panel as last drawn. Cached rather than recomputed
    // on demand because the height depends on which row groups applied that
    // frame, which is most of the work Draw() does.
    float s_lastBottomEdgeY = -1.0f;
    // Per-box bottom edges: BottomEdgeY() (below) reports the LOWEST of the
    // three, since a caller anchoring underneath the whole widget needs to
    // clear whichever box currently sits lowest, and the three no longer
    // necessarily stack in the same fixed order they were drawn in once one
    // has been dragged elsewhere.
    float s_lastFuelBottomY = -1.0f;
    float s_lastTyresBottomY = -1.0f;
    float s_lastBrakeBiasBottomY = -1.0f;
}

float FuelTyrePanel::BottomEdgeY(int screenWidth, int screenHeight)
{
    (void)screenWidth;
    if (s_lastBottomEdgeY >= 0.0f)
        return s_lastBottomEdgeY;
    return screenHeight * g_fuelTyrePanelConfig.fuelPosYFraction;
}

namespace
{
    // Review F157: a box still on the -1 "stack under the box above"
    // sentinel is given its drawn top-left when a drag or resize starts, so
    // Layout's grab offset starts from where it really is. One slot (and
    // one plain-function hook) per box; render thread only.
    struct ResolvedPos { float* x = nullptr; float* y = nullptr; float fx = 0.0f, fy = 0.0f; };
    ResolvedPos s_resolvedPos[4];
    template <int N> void ResolveSentinel()
    {
        ResolvedPos& r = s_resolvedPos[N];
        if (r.x && r.y && (*r.x < 0.0f || *r.y < 0.0f))
        {
            *r.x = r.fx;
            *r.y = r.fy;
        }
    }
    void (*const kResolveHooks[4])() = { ResolveSentinel<0>, ResolveSentinel<1>, ResolveSentinel<2>, ResolveSentinel<3> };

    // The hook for this box's position, remembering where it is drawn now.
    void (*RememberDrawnPos(float* x, float* y, float fx, float fy))()
    {
        for (int i = 0; i < 4; ++i)
        {
            ResolvedPos& r = s_resolvedPos[i];
            if (r.x == x || r.x == nullptr)
            {
                r.x = x; r.y = y; r.fx = fx; r.fy = fy;
                return kResolveHooks[i];
            }
        }
        return nullptr;
    }
}

bool FuelTyrePanel::Draw(Renderer& renderer, int screenWidth, int screenHeight)
{
    // Low tier (~5Hz): fuel/tyre wear change over minutes, not frames, so
    // skip the rebuild on frames not due and replay the last one. The
    // fuel/tyre marginal-or-critical alert checks below still run every time
    // this actually redraws, i.e. still at least ~5Hz -- plenty for a tier
    // transition that only matters once every several laps. Bypassed in
    // layout mode so dragging/resizing the three boxes stays smooth.
    static RenderThrottle s_throttle(0.2);
    if (!Layout::Active() && s_throttle.TryReplay(renderer))
        return true;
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

    const FuelTyrePanelConfig& cfg = g_fuelTyrePanelConfig;
    if (!cfg.enabled)
        return false;

    const FuelStore::State fuel = g_fuelStore.Read();
    const TyreWearStore::State tyres = g_tyreWear.Read();
    const SetupInfoStore::State setup = g_setupInfo.Read();
    // Tyre wear is just as worth watching in practice -- that is where tyre
    // life gets learned in the first place. Only the end-of-race projection
    // inside this group is race-specific, and it already gates itself on a
    // valid race-laps-remaining figure.
    const bool showTyres = tyres.valid;
    if (!fuel.valid && !showTyres && !setup.valid)
        return false;

    // Hold the just-completed lap's own numbers for a few seconds after the
    // line rather than the new lap's near-zero ones -- see
    // FuelTyrePanelConfig::tyreFreezeAfterLineSeconds.
    bool tyreFreezeActive = false;
    if (tyres.haveLineFreeze && cfg.tyreFreezeAfterLineSeconds > 0.0f && tyres.lineCrossedAt.QuadPart != 0)
    {
        LARGE_INTEGER freq, now;
        QueryPerformanceFrequency(&freq);
        QueryPerformanceCounter(&now);
        if (freq.QuadPart != 0)
        {
            const double sinceLine = static_cast<double>(now.QuadPart - tyres.lineCrossedAt.QuadPart) / static_cast<double>(freq.QuadPart);
            tyreFreezeActive = sinceLine >= 0.0 && sinceLine < cfg.tyreFreezeAfterLineSeconds;
        }
    }
    const TyreWearStore::WheelState* tyreWheels = tyreFreezeActive ? tyres.frozenWheel : tyres.wheel;

    // Every *Px value in this config is a literal pixel count tuned against
    // a 3840x2160 reference -- unlike the radar/pedal-trace widgets, which
    // derive their internal sizes as fractions of their own already-scaled
    // panel, so they track resolution automatically. Scaling every pixel
    // value here by the same ratio keeps this panel the same fraction of
    // the screen at any resolution instead of ballooning at lower ones.
    //
    // Fuel, Tyres and Brake Bias are three independently-sized boxes now
    // (see beginBox() below), each with its own scale -- so geometry that
    // feeds a SPECIFIC box's own layout is measured with THAT box's own
    // uiScale, computed per-box further down. resScale is only the bare
    // screen-resolution ratio, with no panel scale folded in, for the ONE
    // value that has to be common to all three: the gap used when
    // auto-anchoring one box directly under another.
    const float resScale = static_cast<float>(screenHeight) / 2160.0f;
    const float fuelUiScale = resScale * cfg.fuelScale;
    const float tyresUiScale = resScale * cfg.tyresScale;
    const float brakeBiasUiScale = resScale * cfg.brakeBiasScale;
    const float groupGapPx = cfg.groupGapPx * resScale;

    // ---- Fuel group: one row per fact, label left / value right. Ordered
    // as a narrative -- what you have and how long it lasts, then what you
    // still need (to finish, and for the whole race). Labels spell out
    // exactly what each number means rather than a bare one-word tag, since
    // several of these are easy to conflate at a glance (fuel remaining vs
    // race remaining, partial need vs whole-race need).
    Row fuelRows[8];
    int fuelRowCount = 0;
    bool fuelInsufficient = false;

    // Green means the tank comfortably outlasts what the race still needs;
    // orange ("marginal") means it only just does; red means it does not.
    // Boundaries are deliberately inclusive on the marginal side -- exactly
    // enough fuel is marginal, not comfortable.
    auto fuelVerdict = [&](double have, double need, double margin) -> RowStatus
    {
        if (need < 0.0) return RowStatus::Plain;
        if (have < need) return RowStatus::Short;
        if (have <= need + margin) return RowStatus::Marginal;
        return RowStatus::Good;
    };

    if (fuel.valid)
    {
        const double lapsFromFuel = (fuel.fuelPerLap > 0.01) ? (fuel.fuelLoad / fuel.fuelPerLap) : -1.0;
        const double minsFromFuel = (fuel.timeLeftSeconds >= 0.0) ? (fuel.timeLeftSeconds / 60.0) : -1.0;
        // Laps left counted to the line: what this lap still needs comes off
        // first, so the figure holds through a lap and reads 0.0 when the
        // tank would be empty exactly at the line (user, 2026-12-03).
        double lapsAtLine = -1.0;
        if (fuel.fuelPerLap > 0.01)
        {
            const double usedThisLap = (std::max)(0.0, fuel.fuelAtLapStart - fuel.fuelLoad);
            const double toLine = (std::max)(0.0, fuel.fuelPerLap - usedThisLap);
            lapsAtLine = (fuel.fuelLoad - toLine) / fuel.fuelPerLap;
            if (lapsAtLine > 999.0) lapsAtLine = 999.0;
        }
        const bool fuelLaps = cfg.fuelShowLapsLeft && lapsAtLine > -900.0 && fuel.fuelPerLap > 0.01;

        if (!fuel.isRaceSession)
        {
            // Practice/qualy: there is no race distance to measure fuel
            // against, so "Fuel To Finish", "Fuel Delta" and "Full Race
            // Fuel" are all meaningless here and are dropped. What is
            // actually useful is what the stint was filled with and what is
            // left -- each in BOTH minutes and laps, since which one matters
            // depends on whether the run is being timed or counted.
            const double stintLaps = (fuel.stintStartFuel > 0.0 && fuel.fuelPerLap > 0.01)
                                   ? (fuel.stintStartFuel / fuel.fuelPerLap) : -1.0;
            // Minutes are derived by scaling the live "left" figure in
            // proportion, rather than as a second independently-derived
            // estimate that could visibly disagree with it.
            const double stintMins = (stintLaps >= 0.0 && minsFromFuel >= 0.0 && lapsFromFuel > 0.01)
                                   ? (stintLaps * minsFromFuel / lapsFromFuel) : -1.0;

            Row& stint = fuelRows[fuelRowCount++];
            strcpy_s(stint.label, "Fuel Stint");
            if (stintMins >= 0.0 && stintLaps >= 0.0)
                sprintf_s(stint.value, "%.0f min / %.1f laps", stintMins, stintLaps);
            else
                strcpy_s(stint.value, "-- / --");
            stint.alert = false;

            Row& left = fuelRows[fuelRowCount++];
            strcpy_s(left.label, fuelLaps ? "Fuel Laps at Line" : "Fuel Remaining");
            if (fuelLaps)
                sprintf_s(left.value, "%.1f laps", lapsAtLine);
            else if (minsFromFuel >= 0.0 && lapsFromFuel >= 0.0)
                sprintf_s(left.value, "%.0f min / %.1f laps", minsFromFuel, lapsFromFuel);
            else
                strcpy_s(left.value, "-- / --");
            left.alert = false;

            // Running time of the CURRENT stint (since the last pit exit, or
            // session start if there hasn't been one yet) -- session/stint
            // lap counts used to live here too, but those are already on the
            // leaderboard (RelativeTiming's "Total"/"Stint" laps figure), so
            // showing them a second time here just repeated it; this is the
            // one figure that panel doesn't have.
            Row& stintTime = fuelRows[fuelRowCount++];
            strcpy_s(stintTime.label, "Stint Time");
            FormatTimeLeft(fuel.stintTimeSeconds, stintTime.value, sizeof(stintTime.value));
            stintTime.alert = false;
        }
        else
        {
            Row& load = fuelRows[fuelRowCount++];
            if (fuelLaps)
            {
                strcpy_s(load.label, "Fuel Laps at Line");
                sprintf_s(load.value, "%.1f laps", lapsAtLine);
            }
            else
            {
                strcpy_s(load.label, "Current Fuel Load");
                sprintf_s(load.value, "%.1f L", fuel.fuelLoad);
            }
            load.alert = false;

            // Right under Fuel Load, so the two can be compared at a glance
            // (user, 2026-12-01).
            if (fuel.fuelNeededForSession >= 0.0)
            {
                fuelInsufficient = fuel.fuelNeededForSession > fuel.fuelLoad;
                Row& need = fuelRows[fuelRowCount++];
                strcpy_s(need.label, fuel.racePlusLap ? "Fuel to Finish + 1 Lap" : "Fuel Required to Finish");
                sprintf_s(need.value, "%.1f L", fuel.fuelNeededForSession);
                // Red once the session would need more fuel than is loaded
                // -- a stop is actually required, not just informational.
                need.alert = fuelInsufficient;

                // Same comparison as one signed number, so the driver isn't
                // subtracting "Fuel Required to Finish" from "Fuel Load" themselves.
                Row& delta = fuelRows[fuelRowCount++];
                // Named by its sign (user, 2026-12-01): "Fuel Excess 22.3 L" or
                // "Fuel Deficit 4.1 L" instead of a signed "Fuel Delta".
                const double spare = fuel.fuelLoad - fuel.fuelNeededForSession;
                strcpy_s(delta.label, spare >= 0.0 ? "Fuel Excess" : "Fuel Deficit");
                sprintf_s(delta.value, "%.1f L", fabs(spare));
                delta.alert = false;
                delta.status = spare >= 0.0 ? RowStatus::Good : RowStatus::Short;   // green / red
            }

            Row& time = fuelRows[fuelRowCount++];
            strcpy_s(time.label, "Fuel Lasts (time)");
            FormatTimeLeft(fuel.timeLeftSeconds, time.value, sizeof(time.value));
            time.alert = false;
            // Only a TIMED race has a race-minutes figure to compare
            // against; in a lap race the laps row below carries the verdict
            // instead and this one stays plain.
            // > 0: after 0:00 raceMinutesLeft is 0 and the final lap's verdict
            // belongs to the laps row below, not a "0 minutes needed" one.
            if (fuel.isTimedRace && minsFromFuel >= 0.0 && fuel.raceMinutesLeft > 0.0)
            {
                // With the extra lap counted in (FuelStore::racePlanLaps) no
                // further margin: green covers it, red does not.
                const double needMins = fuel.raceMinutesLeft + fuel.racePlanExtraLaps * fuel.paceLapSeconds / 60.0;
                time.status = fuelVerdict(minsFromFuel, needMins, fuel.racePlusLap ? 0.0f : cfg.fuelMarginMinutes);
                if (time.status == RowStatus::Marginal)
                    strcat_s(time.value, "  marginal");
            }

            // Same current fuel load, in LAPS rather than time -- directly
            // comparable against the race's own remaining laps, which a
            // time-based figure alone leaves the driver to work out.
            RowStatus lapsLeftStatus = RowStatus::Plain;
            if (lapsFromFuel >= 0.0)
            {
                Row& lapsLeft = fuelRows[fuelRowCount++];
                strcpy_s(lapsLeft.label, "Fuel Lasts (laps)");
                sprintf_s(lapsLeft.value, "%.1f laps", lapsFromFuel);
                lapsLeft.alert = false;
                // A lap race is compared against its exact remaining laps
                // with a one-lap cushion; a timed race against the same
                // estimate the rest of the panel uses.
                // Review F10: whole laps left (counting the lap you are on as
                // a full one) against fuel that falls through the lap made it
                // flip to SHORT every lap; use the fractional estimate.
                const double needLaps = (fuel.racePlanLaps >= 0.0)
                                      ? fuel.racePlanLaps : fuel.lapsLeft;
                lapsLeft.status = fuelVerdict(lapsFromFuel, needLaps, fuel.racePlusLap ? 0.0f : cfg.fuelMarginLaps);
                if (lapsLeft.status == RowStatus::Marginal)
                    strcat_s(lapsLeft.value, "  marginal");
                lapsLeftStatus = lapsLeft.status;
            }

            // One-off popup on WORSENING transitions only (not every frame
            // while the state holds, and not on improving moves -- finally
            // topping up fuel shouldn't page you). Static, so it survives
            // across frames; it starts fresh each session.
            {
                static AlertLatch s_fuelAlert; // 0 good, 1 marginal, 2 short
                int fuelTier = 0;
                if (time.status == RowStatus::Short || lapsLeftStatus == RowStatus::Short) fuelTier = 2;
                else if (time.status == RowStatus::Marginal || lapsLeftStatus == RowStatus::Marginal) fuelTier = 1;
                if (s_fuelAlert.Update(fuelTier, fuel.telemLapNumber, fuel.fuelLoad, 0.5, fuel.sessionCount))
                {
                    char msg[128];
                    sprintf_s(msg, "FUEL %s -- %.0f min / %.1f laps remain",
                              fuelTier == 2 ? "SHORT" : "MARGINAL", minsFromFuel, lapsFromFuel);
                    Shortcuts::ShowMessage(msg, 3.0);
                }
            }

            if (fuel.fuelRequiredForRace >= 0.0)
            {
                // The WHOLE race's requirement from the start -- distinct
                // from "Fuel To Finish" above, which is only the remaining
                // laps/time from right now.
                Row& total = fuelRows[fuelRowCount++];
                strcpy_s(total.label, "Estimated Fuel, Full Race");
                sprintf_s(total.value, "%.1f L", fuel.fuelRequiredForRace);
                total.alert = false;
            }
        }
    }

    // ---- Tyre group: a 2x2 grid matching the car's actual corners (FL/FR
    // front, RL/RR rear) rather than a linear list, plus one label/value
    // summary row for remaining tyre time. Each cell is two segments so the
    // sudden-increase alert can colour just the %/lap part.
    static const char* kWheelLabel[4] = { "FL", "FR", "RL", "RR" };
    char cellDeg[4][20] = {};
    bool wheelAlert[4] = {};
    char kTyreHeader[32] = "Wear %/lap";
    const bool tyreLaps = cfg.tyreShowLapsLeft;
    if (tyreLaps) sprintf_s(kTyreHeader, "Laps to %.0f%%", cfg.tyreMinPercent);
    Row tyreLifeRow = {};
    Row tyreEndRow = {};
    // Projecting tyre life to "the end of the race" means nothing in
    // practice or qualifying -- there is no race to project to, and the row
    // could only ever read "--". Tyre life itself still shows, since that is
    // exactly what a practice run is for.
    const bool showRaceEndProjection = fuel.isRaceSession;
    // 0 = no highlight, 1 = orange (projected 20-40% left at race end),
    // 2 = red (projected below 20%). Per-wheel, plus one summary value (the
    // worst of the four) for the "Tyre @ Race End" row's own highlight.
    int wheelEndOfRaceTier[4] = {};
    int tyreEndOfRaceTier = 0;
    if (showTyres)
    {
        for (int w = 0; w < 4; ++w)
        {
            // Clamped before formatting: a partially-initialised telemetry
            // struct around a session load can hand over a wild wear value,
            // and a long enough number would overrun these buffers --
            // sprintf_s aborts the process on overflow rather than truncating.
            const double deg = (std::min)((std::max)(tyreWheels[w].degradationThisLapPercent, 0.0), 999.0);
            // Bare number: the grid position already says which corner, and
            // the header line above the grid says what the unit is.
            if (tyreLaps)
            {
                // Laps until this tyre is down to TyreMinPercent: its own
                // laps-to-zero estimate scaled down to that mark.
                const double toZero = tyreWheels[w].lapsRemaining;
                const double rem = tyreWheels[w].remainingPercent;
                if (toZero < 0.0 || rem <= 0.0)
                    strcpy_s(cellDeg[w], "--");
                else
                {
                    const double laps = (std::min)(99.9, (std::max)(0.0, toZero * (rem - cfg.tyreMinPercent) / rem));
                    _snprintf_s(cellDeg[w], sizeof(cellDeg[w]), _TRUNCATE, "%.1f", laps);
                }
            }
            else
                _snprintf_s(cellDeg[w], sizeof(cellDeg[w]), _TRUNCATE, "%.1f", deg);
            wheelAlert[w] = tyreWheels[w].anomalyHigh;
        }

        // One summary line instead of a time per wheel: the tyre that will
        // reach 20% life first (or your own limit, when the numbers above count
        // to that), and how long until it does. timeLeftSeconds is time to 0%,
        // so it is scaled linearly down to that mark.
        const double lifeMark = tyreLaps ? cfg.tyreMinPercent : 20.0;
        int worstLifeWheel = -1;
        double worstLifeSeconds = 0.0;
        for (int w = 0; w < 4; ++w)
        {
            const double toZero = tyreWheels[w].timeLeftSeconds;
            const double rem = tyreWheels[w].remainingPercent;
            if (toZero < 0.0 || rem <= 0.0)
                continue;
            const double toMark = (std::max)(0.0, toZero * (rem - lifeMark) / rem);
            if (worstLifeWheel < 0 || toMark < worstLifeSeconds)
            {
                worstLifeWheel = w;
                worstLifeSeconds = toMark;
            }
        }
        sprintf_s(tyreLifeRow.label, "To %.0f%% Life", lifeMark);
        if (worstLifeWheel >= 0)
        {
            char t[16];
            FormatMinutes(worstLifeSeconds, t, sizeof(t));
            sprintf_s(tyreLifeRow.value, "%s %s", kWheelLabel[worstLifeWheel], t);
        }
        else
            strcpy_s(tyreLifeRow.value, "--");
        tyreLifeRow.alert = false;

        // Projected remaining % at the END of the race, PER WHEEL --
        // extrapolated linearly from each wheel's own current wear rate
        // (remainingPercent per its own lapsRemaining-to-zero) applied over
        // the race's remaining laps, rather than just flagging whether it
        // reaches zero early. Clamped at 0 once the race's remaining laps
        // would already exceed that wheel's own laps-to-zero. Same
        // orange/red tiers as the summary row below, but applied to each
        // individual tyre's own reading so a single bad corner is visible
        // even when the OTHER three are fine.
        int worstEndOfRaceWheel = -1;
        double worstEndOfRacePercent = 0.0;
        // Review F18: if the fuel does not reach the flag there is a stop
        // (and so fresh tyres) first: project to the end of this stint.
        double projLaps = fuel.raceLapsRemainingEstimate;
        bool toStintEnd = false;
        if (fuel.valid && fuel.fuelPerLap > 0.01 && projLaps >= 0.0)
        {
            const double lapsFromFuelHere = fuel.fuelLoad / fuel.fuelPerLap;
            if (lapsFromFuelHere < projLaps) { projLaps = lapsFromFuelHere; toStintEnd = true; }
        }
        if (showRaceEndProjection && fuel.valid && projLaps >= 0.0)
        {
            for (int w = 0; w < 4; ++w)
            {
                if (tyres.wheel[w].lapsRemaining <= 0.001)
                    continue;

                double projectedPercent = tyres.wheel[w].remainingPercent
                                         * (1.0 - projLaps / tyres.wheel[w].lapsRemaining);
                if (projectedPercent < 0.0) projectedPercent = 0.0;

                if (projectedPercent < 20.0) wheelEndOfRaceTier[w] = 2;
                else if (projectedPercent < 40.0) wheelEndOfRaceTier[w] = 1;

                if (worstEndOfRaceWheel < 0 || projectedPercent < worstEndOfRacePercent)
                {
                    worstEndOfRaceWheel = w;
                    worstEndOfRacePercent = projectedPercent;
                }
            }
            // The summary row highlights whichever tyre is worst.
            for (int w = 0; w < 4; ++w)
                tyreEndOfRaceTier = (std::max)(tyreEndOfRaceTier, wheelEndOfRaceTier[w]);
        }

        // The worst tyre's OWN corner + its projected % remaining at the end
        // of the race -- the summary row above only conveys a colour tier,
        // not the actual number, or which of the four tyres it's about.
        strcpy_s(tyreEndRow.label, toStintEnd ? "Tyre @ Stint End" : "Tyre @ Race End");
        if (worstEndOfRaceWheel >= 0)
            sprintf_s(tyreEndRow.value, "%s %.0f%%", kWheelLabel[worstEndOfRaceWheel], worstEndOfRacePercent);
        else
            strcpy_s(tyreEndRow.value, "--");
        tyreEndRow.alert = (tyreEndOfRaceTier == 2);

        // Same one-off, worsening-transition-only popup as the fuel alert
        // above.
        {
            static AlertLatch s_tyreAlert; // 0 fine, 1 low, 2 critical
            double tread = 0.0;            // all four, so any new tyre shows as a rise
            for (int w = 0; w < 4; ++w) tread += tyres.wheel[w].remainingPercent;
            if (s_tyreAlert.Update(tyreEndOfRaceTier, fuel.telemLapNumber, tread, 2.0, fuel.sessionCount))
            {
                char msg[128];
                sprintf_s(msg, "TYRE WEAR %s -- %s ~%.0f%% at %s end",
                          tyreEndOfRaceTier == 2 ? "CRITICAL" : "LOW",
                          worstEndOfRaceWheel >= 0 ? kWheelLabel[worstEndOfRaceWheel] : "?",
                          worstEndOfRacePercent, toStintEnd ? "stint" : "race");
                Shortcuts::ShowMessage(msg, 3.0);
            }
        }
    }

    // ---- Setup group: brake balance. Front/rear anti-roll bar was also
    // requested, but rFactor2's Internals Plugin API exposes no such field
    // anywhere -- there's genuinely nothing to read it from. ----
    Row setupRows[2];
    int setupRowCount = 0;
    if (setup.valid)
    {
        // "BB 55.0F/45.0R" (front share, the way rF2's garage gives it; the
        // SDK reports the rear share). Second row (user, 2026-11-29): for 10 s
        // after a click "Moved fwd"/"Moved back", otherwise the total change
        // since the garage, e.g. "1.0% fwd".
        Row& brake = setupRows[setupRowCount++];
        const double front = 100.0 - setup.rearBrakeBiasPercent;
        strcpy_s(brake.label, "BB");
        // Always one decimal (user, 2026-12-15): 56.0F/44.0R, not 56F/44R.
        sprintf_s(brake.value, "%.1fF/%.1fR", front, 100.0 - front);
        brake.alert = false;

        static double s_lastFront = -1.0;
        static ULONGLONG s_movedMs = 0;
        static int s_movedDir = 0;
        const ULONGLONG nowMs = GetTickCount64();
        if (s_lastFront >= 0.0 && fabs(front - s_lastFront) > 0.05)
        {
            s_movedDir = front > s_lastFront ? 1 : -1;
            s_movedMs = nowMs;
        }
        s_lastFront = front;
        const double biasDelta = setup.garageRearBrakeBiasPercent - setup.rearBrakeBiasPercent; // front moved by
        Row& info = setupRows[setupRowCount];
        info.value[0] = 0;
        info.status = RowStatus::Plain;
        info.alert = false;
        if (s_movedMs && nowMs - s_movedMs < 10000)
        {
            info.label[0] = 0;
            strcpy_s(info.value, s_movedDir > 0 ? "Moved fwd" : "Moved back");
            info.status = s_movedDir > 0 ? RowStatus::Good : RowStatus::Short;   // green fwd, red back
            ++setupRowCount;
        }
        else if (setup.garageRearBrakeBiasPercent >= 0.0 && fabs(biasDelta) > 0.05)
        {
            info.label[0] = 0;
            sprintf_s(info.value, "%.1f%% %s", fabs(biasDelta), biasDelta > 0 ? "fwd" : "back");
            info.status = biasDelta > 0 ? RowStatus::Good : RowStatus::Short;
            ++setupRowCount;
        }
    }

    // ---- Fuel group geometry: label column + value column, measured at
    // the Fuel box's OWN scale (each of the three boxes can now be resized
    // independently). ----
    const float fuelTextPx = cfg.textHeightPx * fuelUiScale;
    const float fuelLineStep = fuelTextPx + cfg.lineGapPx * fuelUiScale;
    const float fuelColumnGapPx = cfg.columnGapPx * fuelUiScale;
    float fuelLabelW = 0.0f, fuelValueW = 0.0f, fuelGroupW = 0.0f, fuelGroupH = 0.0f;
    if (fuel.valid)
    {
        for (int i = 0; i < fuelRowCount; ++i)
        {
            fuelLabelW = (std::max)(fuelLabelW, renderer.MeasureText(fuelRows[i].label, fuelTextPx));
            fuelValueW = (std::max)(fuelValueW, renderer.MeasureText(fuelRows[i].value, fuelTextPx));
        }
        fuelGroupW = fuelLabelW + fuelColumnGapPx + fuelValueW;
        fuelGroupH = static_cast<float>(fuelRowCount) * fuelLineStep - cfg.lineGapPx * fuelUiScale;
    }

    // ---- Tyre group geometry: two columns (front FL/FR share widths with
    // rear RL/RR per side) so the 2x2 grid stays aligned, plus the summary
    // row -- measured at the Tyres box's own scale. ----
    const float tyresTextPx = cfg.textHeightPx * tyresUiScale;
    const float tyresLineStep = tyresTextPx + cfg.lineGapPx * tyresUiScale;
    const float tyresColumnGapPx = cfg.columnGapPx * tyresUiScale;
    float cellW[4] = {};
    float colLeftW = 0.0f, colRightW = 0.0f, tyreGroupW = 0.0f, tyreGroupH = 0.0f;
    if (showTyres)
    {
        // Fixed-width columns ("99.9") so the grid doesn't shift as the
        // numbers change.
        (void)cellW;
        colLeftW = colRightW = renderer.MeasureText("99.9", tyresTextPx);
        const float gridW = colLeftW + tyresColumnGapPx * 2.0f + colRightW;

        auto rowW = [&](const Row& r)
        {
            return renderer.MeasureText(r.label, tyresTextPx) + tyresColumnGapPx
                 + renderer.MeasureText(r.value, tyresTextPx);
        };
        tyreGroupW = (std::max)(gridW, renderer.MeasureText(kTyreHeader, tyresTextPx));
        tyreGroupW = (std::max)(tyreGroupW, rowW(tyreLifeRow));
        if (showRaceEndProjection)
            tyreGroupW = (std::max)(tyreGroupW, rowW(tyreEndRow));
        // header + 2 grid rows + life row (+ race-end row, race only)
        const int tyreLineCount = showRaceEndProjection ? 5 : 4;
        tyreGroupH = static_cast<float>(tyreLineCount) * tyresLineStep - cfg.lineGapPx * tyresUiScale;
    }

    // ---- Setup group geometry: label column + value column, same as Fuel,
    // measured at the Brake Bias box's own scale. ----
    const float brakeTextPx = cfg.textHeightPx * brakeBiasUiScale;
    const float brakeLineStep = brakeTextPx + cfg.lineGapPx * brakeBiasUiScale;
    const float brakeColumnGapPx = cfg.columnGapPx * brakeBiasUiScale;
    float setupLabelW = 0.0f, setupValueW = 0.0f, setupGroupW = 0.0f, setupGroupH = 0.0f;
    if (setup.valid)
    {
        for (int i = 0; i < setupRowCount; ++i)
        {
            setupLabelW = (std::max)(setupLabelW, renderer.MeasureText(setupRows[i].label, brakeTextPx));
            setupValueW = (std::max)(setupValueW, renderer.MeasureText(setupRows[i].value, brakeTextPx));
        }
        setupGroupW = setupLabelW + brakeColumnGapPx + setupValueW;
        setupGroupH = static_cast<float>(setupRowCount) * brakeLineStep - cfg.lineGapPx * brakeBiasUiScale;
    }

    // Registered at its biggest size (user, 2026-12-01): each box reserves
    // its worst-case row count and template widths (longest label, '8'-digit
    // value templates), so rows appearing or longer numbers never grow it
    // past where it was placed. The background fills
    // the whole box (user, 2026-12-14).
    auto maxTextW = [&](std::initializer_list<const char*> list, float px)
    {
        float w = 0.0f;
        for (const char* s : list) w = (std::max)(w, renderer.MeasureText(s, px));
        return w;
    };
    auto rowsH = [&](int rows, float lineStep, float uiScale)
    {
        return static_cast<float>(rows) * lineStep - cfg.lineGapPx * uiScale;
    };
    const float fuelResW = maxTextW({ "Fuel Stint", "Fuel Remaining", "Fuel Laps at Line", "Stint Time", "Current Fuel Load", "Fuel Lasts (time)",
                                      "Fuel Lasts (laps)", "Fuel Required to Finish", "Fuel Excess", "Fuel Deficit", "Estimated Fuel, Full Race" }, fuelTextPx)
                         + fuelColumnGapPx
                         + maxTextW({ "888 min / 888.8 laps", ">99:59  marginal", "888.8 laps  marginal", "+888.8 L" }, fuelTextPx);
    const float fuelResH = rowsH(6, fuelLineStep, fuelUiScale);   // race: load, time, laps, need, delta, total
    const float tyreResW = (std::max)({ renderer.MeasureText("99.9", tyresTextPx) * 2.0f + tyresColumnGapPx * 2.0f,
                                        renderer.MeasureText(kTyreHeader, tyresTextPx),
                                        maxTextW({ "To 88% Life", "Tyre @ Stint End", "Tyre @ Race End" }, tyresTextPx)
                                        + tyresColumnGapPx
                                        + maxTextW({ "RR >999 min", "RR 888 min", "RR 888%" }, tyresTextPx) });
    const float tyreResH = rowsH(5, tyresLineStep, tyresUiScale);
    const float setupResW = maxTextW({ "BB" }, brakeTextPx) + brakeColumnGapPx
                          + maxTextW({ "88.8F/88.8R", "Moved back", "Moved fwd", "88.8% back", "88.8% fwd" }, brakeTextPx);
    const float setupResH = rowsH(2, brakeLineStep, brakeBiasUiScale);

    // ---- Fuel, Tyres and Brake Bias are three INDEPENDENT boxes -- each
    // its own background, its own Layout::Register drag/resize handle, its
    // own scale. -1 on a box's own position fraction means "not dragged
    // yet -- sit directly below the box above me", the same sentinel this
    // codebase already uses elsewhere (the shortcut list, the DRS/PB rows)
    // so the default look stays the original single stacked panel until a
    // box is actually moved.
    bool anyDrawn = false;
    float prevBottomY = -1.0f; // bottom edge of whichever box was drawn most recently

    auto drawLabelValueRow = [&](float leftX, float rightX, float uiScaleForBox, float y, const Row& row)
    {
        const float rowTextPx = cfg.textHeightPx * uiScaleForBox;
        renderer.AddText(leftX, y, row.label, rowTextPx, cfg.colorR, cfg.colorG, cfg.colorB, 1.0f, Renderer::HAlign::Left);
        float r = row.alert ? cfg.alertR : cfg.colorR;
        float g = row.alert ? cfg.alertG : cfg.colorG;
        float b = row.alert ? cfg.alertB : cfg.colorB;
        // The fuel-versus-race verdict, where one applies, outranks the
        // plain/alert pair above.
        if (row.status == RowStatus::Good) { r = cfg.fuelGoodR; g = cfg.fuelGoodG; b = cfg.fuelGoodB; }
        else if (row.status == RowStatus::Marginal) { r = cfg.fuelMarginalR; g = cfg.fuelMarginalG; b = cfg.fuelMarginalB; }
        else if (row.status == RowStatus::Short) { r = cfg.fuelShortR; g = cfg.fuelShortG; b = cfg.fuelShortB; }
        renderer.AddText(rightX, y, row.value, rowTextPx, r, g, b, 1.0f, Renderer::HAlign::Right);
    };

    // Registers, backgrounds and returns the box's own (leftX, rightX,
    // centerY, uiScale) -- shared plumbing for all three boxes below, since
    // they only differ in their content and geometry.
    auto beginBox = [&](const char* layoutName, const char* iniSection,
                        float* posXFraction, float* posYFraction, float* scale,
                        float groupW, float groupH, float resW, float resH) -> std::tuple<float, float, float, float>
    {
        // The shaded part is always the whole box (user, 2026-12-14).
        groupW = resW;
        groupH = resH;
        const float boxUiScale = static_cast<float>(screenHeight) / 2160.0f * (*scale);
        const float boxBgPaddingPx = cfg.bgPaddingPx * boxUiScale;
        const float boxBgCornerRadiusPx = cfg.bgCornerRadiusPx * boxUiScale;

        // Sentinel: not yet dragged, so sit flush left directly under the
        // previous box (or at the configured Fuel origin if this is the
        // first box drawn this frame).
        const bool useSentinel = (*posXFraction < 0.0f || *posYFraction < 0.0f);
        const float boxLeftX = useSentinel ? (screenWidth * cfg.fuelPosXFraction) : (screenWidth * (*posXFraction));
        const float boxTopY = useSentinel
                             ? ((prevBottomY >= 0.0f) ? (prevBottomY + groupGapPx) : (screenHeight * cfg.fuelPosYFraction))
                             : (screenHeight * (*posYFraction));

        // Registered at its biggest size (user, 2026-12-01).
        const float halfW = resW * 0.5f + boxBgPaddingPx;
        const float halfH = resH * 0.5f + boxBgPaddingPx;
        const float centerX = boxLeftX + halfW;
        const float centerY = boxTopY + halfH;
        const float drawHalfW = groupW * 0.5f + boxBgPaddingPx;
        const float drawHalfH = groupH * 0.5f + boxBgPaddingPx;
        const float drawCX = boxLeftX + drawHalfW;
        const float drawCY = boxTopY + drawHalfH;

        void (*onDragStart)() = RememberDrawnPos(posXFraction, posYFraction,
                                                 boxLeftX / screenWidth, boxTopY / screenHeight);
        Layout::Register(layoutName, iniSection, "PosXFraction", "PosYFraction",
                         posXFraction, posYFraction,
                         centerX, centerY, halfW, halfH,
                         scale, "Scale", onDragStart);

        if (cfg.bgEnabled)
        {
            renderer.AddFilledRoundedRect(drawCX, drawCY, drawHalfW, drawHalfH, boxBgCornerRadiusPx, 0.0f,
                                          cfg.bgR, cfg.bgG, cfg.bgB, cfg.bgA);
        }

        // Reserved bottom, so boxes stacked under this one (and BottomEdgeY)
        // don't shift as rows come and go.
        prevBottomY = centerY + halfH;
        anyDrawn = true;
        return { drawCX - groupW * 0.5f, drawCX + groupW * 0.5f, drawCY - groupH * 0.5f, boxUiScale };
    };

    if (fuel.valid && cfg.showFuel && Shortcuts::Visible(Shortcuts::FuelPanel))
    {
        auto [leftX, rightX, topY, boxUiScale] =
            beginBox("Fuel", "FuelTyrePanel_Fuel",
                     &g_fuelTyrePanelConfig.fuelPosXFraction, &g_fuelTyrePanelConfig.fuelPosYFraction,
                     &g_fuelTyrePanelConfig.fuelScale, fuelGroupW, fuelGroupH, fuelResW, fuelResH);
        s_lastFuelBottomY = prevBottomY;

        const float boxLineStep = (cfg.textHeightPx + cfg.lineGapPx) * boxUiScale;
        float ly = topY;
        for (int i = 0; i < fuelRowCount; ++i)
        {
            drawLabelValueRow(leftX, rightX, boxUiScale, ly, fuelRows[i]);
            ly += boxLineStep;
        }
    }
    else
    {
        // Not drawn this frame (hidden or no data) -- forget its last
        // position so BottomEdgeY() below doesn't keep leaving room for a
        // box that is no longer there.
        s_lastFuelBottomY = -1.0f;
    }

    if (showTyres && cfg.showTyres && Shortcuts::Visible(Shortcuts::TyresPanel))
    {
        auto [leftX, rightX, topY, boxUiScale] =
            beginBox("Tyres", "FuelTyrePanel_Tyres",
                     &g_fuelTyrePanelConfig.tyresPosXFraction, &g_fuelTyrePanelConfig.tyresPosYFraction,
                     &g_fuelTyrePanelConfig.tyresScale, tyreGroupW, tyreGroupH, tyreResW, tyreResH);
        s_lastTyresBottomY = prevBottomY;

        const float boxTextPx = cfg.textHeightPx * boxUiScale;
        const float boxLineStep = (cfg.textHeightPx + cfg.lineGapPx) * boxUiScale;
        const float boxColumnGapPx = cfg.columnGapPx * boxUiScale;

        // Physical 2x2 layout: front row (FL, FR) above rear row (RL, RR),
        // bare %/lap numbers under one shared header. Red for the
        // sudden-increase alert; otherwise the projected-end-of-race tier
        // (orange/red) so a single bad corner still stands out.
        auto drawWheelCell = [&](float centerX, float y, int w)
        {
            float r = cfg.colorR, g = cfg.colorG, b = cfg.colorB;
            if (wheelAlert[w]) { r = cfg.alertR; g = cfg.alertG; b = cfg.alertB; }
            else if (wheelEndOfRaceTier[w] == 2) { r = cfg.tyreCriticalVsRaceR; g = cfg.tyreCriticalVsRaceG; b = cfg.tyreCriticalVsRaceB; }
            else if (wheelEndOfRaceTier[w] == 1) { r = cfg.tyreLowVsRaceR; g = cfg.tyreLowVsRaceG; b = cfg.tyreLowVsRaceB; }
            renderer.AddText(centerX, y, cellDeg[w], boxTextPx, r, g, b, 1.0f, Renderer::HAlign::Center);
        };

        const float groupCenterX = (leftX + rightX) * 0.5f;
        const float leftColCX = groupCenterX - boxColumnGapPx - colLeftW * 0.5f;
        const float rightColCX = groupCenterX + boxColumnGapPx + colRightW * 0.5f;
        float ly = topY;


        renderer.AddText(groupCenterX, ly, kTyreHeader, boxTextPx, cfg.colorR, cfg.colorG, cfg.colorB, 0.7f, Renderer::HAlign::Center);
        ly += boxLineStep;

        drawWheelCell(leftColCX, ly, 0);   // FL
        drawWheelCell(rightColCX, ly, 1);  // FR
        ly += boxLineStep;

        drawWheelCell(leftColCX, ly, 2);   // RL
        drawWheelCell(rightColCX, ly, 3);  // RR
        ly += boxLineStep;


        drawLabelValueRow(leftX, rightX, boxUiScale, ly, tyreLifeRow);
        ly += boxLineStep;

        if (showRaceEndProjection)
        {
            // No background highlight here (removed -- the critical tier's
            // red highlight sat directly behind this row's own red alert
            // text, making it unreadable). The value text's own colour
            // already carries the tier via tyreEndRow.alert below.
            drawLabelValueRow(leftX, rightX, boxUiScale, ly, tyreEndRow);
        }
    }
    else
    {
        s_lastTyresBottomY = -1.0f;
    }

    if (setup.valid && cfg.showBrakeBias && Shortcuts::Visible(Shortcuts::BrakeBiasPanel))
    {
        auto [leftX, rightX, topY, boxUiScale] =
            beginBox("Brake bias", "FuelTyrePanel_BrakeBias",
                     &g_fuelTyrePanelConfig.brakeBiasPosXFraction, &g_fuelTyrePanelConfig.brakeBiasPosYFraction,
                     &g_fuelTyrePanelConfig.brakeBiasScale, setupGroupW, setupGroupH, setupResW, setupResH);
        s_lastBrakeBiasBottomY = prevBottomY;

        const float boxLineStep = (cfg.textHeightPx + cfg.lineGapPx) * boxUiScale;
        float ly = topY;
        for (int i = 0; i < setupRowCount; ++i)
        {
            drawLabelValueRow(leftX, rightX, boxUiScale, ly, setupRows[i]);
            ly += boxLineStep;
        }
    }
    else
    {
        s_lastBrakeBiasBottomY = -1.0f;
    }

    if (anyDrawn)
        s_lastBottomEdgeY = (std::max)({ s_lastFuelBottomY, s_lastTyresBottomY, s_lastBrakeBiasBottomY });

    return anyDrawn;
}
