// See FfbLevel.h.
#include "FfbLevel.h"
#include "RenderThrottle.h"
#include "FfbGraph.h"
#include "Renderer.h"
#include "Config.h"
#include "Layout.h"
#include <Windows.h>
#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdio>

extern FfbSpectrumStore g_ffbSpectrum;

namespace
{
    // Same clip level as the FFB spectrum ([FfbGraph] ClipLevel), review F144.
    float ClipLevel()
    {
        const float c = g_ffbGraphConfig.clipLevel;
        return c > 0.05f && c <= 2.0f ? c : 0.995f;
    }

    std::atomic<float> s_now{ 0.0f };
    // Highest |force| since the render thread last read it: written only by
    // the FFB thread, swapped to 0 by Draw, so short peaks between frames
    // still show (review F144).
    std::atomic<float> s_peak{ 0.0f };
    std::atomic<bool> s_resetReq{ false };
    std::atomic<float> s_lapMax{ 0.0f };
    std::atomic<float> s_prevLapMax{ -1.0f };   // -1 = no lap yet
    std::atomic<float> s_prevLapClip{ 0.0f };   // fraction of samples clipped
    std::atomic<bool> s_valid{ false };
    // Lap spread (vertical box): samples per 5% step of force, only while the
    // car moves. Written by the FFB thread, read by the render thread.
    const int kBins = 20;
    std::atomic<unsigned> s_bin[kBins];
    std::atomic<unsigned> s_binTotal{ 0 };
    std::atomic<float> s_prevBin[kBins];        // share of the last full lap, 0..1
    std::atomic<bool> s_prevBinsValid{ false };
    std::atomic<bool> s_moving{ false };
    void ClearBins()
    {
        for (auto& b : s_bin) b.store(0);
        s_binTotal.store(0);
    }
    long s_lap = -1;
    long long s_samples = 0, s_clipped = 0;
}

void FfbLevel::OnForce(double value)
{
    const float a = static_cast<float>(fabs(value));
    s_now.store(a, std::memory_order_relaxed);
    s_valid.store(true, std::memory_order_relaxed);
    if (a > s_peak.load(std::memory_order_relaxed)) s_peak.store(a, std::memory_order_relaxed);

    if (s_resetReq.exchange(false))
    {
        s_lap = -1;
        s_lapMax.store(0.0f);
        s_prevLapMax.store(-1.0f);
        s_prevLapClip.store(0.0f);
        s_prevBinsValid.store(false);
        ClearBins();
        s_samples = 0;
        s_clipped = 0;
    }

    const long lap = g_ffbSpectrum.Lap();
    if (lap != s_lap)
    {
        if (s_lap >= 0 && lap == s_lap + 1 && s_samples > 0)
        {
            s_prevLapMax.store(s_lapMax.load());
            s_prevLapClip.store(static_cast<float>(s_clipped) / static_cast<float>(s_samples));
            const unsigned total = s_binTotal.load();
            if (total > 0)
            {
                for (int i = 0; i < kBins; ++i)
                    s_prevBin[i].store(static_cast<float>(s_bin[i].load()) / static_cast<float>(total));
                s_prevBinsValid.store(true);
            }
        }
        s_lap = lap;
        ClearBins();
        s_lapMax.store(0.0f);
        s_samples = 0;
        s_clipped = 0;
    }
    if (a > s_lapMax.load(std::memory_order_relaxed)) s_lapMax.store(a, std::memory_order_relaxed);
    ++s_samples;
    if (a >= ClipLevel()) ++s_clipped;
    if (s_moving.load(std::memory_order_relaxed))
    {
        const int bin = (std::max)(0, (std::min)(kBins - 1, static_cast<int>(a * kBins)));
        s_bin[bin].fetch_add(1, std::memory_order_relaxed);
        s_binTotal.fetch_add(1, std::memory_order_relaxed);
    }
}

void FfbLevel::OnSpeed(double mps)
{
    // Over 3 m/s: standing in the box would fill the lowest step.
    s_moving.store(mps > 3.0, std::memory_order_relaxed);
}

