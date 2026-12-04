#pragma once

class Renderer;

// "Tyre wear spread" box (Micha asked for the quartile wear item back,
// SKR Discord 2026-12-02; the plots had been removed from the tyres box in
// 26.11.22.8 and are now a box of their own). Per tyre, the wear per lap of
// every counted lap this session as a box plot (TyreWearStore::
// WearDistribution): the middle half of the laps (the box, q1..q3), the
// median (white bar), whiskers to the furthest normal lap, outliers as
// dots, the last lap as a red dot. All four on one scale. Underneath, the
// worst tyre bigger on its own scale with this lap's wear so far as a
// moving dot: green on the median's pace, orange a little over, red well
// over. Shows once a lap has been counted (no in/out laps, no pit visits).
namespace WearSpread
{
    bool Draw(Renderer& renderer, int screenWidth, int screenHeight);
}
