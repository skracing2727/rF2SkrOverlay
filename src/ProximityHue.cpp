// The bars at the screen's sides for cars beside you: see ProximityHue.h.
#include "ProximityHue.h"
#include "Renderer.h"
#include "CarState.h"
#include "Config.h"
#include "Layout.h"
#include "LayoutSpot.h"
#include "TrackMap.h"
#include "Log.h"
#include <cmath>
#include <cstdio>
#include <algorithm>

namespace
{
    // Side offset (m) needed to light a bar, and to keep one lit (review F134).
    const double kSideOnM = 0.9;
    const double kSideHoldM = 0.5;
}

ProximityHue g_proximityHue;

// Every knob below lives in RadarConfig (the [Radar] section of the INI), so
// the whole look of the bars can be tuned without a rebuild. WHICH cars can
// trigger a bar comes from the Danger*Meters window shared with the red radar
// blips; Draw() adds a few conditions of its own to that.
namespace
{
    // Lateral distance drives the bar's base opacity. At/inside sideBarNearM
    // it is at full strength; at the far end it is faint but still clearly
    // present. The FAR anchor is deliberately not its own setting: it is
    // dangerLateralM, the same value that decides whether the car counts at
    // all, so the bar is always exactly at its faint end the moment it
    // appears and the ramp can never be anchored outside its own activation
    // range.
    float BarAlpha(const RadarConfig& cfg, double lateralAbsM)
    {
        const double nearAtM = cfg.sideBarNearM;
        const double farAtM = cfg.dangerLateralM;

        // At or inside the near anchor, or a degenerate config with the far
        // anchor pulled inside the near one: flat full strength.
        if (lateralAbsM <= nearAtM || farAtM <= nearAtM)
            return cfg.sideBarAlphaNear;
        if (lateralAbsM >= farAtM)
            return cfg.sideBarAlphaFar;

        const double t = (lateralAbsM - nearAtM) / (farAtM - nearAtM); // 0 near, 1 far
        return cfg.sideBarAlphaNear
             + static_cast<float>(t) * (cfg.sideBarAlphaFar - cfg.sideBarAlphaNear);
    }

    // Maps the car's forward offset onto a top/bottom bias, so the bar is
    // strongest at the end of the screen the car actually is: ahead of you
    // weights the TOP, behind you weights the BOTTOM, and level with you
    // leaves it even. Both the alpha and the width come off the SAME pair of
    // dim factors, so the fade and the taper always lean the same way by the
    // same amount. Normalised against the same window that decides whether
    // the car counts at all, so the extremes of the shape line up exactly
    // with the extremes of the activation zone.
    // dimTop/dimBottom (0 = this end at full strength, 1 = this end fully
    // tapered away) are handed back raw, ungated by sideBarVerticalEndFade,
    // so callers that want to key something OTHER than alpha off "how far
    // into the taper is this end" -- e.g. the fade-to-green colour blend --
    // get the full 0..1 range regardless of how strongly the alpha itself
    // is configured to fade.
    void BarVerticalShape(const RadarConfig& cfg, double forwardM,
                          float baseAlpha,
                          float& aTop, float& aBottom,
                          float& wTop, float& wBottom,
                          float& dimTop, float& dimBottom)
    {
        const double aheadLimitM = cfg.dangerAheadM;
        const double behindLimitM = cfg.dangerBehindM;

        double n = 0.0;
        if (forwardM > 0.0 && aheadLimitM > 0.0)
            n = forwardM / aheadLimitM;       // 0 .. +1 ahead
        else if (forwardM < 0.0 && behindLimitM > 0.0)
            n = forwardM / behindLimitM;      // 0 .. -1 behind
        if (n > 1.0) n = 1.0;
        if (n < -1.0) n = -1.0;

        const float ahead = static_cast<float>(n);
        dimTop = (ahead < 0.0f) ? -ahead : 0.0f;    // car behind -> dim the top
        dimBottom = (ahead > 0.0f) ? ahead : 0.0f;  // car ahead  -> dim the bottom
        // Gamma bends the curve so a MODEST offset already produces an
        // obvious lean; left linear, a third of the way up the window dims
        // the far end by only a third, which across a 2160px bar is
        // near-invisible.
        const float gamma = cfg.sideBarVerticalFadeGamma;
        if (dimTop > 0.0f) dimTop = powf(dimTop, gamma);
        if (dimBottom > 0.0f) dimBottom = powf(dimBottom, gamma);

        aTop = baseAlpha * (1.0f - cfg.sideBarVerticalEndFade * dimTop);
        aBottom = baseAlpha * (1.0f - cfg.sideBarVerticalEndFade * dimBottom);
        wTop = 1.0f - cfg.sideBarWidthEndTaper * dimTop;
        wBottom = 1.0f - cfg.sideBarWidthEndTaper * dimBottom;
    }

