// See GForce.h.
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
    // Trail: one point every 1/60 s, up to 10 s kept ([GForce] TrailSeconds
    // picks how much is drawn, default 5). "At most every 1/60 s": a point is
    // only added on a telemetry tick and the clock starts again from 0 then,
    // so at ~100 ticks a second it is one per 20 ms and the trail lasts about
    // 1.2 times TrailSeconds. Age is counted in points, not in time.
    const int kTrail = 600;
    const double kTrailStep = 1.0 / 60.0;

    struct Shared
    {
        float lat = 0, lon = 0, vert = 0;    // g, as felt: lat + = right, lon + = braking, vert + = pressed down
        float trailX[kTrail] = {}, trailY[kTrail] = {};
        int trailHead = 0, trailCount = 0;
        // F1-style peaks, sideways and braking, from the peak filter below:
        // up at once, held PeakHoldSeconds, then falling. 0 = none yet.
        float cornerPeak = 0, brakePeak = 0;
        float vertMax = 0, vertMin = 0;      // most pressed down / most lightened (both >= 0)
        bool vertMaxLive = false, vertMinLive = false;
        bool cornerLive = false, brakeLive = false;   // still holding a fresh peak (drawn brighter)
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
    double s_vMaxPeak = 0, s_vMinPeak = 0, s_vMaxHold = 0, s_vMinHold = 0;
    bool s_inCorner = false, s_inBrake = false, s_inVMax = false, s_inVMin = false;   // true = holding (just set)
}

