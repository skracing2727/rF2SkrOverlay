#pragma once
#include <Windows.h>

// Where every car is, for the radar and the side bars: written on the game's
// scoring and telemetry callbacks, read by the render thread.
//
// Positions come a few times to ~50 times a second, which would step visibly at
// 144fps. Rather than dead-reckoning forward from a single instantaneous
// velocity/yaw-rate sample (which overshoots badly whenever that rate spikes and
// reverses -- exactly what a sliding car's yaw rate does; tried first), every
// render interpolates BETWEEN two real samples of each car. That means the
// displayed state is always bounded by two points the game actually reported --
// never a guess that can run ahead of reality -- at the cost of a small delay.
//
// Two sources, chosen per car in Read():
//  - Telemetry (~50 Hz, OnTelemetry), used while under 0.5 s old. All cars are
//    drawn at ONE common, smoothed sim time a little behind the newest sample
//    (40..300 ms), so their positions relative to each other do not flicker.
//  - Scoring (~5 Hz, Update), the fallback: between its last two samples, so
//    ~0.2 s behind. The measured interval between those is CAPPED, so an
//    interrupted scoring stream can't stretch one stale step out into seconds
//    of slow-motion drift.
// Which cars there are, and their pit flags, always come from scoring.
//
// World axes: x and z are the ground plane, metres. 'heading' is
// atan2(mOri[2].x, mOri[2].z). To turn a world offset (dx, dz) from the player
// into the player's own axes, with h = the player's heading:
//   relX = dx*cos(-h) - dz*sin(-h)     relZ = dx*sin(-h) + dz*cos(-h)
//   right = -relX                      ahead = -relZ
// Both minus signs belong there: in rF2 a car's +x points out of its LEFT side
// and +z out of its BACK. Without them the radar was turned 180 degrees.
struct CarPos
{
    long id;          // VehicleScoringInfoV01::mID -- stable per car across
                      // ticks, so a caller can track one specific car frame
                      // to frame (ProximityHue fades each car's contribution
                      // in and out individually).
    double x, z;      // world position, ground plane (interpolated)
    double heading;   // world yaw, radians (interpolated)
    bool isPlayer;
    // Which entry of the footprint table below this car's class/name matched
    // (-1: none). Worked out on the scoring thread, and only when a car's
    // class or name actually changes -- it used to be up to 28 case-
    // insensitive substring scans per car per frame in the radar's draw.
    int footprint;
    // Slot of this car's 3D-model shape (CarModel::Get), -1 = none.
    int model;
    // Pit lane / garage stall flags and ground speed (m/s) from scoring, so the
    // radar and side bars can mute cars behind the pit wall (review F129).
    bool inPits;
    bool inGarage;
    float speedMps;
    // Lap distance (m) from scoring. Negative means the game has no real
    // position for the car yet, so the radar and side bars skip it
    // (CrewChief review 2026-11-24).
    double lapDist;
};

// Typical real footprint for a handful of recognisable categories, matched
// against the car's own VehicleScoringInfoV01 class and name (see CarState.cpp
// for the table and where each figure comes from). The SDK exposes no actual
// per-car dimension field, so this is not exact for any one specific car --
// but it is a genuine improvement over one flat box shared by every car on a
// mixed grid. Returns false for -1 (no category matched).
struct CarFootprint { float halfWidthM, halfLengthM, cornerRadiusM; };
bool GetCarFootprint(int footprint, CarFootprint& out);
// The outline kind for a footprint entry (CarModel::Generic): 0 closed car,
// 1 prototype, 2 open-wheel; 0 for -1.
int GetCarFootprintKind(int footprint);

// One frame's interpolated read of every car (see CarStateStore::Read). The
// radar and the side bars draw from the same one, so they cannot disagree by
// the few microseconds between two separate reads either.
struct CarSnapshot
{
    static const int kMaxCars = 128;
    CarPos cars[kMaxCars];
    int count = 0;
    double playerHeading = 0.0;
    bool hasPlayer = false;
};

