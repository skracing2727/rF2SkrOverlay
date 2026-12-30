#pragma once

class Renderer;
struct ScoringInfoV01;

// "LAST LAP" notice (user, 2026-12-03: "many time i am unsure"). In a race,
// as you cross the line onto your last lap: a big banner with a white flag in
// the middle of the screen for [LastLap] ShowSeconds (4), then a small
// "LAST LAP" in its place until you take the flag. No sound.
//
// Which lap is the last:
// - Lap limit: the one you start once the leader has done all but one lap.
// - Timed race: the lap the leader is on when the clock runs out is the last
//   one. You are on yours once you have done as many laps as the leader had
//   then; it shows at once, also in the middle of a lap.
// - Lapped in a timed race: you never reach that count, but everyone finishes
//   when the leader does. It shows once the leader has finished, or is clearly
//   going to before you next reach the line (it goes away if you get there
//   first after all).
// Known limit: in a lap-limited race a slower car can miss it.
//
// OnScoring must run after FuelStore's, whose prediction it uses.
namespace LastLap
{
    void OnScoring(const ScoringInfoV01& info);   // scoring thread
    void Clear();                                 // session end
    bool Draw(Renderer& renderer, int screenWidth, int screenHeight);   // render thread
}
