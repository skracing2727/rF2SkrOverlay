#pragma once

// Each car's real size and top-down outline, measured from its own 3D model
// (2026-12-04).
//
// How a car is found: every .veh under Installed\Vehicles is read once
// (Description = the name scoring reports in mVehicleName, Graphics = its
// .gen). The .gen lists the meshes of the car's main instance; each .gmt
// mesh starts with its bounding box (8 corners after an 8-byte header) and
// holds its vertices as records of usually 32 bytes (a running index, then
// x, y, z). A mesh marked as the car's collision hull is used alone when it
// reads. Car axes: x across, y up, z along the car with the nose at -z.
// A car folder installed while the game runs is not seen until a restart.
//
// The official Studio 397 cars keep their models in a packed format this
// cannot open; for those (and anything that fails) Get() returns null and
// the radar falls back to its class table / generic outline.
//
// Everything slow runs on a worker thread; Lookup() is cheap and only ever
// called from the scoring thread, Get() from any thread.
namespace CarModel
{
    struct Shape
    {
        // Stations along the car, nose (z[0]) to tail (z[kStations-1]);
        // at each, the left-most and right-most bodywork (car x, metres).
        static const int kStations = 41;
        float z[kStations], xl[kStations], xr[kStations];
        float halfWidth, halfLength;   // of the whole outline
        bool fromVertices;             // false: only the bounding box was readable
    };

    // A slot number for this car name (VehicleScoringInfoV01::mVehicleName),
    // queuing it for the worker if new; -1 when the table is full or the
    // name is empty. Scoring thread only.
    int Lookup(const char* vehicleName);

    // The shape for a slot, or null while it is still being read or when the
    // car's model could not be read.
    const Shape* Get(int slot);

    // An outline of the given kind (0 closed car, 1 prototype, 2 open-wheel)
    // stretched to a half-width/half-length, for cars without a readable
    // model. Fills 'out'.
    void Generic(int kind, float halfWidth, float halfLength, Shape& out);

    void Init();       // plugin start: lets the worker run (again)
    void Shutdown();
}
