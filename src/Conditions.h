#pragma once

struct ScoringInfoV01;
struct TelemInfoV01;
class Renderer;

// Track conditions box for mixed-weather races: track / air temperature,
// rain now, racing-line wetness (driest / average / wettest) and which way
// each is heading, plus a slicks / wets call. The crossover is set by
// [Conditions] WetsAtWetness (default 20% average racing-line wetness).
// All of that comes from ScoringInfoV01 (mTrackTemp, mAmbientTemp, mRaining,
// m*PathWetness). Below it, up to two rows of forecast tiles: rF2's own
// forecast and a real one, both fetched by Weather.cpp.
// Nothing on disk; the short history for the trends is kept in memory. A
// mutex guards what the two threads share.
namespace Conditions
{
    void OnScoring(const ScoringInfoV01& info);   // scoring thread, ~5 Hz
    void Reset();
    // Render thread; rebuilt at ~5 Hz, replayed in between.
    bool Draw(Renderer& renderer, int screenWidth, int screenHeight);
}
