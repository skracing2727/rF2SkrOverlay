#pragma once
#include "Layout.h"
#include <algorithm>
#include <cstring>

// Finds out whether a place on the screen is free of boxes, for the controls
// layout mode adds by itself (track map rotation, side-bar sliders): used by
// TrackMap.cpp and ProximityHue.cpp. Render thread only. Its own header because
// it needs only Layout's list of boxes.
//
// When each box (Layout's index) was last drawn. 64 = Layout.cpp kMaxPanels:
// raise both together. The boxes of Shortcuts::Draw
// (messages, knob, rotary lists) come after the controls placed with this, so
// LayoutSpotNote is called after them, in layout mode, once a frame.
inline ULONGLONG g_layoutSpotSeenMs[64] = {};
inline void LayoutSpotNote()
{
    const int n = (std::min)(Layout::RegisteredCount(), 64);
    for (int i = 0; i < n; ++i)
    {
        const char* name; float x, y, w, h; bool seen;
        if (Layout::GetRegistered(i, &name, &x, &y, &w, &h, &seen) && seen) g_layoutSpotSeenMs[i] = GetTickCount64();
    }
}

// How much of a rectangle (centre and half size, backbuffer pixels) lies over
// boxes that are showing, in square pixels; 0 = a free spot. Used by layout
// mode's own controls (map rotation, side bars) to stay clear of the boxes.
// Room is kept above a box for its name and close button. 'skip': the Layout
// name of a box to leave out, or null.
inline float LayoutOverlap(float cx, float cy, float halfW, float halfH, float uiScale, const char* skip)
{
    const float side = 14.0f * uiScale, above = 48.0f * uiScale;
    float sum = 0.0f;
    const int n = Layout::RegisteredCount();
    for (int i = 0; i < n; ++i)
    {
        const char* name; float bx, by, hw, hh; bool seen;
        if (!Layout::GetRegistered(i, &name, &bx, &by, &hw, &hh, &seen)) continue;
        // Not drawn yet this frame: counts if it was within the last 300 ms.
        if (!seen && (i >= 64 || GetTickCount64() - g_layoutSpotSeenMs[i] > 300)) continue;
        if (skip && strcmp(name, skip) == 0) continue;
        const float w = (std::min)(cx + halfW, bx + hw + side) - (std::max)(cx - halfW, bx - hw - side);
        const float h = (std::min)(cy + halfH, by + hh + side) - (std::max)(cy - halfH, by - hh - above);
        if (w > 0.0f && h > 0.0f) sum += w * h;
    }
    return sum;
}