namespace
{
    void LevelColour(float v, float& r, float& g, float& b)
    {
        if (v >= ClipLevel()) { r = 1.0f; g = 0.3f; b = 0.25f; }
        else if (v >= 0.9f) { r = 1.0f; g = 0.75f; b = 0.15f; }
        else { r = 0.35f; g = 0.85f; b = 0.4f; }
    }

    // Vertical box (user, 2026-12-13): the live force as an upright bar and, on
    // the same 0-100% scale, how much of this lap was spent at each force as
    // bars that build up, with the last lap's as a line.
    void DrawVertical(Renderer& renderer, int screenWidth, int screenHeight, float held)
    {
        FfbLevelConfig& cfg = g_ffbLevelConfig;
        const float s = static_cast<float>(screenHeight) / 2160.0f * (cfg.scale > 0.05f ? cfg.scale : 0.05f);
        const float textPx = 32.0f * s, smallPx = 24.0f * s, pad = 12.0f * s;
        const float plotH = 320.0f * s;
        const float halfW = 250.0f * s;
        const float halfH = (textPx + plotH + 2.0f * smallPx + 5.0f * pad) * 0.5f;
        // Kept on the screen: it is taller than the flat box in the same place.
        const float cx = (std::max)(halfW, (std::min)(screenWidth - halfW, screenWidth * cfg.centerXFraction));
        const float cy = (std::max)(halfH, (std::min)(screenHeight - halfH, screenHeight * cfg.centerYFraction));
        Layout::Register("FFB strength", "FfbLevel", "CenterXFraction", "CenterYFraction",
                         &cfg.centerXFraction, &cfg.centerYFraction, cx, cy, halfW, halfH, &cfg.scale, "Scale");
        renderer.AddFilledRoundedRect(cx, cy, halfW, halfH, 8.0f * s, 0.0f, Config::Box("FfbLevel").r, Config::Box("FfbLevel").g, Config::Box("FfbLevel").b, Config::Box("FfbLevel").a);

        const float lapMax = s_lapMax.load();
        char line[64];
        float y = cy - halfH + pad;
        sprintf_s(line, "FFB %3.0f%%   lap max %3.0f%%", held * 100.0f, lapMax * 100.0f);
        renderer.AddText(cx, y, line, textPx, 0.95f, 0.95f, 0.95f, 1.0f, Renderer::HAlign::Center);
        y += textPx + pad;

        const float top = y, bottom = y + plotH;
        const float labelR = cx - halfW + pad + renderer.MeasureText("100", smallPx);
        const float barL = labelR + pad, barW = 44.0f * s;
        const float plotL = barL + barW + 2.0f * pad, plotR = cx + halfW - pad;
        for (int p = 0; p <= 100; p += 25)
        {
            const float gy = bottom - plotH * p / 100.0f;
            renderer.AddFilledRect((barL + plotR) * 0.5f, gy, (plotR - barL) * 0.5f, 0.75f * s, 0.0f, 1.0f, 1.0f, 1.0f, 0.15f);
            sprintf_s(line, "%d", p);
            const float ty = (std::max)(top, (std::min)(bottom - smallPx, gy - smallPx * 0.5f));
            renderer.AddText(labelR, ty, line, smallPx, 0.65f, 0.65f, 0.65f, 1.0f, Renderer::HAlign::Right);
        }

        // The live bar, with a tick at this lap's highest.
        float r, g, b;
        const float barX = barL + barW * 0.5f;
        renderer.AddFilledRect(barX, (top + bottom) * 0.5f, barW * 0.5f, plotH * 0.5f, 0.0f, 0.2f, 0.2f, 0.2f, 0.9f);
        LevelColour(held, r, g, b);
        const float f = (std::min)(1.0f, held);
        if (f > 0.001f)
            renderer.AddFilledRect(barX, bottom - f * plotH * 0.5f, barW * 0.5f, f * plotH * 0.5f, 0.0f, r, g, b, 0.95f);
        renderer.AddFilledRect(barX, bottom - (std::min)(1.0f, lapMax) * plotH, barW * 0.6f, 1.5f * s, 0.0f, 1.0f, 1.0f, 1.0f, 0.9f);

        // The spread. Widths are shares of the lap, so a lap just begun compares
        // with a full one; scaled to the last lap so the line keeps still.
        float share[kBins], prev[kBins], maxShare = 0.0f, maxPrev = 0.0f;
        const unsigned total = s_binTotal.load();
        const bool havePrev = s_prevBinsValid.load();
        for (int i = 0; i < kBins; ++i)
        {
            share[i] = total ? static_cast<float>(s_bin[i].load()) / static_cast<float>(total) : 0.0f;
            prev[i] = havePrev ? s_prevBin[i].load() : 0.0f;
            maxShare = (std::max)(maxShare, share[i]);
            maxPrev = (std::max)(maxPrev, prev[i]);
        }
        const float full = (std::max)(0.05f, havePrev ? maxPrev * 1.25f : maxShare);
        const float plotW = plotR - plotL, step = plotH / kBins;
        auto widthOf = [&](float v) { return (std::min)(1.0f, v / full) * plotW; };
        for (int i = 0; i < kBins; ++i)
        {
            const float w = widthOf(share[i]);
            if (w < 0.5f) continue;
            const float by = bottom - step * (i + 0.5f);
            if (i == kBins - 1) { r = 1.0f; g = 0.3f; b = 0.25f; }        // 95-100%
            else LevelColour(static_cast<float>(i) / kBins, r, g, b);
            renderer.AddFilledRect(plotL + w * 0.5f, by, w * 0.5f, step * 0.42f, 0.0f, r, g, b, 0.8f);
        }
        if (havePrev)
        {
            const float t = (std::max)(1.0f, 1.5f * s);   // half thickness
            float x = plotL;
            for (int i = 0; i <= kBins; ++i)
            {
                const float nx = i < kBins ? plotL + widthOf(prev[i]) : plotL;
                const float ly = bottom - step * i;
                if (fabsf(nx - x) > 0.5f)
                    renderer.AddFilledRect((x + nx) * 0.5f, ly, fabsf(nx - x) * 0.5f + t, t, 0.0f, 1.0f, 1.0f, 1.0f, 0.95f);
                if (i < kBins && nx - plotL > 0.5f)
                    renderer.AddFilledRect(nx, ly - step * 0.5f, t, step * 0.5f, 0.0f, 1.0f, 1.0f, 1.0f, 0.95f);
                x = nx;
            }
        }

        y = bottom + pad;
        renderer.AddText(cx, y, "Bars: this lap   Line: last lap", smallPx, 0.75f, 0.75f, 0.75f, 1.0f, Renderer::HAlign::Center);
        y += smallPx + pad;
        const float pm = s_prevLapMax.load(), clip = s_prevLapClip.load() * 100.0f;
        r = g = b = 0.8f;
        if (pm < 0.0f) strcpy_s(line, "Last lap max --");
        else
        {
            if (clip >= 0.05f) sprintf_s(line, "Last lap max %3.0f%%  clip %.1f%%", pm * 100.0f, clip);
            else sprintf_s(line, "Last lap max %3.0f%%", pm * 100.0f);
            LevelColour(pm, r, g, b);
        }
        renderer.AddText(cx, y, line, smallPx, r, g, b, 1.0f, Renderer::HAlign::Center);
    }
}

