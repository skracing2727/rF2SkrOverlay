#include "EngineTemps.h"
#include "InternalsPlugin.hpp"
#include "Renderer.h"
#include "Config.h"
#include "Layout.h"
#include "RenderThrottle.h"
#include "Log.h"
#include <atomic>
#include <cmath>
#include <cstdio>

// What the box shows and its threads: see EngineTemps.h.

namespace
{
    std::atomic<float> s_water{ 0.0f };
    std::atomic<float> s_oil{ 0.0f };
    std::atomic<bool> s_overheating{ false };
    std::atomic<bool> s_valid{ false };
    // Learned normal: set once the engine has warmed up (both temperatures
    // settled), then a slow average while driving at speed. Not simply after
    // a fixed time: a cold start then gave a normal far too low, and the box
    // stayed amber all session (review 2026-12-23, map-perf1).
    std::atomic<float> s_waterNorm{ 0.0f };
    std::atomic<float> s_oilNorm{ 0.0f };
    std::atomic<bool> s_learned{ false };
    std::atomic<bool> s_resetPending{ true };

    const float kLearnMinSeconds = 120.0f; // never settled before this much driving at speed
    const float kSettleTau = 30.0f;        // averaging time while warming up, s
    const int   kSettleSeconds = 60;       // settled: the averages moved less than
    const float kSettleC = 1.0f;           // this over that many seconds at speed
    const float kTau = 300.0f;             // averaging time constant once learned, s

    // Telemetry thread only: driving at speed so far, the warm-up averages,
    // and their value at each of the last kSettleSeconds such seconds.
    float s_learnSeconds = 0.0f;
    float s_waterAvg = 0.0f, s_oilAvg = 0.0f;
    float s_waterHist[kSettleSeconds], s_oilHist[kSettleSeconds];
    int s_histCount = 0;
}

void EngineTemps::Reset()
{
    s_valid = false;
    s_learned = false;
    s_resetPending = true;   // telemetry thread starts learning again
}

void EngineTemps::OnTelemetry(const TelemInfoV01& info)
{
    const float w = static_cast<float>(info.mEngineWaterTemp);
    const float o = static_cast<float>(info.mEngineOilTemp);
    s_water = w;
    s_oil = o;
    s_overheating = info.mOverheating;
    s_valid = w > 1.0f || o > 1.0f;
    static bool logged = false;
    if (!logged) { logged = true; Log::Write("EngineTemps: first telemetry water %.1f oil %.1f", w, o); }

    if (s_resetPending.exchange(false)) { s_learned = false; s_learnSeconds = 0.0f; s_histCount = 0; }

    const double v = sqrt(info.mLocalVel.x * info.mLocalVel.x + info.mLocalVel.z * info.mLocalVel.z);
    const float dt = static_cast<float>(info.mDeltaTime);
    if (v > 25.0 && dt > 0.0f && dt < 0.5f && !info.mOverheating)
    {
        if (!s_learned)
        {
            if (s_learnSeconds <= 0.0f) { s_waterAvg = w; s_oilAvg = o; }
            const float k = dt / kSettleTau;
            s_waterAvg += (w - s_waterAvg) * k;
            s_oilAvg += (o - s_oilAvg) * k;
            s_learnSeconds += dt;
            if (s_learnSeconds >= static_cast<float>(s_histCount + 1))   // once a second
            {
                const int at = s_histCount % kSettleSeconds;              // holds the averages of a minute ago
                if (s_learnSeconds >= kLearnMinSeconds && s_histCount >= kSettleSeconds
                    && fabsf(s_waterAvg - s_waterHist[at]) < kSettleC && fabsf(s_oilAvg - s_oilHist[at]) < kSettleC)
                {
                    // The temperatures now, not an average over the warm-up.
                    s_waterNorm = s_waterAvg;
                    s_oilNorm = s_oilAvg;
                    s_learned = true;
                    Log::Write("EngineTemps: normal water %.1f oil %.1f after %.0f s at speed", s_waterAvg, s_oilAvg, s_learnSeconds);
                }
                s_waterHist[at] = s_waterAvg;
                s_oilHist[at] = s_oilAvg;
                ++s_histCount;
            }
        }
        else
        {
            // Readings more than half the amber margin off normal do not move
            // it: a slow creep still reaches amber and amber does not fade by
            // itself (review F138), and a cool spell does not drag it down.
            const float k = dt / kTau;
            const float wn = s_waterNorm.load(), on = s_oilNorm.load();
            if (fabsf(w - wn) < 0.5f * g_engineTempsConfig.waterAmberMargin) s_waterNorm = wn + (w - wn) * k;
            if (fabsf(o - on) < 0.5f * g_engineTempsConfig.oilAmberMargin) s_oilNorm = on + (o - on) * k;
        }
    }
}

