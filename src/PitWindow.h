#pragma once

#include "FuelStore.h"

class Renderer;

// The pit window of the next stop, for the fuel box and the tyre wear box:
// from the first lap after which a full tank (a new set) lasts to the end, to
// the last one the fuel (the tyres) now on the car reaches. With more stops
// still to make it opens when those together cover the rest of the race.
// The same idea as CrewChief's getPredictedPitWindow (Events/Fuel.cs, MIT),
// which does it for one stop.
// Pure maths and drawing: no state, no file. Render thread.
namespace PitWindow
{
    struct Plan
    {
        enum State { Unknown, NotNeeded, TooTight, Window };
        State state = Unknown;
        int openAt = 0;       // laps completed at the earliest stop
        int closeAt = 0;      // laps completed at the latest stop
        double total = 0.0;   // race length in laps, the bar's full width
    };

    // All in laps. pos: where you are in the race; toGo: what is still to
    // drive; lasts: how far the car gets as it is; full: how far on a full
    // tank or a new set; stops: stops still to make, below 0 = not known.
    Plan Make(double pos, double toGo, double lasts, double full, int stops);

    // When a plan has to be worked out again. In a race once a lap (and when
    // the stops or "inputs" change), so that the bar stands still in between;
    // not in the pits, where half a stop would give nonsense.
    struct Keeper
    {
        Plan plan;
        double extraAt = -1.0;   // race lap of the amber mark, -1 = none
        bool Due(int session, double pos, int stops, double inputs, bool inPits);
    private:
        int m_session = -1, m_whole = -1, m_stops = -99;
        double m_inputs = 0.0;
        bool m_wasInPits = false;
    };

    // Laps completed and the part of this one. held: scoring still shows the
    // end of the lap telemetry has already finished.
    double Position(const FuelStore::State& fuel, bool held);

    // Laps of the race set for practice ([FuelSave] RaceMinutes, RaceLaps) at
    // this lap time, a timed one plus a lap; -1 = not set or no lap time yet.
    double PracticeRaceLaps(double lapSeconds);
    bool PracticeRaceSet(const FuelStore::State& fuel);

    // The status line: what (label) and when (value), with its colour.
    struct Status { char label[32]; char value[32]; float r, g, b; };
    Status Describe(const Plan& plan, double pos, double lapSeconds, bool practice, bool inPits,
                    const char* name, const char* saveWhat);

    // The bar over the whole race with the lap numbers under it. pos below 0:
    // no marker for you. Height used: barH + 1.15 * labelPx.
    void DrawBar(Renderer& renderer, float x0, float x1, float y, float barH, float labelPx,
                 const Plan& plan, double pos, double extraAt, const char* area);
}