void GForce::OnTelemetry(const TelemInfoV01& info)
{
    // One bad value would stay in the smoothed numbers for good.
    if (!std::isfinite(info.mLocalAccel.x) || !std::isfinite(info.mLocalAccel.y) || !std::isfinite(info.mLocalAccel.z)) return;
    // rF2's acceleration jitters with every kerb and gear change: smoothed
    // over [GForce] SmoothMs (default 60 ms) so the dot moves rather than shakes.
    double dt = info.mDeltaTime;
    if (!(dt > 0.0) || dt > 0.5) dt = 0.01;
    const double k = 1.0 - exp(-dt / (g_gForceConfig.smoothMs * 0.001));
    // Felt force, screen right = +: rF2's +x is the car's left, and in a
    // right-hand corner the acceleration points right (-x) while you are
    // pushed left. (26.12.03.7 had this the wrong way round -- user.)
    const double lat = info.mLocalAccel.x / kG;
    const double lon = info.mLocalAccel.z / kG;         // +z back: braking
    const double vert = info.mLocalAccel.y / kG;        // see [GForce] VerticalOffsetG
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
    const double vertG = s_vert - g_gForceConfig.vertOffsetG;
    track((std::max)(vertG, 0.0), s_inVMax, s_vMaxPeak, s_vMaxHold);
    track((std::max)(-vertG, 0.0), s_inVMin, s_vMinPeak, s_vMinHold);

    AcquireSRWLockExclusive(&g_lock);
    Shared& s = g_shared;
    s.lat = static_cast<float>(s_lat);
    s.lon = static_cast<float>(s_lon);
    s.vert = static_cast<float>(vertG);
    s.vertMax = static_cast<float>(s_vMaxPeak);
    s.vertMin = static_cast<float>(s_vMinPeak);
    s.vertMaxLive = s_inVMax;
    s.vertMinLive = s_inVMin;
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
    s_vMaxPeak = s_vMinPeak = s_vMaxHold = s_vMinHold = 0.0;
    s_inCorner = s_inBrake = s_inVMax = s_inVMin = false;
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
    // (reported 2026-12-05: CORNER and BRAKE overlapped with a wide font);
    // the circle is then centred in the spare width.
    // The bar's own max / min figures sit to its right.
    const float vtPx = textPx * 0.6f;
    const float vtW = cfg.showVertical ? renderer.MeasureText("+8.8", vtPx) + pad * 0.4f : 0.0f;
    // Half the width of what is really drawn: margin, circle, then (optional)
    // gap, bar, figures, and a margin on the right. The old formula counted
    // the bar and figures twice, leaving an empty strip on the right.
    const float contentHalfW = 0.5f * (pad + 2.0f * radius + (cfg.showVertical ? pad + barW + vtW + pad : pad));
    const float labelsW = cfg.peakText
        ? renderer.MeasureText("CORNER 8.8 g", textPx) + renderer.MeasureText("BRAKE 8.8 g", textPx) + 2.0f * pad
        : 0.0f;
    const float halfW = cfg.peakText ? (std::max)(contentHalfW, labelsW * 0.5f + pad) : contentHalfW;
    // Without the peak text the box ends just under the circle.
    const float capPx = textPx * 0.5f;                       // small axis captions
    const bool captions = cfg.axisLabels && cfg.showVertical;   // the circle alone needs none
    const float headerH = captions ? capPx + pad * 0.3f : 0.0f;
    const float halfH = (cfg.peakText ? radius + pad + textPx + pad * 0.5f : radius + pad) + headerH * 0.5f;
    const float cx = screenWidth * cfg.centerXFraction;
    const float cy = screenHeight * cfg.centerYFraction;
    Layout::Register("G-force", "GForce", "CenterXFraction", "CenterYFraction",
                     &cfg.centerXFraction, &cfg.centerYFraction, cx, cy, halfW, halfH, &cfg.scale, "Scale");

    const bool prevBg = renderer.TextBackgroundEnabled();
    renderer.SetTextBackground(false);
    renderer.AddFilledRoundedRect(cx, cy, halfW, halfH, 8.0f * sc, 0.0f, Config::Box("GForce").r, Config::Box("GForce").g, Config::Box("GForce").b, Config::Box("GForce").a);

    const float maxG = cfg.maxG > 0.5f ? cfg.maxG : 0.5f;
    const float ccx = cx - halfW + pad + radius + (halfW - contentHalfW);
    const float ccy = cy - halfH + pad + radius + headerH;
    const float px = radius / maxG;                   // pixels per g
    const float th = (std::max)(1.0f, 1.5f * sc);

    // Rings every 1 g (and the outer edge), cross hairs.
    const float gth = th * cfg.gridWidth;             // [GForce] GridWidth
    for (int gr = 1; gr <= static_cast<int>(maxG); ++gr)
        renderer.AddRing(ccx, ccy, gr * px - gth, gr * px, 0.6f, 0.6f, 0.6f, 0.45f, 48);
    if (fabsf(maxG - floorf(maxG)) > 0.01f)
        renderer.AddRing(ccx, ccy, radius - gth, radius, 0.6f, 0.6f, 0.6f, 0.3f, 48);
    renderer.AddLine(ccx - radius, ccy, ccx + radius, ccy, gth, 0.6f, 0.6f, 0.6f, 0.25f);
    renderer.AddLine(ccx, ccy - radius, ccx, ccy + radius, gth, 0.6f, 0.6f, 0.6f, 0.25f);

    // Ring labels (a user's request, 2026-12-05): the g value where each ring crosses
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
        // At most this many pieces, whatever TrailSeconds says (vertex budget).
        // The step divides kTrail, so the same stored points are used while the
        // trail ages and it does not shimmer.
        const int kMaxPieces = 125;
        int stride = (n + kMaxPieces - 1) / kMaxPieces;
        while (kTrail % stride) ++stride;
        if (cfg.trailLine)
        {
            // A user's request, 2026-12-14: one line, thinner and fainter to the old end.
            float lx = 0.0f, ly = 0.0f;
            bool have = false;
            for (int i = 0; i < n; ++i)
            {
                const int idx = (s.trailHead - n + i + kTrail * 2) % kTrail;
                if (idx % stride != 0 && i != n - 1) continue;
                float x, y;
                clampToCircle(s.trailX[idx], s.trailY[idx], x, y);
                if (have)
                {
                    const float t = static_cast<float>(i) / n;          // 0 oldest .. 1 newest
                    renderer.AddLine(lx, ly, x, y, (3.0f + 8.0f * t) * sc * cfg.trailWidth, 1.0f, 0.75f, 0.2f, 0.10f + 0.20f * t * t);
                    renderer.AddLine(lx, ly, x, y, (1.5f + 3.0f * t) * sc * cfg.trailWidth, 1.0f, 0.85f, 0.45f, 0.15f + 0.65f * t * t);
                }
                lx = x; ly = y; have = true;
            }
        }
        else
        {
            const float big = 11.0f * sc, core = 5.0f * sc;
            // Opacity per spot for one spot every 1/25 s, the rate it was tuned at.
            const float boost = static_cast<float>(stride * kTrailStep * 25.0);
            for (int i = 0; i < n; ++i)
            {
                const int idx = (s.trailHead - n + i + kTrail * 2) % kTrail;
                if (idx % stride != 0) continue;
                float x, y;
                clampToCircle(s.trailX[idx], s.trailY[idx], x, y);
                const float age = 1.0f - static_cast<float>(i + 1) / n;   // 0 newest .. 1 oldest
                const float a = (1.0f - age) * (1.0f - age);              // eases out
                renderer.AddFilledCircle(x, y, big, 1.0f, 0.75f, 0.2f, (std::min)(1.0f, 0.07f * a * boost), 12);
                renderer.AddFilledCircle(x, y, core, 1.0f, 0.85f, 0.45f, (std::min)(1.0f, 0.18f * a * boost), 10);
            }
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

    // Up/down force bar (optional, ShowVertical): zero in the middle. The
    // marker rises when the car is pressed down (compression) and falls when
    // it is lightened (crest, kerb, airborne). Thin ticks mark the held
    // max / min, whose figures are written to the right of the bar.
    if (cfg.showVertical)
    {
        const float bx = ccx + radius + pad + barW * 0.5f;
        const float top = ccy - radius, bottom = ccy + radius;
        const float range = cfg.vertRangeG > 0.1f ? cfg.vertRangeG : 0.1f;
        auto levelY = [&](float v)
        {
            if (v > range) v = range;
            if (v < -range) v = -range;
            return ccy - v / range * radius;
        };
        renderer.AddFilledRect(bx, ccy, barW * 0.5f, radius, 0.0f, 0.25f, 0.25f, 0.25f, 0.8f);
        const float vy = levelY(s.vert);
        const bool lighter = s.vert < 0.0f;
        renderer.AddFilledRect(bx, (vy + ccy) * 0.5f, barW * 0.5f, fabsf(vy - ccy) * 0.5f, 0.0f,
                               lighter ? 1.0f : 0.75f, lighter ? 0.6f : 0.75f, lighter ? 0.2f : 0.85f, 0.9f);
        renderer.AddFilledRect(bx, ccy, barW * 0.75f, th * 0.7f, 0.0f, 1.0f, 1.0f, 1.0f, 0.5f);   // zero
        renderer.AddFilledRect(bx, levelY(s.vertMax), barW * 0.6f, th * 0.6f, 0.0f, 0.75f, 0.75f, 0.85f, 0.9f);
        renderer.AddFilledRect(bx, levelY(-s.vertMin), barW * 0.6f, th * 0.6f, 0.0f, 1.0f, 0.6f, 0.2f, 0.9f);
        renderer.AddFilledRect(bx, vy, barW * 0.75f, th, 0.0f, 1.0f, 1.0f, 1.0f, 0.95f);          // now

        char vb[16];
        const float tx = bx + barW * 0.5f + pad * 0.4f;
        sprintf_s(vb, "+%.1f", s.vertMax);
        renderer.AddText(tx, top, vb, vtPx, 0.75f, 0.75f, 0.85f, s.vertMaxLive ? 1.0f : 0.6f, Renderer::HAlign::Left);
        sprintf_s(vb, "-%.1f", s.vertMin);
        renderer.AddText(tx, bottom - vtPx, vb, vtPx, 1.0f, 0.6f, 0.2f, s.vertMinLive ? 1.0f : 0.6f, Renderer::HAlign::Left);
        if (captions)
        {
            const float len = renderer.MeasureText("VERTICAL G", capPx);
            renderer.AddTextRotated(tx, ccy + len * 0.5f, "VERTICAL G", capPx, 0.7f, 0.7f, 0.7f, 0.8f);
        }
    }

    if (captions)
        renderer.AddText(ccx, cy - halfH + pad * 0.5f, "HORIZONTAL G", capPx, 0.7f, 0.7f, 0.7f, 0.8f, Renderer::HAlign::Center);

    // Numbers underneath: peak sideways and braking g, F1-graphics style --
    // a peak filter that jumps up at once, holds, then decays (user,
    // 2026-12-03). Bright while holding a fresh peak, dimmer while falling.
    if (cfg.peakText)
    {
        char buf[64];
        const float ty = cy + halfH - pad * 0.5f - textPx;
        sprintf_s(buf, "CORNER %.1f g", s.cornerPeak);
        renderer.AddText(cx - halfW + pad, ty, buf, textPx, 0.9f, 0.9f, 0.9f, s.cornerLive ? 1.0f : 0.6f, Renderer::HAlign::Left);
        sprintf_s(buf, "BRAKE %.1f g", s.brakePeak);
        renderer.AddText(cx + halfW - pad, ty, buf, textPx, 1.0f, 0.7f, 0.0f, s.brakeLive ? 1.0f : 0.6f, Renderer::HAlign::Right);
    }

    renderer.SetTextBackground(prevBg);
    return true;
}
