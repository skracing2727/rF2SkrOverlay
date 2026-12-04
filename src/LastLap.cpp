#include "LastLap.h"
#include "InternalsPlugin.hpp"
#include "Renderer.h"
#include "Config.h"
#include "Layout.h"
#include <Windows.h>
#include <atomic>
#include <algorithm>

namespace
{
    // Scoring thread only.
    int s_playerLaps = -1;
    int s_leaderLaps = -1;
    bool s_leaderCrossedAfterTime = false;

    // Shared with the render thread.
    std::atomic<bool> g_onLastLap{ false };
    std::atomic<ULONGLONG> g_startTick{ 0 };
}

void LastLap::Clear()
{
    s_playerLaps = s_leaderLaps = -1;
    s_leaderCrossedAfterTime = false;
    g_onLastLap = false;
}

void LastLap::OnScoring(const ScoringInfoV01& info)
{
    if (info.mSession < 10 || info.mSession > 13 || info.mVehicle == nullptr)   // races only
    {
        if (g_onLastLap) Clear();
        return;
    }
    const VehicleScoringInfoV01* player = nullptr;
    const VehicleScoringInfoV01* leader = nullptr;
    for (long i = 0; i < info.mNumVehicles; ++i)
    {
        const VehicleScoringInfoV01& v = info.mVehicle[i];
        if (v.mIsPlayer) player = &v;
        if (v.mPlace == 1) leader = &v;
    }
    if (!player || !leader) return;

    if (player->mFinishStatus != 0)          // took the flag (or DNF/DQ): done
    {
        g_onLastLap = false;
        s_playerLaps = player->mTotalLaps;
        return;
    }

    const bool hasLapLimit = info.mMaxLaps > 0 && info.mMaxLaps < 100000;
    const bool hasTimeLimit = info.mEndET > 0.0 && info.mEndET < 1.0e8;
    const bool timeUp = hasTimeLimit && info.mCurrentET >= info.mEndET;

    // The leader crossing the line after the clock ran out starts the final lap.
    if (s_leaderLaps >= 0 && leader->mTotalLaps > s_leaderLaps && timeUp)
        s_leaderCrossedAfterTime = true;
    s_leaderLaps = leader->mTotalLaps;

    const bool crossed = s_playerLaps >= 0 && player->mTotalLaps > s_playerLaps;
    s_playerLaps = player->mTotalLaps;
    if (!crossed) return;

    const bool isLeader = (player == leader);
    bool last = false;
    if (hasLapLimit)
        last = isLeader ? (player->mTotalLaps >= info.mMaxLaps - 1)
                        : (leader->mTotalLaps >= info.mMaxLaps - 1);
    if (!last && timeUp)
        last = isLeader || s_leaderCrossedAfterTime || leader->mFinishStatus != 0;
    if (last && !g_onLastLap)
    {
        g_startTick = GetTickCount64();
        g_onLastLap = true;
    }
}

bool LastLap::Draw(Renderer& renderer, int screenWidth, int screenHeight)
{
    LastLapConfig& cfg = g_lastLapConfig;
    if (!cfg.enabled) return false;
    const bool preview = Layout::Preview();
    if (!g_onLastLap && !preview) return false;

    const double age = (GetTickCount64() - g_startTick.load()) / 1000.0;
    const double showS = cfg.showSeconds > 0.5f ? cfg.showSeconds : 0.5;
    const bool big = preview || age < showS;
    if (!big && !cfg.keepSmall) return false;

    const float sc = static_cast<float>(screenHeight) / 2160.0f * (cfg.scale > 0.05f ? cfg.scale : 0.05f);
    const float cx = screenWidth * cfg.centerXFraction;
    const float cy = screenHeight * cfg.centerYFraction;
    const float textPx = (big ? 110.0f : 40.0f) * sc;
    const float flagW = textPx * 0.9f, flagH = textPx * 0.6f;
    const float pad = textPx * 0.3f;
    const float textW = renderer.MeasureText("LAST LAP", textPx);
    const float halfW = (flagW + pad + textW) * 0.5f + pad;
    const float halfH = textPx * 0.5f + pad;
    // Registered at the big size so layout mode shows where the banner goes.
    {
        const float bigPx = 110.0f * sc;
        const float bw = (bigPx * 0.9f + bigPx * 0.3f + renderer.MeasureText("LAST LAP", bigPx)) * 0.5f + bigPx * 0.3f;
        Layout::Register("Last lap notice", "LastLap", "CenterXFraction", "CenterYFraction",
                         &cfg.centerXFraction, &cfg.centerYFraction, cx, cy, bw, bigPx * 0.5f + bigPx * 0.3f, &cfg.scale, "Scale");
    }

    // Fade the banner out over its last half second.
    float a = 1.0f;
    if (big && !preview && age > showS - 0.5) a = static_cast<float>((std::max)(0.0, (showS - age) / 0.5));
    if (big && a <= 0.01f && !cfg.keepSmall) return false;

    const bool prevBg = renderer.TextBackgroundEnabled();
    renderer.SetTextBackground(false);
    renderer.AddFilledRoundedRect(cx, cy, halfW, halfH, 10.0f * sc, 0.0f, 0.05f, 0.05f, 0.05f, 0.75f * a);
    // White flag on a pole.
    const float left = cx - halfW + pad;
    const float poleW = (std::max)(1.0f, flagW * 0.06f);
    renderer.AddFilledRect(left + poleW * 0.5f, cy, poleW * 0.5f, textPx * 0.5f, 0.0f, 0.75f, 0.75f, 0.75f, a);
    renderer.AddFilledRect(left + poleW + flagW * 0.45f, cy - textPx * 0.5f + flagH * 0.5f, flagW * 0.45f, flagH * 0.5f,
                           0.0f, 1.0f, 1.0f, 1.0f, a);
    renderer.AddText(left + flagW + pad, cy - textPx * 0.5f, "LAST LAP", textPx, 1.0f, 1.0f, 1.0f, a, Renderer::HAlign::Left);
    renderer.SetTextBackground(prevBg);
    return true;
}
