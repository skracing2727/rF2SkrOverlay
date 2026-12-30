// See SessionMults.h.
#include "SessionMults.h"
#include "RenderThrottle.h"
#include "RealtimeState.h"
#include "Renderer.h"
#include "Config.h"
#include "Layout.h"
#include <cstdio>

bool SessionMults::Draw(Renderer& renderer, int screenWidth, int screenHeight)
{
    SessionMultsConfig& cfg = g_sessionMultsConfig;
    if (!cfg.enabled) return false;
    const int fuel = g_fuelMult.load(std::memory_order_relaxed);
    const int tyre = g_tireMult.load(std::memory_order_relaxed);
    const bool placeholder = Layout::Preview();
    if (fuel < 0 && tyre < 0 && !placeholder) return false;
    // Changes once a session at most: 5 Hz rebuild, replayed in between.
    static RenderThrottle s_throttle(0.2);
    if (!Layout::Active() && s_throttle.TryReplay(renderer))
        return true;
    RenderThrottle::Capture throttleCapture(s_throttle, renderer);

    const float s = static_cast<float>(screenHeight) / 2160.0f * (cfg.scale > 0.05f ? cfg.scale : 0.05f);
    const float textPx = 32.0f * s;
    const float pad = 10.0f * s;
    const float halfW = 105.0f * s;
    const float halfH = (2.0f * textPx + 3.0f * pad) * 0.5f;
    const float cx = screenWidth * cfg.centerXFraction;
    const float cy = screenHeight * cfg.centerYFraction;
    Layout::Register("Session multipliers", "SessionMults", "CenterXFraction", "CenterYFraction",
                     &cfg.centerXFraction, &cfg.centerYFraction, cx, cy, halfW, halfH, &cfg.scale, "Scale");

    const bool prevBg = renderer.TextBackgroundEnabled();
    renderer.SetTextBackground(false);
    renderer.AddFilledRoundedRect(cx, cy, halfW, halfH, 8.0f * s, 0.0f, Config::Box("SessionMults").r, Config::Box("SessionMults").g, Config::Box("SessionMults").b, Config::Box("SessionMults").a);

    // 1x white, 0x (off) grey, above 1x amber (faster use/wear than normal).
    auto row = [&](float y, const char* label, int mult)
    {
        renderer.AddText(cx - halfW + pad, y, label, textPx, 0.75f, 0.75f, 0.75f, 1.0f, Renderer::HAlign::Left);
        char v[16];
        float r = 0.95f, g = 0.95f, b = 0.95f;
        if (mult < 0) { sprintf_s(v, "--"); r = g = b = 0.6f; }
        else if (mult == 0) { sprintf_s(v, "off"); r = g = b = 0.6f; }
        else
        {
            sprintf_s(v, "%dx", mult);
            if (mult > 1) { r = 1.0f; g = 0.75f; b = 0.15f; }
        }
        renderer.AddText(cx + halfW - pad, y, v, textPx, r, g, b, 1.0f, Renderer::HAlign::Right);
    };
    float y = cy - halfH + pad;
    row(y, "FUEL", fuel);
    y += textPx + pad;
    row(y, "TYRES", tyre);

    renderer.SetTextBackground(prevBg);
    return true;
}
