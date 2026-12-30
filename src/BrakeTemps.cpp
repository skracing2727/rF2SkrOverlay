#include "BrakeTemps.h"
#include "InternalsPlugin.hpp"
#include "Renderer.h"
#include "Config.h"
#include "Layout.h"
#include "RenderThrottle.h"
#include "Log.h"
#include "RealtimeState.h"
#include <cctype>
#include <cstring>
#include <atomic>
#include <cmath>
#include <cstdio>

// What the box shows and its threads: see BrakeTemps.h.

namespace
{
    // Published to the render thread. Wheel order FL, FR, RL, RR (rF2's).
    std::atomic<float> s_now[4];
    std::atomic<float> s_lastMin[4];
    std::atomic<float> s_lastMax[4];
    std::atomic<bool> s_haveNow{ false };
    std::atomic<bool> s_haveLast{ false };

    // Telemetry thread only: the lap being driven.
    long s_lapNumber = -1;
    double s_lapStartET = -1.0;
    float s_curMin[4], s_curMax[4];
    bool s_curAny = false;
    bool s_resetPending = true;

    void StartLap(long lap, double startET)
    {
        s_lapNumber = lap;
        s_lapStartET = startET;
        s_curAny = false;
    }

    struct Band { float coldC, goodFromC, goodToC, hotC; };

    // Per-car-type bands (C), matched on the car key and class, first match
    // wins (so "992 GT3 Cup" is a Cup, not a GT3). From the user's own
    // recorded brake temps (UserData\Log\SkrTelemetry, 2026-11-27) where
    // there was data, general brake knowledge otherwise. No match: the INI.
    struct CarBand { const char* const* keys; Band band; const char* name; };
    const char* const kCarbonTop[] = { "ts050", "lmp1", "formula e", "formulae", "formula_e", "sc2018", "f1_20", "f1 20", nullptr };
    const char* const kCarbonSf[]  = { "superformula", "super formula", "indy", "ir18", "ir-18", "dallarair", nullptr };
    const char* const kRadical[]   = { "radical", "lmp3", "norma", "ligier", "jsp320", nullptr };
    const char* const kCupra[]     = { "cupra", nullptr };   // before "cup", which it contains
    const char* const kCup[]       = { "cup", "gt4", nullptr };
    const char* const kGte[]       = { "gte", "rsr", "m8", nullptr };
    const char* const kGtx[]       = { "gtx", nullptr };
    const char* const kGt3[]       = { "gt3", nullptr };
    const char* const kTouring[]   = { "btcc", "ngtc", "tcr", "civic", "i30", "corolla", "levorg", nullptr };
    const char* const kHistoric[]  = { "historic", "1976", "1977", "f1_76", "f1_77", "f1 76", "f1 77", "eve", nullptr };
    const char* const kJunior[]    = { "gp3", "f3", "formularenault", "formula renault", "fr35", "fr3.5", "tatuus",
                                       "usf", "formula ford", "formula_ford", "ft-50", "ft-60", "pm-18", nullptr };
    const CarBand kCarBands[] = {
        { kCarbonTop, { 350.0f, 400.0f, 900.0f, 1000.0f }, "carbon (LMP1/FE/F1)" },
        { kCarbonSf,  { 300.0f, 400.0f, 750.0f, 900.0f },  "carbon (SF/Indy)" },
        { kRadical,   { 200.0f, 250.0f, 550.0f, 650.0f },  "Radical/LMP3" },
        { kCupra,     { 150.0f, 200.0f, 500.0f, 600.0f },  "touring" },
        { kCup,       { 200.0f, 250.0f, 550.0f, 650.0f },  "Porsche Cup/GT4" },
        { kGte,       { 250.0f, 300.0f, 600.0f, 700.0f },  "GTE" },
        { kGtx,       { 250.0f, 350.0f, 650.0f, 750.0f },  "Nissan GTX" },
        { kGt3,       { 200.0f, 300.0f, 600.0f, 700.0f },  "GT3" },
        { kTouring,   { 150.0f, 200.0f, 500.0f, 600.0f },  "touring" },
        { kHistoric,  { 150.0f, 200.0f, 500.0f, 600.0f },  "historic" },
        { kJunior,    { 250.0f, 300.0f, 650.0f, 750.0f },  "GP3/F3" },
    };