    void LerpColor(float r0, float g0, float b0, float r1, float g1, float b1, float t,
                   float& r, float& g, float& b)
    {
        r = r0 + (r1 - r0) * t;
        g = g0 + (g1 - g0) * t;
        b = b0 + (b1 - b0) * t;
    }

    void AdvanceFade(const RadarConfig& cfg, float& fade, bool active, float dt)
    {
        const float seconds = active ? cfg.sideBarFadeInSeconds : cfg.sideBarFadeOutSeconds;
        // A zero or negative time means "instant" rather than a divide by zero.
        const float rate = (seconds > 0.0001f) ? (1.0f / seconds) : 1.0e9f;
        const float target = active ? 1.0f : 0.0f;
        if (fade < target)
        {
            fade += rate * dt;
            if (fade > target) fade = target;
        }
        else if (fade > target)
        {
            fade -= rate * dt;
            if (fade < target) fade = target;
        }
    }
}

void ProximityHue::Draw(Renderer& renderer, int screenWidth, int screenHeight, const CarSnapshot& snap)
{
    const RadarConfig& cfg = g_radarConfig;

    const CarPos* cars = snap.cars;
    const double playerHeading = snap.playerHeading;
    const bool hasPlayer = snap.hasPlayer;
    const int count = snap.count;

    const CarPos* player = nullptr;
    for (int i = 0; i < count; ++i)
    {
        if (cars[i].isPlayer) { player = &cars[i]; break; }
    }

    // No usable car data (not on track, between sessions). Drop everything so
    // the next session starts clean rather than resuming half-faded bars.
    if (count == 0 || !hasPlayer || !player)
    {
        for (int i = 0; i < kMaxContributions; ++i)
            m_contributions[i] = Contribution();
        m_lastDrawTime.QuadPart = 0;
        return;
    }

    // Draw is skipped outside realtime, so the slots freeze as they were.
    // After a gap (monitor, garage, session change) drop them rather than
    // fading a stale bar out with no car near (review F371).
    if (m_freq.QuadPart == 0)
        QueryPerformanceFrequency(&m_freq);
    {
        LARGE_INTEGER t;
        QueryPerformanceCounter(&t);
        if (m_lastDrawTime.QuadPart != 0 && m_freq.QuadPart != 0 &&
            static_cast<double>(t.QuadPart - m_lastDrawTime.QuadPart) / static_cast<double>(m_freq.QuadPart) > 0.5)
        {
            for (int k = 0; k < kMaxContributions; ++k)
                m_contributions[k] = Contribution();
            m_lastDrawTime.QuadPart = 0;
        }
    }

    const double cosH = cos(-playerHeading);
    const double sinH = sin(-playerHeading);

    // Which tracked slots the danger test found again THIS frame. Anything
    // not marked is fading out (its car left the window, or vanished from the
    // snapshot entirely).
    bool stillActive[kMaxContributions] = {};

    // In the garage or anywhere in the pit lane: nothing is "alongside" in a
    // way that needs a warning (review F129; was only when stopped in the
    // box, now the whole pit lane like CrewChief's spotter -- CrewChief
    // review 2026-11-24). Existing bars fade out.
    const bool playerParked = player->inGarage || player->inPits;

    // Now, in seconds, for the short hold before a side is cleared.
    double nowS = 0.0;
    {
        LARGE_INTEGER t;
        QueryPerformanceCounter(&t);
        if (m_freq.QuadPart != 0)
            nowS = static_cast<double>(t.QuadPart) / static_cast<double>(m_freq.QuadPart);
    }

    // Deliberately mirrors the per-car steps of DrawRadar() (Overlay.cpp). If
    // that one's range/fade/danger rules change, change these to match, so
    // the bars keep to the red blips. The extra conditions here (side offset,
    // closing speed, holds, whole pit lane) are on purpose.
    for (int i = 0; i < count && !playerParked; ++i)
    {
        if (cars[i].isPlayer)
            continue;
        // Garage cars, and pit-lane cars not moving with you, are not traffic (review F129).
        // A negative lap distance means the game has no real position for the
        // car yet (CrewChief review 2026-11-24).
        if (cars[i].inGarage || cars[i].lapDist < 0.0)
            continue;
        if (cars[i].inPits && fabsf(cars[i].speedMps - player->speedMps) >= 8.0f)
            continue;

        const double dx = cars[i].x - player->x;
        const double dz = cars[i].z - player->z;

        // Rotate world delta into player-forward-up radar space.
        const double relX = dx * cosH - dz * sinH;
        const double relZ = dx * sinH + dz * cosH;
        const double lateral = -relX;  // +ve = to the player's right
        const double forward = -relZ;  // +ve = ahead of the player

        // Elliptical range cull -- without this, "alongside" below has no
        // lateral bound at all and fires for cars on a completely different
        // part of the track that merely happen to be level with you.
        const double longRange = (forward >= 0.0) ? cfg.rangeForwardM : cfg.rangeRearM;
        const double nx = lateral / cfg.rangeSideM;
        const double nz = forward / longRange;
        const double edgeDist = sqrt(nx * nx + nz * nz);
        if (edgeDist > 1.0)
            continue;

        // A blip faded to nothing at the radar's edge isn't visibly red
        // either, so it shouldn't light the bar.
        double alpha = 1.0;
        if (edgeDist > cfg.fadeStartFraction)
        {
            const double t = (edgeDist - cfg.fadeStartFraction) / (1.0 - cfg.fadeStartFraction);
            alpha = 1.0 - t;
            alpha = alpha * alpha * (3.0 - 2.0 * alpha);
        }
        if (alpha <= 0.004)
            continue;

        // Whether this car already has a lit bar: decides the hysteresis
        // below and the side hold further down.
        const long carId = cars[i].id;
        int prev = -1;
        for (int s = 0; s < kMaxContributions; ++s)
            if (m_contributions[s].id == carId) { prev = s; break; }
        const bool wasLit = prev >= 0 && m_contributions[prev].fade > 0.0f;

        // The same test DrawRadar uses for a red blip, off the same config
        // values. One difference: a car already alongside keeps its bar until
        // it is 0.5 m beyond the front/back of the window, so a car hovering
        // on the edge does not flicker it (CrewChief review 2026-11-24, after
        // CrewChief's NoisyCartesianCoordinateSpotter length hysteresis).
        const double lenHyst = wasLit ? 0.5 : 0.0;
        const bool inLongitudinalWindow =
            (forward <= cfg.dangerAheadM + lenHyst) && (forward >= -(cfg.dangerBehindM + lenHyst));
        const bool lateralOverlap = fabs(lateral) <= cfg.dangerLateralM;
        const bool danger = inLongitudinalWindow && lateralOverlap;

        if (!danger)
            continue;

        // A moving car heading more than ~75 degrees off your heading is going
        // the other way or crossing (bridge, other leg of a hairpin), not
        // alongside (review F131). Slow/spun cars still count.
        if (cars[i].speedMps > 5.0f)
        {
            double dh = fmod(fabs(cars[i].heading - playerHeading), 6.283185307179586);
            if (dh > 3.141592653589793) dh = 6.283185307179586 - dh;
            if (dh > 1.309)
                continue;
        }

        // A car nose-to-tail is not "alongside": it needs some side offset to
        // light a bar, and once lit it keeps its side until it is clearly
        // across, so a weaving car behind does not flip the bar (review F134).
        if (fabs(lateral) < (wasLit ? kSideHoldM : kSideOnM))
            continue;

        // A car closing or dropping back faster than this is flashing past,
        // not running alongside: it does not start a bar, though one already
        // lit is kept (CrewChief review 2026-11-24, CrewChief's
        // max_closing_speed_for_spotter).
        if (!wasLit && cfg.sideBarMaxClosingSpeedMps > 0.0f
            && fabsf(cars[i].speedMps - player->speedMps) > cfg.sideBarMaxClosingSpeedMps)
            continue;

        // Every triggering car gets its own tracked slot, matched by car id
        // so its fade survives across frames. Cars are NOT merged per side:
        // their bars superimpose at draw time, so two cars alongside read
        // stronger than one.
        int slot = -1;
        int firstFree = -1;
        for (int s = 0; s < kMaxContributions; ++s)
        {
            if (m_contributions[s].id == cars[i].id) { slot = s; break; }
            if (firstFree < 0 && m_contributions[s].id < 0) firstFree = s;
        }
        if (slot < 0) slot = firstFree;
        if (slot < 0)
            continue;   // more simultaneous threats than slots; ignore extras

        Contribution& c = m_contributions[slot];
        if (c.id != cars[i].id)
        {
            c = Contribution();       // reusing a free slot: start from zero fade
            c.id = cars[i].id;
        }
        if (!wasLit || fabs(lateral) >= kSideOnM)
            c.onLeft = lateral < 0.0;
        c.lateralM = fabs(lateral);
        c.forwardM = forward;
        c.lastSeenS = nowS;
        stillActive[slot] = true;
    }

    // Lighting is immediate, clearing waits 150 ms: a car that drops out of
    // the test for a frame or two (noisy positions) keeps its bar, at its
    // last position (CrewChief review 2026-11-24). Not in the pit lane or
    // garage, where bars go straight away.
    if (!playerParked && nowS > 0.0)
        for (int s = 0; s < kMaxContributions; ++s)
        {
            const Contribution& c = m_contributions[s];
            if (c.id >= 0 && !stillActive[s] && c.fade > 0.0f && c.lastSeenS >= 0.0
                && nowS - c.lastSeenS < 0.15)
                stillActive[s] = true;
        }

    // Frame delta for the fade. Clamped so a hitch, a pause, or the first
    // call after the overlay was hidden can't jump the fade in one step.
    if (m_freq.QuadPart == 0)
        QueryPerformanceFrequency(&m_freq);
    LARGE_INTEGER nowTicks;
    QueryPerformanceCounter(&nowTicks);
    float dt = 0.0f;
    if (m_lastDrawTime.QuadPart != 0 && m_freq.QuadPart != 0)
    {
        dt = static_cast<float>(static_cast<double>(nowTicks.QuadPart - m_lastDrawTime.QuadPart)
                                / static_cast<double>(m_freq.QuadPart));
        if (dt < 0.0f) dt = 0.0f;
        if (dt > 0.1f) dt = 0.1f;
    }
    m_lastDrawTime = nowTicks;

    const float barW = cfg.sideBarWidthFraction * cfg.sideBarScale * screenWidth;
    const float screenH = static_cast<float>(screenHeight);
    const float edge = static_cast<float>(screenWidth);
    const float innerAlpha = cfg.sideBarInnerEdgeAlpha;

    // Each tracked car draws its own bar; they superimpose through the
    // renderer's normal alpha blending, so overlapping bars compound rather
    // than one masking another.
    //
    // Position is only refreshed while the car is still triggering (the loop
    // above), so a contribution that is fading OUT keeps the opacity and
    // shape it had when the car left instead of snapping.
    //
    // Each bar stays welded to the screen edge; it is the INNER edge that
    // moves, so the taper eats into the screen rather than pulling the bar
    // away from the periphery where it needs to be seen. Horizontally it is
    // solid at the screen edge and fades to nothing at the inner edge, so
    // there is no hard vertical line cutting across the view -- it just
    // dissolves. innerAlpha (INI SideBarInnerEdgeAlpha) is the multiplier
    // applied at that inner edge; the outer edge always keeps the full value.
    for (int s = 0; s < kMaxContributions; ++s)
    {
        Contribution& c = m_contributions[s];
        if (c.id < 0)
            continue;

        AdvanceFade(cfg, c.fade, stillActive[s], dt);
        if (c.fade <= 0.001f && !stillActive[s])
        {
            c = Contribution();   // fully faded out: release the slot
            continue;
        }

        // "Too close" blink: independent of whichever rule decided this car
        // is triggering the bar at all (that's already baked into c.fade/
        // c.lateralM by this point) -- swaps the WHOLE bar's colour between
        // its normal colour and the flash colour, rather than dimming it, so
        // it reads as a full-bar alert rather than a fade -- this overrides
        // the fade-to-green shading below entirely rather than blending with
        // it, on the same reasoning: an alert should read as one flat alarm
        // colour, not a gradient. Phase comes off the real clock rather than
        // a per-contribution timer, so multiple cars flashing at once stay
        // in sync with each other.
        bool tooCloseFlashOn = false;
        float flashR = 0.0f, flashG = 0.0f, flashB = 0.0f;
        if (cfg.sideBarTooCloseFlashEnabled && stillActive[s] && c.lateralM < cfg.sideBarTooCloseMeters
            && cfg.sideBarTooCloseFlashHz > 0.01f && m_freq.QuadPart != 0)
        {
            const double nowSeconds = static_cast<double>(nowTicks.QuadPart) / static_cast<double>(m_freq.QuadPart);
            const double period = 1.0 / static_cast<double>(cfg.sideBarTooCloseFlashHz);
            const double phase = fmod(nowSeconds, period) / period; // 0..1
            if (phase >= 0.5)
            {
                tooCloseFlashOn = true;
                flashR = cfg.sideBarTooCloseFlashR;
                flashG = cfg.sideBarTooCloseFlashG;
                flashB = cfg.sideBarTooCloseFlashB;
            }
        }

        float aTop, aBottom, wTop, wBottom, dimTop, dimBottom;
        BarVerticalShape(cfg, c.forwardM, BarAlpha(cfg, c.lateralM) * c.fade * cfg.sideBarOpacityMultiplier,
                         aTop, aBottom, wTop, wBottom, dimTop, dimBottom);

        if (c.onLeft) renderer.NoteArea(0.0f, 0.0f, barW, screenH, "#sidebar");
        else renderer.NoteArea(edge - barW, 0.0f, edge, screenH, "#sidebar");

        if (tooCloseFlashOn || !cfg.sideBarFadeToGreenEnabled)
        {
            // Flat single colour across the whole bar -- either the alert
            // override above, or fade-to-green turned off entirely.
            const float barR = tooCloseFlashOn ? flashR : cfg.sideBarR;
            const float barG = tooCloseFlashOn ? flashG : cfg.sideBarG;
            const float barB = tooCloseFlashOn ? flashB : cfg.sideBarB;
            if (c.onLeft)
            {
                renderer.AddGradientQuad(0.0f, barW * wTop,
                                         0.0f, barW * wBottom,
                                         0.0f, screenH,
                                         barR, barG, barB,
                                         aTop, aTop * innerAlpha,
                                         aBottom, aBottom * innerAlpha);
            }
            else
            {
                renderer.AddGradientQuad(edge - barW * wTop, edge,
                                         edge - barW * wBottom, edge,
                                         0.0f, screenH,
                                         barR, barG, barB,
                                         aTop * innerAlpha, aTop,
                                         aBottom * innerAlpha, aBottom);
            }
            continue;
        }

        // Fade-to-green: this is a SPATIAL effect, not a temporal one -- it
        // rides the same top/bottom lean that BarVerticalShape already
        // computes from the car's forward offset. Dead alongside (forwardM
        // ~ 0), dimTop and dimBottom are both ~0, so the whole bar is one
        // uniform colour; as the car drifts ahead or behind, the end that
        // BarVerticalShape is tapering away also shifts toward green, so the
        // "this end is fading" cue is colour AND opacity together, and the
        // still-solid end (where the car actually is) stays pure red.
        //
        // AddGradientQuad only takes one flat colour per call, so a true
        // colour gradient needs the bar sliced into stacked segments, each
        // with its own colour interpolated at its own dim fraction; more
        // segments would read smoother but cost more quads for no visible
        // gain at typical bar heights.
        const int kFadeSegments = 20;
        for (int seg = 0; seg < kFadeSegments; ++seg)
        {
            const float f0 = static_cast<float>(seg) / kFadeSegments;
            const float f1 = static_cast<float>(seg + 1) / kFadeSegments;
            const float a0 = aTop + (aBottom - aTop) * f0;
            const float a1 = aTop + (aBottom - aTop) * f1;
            const float w0 = wTop + (wBottom - wTop) * f0;
            const float w1 = wTop + (wBottom - wTop) * f1;
            const float dim0 = dimTop + (dimBottom - dimTop) * f0;
            const float dim1 = dimTop + (dimBottom - dimTop) * f1;
            const float dimSeg = (dim0 + dim1) * 0.5f;

            float segR, segG, segB;
            LerpColor(cfg.sideBarR, cfg.sideBarG, cfg.sideBarB,
                      cfg.sideBarFadeToGreenR, cfg.sideBarFadeToGreenG, cfg.sideBarFadeToGreenB,
                      dimSeg, segR, segG, segB);

            const float y0 = screenH * f0;
            const float y1 = screenH * f1;
            if (c.onLeft)
            {
                renderer.AddGradientQuad(0.0f, barW * w0,
                                         0.0f, barW * w1,
                                         y0, y1,
                                         segR, segG, segB,
                                         a0, a0 * innerAlpha,
                                         a1, a1 * innerAlpha);
            }
            else
            {
                renderer.AddGradientQuad(edge - barW * w0, edge,
                                         edge - barW * w1, edge,
                                         y0, y1,
                                         segR, segG, segB,
                                         a0 * innerAlpha, a0,
                                         a1 * innerAlpha, a1);
            }
        }
    }
}

