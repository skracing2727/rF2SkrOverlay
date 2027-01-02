// See Conditions.h.
#include "Conditions.h"
#include "InternalsPlugin.hpp"
#include "Renderer.h"
#include "Config.h"
#include "Layout.h"
#include "Weather.h"
#include "RenderThrottle.h"
#include "Log.h"
#include <deque>
#include <mutex>
#include <cmath>
#include <cstdio>

namespace
{
    struct Sample { double et; float track, air, rain, wetMin, wetAvg, wetMax; };

    std::mutex s_mx;
    bool s_valid = false;
    Sample s_now = {};
    std::deque<Sample> s_hist;   // one sample every kStep seconds, kKeep seconds kept

    const double kStep = 5.0;
    const double kKeep = 660.0;   // the longest trend (600 s, track temperature) plus a minute

    // The sample 'ago' seconds before the newest one (or the oldest
    // there is if at least half that time is covered), else false.
    bool Ago(double ago, Sample& out)
    {
        if (s_hist.empty()) return false;
        const double want = s_now.et - ago;
        for (auto it = s_hist.rbegin(); it != s_hist.rend(); ++it)
            if (it->et <= want) { out = *it; return true; }
        if (s_now.et - s_hist.front().et >= ago * 0.5) { out = s_hist.front(); return true; }
        return false;
    }
}

void Conditions::Reset()
{
    std::lock_guard<std::mutex> lk(s_mx);
    s_valid = false;
    s_hist.clear();
}

void Conditions::OnScoring(const ScoringInfoV01& info)
{
    Sample s;
    s.et = info.mCurrentET;
    s.track = static_cast<float>(info.mTrackTemp);
    s.air = static_cast<float>(info.mAmbientTemp);
    s.rain = static_cast<float>(info.mRaining);
    s.wetMin = static_cast<float>(info.mMinPathWetness);
    s.wetMax = static_cast<float>(info.mMaxPathWetness);
    s.wetAvg = static_cast<float>(info.mAvgPathWetness);

    std::lock_guard<std::mutex> lk(s_mx);
    // Session restart / time going backwards: the history is no longer valid.
    if (!s_hist.empty() && s.et < s_hist.back().et - 1.0) s_hist.clear();
    s_now = s;
    s_valid = true;
    if (s_hist.empty() || s.et - s_hist.back().et >= kStep) s_hist.push_back(s);
    while (!s_hist.empty() && s.et - s_hist.front().et > kKeep) s_hist.pop_front();
}