    // The band for the current car, rechecked every 2 s (the key changes
    // only on a car change).
    Band CurrentBand(const BrakeTempsConfig& c)
    {
        const Band ini = { c.coldC, c.goodFromC, c.goodToC, c.hotC };
        if (!c.autoRanges) return ini;
        static ULONGLONG s_ms = 0;
        static Band s_band = ini;
        static char s_lastKey[256] = "";
        const ULONGLONG now = GetTickCount64();
        if (s_ms != 0 && now - s_ms < 2000) return s_band;
        s_ms = now;
        char key[128] = "", cls[128] = "";
        VehicleKey::Get(key, sizeof(key));
        VehicleKey::GetClass(cls, sizeof(cls));
        char both[256];
        sprintf_s(both, "%s|%s", key, cls);
        for (char* q = both; *q; ++q) *q = static_cast<char>(tolower(static_cast<unsigned char>(*q)));
        s_band = ini;
        const char* picked = "INI";
        for (const CarBand& cb : kCarBands)
        {
            bool hit = false;
            for (int i = 0; cb.keys[i] && !hit; ++i) hit = strstr(both, cb.keys[i]) != nullptr;
            if (hit) { s_band = cb.band; picked = cb.name; break; }
        }
        if (strcmp(both, s_lastKey) != 0)
        {
            strcpy_s(s_lastKey, both);
            Log::Write("BrakeTemps: car '%s' -> %s band %.0f/%.0f/%.0f/%.0f", both, picked,
                       s_band.coldC, s_band.goodFromC, s_band.goodToC, s_band.hotC);
        }
        return s_band;
    }

    // Blue -> green -> orange -> red over the four thresholds (C).
    void TempColour(float t, const Band& c, float& r, float& g, float& b)
    {
        const float blue[3] = { 0.35f, 0.6f, 1.0f };
        const float green[3] = { 0.3f, 0.9f, 0.35f };
        const float orange[3] = { 1.0f, 0.6f, 0.1f };
        const float red[3] = { 1.0f, 0.2f, 0.2f };
        auto mix = [&](const float* a, const float* z, float f)
        {
            f = f < 0.0f ? 0.0f : (f > 1.0f ? 1.0f : f);
            r = a[0] + (z[0] - a[0]) * f; g = a[1] + (z[1] - a[1]) * f; b = a[2] + (z[2] - a[2]) * f;
        };
        if (t <= c.coldC)        mix(blue, blue, 0.0f);
        else if (t < c.goodFromC) mix(blue, green, (t - c.coldC) / (c.goodFromC - c.coldC + 0.001f));
        else if (t <= c.goodToC)  mix(green, green, 0.0f);
        else if (t < c.hotC)      mix(green, orange, (t - c.goodToC) / (c.hotC - c.goodToC + 0.001f));
        else                      mix(orange, red, (t - c.hotC) / 50.0f);
    }
}

void BrakeTemps::Reset()
{
    s_haveNow = false;
    s_haveLast = false;
    s_resetPending = true;   // telemetry thread restarts its lap
}

void BrakeTemps::OnTelemetry(const TelemInfoV01& info)
{
    if (s_resetPending)
    {
        s_resetPending = false;
        // Joined partway round: the start time is left unknown, so this lap is
        // not shown as a whole one at the next line.
        const bool fromStart = info.mElapsedTime - info.mLapStartET < 1.0;
        StartLap(info.mLapNumber, fromStart ? info.mLapStartET : -1.0);
    }

    float t[4];
    bool any = false;
    for (int w = 0; w < 4; ++w)
    {
        // Kelvin in practice, despite the header's "Celsius" (own recordings
        // start at ~294 = ambient; TinyPedal also subtracts 273.15).
        const double k = info.mWheel[w].mBrakeTemp;
        if (k > 1.0) any = true;
        t[w] = static_cast<float>(k - 273.15);
        s_now[w] = t[w];
    }
    s_haveNow = any;
    static bool logged = false;
    if (!logged && any) { logged = true; Log::Write("BrakeTemps: first telemetry FL %.0f FR %.0f RL %.0f RR %.0f", t[0], t[1], t[2], t[3]); }

    // Lap rollover: publish the finished lap's min/max if it was a real lap
    // (seen from its start and over 20 s long).
    if (info.mLapNumber != s_lapNumber)
    {
        const bool full = s_curAny && s_lapNumber >= 0 && s_lapStartET >= 0.0
                          && info.mLapStartET - s_lapStartET > 20.0;
        if (full)
        {
            for (int w = 0; w < 4; ++w) { s_lastMin[w] = s_curMin[w]; s_lastMax[w] = s_curMax[w]; }
            s_haveLast = true;
        }
        StartLap(info.mLapNumber, info.mLapStartET);
    }
    if (!any) return;
    if (!s_curAny)
    {
        for (int w = 0; w < 4; ++w) { s_curMin[w] = t[w]; s_curMax[w] = t[w]; }
        s_curAny = true;
        return;
    }
    for (int w = 0; w < 4; ++w)
    {
        if (t[w] < s_curMin[w]) s_curMin[w] = t[w];
        if (t[w] > s_curMax[w]) s_curMax[w] = t[w];
    }
}