namespace
{
    float ClampF(float v, float lo, float hi) { return v < lo ? lo : (v > hi ? hi : v); }

    // The four sliders of the "Side bars" panel. All are ABSOLUTE: the knob's
    // place on the track is the value, so it is always reachable.
    struct BarSlider { const char* name; const char* key; float* value; float lo, hi; };
    void BarSliders(RadarConfig& cfg, BarSlider (&out)[4])
    {
        // Bar width on screen is sideBarWidthFraction * sideBarScale * screenWidth,
        // so the minimum scale is derived rather than a flat constant -- this way
        // "5% of screen width" stays true as the actual floor regardless of
        // whatever sideBarWidthFraction the INI's base width happens to be.
        const float minScale = (cfg.sideBarWidthFraction > 0.0001f) ? (0.05f / cfg.sideBarWidthFraction) : 0.05f;
        out[0] = { "Bar width", "SideBarScale", &cfg.sideBarScale, minScale, 3.0f };
        out[1] = { "Bar opacity", "SideBarOpacityMultiplier", &cfg.sideBarOpacityMultiplier, 0.1f, 2.0f };
        // INI maxima clamped so the ranges can never be empty or inverted (review F405).
        out[2] = { "Too-close range", "SideBarTooCloseMeters", &cfg.sideBarTooCloseMeters,
                   0.0f, (std::max)(cfg.sideBarTooCloseMetersMax, 0.5f) };
        out[3] = { "Blink rate", "SideBarTooCloseFlashHz", &cfg.sideBarTooCloseFlashHz,
                   1.0f, (std::max)(cfg.sideBarTooCloseFlashHzMax, 1.5f) };
    }