void FfbLevel::Reset()
{
    s_resetReq.store(true);
}

bool FfbLevel::Draw(Renderer& renderer, int screenWidth, int screenHeight)
{
    FfbLevelConfig& cfg = g_ffbLevelConfig;
    if (!cfg.enabled) return false;
    const bool placeholder = Layout::Preview();
    if (!s_valid.load() && !placeholder) return false;
    // 25 Hz rebuild, replayed in between (2026-11-24 throttle pass): the bar
    // stays smooth, the peak hold below measures its own time step.
    static RenderThrottle s_throttle(0.04);
    if (!Layout::Active() && s_throttle.TryReplay(renderer))
        return true;
    RenderThrottle::Capture throttleCapture(s_throttle, renderer);

    // Up at once, then falling towards the live value with a 0.3 s time
    // constant (no hold), so the number and bar are readable instead of
    // flickering at 400 Hz.
    static LARGE_INTEGER prev = {};
    static float held = 0.0f;
    LARGE_INTEGER now, freq;
    QueryPerformanceCounter(&now);
    QueryPerformanceFrequency(&freq);
    float dt = prev.QuadPart ? static_cast<float>(now.QuadPart - prev.QuadPart) / freq.QuadPart : 0.0f;
    prev = now;
    if (dt < 0.0f || dt > 1.0f) dt = 1.0f;
    float cur = s_peak.exchange(0.0f);
    if (cur <= 0.0f) cur = s_now.load();   // no sample since the last frame
    held = cur > held ? cur : held - (held - cur) * (1.0f - expf(-dt / 0.3f));

    if (cfg.vertical)
    {
        const bool bg = renderer.TextBackgroundEnabled();
        renderer.SetTextBackground(false);
        DrawVertical(renderer, screenWidth, screenHeight, held);
        renderer.SetTextBackground(bg);
        return true;
    }

    const float s = static_cast<float>(screenHeight) / 2160.0f * (cfg.scale > 0.05f ? cfg.scale : 0.05f);
    const float textPx = 32.0f * s;
    const float pad = 10.0f * s;
    const float halfW = 170.0f * s;
    const float barH = 14.0f * s;
    const float halfH = (2.0f * textPx + barH + 3.0f * pad) * 0.5f;
    const float cx = screenWidth * cfg.centerXFraction;
    const float cy = screenHeight * cfg.centerYFraction;
    Layout::Register("FFB strength", "FfbLevel", "CenterXFraction", "CenterYFraction",
                     &cfg.centerXFraction, &cfg.centerYFraction, cx, cy, halfW, halfH, &cfg.scale, "Scale");

    const bool prevBg = renderer.TextBackgroundEnabled();
    renderer.SetTextBackground(false);
    renderer.AddFilledRoundedRect(cx, cy, halfW, halfH, 8.0f * s, 0.0f, Config::Box("FfbLevel").r, Config::Box("FfbLevel").g, Config::Box("FfbLevel").b, Config::Box("FfbLevel").a);

    float y = cy - halfH + pad;
    char line[64];
    const float lapMax = s_lapMax.load();
    sprintf_s(line, "FFB %3.0f%%   lap max %3.0f%%", held * 100.0f, lapMax * 100.0f);
    renderer.AddText(cx, y, line, textPx, 0.95f, 0.95f, 0.95f, 1.0f, Renderer::HAlign::Center);
    y += textPx + pad;

    // Bar: live level, with a tick at this lap's max.
    const float left = cx - halfW + pad, width = 2.0f * (halfW - pad);
    renderer.AddFilledRect(cx, y + barH * 0.5f, halfW - pad, barH * 0.5f, 0.0f, 0.2f, 0.2f, 0.2f, 0.9f);
    float r, g, b;
    LevelColour(held, r, g, b);
    const float f = held > 1.0f ? 1.0f : held;
    if (f > 0.001f)
        renderer.AddFilledRect(left + f * width * 0.5f, y + barH * 0.5f, f * width * 0.5f, barH * 0.5f, 0.0f, r, g, b, 0.95f);
    const float m = lapMax > 1.0f ? 1.0f : lapMax;
    renderer.AddFilledRect(left + m * width, y + barH * 0.5f, 1.5f * s, barH * 0.7f, 0.0f, 1.0f, 1.0f, 1.0f, 0.9f);
    y += barH + pad;

    const float pm = s_prevLapMax.load();
    if (pm >= 0.0f)
    {
        const float clip = s_prevLapClip.load() * 100.0f;
        if (clip >= 0.05f) sprintf_s(line, "Last lap max %3.0f%%  clip %.1f%%", pm * 100.0f, clip);
        else sprintf_s(line, "Last lap max %3.0f%%", pm * 100.0f);
        LevelColour(pm, r, g, b);
    }
    else
    {
        sprintf_s(line, "Last lap max --");
        r = g = b = 0.8f;
    }
    renderer.AddText(cx, y, line, textPx, r, g, b, 1.0f, Renderer::HAlign::Center);

    renderer.SetTextBackground(prevBg);
    return true;
}
