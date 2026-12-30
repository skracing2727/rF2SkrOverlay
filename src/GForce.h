#pragma once

class Renderer;
struct TelemInfoV01;

// G-force circle (asked for by a user, 2026-12-02): sideways against
// braking/accelerating force as a dot in rings 1 g apart, the last few seconds
// ([GForce] TrailSeconds, 0.5-10, default 5) as a fading trail, and optionally
// the up/down force as a bar at the side. From the
// player's telemetry mLocalAccel (m/s^2, car axes: +x left, +y up, +z back),
// shown as the force you feel: braking up, accelerating down, a right-hand
// corner to the left -- as TinyPedal's friction circle (brake-top default).
namespace GForce
{
    void OnTelemetry(const TelemInfoV01& info);   // telemetry callback, player car
    // Game callbacks: leaving the car, session end, HUD switched back on.
    void Clear();
    // Render thread, every frame (not throttled).
    bool Draw(Renderer& renderer, int screenWidth, int screenHeight);
}
