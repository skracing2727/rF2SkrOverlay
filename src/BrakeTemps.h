#pragma once

class Renderer;
struct TelemInfoV01;

// Brake disc temperature box (2026-11-27). Two rows laid out like the car
// (front, rear; left wheel left, right wheel right), each wheel with up to
// three columns: now, and the min / max of the LAST completed lap. Which
// columns show is picked in the list ([BrakeTemps] ShowNow/ShowMin/ShowMax).
// Numbers are coloured on a gradient blue (cold) -> green (good) ->
// orange (warm) -> red (hot) from the car type's four temperatures (table in
// BrakeTemps.cpp), or the four INI thresholds for a car not in it.
namespace BrakeTemps
{
    void OnTelemetry(const TelemInfoV01& info);   // telemetry thread (player car)
    void Reset();                                 // new session
    bool Draw(Renderer& renderer, int screenWidth, int screenHeight);
}