bool EngineTemps::Draw(Renderer& renderer, int screenWidth, int screenHeight)
{
    EngineTempsConfig& cfg = g_engineTempsConfig;
    if (!cfg.enabled) return false;
    const bool placeholder = Layout::Preview();
    static int lastWhy = -1;
    const int why = s_valid ? 1 : 0;
    if (why != lastWhy) { lastWhy = why; Log::Write("EngineTemps: drawing %s", why ? "yes" : "no (no temperature data)"); }
    // Drawn even with no data ("--"), so the box can always be found and a
    // car that reports no temperatures shows as such instead of vanishing.

    // Low tier (~5Hz): whole-degree temperatures that move over seconds,
    // so rebuild at most that often and replay the last build on the
    // frames in between. Bypassed in layout mode so dragging/resizing
    // stays smooth.
    static RenderThrottle s_throttle(0.2);
    if (!Layout::Active() && s_throttle.TryReplay(renderer))
        return true;
    RenderThrottle::Capture throttleCapture(s_throttle, renderer);

    const float s = static_cast<float>(screenHeight) / 2160.0f * (cfg.scale > 0.05f ? cfg.scale : 0.05f);
    const float textPx = 36.0f * s;
    const float pad = 12.0f * s;
    const float halfW = 190.0f * s;
    const float halfH = textPx + pad;
    const float cx = screenWidth * cfg.centerXFraction;
    const float cy = screenHeight * cfg.centerYFraction;
    Layout::Register("Engine temps", "EngineTemps", "CenterXFraction", "CenterYFraction",
                     &cfg.centerXFraction, &cfg.centerYFraction, cx, cy, halfW, halfH, &cfg.scale, "Scale");

    const bool prevBg = renderer.TextBackgroundEnabled();
    renderer.SetTextBackground(false);
    // No temperatures from this car (some mods report 0 to plugins): the
    // game's overheating flag is all there is, so show that as a status.
    if (!s_valid)
    {
        const bool hotNow = s_overheating.load();
        if (hotNow)
            renderer.AddFilledRoundedRect(cx, cy, halfW, halfH, 8.0f * s, 0.0f, 0.85f, 0.12f, 0.1f, 0.9f);
        else
            renderer.AddFilledRoundedRect(cx, cy, halfW, halfH, 8.0f * s, 0.0f, Config::Box("EngineTemps").r, Config::Box("EngineTemps").g, Config::Box("EngineTemps").b, Config::Box("EngineTemps").a);
        renderer.AddText(cx, cy - textPx * 0.5f, hotNow ? "OVERHEATING" : "Engine temp OK", textPx,
                         hotNow ? 1.0f : 0.4f, hotNow ? 1.0f : 0.9f, hotNow ? 1.0f : 0.45f, 1.0f, Renderer::HAlign::Center);
        renderer.SetTextBackground(prevBg);
        return true;
    }
    renderer.AddFilledRoundedRect(cx, cy, halfW, halfH, 8.0f * s, 0.0f, Config::Box("EngineTemps").r, Config::Box("EngineTemps").g, Config::Box("EngineTemps").b, Config::Box("EngineTemps").a);

    const bool learned = s_learned.load();
    const bool hot = s_overheating.load();
    const float vals[2] = { s_water.load(), s_oil.load() };
    const float norms[2] = { s_waterNorm.load(), s_oilNorm.load() };
    const float margins[2] = { cfg.waterAmberMargin, cfg.oilAmberMargin };
    const char* const names[2] = { "Water", "Oil" };
    for (int i = 0; i < 2; ++i)
    {
        float r = 0.95f, g = 0.95f, b = 0.95f;
        if (hot) { r = 1.0f; g = 0.3f; b = 0.25f; }
        else if (learned && vals[i] > norms[i] + margins[i]) { r = 1.0f; g = 0.75f; b = 0.15f; }
        char line[64];
        if (!s_valid)
        {
            sprintf_s(line, "%s --", names[i]);
            r = g = b = 0.7f;
        }
        else if (learned)
            sprintf_s(line, "%s %.0fC  (%+.0f)", names[i], vals[i], vals[i] - norms[i]);
        else
            sprintf_s(line, "%s %.0fC", names[i], vals[i]);
        renderer.AddText(cx, cy - halfH + pad + i * textPx, line, textPx, r, g, b, 1.0f, Renderer::HAlign::Center);
    }

    renderer.SetTextBackground(prevBg);
    return true;
}
