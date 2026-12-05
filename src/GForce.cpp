#include "GForce.h"
#include "InternalsPlugin.hpp"
#include "Renderer.h"
#include "Config.h"
#include "Layout.h"
#include <Windows.h>
#include <algorithm>
#include <cmath>
#include <cstdio>

namespace
{
    const double kG = 9.80665;
    // Trail: one point every 1/25 s, up to 10 s kept ([GForce] TrailSeconds
    // picks how much is drawn, default 5).
    const int kTrail = 250;
    const double kTrailStep = 1.0 / 25.0;

    struct Shared
    {
        float lat = 0, lon = 0, vert = 0;    // g, as felt: lat + = right, lon + = braking, vert + = pressed down
        float trailX[kTrail] = {}, trailY[kTrail] = {};
        int trailHead = 0, trailCount = 0;
        // F1-style peaks: the most g in the current (or last) corner and
        // braking zone, held a few seconds after it ends; 0 = none yet.
        float cornerPeak = 0, brakePeak = 0;
        bool cornerLive = false, brakeLive = false;   // still in that corner / braking zone
        bool valid = false;
    };
    SRWLOCK g_lock = SRWLOCK_INIT;
    Shared g_shared;

    // Telemetry thread only.
    double s_lat = 0, s_lon = 0, s_vert = 0;
    double s_trailClock = 0;
    bool s_have = false;
    // Peak filter (user, 2026-12-03): jumps straight up to any higher value,
    // holds PeakHoldSeconds, then falls at PeakDecayGPerSecond.
    double s_cornerPeak = 0, s_brakePeak = 0, s_cornerHold = 0, s_brakeHold = 0;
    bool s_inCorner = false, s_inBrake = false;   // true = holding (just set)
}

void GForce::OnTelemetry(const TelemInfoV01& info)
{
    // rF2's acceleration jitters with every kerb and gear change: smoothed
    // over about 60 ms so the dot moves rather than shakes.
    double dt = info.mDeltaTime;
    if (!(dt > 0.0) || dt > 0.5) dt = 0.01;
    const double k = 1.0 - exp(-dt / 0.06);
    // Felt force, screen right = +: rF2's +x is the car's left, and in a
    // right-hand corner the acceleration points right (-x) while you are
    // pushed left. (26.12.03.7 had this the wrong way round -- user.)
    const double lat = info.mLocalAccel.x / kG;
    const double lon = info.mLocalAccel.z / kG;         // +z back: braking
    const double vert = info.mLocalAccel.y / kG;        // includes 1 g standing still
    if (!s_have) { s_lat = lat; s_lon = lon; s_vert = vert; s_have = true; }
    s_lat += (lat - s_lat) * k;
    s_lon += (lon - s_lon) * k;
    s_vert += (vert - s_vert) * k;
    s_trailClock += dt;
    const double holdS = g_gForceConfig.peakHoldSeconds > 0.0f ? g_gForceConfig.peakHoldSeconds : 0.0;
    const double decay = g_gForceConfig.peakDecayGPerSecond > 0.01f ? g_gForceConfig.peakDecayGPerSecond : 0.01;
    auto track = [&](double v, bool& holding, double& peak, double& hold)
    {
        if (v >= peak) { peak = v; hold = holdS; }
        else if (hold > 0.0) hold -= dt;
        else peak = (std::max)(v, peak - decay * dt);
        if (peak < 0.0) peak = 0.0;
        holding = hold > 0.0;
    };
    track(fabs(s_lat), s_inCorner, s_cornerPeak, s_cornerHold);
    track(s_lon, s_inBrake, s_brakePeak, s_brakeHold);

    AcquireSRWLockExclusive(&g_lock);
    Shared& s = g_shared;
    s.lat = static_cast<float>(s_lat);
    s.lon = static_cast<float>(s_lon);
    s.vert = static_cast<float>(s_vert);
    s.cornerPeak = static_cast<float>(s_cornerPeak);
    s.brakePeak = static_cast<float>(s_brakePeak);
    s.cornerLive = s_inCorner;
    s.brakeLive = s_inBrake;
    s.valid = true;
    if (s_trailClock >= kTrailStep)
    {
        s_trailClock = 0.0;
        s.trailX[s.trailHead] = s.lat;
        s.trailY[s.trailHead] = s.lon;
        s.trailHead = (s.trailHead + 1) % kTrail;
        if (s.trailCount < kTrail) ++s.trailCount;
    }
    ReleaseSRWLockExclusive(&g_lock);
}

