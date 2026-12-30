#include "WearSpread.h"
#include "TyreWear.h"
#include "RenderThrottle.h"
#include "Renderer.h"
#include "Config.h"
#include "Layout.h"
#include <algorithm>
#include <cstdio>

// What the box shows: see WearSpread.h. The numbers come from TyreWear.

namespace
{
    const char* const kWheel[4] = { "FL", "FR", "RL", "RR" };
    const float kPlotR = 0.35f, kPlotG = 0.75f, kPlotB = 1.0f;     // box colour
    const float kLastR = 0.95f, kLastG = 0.2f, kLastB = 0.2f;      // last-lap dot

    // Box plot drawing from the old tyres box (FuelTyrePanel, up to 26.11.22.7).
    void DrawBoxPlot(Renderer& renderer, const TyreWearStore::WearDistribution& d,
                     float leftX, float rightX, float centerY, float height, float lo, float hi, float a)
    {
        if (d.count <= 0 || hi <= lo)
            return;
        const float span = rightX - leftX;
        auto X = [&](float v) { return leftX + (v - lo) / (hi - lo) * span; };
        const float thin = (std::max)(1.0f, height * 0.08f);
        const float halfH = height * 0.5f;
        const float pr = kPlotR, pg = kPlotG, pb = kPlotB;

        const float wl = X(d.whiskerLo), wh = X(d.whiskerHi);
        renderer.AddFilledRect((wl + wh) * 0.5f, centerY, (std::max)((wh - wl) * 0.5f, thin * 0.5f), thin * 0.5f, 0.0f, pr, pg, pb, 0.9f * a);
        renderer.AddFilledRect(wl, centerY, thin * 0.5f, halfH * 0.6f, 0.0f, pr, pg, pb, 0.9f * a);
        renderer.AddFilledRect(wh, centerY, thin * 0.5f, halfH * 0.6f, 0.0f, pr, pg, pb, 0.9f * a);

        const float bl = X(d.q1), br = X(d.q3);
        const float boxHalfW = (std::max)((br - bl) * 0.5f, thin);
        const float boxCx = (bl + br) * 0.5f;
        renderer.AddFilledRect(boxCx, centerY, boxHalfW, halfH, 0.0f, pr, pg, pb, 0.35f * a);
        renderer.AddRectOutline(boxCx, centerY, boxHalfW, halfH, thin, pr, pg, pb, 0.9f * a);
        renderer.AddFilledRect(X(d.median), centerY, thin, halfH, 0.0f, 1.0f, 1.0f, 1.0f, a);

        for (int i = 0; i < d.outlierCount; ++i)
            renderer.AddFilledCircle(X(d.outliers[i]), centerY, height * 0.12f, pr, pg, pb, 0.8f * a, 12);

        if (d.lastLap >= 0.0f)
        {
            const float lx = X(d.lastLap);
            renderer.AddFilledCircle(lx, centerY, height * 0.24f + thin, 0.0f, 0.0f, 0.0f, 0.9f * a, 16);
            renderer.AddFilledCircle(lx, centerY, height * 0.24f, kLastR, kLastG, kLastB, a, 16);
        }
    }

    // Range covering everything drawn, padded, never under 0.05 %/lap wide.
    void PlotRange(const TyreWearStore::WearDistribution* d, int n, float& lo, float& hi)
    {
        bool any = false;
        for (int i = 0; i < n; ++i)
        {
            if (d[i].count <= 0) continue;
            float a = d[i].whiskerLo, b = d[i].whiskerHi;
            for (int k = 0; k < d[i].outlierCount; ++k) { a = (std::min)(a, d[i].outliers[k]); b = (std::max)(b, d[i].outliers[k]); }
            if (d[i].lastLap >= 0.0f) { a = (std::min)(a, d[i].lastLap); b = (std::max)(b, d[i].lastLap); }
            lo = any ? (std::min)(lo, a) : a;
            hi = any ? (std::max)(hi, b) : b;
            any = true;
        }
        if (!any) { lo = 0.0f; hi = 1.0f; return; }
        if (hi - lo < 0.05f)
        {
            const float mid = (hi + lo) * 0.5f;
            lo = mid - 0.025f;
            hi = mid + 0.025f;
        }
        const float padV = (hi - lo) * 0.06f;
        lo -= padV;
        hi += padV;
        if (lo < 0.0f) lo = 0.0f;
    }
}