bool Conditions::Draw(Renderer& renderer, int screenWidth, int screenHeight)
{
    ConditionsConfig& cfg = g_conditionsConfig;
    if (!cfg.enabled) return false;

    // Low tier (~5Hz): everything here comes from scoring (5Hz) or from a
    // forecast fetched every 30 s or more, so rebuild at most that often
    // and replay the last build on the frames in between. Bypassed in
    // layout mode so dragging/resizing stays smooth.
    static RenderThrottle s_throttle(0.2);
    if (!Layout::Active() && s_throttle.TryReplay(renderer))
        return true;
    RenderThrottle::Capture throttleCapture(s_throttle, renderer);

    const bool placeholder = Layout::Preview();

    Sample now, w1 = {}, t10 = {};
    bool haveW = false, haveT = false, valid;
    {
        std::lock_guard<std::mutex> lk(s_mx);
        valid = s_valid;
        now = s_now;
        haveW = Ago(60.0, w1);     // wetness / rain trend over the last minute
        haveT = Ago(600.0, t10);   // track temp trend over ten minutes
    }
    if (!valid && !placeholder) return false;

    const float s = static_cast<float>(screenHeight) / 2160.0f * (cfg.scale > 0.05f ? cfg.scale : 0.05f);
    const float textPx = 32.0f * s;
    const float bigPx = 44.0f * s;
    const float pad = 10.0f * s;
    // At least as wide as the widest wet line (user, 2026-12-01: "range" wording).
    const float halfW = fmaxf(210.0f * s, renderer.MeasureText("Wet 100%  range 100-100%  wetter", textPx) * 0.5f + 2.0f * pad);
    // Forecasts: game (rF2's own) and real (Open-Meteo), up to 5 tiles each.
    Weather::GamePoint gp[5];
    Weather::RealPoint rp[5];
    const char* gStatus = "";
    const char* rStatus = "";
    int ng = Weather::Game(gp, 5, gStatus);
    // With real-world weather rF2's web API still returns the session's
    // pre-set forecast, which the game is not using (e.g. 22C forecast at an
    // 8C track). A first point far from the live air temperature means that:
    // hide the GAME lines rather than show a forecast that is not in force.
    // Compared with both the node in force and the next one (the game blends
    // between them), with hysteresis so it does not flicker; when hidden the
    // title stays with a status line (review F141).
    // Over 6 C apart = not in force, back under 4 C = in force again.
    static bool s_gameInForce = true;
    if (ng > 0 && valid)
    {
        float d = fabsf(gp[0].tempC - now.air);
        if (ng > 1) { const float d1 = fabsf(gp[1].tempC - now.air); if (d1 < d) d = d1; }
        const float lo = ng > 1 ? fminf(gp[0].tempC, gp[1].tempC) : gp[0].tempC;
        const float hi = ng > 1 ? fmaxf(gp[0].tempC, gp[1].tempC) : gp[0].tempC;
        if (now.air >= lo && now.air <= hi) d = 0.0f;
        if (s_gameInForce && d > 6.0f) s_gameInForce = false;
        else if (!s_gameInForce && d < 4.0f) s_gameInForce = true;
    }
    if (ng > 0 && !s_gameInForce) { ng = 0; gStatus = "not in force (real weather?)"; }
    const int nr = Weather::Real(rp, 5, rStatus);
    bool showReal = cfg.realWeather;
    // Dry forecast: hide the tiles unless some point reaches 20% rain
    // (user, 2026-12-01). Always shown while placing the box.
    float maxRain = 0.0f;
    for (int i = 0; i < ng; ++i) maxRain = fmaxf(maxRain, gp[i].rainChance);
    if (showReal) for (int i = 0; i < nr; ++i) maxRain = fmaxf(maxRain, rp[i].rainChance);
    const bool showFc = placeholder || !cfg.hideDryForecast || maxRain >= 0.2f;
    const bool showGame = showFc;
    const int maxStrips = 1 + (showReal ? 1 : 0);
    showReal = showReal && showFc;
    const float smallPx = textPx * 0.85f;
    const float tinyPx = textPx * 0.7f;
    const float iconH = textPx * 1.2f;
    const float tileH = tinyPx + iconH + smallPx + tinyPx + pad;
    const float gaugeH = tinyPx + textPx * 0.45f + pad;
    auto boxH = [&](int n) { return bigPx + gaugeH + 3.0f * textPx + 5.0f * pad + n * (smallPx + tileH + pad) + (n ? pad : 0.0f) + pad; };
    // The layout box is always the biggest the box can get (user, 2026-12-01):
    // it never changes from what was placed, dry or not (2026-12-14).
    const float halfH = boxH(maxStrips) * 0.5f;
    const float cx = screenWidth * cfg.centerXFraction;
    const float cy = screenHeight * cfg.centerYFraction;
    Layout::Register("Track conditions", "Conditions", "CenterXFraction", "CenterYFraction",
                     &cfg.centerXFraction, &cfg.centerYFraction, cx, cy, halfW, halfH, &cfg.scale, "Scale");

    const bool prevBg = renderer.TextBackgroundEnabled();
    renderer.SetTextBackground(false);
    renderer.AddFilledRoundedRect(cx, cy, halfW, halfH, 8.0f * s, 0.0f, Config::Box("Conditions").r, Config::Box("Conditions").g, Config::Box("Conditions").b, Config::Box("Conditions").a);

    // Tyre call from average racing-line wetness against the crossover.
    const float cross = cfg.wetsAtWetness;
    const float wet = now.wetAvg;
    const float dWet = haveW ? now.wetAvg - w1.wetAvg : 0.0f;
    const float dRain = haveW ? now.rain - w1.rain : 0.0f;
    const char* call; float r, g, b;
    if (wet >= cross) { call = "WETS"; r = 0.3f; g = 0.6f; b = 1.0f; }
    // rF2 reports wetness in coarse steps, so the average alone can jump
    // past the amber band: also amber when the wettest part of the line is
    // past the crossover (review F139).
    else if (wet >= cross - cfg.nearMargin || now.wetMax >= cross)
    { call = (dWet > 0.002f || dRain > 0.005f) ? "SLICKS - wets soon" : "SLICKS - near crossover"; r = 1.0f; g = 0.75f; b = 0.15f; }
    else { call = "SLICKS"; r = 0.35f; g = 0.9f; b = 0.4f; }

    float y = cy - halfH + pad;
    renderer.AddText(cx, y, call, bigPx, r, g, b, 1.0f, Renderer::HAlign::Center);
    y += bigPx + pad;

    auto trend = [](float d, float eps, const char* up, const char* down) { return d > eps ? up : (d < -eps ? down : "steady"); };

    char line[96];
    // Wetness gauge (2026-12-01): bar from dry to soaked, a band for the
    // driest-to-wettest part of the racing line, a white marker for the
    // average and an amber tick at the wets crossover.
    {
        const float x0 = cx - halfW + 2.0f * pad, x1 = cx + halfW - 2.0f * pad, bw = x1 - x0;
        const float c0 = fminf(fmaxf(cross - cfg.nearMargin, 0.0f), 1.0f), c1 = fminf(fmaxf(cross, 0.0f), 1.0f);
        renderer.AddText(x0, y, "dry", tinyPx, 0.6f, 0.6f, 0.6f, 1.0f, Renderer::HAlign::Left);
        renderer.AddText(x0 + bw * c1, y, "wets", tinyPx, 1.0f, 0.75f, 0.15f, 1.0f, Renderer::HAlign::Center);
        renderer.AddText(x1, y, "soaked", tinyPx, 0.6f, 0.6f, 0.6f, 1.0f, Renderer::HAlign::Right);
        y += tinyPx;
        const float bh = textPx * 0.45f, by = y + bh * 0.5f;
        renderer.NoteArea(x0, y - tinyPx, x1, y + bh, "#wetbar");
        renderer.AddFilledRect(x0 + bw * c0 * 0.5f, by, bw * c0 * 0.5f, bh * 0.5f, 0.0f, 0.25f, 0.26f, 0.28f, 0.9f);
        renderer.AddFilledRect(x0 + bw * (c0 + c1) * 0.5f, by, bw * (c1 - c0) * 0.5f, bh * 0.5f, 0.0f, 0.45f, 0.36f, 0.15f, 0.9f);
        renderer.AddFilledRect(x0 + bw * (c1 + 1.0f) * 0.5f, by, bw * (1.0f - c1) * 0.5f, bh * 0.5f, 0.0f, 0.12f, 0.29f, 0.5f, 0.9f);
        const float lo = fminf(fmaxf(now.wetMin, 0.0f), 1.0f), hi = fminf(fmaxf(now.wetMax, 0.0f), 1.0f);
        if (hi > lo) renderer.AddFilledRect(x0 + bw * (lo + hi) * 0.5f, by, bw * (hi - lo) * 0.5f, bh * 0.25f, 0.0f, 0.6f, 0.8f, 1.0f, 0.6f);
        renderer.AddFilledRect(x0 + bw * c1, by, 1.5f * s, bh * 0.7f, 0.0f, 1.0f, 0.75f, 0.15f, 1.0f);
        renderer.AddFilledRect(x0 + bw * fminf(fmaxf(wet, 0.0f), 1.0f), by, 3.0f * s, bh * 0.8f, 0.0f, 1.0f, 1.0f, 1.0f, 1.0f);
        y += bh + pad;
    }
    sprintf_s(line, "Wet %.0f%%  range %.0f-%.0f%%  %s", wet * 100.0f, now.wetMin * 100.0f, now.wetMax * 100.0f,
              haveW ? trend(dWet, 0.002f, "wetter", "drying") : "");
    renderer.AddText(cx, y, line, textPx, 0.95f, 0.95f, 0.95f, 1.0f, Renderer::HAlign::Center);
    y += textPx + pad;

    sprintf_s(line, "Rain %.0f%%  %s", now.rain * 100.0f, haveW ? trend(dRain, 0.005f, "heavier", "easing") : "");
    renderer.AddText(cx, y, line, textPx, now.rain > 0.0f ? 0.6f : 0.95f, now.rain > 0.0f ? 0.8f : 0.95f, 0.95f, 1.0f, Renderer::HAlign::Center);
    y += textPx + pad;

    // Ago may return as little as 5 minutes: scale to a true 10-minute rate (review F145).
    if (haveT && now.et - t10.et > 1.0)
        sprintf_s(line, "Track %.0fC (%+.1f/10m)  Air %.0fC", now.track,
                  (now.track - t10.track) * 600.0 / (now.et - t10.et), now.air);
    else sprintf_s(line, "Track %.0fC  Air %.0fC", now.track, now.air);
    renderer.AddText(cx, y, line, textPx, 0.95f, 0.95f, 0.95f, 1.0f, Renderer::HAlign::Center);
    y += textPx + 2.0f * pad;

    // Forecast tiles (2026-12-01): one per point -- time, sky icon, rain
    // chance and temperature (rain mm for REAL when it rains), the tile
    // tinted from grey (dry) to blue (wet).
    auto cloud = [&](float x, float yc, float u, float k)
    {
        renderer.AddFilledCircle(x - 0.32f * u, yc + 0.05f * u, 0.22f * u, k, k, k, 1.0f, 16);
        renderer.AddFilledCircle(x + 0.02f * u, yc - 0.1f * u, 0.3f * u, k, k, k, 1.0f, 16);
        renderer.AddFilledCircle(x + 0.32f * u, yc + 0.06f * u, 0.2f * u, k, k, k, 1.0f, 16);
        renderer.AddFilledRect(x, yc + 0.16f * u, 0.32f * u, 0.1f * u, 0.0f, k, k, k, 1.0f);
    };
    auto icon = [&](float x, float yc, float u, int sky)
    {
        if (sky <= 0) { renderer.AddFilledCircle(x, yc, 0.32f * u, 0.95f, 0.79f, 0.3f, 1.0f, 24); return; }
        if (sky <= 2) renderer.AddFilledCircle(x - 0.2f * u, yc - 0.18f * u, 0.24f * u, 0.95f, 0.79f, 0.3f, 1.0f, 20);
        const float k = sky >= 10 ? 0.5f : (sky >= 4 ? 0.65f : 0.85f);
        cloud(x, sky >= 5 ? yc - 0.12f * u : yc, u, k);
        if (sky >= 10)
        {
            renderer.AddLine(x + 0.05f * u, yc + 0.15f * u, x - 0.1f * u, yc + 0.35f * u, 2.5f * s, 1.0f, 0.85f, 0.2f, 1.0f);
            renderer.AddLine(x - 0.1f * u, yc + 0.35f * u, x + 0.08f * u, yc + 0.35f * u, 2.5f * s, 1.0f, 0.85f, 0.2f, 1.0f);
            renderer.AddLine(x + 0.08f * u, yc + 0.35f * u, x - 0.06f * u, yc + 0.55f * u, 2.5f * s, 1.0f, 0.85f, 0.2f, 1.0f);
        }
        else if (sky >= 5)
        {
            const int drops = sky == 5 ? 1 : (sky <= 7 ? 2 : (sky == 8 ? 3 : 4));
            for (int d = 0; d < drops; ++d)
            {
                const float dx = (d - (drops - 1) * 0.5f) * 0.18f * u;
                renderer.AddLine(x + dx, yc + 0.22f * u, x + dx - 0.06f * u, yc + 0.45f * u, 2.0f * s, 0.55f, 0.75f, 1.0f, 1.0f);
            }
        }
    };
    struct Tile { char when[12]; int sky; float rain; char sub[16]; };
    auto strip = [&](const char* title, const Tile* t, int n, const char* status)
    {
        renderer.AddText(cx, y, title, smallPx, 1.0f, 0.85f, 0.4f, 1.0f, Renderer::HAlign::Center);
        y += smallPx;
        if (n <= 0)
        {
            renderer.AddText(cx, y + (tileH - smallPx) * 0.5f, status, smallPx, 0.6f, 0.6f, 0.6f, 1.0f, Renderer::HAlign::Center);
            y += tileH + pad;
            return;
        }
        const float gap = 4.0f * s;
        const float w = (2.0f * halfW - 2.0f * pad - gap * (n - 1)) / n;
        for (int i = 0; i < n; ++i)
        {
            const float tx = cx - halfW + pad + w * 0.5f + i * (w + gap);
            const float c = fminf(fmaxf(t[i].rain, 0.0f), 1.0f);
            renderer.AddFilledRoundedRect(tx, y + tileH * 0.5f, w * 0.5f, tileH * 0.5f, 4.0f * s, 0.0f,
                                          0.17f - 0.05f * c, 0.18f + 0.11f * c, 0.19f + 0.33f * c, 0.9f);
            float ty = y + pad * 0.5f;
            renderer.AddText(tx, ty, t[i].when, tinyPx, 0.75f, 0.75f, 0.75f, 1.0f, Renderer::HAlign::Center);
            ty += tinyPx;
            icon(tx, ty + iconH * 0.5f, iconH, t[i].sky);
            ty += iconH;
            sprintf_s(line, "%.0f%%", c * 100.0f);
            if (c >= 0.2f) renderer.AddText(tx, ty, line, smallPx, 0.7f, 0.85f, 1.0f, 1.0f, Renderer::HAlign::Center);
            else renderer.AddText(tx, ty, line, smallPx, 0.95f, 0.95f, 0.95f, 1.0f, Renderer::HAlign::Center);
            ty += smallPx;
            renderer.AddText(tx, ty, t[i].sub, tinyPx, 0.75f, 0.75f, 0.75f, 1.0f, Renderer::HAlign::Center);
        }
        y += tileH + pad;
    };
    if (showGame)
    {
        Tile t[5];
        for (int i = 0; i < ng; ++i)
        {
            if (gp[i].minutesAhead <= 0.0f) strcpy_s(t[i].when, "now");
            else if (gp[i].minutesAhead < 90.0f) sprintf_s(t[i].when, "+%.0fm", gp[i].minutesAhead);
            else sprintf_s(t[i].when, "+%.1fh", gp[i].minutesAhead / 60.0f);
            t[i].sky = gp[i].sky; t[i].rain = gp[i].rainChance;
            sprintf_s(t[i].sub, "%.0fC", gp[i].tempC);
        }
        strip("GAME forecast", t, ng, gStatus);
    }
    if (showReal)
    {
        // Open-Meteo has no sky type: pick an icon from rain chance and amount.
        Tile t[5];
        for (int i = 0; i < nr; ++i)
        {
            if (rp[i].hoursAhead <= 0) strcpy_s(t[i].when, "now");
            else sprintf_s(t[i].when, "+%dh", rp[i].hoursAhead);
            const float c = rp[i].rainChance, mm = rp[i].rainMm;
            t[i].sky = c < 0.1f ? 1 : (c < 0.3f ? 3 : (mm < 0.3f ? 6 : (mm < 1.5f ? 8 : 9)));
            t[i].rain = c;
            if (mm >= 0.05f) sprintf_s(t[i].sub, "%.1fmm", mm); else sprintf_s(t[i].sub, "%.0fC", rp[i].tempC);
        }
        strip("REAL forecast", t, nr, rStatus);
    }

    renderer.SetTextBackground(prevBg);
    return true;
}