class CarStateStore
{
public:
    void Init();
    // NOTE: must be 'struct' -- ScoringInfoV01 is declared as a struct in the SDK,
    // and class/struct mismatch changes MSVC name mangling (link error).
    // Scoring thread, ~5 Hz.
    void Update(const struct ScoringInfoV01& info);
    // Every car's telemetry (scope 2), ~50 Hz: a fresher position/heading/
    // speed than the ~5 Hz interpolated scoring path, which is ~0.2 s behind.
    // Read() uses it for a car while it is under 0.5 s old, else falls back
    // to scoring. Scoring still owns the car list, identity and pit flags.
    // Only comes in while something on the HUD needs every car's telemetry
    // (WantsTelemetryUpdates in Plugin.cpp).
    void OnTelemetry(const struct TelemInfoV01& info);
    // Copies every car out, interpolated to 'now'. Render thread, once a frame:
    // each call also moves the smoothed clock on, so a second caller would
    // disturb it. Share one CarSnapshot instead (Overlay.cpp, FrameCars).
    int Read(CarPos* out, int maxCars, double& outPlayerHeading, bool& outHasPlayer);
    void Read(CarSnapshot& out) { out.count = Read(out.cars, CarSnapshot::kMaxCars, out.playerHeading, out.hasPlayer); }
    void Clear();

private:
    static const int kMaxCars = 128;

    struct CarEntry
    {
        long id = -1;       // VehicleScoringInfoV01::mID -- stable per car, used to
                             // match a car between the previous and current sample
                             // sets even if the game reorders mVehicle[] between ticks
                             // (e.g. by running order).
        double x, z;
        double heading;
        bool isPlayer;
        // Index of the same car (by id) in the previous sample set, or -1 --
        // found once per scoring tick in Update, instead of searched for by
        // every Read.
        int prevIndex = -1;
        int footprint = -1;
        int model = -1;
        bool inPits = false;
        bool inGarage = false;
        float speedMps = 0.0f;
        double lapDist = 0.0;
        // Kept only to notice a class/name change (and so redo 'footprint').
        char vehicleClass[32];
        char vehicleName[64];
    };

    CRITICAL_SECTION m_lock;
    bool m_ready = false;

    // Three sample sets: "cur" (the most recently received real sample) and
    // "prev" (the one before it), which every Read() interpolates between,
    // and a spare one Update fills without the lock. Taking the lock then only
    // swaps the indices, so the render thread never waits on the scoring
    // thread's per-car work. Only Update writes the buffers.
    CarEntry m_cars[3][kMaxCars] = {};
    int m_cur = 0, m_prev = 1, m_spare = 2;   // m_cur/m_prev change under m_lock; m_spare is Update's

    int m_curCount = 0;
    LARGE_INTEGER m_curTime = {};
    int m_prevCount = 0;
    LARGE_INTEGER m_prevTime = {};
    // Sim time (mCurrentET) of each sample: the real spacing between them,
    // unlike QPC arrival times which bunch after a hitch (review F130).
    double m_curET = -1.0;
    double m_prevET = -1.0;

    bool m_hasPlayer = false;
    LARGE_INTEGER m_freq = {};

    // Latest telemetry per car, keyed by mID; written by OnTelemetry and
    // read by Read(), both under m_lock (copy of a few fields only).
    // A short history per car with each sample's sim time (mElapsedTime), so
    // every car is drawn at the SAME sim time, interpolated inside whichever
    // pair of samples brackets it (smooth radar, 2026-11-25/26).
    static const int kHist = 8;
    struct TelemEntry { long id; double x, z, heading; float speedMps; LONGLONG t; double et;
                        double hx[kHist], hz[kHist], hh[kHist], het[kHist];
                        int hn, head;          // samples held, index of the newest
                        double dtAvg; };       // average sample spacing (s)
    double m_telemLastET = -1.0;     // newest sim time seen on any car
    LONGLONG m_telemLastQpc = 0;     // when it arrived
    // Smoothed render clock: runs on wall time, eased toward the target so
    // arrival jitter does not make the common time step back and forth.
    double m_clockET = -1.0;
    LONGLONG m_clockQpc = 0;
    TelemEntry m_telem[kMaxCars] = {};
    int m_telemCount = 0;
};

extern CarStateStore g_carState;
