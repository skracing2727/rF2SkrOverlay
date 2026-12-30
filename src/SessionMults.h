#pragma once

class Renderer;

// Small "session multipliers" box: the fuel-use and tyre-wear multipliers of
// the session being driven (0x-7x), as rF2 reports them to plugins through
// SetPhysicsOptions (PhysicsOptionsV01::mFuelMult / mTireMult). Online these
// are the server's settings. Grip progression (RealRoad) is not given to
// plugins, so it is not shown. Values: g_fuelMult / g_tireMult
// (RealtimeState.h); "--" until the game has told us.
// Drawing only, render thread. Plugin.cpp stores the two values.
namespace SessionMults
{
    bool Draw(Renderer& renderer, int screenWidth, int screenHeight);
}