    // The panel's layout, in 2160p units from its top-left corner.
    const float kPanelW = 460.0f, kPanelH = 396.0f;
    const float kPadX = 28.0f, kTitleY = 18.0f, kRowY = 72.0f, kRowH = 78.0f, kTrackY = 50.0f, kKnobR = 12.0f;
}

void ProximityHue::PollLayoutControls(int screenWidth, int screenHeight, HWND hwnd)
{
    const bool active = Layout::Active();
    const bool live = active && m_panelLive;
    m_panelLive = false;   // until it is drawn again

    float cx = 0.0f, cy = 0.0f;
    const bool buttonDown = active && Layout::CursorPosition(hwnd, screenWidth, screenHeight, cx, cy)
                         && (GetAsyncKeyState(VK_LBUTTON) & 0x8000) != 0;
    const bool clickEdge = buttonDown && !m_controlsPrevButtonDown;
    m_controlsPrevButtonDown = buttonDown;

    BarSlider sliders[4];
    BarSliders(g_radarConfig, sliders);
    if (m_dragSlider >= 0 && (!buttonDown || !live))
    {
        // Saved once, on release.
        const BarSlider& s = sliders[m_dragSlider];
        m_dragSlider = -1;
        if (!Config::WriteFloat("Radar", s.key, *s.value))
            Log::Write("ProximityHue: failed to write [Radar] %s to the INI", s.key);
    }
    if (!live || !buttonDown)
        return;

    const float ui = static_cast<float>(screenHeight) / 2160.0f;
    const float x = (cx - m_panelCx) / ui + kPanelW * 0.5f;   // in the panel's own units
    const float y = (cy - m_panelCy) / ui + kPanelH * 0.5f;
    if (clickEdge && x >= 0.0f && x <= kPanelW && y >= 0.0f && y <= kPanelH)
    {
        // Anywhere on the panel: Layout must not also drag a box under it (review F132).
        Layout::ClaimPress();
        for (int i = 0; i < 4; ++i)
            if (x >= kPadX - kKnobR && x <= kPanelW - kPadX + kKnobR
                && fabsf(y - (kRowY + i * kRowH + kTrackY)) <= kKnobR * 1.5f)
                m_dragSlider = i;
    }
    if (m_dragSlider >= 0)
    {
        const BarSlider& s = sliders[m_dragSlider];
        *s.value = s.lo + ClampF((x - kPadX) / (kPanelW - 2.0f * kPadX), 0.0f, 1.0f) * (s.hi - s.lo);
    }
}

