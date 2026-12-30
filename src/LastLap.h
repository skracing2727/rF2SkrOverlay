#pragma once

class Renderer;
struct ScoringInfoV01;

// "LAST LAP" notice (user, 2026-12-03: "many time i am unsure"). In a race,
// as you cross the line onto your last lap: a big banner with a white flag in
// the middle of the screen for [LastLap] ShowSeconds (4), then a small
// "LAST LAP" in its place until you take the flag. No sound.
//
// Your last lap is the one you start once the race leader is on (or past) the
// final lap: a lap limit's last lap, or, in a timed race, after the clock has
// run out and the leader has crossed the line since. Lapped cars follow the
// leader, since everyone finishes when the leader does: in a timed race theirs
// shows once the leader has finished, or is clearly going to before they next
// reach the line.
namespace LastLap
{
    void OnScoring(const ScoringInfoV01& info);   // scoring thread
    void Clear();                                 // session end
    bool Draw(Renderer& renderer, int screenWidth, int screenHeight);   // render thread
}