void GForce::Clear()
{
    AcquireSRWLockExclusive(&g_lock);
    g_shared = Shared{};
    ReleaseSRWLockExclusive(&g_lock);
    s_have = false;
    s_cornerPeak = s_brakePeak = s_cornerHold = s_brakeHold = 0.0;
    s_inCorner = s_inBrake = false;
}

bool GForce::Draw(Renderer& renderer, int screenWidth, int screenHeight)
{
    GForceConfig& cfg = g_gForceConfig;
    if (!cfg.enabled) return false;
    Shared s;
    AcquireSRWLockShared(&g_lock);
    s = g_shared;
    ReleaseSRWLockShared(&g_lock);
    if (!s.valid && !Layout::Preview()) return false;

    const float sc = static_cast<float>(screenHeight) / 2160.0f * (cfg.scale > 0.05f ? cfg.scale : 0.05f);
    const float textPx = 24.0f * sc;
    const float pad = 10.0f * sc;
    const float radius = 110.0f * sc;                 // the outer ring
    const float barW = cfg.showVertical ? 14.0f * sc : 0.0f;
    // Wide enough for both peak labels side by side whatever the font
    // (Micha, 2026-12-05: CORNER and BRAKE overlapped with a wide font);
    // the circle is then centred in the spare width.
    const float contentHalfW = radius + pad + (cfg.showVertical ? pad + barW : 0.0f);   // circle, then the optional vertical bar
    const float labelsW = renderer.MeasureText("CORNER 8.8 g", textPx) + renderer.MeasureText("BRAKE 8.8 g", textPx) + 2.0f * pad;
    const float halfW = (std::max)(contentHalfW, labelsW * 0.5f + pad);
    const float halfH = radius + pad + textPx + pad * 0.5f;
    const float cx = screenWidth * cfg.centerXFraction;
    const float cy = screenHeight * cfg.centerYFraction;
    Layout::Register("G-force", "GForce", "CenterXFraction", "CenterYFraction",
                     &cfg.centerXFraction, &cfg.centerYFraction, cx, cy, halfW, halfH, &cfg.scale, "Scale");

    const bool prevBg = renderer.TextBackgroundEnabled();
    renderer.SetTextBackground(false);
    renderer.AddFilledRoundedRect(cx, cy, halfW, halfH, 8.0f * sc, 0.0f, 0.08f, 0.08f, 0.08f, 0.6f);

    const float maxG = cfg.maxG > 0.5f ? cfg.maxG : 0.5f;
    const float ccx = cx - halfW + pad + radius + (halfW - contentHalfW);
    const float ccy = cy - halfH + pad + radius;
    const float px = radius / maxG;                   // pixels per g
    const float th = (std::max)(1.0f, 1.5f * sc);

    // Rings every 1 g (and the outer edge), cross hairs.
    for (int gr = 1; gr <= static_cast<int>(maxG); ++gr)
        renderer.AddRing(ccx, ccy, gr * px - th, gr * px, 0.6f, 0.6f, 0.6f, 0.45f, 48);
    if (fabsf(maxG - floorf(maxG)) > 0.01f)
        renderer.AddRing(ccx, ccy, radius - th, radius, 0.6f, 0.6f, 0.6f, 0.3f, 48);
    renderer.AddLine(ccx - radius, ccy, ccx + radius, ccy, th, 0.6f, 0.6f, 0.6f, 0.25f);
    renderer.AddLine(ccx, ccy - radius, ccx, ccy + radius, th, 0.6f, 0.6f, 0.6f, 0.25f);

    // Ring labels (Micha, 2026-12-05): the g value where each ring crosses
    // the right-hand cross-hair, just above the line, so the scale reads
    // at a glance.
    if (cfg.ringLabels)
    {
        const float lp = textPx * 0.6f;
        char lb[16];
        for (int gr = 1; gr <= static_cast<int>(maxG); ++gr)
        {
            sprintf_s(lb, "%dg", gr);
            renderer.AddText(ccx + gr * px - 2.0f * sc, ccy - lp - 1.0f * sc, lb, lp, 0.7f, 0.7f, 0.7f, 0.8f, Renderer::HAlign::Right);
        }
        if (fabsf(maxG - floorf(maxG)) > 0.01f)
        {
            sprintf_s(lb, "%.1fg", maxG);
            renderer.AddText(ccx + radius - 2.0f * sc, ccy - lp - 1.0f * sc, lb, lp, 0.7f, 0.7f, 0.7f, 0.6f, Renderer::HAlign::Right);
        }
    }

    auto clampToCircle = [&](float gx, float gy, float& x, float& y)
    {
        const float len = sqrtf(gx * gx + gy * gy);
        if (len > maxG) { gx *= maxG / len; gy *= maxG / len; }
        x = ccx + gx * px;
        y = ccy - gy * px;                            // braking up
    };

    // Where the dot has been: a blur of soft spots fading out over
    // TrailSeconds (user, 2026-12-03: "a blur ... maybe a 5s fade out").
    // Each spot is a wide faint disc with a smaller brighter one on it, so
    // overlapping spots build up where the car spends its time.
    if (cfg.showTrail && s.trailCount > 1)
    {
        float secs = cfg.trailSeconds;
        if (secs < 0.5f) secs = 0.5f;
        if (secs > 10.0f) secs = 10.0f;
        int n = static_cast<int>(secs / kTrailStep + 0.5);
        if (n > s.trailCount) n = s.trailCount;
        const float big = 11.0f * sc, core = 5.0f * sc;
        for (int i = 0; i < n; ++i)
        {
            const int idx = (s.trailHead - n + i + kTrail * 2) % kTrail;
            float x, y;
            clampToCircle(s.trailX[idx], s.trailY[idx], x, y);
            const float age = 1.0f - static_cast<float>(i + 1) / n;   // 0 newest .. 1 oldest
            const float a = (1.0f - age) * (1.0f - age);              // eases out
            renderer.AddFilledCircle(x, y, big, 1.0f, 0.75f, 0.2f, 0.07f * a, 12);
            renderer.AddFilledCircle(x, y, core, 1.0f, 0.85f, 0.45f, 0.18f * a, 10);
        }
    }

    // The dot: amber braking, cyan accelerating (the pedal trace's colours),
    // white near neither.
    float dx, dy;
    clampToCircle(s.lat, s.lon, dx, dy);
    float r = 0.95f, g = 0.95f, b = 0.95f;
    if (s.lon > 0.2f) { r = 1.0f; g = 0.7f; b = 0.0f; }
    else if (s.lon < -0.2f) { r = 0.15f; g = 0.85f; b = 0.95f; }
    renderer.AddFilledCircle(dx, dy, 9.0f * sc + th, 0.0f, 0.0f, 0.0f, 0.9f, 16);
    renderer.AddFilledCircle(dx, dy, 9.0f * sc, r, g, b, 1.0f, 16);

    // Up/down force bar (optional, ShowVertical): 0..2 g, a tick at 1 g
    // (standing still).
    if (cfg.showVertical)
    {
        const float bx = ccx + radius + pad + barW * 0.5f;
        const float top = ccy - radius, bottom = ccy + radius;
        renderer.AddFilledRect(bx, ccy, barW * 0.5f, radius, 0.0f, 0.25f, 0.25f, 0.25f, 0.8f);
        float v = s.vert;
        if (v < 0.0f) v = 0.0f;
        if (v > 2.0f) v = 2.0f;
        const float h = (bottom - top) * v / 2.0f;
        renderer.AddFilledRect(bx, bottom - h * 0.5f, barW * 0.5f, h * 0.5f, 0.0f, 0.75f, 0.75f, 0.85f, 0.9f);
        renderer.AddFilledRect(bx, ccy, barW * 0.75f, th, 0.0f, 1.0f, 1.0f, 1.0f, 0.8f);
    }

    // Numbers underneath: peak sideways and braking g, F1-graphics style --
    // a peak filter that jumps up at once, holds, then decays (user,
    // 2026-12-03). Bright while holding a fresh peak, dimmer while falling.
    char buf[64];
    const float ty = cy + halfH - pad * 0.5f - textPx;
    sprintf_s(buf, "CORNER %.1f g", s.cornerPeak);
    renderer.AddText(cx - halfW + pad, ty, buf, textPx, 0.9f, 0.9f, 0.9f, s.cornerLive ? 1.0f : 0.6f, Renderer::HAlign::Left);
    sprintf_s(buf, "BRAKE %.1f g", s.brakePeak);
    renderer.AddText(cx + halfW - pad, ty, buf, textPx, 1.0f, 0.7f, 0.0f, s.brakeLive ? 1.0f : 0.6f, Renderer::HAlign::Right);

    renderer.SetTextBackground(prevBg);
    return true;
}