// Finds the panel a place: the free spot nearest its usual one (right of the
// middle), else the spot that covers least. It keeps its place until a box
// comes to lie under it.
void ProximityHue::PlaceControls(int screenWidth, int screenHeight)
{
    const float ui = static_cast<float>(screenHeight) / 2160.0f;
    const float halfW = kPanelW * 0.5f * ui, halfH = kPanelH * 0.5f * ui;
    float mx = 0.0f, my = 0.0f, mw = 0.0f, mh = 0.0f;
    const bool map = TrackMap::LayoutControlsBox(mx, my, mw, mh);
    auto covered = [&](float x, float y)
    {
        float sum = LayoutOverlap(x, y, halfW, halfH, ui, nullptr);
        if (map)
        {
            const float w = halfW + mw - fabsf(x - mx), h = halfH + mh - fabsf(y - my);
            if (w > 0.0f && h > 0.0f) sum += w * h;
        }
        return sum;
    };

    const bool placed = m_panelScreenW == screenWidth && m_panelScreenH == screenHeight;
    const ULONGLONG now = GetTickCount64();
    if (placed && (m_controlsPrevButtonDown || now - m_panelPlacedMs < 500 || covered(m_panelCx, m_panelCy) <= 0.0f))
        return;
    m_panelPlacedMs = now;
    m_panelScreenW = screenWidth;
    m_panelScreenH = screenHeight;

    const float homeX = screenWidth * 0.785f, homeY = screenHeight * 0.5f;
    m_panelCx = homeX;
    m_panelCy = homeY;
    float best = covered(homeX, homeY), bestDist = 0.0f;
    if (best <= 0.0f)
        return;
    const float step = 60.0f * ui, edge = 8.0f * ui;
    for (float y = halfH + edge; y <= screenHeight - halfH - edge; y += step)
        for (float x = halfW + edge; x <= screenWidth - halfW - edge; x += step)
        {
            const float over = covered(x, y), dist = hypotf(x - homeX, y - homeY);
            if (over < best || (over == best && dist < bestDist)) { best = over; bestDist = dist; m_panelCx = x; m_panelCy = y; }
        }
}

