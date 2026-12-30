#pragma once

class Renderer;

// "Tyre wear spread" box (a tester asked for the quartile wear plots back,
// 2026-12-02; they had been removed from the tyres box in 26.11.22.8 and
// are now a box of their own). Render thread. Per tyre, the wear per lap of
// every counted lap this session as a box plot (TyreWearStore::
// WearDistribution): the middle half of the laps (the box, q1..q3), the
// median (white bar), whiskers to the furthest normal lap, outliers as
// dots, the last lap as a red dot. All four on one scale. Underneath, the
// worst tyre bigger on its own scale with a dot meant for this lap's wear so
// far (but see the note at 'live' in WearSpread.cpp): green on the median's
// pace, orange over 1.03 times it, red over 1.15 times. Shows once a lap has
// been counted (no in/out laps, no pit visits).
namespace WearSpread
{
    bool Draw(Renderer& renderer, int screenWidth, int screenHeight);
}