bool BrakeTemps::Draw(Renderer& renderer, int screenWidth, int screenHeight)
{
    BrakeTempsConfig& cfg = g_brakeTempsConfig;
    if (!cfg.enabled) return false;
    const bool placeholder = Layout::Preview();

    // Numbers at 5 Hz (performance rules); bypassed in layout mode.
    static RenderThrottle s_throttle(0.2);
    if (!Layout::Active() && s_throttle.TryReplay(renderer))
        return true;
    RenderThrottle::Capture throttleCapture(s_throttle, renderer);

    const float s = static_cast<float>(screenHeight) / 2160.0f * (cfg.scale > 0.05f ? cfg.scale : 0.05f);
    const float textPx = 34.0f * s;
    const float headPx = 24.0f * s;
    const float pad = 12.0f * s;

    const bool showCol[3] = { cfg.showNow, cfg.showMin, cfg.showMax };
    const char* const colName[3] = { "now", "min", "max" };
    int nCols = 0;
    for (int c = 0; c < 3; ++c) if (showCol[c]) ++nCols;

    const float colW = renderer.MeasureText("8888", textPx);
    const float labelW = renderer.MeasureText("Front", textPx) + pad;
    const float sideGap = pad * 2.0f;
    const float groupW = (nCols > 0 ? nCols : 1) * colW;
    const float halfW = (pad * 2.0f + labelW + groupW * 2.0f + sideGap) * 0.5f;
    const float rowsH = headPx * 2.2f + textPx * 2.0f;
    const float halfH = (rowsH + pad * 2.0f) * 0.5f;
    const float cx = screenWidth * cfg.centerXFraction;
    const float cy = screenHeight * cfg.centerYFraction;
    Layout::Register("Brake temps", "BrakeTemps", "CenterXFraction", "CenterYFraction",
                     &cfg.centerXFraction, &cfg.centerYFraction, cx, cy, halfW, halfH, &cfg.scale, "Scale");

    const bool prevBg = renderer.TextBackgroundEnabled();
    renderer.SetTextBackground(false);
    renderer.AddFilledRoundedRect(cx, cy, halfW, halfH, 8.0f * s, 0.0f, Config::Box("BrakeTemps").r, Config::Box("BrakeTemps").g, Config::Box("BrakeTemps").b, Config::Box("BrakeTemps").a);

    const float left = cx - halfW + pad;
    const float top = cy - halfH + pad;
    const float groupX[2] = { left + labelW, left + labelW + groupW + sideGap };   // left wheel, right wheel
    const float dim = 0.7f;

    // Header: LEFT / RIGHT over each group, then the column names.
    for (int side = 0; side < 2; ++side)
        renderer.AddText(groupX[side] + groupW * 0.5f, top, side == 0 ? "LEFT" : "RIGHT", headPx,
                         dim, dim, dim, 1.0f, Renderer::HAlign::Center);
    if (nCols == 0)
    {
        renderer.AddText(cx, top + headPx * 1.1f, "no columns on", headPx, dim, dim, dim, 1.0f, Renderer::HAlign::Center);
    }
    for (int side = 0; side < 2; ++side)
    {
        int k = 0;
        for (int c = 0; c < 3; ++c)
        {
            if (!showCol[c]) continue;
            renderer.AddText(groupX[side] + colW * (k + 0.5f), top + headPx * 1.1f, colName[c], headPx,
                             dim, dim, dim, 1.0f, Renderer::HAlign::Center);
            ++k;
        }
    }

    const Band band = CurrentBand(cfg);
    const bool fahrenheit = !g_gearDisplayConfig.speedUnitsKmh;   // same units as the speed box
    if (nCols > 0)
        renderer.AddText(left, top + headPx * 1.1f, fahrenheit ? "F" : "C", headPx, dim, dim, dim, 1.0f, Renderer::HAlign::Left);
    const bool haveNow = s_haveNow.load();
    const bool haveLast = s_haveLast.load();
    for (int row = 0; row < 2; ++row)   // 0 = front, 1 = rear
    {
        const float y = top + headPx * 2.2f + row * textPx;
        renderer.AddText(left, y, row == 0 ? "Front" : "Rear", textPx, 0.9f, 0.9f, 0.9f, 1.0f, Renderer::HAlign::Left);
        for (int side = 0; side < 2; ++side)
        {
            const int w = row * 2 + side;
            int k = 0;
            for (int c = 0; c < 3; ++c)
            {
                if (!showCol[c]) continue;
                float v = 0.0f;
                bool have = false;
                if (c == 0) { v = s_now[w].load(); have = haveNow; }
                else if (c == 1) { v = s_lastMin[w].load(); have = haveLast; }
                else { v = s_lastMax[w].load(); have = haveLast; }
                if (placeholder && !have) { v = c == 1 ? 300.0f : (c == 2 ? 650.0f : 450.0f); have = true; }
                char buf[16];
                float r = dim, g = dim, b = dim;
                if (have)
                {
                    TempColour(v, band, r, g, b);
                    sprintf_s(buf, "%.0f", fahrenheit ? v * 1.8f + 32.0f : v);
                }
                else strcpy_s(buf, "--");
                renderer.AddText(groupX[side] + colW * (k + 0.5f), y, buf, textPx, r, g, b, 1.0f, Renderer::HAlign::Center);
                ++k;
            }
        }
    }

    renderer.SetTextBackground(prevBg);
    return true;
}