void ProximityHue::DrawLayoutControls(Renderer& renderer, int screenWidth, int screenHeight)
{
    if (!Layout::Active())
        return;
    PlaceControls(screenWidth, screenHeight);
    m_panelLive = true;

    RadarConfig& cfg = g_radarConfig;
    BarSlider sliders[4];
    BarSliders(cfg, sliders);
    char values[4][16];
    sprintf_s(values[0], "%.0f%%", ClampF(cfg.sideBarScale * cfg.sideBarWidthFraction, 0.0f, 9.0f) * 100.0f);   // of the screen's width
    sprintf_s(values[1], "%.0f%%", ClampF(cfg.sideBarOpacityMultiplier, 0.0f, 99.0f) * 100.0f);
    sprintf_s(values[2], "%.1f m", ClampF(cfg.sideBarTooCloseMeters, 0.0f, 999.0f));
    sprintf_s(values[3], "%.1f Hz", ClampF(cfg.sideBarTooCloseFlashHz, 0.0f, 999.0f));

    const float ui = static_cast<float>(screenHeight) / 2160.0f;
    const float left = m_panelCx - kPanelW * 0.5f * ui, top = m_panelCy - kPanelH * 0.5f * ui;
    const float x0 = left + kPadX * ui, x1 = left + (kPanelW - kPadX) * ui;
    const float titlePx = 36.0f * ui, textPx = 30.0f * ui, knobR = kKnobR * ui;

    renderer.BeginTopLayer();
    const bool hadBg = renderer.TextBackgroundEnabled();
    renderer.SetTextBackground(false);
    renderer.AddFilledRoundedRect(m_panelCx, m_panelCy, kPanelW * 0.5f * ui, kPanelH * 0.5f * ui, 10.0f * ui, 0.0f,
                                  0.05f, 0.06f, 0.08f, 0.92f);
    renderer.AddText(m_panelCx, top + kTitleY * ui, "Side bars", titlePx, 1.0f, 0.85f, 0.2f, 1.0f, Renderer::HAlign::Center);
    for (int i = 0; i < 4; ++i)
    {
        const BarSlider& s = sliders[i];
        const float rowTop = top + (kRowY + i * kRowH) * ui, trackY = rowTop + kTrackY * ui;
        renderer.AddText(x0, rowTop, s.name, textPx, 1.0f, 1.0f, 1.0f, 0.9f);
        renderer.AddText(x1, rowTop, values[i], textPx, 1.0f, 1.0f, 1.0f, 0.9f, Renderer::HAlign::Right);
        renderer.AddFilledRoundedRect((x0 + x1) * 0.5f, trackY, (x1 - x0) * 0.5f, 5.0f * ui, 5.0f * ui, 0.0f, 1.0f, 1.0f, 1.0f, 0.35f);
        renderer.AddFilledCircle(x0 + ClampF((*s.value - s.lo) / (s.hi - s.lo), 0.0f, 1.0f) * (x1 - x0), trackY, knobR,
                                 1.0f, 0.85f, 0.2f, m_dragSlider == i ? 1.0f : 0.9f);
    }
    renderer.SetTextBackground(hadBg);
}
