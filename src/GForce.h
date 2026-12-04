#pragma once

class Renderer;
struct TelemInfoV01;

// G-force circle (Micha, SKR Discord 2026-12-02): sideways against
// braking/accelerating force as a dot in rings 1 g apart, the last second as
// a fading trail, and the up/down force as a bar at the side. From the
// player's telemetry mLocalAccel (m/s^2, car axes: +x left, +y up, +z back),
// shown as the force you feel: braking up, accelerating down, a right-hand
// corner to the left -- as TinyPedal's friction circle (brake-top default).
namespace GForce
{
    void OnTelemetry(const TelemInfoV01& info);   // telemetry callback, player car
    void Clear();
    bool Draw(Renderer& renderer, int screenWidth, int screenHeight);
}
