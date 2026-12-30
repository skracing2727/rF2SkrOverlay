#pragma once
#include <Windows.h>

// Simple peripheral-vision side indicator: a bar down the left or right edge
// of the screen whenever a car is beside you -- triggered by the condition
// that turns that car's radar blip RED, off the same config values, plus some
// of its own: side offset, closing speed, a short hold, and nothing at all
// while you are in the pit lane. So a red blip does not always light a bar.
// The bar is red: how close the car is shows in its OPACITY (lateral distance)
// and its SHAPE (forward offset leans the fade and the taper toward the end
// the car is at). Two colour options on top: the faded end turns green, and
// the whole bar blinks in another colour when a car is very close.
//
// EVERY triggering car draws its own bar, and they superimpose through normal
// alpha blending -- two cars stacked alongside you on the same side read as
// stronger than one, which is exactly the message. Tracking is per CAR, not
// per side, so each car's contribution fades in and out on its own; a
// per-side "nearest car wins" scheme would both hide the second car entirely
// and pop when the nearest one left and the next took over.
//
// Reads the SAME data the radar does (CarState's interpolated snapshot) and
// applies the SAME pipeline in the same order: elliptical range cull, then
// the fade-alpha cutoff, then the danger window. Two earlier attempts at an
// independent threat calculation both got this wrong -- one skipped the range
// cull entirely (so a car 4m ahead but 30m off to the side, on an adjacent
// piece of track, counted as "alongside"), and one extrapolated opponent
// positions forward from their velocity, which drifted between scoring ticks
// and snapped back at each one, flickering the bar on and off. CarState
// interpolates strictly BETWEEN two real samples, so it cannot overshoot; it
// costs a small delay (0.04-0.3 s, see CarState.h), which is a far better
// trade than a warning that false-fires.
//
// Everything runs in Draw() on the render thread, exactly like the radar,
// from the same per-frame CarState snapshot the radar draws from (Overlay.cpp
// reads it once and hands it to both) -- so nothing here needs a lock or the
// scoring/telemetry callbacks at all.
class Renderer;
struct CarSnapshot;

class ProximityHue
{
public:
    void Draw(Renderer& renderer, int screenWidth, int screenHeight, const CarSnapshot& cars);

    // Layout mode's "Side bars" panel: width, opacity, too-close range and
    // blink rate sliders. The bars are welded to the screen edges, so they
    // are not a Layout box that can be moved. Poll reads the mouse against
    // the panel drawn in the last frame; call it every frame, before
    // Layout::Poll. Draw goes after every box and Layout::Draw (and after the
    // track map's controls, which it keeps clear of): it starts a top layer
    // of its own. Values go to the INI on release.
    void PollLayoutControls(int screenWidth, int screenHeight, HWND hwnd);
    void DrawLayoutControls(Renderer& renderer, int screenWidth, int screenHeight);

private:
    void PlaceControls(int screenWidth, int screenHeight);
    int m_dragSlider = -1;                 // the slider held, -1 = none
    bool m_controlsPrevButtonDown = false;
    bool m_panelLive = false;              // drawn in the last frame
    float m_panelCx = 0.0f, m_panelCy = 0.0f;
    int m_panelScreenW = 0, m_panelScreenH = 0;   // the screen it was placed on
    ULONGLONG m_panelPlacedMs = 0;

    // One car's contribution to the bars. Slots persist across frames so the
    // fade is continuous; a slot lives on past the car leaving the danger
    // window, still drawing, until its fade reaches zero.
    //
    // The last known position is held per slot so a contribution that is
    // fading OUT keeps the opacity and shape it had when the car left,
    // instead of snapping to some default for its final few frames.
    struct Contribution
    {
        long id = -1;              // -1 = free slot
        bool onLeft = false;
        float fade = 0.0f;         // 0 = fully hidden, 1 = fully shown
        double lateralM = 0.0;     // drives the base opacity
        double forwardM = 0.0;     // drives the top/bottom fade AND taper
        // QPC time (s) the car last passed the alongside test: the bar is
        // held lit for a short moment after that, so one noisy frame does not
        // clear it (CrewChief review 2026-11-24).
        double lastSeenS = -1.0;
    };

    // Comfortably past the handful of cars that can physically fit inside the
    // danger window at once; extras are simply not tracked.
    static const int kMaxContributions = 16;
    Contribution m_contributions[kMaxContributions];

    LARGE_INTEGER m_lastDrawTime = {};
    LARGE_INTEGER m_freq = {};
};

extern ProximityHue g_proximityHue;