bool WearSpread::Draw(Renderer& renderer, int screenWidth, int screenHeight)
{
    WearSpreadConfig& cfg = g_wearSpreadConfig;
    if (!cfg.enabled) return false;
    const TyreWearStore::State st = g_tyreWear.Read();
    int worst = -1;
    for (int w = 0; w < 4; ++w)
        if (st.distribution[w].count > 0 && (worst < 0 || st.distribution[w].median > st.distribution[worst].median))
            worst = w;
    const bool preview = Layout::Preview();
    if (worst < 0 && !preview) return false;

    // Data changes once a lap, the live dot 20 times a lap: 5 Hz is plenty.
    static RenderThrottle s_throttle(0.2);
    if (!Layout::Active() && s_throttle.TryReplay(renderer))
        return true;
    RenderThrottle::Capture throttleCapture(s_throttle, renderer);

    const float sc = static_cast<float>(screenHeight) / 2160.0f * (cfg.scale > 0.05f ? cfg.scale : 0.05f);
    const float textPx = 22.0f * sc;
    const float pad = 10.0f * sc;
    const float labelW = 36.0f * sc;
    const float plotW = 150.0f * sc;
    const float plotH = 22.0f * sc;
    const float bigH = 34.0f * sc;
    const float gap = 6.0f * sc;
    const float colW = labelW + plotW;
    const float halfW = (2.0f * colW + 3.0f * pad) * 0.5f;
    const float bodyH = textPx + gap + 2.0f * (plotH + gap)        // title, two rows of two
                      + textPx + gap + bigH + gap + textPx * 0.8f;  // worst tyre title, plot, numbers
    const float halfH = (bodyH + 2.0f * pad) * 0.5f;
    const float cx = screenWidth * cfg.centerXFraction;
    const float cy = screenHeight * cfg.centerYFraction;
    Layout::Register("Tyre wear spread", "WearSpread", "CenterXFraction", "CenterYFraction",
                     &cfg.centerXFraction, &cfg.centerYFraction, cx, cy, halfW, halfH, &cfg.scale, "Scale");

    const bool prevBg = renderer.TextBackgroundEnabled();
    renderer.SetTextBackground(false);
    renderer.AddFilledRoundedRect(cx, cy, halfW, halfH, 8.0f * sc, 0.0f, Config::Box("WearSpread").r, Config::Box("WearSpread").g, Config::Box("WearSpread").b, Config::Box("WearSpread").a);

    const float left = cx - halfW + pad;
    const float right = cx + halfW - pad;
    float y = cy - halfH + pad;
    if (worst < 0)
    {
        renderer.AddText(cx, cy - textPx * 0.5f, "Tyre wear spread: after a counted lap", textPx,
                         0.7f, 0.7f, 0.7f, 1.0f, Renderer::HAlign::Center);
        renderer.SetTextBackground(prevBg);
        return true;
    }

    char title[64];
    sprintf_s(title, "WEAR PER LAP  (%d lap%s, %%)", st.distribution[worst].count,
              st.distribution[worst].count == 1 ? "" : "s");
    renderer.AddText(cx, y, title, textPx, 0.85f, 0.85f, 0.85f, 0.8f, Renderer::HAlign::Center);
    y += textPx + gap;

    // All four on one scale, so a box further right really is more wear.
    float lo = 0.0f, hi = 1.0f;
    PlotRange(st.distribution, 4, lo, hi);
    for (int row = 0; row < 2; ++row)
    {
        for (int col = 0; col < 2; ++col)
        {
            const int w = row * 2 + col;
            const float x0 = left + col * (colW + pad);
            const float pcy = y + plotH * 0.5f;
            const bool isWorst = (w == worst);
            renderer.AddText(x0, pcy - textPx * 0.5f, kWheel[w], textPx,
                             isWorst ? 1.0f : 0.75f, isWorst ? 0.6f : 0.75f, isWorst ? 0.1f : 0.75f, 1.0f);
            DrawBoxPlot(renderer, st.distribution[w], x0 + labelW, x0 + colW, pcy, plotH, lo, hi, 1.0f);
        }
        y += plotH + gap;
    }

    // The worst tyre on its own scale, with this lap's wear so far.
    // Just after the line the finished lap's value is held for a few seconds
    // (TyreFreezeAfterLineSeconds, as in FuelTyrePanel). haveLineFreeze stays
    // true after the first line, so the time since the line decides.
    bool frozen = false;
    const float holdSeconds = g_fuelTyrePanelConfig.tyreFreezeAfterLineSeconds;
    if (st.haveLineFreeze && holdSeconds > 0.0f && st.lineCrossedAt.QuadPart != 0)
    {
        LARGE_INTEGER freq, now;
        QueryPerformanceFrequency(&freq);
        QueryPerformanceCounter(&now);
        const double since = static_cast<double>(now.QuadPart - st.lineCrossedAt.QuadPart) / static_cast<double>(freq.QuadPart);
        frozen = since >= 0.0 && since < holdSeconds;
    }
    const TyreWearStore::WearDistribution& d = st.distribution[worst];
    const TyreWearStore::WheelState& live = frozen ? st.frozenWheel[worst] : st.wheel[worst];
    sprintf_s(title, "Worst %s", kWheel[worst]);
    renderer.AddText(cx, y, title, textPx, 0.85f, 0.85f, 0.85f, 0.8f, Renderer::HAlign::Center);
    y += textPx + gap;

    const float nowWear = static_cast<float>(live.steppedDegradationPercent);
    float dr = 0.2f, dg = 0.85f, db = 0.3f;
    if (live.steppedLapFraction > 0.1 && d.median > 0.0001f)
    {
        const double ratio = nowWear / (d.median * live.steppedLapFraction);
        if (ratio > 1.15)      { dr = 0.95f; dg = 0.2f; db = 0.2f; }
        else if (ratio > 1.03) { dr = 1.0f;  dg = 0.6f; db = 0.1f; }
    }
    TyreWearStore::WearDistribution plotD = d;
    plotD.lastLap = -1.0f;                // the live dot replaces the last-lap one
    float bLo = 0.0f, bHi = 1.0f;
    PlotRange(&plotD, 1, bLo, bHi);
    bLo = 0.0f;                            // the dot starts each lap at zero
    if (nowWear > bHi) bHi = nowWear * 1.05f;
    const float bcy = y + bigH * 0.5f;
    DrawBoxPlot(renderer, plotD, left, right, bcy, bigH, bLo, bHi, 1.0f);
    {
        const float thin = (std::max)(1.0f, bigH * 0.08f);
        const float dx = left + (nowWear - bLo) / (bHi - bLo) * (right - left);
        renderer.AddFilledCircle(dx, bcy, bigH * 0.24f + thin, 0.0f, 0.0f, 0.0f, 0.9f, 16);
        renderer.AddFilledCircle(dx, bcy, bigH * 0.24f, dr, dg, db, 1.0f, 16);
    }
    y += bigH + gap;

    const float smallPx = textPx * 0.8f;
    char buf[48];
    sprintf_s(buf, "%.2f", bLo);
    renderer.AddText(left, y, buf, smallPx, 0.75f, 0.75f, 0.75f, 0.7f, Renderer::HAlign::Left);
    sprintf_s(buf, "%.2f", bHi);
    renderer.AddText(right, y, buf, smallPx, 0.75f, 0.75f, 0.75f, 0.7f, Renderer::HAlign::Right);
    sprintf_s(buf, "med %.2f   now %.2f", d.median, nowWear);
    renderer.AddText(cx, y, buf, smallPx, 0.9f, 0.9f, 0.9f, 0.9f, Renderer::HAlign::Center);

    renderer.SetTextBackground(prevBg);
    return true;
}
