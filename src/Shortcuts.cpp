// See Shortcuts.h. In this order: the panel table and the list's entries, the
// wheel functions and their icons, sending keys to rF2, reading Controller.JSON,
// quick chat, the input thread, Poll (applies everything), Draw (list, chat,
// messages, knob box and wheel menu).
#include "CarLayout.h"
#include "Shortcuts.h"
#include "TrackAiw.h"
#include "EcoThread.h"
#include "SetupInfo.h"
#include "UpdateCheck.h"
#include "Renderer.h"
#include "Config.h"
#include "Layout.h"
#include "LapDelta.h"
#include "MiniSector.h"
#include "FuelTyrePanel.h"
#include "Log.h"
#include <string>
#include "Version.h"

#include "TrackMap.h"
#include "RealtimeState.h"
#include "GearDisplay.h"
#include "ButtonLog.h"
#include <Windows.h>
#define DIRECTINPUT_VERSION 0x0800
#include <dinput.h>
#pragma comment(lib, "dinput8.lib")
#pragma comment(lib, "dxguid.lib")
#include <vector>
#include <algorithm>
#include <atomic>
extern std::atomic<bool> g_resetTimingRequested;   // Plugin.cpp
#include <cmath>
#include <cstdio>
#include <cstring>

namespace
{
    struct Entry
    {
        const char* label;   // shown in the on-screen list
        const char* iniKey;  // Show<Element> key this persists to
        int key;             // virtual-key code, filled from config each poll
        bool visible;
    };

    // Same order as Shortcuts::Element. (The on-screen list has its own order,
    // kListOrder.) The letters and on/off states here are placeholders:
    // SyncFromConfig fills in the real ones from the INI.
    Entry g_entries[Shortcuts::ElementCount] =
    {
        { "Radar",                 "ShowRadar",          'R', true },
        { "Pedal trace",           "ShowPedalTrace",     'P', true },
        { "Frametime stats",       "ShowPerf",           'F', true },
        { "Gear + speed",          "ShowGear",           'G', true },
        { "Delta bar (session)",   "ShowLapDelta",       'D', true },
        { "Delta bar (best)",      "ShowBestDelta",      'A', true },
        { "Delta-speed strip",     "ShowMiniSector",     'M', false },
        { "Relative timing",       "ShowRelativeTiming", 'T', true },
        { "Fuel + tyres",          "ShowFuelTyre",       'U', true },
        { "Brake cue + beep",      "ShowBrakeCue",       'B', false },

        { "DRS sign + beep",       "ShowDrs",            'D', true },
        { "Clock",                 "ShowClock",          'C', true },
        { "Side proximity bars",   "ShowSideBar",        'S', true },
        { "Fuel box",              "ShowFuelPanel",      'N', true },
        { "Tyres box",             "ShowTyresPanel",     'Y', true },
        { "Brake bias box",        "ShowBrakeBiasPanel", 'K', true },
        { "Tyre lockup box",       "ShowTyreLockup",     'L', true },
        { "Shift stats",           "ShowShiftStats",     'V', true },
        { "Tyre temps (corner)",   "ShowTyreTemps",      'W', true },
        { "FFB spectrum",          "ShowFfbGraph",       0,   true },
        { "Track map",             "ShowTrackMap",       0,   true },
        { "DLL cost (by module)",  "ShowDllCost",        0,   false },
        { "Cover boxes",           "ShowCoverBoxes",     0,   false },
    };

    // Edge state for clicking a row in the list. Held here rather than in
    // Layout because this is a different gesture on a different surface --
    // Layout's own button state belongs to dragging panels.
    bool g_listClickDown = false;
    // Moving / resizing the list itself while it is open (no layout mode
    // needed): drag the title strip to move it, any corner square to resize
    // it with the opposite corner held in place.
    bool g_listMoving = false;
    float g_listGrabDX = 0.0f, g_listGrabDY = 0.0f;
    bool g_listResizing = false;
    float g_listAnchorX = 0.0f, g_listAnchorY = 0.0f, g_listSideX = 0.0f, g_listSideY = 0.0f;
    float g_listStartDist = 1.0f, g_listStartScale = 1.0f;

    bool g_listOpen = false;      // the list is a toggle; it also auto-closes
    // Drag state for the relative-timing "cars shown" slider in the list --
    // same absolute-position-slider convention ProximityHue.cpp's own
    // sliders use, held here since this is a different surface/gesture.
    bool g_carsSliderDragging = false;

    // Shortcut-list scrolling, for when the list is taller than the screen
    // below it. Scrolls by whole rows (the first row shown), since the
    // renderer has no clipping -- a row is either drawn whole or not at all.
    // Driven by a draggable bar, no mouse wheel (that needs a hook on the
    // game's window; only the settings window has one, SettingsBox.h).
    // Kept across opens, clamped every frame.
    int g_listFirstRow = 0;
    bool g_listScrollDragging = false;
    bool g_mapRotDragging = false; // the track map rotation slider
    bool g_mapSectorsDragging = false; // the track map mini-sector count slider
    bool g_coverGreyDragging = false;   // the cover box shade slider
    bool g_coverAlphaDragging = false;  // the cover box opacity slider
    bool g_beepDropDragging = false;    // the brake beep minimum speed drop slider
    float g_listScrollGrabPx = 0.0f; // cursor offset from the thumb's top while dragging
    // The input thread (JoyThreadProc): wheel buttons (the three rotaries of
    // the rotary menu and the track map colour mode buttons), the keyboard
    // hotkeys, the key presses the rotary menu sends, and rF2's Toggle
    // Cursor binding. Wheel buttons are read through DirectInput, which sees
    // all 128 buttons of a device. Polling devices is slow (a fraction of a
    // ms each), so it runs on its own thread at ~100 Hz -- fast enough for
    // an encoder's click pulse -- and hands over the counted clicks.
    HANDLE g_joyThread = nullptr;
    std::atomic<bool> g_joyStop{ false };
    std::atomic<bool> g_joyTried{ false };   // the input thread was started, or failed to (once per plugin start)
    // Track map colour mode buttons (TrackMapConfig::deltaPrevButton /
    // deltaNextButton): +1 per next press, -1 per previous, applied in Poll.
    std::atomic<int> g_mapModeSteps{ 0 };
    // Centre rotary (+1 next / -1 prev) over the on/off list, and presses of
    // the on/off button. Also fed by Home/End.
    std::atomic<int> g_elemSteps{ 0 };
    std::atomic<int> g_elemToggles{ 0 };
    // Per side rotary (0 = left, 1 = right): setting-pick clicks and up/down
    // presses. The picks are also fed by Insert/Delete and Page Up/Page Down.
    std::atomic<int> g_slotSel[2] = { 0, 0 };
    // Moza KS mode ([Shortcuts] MozaKsWheel, off by default): five wheel
    // controls, each with its own function picked on the assign menu. The two
    // button pairs are g_slotAdj 0 and 1 in both modes. +1 = up / clockwise.
    enum { kCtlLeftPair, kCtlRightPair, kCtlLeftRotary, kCtlCentreRotary, kCtlRightRotary, kCtlCount };
    const char* const kCtlName[kCtlCount] = { "Left buttons", "Right buttons", "Left rotary", "Centre rotary", "Right rotary" };
    std::atomic<int> g_slotAdj[kCtlCount];   // static storage: starts at 0

    // The wheel buttons in use: the INI's own, or the Moza KS's numbers while
    // that mode is on (the INI's are kept for when it is switched off again).
    ShortcutConfig WheelConfig()
    {
        ShortcutConfig w = g_shortcutConfig;
        w.stickRightButton = w.stickLeftButton = 0;
        if (!w.mozaKsWheel) return w;
        w.leftSettingUpButton = 20;  w.leftSettingDownButton = 21;
        w.rightSettingUpButton = 33; w.rightSettingDownButton = 34;
        w.leftKnobPrevButton = 26;   w.leftKnobNextButton = 27;
        w.centreKnobPrevButton = 28; w.centreKnobNextButton = 29;
        w.rightKnobPrevButton = 30;  w.rightKnobNextButton = 31;
        w.elementToggleButton = 23;
        w.chatUpButton = 5; w.chatDownButton = 7; w.chatSendButton = 1;
        w.stickRightButton = 6; w.stickLeftButton = 8;
        return w;
    }

    // The order both the mouse list and the centre rotary go through, in
    // groups. >= 0 and < ElementCount: a panel; >= 1000: an extra on/off row
    // (custom row id = code - 1000; 26 = reset timing tower, an action;
    // 35 = G-force circle, 36 = tyre wear spread, 37 = session multipliers, 46 = button log);
    // < 0: a group heading (-1 - index into kGroupName), shown in the mouse
    // list and skipped by the rotary.
    const char* const kGroupName[] = { "DRIVING", "TIMING", "FUEL, TYRES & BRAKES", "CAR & FFB", "TRACK & WEATHER", "SCREEN" };
    // "Escape": first entry of the centre rotary's list (not in the mouse
    // list). Toggling it presses Esc in rF2 -- closes the chat box (which
    // otherwise swallows the rotary keys as typed text) or backs out to the
    // garage -- and hides the rotary list.
    const int kCloseEntry = 9999;
    const int kListOrder[] = {
        kCloseEntry,
        -1, Shortcuts::Radar, Shortcuts::SideBar, Shortcuts::Gear, Shortcuts::ShiftStats, Shortcuts::TyreLockup,
            Shortcuts::Drs, Shortcuts::BrakeCue, Shortcuts::PedalTrace, 1045, 1046,
        -2, Shortcuts::LapDelta, Shortcuts::BestDelta, Shortcuts::MiniSector, Shortcuts::RelativeTiming,
            1028, 1027, 1041, 1042, 1025, 1026,
        -3, Shortcuts::FuelPanel, 1019, Shortcuts::TyresPanel, 1020, Shortcuts::TyreTemps, Shortcuts::BrakeBiasPanel,
            1031, 1032, 1033, 1034, 1037, 1036,
        -4, 1021, 1022, 1044, Shortcuts::FfbGraph, 1035,
        -5, Shortcuts::TrackMap, 1023, 1024,
        -6, Shortcuts::Clock, Shortcuts::CoverBoxes, Shortcuts::Perf, 1030, Shortcuts::DllCost, 1029, 1047,
    };
    const int kListOrderCount = static_cast<int>(sizeof(kListOrder) / sizeof(kListOrder[0]));
    const int kResetTowerCode = 1026;
    // An action too: opens the HUD layouts window (reset to tiled, or use a saved layout).
    const int kLayoutsCode = 1047;
    const int kUpdateCheckCode = 1029;
    // What the mouse list adds to an entry that is off: options are "off",
    // boxes are "hidden".
    const char* OffSuffix(int code)
    {
        switch (code)
        {
        case 1024: case 1025: case 1027: case kUpdateCheckCode: case 1032: case 1033: case 1034:
        case 1041: case 1042: case 1044: case 1045:
            return "   (off)";
        default:
            return "   (hidden)";
        }
    }
    // Rotary position: an index into kListOrder, always on an entry (never a heading).
    int g_elemIndex = 2;  // kListOrder[2] = Radar: [0] is Escape, [1] a heading (2026-11-24 review F196)

    // A 10-line window over a wrapping list for the rotary boxes: the
    // highlight moves, the window stays put until the highlight reaches the
    // last line at the top or bottom, then the window jumps 5 lines that
    // way (animated) so the highlight is back near the middle.
    struct ScrollWin
    {
        static const int kRows = 10;
        long long top = 0;          // unbounded; item = top mod count
        float anim = 0.0f;          // drawn top, easing towards 'top'
        bool init = false;
        bool wrap = true;           // false: the list stops at its first and last line
        LARGE_INTEGER last = {};
        void Update(int sel, int count)
        {
            LARGE_INTEGER now, freq;
            QueryPerformanceCounter(&now);
            QueryPerformanceFrequency(&freq);
            const float dt = last.QuadPart ? static_cast<float>(now.QuadPart - last.QuadPart) / static_cast<float>(freq.QuadPart) : 0.0f;
            last = now;
            if (count <= kRows) { top = 0; anim = 0.0f; init = true; return; }
            if (!wrap && (top < 0 || top > count - kRows)) init = false;   // was wrapping before
            const int rr = static_cast<int>(((sel - top) % count + count) % count);
            if (!init || rr >= kRows) { top = sel - kRows / 2; anim = static_cast<float>(top); init = true; }
            // Jump when the highlight steps onto the last (or first) line.
            // Half a window, so the highlight lands back in the middle.
            else if (rr >= kRows - 1) top += kRows / 2;
            else if (rr <= 0) top -= kRows / 2;
            if (!wrap)
            {
                top = (std::max)(0LL, (std::min)(static_cast<long long>(count - kRows), top));
                anim = (std::max)(0.0f, (std::min)(static_cast<float>(count - kRows), anim));
            }
            const float k = (std::min)(1.0f, dt * 14.0f);   // ~0.15 s slide
            anim += (static_cast<float>(top) - anim) * k;
            if (fabsf(anim - static_cast<float>(top)) < 0.002f) anim = static_cast<float>(top);
        }
    };
    ScrollWin g_elemWin, g_knobWin;

    // Cuts 's' down (ending "..") until it fits maxW at this text size.
    void FitText(const Renderer& renderer, char* s, size_t size, float maxW, float px)
    {
        if (renderer.MeasureText(s, px) <= maxW)
            return;
        char orig[160];
        strncpy_s(orig, s, _TRUNCATE);
        for (int n = static_cast<int>(strlen(orig)) - 1; n > 0; --n)
        {
            sprintf_s(s, size, "%.*s..", n, orig);
            if (renderer.MeasureText(s, px) <= maxW)
                return;
        }
    }

    // Draws a ScrollWin list in a box of FIXED width -- sized from every
    // item's name, so it does not move or resize as the selection changes.
    // Rows are numbered and left-aligned (" 1." .. "19.", so the names line
    // up); an item's value, if any, is right-aligned in its own column.
    // leftSide: the box's left edge is at edgeX (else its right edge).
    // label(i, name, value, r, g, b) fills item i's name (128) and value (64,
    // may be empty) and its colour.
    // Wheel buttons ship unbound (every wheel numbers them
    // differently), so the lists and the knob box say where to set them.
    const char* const kNoWheelHint = "Bind keys in the INI [Shortcuts] -- rotary encoders on your rig work best";
    bool AnyWheelButtonBound(const ShortcutConfig& w)
    {
        return w.centreKnobPrevButton > 0 || w.centreKnobNextButton > 0 || w.elementToggleButton > 0
            || w.leftKnobPrevButton > 0 || w.leftKnobNextButton > 0 || w.rightKnobPrevButton > 0 || w.rightKnobNextButton > 0
            || w.leftSettingUpButton > 0 || w.leftSettingDownButton > 0 || w.rightSettingUpButton > 0 || w.rightSettingDownButton > 0;
    }

    // A row's icon: (renderer, item, centre x, centre y, half-size, r, g, b, alpha).
    typedef void (*RowIconFn)(Renderer&, int, float, float, float, float, float, float, float);
    template <typename LabelFn>
    void DrawScrollList(Renderer& renderer, ScrollWin& win, int count, int sel, bool leftSide, float edgeX,
                        float centerY, float textPx, float s, float alpha, LabelFn label, const char* caption = nullptr,
                        RowIconFn icon = nullptr, float* outRect = nullptr,   // outRect: cx, cy, halfW, halfH
                        float minNameW = 0.0f, int minRows = 0)   // shared size for lists that take turns in one box
    {
        const float iconW = icon ? textPx * 1.4f : 0.0f;
        win.Update(sel, count);
        const int rows = (std::min)(count, ScrollWin::kRows);
        const int boxRows = (std::max)(rows, minRows);
        const float rowStep = textPx * 1.35f;
        const float padding = 14.0f * s;
        const float colGap = textPx * 1.0f;
        char name[128], value[64], numbered[160];
        float r, g, b;
        float nameW = 0.0f;
        for (int i = 0; i < count; ++i)
        {
            label(i, name, value, r, g, b);
            sprintf_s(numbered, "%2d. %s", i + 1, name);
            nameW = (std::max)(nameW, renderer.MeasureText(numbered, textPx) + iconW);
        }
        nameW = (std::max)(nameW, minNameW);
        const float valueW = renderer.MeasureText("0000000000000000", textPx);   // 16 characters
        const float boxW = nameW + colGap + valueW + 2.0f * padding;
        const float contentH = rows * rowStep;
        const float halfH = boxRows * rowStep * 0.5f + padding;
        const float left = leftSide ? edgeX : edgeX - boxW;
        const float cx = left + boxW * 0.5f;
        // Registered at its biggest size (user, 2026-12-01): the rect includes
        // the caption strip above the box (reserved even when the caption is
        // empty), and a caption wider than the box is drawn smaller to fit.
        const float capPx0 = textPx * 0.75f;
        if (outRect)
        {
            const float rTop = caption ? centerY - halfH - capPx0 * 1.6f - padding * 0.4f : centerY - halfH;
            const float rBottom = centerY + halfH;
            outRect[0] = cx; outRect[1] = (rTop + rBottom) * 0.5f;
            outRect[2] = boxW * 0.5f; outRect[3] = (rBottom - rTop) * 0.5f;
        }
        renderer.AddFilledRoundedRect(cx, centerY, boxW * 0.5f, halfH, 10.0f * s, 0.0f, 0.08f, 0.08f, 0.08f, 0.6f * alpha);
        if (caption && caption[0])
        {
            // Just above the box, on its own small dark strip.
            float capPx = capPx0;
            const float capRoom = boxW - 2.0f * padding;
            const float capW0 = renderer.MeasureText(caption, capPx);
            if (capW0 > capRoom && capW0 > 0.0f) capPx *= capRoom / capW0;
            const float capW = renderer.MeasureText(caption, capPx);
            const float capY = centerY - halfH - capPx * 1.6f;
            renderer.AddFilledRoundedRect(cx, capY + capPx * 0.5f, capW * 0.5f + padding, capPx * 0.5f + padding * 0.4f,
                                          6.0f * s, 0.0f, 0.08f, 0.08f, 0.08f, 0.6f * alpha);
            renderer.AddText(cx, capY, caption, capPx, 0.85f, 0.85f, 0.85f, alpha, Renderer::HAlign::Center);
        }
        const float top = centerY - contentH * 0.5f;
        const float base = floorf(win.anim);
        const float frac = win.anim - base;
        for (int k = -1; k <= rows; ++k)
        {
            const float slot = static_cast<float>(k) - frac;          // 0..rows-1 = fully inside
            const float vis = (std::min)((std::min)(slot + 1.0f, static_cast<float>(rows) - slot), 1.0f);
            if (vis <= 0.0f) continue;
            const long long item = static_cast<long long>(base) + k;
            const int i = static_cast<int>((item % count + count) % count);
            const float y = top + slot * rowStep;
            const bool selected = i == sel;
            if (selected)
                renderer.AddFilledRect(cx, y + textPx * 0.5f, boxW * 0.5f - padding * 0.5f, rowStep * 0.5f, 0.0f,
                                       1.0f, 1.0f, 1.0f, 0.18f * alpha * vis);
            label(i, name, value, r, g, b);
            sprintf_s(numbered, "%2d. %s", i + 1, name);
            const float a = (selected ? 1.0f : 0.7f) * alpha * vis;
            if (icon)
            {
                // After the number, before the name.
                const float numW = renderer.MeasureText("00. ", textPx);
                icon(renderer, i, left + padding + numW + textPx * 0.5f, y + textPx * 0.5f, textPx * 0.42f, r, g, b, a);
                char num[8];
                sprintf_s(num, "%2d. ", i + 1);
                renderer.AddText(left + padding, y, num, textPx, r, g, b, a, Renderer::HAlign::Left);
                renderer.AddText(left + padding + numW + iconW, y, name, textPx, r, g, b, a, Renderer::HAlign::Left);
            }
            else
                renderer.AddText(left + padding, y, numbered, textPx, r, g, b, a, Renderer::HAlign::Left);
            if (value[0])
            {
                FitText(renderer, value, sizeof(value), valueW, textPx);
                renderer.AddText(left + boxW - padding, y, value, textPx, r, g, b, a, Renderer::HAlign::Right);
            }
        }
    }

    int StepListOrder(int pos, int steps)
    {
        const int dir = steps > 0 ? 1 : -1;
        for (int k = 0; k < (steps > 0 ? steps : -steps); ++k)
            do { pos = ((pos + dir) % kListOrderCount + kListOrderCount) % kListOrderCount; }
            while (kListOrder[pos] < 0);
        return pos;
    }
    LARGE_INTEGER g_elemSelTime = {};   // last centre-rotary/on-off use; 0 = never

    // The functions a wheel control can have.
    // In list order, grouped (2026-11-23): brakes and chassis, engine and TC,
    // race strategy, HUD, cover boxes, driving position, lights.
    // A new one goes in here, in kKnobSettingName at the same place, and in the
    // group, icon, KnobAvailable, value and Poll switches. The INI stores a
    // control's function by its NAME: renaming one resets it for everybody.
    enum { kKnobAbs, kKnobBias, kKnobFrontArb, kKnobRearArb,
           kKnobTcLevel, kKnobTcCut, kKnobTcSlip, kKnobMixture, kKnobShiftTarget,
           kKnobFuelStint, kKnobFuelBox, kKnobRequiredStops, kKnobRaceLength, kKnobTyreWear, kKnobTyreTime,
           kKnobPitLimit, kKnobMapColour, kKnobRadarRange, kKnobPedalWindow, kKnobPitTime, kKnobFuelLaps, kKnobTyreLaps, kKnobLastLap,
           kKnobCoverOpacity, kKnobCoverShade,
           kKnobFov, kKnobSeatX, kKnobSeatY,
           kKnobHeadlights, kKnobSettingCount };
    const char* const kKnobSettingName[kKnobSettingCount] = {
        "ABS", "Brake bias", "Front anti-roll bar", "Rear anti-roll bar",
        "Traction control", "TC power cut", "TC slip", "Engine mixture", "Shift point",
        "Fuel stint length", "Fuel box", "Planned stops", "Race length", "Tyre max wear", "Tyre target time",
        "Pit lane limit", "Track map colour", "Radar range", "Pedal trace time", "Pit box time", "Fuel box figure", "Tyre box figure", "Last lap notice",
        "Cover box opacity", "Cover box shade",
        "Field of view", "Seat fore/aft", "Seat height",
        "Headlights" };
    // Each group has its own colour (KnobGroupColour).
    enum { kGroupChassis, kGroupEngine, kGroupStrategy, kGroupHud, kGroupCover, kGroupSeat, kGroupLights };
    // What a wheel control can be given: every knob setting, or nothing (any
    // number of controls). The on/off list was one too until 2026-12-13; it is
    // on the stick. In the list "None" comes first: row 0, then setting + 1.
    const int kFnNone = kKnobSettingCount;
    const int kFnCount = kKnobSettingCount + 1;
    const char* FnName(int fn) { return fn == kFnNone ? "None" : kKnobSettingName[fn]; }
    int FnRow(int fn) { return fn == kFnNone ? 0 : fn + 1; }
    int RowFn(int row) { return row <= 0 ? kFnNone : row - 1; }
    const int kKnobGroup[kKnobSettingCount] = {
        kGroupChassis, kGroupChassis, kGroupChassis, kGroupChassis,
        kGroupEngine, kGroupEngine, kGroupEngine, kGroupEngine, kGroupEngine,
        kGroupStrategy, kGroupStrategy, kGroupStrategy, kGroupStrategy, kGroupStrategy, kGroupStrategy,
        kGroupHud, kGroupHud, kGroupHud, kGroupHud, kGroupHud, kGroupHud, kGroupHud, kGroupHud,
        kGroupCover, kGroupCover,
        kGroupSeat, kGroupSeat, kGroupSeat,
        kGroupLights };
    // One colour per group: brakes/chassis red, engine/TC orange, strategy
    // green, HUD violet, cover boxes grey, driving position blue, lights yellow.
    void KnobGroupColour(int k, float& r, float& g, float& b)
    {
        static const float kCol[7][3] = {
            { 1.0f, 0.45f, 0.45f }, { 1.0f, 0.62f, 0.2f }, { 0.45f, 0.95f, 0.5f }, { 0.8f, 0.6f, 1.0f },
            { 0.75f, 0.75f, 0.75f }, { 0.45f, 0.72f, 1.0f }, { 1.0f, 0.9f, 0.35f } };
        const float* c = kCol[kKnobGroup[k]];
        r = c[0]; g = c[1]; b = c[2];
    }

    // Small line-drawing icon for each knob setting, in its group colour,
    // drawn in the lists and the knob box (2026-11-24). (cx, cy) centre,
    // h half-size. Shapes only -- no image files.
    enum KnobIcon { IcAbs, IcBias, IcArbFront, IcArbRear, IcTc, IcTcCut, IcTcSlip, IcMixture, IcShift,
                    IcFuel, IcFuelBox, IcTyreWear, IcTyreTime, IcPitLimit, IcWarning, IcRedFrom, IcMap,
                    IcCoverOpacity, IcCoverShade, IcFov, IcSeatX, IcSeatY, IcLights };
    int KnobIconFor(int k)
    {
        switch (k)
        {
        case kKnobAbs: return IcAbs;
        case kKnobBias: return IcBias;
        case kKnobFrontArb: return IcArbFront;
        case kKnobRearArb: return IcArbRear;
        case kKnobTcLevel: return IcTc;
        case kKnobTcCut: return IcTcCut;
        case kKnobTcSlip: return IcTcSlip;
        case kKnobMixture: return IcMixture;
        case kKnobShiftTarget: return IcShift;
        case kKnobFuelStint: return IcFuel;
        case kKnobFuelBox: return IcFuelBox;
        case kKnobRequiredStops: return IcFuel;
        case kKnobRaceLength: return IcTyreTime;
        case kKnobTyreWear: return IcTyreWear;
        case kKnobTyreTime: return IcTyreTime;
        case kKnobPitLimit: return IcPitLimit;
        case kKnobMapColour: return IcMap;
        case kKnobRadarRange: return IcMap;
        case kKnobPedalWindow: return IcTyreTime;
        case kKnobPitTime: return IcPitLimit;
        case kKnobFuelLaps: return IcFuelBox;
        case kKnobTyreLaps: return IcTyreWear;
        case kKnobLastLap: return IcWarning;
        case kKnobCoverOpacity: return IcCoverOpacity;
        case kKnobCoverShade: return IcCoverShade;
        case kKnobFov: return IcFov;
        case kKnobSeatX: return IcSeatX;
        case kKnobSeatY: return IcSeatY;
        default: return IcLights;
        }
    }
    void DrawKnobIcon(Renderer& rd, int k, float cx, float cy, float h, float r, float g, float b, float a)
    {
        const float th = (std::max)(1.5f, h * 0.16f);
        auto line = [&](float x1, float y1, float x2, float y2, float w = 0.0f)
        { rd.AddLineSmooth(cx + x1 * h, cy + y1 * h, cx + x2 * h, cy + y2 * h, w > 0.0f ? w : th, r, g, b, a); };
        auto tyre = [&](float x, float y, float rad)
        { rd.AddRing(cx + x * h, cy + y * h, rad * h * 0.62f, rad * h, r, g, b, a, 24); };
        auto ring = [&](float x, float y, float rad)
        { rd.AddRing(cx + x * h, cy + y * h, rad * h - th, rad * h, r, g, b, a, 24); };
        auto dot = [&](float x, float y, float rad, float alpha = 1.0f)
        { rd.AddFilledCircle(cx + x * h, cy + y * h, rad * h, r, g, b, a * alpha, 16); };
        auto box = [&](float x, float y, float hw, float hh, float alpha)
        { rd.AddFilledRect(cx + x * h, cy + y * h, hw * h, hh * h, 0.0f, r, g, b, a * alpha); };
        auto frame = [&](float x, float y, float hw, float hh)
        { rd.AddRectOutline(cx + x * h, cy + y * h, hw * h, hh * h, th, r, g, b, a); };
        auto poly = [&](const float* pts, int n, bool closed)
        {
            float xy[32];
            for (int i = 0; i < n && i < 16; ++i) { xy[i * 2] = cx + pts[i * 2] * h; xy[i * 2 + 1] = cy + pts[i * 2 + 1] * h; }
            rd.AddPolylineSmooth(xy, n, closed, th, r, g, b, a);
        };
        auto label = [&](const char* t, float px)
        {
            const bool bg = rd.TextBackgroundEnabled();
            rd.SetTextBackground(false);
            rd.AddText(cx, cy - px * h * 0.5f, t, px * h, r, g, b, a, Renderer::HAlign::Center);
            rd.SetTextBackground(bg);
        };
        switch (KnobIconFor(k))
        {
        case IcAbs:          tyre(0, 0, 0.8f); line(-1.0f, -0.5f, -1.0f, 0.5f); line(1.0f, -0.5f, 1.0f, 0.5f); break;
        case IcBias:         line(-0.9f, 0.15f, 0.9f, -0.15f); dot(-0.75f, -0.15f, 0.32f); dot(0.75f, -0.4f, 0.2f);
                             { const float t[] = { -0.25f, 0.85f, 0.25f, 0.85f, 0.0f, 0.2f }; poly(t, 3, true); } break;
        case IcArbFront:
        case IcArbRear:
        {
            const float y = KnobIconFor(k) == IcArbFront ? -0.55f : 0.55f;
            frame(0, 0, 0.45f, 0.9f);
            line(-0.95f, y, 0.95f, y, th * 1.6f); dot(-0.95f, y, 0.16f); dot(0.95f, y, 0.16f);
            break;
        }
        case IcTc:           tyre(0.25f, 0, 0.75f); line(-1.0f, -0.35f, -0.6f, -0.35f); line(-1.0f, 0.0f, -0.55f, 0.0f); line(-1.0f, 0.35f, -0.6f, 0.35f); break;
        case IcTcCut:        tyre(0, 0, 0.8f); line(-0.85f, 0.85f, 0.85f, -0.85f); break;
        case IcTcSlip:       tyre(0, -0.2f, 0.65f); line(-0.95f, 0.75f, -0.15f, 0.75f); line(0.15f, 0.75f, 0.95f, 0.75f); break;
        case IcMixture:      dot(0, 0.3f, 0.55f); { const float t[] = { -0.5f, 0.12f, 0.0f, -0.9f, 0.5f, 0.12f }; poly(t, 3, true); }
                             rd.AddFilledRect(cx, cy - 0.15f * h, 0.3f * h, 0.3f * h, 0.785f, r, g, b, a); break;
        case IcShift:
        {
            float arc[16];
            for (int i = 0; i < 8; ++i)
            {
                const float ang = 3.6652f - i * (3.6652f - (-0.5236f)) / 7.0f;   // 210 deg .. -30 deg
                arc[i * 2] = cosf(ang) * 0.9f; arc[i * 2 + 1] = -sinf(ang) * 0.9f + 0.2f;
            }
            poly(arc, 8, false);
            line(0, 0.2f, 0.5f, -0.45f); dot(0, 0.2f, 0.16f);
            break;
        }
        case IcFuel:         frame(-0.15f, 0.1f, 0.5f, 0.75f); box(-0.15f, 0.35f, 0.5f, 0.5f, 0.45f);
                             line(0.35f, -0.35f, 0.8f, -0.1f); line(0.8f, -0.1f, 0.8f, 0.6f); break;
        case IcFuelBox:      // a panel with a table's rows: simple / advanced fuel box
                             frame(0, 0, 0.9f, 0.75f); line(-0.6f, -0.3f, 0.6f, -0.3f); line(-0.6f, 0.05f, 0.6f, 0.05f);
                             box(-0.25f, 0.45f, 0.35f, 0.12f, 1.0f); break;
        case IcTyreWear:     tyre(0, -0.15f, 0.7f); box(0, 0.8f, 0.85f, 0.08f, 1.0f); break;
        case IcTyreTime:     tyre(0, 0, 0.9f); line(0, 0, 0, -0.42f); line(0, 0, 0.32f, 0.1f); break;   // tyre with clock hands
        case IcPitLimit:     ring(0, 0, 0.95f); label("P", 1.15f); break;
        case IcWarning:      { const float t[] = { 0.0f, -0.9f, 0.95f, 0.8f, -0.95f, 0.8f }; poly(t, 3, true); }
                             line(0, -0.35f, 0, 0.25f); dot(0, 0.5f, 0.1f); break;
        case IcRedFrom:      box(0, 0, 0.9f, 0.55f, 0.45f); frame(0, 0, 0.9f, 0.55f); break;
        case IcMap:          { const float t[] = { -0.8f, -0.3f, -0.3f, -0.8f, 0.4f, -0.6f, 0.9f, -0.1f,
                                                  0.6f, 0.5f, 0.0f, 0.3f, -0.4f, 0.8f, -0.9f, 0.4f }; poly(t, 8, true); } break;
        case IcCoverOpacity: frame(-0.25f, -0.25f, 0.6f, 0.6f); box(0.25f, 0.25f, 0.6f, 0.6f, 0.45f); break;
        case IcCoverShade:   frame(0, 0, 0.8f, 0.8f); box(-0.4f, 0, 0.4f, 0.8f, 0.8f); break;
        case IcFov:          line(-0.9f, 0, 0.8f, -0.75f); line(-0.9f, 0, 0.8f, 0.75f);
                             { const float t[] = { 0.65f, -0.65f, 0.9f, 0.0f, 0.65f, 0.65f }; poly(t, 3, false); } dot(-0.9f, 0, 0.16f); break;
        case IcSeatX:        line(-0.55f, -0.85f, -0.35f, 0.2f); line(-0.35f, 0.2f, 0.55f, 0.2f);
                             line(-0.8f, 0.7f, 0.8f, 0.7f); line(0.8f, 0.7f, 0.55f, 0.5f); line(-0.8f, 0.7f, -0.55f, 0.5f); break;
        case IcSeatY:        line(-0.75f, -0.75f, -0.55f, 0.3f); line(-0.55f, 0.3f, 0.25f, 0.3f);
                             line(0.75f, -0.85f, 0.75f, 0.85f); line(0.75f, -0.85f, 0.55f, -0.6f); line(0.75f, -0.85f, 0.95f, -0.6f);
                             line(0.75f, 0.85f, 0.55f, 0.6f); line(0.75f, 0.85f, 0.95f, 0.6f); break;
        default:             dot(-0.45f, 0, 0.45f); line(0.15f, -0.5f, 0.95f, -0.65f); line(0.15f, 0.0f, 0.95f, 0.0f); line(0.15f, 0.5f, 0.95f, 0.65f); break;
        }
    }
    // --- Shortcut list look-up aids (2026-11-24): a colour per group, a
    // small icon per row and the screen map of where the hovered panel sits.
    // Same order as kGroupName.
    const float kListGroupCol[6][3] = {
        { 0.35f, 0.6f, 1.0f }, { 0.7f, 0.45f, 1.0f }, { 1.0f, 0.75f, 0.2f },
        { 1.0f, 0.5f, 0.2f }, { 0.25f, 0.8f, 0.75f }, { 0.65f, 0.65f, 0.7f } };
    // What a list row IS, independent of how the entries are numbered
    // (picks the icon and the Layout box name).
    enum ListKind { LkRadar, LkSideBar, LkGear, LkShift, LkLockup, LkDrs, LkBrakeCue, LkPedal,
                    LkDelta, LkBestDelta, LkStrip, LkTiming, LkGapBox, LkCarNum, LkPitLaps, LkResetTower,
                    LkFuel, LkFuelSave, LkTyres, LkTyreWear, LkTyreTemps, LkBias, LkEngineTemps,
                    LkFfbLevel, LkFfbGraph, LkTrackMap, LkConditions, LkWeather, LkClock, LkCover,
                    LkPerf, LkBenchmark, LkDllCost, LkUpdate, LkMults, LkGForce, LkWearSpread, LkButtonLog, LkLayouts, LkOther };

    int ListKindFor(int code)
    {
        switch (code)
        {
        case Shortcuts::Radar: return LkRadar;         case Shortcuts::SideBar: return LkSideBar;
        case Shortcuts::Gear: return LkGear;           case Shortcuts::ShiftStats: return LkShift;
        case Shortcuts::TyreLockup: return LkLockup;   case Shortcuts::Drs: return LkDrs;
        case Shortcuts::BrakeCue: return LkBrakeCue;   case Shortcuts::PedalTrace: return LkPedal;
        case Shortcuts::LapDelta: return LkDelta;      case Shortcuts::BestDelta: return LkBestDelta;
        case Shortcuts::MiniSector: return LkStrip;    case Shortcuts::RelativeTiming: return LkTiming;
        case Shortcuts::FuelPanel: return LkFuel;      case Shortcuts::TyresPanel: return LkTyres;
        case Shortcuts::TyreTemps: return LkTyreTemps; case Shortcuts::BrakeBiasPanel: return LkBias;
        case Shortcuts::FfbGraph: return LkFfbGraph;   case Shortcuts::TrackMap: return LkTrackMap;
        case Shortcuts::Clock: return LkClock;         case Shortcuts::CoverBoxes: return LkCover;
        case Shortcuts::Perf: return LkPerf;           case Shortcuts::DllCost: return LkDllCost;
        case 1019: return LkFuelSave;   case 1020: return LkTyreWear;   case 1021: return LkEngineTemps;
        case 1022: return LkFfbLevel;   case 1023: return LkConditions; case 1024: return LkWeather;
        case 1025: return LkPitLaps;    case 1026: return LkResetTower; case 1027: return LkCarNum;
        case 1028: return LkGapBox;     case 1030: return LkBenchmark;  case kUpdateCheckCode: return LkUpdate;
        case 1044: return LkFfbLevel;   case 1035: return LkGForce;     case 1036: return LkWearSpread;  case 1037: return LkMults;
        case 1045: return LkPedal;
        case 1046: return LkButtonLog;
        case 1047: return LkLayouts;
        case 1041: case 1042: return LkCarNum;
        default: return LkOther;
        }
    }
    // The Layout::Register name of the panel a row shows (see each module's
    // Register call). Several rows share one box (the standings options, the
    // side bars inside the radar, the strip under the delta bar). 'prefix':
    // match every box starting with the name (the numbered cover boxes).
    const char* ListKindBox(int kind, bool& prefix)
    {
        prefix = false;
        switch (kind)
        {
        case LkRadar: case LkSideBar: return "Radar";
        case LkGear: return "Gear / speed";
        case LkShift: return "Shift stats";
        case LkLockup: return "Tyre lockup";
        case LkDrs: return "DRS";
        case LkBrakeCue: return "Brake reaction";
        case LkPedal: return "Pedal trace";
        case LkDelta: case LkStrip: return "Delta bar";
        case LkBestDelta: return "PB delta";
        case LkTiming: case LkCarNum: case LkPitLaps: case LkResetTower: return "Standings";
        case LkGapBox: return "Gap box";
        case LkFuel: return "Fuel";
        case LkFuelSave: return "Fuel save";
        case LkTyres: return "Tyres";
        case LkTyreWear: return "Tyre wear target";
        case LkTyreTemps: return "Tyre temps";
        case LkBias: return "Brake bias";
        case LkEngineTemps: return "Engine temps";
        case LkFfbLevel: return "FFB strength";
        case LkFfbGraph: return "FFB spectrum";
        case LkTrackMap: return "Track map";
        case LkConditions: case LkWeather: return "Track conditions";
        case LkClock: return "Clock";
        case LkCover: prefix = true; return "Cover box ";
        case LkPerf: return "Perf stats";
        case LkBenchmark: return "Benchmark";
        case LkDllCost: return "DLL cost";
        case LkMults: return "Session multipliers";
        case LkGForce: return "G-force";
        case LkWearSpread: return "Tyre wear spread";
        case LkButtonLog: return "Button log";
        default: return nullptr;   // no box of its own (update check)
        }
    }
    // Row icon, same conventions as DrawKnobIcon (which it reuses where a
    // knob icon already fits): (cx, cy) centre, h half-size.
    void DrawListIcon(Renderer& rd, int kind, float cx, float cy, float h, float r, float g, float b, float a)
    {
        const float th = (std::max)(1.5f, h * 0.16f);
        auto line = [&](float x1, float y1, float x2, float y2)
        { rd.AddLineSmooth(cx + x1 * h, cy + y1 * h, cx + x2 * h, cy + y2 * h, th, r, g, b, a); };
        auto ring = [&](float x, float y, float rad)
        { rd.AddRing(cx + x * h, cy + y * h, rad * h - th, rad * h, r, g, b, a, 20); };
        auto dot = [&](float x, float y, float rad)
        { rd.AddFilledCircle(cx + x * h, cy + y * h, rad * h, r, g, b, a, 12); };
        auto box = [&](float x, float y, float hw, float hh, float alpha)
        { rd.AddFilledRect(cx + x * h, cy + y * h, hw * h, hh * h, 0.0f, r, g, b, a * alpha); };
        auto frame = [&](float x, float y, float hw, float hh)
        { rd.AddRectOutline(cx + x * h, cy + y * h, hw * h, hh * h, th, r, g, b, a); };
        auto poly = [&](const float* pts, int cnt)
        {
            float xy[32];
            for (int i = 0; i < cnt && i < 16; ++i) { xy[i * 2] = cx + pts[i * 2] * h; xy[i * 2 + 1] = cy + pts[i * 2 + 1] * h; }
            rd.AddPolylineSmooth(xy, cnt, false, th, r, g, b, a);
        };
        auto thermo = [&]() { line(0, -0.85f, 0, 0.35f); dot(0, 0.55f, 0.32f); };
        auto cloud = [&]() { dot(-0.4f, 0.05f, 0.38f); dot(0.1f, -0.15f, 0.48f); dot(0.5f, 0.1f, 0.35f); box(0.05f, 0.3f, 0.8f, 0.15f, 1.0f); };
        auto bars = [&]() { box(-0.6f, 0.45f, 0.18f, 0.4f, 1.0f); box(0, 0.15f, 0.18f, 0.7f, 1.0f); box(0.6f, 0.3f, 0.18f, 0.55f, 1.0f); };
        auto rows = [&]() { line(-0.85f, -0.6f, 0.85f, -0.6f); line(-0.85f, 0, 0.85f, 0); line(-0.85f, 0.6f, 0.85f, 0.6f); };
        switch (kind)
        {
        case LkRadar:      ring(0, 0, 0.9f); ring(0, 0, 0.5f); dot(0, 0, 0.16f); break;
        case LkSideBar:    box(-0.6f, 0, 0.16f, 0.85f, 1.0f); box(0.6f, 0, 0.16f, 0.85f, 1.0f); break;
        case LkGear:       frame(0, 0, 0.7f, 0.9f); line(-0.3f, -0.45f, 0.3f, -0.45f); line(0.3f, -0.45f, -0.05f, 0.5f); break;
        case LkShift:      line(0, 0.85f, 0, -0.8f); line(0, -0.85f, -0.5f, -0.3f); line(0, -0.85f, 0.5f, -0.3f); break;
        case LkLockup:     DrawKnobIcon(rd, kKnobTcCut, cx, cy, h, r, g, b, a); break;   // tyre ring + slash
        case LkDrs:        line(-0.9f, -0.35f, 0.9f, -0.35f); line(-0.9f, 0.15f, 0.9f, 0.0f);
                           line(-0.9f, -0.7f, -0.9f, 0.5f); line(0.9f, -0.7f, 0.9f, 0.5f); break;
        case LkBrakeCue:   { const float t[] = { -0.6f, 0.45f, -0.55f, -0.2f, -0.3f, -0.6f, 0.0f, -0.7f, 0.3f, -0.6f, 0.55f, -0.2f, 0.6f, 0.45f }; poly(t, 7); }
                           line(-0.8f, 0.45f, 0.8f, 0.45f); dot(0, 0.7f, 0.15f); break;   // bell
        case LkPedal:      { const float t[] = { -0.9f, 0.4f, -0.55f, -0.5f, -0.2f, 0.4f, 0.15f, -0.5f, 0.5f, 0.4f, 0.9f, -0.3f }; poly(t, 6); } break;
        case LkDelta:      frame(0, 0, 0.95f, 0.35f); line(0, -0.7f, 0, 0.7f); break;
        case LkBestDelta:  frame(0, 0, 0.95f, 0.35f); box(0.4f, 0, 0.4f, 0.35f, 0.6f); line(0, -0.7f, 0, 0.7f); break;
        case LkStrip:      for (int i = 0; i < 4; ++i) box(-0.72f + i * 0.48f, 0, 0.18f, 0.3f, i == 1 ? 1.0f : 0.5f); break;
        case LkTiming: case LkCarNum: case LkPitLaps: rows(); break;
        case LkResetTower: rows(); dot(0.85f, 0.6f, 0.2f); break;
        case LkGapBox:     rows(); frame(0, 0, 0.95f, 0.25f); break;
        case LkFuel:       DrawKnobIcon(rd, kKnobFuelStint, cx, cy, h, r, g, b, a); break;   // pump
        case LkFuelSave:   DrawKnobIcon(rd, kKnobMixture, cx, cy, h, r, g, b, a); break;     // drop
        case LkTyres:      rd.AddRing(cx, cy, h * 0.5f, h * 0.85f, r, g, b, a, 20); break;
        case LkTyreWear:   DrawKnobIcon(rd, kKnobTyreWear, cx, cy, h, r, g, b, a); break;
        case LkTyreTemps:  thermo(); line(0.3f, -0.6f, 0.6f, -0.6f); line(0.3f, -0.2f, 0.6f, -0.2f); break;
        case LkBias:       DrawKnobIcon(rd, kKnobBias, cx, cy, h, r, g, b, a); break;        // balance
        case LkEngineTemps: thermo(); line(-0.8f, -0.4f, -0.4f, -0.4f); line(0.4f, -0.4f, 0.8f, -0.4f); break;
        case LkFfbLevel:   ring(0, 0, 0.9f); line(-0.85f, 0, 0.85f, 0); line(0, 0, 0, 0.85f); break;   // wheel
        case LkFfbGraph:   ring(0, 0, 0.9f); box(-0.3f, 0.2f, 0.1f, 0.3f, 1.0f); box(0, 0, 0.1f, 0.5f, 1.0f); box(0.3f, 0.25f, 0.1f, 0.25f, 1.0f); break;
        case LkTrackMap:   DrawKnobIcon(rd, kKnobMapColour, cx, cy, h, r, g, b, a); break;   // loop
        case LkConditions: cloud(); break;
        case LkWeather:    cloud(); dot(-0.4f, 0.8f, 0.1f); dot(0.0f, 0.8f, 0.1f); dot(0.4f, 0.8f, 0.1f); break;
        case LkClock:      DrawKnobIcon(rd, kKnobTyreTime, cx, cy, h, r, g, b, a); break;    // ring + hands
        case LkCover:      box(0, 0, 0.75f, 0.75f, 1.0f); break;
        case LkPerf: case LkBenchmark: bars(); break;
        case LkDllCost:    frame(0, 0, 0.55f, 0.55f); box(0, 0, 0.25f, 0.25f, 1.0f);   // chip
                           for (int i = -1; i <= 1; ++i) { line(-0.55f, i * 0.3f, -0.9f, i * 0.3f); line(0.55f, i * 0.3f, 0.9f, i * 0.3f); } break;
        case LkGForce:     ring(0, 0, 0.9f); ring(0, 0, 0.45f); dot(0.3f, -0.35f, 0.22f); break;
        case LkWearSpread: line(-0.85f, 0, 0.85f, 0); frame(0, 0, 0.4f, 0.4f); line(0.05f, -0.4f, 0.05f, 0.4f); break;
        case LkLayouts:   frame(-0.45f, -0.45f, 0.35f, 0.35f); frame(0.45f, -0.45f, 0.35f, 0.35f); frame(-0.45f, 0.45f, 0.35f, 0.35f); frame(0.45f, 0.45f, 0.35f, 0.35f); break;
        case LkButtonLog: ring(-0.5f, 0, 0.35f); line(0.05f, -0.5f, 0.85f, -0.5f); line(0.05f, 0, 0.85f, 0); line(0.05f, 0.5f, 0.85f, 0.5f); break;
        default:           dot(0, 0, 0.3f); break;
        }
    }
    // A wheel control drawn: two buttons, + above -, or a rotary
    // (knob with a pointer and click marks round it). (cx, cy) centre, h
    // half-height; the buttons are 0.46 h wide each side, the rotary 1 h.
    void DrawControlIcon(Renderer& rd, int ctl, float cx, float cy, float h, float r, float g, float b, float a)
    {
        const float th = (std::max)(1.5f, h * 0.14f);
        if (ctl <= kCtlRightPair)
        {
            const float bh = h * 0.46f, off = h * 0.54f;
            const float bth = (std::max)(1.5f, h * 0.09f);
            for (int k = 0; k < 2; ++k)
            {
                const float y = cy + (k == 0 ? -off : off);
                rd.AddFilledRect(cx, y, bh, bh, 0.0f, r, g, b, a * 0.25f);
                rd.AddRectOutline(cx, y, bh, bh, bth, r, g, b, a);
                rd.AddLineSmooth(cx - bh * 0.5f, y, cx + bh * 0.5f, y, bth, r, g, b, a);
                if (k == 0) rd.AddLineSmooth(cx, y - bh * 0.5f, cx, y + bh * 0.5f, bth, r, g, b, a);
            }
            return;
        }
        rd.AddFilledCircle(cx, cy, h * 0.62f, r, g, b, a * 0.25f, 24);
        rd.AddRing(cx, cy, h * 0.62f - th, h * 0.62f, r, g, b, a, 24);
        rd.AddLineSmooth(cx, cy, cx, cy - h * 0.55f, th * 1.3f, r, g, b, a);
        for (int k = 0; k < 8; ++k)
        {
            const float ang = k * 0.785398f, s = sinf(ang), c = cosf(ang);
            rd.AddLineSmooth(cx + s * h * 0.78f, cy - c * h * 0.78f, cx + s * h, cy - c * h, th, r, g, b, a);
        }
    }
    const char* const kCtlLetter[kCtlCount] = { "L", "R", "L", "C", "R" };
    const char* ShortFnName(int fn)
    {
        return fn == kKnobFrontArb ? "Front ARB" : fn == kKnobRearArb ? "Rear ARB" : fn == kKnobMixture ? "Mixture" : FnName(fn);
    }

    // Moza KS mode: each control's function, loaded from the INI by name.
    int g_ksFn[kCtlCount] = { kKnobAbs, kKnobTcCut, kKnobFrontArb, kKnobMixture, kKnobRearArb };
    int g_knobSetting = kKnobTcCut;        // the active rotary's setting (for drawing)
    int g_knobSel[2] = { kKnobTcCut, kKnobFuelStint }; // left / right rotary's setting
    int g_activeSlot = 0;                  // rotary used last
    LARGE_INTEGER g_knobSelTime = {};   // last setting pick; 0 = never
    LARGE_INTEGER g_knobUseTime = {};   // last knob turn/press of any kind; 0 = never (2026-12-01)

    bool EntryVisible(int e);   // defined after g_entries' helpers below

    // A setting is offered only while the thing it belongs to is switched
    // on; car controls are always offered.
    bool KnobAvailable(int k)
    {
        switch (k)
        {
        case kKnobFuelStint:    return g_fuelSaveConfig.enabled;
        case kKnobFuelBox:      return true;   // the fuel panel's own layout: always offered
        case kKnobRequiredStops:
        case kKnobRaceLength:   return g_fuelSaveConfig.enabled;
        case kKnobShiftTarget:  return g_entries[Shortcuts::Gear].visible;
        case kKnobTyreWear:
        case kKnobTyreTime:     return g_tyreSaveConfig.enabled;
        case kKnobPitLimit:     return g_entries[Shortcuts::Gear].visible;
        case kKnobMapColour:    return EntryVisible(Shortcuts::TrackMap);
        case kKnobRadarRange:   return EntryVisible(Shortcuts::Radar);
        case kKnobPedalWindow:  return EntryVisible(Shortcuts::PedalTrace);
        case kKnobPitTime:      return g_relativeTimingConfig.showPitStops;
        case kKnobFuelLaps:     return EntryVisible(Shortcuts::FuelPanel);
        case kKnobTyreLaps:     return EntryVisible(Shortcuts::TyresPanel);
        case kKnobCoverOpacity:
        case kKnobCoverShade:   return EntryVisible(Shortcuts::CoverBoxes);
        default:                return true;
        }
    }
    int StepKnob(int k, int dir)
    {
        for (int i = 0; i < kKnobSettingCount; ++i)
        {
            k = ((k + dir) % kKnobSettingCount + kKnobSettingCount) % kKnobSettingCount;
            if (KnobAvailable(k)) return k;
        }
        return k;
    }

    // The INI's five function names -> g_ksFn. An unknown name keeps the
    // built-in one; a function named twice stays on the first control only.
    void LoadControlFns()
    {
        for (int c = 0; c < kCtlCount; ++c)
        {
            // A function until 2026-12-13, now on the stick only.
            if (_stricmp(g_shortcutConfig.controlFunction[c], "On/off list") == 0) g_ksFn[c] = kFnNone;
            for (int f = 0; f < kFnCount; ++f)
                if (_stricmp(g_shortcutConfig.controlFunction[c], FnName(f)) == 0) g_ksFn[c] = f;
            // Its name until 2027-01-02.
            if (_stricmp(g_shortcutConfig.controlFunction[c], "Required stops") == 0) g_ksFn[c] = kKnobRequiredStops;
        }
        for (int c = 1; c < kCtlCount; ++c)
            for (int tries = 0; tries < kFnCount; ++tries)
            {
                bool dup = false;
                for (int o = 0; o < c; ++o) dup |= g_ksFn[c] != kFnNone && g_ksFn[o] == g_ksFn[c];
                if (!dup) break;
                g_ksFn[c] = (g_ksFn[c] + 1) % kFnCount;
            }
    }

    void SaveControlFn(int c)
    {
        strcpy_s(g_shortcutConfig.controlFunction[c], FnName(g_ksFn[c]));
        Config::WriteString("Shortcuts", ShortcutConfig::kControlKey[c], g_shortcutConfig.controlFunction[c]);
    }

    // Gives control c the function fn; a control that already has it takes
    // c's old one, so no function is on two controls.
    void AssignControl(int c, int fn)
    {
        if (c < 0 || c >= kCtlCount || fn < 0 || fn >= kFnCount || g_ksFn[c] == fn) return;
        for (int o = 0; o < kCtlCount; ++o)
            if (o != c && fn != kFnNone && g_ksFn[o] == fn)
            {
                g_ksFn[o] = g_ksFn[c];
                SaveControlFn(o);
            }
        g_ksFn[c] = fn;
        SaveControlFn(c);
    }

    const char* MapModeName(int mode)
    {
        return mode == 1 ? "vs my personal best" : mode == 2 ? "vs my session best"
             : mode == 3 ? "vs session fastest (anyone)" : "off";
    }

    // FOV has no telemetry value to set, so the knob presses rF2's own
    // Increase/Decrease Vertical FOV controls: a keyboard key (DirectInput
    // scan code, ShortcutConfig::fovUpKey/fovDownKey) sent with SendInput,
    // which you bind to those controls once in rF2. Each press is held ~60 ms
    // so rF2's input polling sees it (PumpKeyPresses).
    // The same goes for engine mixture (Increment/Decrement Mixture,
    // ShortcutConfig::mixtureUpKey/mixtureDownKey). One queue serves both,
    // so presses go out one at a time in the order they were asked for.
    //
    // Poll only QUEUES the presses; the input thread (JoyThreadProc) sends
    // them. SendInput does not return until every low-level keyboard hook on
    // the system has seen the key (SimHub, Discord, ...), and a slow one
    // held the render thread up for milliseconds.
    enum { kKeyFov, kKeyMixture, kKeyTc, kKeyTcCut, kKeyTcSlip, kKeyHeadlights, kKeyFrontArb, kKeyRearArb, kKeyAbs, kKeyBias, kKeySeatX, kKeySeatY, kKeyEscape, kKeyCount };
    // scan > 0: send this DIK code instead (Toggle Cursor tap, quick chat); chat: a quick-chat message.
    struct KeyPress { int which; bool up; int scan = 0; bool chat = false; };
    // Filled by Poll (render thread), emptied by PumpKeyPresses (input
    // thread). The lock is only held to add or take an entry.
    SRWLOCK g_keyQueueLock = SRWLOCK_INIT;
    std::vector<KeyPress> g_keyQueue;
    WORD g_heldScan = 0;        // key currently held down; 0 = none (PumpKeyPresses only)
    // Net presses actually sent this session, for the box. Counted by
    // PumpKeyPresses only once SendInput took the key (review F191/F213),
    // cleared at session start (ResetHint).
    std::atomic<int> g_keyNetSteps[kKeyCount];   // static storage: starts at 0
    // When PumpKeyPresses last pressed a key: PollKeyboard ignores its pad
    // keys just after, since a numpad send key reads back as Insert/Home/...
    // with NumLock off (review F190).
    std::atomic<ULONGLONG> g_lastSendMs{ 0 };
    std::atomic<ULONGLONG> g_chatSentMs{ 0 };  // "Sent" flash: set once a quick-chat key really went out
    // rF2's Toggle Cursor key, to be tapped once (down and up together) for
    // turning layout mode on; -1 = nothing to send. Not part of the timed
    // queue -- it never was -- so it goes out at once.
    std::atomic<int> g_tapScan{ -1 };
    // The two-button Escape (EscapePair). Not in the queue, which is emptied
    // outside the car: Escape is wanted in the garage and replay too.
    std::atomic<bool> g_escapeTap{ false };

    // rF2's own keyboard binding for each key-pressing knob setting, read from
    // UserData\player\Controller.JSON on the input thread when the file
    // changes (2026-12-01). [which][0 = down, 1 = up]: > 0 = DIK scan code,
    // 0 = nothing bound, -1 = bound to a wheel/other device only (the overlay
    // can only fake keyboard keys).
    std::atomic<int> g_rf2Key[kKeyCount][2];   // static storage: starts at 0
    int KeyForIni(int which, bool up);
    const char* const kRf2KeyControl[kKeyCount][2] = {
        { "Decrease Vertical FOV", "Increase Vertical FOV" },
        { "Decrement Mixture", "Increment Mixture" },
        { "Traction Control Down", "Traction Control Up" },
        { "Traction Control 2 Down", "Traction Control 2 Up" },
        { "Traction Control Slip Angle Down", "Traction Control Slip Angle Up" },
        { nullptr, "Headlights" },
        { "Dec Front ARB", "Inc Front ARB" },
        { "Dec Rear ARB", "Inc Rear ARB" },
        { "Antilock Brake System Down", "Antilock Brake System Up" },
        { "Bias Rearward", "Bias Forward" },
        { "Adjust Seat Aft", "Adjust Seat Fore" },
        { "Adjust Seat Down", "Adjust Seat Up" },
        { nullptr, nullptr },   // Escape: fixed key
    };
    // Bit of each key in ShortcutConfig::iniKeySet (up key; down = +1).
    const int kIniKeyBit[kKeyCount] = { 0, 2, 4, 6, 8, 10, 11, 13, 15, 17, 19, 21, -1 };

    // [device, code] after "Control - <name>" in Controller.JSON:
    // > 0 keyboard scan code, 0 nothing, -1 another device only.
    int Rf2Binding(const std::string& j, const char* name)
    {
        char key[96];
        sprintf_s(key, "\"Control - %s\"", name);
        size_t at = j.find(key);
        if (at == std::string::npos) return 0;
        at += strlen(key);
        while (at < j.size() && (j[at] == ' ' || j[at] == '\t' || j[at] == '\r' || j[at] == '\n')) ++at;
        if (at >= j.size() || j[at] != ':') return 0;
        at = j.find('[', at);
        if (at == std::string::npos) return 0;
        int dev = -1, code = -1;
        if (sscanf_s(j.c_str() + at + 1, " %d , %d", &dev, &code) != 2) return 0;
        if (code <= 0 || code == 89) return 0;   // 89 = unbound in rF2's file
        if (dev == 0) return code <= 0xFF ? code : 0;
        return -1;
    }

    int KeyFor(int which, bool up)
    {
        // A non-zero INI key wins; else rF2's own keyboard binding; else the
        // built-in default (0 here: none).
        if (which >= 0 && which < kKeyCount && kIniKeyBit[which] >= 0)
        {
            const ShortcutConfig& c0 = g_shortcutConfig;
            const int bit = kIniKeyBit[which] + ((up || which == kKeyHeadlights) ? 0 : 1);
            const bool inIni = (c0.iniKeySet >> bit) & 1u;
            const int ini = KeyForIni(which, up);
            if (inIni && ini > 0) return ini;
            const int rf2 = g_rf2Key[which][(up || which == kKeyHeadlights) ? 1 : 0].load(std::memory_order_relaxed);
            if (rf2 > 0) return rf2;
            return inIni ? 0 : ini;
        }
        return KeyForIni(which, up);
    }

    // True when rF2 has the setting on a wheel/other device but not the keyboard.
    bool WheelOnly(int which)
    {
        if (which < 0 || which >= kKeyCount) return false;
        return g_rf2Key[which][0].load(std::memory_order_relaxed) < 0 || g_rf2Key[which][1].load(std::memory_order_relaxed) < 0;
    }

    int KeyForIni(int which, bool up)
    {
        const ShortcutConfig& c = g_shortcutConfig;
        switch (which)
        {
        case kKeyFov:        return up ? c.fovUpKey : c.fovDownKey;
        case kKeyMixture:    return up ? c.mixtureUpKey : c.mixtureDownKey;
        case kKeyTc:         return up ? c.tcUpKey : c.tcDownKey;
        case kKeyTcCut:      return up ? c.tcCutUpKey : c.tcCutDownKey;
        case kKeyTcSlip:     return up ? c.tcSlipUpKey : c.tcSlipDownKey;
        case kKeyHeadlights: return c.headlightsKey;
        case kKeyFrontArb:   return up ? c.frontArbUpKey : c.frontArbDownKey;
        case kKeyRearArb:    return up ? c.rearArbUpKey : c.rearArbDownKey;
        case kKeyAbs:        return up ? c.absUpKey : c.absDownKey;
        case kKeyBias:       return up ? c.biasForwardKey : c.biasRearwardKey;
        case kKeySeatX:      return up ? c.seatForeKey : c.seatAftKey;
        case kKeySeatY:      return up ? c.seatUpKey : c.seatDownKey;
        case kKeyEscape:  return 0x01;   // DIK_ESCAPE
        default:             return 0;
        }
    }

    void QueueKeyPresses(int which, int steps)
    {
        AcquireSRWLockExclusive(&g_keyQueueLock);
        for (int i = 0; i < (steps < 0 ? -steps : steps) && g_keyQueue.size() < 64; ++i)
            g_keyQueue.push_back({ which, steps > 0 });
        ReleaseSRWLockExclusive(&g_keyQueueLock);
    }

    UINT SendScan(WORD dik, bool up)
    {
        INPUT in = {};
        in.type = INPUT_KEYBOARD;
        in.ki.wScan = static_cast<WORD>(dik & 0x7F);
        in.ki.dwFlags = KEYEVENTF_SCANCODE | (up ? KEYEVENTF_KEYUP : 0) | ((dik & 0x80) ? KEYEVENTF_EXTENDEDKEY : 0);
        return SendInput(1, &in, sizeof(in));
    }

    // rF2 is the program in front (any of its windows).
    bool GameInFront()
    {
        DWORD pid = 0;
        const HWND fg = GetForegroundWindow();
        if (fg) GetWindowThreadProcessId(fg, &pid);
        return pid == GetCurrentProcessId();
    }

    // Input thread, every pass (or Poll, if that thread could not start).
    void PumpKeyPresses()
    {
        // Layout mode's Toggle Cursor press: goes to the front of the timed
        // queue, so it gets SendScan's extended-key flag and the same ~60 ms
        // hold -- a raw instant tap missed Home/Insert/arrows (review F192/F204).
        const int tap = g_tapScan.exchange(-1);
        if (tap > 0 && tap <= 0xFF)
        {
            AcquireSRWLockExclusive(&g_keyQueueLock);
            KeyPress t = { kKeyCount, false };
            t.scan = tap;
            g_keyQueue.insert(g_keyQueue.begin(), t);
            ReleaseSRWLockExclusive(&g_keyQueueLock);
        }

        // Each press is held ~60 ms with ~50 ms between presses, by time
        // rather than by frames: a one-frame tap (~5 ms at high frame rates)
        // is often missed by rF2's own input polling.
        static ULONGLONG s_pressedAt = 0, s_releasedAt = 0;
        const ULONGLONG nowMs = GetTickCount64();
        if (g_heldScan)
        {
            if (nowMs - s_pressedAt < 60) return;
            SendScan(g_heldScan, true);
            g_heldScan = 0;
            s_releasedAt = nowMs;
            return;
        }
        if (nowMs - s_releasedAt < 50) return;
        // Only into rF2 itself: with another program in front (Discord on a
        // second screen) the keys would be typed there. Dropped, not kept, so
        // a burst does not go out on alt-tab back (review F189/F200).
        if (!GameInFront())
        {
            AcquireSRWLockExclusive(&g_keyQueueLock);
            g_keyQueue.clear();
            ReleaseSRWLockExclusive(&g_keyQueueLock);
            g_escapeTap.store(false);
            return;
        }
        if (g_escapeTap.exchange(false))
        {
            g_heldScan = 0x01;   // DIK_ESCAPE
            g_lastSendMs.store(nowMs);
            SendScan(g_heldScan, false);
            s_pressedAt = nowMs;
            return;
        }
        KeyPress kp = {};
        AcquireSRWLockExclusive(&g_keyQueueLock);
        const bool have = !g_keyQueue.empty();
        if (have)
        {
            kp = g_keyQueue.front();
            g_keyQueue.erase(g_keyQueue.begin());
        }
        ReleaseSRWLockExclusive(&g_keyQueueLock);
        if (!have) return;
        const int dik = kp.scan > 0 ? kp.scan : KeyFor(kp.which, kp.up);
        if (dik <= 0 || dik > 0xFF) return;   // unbound: the press is dropped (and not counted)
        g_heldScan = static_cast<WORD>(dik);
        g_lastSendMs.store(nowMs);
        if (SendScan(g_heldScan, false) == 1)
        {
            if (kp.chat) g_chatSentMs.store(nowMs);
            else if (kp.scan <= 0 && kp.which >= 0 && kp.which < kKeyCount)
                g_keyNetSteps[kp.which].fetch_add(kp.up ? 1 : -1);
        }
        s_pressedAt = nowMs;
    }

    // Brake bias: the car's real value from telemetry (front share), so it
    // reads right however it was changed (knob, wheel button, garage).
    // Shift point: the RPM you want to shift at (GearDisplay.h).
    void ShiftTargetValue(char* out, size_t outSize)
    {
        const GearDisplayStore::State gs = g_gearDisplay.Read();
        const double t = gs.shiftTargetFraction > 0.0 ? gs.shiftTargetFraction : g_gearDisplayConfig.revLimiterRpmFraction;
        sprintf_s(out, outSize, "%.0f%% of max RPM", t * 100.0);
    }

    void BiasValue(char* out, size_t outSize)
    {
        const SetupInfoStore::State si = g_setupInfo.Read();
        if (si.valid) sprintf_s(out, outSize, "%.1f%% front", 100.0 - si.rearBrakeBiasPercent);
        else strcpy_s(out, outSize, "in the car only");
    }

    void KnobValue(int setting, char* out, size_t outSize)
    {
        // A key-pressing setting with no key bound says so, rather than
        // counting steps that never reach the game.
        auto steps = [&](int which)
        {
            if (KeyFor(which, true) <= 0 && KeyFor(which, false) <= 0)
                strcpy_s(out, outSize, WheelOnly(which) ? "wheel only: add key in rF2" : "no key set");
            else sprintf_s(out, outSize, "%+d steps", g_keyNetSteps[which].load());
        };
        switch (setting)
        {
        case kKnobMapColour:    strcpy_s(out, outSize, MapModeName(g_trackMapConfig.deltaColourMode)); break;
        case kKnobRadarRange:   sprintf_s(out, outSize, "%.0f m ahead/behind", g_radarConfig.rangeRearM > g_radarConfig.rangeForwardM ? g_radarConfig.rangeRearM : g_radarConfig.rangeForwardM); break;
        case kKnobPedalWindow:  sprintf_s(out, outSize, "%.0f s shown", g_pedalConfig.windowSeconds); break;
        case kKnobPitTime:      strcpy_s(out, outSize, g_relativeTimingConfig.pitTimeMode == 1 ? "standing time" : "pit lane time"); break;
        case kKnobFuelLaps:     strcpy_s(out, outSize, g_fuelTyrePanelConfig.fuelShowLapsLeft ? "laps left (0 L at line)" : "litres"); break;
        case kKnobTyreLaps:
            if (g_fuelTyrePanelConfig.tyreShowLapsLeft) sprintf_s(out, outSize, "laps to %.0f%%", g_fuelTyrePanelConfig.tyreMinPercent);
            else strcpy_s(out, outSize, "wear per lap");
            break;
        case kKnobLastLap:      strcpy_s(out, outSize, g_lastLapConfig.enabled ? "on" : "off"); break;
        case kKnobCoverOpacity: sprintf_s(out, outSize, "%d%%", static_cast<int>(g_coverBoxConfig.a * 100.0f + 0.5f)); break;
        case kKnobCoverShade:   sprintf_s(out, outSize, "%d%% white", static_cast<int>(g_coverBoxConfig.grey * 100.0f + 0.5f)); break;
        case kKnobFov:          steps(kKeyFov); break;
        case kKnobSeatX:        steps(kKeySeatX); break;
        case kKnobSeatY:        steps(kKeySeatY); break;
        case kKnobMixture:      steps(kKeyMixture); break;
        case kKnobShiftTarget:  ShiftTargetValue(out, outSize); break;
        case kKnobTcLevel:      steps(kKeyTc); break;
        case kKnobTcCut:        steps(kKeyTcCut); break;
        case kKnobTcSlip:       steps(kKeyTcSlip); break;
        case kKnobFrontArb:     steps(kKeyFrontArb); break;
        case kKnobRearArb:      steps(kKeyRearArb); break;
        case kKnobAbs:          steps(kKeyAbs); break;
        case kKnobBias:         BiasValue(out, outSize); break;
        case kKnobTyreWear:     sprintf_s(out, outSize, "%d%%", static_cast<int>(g_tyreSaveConfig.targetWearPercent + 0.5f)); break;
        case kKnobPitLimit:
        {
            // In the dashboard's own speed units. "off" = no limit set for
            // this track: the PIT box uses the learned one.
            const GearDisplayStore::State gs = g_gearDisplay.Read();
            const double div = g_gearDisplayConfig.speedUnitsKmh ? 1.0 : 1.60934;
            const char* unit = g_gearDisplayConfig.speedUnitsKmh ? "km/h" : "mph";
            const double trackKmh = TrackAiw::PitLimitKmh();
            if (gs.pitLaneLimitKmh > 0.0)
                sprintf_s(out, outSize, "%.0f %s (this track)", gs.pitLaneLimitKmh / div, unit);
            else if (trackKmh > 0.0)
                sprintf_s(out, outSize, "off (track file %.0f %s)", trackKmh / div, unit);
            else if (gs.learnedPitLimitKmh > 0.0)
                sprintf_s(out, outSize, "off (learned ~%.0f %s)", gs.learnedPitLimitKmh / div, unit);
            else
                strcpy_s(out, outSize, "off");
            break;
        }
        case kKnobTyreTime:
            if (g_tyreSaveConfig.targetMinutes <= 0.0f) strcpy_s(out, outSize, "off");
            else sprintf_s(out, outSize, "%d min", static_cast<int>(g_tyreSaveConfig.targetMinutes + 0.5f));
            break;
        case kKnobFuelBox:      strcpy_s(out, outSize, g_fuelSaveConfig.boxMode == 0 ? "Simple" : "Advanced"); break;
        case kKnobRequiredStops:
            if (g_fuelSaveConfig.requiredStops <= 0) strcpy_s(out, outSize, "auto");
            else sprintf_s(out, outSize, "%d", g_fuelSaveConfig.requiredStops);
            break;
        case kKnobRaceLength:   // for practice; a race uses the game's own length
            if (g_fuelSaveConfig.raceMinutes <= 0.0f) strcpy_s(out, outSize, "off");
            else sprintf_s(out, outSize, "%d min", static_cast<int>(g_fuelSaveConfig.raceMinutes + 0.5f));
            break;
        case kKnobFuelStint:
            if (g_fuelSaveConfig.stintMinutes < 0.0f) strcpy_s(out, outSize, "auto");
            else if (g_fuelSaveConfig.stintMinutes <= 0.0f) strcpy_s(out, outSize, "off");
            else sprintf_s(out, outSize, "%d min", static_cast<int>(g_fuelSaveConfig.stintMinutes + 0.5f));
            break;
        case kKnobHeadlights:
        {
            if (KeyFor(kKeyHeadlights, true) <= 0)
            { strcpy_s(out, outSize, WheelOnly(kKeyHeadlights) ? "wheel only: add key in rF2" : "no key set"); break; }
            const int on = g_headlightsOn.load(std::memory_order_relaxed);
            strcpy_s(out, outSize, on < 0 ? "turn to switch" : (on ? "on" : "off"));
            break;
        }
        default:                if (outSize) out[0] = 0; break;
        }
    }

    // rF2's own Toggle Cursor binding (Config::ReadToggleCursorKeyName /
    // ReadToggleCursorScanCode): shown in the list and the layout banner,
    // and pressed on turning layout mode on. Each of those reads
    // Controller.JSON, the best guess for 8-26 ms spikes on the render thread
    // (spike log, 2026-11-23; never proven). So the input thread reads it once at start and
    // again only when the file's last-write time or size changes (looked at
    // every ~2 s -- the binding only changes in rF2's own Controls menu),
    // and the render thread just copies the result.
    struct CursorKey
    {
        char name[16];
        int scanCode;
        bool haveScan;          // bound to a keyboard key: scanCode is usable
    };
    SRWLOCK g_cursorKeyLock = SRWLOCK_INIT;
    CursorKey g_cursorKey = { "not bound", 0, false };

    CursorKey CopyCursorKey()
    {
        AcquireSRWLockShared(&g_cursorKeyLock);
        const CursorKey k = g_cursorKey;
        ReleaseSRWLockShared(&g_cursorKeyLock);
        return k;
    }

    struct CursorKeyWatch
    {
        bool started = false;   // first read done
        ULONGLONG checkedMs = 0;
        char path[MAX_PATH] = "";
        bool exists = false;
        FILETIME written = {};
        DWORD sizeLow = 0, sizeHigh = 0;
    };

    // The file Config.cpp's lookup reads: this DLL sits in
    // <rF2>\Bin64\Plugins, the file in <rF2>\UserData\player.
    void ControllerJsonPath(char* out, size_t outSize)
    {
        out[0] = 0;
        HMODULE hSelf = nullptr;
        if (!GetModuleHandleExA(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                                reinterpret_cast<LPCSTR>(&ControllerJsonPath), &hSelf))
            return;
        char path[MAX_PATH];
        if (GetModuleFileNameA(hSelf, path, MAX_PATH) == 0)
            return;
        for (int i = 0; i < 3; ++i)
        {
            char* slash = strrchr(path, '\\');
            if (!slash)
                return;
            *slash = 0;
        }
        strcat_s(path, "\\UserData\\player\\Controller.JSON");
        strcpy_s(out, outSize, path);
    }

    bool ReadFileText(const char* path, std::string& out)
    {
        out.clear();
        HANDLE h = CreateFileA(path, GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr, OPEN_EXISTING, 0, nullptr);
        if (h == INVALID_HANDLE_VALUE) return false;
        char buf[8192]; DWORD got = 0;
        while (ReadFile(h, buf, sizeof(buf), &got, nullptr) && got > 0 && out.size() < 512 * 1024) out.append(buf, got);
        CloseHandle(h);
        return !out.empty();
    }

    // --- Stick chat ----------------------------------------------------
    // rF2's quick-chat slots: the text from player.JSON ("CHAT") and the
    // keyboard key bound to each slot in Controller.JSON. Only slots with
    // both make the list. Read on the input thread when the list opens.
    struct ChatEntry { char text[64]; int scan; };
    SRWLOCK g_chatLock = SRWLOCK_INIT;
    ChatEntry g_chat[12] = {};
    int g_chatCount = 0;
    std::atomic<int> g_chatSel{ 0 };
    std::atomic<ULONGLONG> g_chatMs{ 0 };      // last stick use; 0 = closed
    const ULONGLONG kChatHoldMs = 4000;

    // --- Stick menus (2026-12-12). Flick right for the next list, left for the
    // one before: the function list of each wheel control, in the order they sit
    // on the wheel (kStickOrder), after the on/off list; past either end closes.
    // Up/down moves, a press assigns (or switches the box); a press on the
    // function a control already has closes. Moved on the input thread, applied
    // and drawn on the render thread. Idle 10 s closes without assigning.
    const ULONGLONG kAssignHoldMs = 10000;
    enum { kMenuClosed, kMenuFunctions, kMenuOnOff };
    std::atomic<int> g_asgStage{ kMenuClosed };
    const int kStickOrder[kCtlCount] = { kCtlLeftPair, kCtlLeftRotary, kCtlCentreRotary, kCtlRightRotary, kCtlRightPair };
    std::atomic<int> g_asgRow{ 0 };          // functions: index into kStickOrder
    std::atomic<int> g_asgListSteps{ 0 };    // on/off list steps for Poll
    std::atomic<int> g_asgFn{ 0 };           // functions: the highlighted row (RowFn)
    std::atomic<ULONGLONG> g_asgMs{ 0 };     // last use
    std::atomic<int> g_asgCommit{ -1 };      // control * 1000 + function, for Poll
    std::atomic<int> g_ctlFnNow[kCtlCount];  // g_ksFn, for the input thread

    bool AssignOpen()
    {
        return g_shortcutConfig.mozaKsWheel && g_asgStage.load() != 0 && GetTickCount64() - g_asgMs.load() <= kAssignHoldMs;
    }

    // Input thread. move: -1 up, +1 down, 0 none; side: -1 left, +1 right.
    void AssignInput(int move, int side, bool press, ULONGLONG nowMs)
    {
        const int menu = g_asgStage.load();
        if (menu == kMenuClosed && side == 0) return;
        if (move == 0 && side == 0 && !press) return;
        g_asgMs.store(nowMs);
        if (side != 0)
        {
            // The menus in a row: closed, the on/off list, the five controls,
            // closed again. Right is the next one, left the one before.
            const int stops = kCtlCount + 2;
            int at = menu == kMenuClosed ? 0 : menu == kMenuOnOff ? 1 : g_asgRow.load() + 2;
            at = (at + side + stops) % stops;
            if (at >= 2)
            {
                g_asgRow.store(at - 2);
                g_asgFn.store(FnRow(g_ctlFnNow[kStickOrder[at - 2]].load()));
            }
            g_asgStage.store(at == 0 ? kMenuClosed : at == 1 ? kMenuOnOff : kMenuFunctions);
            return;
        }
        if (menu == kMenuOnOff)
        {
            if (move) g_asgListSteps.fetch_add(move);
            if (press) g_elemToggles.fetch_add(1);
            return;
        }
        if (move) g_asgFn.store((std::max)(0, (std::min)(kFnCount - 1, g_asgFn.load() + move)));   // stops at the ends
        if (!press) return;
        const int ctl = kStickOrder[g_asgRow.load()];
        const int fn = RowFn(g_asgFn.load());
        if (g_ctlFnNow[ctl].load() == fn) g_asgStage.store(kMenuClosed);
        else g_asgCommit.store(ctl * 1000 + fn);
    }

    void LoadChatSlots()
    {
        char ctl[MAX_PATH];
        ControllerJsonPath(ctl, sizeof(ctl));
        if (!ctl[0]) return;
        char plr[MAX_PATH];
        strcpy_s(plr, ctl);
        char* slash = strrchr(plr, '\\');
        if (!slash) return;
        strcpy_s(slash + 1, sizeof(plr) - (slash + 1 - plr), "player.JSON");
        std::string cj, pj;
        if (!ReadFileText(ctl, cj) || !ReadFileText(plr, pj)) return;
        ChatEntry list[12] = {};
        int n = 0;
        for (int slot = 1; slot <= 12; ++slot)
        {
            char key[48];
            sprintf_s(key, "\"Quick Chat #%d\":\"", slot);
            size_t at = pj.find(key);
            if (at == std::string::npos) continue;
            at += strlen(key);
            char text[64] = {};
            int len = 0;
            for (size_t i = at; i < pj.size() && pj[i] != '"' && len < 63; ++i)
            {
                if (pj[i] == '\\' && i + 1 < pj.size()) ++i;   // "\/" -> "/"
                text[len++] = pj[i];
            }
            if (len == 0) continue;
            sprintf_s(key, "\"Control - Quick Chat #%d\"", slot);
            at = cj.find(key);
            if (at == std::string::npos) continue;
            at = cj.find('[', at);
            if (at == std::string::npos) continue;
            int dev = -1, code = -1;
            if (sscanf_s(cj.c_str() + at + 1, " %d , %d", &dev, &code) != 2 || dev != 0 || code <= 0 || code > 0xFF || code == 89)
                continue;
            strcpy_s(list[n].text, text);
            list[n].scan = code;
            ++n;
        }
        AcquireSRWLockExclusive(&g_chatLock);
        memcpy(g_chat, list, sizeof(list));
        g_chatCount = n;
        ReleaseSRWLockExclusive(&g_chatLock);
    }

    // Input thread (or Poll, if that thread could not start).
    void RefreshCursorKey(CursorKeyWatch& w)
    {
        const ULONGLONG nowMs = GetTickCount64();
        if (w.started && nowMs - w.checkedMs < 2000)
            return;
        w.checkedMs = nowMs;
        if (!w.started)
            ControllerJsonPath(w.path, sizeof(w.path));
        WIN32_FILE_ATTRIBUTE_DATA fa = {};
        const bool exists = w.path[0] != 0 && GetFileAttributesExA(w.path, GetFileExInfoStandard, &fa) != 0;
        if (w.started && exists == w.exists
            && (!exists || (CompareFileTime(&fa.ftLastWriteTime, &w.written) == 0
                            && fa.nFileSizeLow == w.sizeLow && fa.nFileSizeHigh == w.sizeHigh)))
            return;
        w.started = true;
        w.exists = exists;
        w.written = fa.ftLastWriteTime;
        w.sizeLow = fa.nFileSizeLow;
        w.sizeHigh = fa.nFileSizeHigh;

        // The reads themselves happen here, outside the lock.
        CursorKey k = {};
        Config::ReadToggleCursorKeyName(k.name, sizeof(k.name));
        k.haveScan = Config::ReadToggleCursorScanCode(k.scanCode);
        // Knob settings' keys from rF2's bindings (same file, same moment:
        // only when it changed; input thread, never the render thread).
        {
            std::string j;
            if (w.path[0] && ReadFileText(w.path, j))
            {
                ButtonLog::OnControllerJson(j);
                for (int i = 0; i < kKeyCount; ++i)
                    for (int d = 0; d < 2; ++d)
                    {
                        const int v = kRf2KeyControl[i][d] ? Rf2Binding(j, kRf2KeyControl[i][d]) : 0;
                        if (v != g_rf2Key[i][d].load())
                            Log::Write("Knob key: rF2 '%s' = %s %d", kRf2KeyControl[i][d], v > 0 ? "key" : (v < 0 ? "wheel only" : "none"), v);
                        g_rf2Key[i][d].store(v);
                    }
            }
        }
        AcquireSRWLockExclusive(&g_cursorKeyLock);
        g_cursorKey = k;
        ReleaseSRWLockExclusive(&g_cursorKeyLock);
    }

    // An element's hotkey (virtual-key code, see kCtrlOnly; <= 0 = unassigned).
    int ElementKey(const ShortcutConfig& cfg, int e)
    {
        switch (e)
        {
        case Shortcuts::Radar:          return cfg.radar;
        case Shortcuts::PedalTrace:     return cfg.pedalTrace;
        case Shortcuts::Perf:           return cfg.perf;
        case Shortcuts::Gear:           return cfg.gear;
        case Shortcuts::LapDelta:       return cfg.lapDelta;
        case Shortcuts::BestDelta:      return cfg.bestDelta;
        case Shortcuts::MiniSector:     return cfg.miniSector;
        case Shortcuts::RelativeTiming: return cfg.relativeTiming;
        case Shortcuts::FuelTyre:       return 0;   // no master switch any more (see Overlay.cpp)
        case Shortcuts::BrakeCue:       return cfg.brakeCue;
        case Shortcuts::Drs:            return cfg.drs;
        case Shortcuts::Clock:          return cfg.clock;
        case Shortcuts::SideBar:        return cfg.sideBar;
        case Shortcuts::FuelPanel:      return cfg.fuelPanel;
        case Shortcuts::TyresPanel:     return cfg.tyresPanel;
        case Shortcuts::BrakeBiasPanel: return cfg.brakeBiasPanel;
        case Shortcuts::TyreLockup:     return cfg.tyreLockup;
        case Shortcuts::ShiftStats:     return cfg.shiftStats;
        case Shortcuts::TyreTemps:      return cfg.tyreTemps;
        case Shortcuts::FfbGraph:       return cfg.ffbGraph;
        case Shortcuts::TrackMap:       return cfg.trackMap;
        case Shortcuts::DllCost:        return cfg.dllCost;
        case Shortcuts::CoverBoxes:     return cfg.coverBoxes;
        default:                        return 0;
        }
    }

    // The Ctrl+Shift hotkeys: the element toggles (0..ElementCount-1), then
    // the actions, in the order Poll applies them.
    enum { kHotList = Shortcuts::ElementCount, kHotResetSb, kHotResetPb, kHotLayout, kHotMaster, kHotCount };
    // Presses counted by the input thread, taken (and zeroed) by Poll.
    std::atomic<int> g_hotPresses[kHotCount] = {};

    int HotKey(const ShortcutConfig& cfg, int h)
    {
        switch (h)
        {
        case kHotList:     return cfg.list;
        case kHotResetSb:  return cfg.resetSessionBest;
        case kHotResetPb:  return cfg.resetPersonalBest;
        case kHotLayout:   return cfg.layoutMode;
        case kHotMaster:   return cfg.masterToggle;
        default:           return ElementKey(cfg, h);
        }
    }

    // Render thread: how many presses of hotkey h arrived since last asked.
    int TakePresses(int h)
    {
        // A plain load first: on almost every frame there is nothing to take.
        return g_hotPresses[h].load(std::memory_order_relaxed) != 0 ? g_hotPresses[h].exchange(0) : 0;
    }

    struct KeyboardState
    {
        bool hotWas[kHotCount] = {};
        bool padWas[6] = {};
        bool enterWas = false;   // Enter = the on/off button (2026-11-24)
    };

    // When Poll last ran (GetTickCount64), set every frame. The keys used to
    // be read only from Poll, i.e. only while rF2 was drawing frames, so the
    // input thread reads them only then too: keys typed into another program
    // while the game is not drawing are not picked up and applied later.
    std::atomic<ULONGLONG> g_lastPollMs{ 0 };

    // The keyboard, read on the input thread at ~100 Hz: every Ctrl+Shift
    // hotkey, plus (padKeys) the six keys standing in for the rotaries.
    // These were ~8 GetAsyncKeyState calls -- each a trip into the kernel --
    // on every frame of the render thread. A press is still counted on its
    // down edge only (no key repeat), exactly as before.
    void PollKeyboard(KeyboardState& ks, bool padKeys)
    {
        // Not drawing (see g_lastPollMs): not read at all, and the edge
        // state stays as it was -- just as when Poll itself was not running.
        // The poll time is loaded before the clock is read, so it can never
        // be the later of the two.
        const ULONGLONG lastPollMs = g_lastPollMs.load(std::memory_order_relaxed);
        if (GetTickCount64() - lastPollMs > 250)
            return;
        const ShortcutConfig& cfg = g_shortcutConfig;
        // Keys typed into another program are not counted; the "was" states
        // still follow them, so a key held across alt-tab is not a press.
        const bool inFront = GameInFront();
        // Ctrl AND Shift by default, deliberately: Ctrl+<letter> alone collides with
        // plenty of the sim's own bindings, and Shift alone is a common in-car control.
        // A key written "Ctrl+X" in the INI (kCtrlOnly) is Ctrl without Shift.
        const bool ctrl = (GetAsyncKeyState(VK_CONTROL) & 0x8000) != 0;
        const bool shift = (GetAsyncKeyState(VK_SHIFT) & 0x8000) != 0;
        for (int h = 0; h < kHotCount; ++h)
        {
            // For A-Z the virtual-key code IS the uppercase ASCII value, which is
            // exactly what Config's ReadKey gives. key <= 0 means unassigned
            // (see ShortcutConfig) -- GetAsyncKeyState takes 1-254, so this is
            // skipped entirely rather than passing 0 to it.
            const int key = HotKey(cfg, h);
            const bool ctrlOnly = (key & ShortcutConfig::kCtrlOnly) != 0;
            const bool down = key > 0 && ctrl && (shift || ctrlOnly)
                && (GetAsyncKeyState(key & ~ShortcutConfig::kCtrlOnly) & 0x8000) != 0;
            // Shift is checked at the press only, so letting go of Shift first
            // after Ctrl+Shift+X does not fire Ctrl+X.
            if (down && !ks.hotWas[h] && inFront && !(ctrlOnly && shift))
                g_hotPresses[h].fetch_add(1);
            ks.hotWas[h] = down;
        }
        if (!padKeys)
            return;
        // Keyboard as the three rotaries: Insert/Delete = left
        // setting list up/down, Home/End = the on/off list, Page Up/Page Down
        // = right setting list. "Up" moves the highlight up, the same as
        // turning that rotary counter-clockwise.
        const int keys[6] = { VK_INSERT, VK_DELETE, VK_HOME, VK_END, VK_PRIOR, VK_NEXT };
        // Just after the plugin pressed a key itself, a numpad send key reads
        // back as one of these (NumLock off) -- not a rotary step (review F190).
        const bool justSent = GetTickCount64() - g_lastSendMs.load() < 150;
        for (int k = 0; k < 6; ++k)
        {
            const bool down = (GetAsyncKeyState(keys[k]) & 0x8000) != 0;
            if (down && !ks.padWas[k] && !justSent && inFront)
            {
                const int dir = (k % 2 == 0) ? 1 : -1;   // even = up
                if (g_shortcutConfig.mozaKsWheel)   // the same keys stand in for the KS's three rotaries
                    g_slotAdj[k < 2 ? kCtlLeftRotary : k < 4 ? kCtlCentreRotary : kCtlRightRotary].fetch_add(dir);
                else if (k < 2) g_slotSel[0].fetch_add(dir);
                else if (k < 4) g_elemSteps.fetch_add(dir);
                else g_slotSel[1].fetch_add(dir);
            }
            ks.padWas[k] = down;
        }
        // Enter = the on/off list's switch button (ElementToggleButton), for
        // testing on the keyboard. Same down-edge rule as the keys above.
        {
            const bool down = (GetAsyncKeyState(VK_RETURN) & 0x8000) != 0;
            if (down && !ks.enterWas && !justSent && inFront)
                g_elemToggles.fetch_add(1);
            ks.enterWas = down;
        }
    }

    // Highest wheel button configured (the rotaries and the track map colour
    // mode buttons); 0 = none set -- they all default to 0 -- and then
    // DirectInput is not even started.
    int MaxWheelButton()
    {
        const ShortcutConfig sc = WheelConfig();
        const TrackMapConfig& tm = g_trackMapConfig;
        const int b[] = { sc.centreKnobPrevButton, sc.centreKnobNextButton, sc.elementToggleButton,
                          sc.leftKnobPrevButton, sc.leftKnobNextButton, sc.rightKnobPrevButton, sc.rightKnobNextButton,
                          sc.leftSettingUpButton, sc.leftSettingDownButton,
                          sc.rightSettingUpButton, sc.rightSettingDownButton,
                          tm.deltaPrevButton, tm.deltaNextButton,
                          sc.chatUpButton, sc.chatDownButton, sc.chatSendButton,
                          sc.stickLeftButton, sc.stickRightButton,
                          sc.escapeButton1, sc.escapeButton2 };
        int most = 0;
        for (int v : b)
            if (v >= 1 && v <= 128 && v > most)
                most = v;
        return most;
    }

    // Without a cooperative level set, DirectInput reads the devices
    // non-exclusively in the background, so rF2's own use of the wheel is
    // untouched.
    struct DiState
    {
        IDirectInput8W* di = nullptr;
        bool diFailed = false;          // DirectInput8Create failed: not tried again
        IDirectInputDevice8W* dev[16] = {};
        GUID guid[16] = {};
        int buttonCount[16] = {};       // buttons each device says it has
        // Last read of each device's buttons, for the button log's new-press
        // test; primed = read once since it was opened (held buttons at open
        // are not presses).
        unsigned char prev[16][128] = {};
        bool primed[16] = {};
        int count = 0;
        int mostCount = 0;              // most devices open at once so far
        bool scanned = false;           // the first look has been done
        ULONGLONG lastScanMs = 0;
        bool shortLogged = false, lostLogged = false;
    };

    BOOL CALLBACK EnumJoyCb(LPCDIDEVICEINSTANCEW inst, void* ctx)
    {
        DiState& st = *static_cast<DiState*>(ctx);
        if (st.count >= 16) return DIENUM_STOP;
        // Already open from an earlier look: a working device is left alone.
        for (int i = 0; i < st.count; ++i)
            if (IsEqualGUID(st.guid[i], inst->guidInstance))
                return DIENUM_CONTINUE;
        IDirectInputDevice8W* d = nullptr;
        if (FAILED(st.di->CreateDevice(inst->guidInstance, &d, nullptr)) || !d)
            return DIENUM_CONTINUE;
        if (FAILED(d->SetDataFormat(&c_dfDIJoystick2)))
        {
            d->Release();
            return DIENUM_CONTINUE;
        }
        DIDEVCAPS caps = {};
        caps.dwSize = sizeof(caps);
        // A device that will not say counts as having all 128, so it is
        // never taken for one that is missing a configured button.
        st.buttonCount[st.count] = SUCCEEDED(d->GetCapabilities(&caps)) ? static_cast<int>(caps.dwButtons) : 128;
        d->Acquire();
        st.primed[st.count] = false;
        st.guid[st.count] = inst->guidInstance;
        st.dev[st.count++] = d;
        return DIENUM_CONTINUE;
    }

    // Closes device i; the last one moves into its slot.
    void DiDropDevice(DiState& st, int i)
    {
        st.dev[i]->Unacquire();
        st.dev[i]->Release();
        --st.count;
        st.dev[i] = st.dev[st.count];
        st.guid[i] = st.guid[st.count];
        st.buttonCount[i] = st.buttonCount[st.count];
        memcpy(st.prev[i], st.prev[st.count], sizeof(st.prev[i]));
        st.primed[i] = st.primed[st.count];
        st.dev[st.count] = nullptr;
    }

    void DiReleaseDevices(DiState& st)
    {
        while (st.count > 0)
            DiDropDevice(st, st.count - 1);
    }

    // Reads every open controller's buttons into 'buttons' (1 = down, OR-ed
    // across devices), opening DirectInput and the devices as needed.
    // maxBtn: the highest button number configured (0 = none).
    //
    // The device list is built on the first call, then looked at again every
    // ~2 s for as long as something seems missing: no device at all, fewer
    // than were open before (unplugged, or stopped answering), or a
    // configured button past the last button of every open device (so the
    // device carrying it is not there). It used to be rebuilt only after a
    // device failed, so with 0 controllers found at startup (a log of
    // 2026-11-23) the wheel buttons stayed dead the whole session. A device
    // that works is never touched by a later look.
    // report: new presses go to the button log (ButtonLog.h).
    void ReadWheelButtons(DiState& st, int maxBtn, unsigned char* buttons, bool report)
    {
        if (maxBtn <= 0)
            return;
        if (!st.di)
        {
            if (st.diFailed)
                return;
            if (FAILED(DirectInput8Create(GetModuleHandleW(nullptr), DIRECTINPUT_VERSION, IID_IDirectInput8W,
                                          reinterpret_cast<void**>(&st.di), nullptr)) || !st.di)
            {
                st.di = nullptr;
                st.diFailed = true;
                Log::Write("Shortcuts: DirectInput unavailable, wheel buttons not read");
                return;
            }
        }

        int mostButtons = 0;
        for (int i = 0; i < st.count; ++i)
            mostButtons = (std::max)(mostButtons, st.buttonCount[i]);
        const bool missing = st.count == 0 || st.count < st.mostCount || maxBtn > mostButtons;
        // A button number past every device's last button is not going to
        // appear: looked for every 30 s, not 2 s. And never while a key is
        // held down, since a slow look would hold it (review F194).
        const bool onlyTooHigh = st.count > 0 && st.count >= st.mostCount && maxBtn > mostButtons;
        const ULONGLONG rescanMs = onlyTooHigh ? 30000 : 2000;
        if (!st.scanned || (missing && g_heldScan == 0 && GetTickCount64() - st.lastScanMs >= rescanMs))
        {
            st.di->EnumDevices(DI8DEVCLASS_GAMECTRL, EnumJoyCb, &st, DIEDFL_ATTACHEDONLY);
            st.lastScanMs = GetTickCount64();   // after: the look itself can take a while
            // Logged on the first look, then only when more devices are
            // open than ever before -- not on every look while one is missing.
            if (!st.scanned)
                Log::Write("Shortcuts: reading wheel buttons from %d controller(s)%s", st.count,
                           st.count ? "" : " -- none yet, looking again every 2 s");
            else if (st.count > st.mostCount)
                Log::Write("Shortcuts: controller(s) found, now reading wheel buttons from %d", st.count);
            st.scanned = true;
            if (st.count > st.mostCount)
                st.mostCount = st.count;
            mostButtons = 0;
            for (int i = 0; i < st.count; ++i)
                mostButtons = (std::max)(mostButtons, st.buttonCount[i]);
            if (st.count > 0 && maxBtn > mostButtons && !st.shortLogged)
            {
                st.shortLogged = true;
                Log::Write("Shortcuts: wheel button %d is past the last button of every controller found (%d) -- "
                           "looking again every 30 s", maxBtn, mostButtons);
            }
        }

        for (int i = 0; i < st.count; )
        {
            IDirectInputDevice8W* d = st.dev[i];
            d->Poll();
            DIJOYSTATE2 js = {};
            HRESULT hr = d->GetDeviceState(sizeof(js), &js);
            if (hr == DIERR_INPUTLOST || hr == DIERR_NOTACQUIRED)
            {
                d->Acquire();
                hr = d->GetDeviceState(sizeof(js), &js);
            }
            if (FAILED(hr))
            {
                // Stopped answering (unplugged?): closed, and looked for
                // again from now on, since fewer are open than were.
                if (!st.lostLogged)
                {
                    st.lostLogged = true;
                    Log::Write("Shortcuts: a controller stopped answering (0x%08lX) -- looking for it again every 2 s",
                               static_cast<unsigned long>(hr));
                }
                DiDropDevice(st, i);
                continue;   // slot i now holds the last device, not yet read
            }
            for (int b = 0; b < 128; ++b)
            {
                const unsigned char down = (js.rgbButtons[b] & 0x80) ? 1 : 0;
                buttons[b] |= down;
                if (report && st.primed[i] && down && !st.prev[i][b])
                    ButtonLog::OnPress(st.guid[i], b + 1);
                st.prev[i][b] = down;
            }
            st.primed[i] = true;
            ++i;
        }
    }

    bool ButtonDown(const unsigned char* buttons, int btn)
    {
        return btn >= 1 && btn <= 128 && buttons[btn - 1] != 0;
    }

    // Two wheel buttons held together = one Escape (ShortcutConfig::
    // escapeButton1/2, escapeHoldMs); both must be let go before the next.
    // The pair is hidden from the code that reads `buttons` after this: a
    // button pressed alone shows up there as a one-pass press when it is let
    // go, and not at all if the other one was down with it.
    struct EscapePair
    {
        bool was[2] = {};
        bool paired = false;        // both were down; cleared once both are up
        bool sent = false;
        ULONGLONG since = 0;

        void Update(unsigned char* buttons, bool live)
        {
            const int btn[2] = { g_shortcutConfig.escapeButton1, g_shortcutConfig.escapeButton2 };
            if (btn[0] < 1 || btn[0] > 128 || btn[1] < 1 || btn[1] > 128 || btn[0] == btn[1])
            {
                *this = EscapePair();
                return;
            }
            const bool now[2] = { ButtonDown(buttons, btn[0]), ButtonDown(buttons, btn[1]) };
            const ULONGLONG nowMs = GetTickCount64();
            if (now[0] && now[1])
            {
                paired = true;
                if (!was[0] || !was[1] || !live) since = nowMs;
                const int hold = g_shortcutConfig.escapeHoldMs > 0 ? g_shortcutConfig.escapeHoldMs : 0;
                if (live && !sent && nowMs - since >= static_cast<ULONGLONG>(hold))
                {
                    sent = true;
                    g_escapeTap.store(true);
                }
            }
            for (int i = 0; i < 2; ++i)
            {
                buttons[btn[i] - 1] = (was[i] && !now[i] && !paired) ? 1 : 0;
                was[i] = now[i];
            }
            if (!now[0] && !now[1]) paired = sent = false;
        }
    };

    // The input thread: the keyboard hotkeys, the queued key presses, rF2's
    // Toggle Cursor binding and the wheel buttons, at ~100 Hz. The render
    // thread only takes the results (atomics, or a copy under a small lock),
    // so none of this -- kernel calls, other programs' keyboard hooks, a
    // file read -- can hold up a frame.
    // An exception must not leave a thread: std::terminate would take the
    // game down (review F271). The real body is JoyThreadProcBody below.
    DWORD JoyThreadProcBody(LPVOID param);
    DWORD WINAPI JoyThreadProc(LPVOID param)
    {
        try { return JoyThreadProcBody(param); }
        catch (...) { return 0; }
    }

    DWORD JoyThreadProcBody(void*)
    {
        DiState st;
        KeyboardState keys;
        CursorKeyWatch cursorWatch;
        EscapePair escapePair;
        // Previous state per watched button, for press edges.
        const int kWatched = 13;
        bool was[kWatched] = {};
        bool chUpWas = false, chDnWas = false, chSendWas = false;
        bool stLWas = false, stRWas = false;
        int stickDir = 0;               // stick menus: direction held, for the repeat
        ULONGLONG stickNextMs = 0;
        while (!g_joyStop.load())
        {
            // Before the keys, so a hotkey never finds the binding unread.
            RefreshCursorKey(cursorWatch);
            // HUD off: only the hotkeys are read (Poll drops all but on/off).
            const bool hudOn = Shortcuts::OverlayEnabled();
            // The six rotary keys always work, wheel buttons or not.
            PollKeyboard(keys, hudOn);
            PumpKeyPresses();

            unsigned char buttons[128] = {};
            // rF2 not drawing (alt-tab, loading): presses are not counted, so
            // they do not all go out at once on return (review F200). The
            // "was" states still follow the buttons.
            const bool live = GetTickCount64() - g_lastPollMs.load(std::memory_order_relaxed) <= 250;
            // The button log reads every button of every controller, so
            // DirectInput runs for it even with no wheel button set.
            ReadWheelButtons(st, hudOn ? (std::max)(MaxWheelButton(), ButtonLog::Wanted() ? 1 : 0) : 0, buttons,
                             live && ButtonLog::Wanted() && g_inRealtime.load(std::memory_order_relaxed));
            escapePair.Update(buttons, live);

            // Each watched button and where its press goes.
            const ShortcutConfig sc = WheelConfig();
            const bool ks = sc.mozaKsWheel;   // the rotaries change their own function directly
            const TrackMapConfig& tm = g_trackMapConfig;
            struct Watch { int btn; std::atomic<int>* target; int delta; };
            const Watch watch[kWatched] = {
                { sc.centreKnobPrevButton,   ks ? &g_slotAdj[kCtlCentreRotary] : &g_elemSteps, -1 },
                { sc.centreKnobNextButton,   ks ? &g_slotAdj[kCtlCentreRotary] : &g_elemSteps, +1 },
                { sc.elementToggleButton,    &g_elemToggles,  +1 },
                { sc.leftKnobPrevButton,     ks ? &g_slotAdj[kCtlLeftRotary] : &g_slotSel[0], -1 },
                { sc.leftKnobNextButton,     ks ? &g_slotAdj[kCtlLeftRotary] : &g_slotSel[0], +1 },
                { sc.rightKnobPrevButton,    ks ? &g_slotAdj[kCtlRightRotary] : &g_slotSel[1], -1 },
                { sc.rightKnobNextButton,    ks ? &g_slotAdj[kCtlRightRotary] : &g_slotSel[1], +1 },
                { sc.leftSettingUpButton,    &g_slotAdj[0],   +1 },
                { sc.leftSettingDownButton,  &g_slotAdj[0],   -1 },
                { sc.rightSettingUpButton,   &g_slotAdj[1],   +1 },
                { sc.rightSettingDownButton, &g_slotAdj[1],   -1 },
                { ks ? 0 : tm.deltaPrevButton,        &g_mapModeSteps, -1 },
                { ks ? 0 : tm.deltaNextButton,        &g_mapModeSteps, +1 },
            };
            for (int i = 0; i < kWatched; ++i)
            {
                const bool now = ButtonDown(buttons, watch[i].btn);
                if (live && now && !was[i]) watch[i].target->fetch_add(watch[i].delta);
                was[i] = now;
            }
            // Stick chat: the first up opens the list on slot 1 (Thanks!), the
            // first down on slot 2 (Sorry!); after that up/down move through it,
            // the press sends and closes. Idle 4 s closes without sending.
            {
                const ULONGLONG nowMs = GetTickCount64();
                const bool chUp = ButtonDown(buttons, sc.chatUpButton);
                const bool chDn = ButtonDown(buttons, sc.chatDownButton);
                const bool chSend = ButtonDown(buttons, sc.chatSendButton);
                ULONGLONG opened = g_chatMs.load();
                // Only in the car: Poll drops queued keys anywhere else.
                const bool inCar = g_inRealtime.load(std::memory_order_relaxed);
                if (opened && (!inCar || nowMs - opened > kChatHoldMs)) { g_chatMs.store(0); opened = 0; }
                // A stick menu has the stick while it is open; left/right open
                // one, also over the messages. Held up/down repeats in a menu
                // (the function list is long).
                if (g_asgStage.load() != kMenuClosed && (!AssignOpen() || !g_inRealtime.load(std::memory_order_relaxed)))
                    g_asgStage.store(kMenuClosed);
                const bool press = chSend && !chSendWas;
                const bool stL = ButtonDown(buttons, sc.stickLeftButton), stR = ButtonDown(buttons, sc.stickRightButton);
                const int side = (stR && !stRWas ? 1 : 0) - (stL && !stLWas ? 1 : 0);
                stLWas = stL; stRWas = stR;
                const int dir = chUp == chDn ? 0 : (chUp ? -1 : 1);
                int move = 0;
                if (dir != stickDir) { stickDir = dir; move = dir; stickNextMs = nowMs + 450; }
                else if (dir && nowMs >= stickNextMs) { move = dir; stickNextMs = nowMs + 110; }
                if (g_asgStage.load() != kMenuClosed
                    || (side != 0 && g_inRealtime.load(std::memory_order_relaxed) && sc.showOverlay))
                {
                    if (live) AssignInput(move, side, press, nowMs);
                    g_chatMs.store(0);
                }
                else if (live && inCar && ((chUp && !chUpWas) || (chDn && !chDnWas)))
                {
                    if (!opened)
                    {
                        LoadChatSlots();
                        g_chatSel.store(chUp ? 0 : 1);
                    }
                    else
                        g_chatSel.fetch_add(chUp ? -1 : 1);
                    g_chatMs.store(nowMs);
                }
                if (live && chSend && !chSendWas && opened)
                {
                    AcquireSRWLockShared(&g_chatLock);
                    const int cnt = g_chatCount;
                    int scan = 0;
                    if (cnt > 0)
                    {
                        const int sel = ((g_chatSel.load() % cnt) + cnt) % cnt;
                        scan = g_chat[sel].scan;
                    }
                    ReleaseSRWLockShared(&g_chatLock);
                    if (scan > 0)
                    {
                        AcquireSRWLockExclusive(&g_keyQueueLock);
                        KeyPress t = { kKeyCount, false };
                        t.scan = scan;
                        t.chat = true;
                        g_keyQueue.push_back(t);
                        ReleaseSRWLockExclusive(&g_keyQueueLock);
                    }
                    g_chatMs.store(0);
                }
                chUpWas = chUp; chDnWas = chDn; chSendWas = chSend;
            }
            Sleep(10);
        }
        // A key still held down when the plugin stops is let go, rather
        // than left down as far as Windows is concerned.
        if (g_heldScan)
        {
            SendScan(g_heldScan, true);
            g_heldScan = 0;
        }
        DiReleaseDevices(st);
        if (st.di)
            st.di->Release();
        return 0;
    }
    bool g_wasRealtime = false;
    // Hint is shown once per session, and only after realtime has stayed
    // true for a couple of seconds -- the SDK's mInRealtime can blip true
    // around session end/restart, which used to fire it at the wrong time.
    bool g_hintShownThisSession = false;
    LARGE_INTEGER g_realtimeSince = {};
    bool g_loadedFromConfig = false;

    // A single timed message, used for the transient text (toggle
    // confirmation, startup hint, INI-write warning) -- only one can
    // meaningfully be on screen at a time, and a later one should replace an
    // earlier one rather than overlap it. The LIST is separate, since it has
    // to persist while its own idle timer runs.
    enum class Popup { None, Toast, Hint, Warning };
    Popup g_popup = Popup::None;
    char g_toastText[160] = "";
    LARGE_INTEGER g_popupTime = {};
    LARGE_INTEGER g_listTime = {};
    LARGE_INTEGER g_pbArmTime = {};
    bool g_pbArmed = false;
    LARGE_INTEGER g_freq = {};
    double g_popupSeconds = 0.0;

    const double kFadeSeconds = 0.35;
    const double kWarningSeconds = 10.0;

    void EnsureFreq()
    {
        if (g_freq.QuadPart == 0)
            QueryPerformanceFrequency(&g_freq);
    }

    double SecondsSince(const LARGE_INTEGER& then)
    {
        EnsureFreq();
        if (then.QuadPart == 0 || g_freq.QuadPart == 0)
            return 1.0e9;
        LARGE_INTEGER now;
        QueryPerformanceCounter(&now);
        return static_cast<double>(now.QuadPart - then.QuadPart) / static_cast<double>(g_freq.QuadPart);
    }

    // Breaks a message into at most kMessageLines lines no wider than maxW, at
    // spaces (inside a word only when that word alone is too long). Returns the
    // number of lines, 0 = it needs more.
    const int kMessageLines = 3;
    int WrapMessage(const Renderer& rd, const char* text, float maxW, float px, char (&lines)[kMessageLines][sizeof(g_toastText)])
    {
        int n = 0;
        while (*text == ' ') ++text;
        while (*text)
        {
            if (n == kMessageLines) return 0;
            char* line = lines[n++];
            size_t len = 0, brk = 0;
            while (text[len] && len + 1 < sizeof(lines[0]))
            {
                line[len] = text[len];
                line[len + 1] = 0;
                if (len > 0 && rd.MeasureText(line, px) > maxW) break;
                ++len;
                if (!text[len] || text[len] == ' ') brk = len;
            }
            if (brk == 0) brk = len;
            line[brk] = 0;
            text += brk;
            while (*text == ' ') ++text;
        }
        return n;
    }

    void ShowPopup(Popup kind, double holdSeconds)
    {
        EnsureFreq();
        g_popup = kind;
        g_popupSeconds = holdSeconds;
        QueryPerformanceCounter(&g_popupTime);
    }

    // 0 = expired, otherwise the alpha to draw at.
    float PopupAlpha()
    {
        if (g_popup == Popup::None)
            return 0.0f;
        const double elapsed = SecondsSince(g_popupTime);
        if (elapsed > g_popupSeconds + kFadeSeconds)
        {
            g_popup = Popup::None;
            return 0.0f;
        }
        if (elapsed <= g_popupSeconds)
            return 1.0f;
        return static_cast<float>(1.0 - (elapsed - g_popupSeconds) / kFadeSeconds);
    }

    // The sliders in the list save their value when the mouse button comes up,
    // here and not where the row is drawn: during the drag the row can scroll
    // out of view or the list can close, and the value was then never saved.
    // (The "cars shown" slider saves at each step.) Called every frame.
    void FinishSliderDrags()
    {
        if (!(g_carsSliderDragging
              || g_coverGreyDragging
              || g_beepDropDragging
              || g_coverAlphaDragging
              || g_mapSectorsDragging
              || g_mapRotDragging))
            return;
        if (g_listOpen && (GetAsyncKeyState(VK_LBUTTON) & 0x8000))
            return;
        if (g_coverGreyDragging) Config::WriteFloat("CoverBox", "Grey", g_coverBoxConfig.grey);
        if (g_beepDropDragging) Config::WriteFloat("BrakeCue", "MinSpeedDropKmh", g_brakeCueConfig.minSpeedDropKmh);
        if (g_coverAlphaDragging) Config::WriteFloat("CoverBox", "Alpha", g_coverBoxConfig.a);
        if (g_mapSectorsDragging) Config::WriteFloat("TrackMap", "DeltaSectorCount", static_cast<float>(g_trackMapConfig.deltaSectorCount));
        if (g_mapRotDragging) TrackMap::SetRotationDegrees(TrackMap::RotationDegrees(), true);
        g_carsSliderDragging = g_coverGreyDragging = g_beepDropDragging = g_coverAlphaDragging = g_mapSectorsDragging = g_mapRotDragging = false;
    }

    void SyncFromConfig()
    {
        const ShortcutConfig& cfg = g_shortcutConfig;
        // The same mapping the input thread polls by (ElementKey).
        for (int i = 0; i < Shortcuts::ElementCount; ++i)
            g_entries[i].key = ElementKey(cfg, i);

        // Visibility comes from the INI ONCE, on the first poll. After that
        // the live state is authoritative -- re-reading it every frame would
        // undo every toggle the instant it was made.
        if (!g_loadedFromConfig)
        {
            g_entries[Shortcuts::Radar].visible = cfg.showRadar;
            g_entries[Shortcuts::PedalTrace].visible = cfg.showPedalTrace;
            g_entries[Shortcuts::Perf].visible = cfg.showPerf;
            g_entries[Shortcuts::Gear].visible = cfg.showGear;
            g_entries[Shortcuts::LapDelta].visible = cfg.showLapDelta;
            g_entries[Shortcuts::BestDelta].visible = cfg.showBestDelta;
            g_entries[Shortcuts::MiniSector].visible = cfg.showMiniSector;
            g_entries[Shortcuts::RelativeTiming].visible = cfg.showRelativeTiming;
            g_entries[Shortcuts::FuelTyre].visible = cfg.showFuelTyre;
            g_entries[Shortcuts::BrakeCue].visible = cfg.showBrakeCue;

            g_entries[Shortcuts::Drs].visible = cfg.showDrs;
            g_entries[Shortcuts::Clock].visible = cfg.showClock;
            g_entries[Shortcuts::SideBar].visible = cfg.showSideBar;
            g_entries[Shortcuts::FuelPanel].visible = cfg.showFuelPanel;
            g_entries[Shortcuts::TyresPanel].visible = cfg.showTyresPanel;
            g_entries[Shortcuts::BrakeBiasPanel].visible = cfg.showBrakeBiasPanel;
            g_entries[Shortcuts::TyreLockup].visible = cfg.showTyreLockup;
            g_entries[Shortcuts::ShiftStats].visible = cfg.showShiftStats;
            g_entries[Shortcuts::TyreTemps].visible = cfg.showTyreTemps;
            g_entries[Shortcuts::FfbGraph].visible = cfg.showFfbGraph;
            g_entries[Shortcuts::TrackMap].visible = cfg.showTrackMap;
            g_entries[Shortcuts::DllCost].visible = cfg.showDllCost;
            g_entries[Shortcuts::CoverBoxes].visible = cfg.showCoverBoxes;
            LoadControlFns();
            g_loadedFromConfig = true;
        }
    }

    // Persist one toggle. A failure here is worth surfacing on screen rather
    // than swallowing: the INI lives under Program Files, which is
    // UAC-protected, and a silent failure looks exactly like "the plugin
    // keeps forgetting my settings" with no explanation.
    void Persist(const Entry& e)
    {
        if (Config::WriteBool("Shortcuts", e.iniKey, e.visible))
            return;
        sprintf_s(g_toastText, "Could not save to rF2SkrOverlayPublic.ini -- toggles will not persist");
        ShowPopup(Popup::Warning, kWarningSeconds);
        Log::Write("Shortcuts: failed to write [Shortcuts] %s to the INI (read-only? UAC?)", e.iniKey);
    }

    // What a KS control's function is set to now, for the box and the message.
    void ControlValue(int c, char* out, size_t outSize)
    {
        const int fn = g_ksFn[c];
        if (fn == kFnNone) strcpy_s(out, outSize, "");
        else if (!KnobAvailable(fn)) strcpy_s(out, outSize, "panel off");
        else KnobValue(fn, out, outSize);
    }

    bool EntryVisible(int e)
    {
        return e >= 0 && e < Shortcuts::ElementCount && g_entries[e].visible;
    }

    // Label / on-state / toggle per list code (see kListOrder), shared by the
    // mouse list and the centre rotary so the two always agree.
    const char* ListEntryLabel(int code)
    {
        if (code >= 0 && code < Shortcuts::ElementCount) return g_entries[code].label;
        switch (code - 1000)
        {
        case 19: return "Fuel use delta bar (fuel save)";
        case 20: return "Tyre wear target";
        case 21: return "Water / oil temps";
        case 22: return "FFB strength";
        case 23: return "Track conditions";
        case 24: return "Real weather forecast";
        case 25: return "Laps since pit (standings)";
        case 27: return "Car numbers (standings)";
        case 28: return "Gap box (2 ahead, 2 behind)";
        case 29: return "Update check (GitHub, at game start)";
        case 30: return "Benchmark (FPS per lap)";
        case 31: return "Brake temps (front / rear)";
        case 32: return "  Brake temps: now";
        case 33: return "  Brake temps: last lap min";
        case 34: return "  Brake temps: last lap max";
        case 35: return "G-force circle";
        case 36: return "Tyre wear spread (per lap)";
        case 37: return "Session multipliers (fuel / tyres)";
        case 41: return "Class column (mixed class)";
        case 42: return "Other classes in off-white";
        case 44: return "  FFB strength: vertical, with spread";
        case 45: return "  ABS in pedal trace (this car)";
        case 46: return "Button log (wheel presses)";
        case 47: return "HUD layouts (reset to tiled / use saved)";
        default: return "Reset timing tower (gaps return after one lap)";
        }
    }
    bool ListEntryOn(int code)
    {
        if (code >= 0 && code < Shortcuts::ElementCount) return g_entries[code].visible;
        switch (code - 1000)
        {
        case 19: return g_fuelSaveConfig.enabled;
        case 20: return g_tyreSaveConfig.enabled;
        case 21: return g_engineTempsConfig.enabled;
        case 22: return g_ffbLevelConfig.enabled;
        case 23: return g_conditionsConfig.enabled;
        case 24: return g_conditionsConfig.realWeather;
        case 25: return g_relativeTimingConfig.showPitLaps;
        case 27: return g_relativeTimingConfig.showCarNumber;
        case 28: return g_relativeTimingConfig.showGapBox;
        case 29: return g_updateCheckConfig.enabled;
        case 30: return g_benchmarkConfig.enabled;
        case 31: return g_brakeTempsConfig.enabled;
        case 32: return g_brakeTempsConfig.showNow;
        case 33: return g_brakeTempsConfig.showMin;
        case 34: return g_brakeTempsConfig.showMax;
        case 35: return g_gForceConfig.enabled;
        case 36: return g_wearSpreadConfig.enabled;
        case 37: return g_sessionMultsConfig.enabled;
        case 41: return g_relativeTimingConfig.showClass;
        case 42: return g_relativeTimingConfig.dimOtherClasses;
        case 44: return g_ffbLevelConfig.vertical;
        case 45: return g_pedalConfig.absTrace != 0;
        case 46: return g_buttonLogConfig.enabled;
        default: return true;
        }
    }
    void ToggleListEntry(int code)
    {
        if (code >= 0 && code < Shortcuts::ElementCount)
        {
            Entry& e = g_entries[code];
            e.visible = !e.visible;
            Persist(e);
            return;
        }
        switch (code - 1000)
        {
        case 19:
            g_fuelSaveConfig.enabled = !g_fuelSaveConfig.enabled;
            Config::WriteBool("FuelSave", "Enabled", g_fuelSaveConfig.enabled);
            break;
        case 20:
            g_tyreSaveConfig.enabled = !g_tyreSaveConfig.enabled;
            Config::WriteBool("TyreSave", "Enabled", g_tyreSaveConfig.enabled);
            break;
        case 21:
            g_engineTempsConfig.enabled = !g_engineTempsConfig.enabled;
            Config::WriteBool("EngineTemps", "Enabled", g_engineTempsConfig.enabled);
            break;
        case 22:
            g_ffbLevelConfig.enabled = !g_ffbLevelConfig.enabled;
            Config::WriteBool("FfbLevel", "Enabled", g_ffbLevelConfig.enabled);
            break;
        case 23:
            g_conditionsConfig.enabled = !g_conditionsConfig.enabled;
            Config::WriteBool("Conditions", "Enabled", g_conditionsConfig.enabled);
            break;
        case 24:
            g_conditionsConfig.realWeather = !g_conditionsConfig.realWeather;
            Config::WriteBool("Conditions", "RealWeather", g_conditionsConfig.realWeather);
            break;
        case 25:
            g_relativeTimingConfig.showPitLaps = !g_relativeTimingConfig.showPitLaps;
            Config::WriteBool("RelativeTiming", "ShowPitLaps", g_relativeTimingConfig.showPitLaps);
            break;
        case 28:
            g_relativeTimingConfig.showGapBox = !g_relativeTimingConfig.showGapBox;
            Config::WriteBool("RelativeTiming", "ShowGapBox", g_relativeTimingConfig.showGapBox);
            break;
        case 27:
            g_relativeTimingConfig.showCarNumber = !g_relativeTimingConfig.showCarNumber;
            Config::WriteBool("RelativeTiming", "ShowCarNumber", g_relativeTimingConfig.showCarNumber);
            break;
        case 26:
            g_resetTimingRequested = true;
            break;
        case 31:
            g_brakeTempsConfig.enabled = !g_brakeTempsConfig.enabled;
            Config::WriteBool("BrakeTemps", "Enabled", g_brakeTempsConfig.enabled);
            break;
        case 32:
            g_brakeTempsConfig.showNow = !g_brakeTempsConfig.showNow;
            Config::WriteBool("BrakeTemps", "ShowNow", g_brakeTempsConfig.showNow);
            break;
        case 33:
            g_brakeTempsConfig.showMin = !g_brakeTempsConfig.showMin;
            Config::WriteBool("BrakeTemps", "ShowMin", g_brakeTempsConfig.showMin);
            break;
        case 34:
            g_brakeTempsConfig.showMax = !g_brakeTempsConfig.showMax;
            Config::WriteBool("BrakeTemps", "ShowMax", g_brakeTempsConfig.showMax);
            break;
        case 35:
            g_gForceConfig.enabled = !g_gForceConfig.enabled;
            Config::WriteBool("GForce", "Enabled", g_gForceConfig.enabled);
            break;
        case 36:
            g_wearSpreadConfig.enabled = !g_wearSpreadConfig.enabled;
            Config::WriteBool("WearSpread", "Enabled", g_wearSpreadConfig.enabled);
            break;
        case 41:
            g_relativeTimingConfig.showClass = !g_relativeTimingConfig.showClass;
            Config::WriteBool("RelativeTiming", "ShowClass", g_relativeTimingConfig.showClass);
            break;
        case 42:
            g_relativeTimingConfig.dimOtherClasses = !g_relativeTimingConfig.dimOtherClasses;
            Config::WriteBool("RelativeTiming", "DimOtherClasses", g_relativeTimingConfig.dimOtherClasses);
            break;
        case 45:
            g_pedalConfig.absTrace = g_pedalConfig.absTrace ? 0 : 1;   // saved with the car's layout
            break;
        case 46:
            g_buttonLogConfig.enabled = !g_buttonLogConfig.enabled;
            Config::WriteBool("ButtonLog", "Enabled", g_buttonLogConfig.enabled);
            break;
        case 47:
            CarLayout::RequestChooser();   // opened on the render thread
            break;
        case 44:
            g_ffbLevelConfig.vertical = !g_ffbLevelConfig.vertical;
            Config::WriteBool("FfbLevel", "Vertical", g_ffbLevelConfig.vertical);
            break;
        case 37:
            g_sessionMultsConfig.enabled = !g_sessionMultsConfig.enabled;
            Config::WriteBool("SessionMults", "Enabled", g_sessionMultsConfig.enabled);
            break;
        case 30:
            g_benchmarkConfig.enabled = !g_benchmarkConfig.enabled;
            Config::WriteBool("Benchmark", "Enabled", g_benchmarkConfig.enabled);
            break;
        case 29:
            // Saved like the others; switched on, it also checks now if it
            // has not this game start (a thread of its own, see UpdateCheck.h).
            g_updateCheckConfig.enabled = !g_updateCheckConfig.enabled;
            Config::WriteBool("Updates", "CheckForUpdates", g_updateCheckConfig.enabled);
            if (g_updateCheckConfig.enabled)
                UpdateCheck::Start();
            break;
        }
    }
}

namespace
{
    // Layout-mode panel name -> its code in the shortcut list (kListOrder).
    int PanelListCode(const char* name)
    {
        if (!name) return -1;
        static const struct { const char* panel; const char* iniKey; int code; } kMap[] =
        {
            { "Radar", "ShowRadar", -1 }, { "Pedal trace", "ShowPedalTrace", -1 }, { "Perf stats", "ShowPerf", -1 },
            { "Gear / speed", "ShowGear", -1 }, { "Delta bar", "ShowLapDelta", -1 }, { "PB delta", "ShowBestDelta", -1 },
            { "Standings", "ShowRelativeTiming", -1 }, { "Fuel", "ShowFuelPanel", -1 }, { "Tyres", "ShowTyresPanel", -1 },
            { "Brake bias", "ShowBrakeBiasPanel", -1 }, { "Tyre lockup", "ShowTyreLockup", -1 },
            { "Shift stats", "ShowShiftStats", -1 }, { "Tyre temps", "ShowTyreTemps", -1 },
            { "FFB spectrum", "ShowFfbGraph", -1 }, { "Track map", "ShowTrackMap", -1 }, { "DLL cost", "ShowDllCost", -1 },
            { "Clock", "ShowClock", -1 }, { "DRS", "ShowDrs", -1 }, { "Brake reaction", "ShowBrakeCue", -1 },
            { "Fuel save", nullptr, 1019 }, { "Tyre wear target", nullptr, 1020 }, { "Engine temps", nullptr, 1021 },
            { "FFB strength", nullptr, 1022 }, { "Track conditions", nullptr, 1023 }, { "Gap box", nullptr, 1028 },
            { "Benchmark", nullptr, 1030 }, { "Brake temps", nullptr, 1031 },
            { "G-force", nullptr, 1035 }, { "Tyre wear spread", nullptr, 1036 }, { "Session multipliers", nullptr, 1037 }, { "Button log", nullptr, 1046 },
        };
        for (const auto& m : kMap)
        {
            if (strcmp(m.panel, name) != 0) continue;
            if (!m.iniKey) return m.code;
            for (int i = 0; i < Shortcuts::ElementCount; ++i)
                if (strcmp(g_entries[i].iniKey, m.iniKey) == 0) return i;
        }
        return -1;
    }
}

bool Shortcuts::CanClosePanel(const char* name)
{
    return PanelListCode(name) >= 0;
}

void Shortcuts::ClosePanel(const char* name)
{
    const int code = PanelListCode(name);
    if (code < 0 || !ListEntryOn(code)) return;
    ToggleListEntry(code);
    Log::Write("Layout: closed '%s' (switched off; back on from the shortcut list)", name);
}

void Shortcuts::ShowAllPanels()
{
    for (int code = 0; code < Shortcuts::ElementCount; ++code)
        if (code != Shortcuts::BrakeCue   // a sound, not just a box: left as it is
            && !ListEntryOn(code))
            ToggleListEntry(code);
    // The boxes kept outside the element list (not the column options).
    static const int kExtra[] = { 1019, 1020, 1021, 1022, 1023, 1028, 1030, 1031, 1035, 1036, 1037, 1046 };
    for (int c : kExtra)
        if (!ListEntryOn(c))
            ToggleListEntry(c);
}

void Shortcuts::Poll()
{
    const ShortcutConfig& cfg = g_shortcutConfig;
    // Before the enabled check, so Toggled() reads the INI's on/off
    // states with shortcuts disabled too (review F199).
    SyncFromConfig();
    FinishSliderDrags();
    if (!cfg.enabled)
        return;

    g_lastPollMs.store(GetTickCount64(), std::memory_order_relaxed);

    // A queued INI write failed on the save thread: one warning, out of the
    // car only (that is when the writes happen; review F218/F276).
    if (!g_inRealtime.load(std::memory_order_relaxed) && Config::TakeSaveFailed())
    {
        sprintf_s(g_toastText, "Settings could not be saved -- check the INI is writable");
        ShowPopup(Popup::Warning, kWarningSeconds);
    }

    // The input thread (JoyThreadProc) reads the keyboard and the wheel,
    // sends the queued key presses and keeps rF2's Toggle Cursor binding
    // fresh -- all of which used to run here and could stall a frame. Started
    // once, wheel buttons set or not (it only opens DirectInput once one is);
    // should it fail to start, the same work runs here instead, so the
    // shortcuts keep working (the wheel buttons alone are then not read).
    if (!g_joyTried.exchange(true))
    {
        g_joyStop.store(false);
        g_joyThread = CreateThread(nullptr, 0, JoyThreadProc, nullptr, 0, nullptr);
        // NOT in efficiency mode (2026-11-24): rotary encoders send button
        // pulses only a few ms long, and EcoQoS stretched this thread's sleeps
        // enough to miss them -- the rotary lists stopped stepping.
        if (!g_joyThread)
            Log::Write("Shortcuts: could not start the input thread (error %lu) -- reading keys on the render thread",
                       GetLastError());
    }
    if (!g_joyThread)
    {
        static KeyboardState s_keys;
        static CursorKeyWatch s_cursorWatch;
        RefreshCursorKey(s_cursorWatch);
        PollKeyboard(s_keys, true);
    }

    // Overlay hidden (master toggle off): it does nothing but wait for its
    // own on/off key -- every other hotkey press is thrown away, and the
    // wheel/knob input below is dropped as it is out of the car (2026-12-03:
    // with two HUD DLLs installed, a hidden one must not act on the other's
    // keys or send car-setting key presses to rF2 a second time).
    if (!g_shortcutConfig.showOverlay)
        for (int h = 0; h < kHotCount; ++h)
            if (h != kHotMaster)
                TakePresses(h);

    // The Ctrl+Shift hotkeys, as counted by PollKeyboard: one count per
    // press, applied in the same order as always.
    for (int i = 0; i < ElementCount; ++i)
    {
        Entry& e = g_entries[i];
        for (int n = TakePresses(i); n > 0; --n)
        {
            e.visible = !e.visible;
            Persist(e);
            if (g_popup != Popup::Warning)
            {
                sprintf_s(g_toastText, "%s %s", e.label, e.visible ? "shown" : "hidden");
                ShowPopup(Popup::Toast, 1.5);
            }
            // Choosing something from the list closes it -- that behaviour
            // was liked and is deliberately kept.
            g_listOpen = false;
        }
    }

    for (int n = TakePresses(kHotList); n > 0; --n)
    {
        g_listOpen = !g_listOpen;
        QueryPerformanceCounter(&g_listTime);
    }

    // Reset session best -- in-memory only, so no confirmation needed.
    for (int n = TakePresses(kHotResetSb); n > 0; --n)
    {
        g_lapDelta.ResetSessionBest();
        g_miniSector.InvalidateReference();
        sprintf_s(g_toastText, "Session best cleared");
        ShowPopup(Popup::Toast, 2.0);
    }

    // Reset personal best -- DESTRUCTIVE (it deletes the saved file), so the
    // first press only arms it and says what is about to go; a second press
    // inside the window does it, and letting the window lapse cancels.
    for (int n = TakePresses(kHotResetPb); n > 0; --n)
    {
        if (g_pbArmed && SecondsSince(g_pbArmTime) <= cfg.resetConfirmSeconds)
        {
            g_lapDelta.ResetPersonalBest();
            g_miniSector.InvalidateReference();
            g_pbArmed = false;
            sprintf_s(g_toastText, "Personal best DELETED");
            ShowPopup(Popup::Toast, 3.0);
        }
        else
        {
            char what[96];
            g_lapDelta.DescribePersonalBest(what, sizeof(what));
            g_pbArmed = true;
            QueryPerformanceCounter(&g_pbArmTime);
            char kn[24];
            Config::ShortcutText(cfg.resetPersonalBest, kn, sizeof(kn));
            sprintf_s(g_toastText, "Delete personal best (%s)? Press %s again", what, kn);
            ShowPopup(Popup::Toast, cfg.resetConfirmSeconds);
        }
    }

    if (g_pbArmed && SecondsSince(g_pbArmTime) > cfg.resetConfirmSeconds)
        g_pbArmed = false;

    // Layout mode: drag panels with the mouse. Layout's own banner announces
    // it, so no message here; one still showing is cleared off the banner.
    for (int n = TakePresses(kHotLayout); n > 0; --n)
    {
        Layout::Toggle();
        if (g_popup != Popup::Warning)
        {
            if (Layout::Active())
            {
                // The cached binding (see CopyCursorKey): no file read here.
                const CursorKey cursorKey = CopyCursorKey();
                // Press rF2's own Toggle Cursor control for the driver rather
                // than just telling them which key it is -- but only if the
                // cursor is not already up, since the control is a toggle:
                // sending it while the cursor is already showing would hide
                // it again instead of doing nothing. The tap itself is sent
                // by the input thread (see PumpKeyPresses).
                if (!Layout::IsCursorVisible() && cursorKey.haveScan)
                    g_tapScan.store(cursorKey.scanCode);
                g_popup = Popup::None;
            }
            else
            {
                sprintf_s(g_toastText, "Layout mode off");
                ShowPopup(Popup::Toast, 2.0);
            }
        }
    }
    // Master on/off for the whole overlay. Deliberately ABOVE the list
    // handling: with the overlay hidden, its own toast is the only thing
    // still drawn, which is what keeps the key findable again.
    for (int n = TakePresses(kHotMaster); n > 0; --n)
    {
        g_shortcutConfig.showOverlay = !g_shortcutConfig.showOverlay;
        if (!Config::WriteBool("Shortcuts", "ShowOverlay", g_shortcutConfig.showOverlay))
            Log::Write("Shortcuts: failed to persist ShowOverlay");
        sprintf_s(g_toastText, "Overlay %s",
                  g_shortcutConfig.showOverlay ? "ON" : "OFF");
        ShowPopup(Popup::Toast, 1.5);
        // A hidden overlay with the list still open reads as broken.
        if (!g_shortcutConfig.showOverlay)
        {
            g_listOpen = false;
            if (Layout::Active()) Layout::Toggle();
            g_chatMs.store(0);
            g_asgStage.store(kMenuClosed);
        }
    }

    // --- Wheel buttons and the rotary menu ---
    // Buttons are read on the input thread (see JoyThreadProc), which only
    // opens DirectInput once a button is actually configured; only the
    // clicks it counted are applied here. The keyboard stands in for the
    // three rotaries (PollKeyboard) and always works, so the menu is usable
    // without any wheel buttons set (they all default to 0).
    TrackMapConfig& tmc = g_trackMapConfig;

    // Track map colouring: step through off / PB / SB / session fastest.
    const int mapSteps = g_mapModeSteps.exchange(0) * (g_shortcutConfig.showOverlay ? 1 : 0);
    if (mapSteps != 0)
    {
        tmc.deltaColourMode = (((tmc.deltaColourMode + mapSteps) % 4) + 4) % 4;
        Config::WriteFloat("TrackMap", "DeltaColourMode", static_cast<float>(tmc.deltaColourMode));
        if (g_popup != Popup::Warning)
        {
            sprintf_s(g_toastText, "Track map colour: %s", MapModeName(tmc.deltaColourMode));
            ShowPopup(Popup::Toast, 1.5);
        }
    }

    // Centre rotary + on/off button: the on/off list.
    // Out of the car the rotary lists are not drawn, so rotary input is
    // dropped there rather than acted on unseen (review F214); queued key
    // presses are dropped too, so none go into the garage screens.
    const bool knobsLive = g_inRealtime.load(std::memory_order_relaxed) && g_shortcutConfig.showOverlay;
    if (!knobsLive)
    {
        AcquireSRWLockExclusive(&g_keyQueueLock);
        g_keyQueue.clear();
        ReleaseSRWLockExclusive(&g_keyQueueLock);
    }
    // Moza KS mode: the assign menu's pick, then the steps of all five
    // controls.
    const bool ks = g_shortcutConfig.mozaKsWheel;
    if (!ks && g_activeSlot > 1) g_activeSlot = 0;
    const int commit = g_asgCommit.exchange(-1);
    if (ks && commit >= 0) AssignControl(commit / 1000, commit % 1000);
    int elemSteps = g_elemSteps.exchange(0) * (knobsLive ? 1 : 0);
    int ctlSteps[kCtlCount];
    for (int c = 0; c < kCtlCount; ++c)
    {
        g_ctlFnNow[c].store(g_ksFn[c]);
        ctlSteps[c] = g_slotAdj[c].exchange(0) * (knobsLive ? 1 : 0);
    }
    // The stick's on/off list: on screen for as long as it is open.
    static bool s_menuListWas = false;
    const bool menuList = g_asgStage.load() == kMenuOnOff && AssignOpen();
    if (menuList && !s_menuListWas) QueryPerformanceCounter(&g_elemSelTime);
    else if (!menuList && s_menuListWas) g_elemSelTime.QuadPart = 0;   // closed: gone at once
    s_menuListWas = menuList;
    elemSteps += g_asgListSteps.exchange(0) * (knobsLive ? 1 : 0);
    // In Moza KS mode the button only works while that list is open.
    const bool haveList = !ks || menuList;
    const int elemToggles = g_elemToggles.exchange(0) * (knobsLive && haveList ? 1 : 0);
    if (elemSteps != 0)
        // Clockwise (and "down" keys) move the highlight DOWN the list,
        // counter-clockwise UP (re-flipped 2026-11-25, user).
        g_elemIndex = StepListOrder(g_elemIndex, elemSteps);
    bool closeList = false;
    // The on/off button acts only on a list that is on screen: a press
    // while it is hidden just brings it up (review F198). After ESC the
    // highlight goes back to the first real entry, so a stray press later
    // cannot send Esc again.
    const bool elemListShown = !g_shortcutConfig.showKnobBox || SecondsSince(g_elemSelTime) <= 10.0;
    if (elemToggles % 2 != 0 && elemListShown)
    {
        if (kListOrder[g_elemIndex] == kCloseEntry)
        {
            closeList = true;
            QueueKeyPresses(kKeyEscape, 1);
            g_elemIndex = StepListOrder(0, 1);
        }
        else ToggleListEntry(kListOrder[g_elemIndex]);
    }
    if (closeList)
    {
        g_elemSelTime.QuadPart = 0;
        g_asgStage.store(kMenuClosed);
    }
    else if (elemSteps != 0 || elemToggles != 0)
        QueryPerformanceCounter(&g_elemSelTime);

    // Left and right rotaries each pick a setting -- only among those whose
    // display is switched on (car settings always) -- and their up/down
    // buttons change it. In Moza KS mode each of the five controls changes its
    // own function directly; one whose panel is off is left alone.
    for (int slot = 0; slot < (ks ? kCtlCount : 2); ++slot)
    {
        if (ks && (ctlSteps[slot] == 0 || g_ksFn[slot] == kFnNone)) continue;
        g_knobSetting = ks ? g_ksFn[slot] : g_knobSel[slot];
        const int selSteps = g_slotSel[slot].exchange(0) * (knobsLive ? 1 : 0);
        const int adjSteps = ctlSteps[slot];
        if (selSteps != 0 || adjSteps != 0)
            g_activeSlot = slot;
        if (!ks && !KnobAvailable(g_knobSetting))
            g_knobSetting = StepKnob(g_knobSetting, 1);
        // Like the on/off list: clockwise down, counter-clockwise up.
        for (int i = 0; i < selSteps; ++i) g_knobSetting = StepKnob(g_knobSetting, 1);
        for (int i = 0; i > selSteps; --i) g_knobSetting = StepKnob(g_knobSetting, -1);
        if (adjSteps != 0 && KnobAvailable(g_knobSetting))
        {
            switch (g_knobSetting)
            {
            case kKnobRadarRange:
            {
                // 10/15/20/25 m ahead and behind, stepping round (user, 2026-11-27). Side range unchanged.
                static const float kR[] = { 10.0f, 15.0f, 20.0f, 25.0f };
                const float cur = g_radarConfig.rangeRearM > g_radarConfig.rangeForwardM ? g_radarConfig.rangeRearM : g_radarConfig.rangeForwardM;
                int idx = 0;
                for (int r = 0; r < 4; ++r) if (cur >= kR[r] - 0.5f) idx = r;
                idx = ((idx + adjSteps) % 4 + 4) % 4;
                g_radarConfig.rangeForwardM = kR[idx];
                g_radarConfig.rangeRearM = kR[idx];
                Config::WriteFloat("Radar", "RangeForwardMeters", kR[idx]);
                Config::WriteFloat("Radar", "RangeRearMeters", kR[idx]);
                break;
            }
            case kKnobMapColour:
                tmc.deltaColourMode = (((tmc.deltaColourMode + adjSteps) % 4) + 4) % 4;
                Config::WriteFloat("TrackMap", "DeltaColourMode", static_cast<float>(tmc.deltaColourMode));
                break;
            case kKnobCoverOpacity:
            case kKnobCoverShade:
            {
                float& v = (g_knobSetting == kKnobCoverOpacity) ? g_coverBoxConfig.a : g_coverBoxConfig.grey;
                float nv = floorf((v + adjSteps * 0.05f) * 20.0f + 0.5f) / 20.0f;
                if (nv < 0.0f) nv = 0.0f;
                if (nv > 1.0f) nv = 1.0f;
                v = nv;
                Config::WriteFloat("CoverBox", g_knobSetting == kKnobCoverOpacity ? "Alpha" : "Grey", nv);
                break;
            }
            case kKnobFov:      QueueKeyPresses(kKeyFov, adjSteps); break;
            case kKnobSeatX:    QueueKeyPresses(kKeySeatX, adjSteps); break;
            case kKnobSeatY:    QueueKeyPresses(kKeySeatY, adjSteps); break;
            case kKnobMixture:  QueueKeyPresses(kKeyMixture, adjSteps); break;
            case kKnobShiftTarget: g_gearDisplay.AdjustShiftTarget(adjSteps); break;
            case kKnobTcLevel:  QueueKeyPresses(kKeyTc, adjSteps); break;
            case kKnobTcCut:    QueueKeyPresses(kKeyTcCut, adjSteps); break;
            case kKnobTcSlip:   QueueKeyPresses(kKeyTcSlip, adjSteps); break;
            case kKnobFrontArb: QueueKeyPresses(kKeyFrontArb, adjSteps); break;
            case kKnobRearArb:  QueueKeyPresses(kKeyRearArb, adjSteps); break;
            case kKnobAbs:      QueueKeyPresses(kKeyAbs, adjSteps); break;
            case kKnobBias:     QueueKeyPresses(kKeyBias, adjSteps); break;
            case kKnobFuelStint:
            {
                float v = floorf(g_fuelSaveConfig.stintMinutes + 0.5f) + static_cast<float>(adjSteps);
                if (v < -1.0f) v = -1.0f;   // -1 = auto, one step below off
                if (v > 240.0f) v = 240.0f;
                g_fuelSaveConfig.stintMinutes = v;
                Config::WriteFloat("FuelSave", "StintMinutes", v);
                break;
            }
            case kKnobRequiredStops:
            {
                int v = g_fuelSaveConfig.requiredStops + adjSteps;
                if (v < 0) v = 0;
                if (v > 9) v = 9;
                g_fuelSaveConfig.requiredStops = v;
                char buf[8];
                sprintf_s(buf, "%d", v);
                Config::WriteString("FuelSave", "RequiredStops", buf);
                break;
            }
            case kKnobRaceLength:
            {
                float v = floorf(g_fuelSaveConfig.raceMinutes + 0.5f) + 5.0f * static_cast<float>(adjSteps);
                if (v < 0.0f) v = 0.0f;
                if (v > 1440.0f) v = 1440.0f;
                g_fuelSaveConfig.raceMinutes = v;
                Config::WriteFloat("FuelSave", "RaceMinutes", v);
                break;
            }
            case kKnobFuelBox:
                // Two layouts, so any odd number of clicks flips it.
                if (adjSteps % 2 != 0)
                {
                    g_fuelSaveConfig.boxMode = g_fuelSaveConfig.boxMode == 0 ? 1 : 0;
                    Config::WriteString("FuelSave", "FuelBoxMode", g_fuelSaveConfig.boxMode == 0 ? "0" : "1");
                }
                break;
            case kKnobTyreWear:
            {
                float v = floorf(g_tyreSaveConfig.targetWearPercent + 0.5f) + static_cast<float>(adjSteps);
                if (v < 5.0f) v = 5.0f;
                if (v > 100.0f) v = 100.0f;
                g_tyreSaveConfig.targetWearPercent = v;
                Config::WriteFloat("TyreSave", "TargetWearPercent", v);
                break;
            }
            case kKnobPitLimit:
            {
                // One click = 1 km/h (or mph). From "off" the first click
                // starts at the learned limit (else 60 km/h / 40 mph);
                // turning below 20 switches it back off. Saved for this
                // track once you are out of the car.
                const GearDisplayStore::State gs = g_gearDisplay.Read();
                const double div = g_gearDisplayConfig.speedUnitsKmh ? 1.0 : 1.60934;
                double v;
                if (gs.pitLaneLimitKmh > 0.0)
                    v = floor(gs.pitLaneLimitKmh / div + 0.5) + adjSteps;
                else if (adjSteps < 0)
                    break;   // off: only a click up turns it on (review F414)
                else
                {
                    // From the learned limit (else 60 km/h / 40 mph), never below the
                    // 20 cut-off, so a low learned limit (30 km/h = 19 mph) can be set.
                    // The track's own limit (its .gdb, TrackAiw.h) comes first.
                    const double trackKmh = TrackAiw::PitLimitKmh();
                    const double start = trackKmh > 0.0 ? floor(trackKmh / div + 0.5)
                                       : gs.learnedPitLimitKmh > 0.0 ? floor(gs.learnedPitLimitKmh / div + 0.5)
                                       : (g_gearDisplayConfig.speedUnitsKmh ? 60.0 : 40.0);
                    v = (std::max)(start, 20.0) + (adjSteps - 1);
                }
                if (v > 250.0) v = 250.0;
                g_gearDisplay.SetPitLaneLimit(v < 20.0 ? 0.0 : v * div);
                break;
            }
            case kKnobPitTime:
                if (adjSteps % 2 != 0)
                {
                    g_relativeTimingConfig.pitTimeMode = g_relativeTimingConfig.pitTimeMode == 1 ? 0 : 1;
                    Config::WriteFloat("RelativeTiming", "PitTimeMode", static_cast<float>(g_relativeTimingConfig.pitTimeMode));
                }
                break;
            case kKnobFuelLaps:
                if (adjSteps % 2 != 0)
                {
                    g_fuelTyrePanelConfig.fuelShowLapsLeft = !g_fuelTyrePanelConfig.fuelShowLapsLeft;
                    Config::WriteBool("FuelTyrePanel", "FuelShowLapsLeft", g_fuelTyrePanelConfig.fuelShowLapsLeft);
                }
                break;
            case kKnobTyreLaps:
                if (adjSteps % 2 != 0)
                {
                    g_fuelTyrePanelConfig.tyreShowLapsLeft = !g_fuelTyrePanelConfig.tyreShowLapsLeft;
                    Config::WriteBool("FuelTyrePanel", "TyreShowLapsLeft", g_fuelTyrePanelConfig.tyreShowLapsLeft);
                }
                break;
            case kKnobLastLap:
                if (adjSteps % 2 != 0)
                {
                    g_lastLapConfig.enabled = !g_lastLapConfig.enabled;
                    Config::WriteBool("LastLap", "Enabled", g_lastLapConfig.enabled);
                }
                break;
            case kKnobPedalWindow:
            {
                // 3..20 s in 1 s steps, stopping at the ends.
                float v = floorf(g_pedalConfig.windowSeconds + 0.5f) + static_cast<float>(adjSteps);
                if (v < 3.0f) v = 3.0f;
                if (v > 20.0f) v = 20.0f;
                g_pedalConfig.windowSeconds = v;
                Config::WriteFloat("PedalTrace", "WindowSeconds", v);
                break;
            }
            case kKnobTyreTime:
            {
                float v = floorf(g_tyreSaveConfig.targetMinutes + 0.5f) + 5.0f * static_cast<float>(adjSteps);
                if (v < 0.0f) v = 0.0f;
                if (v > 600.0f) v = 600.0f;
                g_tyreSaveConfig.targetMinutes = v;
                Config::WriteFloat("TyreSave", "TargetMinutes", v);
                break;
            }
            case kKnobHeadlights:
                // A toggle: one press per turn, whichever way and however
                // many clicks the turn was.
            {
                // A turn's clicks reach Poll over several frames, so "one per turn"
                // means: no further press until the knob has rested 0.5 s (review F205).
                static ULONGLONG s_lightsMs = 0;
                const ULONGLONG lightsNow = GetTickCount64();
                if (lightsNow - s_lightsMs >= 500)
                    QueueKeyPresses(kKeyHeadlights, 1);
                s_lightsMs = lightsNow;
                break;
            }
            default:
                break;
            }
        }
        if (selSteps != 0)
            QueryPerformanceCounter(&g_knobSelTime);
        if (selSteps != 0 || adjSteps != 0)
            QueryPerformanceCounter(&g_knobUseTime);
        // Using a setting rotary leaves the on/off list view straight away.
        if (selSteps != 0 || adjSteps != 0)
            g_elemSelTime.QuadPart = 0;
        // The setting box (drawn in Draw) shows the setting; with it hidden,
        // fall back to a message.
        if ((selSteps != 0 || adjSteps != 0) && !g_shortcutConfig.showKnobBox && g_popup != Popup::Warning)
        {
            char value[64];
            if (ks) ControlValue(slot, value, sizeof(value));
            else KnobValue(g_knobSetting, value, sizeof(value));
            sprintf_s(g_toastText, "%s %s: %s", ks ? kCtlName[slot] : slot ? "R" : "L",
                      kKnobSettingName[g_knobSetting], value);
            ShowPopup(Popup::Toast, 5.0);
        }
        if (!ks) g_knobSel[slot] = g_knobSetting;
    }
    if (!ks) g_knobSetting = g_knobSel[g_activeSlot];

    // The presses queued above (and the Toggle Cursor tap) normally go out
    // from the input thread; only without one are they sent from here.
    if (!g_joyThread)
        PumpKeyPresses();
}

void Shortcuts::Init()
{
    if (!g_joyThread) g_joyTried.store(false);
}

void Shortcuts::Shutdown()
{
    if (!g_joyThread)
        return;
    g_joyStop.store(true);
    if (WaitForSingleObject(g_joyThread, 1000) != WAIT_OBJECT_0)
    {
        // Still running (stuck in a device scan?): keep this DLL loaded so
        // its code is not unmapped under it, and leave g_joyThread set so
        // nothing starts the render-thread fallback (review F234).
        HMODULE self = nullptr;
        GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_PIN,
                           reinterpret_cast<LPCWSTR>(&JoyThreadProc), &self);
        Log::Write("Shortcuts: input thread did not stop within 1 s -- DLL pinned");
        return;
    }
    CloseHandle(g_joyThread);
    g_joyThread = nullptr;
}

void Shortcuts::ToggleCursorKeyName(char* out, size_t outSize)
{
    const CursorKey k = CopyCursorKey();
    strncpy_s(out, outSize, k.name, _TRUNCATE);
}

bool Shortcuts::ListOpen()
{
    return g_listOpen;
}

bool Shortcuts::OverlayEnabled()
{
    // With shortcuts disabled outright the overlay stays up, for the same
    // reason Visible() returns true there: turning the feature off in the INI
    // must not strand the overlay hidden with no key left to bring it back.
    if (!g_shortcutConfig.enabled)
        return true;
    return g_shortcutConfig.showOverlay;
}

bool Shortcuts::MessageShowing()
{
    return PopupAlpha() > 0.0f;
}

void Shortcuts::ShowMessage(const char* text, double holdSeconds)
{
    strncpy_s(g_toastText, text, _TRUNCATE);
    ShowPopup(Popup::Toast, holdSeconds);
}

const char* Shortcuts::IniKey(Element e)
{
    return (e >= 0 && e < ElementCount) ? g_entries[e].iniKey : "";
}

bool Shortcuts::Toggled(Element e)
{
    return (e >= 0 && e < ElementCount) ? g_entries[e].visible : true;
}

void Shortcuts::SetVisible(Element e, bool visible)
{
    if (e < 0 || e >= ElementCount || g_entries[e].visible == visible)
        return;
    g_entries[e].visible = visible;
    Persist(g_entries[e]);
}

bool Shortcuts::Visible(Element e)
{
    if (e < 0 || e >= ElementCount)
        return true;
    // With shortcuts disabled everything stays visible rather than stuck at
    // whatever was last toggled -- otherwise turning the feature off in the
    // INI could leave an element permanently hidden with no way back.
    if (!g_shortcutConfig.enabled)
        return true;
    // Layout mode shows only the boxes that are on (user, 2026-11-27); it
    // used to force every box visible.
    return g_entries[e].visible;
}

void Shortcuts::ResetHint()
{
    // New session: the car starts from its own setup, so the "+N steps"
    // counts start again (review F191/F203/F213).
    for (int i = 0; i < kKeyCount; ++i)
        g_keyNetSteps[i].store(0);
    g_hintShownThisSession = false;
    g_wasRealtime = false;
    g_realtimeSince.QuadPart = 0;
}

// Back in the car from the garage: it starts from its setup again, so the
// "+N steps" counts do too (user, 2026-12-14). Told by the game's calls, so it
// also works while the overlay is hidden.
void Shortcuts::NoteInCar(bool inCar)
{
    static std::atomic<bool> s_inCar{ false };
    if (s_inCar.exchange(inCar) || !inCar) return;
    for (int i = 0; i < kKeyCount; ++i)
        g_keyNetSteps[i].store(0);
}

void Shortcuts::NoteRealtime(bool inRealtime)
{
    LARGE_INTEGER now, freq;
    QueryPerformanceCounter(&now);
    QueryPerformanceFrequency(&freq);

    if (inRealtime && !g_wasRealtime)
        g_realtimeSince = now;
    g_wasRealtime = inRealtime;

    if (!inRealtime || g_hintShownThisSession || !g_shortcutConfig.enabled
        || g_shortcutConfig.startupHintSeconds <= 0.0f || g_realtimeSince.QuadPart == 0)
        return;

    const double stableSeconds = static_cast<double>(now.QuadPart - g_realtimeSince.QuadPart)
                               / static_cast<double>(freq.QuadPart);
    if (stableSeconds < 2.0)
        return;
    // Not over another message (a car-layout notice, a save warning): tried
    // again on a later frame instead (review F381).
    if (PopupAlpha() > 0.0f && g_popup != Popup::Hint)
        return;

    char listKey[24], layoutKey[24];
    Config::ShortcutText(g_shortcutConfig.list, listKey, sizeof(listKey));
    Config::ShortcutText(g_shortcutConfig.layoutMode, layoutKey, sizeof(layoutKey));
    sprintf_s(g_toastText, "%s for shortcuts, %s to edit layout", listKey, layoutKey);
    ShowPopup(Popup::Hint, g_shortcutConfig.startupHintSeconds);
    g_hintShownThisSession = true;
}

void Shortcuts::Draw(Renderer& renderer, int screenWidth, int screenHeight, HWND hwnd)
{
    const ShortcutConfig& cfg = g_shortcutConfig;
    const float uiScale = static_cast<float>(screenHeight) / 2160.0f;

    // These draw their own panel, so suppress the per-string plate that
    // Renderer::AddText would otherwise put behind every line.
    const bool prevTextBg = renderer.TextBackgroundEnabled();
    renderer.SetTextBackground(false);

    // --- The shortcut list: a plain toggle now -- no auto-close timer.
    // It used to time itself out so it could never be left up by accident,
    // but that meant it could vanish mid-use (reading it, or clicking
    // through several rows) with no warning. Only the hotkey (or clicking
    // an element row, which still restarts nothing since there is no timer
    // left to restart) closes it now.
    //
    // NOT forced up just because layout mode is active: layout mode is used
    // from the cockpit (see Layout.cpp), and out of the car nothing but the
    // perf overlay stays up at all. Opening it once with its own hotkey
    // while driving is enough for Layout to know its box and let it be
    // dragged/resized from then on (see Layout.h).
    if (g_listOpen)
    {
        // Each temporary box on its own layer, so a later box's panel covers
        // an earlier box's text (review F148).
        renderer.BeginTopLayer();
        const float listScale = uiScale * cfg.listScale;
        // Text size preset (S / M / L boxes at the top): small is the compact
        // size of 2026-11-22, medium the size before it, large one more step
        // of the same ratio. Rows stay compact at every size.
        static const float kTextPx[3] = { 21.0f, 30.0f, 43.0f };
        static const float kTitlePx[3] = { 24.0f, 34.0f, 49.0f };
        static const float kPadPx[3] = { 15.0f, 22.0f, 31.0f };
        const int sizeIdx = (cfg.listTextSize >= 0 && cfg.listTextSize <= 2) ? cfg.listTextSize : 0;
        const float textPx = kTextPx[sizeIdx] * listScale;
        const float lineStep = textPx * 1.22f;
        const float padding = kPadPx[sizeIdx] * listScale;
        const float titlePx = kTitlePx[sizeIdx] * listScale;
        const float sizeBoxPx = titlePx * 1.15f;               // S / M / L boxes
        const float sizeBoxGap = titlePx * 0.3f;
        const float sizeBoxesW = 3.0f * sizeBoxPx + 2.0f * sizeBoxGap;

        // The visibility toggles, then the ACTIONS -- resets and panel
        // positioning -- which are not Elements and so are not in g_entries.
        const float infoPx = textPx * 0.85f;
        const int kMaxLines = ElementCount + 80;
        char lines[kMaxLines][96];         // info rows only: full text
        char keyPart[kMaxLines][24];       // hotkey rows: "Ctrl+Shift+X", empty = no key
        char labelPart[kMaxLines][80];     // hotkey rows: the label after the key column
        int rowElementIndex[kMaxLines];   // -1 = not a toggleable element row
        bool rowIsInfo[kMaxLines];        // dimmer, smaller -- not a hotkey at all
        int rowCustom[kMaxLines];         // -1, or a menu-setting row id (see addSettingRow)
        int rowGroup[kMaxLines];          // -1, or index into kGroupName (heading + its rows)
        int rowKind[kMaxLines];           // -1, or a ListKind (entry rows in a group)
        const char* offSuffix[kMaxLines]; // rows that show this after the label while off (nullptr = none)
        for (int i = 0; i < kMaxLines; ++i) { rowCustom[i] = -1; rowGroup[i] = -1; rowKind[i] = -1; offSuffix[i] = nullptr; }
        int n = 0;
        float widest = renderer.MeasureText("Overlay shortcuts", titlePx) + titlePx * 1.5f + sizeBoxesW;
        // The key text varies in width ("1" vs "Ctrl+Shift+F1"), so the
        // labels after it land at different x per row unless drawn as a
        // second, fixed-x column starting past the widest key in the list.
        float widestKeyPx = 0.0f;
        // Width of a label with every digit as '8' (the widest digit), so a
        // value changing (37% -> 100%) never widens the list (user, 2026-12-01).
        auto tmplW = [&](const char* text, float px)
        {
            char t[256];
            strncpy_s(t, text, _TRUNCATE);
            for (char* c = t; *c; ++c) if (*c >= '0' && *c <= '9') *c = '8';
            return renderer.MeasureText(t, px);
        };
        const float keyLabelGapPx = 22.0f * (uiScale * cfg.listScale);

        // BOUNDS FIRST, in both builders. These write into fixed stack
        // arrays sized kMaxLines, and the row count is the sum of a dozen
        // scattered calls below -- so the day someone adds a row past the
        // cap, the failure without this is a stack smash inside the render
        // thread, not a missing line. Dropping the row is the right loss.
        auto addInfo = [&](const char* text)
        {
            if (n >= kMaxLines)
                return;
            strncpy_s(lines[n], text, _TRUNCATE);  // a 3-digit button made the wheel row 96+ chars (review F208)
            rowElementIndex[n] = -1;
            rowIsInfo[n] = true;
            const float w = tmplW(text, infoPx);
            if (w > widest) widest = w;
            ++n;
        };
        // key <= 0 means unassigned (see ShortcutConfig). A row that can be
        // clicked leaves the key column empty then; the actions, which only
        // have a key, say "Unassigned" (addAction).
        auto addActionRow = [&](int key, const char* label, const char* noKey = "")
        {
            if (n >= kMaxLines)
                return;
            if (key <= 0)
            {
                strcpy_s(keyPart[n], noKey);
            }
            else
            {
                Config::ShortcutText(key, keyPart[n], sizeof(keyPart[n]));
            }
            strcpy_s(labelPart[n], label);
            rowElementIndex[n] = -1;
            rowIsInfo[n] = false;
            const float kw = renderer.MeasureText(keyPart[n], textPx);
            if (kw > widestKeyPx) widestKeyPx = kw;
            ++n;
        };
        auto addAction = [&](int key, const char* label)
        {
            addActionRow(key, label, "Unassigned");
        };
        auto addElement = [&](int elemIndex)
        {
            char label[80];
            sprintf_s(label, "%s%s", g_entries[elemIndex].label,
                      g_entries[elemIndex].visible ? "" : "   (hidden)");
            const int before = n;
            addActionRow(g_entries[elemIndex].key, label);
            // Only tag the row if one was actually added: without this a
            // dropped row would retag the PREVIOUS row as this element, so
            // clicking it would toggle the wrong panel.
            if (n > before)
                rowElementIndex[n - 1] = elemIndex;
            // Registered at its biggest size (user, 2026-12-01): reserve the
            // suffix's width whether or not it is shown now.
            if (n > before)
                offSuffix[n - 1] = OffSuffix(elemIndex);
        };

        // How to actually USE the list -- not hotkeys, so they carry no key
        // binding and cannot be clicked.
        addInfo("Click a row below to toggle it (mouse cursor must be visible)");
        // rF2's Toggle Cursor key: the input thread's cached copy (see
        // CopyCursorKey). No file read here: see CursorKey for the spikes.
        const CursorKey cursorKey = CopyCursorKey();
        char cursorInfo[64];
        sprintf_s(cursorInfo, "Enable mouse cursor: Toggle Cursor (%s)", cursorKey.name);
        addInfo(cursorInfo);

        // The two most important bindings, first: how to get back to this
        // list, and how to rearrange the HUD. Everything else can be
        // rediscovered from here, but these two are how you reach it.
        addAction(cfg.list, "This list");
        addAction(cfg.layoutMode, "Layout mode -- drag / resize panels");


        addAction(cfg.masterToggle, "Overlay on/off (everything)");
        addAction(cfg.resetSessionBest, "Reset session best");
        addAction(cfg.resetPersonalBest, "Delete personal best (press twice)");

        // Label for the relative-timing "cars shown" slider drawn manually
        // below the normal row loop (see there) -- reserved here as a plain
        // info row so the panel's own width/height sizing accounts for it
        // like every other line, even though its actual control is custom.
        const int carsSliderLabelRow = n;
        char carsSliderLabel[64];
        sprintf_s(carsSliderLabel, "Relative timing: cars shown (%d)",
                  static_cast<int>(g_relativeTimingConfig.visibleCars + 0.5f));
        addInfo(carsSliderLabel);

        // Clickable settings rows, so none of it needs the INI.
        auto addSettingRow = [&](int id, const char* label)
        {
            const int before = n;
            addActionRow(0, label);
            if (n > before)
                rowCustom[n - 1] = id;
        };

        // Every panel and on/off option, in groups (kListOrder, shared with
        // the centre rotary).
        // Cover boxes: how many (each placed and sized in layout mode), and
        // their one shared shade -- right under the cover boxes' own on/off
        // row (user, 2026-11-25), added in the loop below.
        int coverGreyRow = -1;
        char coverGreyLabel[48];
        int coverAlphaRow = -1;
        char coverAlphaLabel[48];
        char coverLine[96];
        char coverRemoveLine[96];
        auto addCoverRows = [&]()
        {
            sprintf_s(coverLine, "  Cover boxes: %d  (%s)", g_coverBoxConfig.count,
                      g_coverBoxConfig.count < CoverBoxConfig::kMaxBoxes ? "click to add one" : "the most there can be");
            const int before = n;
            addActionRow(0, coverLine);
            if (n > before) rowCustom[n - 1] = 16;
            strcpy_s(coverRemoveLine, "  Remove the last cover box");
            const int beforeRemove = n;
            addActionRow(0, coverRemoveLine);
            if (n > beforeRemove) rowCustom[n - 1] = 90;
            coverGreyRow = n;
            sprintf_s(coverGreyLabel, "  Cover box shade (%d%% white)",
                      static_cast<int>(g_coverBoxConfig.grey * 100.0f + 0.5f));
            addInfo(coverGreyLabel);
            coverAlphaRow = n;
            sprintf_s(coverAlphaLabel, "  Cover box opacity (%d%%)",
                      static_cast<int>(g_coverBoxConfig.a * 100.0f + 0.5f));
            addInfo(coverAlphaLabel);
        };
        int curGroup = -1;
        for (int code : kListOrder)
        {
            if (code == kCloseEntry) continue;   // rotary only
            const int before = n;
            if (code < 0) { curGroup = -1 - code; addInfo(kGroupName[curGroup]); }
            else if (code < 1000) { addElement(code); if (code == Shortcuts::CoverBoxes) addCoverRows(); }
            else
            {
                const int id = code - 1000;
                char line[80];
                const bool action = code == kResetTowerCode || code == kLayoutsCode;
                if (action) sprintf_s(line, ">> %s", ListEntryLabel(code));
                else sprintf_s(line, "%s%s", ListEntryLabel(code), ListEntryOn(code) ? "" : OffSuffix(code));
                addSettingRow(id, line);
                if (n > before && !action)
                    offSuffix[n - 1] = OffSuffix(code);
            }
            // Tag the row(s) just added with their group and, for entries,
            // what they show (icon, screen-map box).
            for (int r = before; r < n; ++r)
            {
                rowGroup[r] = curGroup;
                rowKind[r] = code < 0 ? -1 : ListKindFor(code);
            }
        }
        // Moza KS wheel: its five controls and stick menus, off by default.
        {
            char ksLine[80];
            sprintf_s(ksLine, "  [%c] Moza KS wheel controls (for that wheel only)", g_shortcutConfig.mozaKsWheel ? 'x' : ' ');
            addSettingRow(43, ksLine);
        }
        if (g_shortcutConfig.mozaKsWheel)
        {
            addInfo("KS left stick: right / left = next / previous list (what each control does, boxes on / off)");
            addInfo("Keys: Insert/Delete left rotary, Home/End centre rotary, PgUp/PgDn right rotary");
        }
        else
        {
        // How to drive the list without the mouse.
        addInfo("Rotaries: Home/End on/off list, Insert/Delete left setting, PgUp/PgDn right setting");
        {
            const ShortcutConfig& w = g_shortcutConfig;
            if (AnyWheelButtonBound(w))
            {
                char knobLabel[160];
                sprintf_s(knobLabel, "Wheel: btn %d/%d on/off item, %d toggles; left %d/%d setting, %d/%d up/down; right %d/%d, %d/%d",
                          w.centreKnobPrevButton, w.centreKnobNextButton, w.elementToggleButton,
                          w.leftKnobPrevButton, w.leftKnobNextButton, w.leftSettingUpButton, w.leftSettingDownButton,
                          w.rightKnobPrevButton, w.rightKnobNextButton, w.rightSettingUpButton, w.rightSettingDownButton);
                addInfo(knobLabel);
            }
            else
                addInfo(kNoWheelHint);
        }
        }
        char lsLine[64];

        // ABS / TC box beside the gear digit: each on or off.
        sprintf_s(lsLine, "  [%c] ABS indicator (gear box)", g_gearDisplayConfig.showAbs ? 'x' : ' ');
        addSettingRow(8, lsLine);
        sprintf_s(lsLine, "  [%c] TC indicator (gear box)", g_gearDisplayConfig.showTc ? 'x' : ' ');
        addSettingRow(9, lsLine);

        // Track map: colouring, and this circuit's rotation / mirror /
        // re-record (the same as the layout-mode controls under the map).
        int mapRotLabelRow = -1;
        char mapRotLabel[64];
        int mapSectorsLabelRow = -1;
        char mapSectorsLabel[64];
        {
            const TrackMapConfig& t = g_trackMapConfig;
            const char* mode = MapModeName(t.deltaColourMode);
            char mapLine[96];
            if (t.deltaPrevButton > 0 || t.deltaNextButton > 0)
                sprintf_s(mapLine, "Track map colour: %s  (click, or wheel btn %d/%d)", mode, t.deltaPrevButton, t.deltaNextButton);
            else
                sprintf_s(mapLine, "Track map colour: %s  (click to change)", mode);
            addSettingRow(13, mapLine);
            mapSectorsLabelRow = n;
            sprintf_s(mapSectorsLabel, "Track map mini-sectors (%d per lap)", t.deltaSectorCount);
            addInfo(mapSectorsLabel);
            if (TrackMap::HasMap())
            {
                mapRotLabelRow = n;
                sprintf_s(mapRotLabel, "Track map rotation (%.0f deg, this circuit)", TrackMap::RotationDegrees());
                addInfo(mapRotLabel);
                sprintf_s(mapLine, "  [%c] Track map mirrored", TrackMap::Mirrored() ? 'x' : ' ');
                addSettingRow(14, mapLine);
                // Not for a map from the track's own AI file: that file wins again next session.
                if (!TrackMap::FromTrackFile())
                    addSettingRow(15, TrackMap::Rerecording() ? ">> Re-recording map on the next clean lap (click to cancel)"
                                                              : ">> Re-record this track map");
            }
        }

        const int beepDropLabelRow = n;
        char beepDropLabel[64];
        if (g_brakeCueConfig.minSpeedDropKmh < 0.5f)
            strcpy_s(beepDropLabel, "Brake beep: every braking point");
        else
            sprintf_s(beepDropLabel, "Brake beep: only stops losing %.0f+ km/h", g_brakeCueConfig.minSpeedDropKmh);
        addInfo(beepDropLabel);

        // Text font and weight, each cycled by clicking.
        {
            char fontLine[96];
            if (g_textFontConfig.font == 0)
                sprintf_s(fontLine, "Text font: Auto (%s)  (click to change)", renderer.ActiveFontFace());
            else
                sprintf_s(fontLine, "Text font: %s  (click to change)", renderer.ActiveFontFace());
            addSettingRow(17, fontLine);
            sprintf_s(fontLine, "Text weight: %s  (click to change)", Renderer::kWeightNames[g_textFontConfig.weight]);
            addSettingRow(18, fontLine);
            // id 40: 19..29 are taken by the extra on/off rows.
            sprintf_s(fontLine, "  [%c] Box rate + cost labels (Hz, ms per frame)", g_dllCostConfig.showBoxStats ? 'x' : ' ');
            addSettingRow(40, fontLine);
        }
        char versionLine[32];
        sprintf_s(versionLine, "ver. %s", RF2RO_VERSION);
        addInfo(versionLine);
        addInfo("Created by Paul Kiernan, Shamrock Kiernan Racing (SKR)");
        addInfo("Discord: paul_kiernan_27");
        addInfo("Thanks to the SRGP community (simracing-gp.net) for testing & feedback");
        addInfo("Thanks to TinyPedal (open source, GPL-3, github.com/TinyPedal) for help with the code");
        addInfo("Guaranteed* to make you 0.3s faster (*not guaranteed)");

        const int totalLines = n;

        // Now that widestKeyPx is final, resolve how wide each hotkey row
        // actually is (key column + gap + its own label) and fold that into
        // the panel width alongside the info rows measured earlier.
        // A square icon column between the key and the label (group rows
        // draw an icon there; other hotkey rows just leave it empty).
        const float iconColW = textPx * 1.3f;
        const float iconColX = widestKeyPx + keyLabelGapPx;
        const float labelColumnX = iconColX + iconColW;
        for (int i = 0; i < totalLines; ++i)
        {
            if (rowIsInfo[i]) continue;
            float w = labelColumnX + tmplW(labelPart[i], textPx);
            if (offSuffix[i] && !strstr(labelPart[i], offSuffix[i]))
                w += renderer.MeasureText(offSuffix[i], textPx);
            if (w > widest) widest = w;
        }
        // Rows that cycle through named options: reserve the longest option.
        {
            char t[160];
            auto reserve = [&](const char* fmt, const char* opt)
            {
                sprintf_s(t, fmt, opt);
                const float w = labelColumnX + tmplW(t, textPx);
                if (w > widest) widest = w;
            };
            for (int k = 0; k < Renderer::kFontCount; ++k)
            {
                reserve("Text font: %s  (click to change)", Renderer::kFontNames[k]);
                char a[96]; sprintf_s(a, "Auto (%s)", Renderer::kFontNames[k]);
                reserve("Text font: %s  (click to change)", a);
            }
            for (int k = 0; k < Renderer::kWeightCount; ++k) reserve("Text weight: %s  (click to change)", Renderer::kWeightNames[k]);
            for (int k = 0; k < 8; ++k) reserve("Track map colour: %s  (click to change)", MapModeName(k));
            for (int k = 0; k < 4; ++k) reserve("Track map colour: %s  (click, or wheel btn 88/88)", MapModeName(k));
            reserve("  Red from: %s  (click to change)", "best-lap brake pressure");
        }
        // Registered at its biggest size (user, 2026-12-01): labels that change
        // with settings (font name, key names) never shrink the reserved width
        // back -- keep the widest seen for this text size and scale.
        {
            static float s_widestSeen[3] = { 0.0f, 0.0f, 0.0f };
            static float s_widestScale[3] = { 0.0f, 0.0f, 0.0f };
            if (s_widestScale[sizeIdx] != listScale) { s_widestScale[sizeIdx] = listScale; s_widestSeen[sizeIdx] = 0.0f; }
            if (widest > s_widestSeen[sizeIdx]) s_widestSeen[sizeIdx] = widest;
            widest = s_widestSeen[sizeIdx];
        }

        // Each row's own vertical pitch, sized off its OWN font size rather
        // than one pitch shared with the (larger) hotkey rows -- an info row
        // drawn at infoPx but spaced as if it were textPx read as double-
        // spaced, most visibly in the version/credits block at the bottom.
        const float infoLineStep = infoPx * 1.2f;
        // Extra room reserved under the cars-shown label for the actual
        // slider bar+knob, which isn't part of the generic text-row system.
        const float carsSliderBarExtraPx = lineStep * 1.1f;
        float rowStep[kMaxLines];
        float rowY[kMaxLines];
        float cumulativeY = 0.0f;
        for (int i = 0; i < totalLines; ++i)
        {
            rowStep[i] = (rowIsInfo[i] && rowGroup[i] < 0) ? infoLineStep : lineStep;   // group headings: full pitch
            if (i == carsSliderLabelRow || i == mapRotLabelRow || i == mapSectorsLabelRow
                || i == coverGreyRow || i == coverAlphaRow || i == beepDropLabelRow)
                rowStep[i] += carsSliderBarExtraPx;
            rowY[i] = cumulativeY;
            cumulativeY += rowStep[i];
        }
        // Flush to the LEFT edge, below the fuel/tyre panel -- anchored to
        // that panel's real bottom edge rather than a fixed fraction, so a
        // taller panel (more rows in a race) pushes this down instead of
        // being overlapped by it.
        // -1 means "auto-anchor below the fuel/tyre panel's real bottom
        // edge", which is what this did before it was draggable -- a taller
        // panel pushed the list down rather than overlapping it. The first
        // drag resolves the sentinel, and the list is fixed from then on:
        // that auto-anchoring is given up in exchange for being placeable.
        if (cfg.listPosYFraction < 0.0f || cfg.listPosXFraction < 0.0f)
        {
            g_shortcutConfig.listPosXFraction = padding / screenWidth;
            g_shortcutConfig.listPosYFraction =
                (FuelTyrePanel::BottomEdgeY(screenWidth, screenHeight) + padding) / screenHeight;
        }
        const float leftX = screenWidth * cfg.listPosXFraction;
        const float topY = screenHeight * cfg.listPosYFraction;

        // Scrolling: the rows get whatever is left between the title and the
        // bottom of the screen. If they all fit, nothing changes; otherwise
        // only a window of whole rows is drawn and a scroll bar appears in an
        // extra strip on the right of the panel.
        const float titleBlockH = titlePx + lineStep * 0.5f;
        float viewH = screenHeight - padding * 2.0f - (topY + titleBlockH);
        if (viewH < lineStep * 3.0f) viewH = lineStep * 3.0f;
        const bool scrolling = cumulativeY > viewH;
        int maxFirstRow = 0;
        if (scrolling)
        {
            // The last first-row that still fills the view down to the end.
            maxFirstRow = totalLines - 1;
            while (maxFirstRow > 0 && cumulativeY - rowY[maxFirstRow - 1] <= viewH)
                --maxFirstRow;
        }
        if (g_listFirstRow > maxFirstRow) g_listFirstRow = maxFirstRow;
        if (g_listFirstRow < 0) g_listFirstRow = 0;
        const float scrollBarStripW = scrolling ? 26.0f * listScale : 0.0f;
        const float panelW = widest + scrollBarStripW;
        const float shownRowsH = scrolling ? viewH : cumulativeY;
        const float blockH = titleBlockH + shownRowsH;

        Layout::Register("Shortcut list", "Shortcuts", "ListPosXFraction", "ListPosYFraction",
                         &g_shortcutConfig.listPosXFraction, &g_shortcutConfig.listPosYFraction,
                         leftX + panelW * 0.5f, topY + blockH * 0.5f,
                         panelW * 0.5f + padding, blockH * 0.5f + padding,
                         &g_shortcutConfig.listScale, "ListScale");

        renderer.AddFilledRoundedRect(leftX + panelW * 0.5f, topY + blockH * 0.5f,
                                      panelW * 0.5f + padding, blockH * 0.5f + padding,
                                      10.0f * listScale, 0.0f,
                                      0.02f, 0.02f, 0.02f, 0.95f);

        float y = topY;
        renderer.AddText(leftX, y, "Overlay shortcuts", titlePx, 1.0f, 1.0f, 1.0f, 1.0f);
        // Text size: three boxes at the right of the title line.
        float sizeBoxX[3];
        const float sizeBoxCY = y + titlePx * 0.5f;
        {
            static const char* const kSizeName[3] = { "S", "M", "L" };
            for (int i = 0; i < 3; ++i)
            {
                sizeBoxX[i] = leftX + panelW - sizeBoxesW + sizeBoxPx * 0.5f + i * (sizeBoxPx + sizeBoxGap);
                const bool on = i == sizeIdx;
                renderer.AddFilledRoundedRect(sizeBoxX[i], sizeBoxCY, sizeBoxPx * 0.5f, sizeBoxPx * 0.5f, 4.0f * listScale, 0.0f,
                                              on ? 0.30f : 0.16f, on ? 0.55f : 0.16f, on ? 0.95f : 0.16f, 1.0f);
                renderer.AddText(sizeBoxX[i], sizeBoxCY - titlePx * 0.42f, kSizeName[i], titlePx * 0.8f,
                                 1.0f, 1.0f, 1.0f, on ? 1.0f : 0.7f, Renderer::HAlign::Center);
            }
        }
        y += titlePx + lineStep * 0.5f;

        // Clicking a row toggles it, so the hotkeys do not have to be
        // recalled at all. Only live while the cursor is actually visible --
        // see Layout::CursorPosition. The click still reaches the game
        // underneath (a plugin cannot consume input without hooking the
        // window procedure), but with the cursor showing you are by
        // definition not mid-corner.
        float cursorX = 0.0f, cursorY = 0.0f;
        const bool haveCursor = Layout::CursorPosition(hwnd, screenWidth, screenHeight, cursorX, cursorY);
        const bool clickNow = haveCursor && (GetAsyncKeyState(VK_LBUTTON) & 0x8000) != 0;
        bool clickEdge = clickNow && !g_listClickDown;
        g_listClickDown = clickNow;
        // In layout mode a press on the list starts Layout's drag of it, so
        // it is not also a row, box or slider click (review F209).
        if (Layout::Active())
            clickEdge = false;

        // S / M / L text size boxes.
        if (clickEdge && fabsf(cursorY - sizeBoxCY) <= sizeBoxPx * 0.5f)
            for (int i = 0; i < 3; ++i)
                if (fabsf(cursorX - sizeBoxX[i]) <= sizeBoxPx * 0.5f)
                {
                    g_shortcutConfig.listTextSize = i;
                    { char v[4]; sprintf_s(v, "%d", i); Config::WriteString("Shortcuts", "ListTextSize", v); }
                    clickEdge = false;
                    QueryPerformanceCounter(&g_listTime);
                }

        // Move (title strip) and resize (corner squares) while the list is
        // shown. Layout mode does its own dragging, so this stays out of it.
        if (!Layout::Active())
        {
            const float boxL = leftX - padding, boxT = topY - padding;
            const float boxR = leftX + panelW + padding, boxB = topY + blockH + padding;
            const float handle = 14.0f * listScale;
            for (int c = 0; c < 4; ++c)
            {
                const float hx = (c & 1) ? boxL : boxR, hy = (c & 2) ? boxT : boxB;
                renderer.AddFilledRect(hx, hy, handle * 0.5f, handle * 0.5f, 0.0f, 0.45f, 0.75f, 1.0f, 0.9f);
            }
            if (clickEdge)
            {
                for (int c = 0; c < 4 && !g_listResizing; ++c)
                {
                    const float hx = (c & 1) ? boxL : boxR, hy = (c & 2) ? boxT : boxB;
                    if (fabsf(cursorX - hx) <= handle && fabsf(cursorY - hy) <= handle)
                    {
                        g_listResizing = true;
                        g_listSideX = (c & 1) ? 1.0f : -1.0f;   // anchor = opposite corner
                        g_listSideY = (c & 2) ? 1.0f : -1.0f;
                        g_listAnchorX = g_listSideX > 0.0f ? boxR : boxL;
                        g_listAnchorY = g_listSideY > 0.0f ? boxB : boxT;
                        g_listStartDist = (std::max)(1.0f, hypotf(cursorX - g_listAnchorX, cursorY - g_listAnchorY));
                        g_listStartScale = cfg.listScale;
                    }
                }
                if (!g_listResizing && cursorX >= boxL && cursorX <= boxR && cursorY >= boxT && cursorY <= topY + titlePx)
                {
                    g_listMoving = true;
                    g_listGrabDX = cursorX - leftX;
                    g_listGrabDY = cursorY - topY;
                }
                if (g_listResizing || g_listMoving) clickEdge = false;   // not a row click
            }
            if (g_listMoving)
            {
                if (clickNow)
                {
                    g_shortcutConfig.listPosXFraction = (std::min)(0.98f, (std::max)(0.0f, (cursorX - g_listGrabDX) / screenWidth));
                    g_shortcutConfig.listPosYFraction = (std::min)(0.98f, (std::max)(0.0f, (cursorY - g_listGrabDY) / screenHeight));
                }
                else
                {
                    g_listMoving = false;
                    Config::WriteFloat("Shortcuts", "ListPosXFraction", g_shortcutConfig.listPosXFraction);
                    Config::WriteFloat("Shortcuts", "ListPosYFraction", g_shortcutConfig.listPosYFraction);
                }
            }
            if (g_listResizing)
            {
                if (clickNow)
                {
                    const float dist = hypotf(cursorX - g_listAnchorX, cursorY - g_listAnchorY);
                    const float newScale = (std::min)(2.5f, (std::max)(0.4f, g_listStartScale * dist / g_listStartDist));
                    // Everything in the list scales with listScale, so the box
                    // does too: place it so the anchored corner stays put.
                    const float k = cfg.listScale > 0.0f ? newScale / cfg.listScale : 1.0f;
                    const float newW = (boxR - boxL) * k, newH = (boxB - boxT) * k;
                    const float newBoxL = g_listSideX > 0.0f ? g_listAnchorX - newW : g_listAnchorX;
                    const float newBoxT = g_listSideY > 0.0f ? g_listAnchorY - newH : g_listAnchorY;
                    // Kept in 0..0.98 like a move: a negative value means
                    // "auto position" and would snap the list away (review F210).
                    g_shortcutConfig.listPosXFraction = (std::min)(0.98f, (std::max)(0.0f, (newBoxL + padding * k) / screenWidth));
                    g_shortcutConfig.listPosYFraction = (std::min)(0.98f, (std::max)(0.0f, (newBoxT + padding * k) / screenHeight));
                    g_shortcutConfig.listScale = newScale;
                }
                else
                {
                    g_listResizing = false;
                    Config::WriteFloat("Shortcuts", "ListScale", g_shortcutConfig.listScale);
                    Config::WriteFloat("Shortcuts", "ListPosXFraction", g_shortcutConfig.listPosXFraction);
                    Config::WriteFloat("Shortcuts", "ListPosYFraction", g_shortcutConfig.listPosYFraction);
                }
            }
            if (g_listMoving || g_listResizing)
                QueryPerformanceCounter(&g_listTime);   // keep it open while being handled
        }

        const float rowsTopY = y;

        // --- Scroll bar: drag the thumb, or click the track above/below it
        // to move a page. Handled before the rows so the rows below use the
        // offset this frame actually draws with.
        if (scrolling)
        {
            const float maxOffset = rowY[maxFirstRow];
            const float barX = leftX + widest + padding * 0.5f + scrollBarStripW * 0.5f;
            const float barHalfW = 5.0f * listScale;
            const float trackTop = rowsTopY;
            const float trackH = viewH;
            float thumbH = trackH * viewH / cumulativeY;
            if (thumbH < lineStep * 2.0f) thumbH = lineStep * 2.0f;
            if (thumbH > trackH) thumbH = trackH;
            auto thumbTopFor = [&](float offset)
            {
                return trackTop + (trackH - thumbH) * (maxOffset > 0.0f ? offset / maxOffset : 0.0f);
            };
            // The whole-row first row closest to a pixel offset.
            auto rowForOffset = [&](float offset)
            {
                int best = 0;
                for (int i = 1; i <= maxFirstRow; ++i)
                    if (fabsf(rowY[i] - offset) < fabsf(rowY[best] - offset))
                        best = i;
                return best;
            };

            const float thumbTop = thumbTopFor(rowY[g_listFirstRow]);
            // Starts a little left of the drawn bar, not at the sliders' right
            // end, so a slider knob at its maximum is not under it (review F211).
            const bool overBar = haveCursor
                && cursorX >= barX - barHalfW * 2.0f
                && cursorX <= barX + scrollBarStripW * 0.5f + padding * 0.5f
                && cursorY >= trackTop && cursorY <= trackTop + trackH;
            const bool overThumb = overBar && cursorY >= thumbTop && cursorY <= thumbTop + thumbH;
            if (clickEdge && overThumb)
            {
                g_listScrollDragging = true;
                g_listScrollGrabPx = cursorY - thumbTop;
            }
            else if (clickEdge && overBar)
            {
                const float page = viewH * 0.9f;
                const float target = rowY[g_listFirstRow] + (cursorY < thumbTop ? -page : page);
                g_listFirstRow = rowForOffset(target < 0.0f ? 0.0f : (target > maxOffset ? maxOffset : target));
            }
            if (overBar)
                clickEdge = false;   // used by the bar: not also a row click
            if (!clickNow)
                g_listScrollDragging = false;
            if (g_listScrollDragging && haveCursor && trackH > thumbH)
            {
                float f = (cursorY - g_listScrollGrabPx - trackTop) / (trackH - thumbH);
                if (f < 0.0f) f = 0.0f;
                if (f > 1.0f) f = 1.0f;
                g_listFirstRow = rowForOffset(f * maxOffset);
            }

            const float drawThumbTop = thumbTopFor(rowY[g_listFirstRow]);
            const bool thumbActive = g_listScrollDragging || overThumb;
            renderer.AddFilledRoundedRect(barX, trackTop + trackH * 0.5f, barHalfW, trackH * 0.5f,
                                          barHalfW, 0.0f, 0.4f, 0.4f, 0.45f, 0.5f);
            renderer.AddFilledRoundedRect(barX, drawThumbTop + thumbH * 0.5f, barHalfW, thumbH * 0.5f,
                                          barHalfW, 0.0f,
                                          thumbActive ? 1.0f : 0.85f, thumbActive ? 0.85f : 0.8f,
                                          thumbActive ? 0.2f : 0.8f, 0.95f);
        }
        else
        {
            g_listScrollDragging = false;
        }

        // Rows shown this frame: from the first scrolled-to row down to the
        // last that fits whole in the view.
        const int firstShown = scrolling ? g_listFirstRow : 0;
        const float scrollOffset = rowY[firstShown];
        int endShown = totalLines;
        if (scrolling)
        {
            endShown = firstShown;
            while (endShown < totalLines && rowY[endShown] + rowStep[endShown] - scrollOffset <= viewH + 0.5f)
                ++endShown;
        }

        int hoveredRow = -1;
        if (haveCursor && !g_listScrollDragging
            && cursorX >= leftX - padding && cursorX <= leftX + widest + (scrolling ? 0.0f : padding)
            && cursorY >= rowsTopY)
        {
            // Walk the cumulative per-row offsets rather than dividing by one
            // flat pitch -- info rows are pitched tighter than hotkey rows
            // now, so a single division no longer lands on the right row.
            for (int i = firstShown; i < endShown; ++i)
            {
                const float rowTop = rowsTopY + rowY[i] - scrollOffset;
                if (cursorY >= rowTop && cursorY < rowTop + rowStep[i])
                {
                    // Only the element rows and the setting rows (rowCustom)
                    // can be clicked. The action rows (list, layout mode,
                    // overlay on/off, best-lap resets) must not fire from a
                    // stray click on a list you opened to read.
                    if (rowElementIndex[i] >= 0 || rowCustom[i] >= 0)
                        hoveredRow = i;
                    break;
                }
            }
        }

        for (int i = firstShown; i < endShown; ++i)
        {
            if (i == hoveredRow)
            {
                renderer.AddFilledRect(leftX + widest * 0.5f, y + textPx * 0.5f,
                                       widest * 0.5f + padding * 0.5f, rowStep[i] * 0.5f, 0.0f,
                                       1.0f, 1.0f, 1.0f, 0.16f);
            }
            // Group stripe at the panel's left edge, one segment per row so
            // it follows scrolling; contiguous because the segments use the
            // same centre/height as the hover band.
            const int grp = rowGroup[i];
            const float* gc = grp >= 0 ? kListGroupCol[grp] : nullptr;
            if (gc)
                renderer.AddFilledRect(leftX - padding * 0.6f, y + textPx * 0.5f, (std::max)(1.0f, 2.5f * listScale),
                                       rowStep[i] * 0.5f, 0.0f, gc[0], gc[1], gc[2], 0.9f);
            // Hidden elements are dimmed; info lines are dimmer still (and
            // smaller, since they are context, not something to press); the
            // action lines are always full brightness.
            const int elemIdx = rowElementIndex[i];
            float shade = 1.0f;
            float sizePx = textPx;
            if (rowIsInfo[i]) { shade = 0.62f; sizePx = infoPx; }
            else if (elemIdx >= 0 && !g_entries[elemIdx].visible) shade = 0.55f;
            if (rowIsInfo[i] && gc)
            {
                // Group heading: full text size in the group colour, drawn
                // twice a pixel apart for a bolder look.
                renderer.AddText(leftX, y, lines[i], textPx, gc[0], gc[1], gc[2], 1.0f);
                renderer.AddText(leftX + (std::max)(1.0f, textPx * 0.04f), y, lines[i], textPx, gc[0], gc[1], gc[2], 1.0f);
            }
            else if (rowIsInfo[i])
            {
                renderer.AddText(leftX, y, lines[i], sizePx, shade, shade, shade, 1.0f);

                if (i == coverGreyRow)
                {
                    // 0..100% white in 1% steps, live while dragging, written
                    // to the INI on release. The track shows the shade itself.
                    float& grey = g_coverBoxConfig.grey;
                    const float trackY = y + infoLineStep + carsSliderBarExtraPx * 0.5f;
                    const float trackLeft = leftX;
                    const float trackRight = leftX + widest;
                    const float trackHalfH = 3.0f * listScale;
                    const float knobR = 9.0f * listScale;
                    const float knobX = trackLeft + (trackRight - trackLeft) * grey;
                    const bool nearSlider = haveCursor
                        && cursorX >= trackLeft - knobR && cursorX <= trackRight + knobR
                        && cursorY >= trackY - knobR * 1.6f && cursorY <= trackY + knobR * 1.6f;
                    if (clickEdge && nearSlider)
                        g_coverGreyDragging = true;
                    if (g_coverGreyDragging && haveCursor)
                    {
                        float f = (cursorX - trackLeft) / (trackRight - trackLeft);
                        if (f < 0.0f) f = 0.0f;
                        if (f > 1.0f) f = 1.0f;
                        grey = floorf(f * 100.0f + 0.5f) / 100.0f;
                    }
                    const bool sliderActive = g_coverGreyDragging || nearSlider;
                    renderer.AddFilledRoundedRect(trackLeft + (trackRight - trackLeft) * 0.5f, trackY,
                                                  (trackRight - trackLeft) * 0.5f, trackHalfH, trackHalfH, 0.0f,
                                                  0.4f, 0.4f, 0.45f, 0.8f);
                    // Filled part in the chosen shade, so the value reads at a glance.
                    renderer.AddFilledRoundedRect(trackLeft + (knobX - trackLeft) * 0.5f, trackY,
                                                  (knobX - trackLeft) * 0.5f, trackHalfH, trackHalfH, 0.0f,
                                                  grey, grey, grey, 1.0f);
                    renderer.AddFilledCircle(knobX, trackY, knobR,
                                             sliderActive ? 1.0f : 0.85f, sliderActive ? 0.85f : 0.8f, 0.2f, 1.0f);
                }

                if (i == beepDropLabelRow)
                {
                    // 0..150 km/h in 5 km/h steps; written to the INI on release.
                    BrakeCueConfig& bcc = g_brakeCueConfig;
                    const float kMin = BrakeCueConfig::kMinSpeedDropMin;
                    const float kMax = BrakeCueConfig::kMinSpeedDropMax;
                    const float trackY = y + infoLineStep + carsSliderBarExtraPx * 0.5f;
                    const float trackLeft = leftX;
                    const float trackRight = leftX + widest;
                    const float trackHalfH = 3.0f * listScale;
                    const float knobR = 9.0f * listScale;
                    float valueFrac = (bcc.minSpeedDropKmh - kMin) / (kMax - kMin);
                    if (valueFrac < 0.0f) valueFrac = 0.0f;
                    if (valueFrac > 1.0f) valueFrac = 1.0f;
                    const float knobX = trackLeft + (trackRight - trackLeft) * valueFrac;
                    const bool nearSlider = haveCursor
                        && cursorX >= trackLeft - knobR && cursorX <= trackRight + knobR
                        && cursorY >= trackY - knobR * 1.6f && cursorY <= trackY + knobR * 1.6f;
                    if (clickEdge && nearSlider)
                        g_beepDropDragging = true;
                    if (g_beepDropDragging && haveCursor)
                    {
                        float f = (cursorX - trackLeft) / (trackRight - trackLeft);
                        if (f < 0.0f) f = 0.0f;
                        if (f > 1.0f) f = 1.0f;
                        bcc.minSpeedDropKmh = floorf((kMin + f * (kMax - kMin)) / 5.0f + 0.5f) * 5.0f;
                    }
                    const bool sliderActive = g_beepDropDragging || nearSlider;
                    renderer.AddFilledRoundedRect(trackLeft + (trackRight - trackLeft) * 0.5f, trackY,
                                                  (trackRight - trackLeft) * 0.5f, trackHalfH, trackHalfH, 0.0f,
                                                  0.4f, 0.4f, 0.45f, 0.8f);
                    renderer.AddFilledRoundedRect(trackLeft + (knobX - trackLeft) * 0.5f, trackY,
                                                  (knobX - trackLeft) * 0.5f, trackHalfH, trackHalfH, 0.0f,
                                                  0.35f, 0.85f, 1.0f, 0.9f);
                    renderer.AddFilledCircle(knobX, trackY, knobR,
                                             sliderActive ? 1.0f : 0.85f, sliderActive ? 0.85f : 0.8f, 0.2f, 1.0f);
                }

                if (i == coverAlphaRow)
                {
                    // 0..100% opacity in 1% steps, live while dragging,
                    // written to the INI on release. The filled part shows
                    // the box's shade at the chosen opacity.
                    float& alpha = g_coverBoxConfig.a;
                    const float grey = g_coverBoxConfig.grey;
                    const float trackY = y + infoLineStep + carsSliderBarExtraPx * 0.5f;
                    const float trackLeft = leftX;
                    const float trackRight = leftX + widest;
                    const float trackHalfH = 3.0f * listScale;
                    const float knobR = 9.0f * listScale;
                    const float knobX = trackLeft + (trackRight - trackLeft) * alpha;
                    const bool nearSlider = haveCursor
                        && cursorX >= trackLeft - knobR && cursorX <= trackRight + knobR
                        && cursorY >= trackY - knobR * 1.6f && cursorY <= trackY + knobR * 1.6f;
                    if (clickEdge && nearSlider)
                        g_coverAlphaDragging = true;
                    if (g_coverAlphaDragging && haveCursor)
                    {
                        float f = (cursorX - trackLeft) / (trackRight - trackLeft);
                        if (f < 0.0f) f = 0.0f;
                        if (f > 1.0f) f = 1.0f;
                        alpha = floorf(f * 100.0f + 0.5f) / 100.0f;
                    }
                    const bool sliderActive = g_coverAlphaDragging || nearSlider;
                    renderer.AddFilledRoundedRect(trackLeft + (trackRight - trackLeft) * 0.5f, trackY,
                                                  (trackRight - trackLeft) * 0.5f, trackHalfH, trackHalfH, 0.0f,
                                                  0.4f, 0.4f, 0.45f, 0.8f);
                    renderer.AddFilledRoundedRect(trackLeft + (knobX - trackLeft) * 0.5f, trackY,
                                                  (knobX - trackLeft) * 0.5f, trackHalfH, trackHalfH, 0.0f,
                                                  grey, grey, grey, alpha);
                    renderer.AddFilledCircle(knobX, trackY, knobR,
                                             sliderActive ? 1.0f : 0.85f, sliderActive ? 0.85f : 0.8f, 0.2f, 1.0f);
                }

                if (i == mapSectorsLabelRow)
                {
                    // 10..200 mini-sectors in steps of 5; live while dragging
                    // (the lap's colours start over at each new count),
                    // written to the INI on release.
                    TrackMapConfig& tmc = g_trackMapConfig;
                    const float kMin = static_cast<float>(TrackMapConfig::kMinDeltaSectors);
                    const float kMax = static_cast<float>(TrackMapConfig::kMaxDeltaSectors);
                    const float trackY = y + infoLineStep + carsSliderBarExtraPx * 0.5f;
                    const float trackLeft = leftX;
                    const float trackRight = leftX + widest;
                    const float trackHalfH = 3.0f * listScale;
                    const float knobR = 9.0f * listScale;
                    float valueFrac = (static_cast<float>(tmc.deltaSectorCount) - kMin) / (kMax - kMin);
                    if (valueFrac < 0.0f) valueFrac = 0.0f;
                    if (valueFrac > 1.0f) valueFrac = 1.0f;
                    const float knobX = trackLeft + (trackRight - trackLeft) * valueFrac;
                    const bool nearSlider = haveCursor
                        && cursorX >= trackLeft - knobR && cursorX <= trackRight + knobR
                        && cursorY >= trackY - knobR * 1.6f && cursorY <= trackY + knobR * 1.6f;
                    if (clickEdge && nearSlider)
                        g_mapSectorsDragging = true;
                    if (g_mapSectorsDragging && haveCursor)
                    {
                        float f = (cursorX - trackLeft) / (trackRight - trackLeft);
                        if (f < 0.0f) f = 0.0f;
                        if (f > 1.0f) f = 1.0f;
                        tmc.deltaSectorCount = static_cast<int>(floorf((kMin + f * (kMax - kMin)) / 5.0f + 0.5f)) * 5;
                    }
                    const bool sliderActive = g_mapSectorsDragging || nearSlider;
                    renderer.AddFilledRoundedRect(trackLeft + (trackRight - trackLeft) * 0.5f, trackY,
                                                  (trackRight - trackLeft) * 0.5f, trackHalfH, trackHalfH, 0.0f,
                                                  0.4f, 0.4f, 0.45f, 0.8f);
                    renderer.AddFilledRoundedRect(trackLeft + (knobX - trackLeft) * 0.5f, trackY,
                                                  (knobX - trackLeft) * 0.5f, trackHalfH, trackHalfH, 0.0f,
                                                  0.35f, 0.85f, 1.0f, 0.9f);
                    renderer.AddFilledCircle(knobX, trackY, knobR,
                                             sliderActive ? 1.0f : 0.85f, sliderActive ? 0.85f : 0.8f, 0.2f, 1.0f);
                }

                if (i == mapRotLabelRow)
                {
                    // -180..180 degrees in whole degrees, live while dragging,
                    // saved for the circuit on release.
                    const float kMin = -180.0f, kMax = 180.0f;
                    const float trackY = y + infoLineStep + carsSliderBarExtraPx * 0.5f;
                    const float trackLeft = leftX;
                    const float trackRight = leftX + widest;
                    const float trackHalfH = 3.0f * listScale;
                    const float knobR = 9.0f * listScale;
                    float valueFrac = (TrackMap::RotationDegrees() - kMin) / (kMax - kMin);
                    if (valueFrac < 0.0f) valueFrac = 0.0f;
                    if (valueFrac > 1.0f) valueFrac = 1.0f;
                    const float knobX = trackLeft + (trackRight - trackLeft) * valueFrac;
                    const bool nearSlider = haveCursor
                        && cursorX >= trackLeft - knobR && cursorX <= trackRight + knobR
                        && cursorY >= trackY - knobR * 1.6f && cursorY <= trackY + knobR * 1.6f;
                    if (clickEdge && nearSlider)
                        g_mapRotDragging = true;
                    if (g_mapRotDragging && haveCursor)
                    {
                        float f = (cursorX - trackLeft) / (trackRight - trackLeft);
                        if (f < 0.0f) f = 0.0f;
                        if (f > 1.0f) f = 1.0f;
                        TrackMap::SetRotationDegrees(floorf(kMin + f * (kMax - kMin) + 0.5f), false);
                    }
                    const bool sliderActive = g_mapRotDragging || nearSlider;
                    renderer.AddFilledRoundedRect(trackLeft + (trackRight - trackLeft) * 0.5f, trackY,
                                                  (trackRight - trackLeft) * 0.5f, trackHalfH, trackHalfH, 0.0f,
                                                  0.4f, 0.4f, 0.45f, 0.8f);
                    // Centre tick: no rotation.
                    renderer.AddFilledRect(trackLeft + (trackRight - trackLeft) * 0.5f, trackY,
                                           1.5f * listScale, trackHalfH * 2.5f, 0.0f, 1.0f, 1.0f, 1.0f, 0.6f);
                    renderer.AddFilledCircle(knobX, trackY, knobR,
                                             sliderActive ? 1.0f : 0.85f, sliderActive ? 0.85f : 0.8f, 0.2f, 1.0f);
                }

                if (i == carsSliderLabelRow)
                {
                    // Absolute-position slider (knob position directly
                    // encodes the value) -- same feel as ProximityHue's own
                    // sliders. Track spans the panel's own width so it lines
                    // up under the label rather than looking like an
                    // afterthought squeezed in at some arbitrary width.
                    const float trackY = y + infoLineStep + carsSliderBarExtraPx * 0.5f;
                    const float trackLeft = leftX;
                    const float trackRight = leftX + widest;
                    const float trackHalfH = 3.0f * listScale;
                    const float knobR = 9.0f * listScale;

                    float valueFrac = (g_relativeTimingConfig.visibleCars - RelativeTimingConfig::kMinVisibleCars)
                                     / (RelativeTimingConfig::kMaxVisibleCars - RelativeTimingConfig::kMinVisibleCars);
                    if (valueFrac < 0.0f) valueFrac = 0.0f;
                    if (valueFrac > 1.0f) valueFrac = 1.0f;
                    const float knobX = trackLeft + (trackRight - trackLeft) * valueFrac;

                    const bool nearSlider = haveCursor
                        && cursorX >= trackLeft - knobR && cursorX <= trackRight + knobR
                        && cursorY >= trackY - knobR * 1.6f && cursorY <= trackY + knobR * 1.6f;
                    if (clickEdge && nearSlider)
                        g_carsSliderDragging = true;
                    if (g_carsSliderDragging && haveCursor)
                    {
                        float f = (cursorX - trackLeft) / (trackRight - trackLeft);
                        if (f < 0.0f) f = 0.0f;
                        if (f > 1.0f) f = 1.0f;
                        const float newValue = floorf(RelativeTimingConfig::kMinVisibleCars
                            + f * (RelativeTimingConfig::kMaxVisibleCars - RelativeTimingConfig::kMinVisibleCars) + 0.5f);
                        if (newValue != g_relativeTimingConfig.visibleCars)
                        {
                            g_relativeTimingConfig.visibleCars = newValue;
                            Config::WriteFloat("RelativeTiming", "VisibleCars", newValue);
                        }
                    }

                    const bool sliderActive = g_carsSliderDragging || nearSlider;
                    renderer.AddFilledRoundedRect(trackLeft + (trackRight - trackLeft) * 0.5f, trackY,
                                                  (trackRight - trackLeft) * 0.5f, trackHalfH, trackHalfH, 0.0f,
                                                  0.4f, 0.4f, 0.45f, 0.8f);
                    renderer.AddFilledRoundedRect(trackLeft + (knobX - trackLeft) * 0.5f, trackY,
                                                  (knobX - trackLeft) * 0.5f, trackHalfH, trackHalfH, 0.0f,
                                                  0.35f, 0.85f, 1.0f, 0.9f);
                    renderer.AddFilledCircle(knobX, trackY, knobR,
                                             sliderActive ? 1.0f : 0.85f, sliderActive ? 0.85f : 0.8f, 0.2f, 1.0f);
                }
            }
            else
            {
                // Two fixed columns -- the key text left-aligned in its own
                // column, the label starting at the same x on every row --
                // rather than one string per row, whose label x drifted with
                // however wide that row's own key name happened to be.
                // Group rows: key text and icon in the group colour, times the
                // same on/hidden shade as the label, so dim still means hidden.
                if (gc)
                {
                    renderer.AddText(leftX, y, keyPart[i], sizePx, gc[0] * shade, gc[1] * shade, gc[2] * shade, 1.0f);
                    DrawListIcon(renderer, rowKind[i], leftX + iconColX + iconColW * 0.4f, y + textPx * 0.5f, textPx * 0.4f,
                                 gc[0] * shade, gc[1] * shade, gc[2] * shade, 1.0f);
                }
                else
                    renderer.AddText(leftX, y, keyPart[i], sizePx, shade, shade, shade, 1.0f);
                renderer.AddText(leftX + labelColumnX, y, labelPart[i], sizePx, shade, shade, shade, 1.0f);
            }
            y += rowStep[i];
        }

        // Screen map: while an entry row is hovered, a miniature of the
        // screen in a corner of the list (the one away from the cursor) with
        // that row's panel box filled in its group colour and every other
        // box Layout knows as a faint outline. Layout remembers boxes it has
        // seen this session, so a panel that is hidden now still shows where
        // it was (dimmer); one never seen says so.
        if (hoveredRow >= 0 && rowKind[hoveredRow] >= 0 && rowGroup[hoveredRow] >= 0 && screenWidth > 0)
        {
            const float* gc = kListGroupCol[rowGroup[hoveredRow]];
            const float mapW = (widest + padding * 2.0f) * 0.22f;
            const float mapH = mapW * static_cast<float>(screenHeight) / screenWidth;
            const float mapR = leftX + widest;
            const bool cursorHigh = cursorY < rowsTopY + shownRowsH * 0.5f;
            const float mapT = cursorHigh ? topY + blockH - mapH : rowsTopY;
            const float mcx = mapR - mapW * 0.5f, mcy = mapT + mapH * 0.5f;
            const float s = mapW / screenWidth;
            const float thin = (std::max)(1.0f, 1.5f * listScale);
            renderer.AddFilledRect(mcx, mcy, mapW * 0.5f, mapH * 0.5f, 0.0f, 0.07f, 0.07f, 0.09f, 0.97f);
            renderer.AddRectOutline(mcx, mcy, mapW * 0.5f, mapH * 0.5f, thin, 0.6f, 0.6f, 0.65f, 0.9f);
            bool prefix = false;
            const char* want = ListKindBox(rowKind[hoveredRow], prefix);
            const size_t wantLen = want ? strlen(want) : 0;
            bool found = false, foundSeen = false;
            for (int pass = 0; pass < 2; ++pass)   // others first, so the highlight is on top
                for (int k = 0; k < Layout::RegisteredCount(); ++k)
                {
                    const char* nm = nullptr; float bx, by, bhw, bhh; bool seen;
                    if (!Layout::GetRegistered(k, &nm, &bx, &by, &bhw, &bhh, &seen) || !nm) continue;
                    const bool hit = want && (prefix ? strncmp(nm, want, wantLen) == 0 : strcmp(nm, want) == 0);
                    const float x = mapR - mapW + bx * s, yy = mapT + by * s;
                    const float hw = (std::max)(1.0f, bhw * s), hh = (std::max)(1.0f, bhh * s);
                    if (pass == 0 && !hit)
                        renderer.AddRectOutline(x, yy, hw, hh, 1.0f, 0.7f, 0.7f, 0.75f, seen ? 0.35f : 0.15f);
                    else if (pass == 1 && hit)
                    {
                        found = true;
                        foundSeen = foundSeen || seen;
                        renderer.AddFilledRect(x, yy, hw, hh, 0.0f, gc[0], gc[1], gc[2], seen ? 0.55f : 0.25f);
                        renderer.AddRectOutline(x, yy, hw, hh, thin, gc[0], gc[1], gc[2], seen ? 1.0f : 0.6f);
                    }
                }
            if (!found || !foundSeen)
                renderer.AddText(mcx, mapT + mapH - infoPx * 1.15f, found ? "last position (hidden)" : "not on screen",
                                 infoPx * 0.8f, 0.85f, 0.85f, 0.85f, 1.0f, Renderer::HAlign::Center);
        }

        if (clickEdge && hoveredRow >= 0 && rowCustom[hoveredRow] >= 0)
        {
            switch (rowCustom[hoveredRow])
            {
            case 8:
                g_gearDisplayConfig.showAbs = !g_gearDisplayConfig.showAbs;
                Config::WriteBool("GearDisplay", "ShowAbs", g_gearDisplayConfig.showAbs);
                break;
            case 9:
                g_gearDisplayConfig.showTc = !g_gearDisplayConfig.showTc;
                Config::WriteBool("GearDisplay", "ShowTc", g_gearDisplayConfig.showTc);
                break;
            case 14:
                TrackMap::ToggleMirror();
                break;
            case 15:
                TrackMap::ToggleRerecord();
                break;
            case 16:
                if (g_coverBoxConfig.count < CoverBoxConfig::kMaxBoxes) ++g_coverBoxConfig.count;
                Config::WriteFloat("CoverBox", "Count", static_cast<float>(g_coverBoxConfig.count));
                break;
            case 90:
                if (g_coverBoxConfig.count > 0) --g_coverBoxConfig.count;
                Config::WriteFloat("CoverBox", "Count", static_cast<float>(g_coverBoxConfig.count));
                break;
            case 13:
                g_trackMapConfig.deltaColourMode = (g_trackMapConfig.deltaColourMode + 1) % 4;
                Config::WriteFloat("TrackMap", "DeltaColourMode", static_cast<float>(g_trackMapConfig.deltaColourMode));
                break;
            case 17:
                g_textFontConfig.font = (g_textFontConfig.font + 1) % Renderer::kFontCount;
                Config::WriteString("Text", "Font", Renderer::kFontNames[g_textFontConfig.font]);
                renderer.SetFont(g_textFontConfig.font, g_textFontConfig.weight);
                break;
            case 18:
                g_textFontConfig.weight = (g_textFontConfig.weight + 1) % Renderer::kWeightCount;
                Config::WriteString("Text", "FontWeight", Renderer::kWeightNames[g_textFontConfig.weight]);
                renderer.SetFont(g_textFontConfig.font, g_textFontConfig.weight);
                break;
            case 43:
                g_shortcutConfig.mozaKsWheel = !g_shortcutConfig.mozaKsWheel;
                Config::WriteBool("Shortcuts", "MozaKsWheel", g_shortcutConfig.mozaKsWheel);
                g_activeSlot = 0;
                g_asgStage.store(kMenuClosed);
                strcpy_s(g_toastText, g_shortcutConfig.mozaKsWheel ? "Moza KS controls on -- only for the Moza KS wheel"
                                                                  : "Moza KS controls off");
                ShowPopup(Popup::Toast, 3.0);
                break;
            case 40:
                g_dllCostConfig.showBoxStats = !g_dllCostConfig.showBoxStats;
                Config::WriteBool("DllCost", "ShowBoxStats", g_dllCostConfig.showBoxStats);
                break;
            case 19: case 20: case 21: case 22: case 23: case 24: case 25: case 27: case 28: case 29:
            case 30: case 31: case 32: case 33: case 34: case 35: case 36: case 37: case 41: case 42: case 44: case 45: case 46:
                ToggleListEntry(1000 + rowCustom[hoveredRow]);
                break;
            case 26:
                ToggleListEntry(kResetTowerCode);
                strcpy_s(g_toastText, "Timing tower reset");
                ShowPopup(Popup::Toast, 1.5);
                break;
            case 47:
                ToggleListEntry(kLayoutsCode);
                break;
            }
            QueryPerformanceCounter(&g_listTime);
        }
        else if (clickEdge && hoveredRow >= 0)
        {
            // No message: the row itself shows on / off.
            ToggleListEntry(rowElementIndex[hoveredRow]);
            // Unlike a hotkey, clicking does NOT close the list: the whole
            // point is turning several things on and off in a row. The idle
            // timer is restarted instead, so it stays up while being used.
            QueryPerformanceCounter(&g_listTime);
        }
    }

    // --- Stick chat list: the quick-chat messages, the picked one
    // highlighted, at the message position. "Sent" shows briefly after.
    {
        const ULONGLONG nowMs = GetTickCount64();
        const ULONGLONG opened = g_chatMs.load();
        const ULONGLONG sent = g_chatSentMs.load();
        const bool open = opened && nowMs - opened <= kChatHoldMs;
        const bool flash = sent && nowMs - sent < 1200;
        // Layout mode shows it too, so it can be dragged and resized.
        const bool preview = Layout::Active() && !open && !flash;
        if ((open || flash || preview) && cfg.enabled && cfg.showOverlay)
        {
            renderer.BeginTopLayer();
            ShortcutConfig& csc = g_shortcutConfig;
            const float ms = uiScale * csc.chatScale;
            const float px = 38.0f * ms, pad = 16.0f * ms, step = px * 1.25f;
            const float cx = screenWidth * csc.chatCenterXFraction;
            const float cy = screenHeight * csc.chatCenterYFraction;
            ChatEntry list[12];
            int cnt;
            AcquireSRWLockShared(&g_chatLock);
            memcpy(list, g_chat, sizeof(list));
            cnt = g_chatCount;
            ReleaseSRWLockShared(&g_chatLock);
            const bool bg = renderer.TextBackgroundEnabled();
            renderer.SetTextBackground(false);
            // Registered at its biggest size (user, 2026-12-01): the full message
            // list (or the longest one-line prompt), in every state. Smaller
            // states draw anchored to the top edge of that box.
            float listW = 0.0f;
            for (int i = 0; i < cnt; ++i) listW = (std::max)(listW, renderer.MeasureText(list[i].text, px));
            const float boxHw = (std::max)(renderer.MeasureText("Quick chat: no messages found", px) * 0.5f + pad,
                                           cnt > 0 ? listW * 0.5f + pad * 2.0f : 0.0f);
            const float boxHh = (std::max)(px * 0.5f + pad, step * cnt * 0.5f + pad);
            const float boxTop = cy - boxHh;
            const float lineCy = boxTop + px * 0.5f + pad;   // one-line states
            if (flash && !open)
            {
                const char* t = "Sent";
                const float hw = renderer.MeasureText(t, px) * 0.5f + pad;
                renderer.AddFilledRoundedRect(cx, lineCy, hw, px * 0.5f + pad, 10.0f * ms, 0.0f, 0.08f, 0.08f, 0.08f, 0.6f);
                renderer.AddText(cx, lineCy - px * 0.5f, t, px, 0.45f, 0.95f, 0.5f, 1.0f, Renderer::HAlign::Center);
            }
            else if (cnt == 0)
            {
                const char* t = open ? "Quick chat: no messages found" : "Quick chat";
                const float hw = renderer.MeasureText(t, px) * 0.5f + pad;
                renderer.AddFilledRoundedRect(cx, lineCy, hw, px * 0.5f + pad, 10.0f * ms, 0.0f, 0.08f, 0.08f, 0.08f, 0.6f);
                renderer.AddText(cx, lineCy - px * 0.5f, t, px, open ? 1.0f : 0.45f, open ? 0.7f : 0.95f, open ? 0.4f : 0.5f, 1.0f,
                                 Renderer::HAlign::Center);
            }
            else
            {
                const int sel = open ? ((g_chatSel.load() % cnt) + cnt) % cnt : -1;
                const float hw = listW * 0.5f + pad * 2.0f, hh = step * cnt * 0.5f + pad;
                renderer.AddFilledRoundedRect(cx, cy, hw, hh, 10.0f * ms, 0.0f, 0.08f, 0.08f, 0.08f, 0.7f);
                const float top = cy - step * cnt * 0.5f;
                if (sel >= 0) renderer.AddFilledRoundedRect(cx, top + step * (sel + 0.5f), hw - pad * 0.5f, step * 0.5f, 6.0f * ms, 0.0f,
                                              0.25f, 0.55f, 0.95f, 0.55f);
                for (int i = 0; i < cnt; ++i)
                {
                    const float g = i == sel ? 1.0f : 0.75f;
                    renderer.AddText(cx, top + step * i + (step - px) * 0.5f, list[i].text, px, g, g, g, 1.0f,
                                     Renderer::HAlign::Center);
                }
            }
            renderer.SetTextBackground(bg);
            Layout::Register("Quick chat", "Shortcuts", "ChatCenterXFraction", "ChatCenterYFraction",
                             &csc.chatCenterXFraction, &csc.chatCenterYFraction, cx, cy, boxHw, boxHh,
                             &csc.chatScale, "ChatScale");
        }
    }

    // --- Transient message (toggle confirmation, startup hint, INI warning)
    const float alpha = PopupAlpha();
    // In layout mode its place is registered (not drawn) even with no message
    // showing, so it can be dragged and resized.
    if (alpha > 0.0f || (Layout::Active() && cfg.enabled && cfg.showOverlay))
    {
        renderer.BeginTopLayer(); // review F148
        const float msgScale = uiScale * cfg.messageScale;
        const bool warn = (g_popup == Popup::Warning);
        const float fullPx = 44.0f * msgScale;
        const float textPx = warn ? 38.0f * msgScale : fullPx;
        const float padding = 20.0f * msgScale;
        const float centerX = screenWidth * cfg.messageCenterXFraction;
        const float centerY = screenHeight * cfg.messageCenterYFraction;
        // Registered at its biggest size (user, 2026-12-01): a fixed 40-character
        // template width and three lines of the smaller text. A longer message is
        // drawn smaller, down to 70 %, then in up to three lines. The background
        // is always the whole width (2026-12-14), as tall as the lines need.
        const float kMinFit = 0.7f, kLinePitch = 1.15f;
        const float maxTextW = renderer.MeasureText("Layout mode ON -- enable the mouse cursor", fullPx);
        const float halfW = maxTextW * 0.5f + padding;
        const float regHalfH = fullPx * kMinFit * (1.0f + (kMessageLines - 1) * kLinePitch) * 0.5f + padding;

        Layout::Register("Messages", "Shortcuts", "MessageCenterXFraction", "MessageCenterYFraction",
                         &g_shortcutConfig.messageCenterXFraction, &g_shortcutConfig.messageCenterYFraction,
                         centerX, centerY, halfW, regHalfH,
                         &g_shortcutConfig.messageScale, "MessageScale");

        if (alpha > 0.0f)
        {
            char lines[kMessageLines][sizeof(g_toastText)];
            const float textW = renderer.MeasureText(g_toastText, textPx);
            const float fit = textW > maxTextW ? maxTextW / textW : 1.0f;
            float px = textPx * fit;
            int lineCount = 0;
            if (fit < kMinFit)
                for (float f = kMinFit; f > fit && lineCount == 0; f *= 0.92f)
                {
                    lineCount = WrapMessage(renderer, g_toastText, maxTextW, textPx * f, lines);
                    if (lineCount) px = textPx * f;
                }
            if (lineCount == 0) { strcpy_s(lines[0], g_toastText); lineCount = 1; }
            const float halfH = px * (1.0f + (lineCount - 1) * kLinePitch) * 0.5f + (lineCount == 1 ? (textPx - px) * 0.5f : 0.0f) + padding;
            renderer.AddFilledRoundedRect(centerX, centerY, halfW, halfH, 10.0f * msgScale, 0.0f,
                                          warn ? 0.35f : 0.08f, warn ? 0.06f : 0.08f, warn ? 0.06f : 0.08f, 0.6f * alpha);
            for (int i = 0; i < lineCount; ++i)
                renderer.AddText(centerX, centerY + px * ((i - (lineCount - 1) * 0.5f) * kLinePitch - 0.5f), lines[i], px,
                                 1.0f, warn ? 0.7f : 1.0f, warn ? 0.4f : 1.0f, alpha, Renderer::HAlign::Center);
        }
    }

    // --- Knob box: what the rotaries change and its value (in Moza KS mode
    // the five wheel controls, each with its function and value).
    // elemView: how visible the show/hide list is (1 = full, then fades).
    float elemView = 0.0f;
    if (g_elemSelTime.QuadPart != 0)
    {
        const float since = static_cast<float>(SecondsSince(g_elemSelTime));
        const float hold = 10.0f; // stays up 10 s after the last use, then fades
        elemView = since < hold ? 1.0f : (since < hold + 0.4f ? 1.0f - (since - hold) / 0.4f : 0.0f);
    }
    // Moza KS mode: the stick's menus (on/off list, and the function list of
    // each control) are 10-line lists in ONE box at the "left" place
    // (DrawScrollList: fixed width, numbered; user, 2026-12-14).
    // Not with the overlay switched off or shortcuts disabled (review F207).
    // Always on screen only when knob wheel buttons are set; otherwise for a
    // few seconds after a knob key is used (user, 2026-12-01). Not
    // kept up while the shortcut list is open: it would cover its bottom rows.
    const ShortcutConfig wheel = WheelConfig();
    const bool ksMode = wheel.mozaKsWheel;
    const bool assigning = AssignOpen();
    const bool knobButtonsSet = ksMode || cfg.leftKnobPrevButton > 0 || cfg.leftKnobNextButton > 0
                             || cfg.rightKnobPrevButton > 0 || cfg.rightKnobNextButton > 0
                             || cfg.centreKnobPrevButton > 0 || cfg.centreKnobNextButton > 0;
    const bool knobRecentlyUsed = (g_knobUseTime.QuadPart != 0 && SecondsSince(g_knobUseTime) <= 5.0)
                               || (g_elemSelTime.QuadPart != 0 && SecondsSince(g_elemSelTime) <= 10.5);
    if (cfg.enabled && cfg.showOverlay && (cfg.showKnobBox || assigning) && g_inRealtime.load(std::memory_order_relaxed)
        && ((knobButtonsSet && !g_listOpen) || knobRecentlyUsed || assigning || Layout::Active()))
    {
        renderer.BeginTopLayer(); // review F148
        const float s = uiScale * cfg.knobBoxScale;
        const float textPx = 40.0f * s;
        const float listPx = 34.0f * s;
        const float padding = 16.0f * s;
        const float colGap = 48.0f * s;

        float nb = 0.0f;
        if (g_knobSelTime.QuadPart != 0)
        {
            LARGE_INTEGER now, freq;
            QueryPerformanceCounter(&now);
            QueryPerformanceFrequency(&freq);
            const float since = static_cast<float>(now.QuadPart - g_knobSelTime.QuadPart) / static_cast<float>(freq.QuadPart);
            const float hold = (std::max)(cfg.knobNeighbourSeconds, 0.0f);
            nb = since < hold ? 1.0f : (since < hold + 0.4f ? 1.0f - (since - hold) / 0.4f : 0.0f);
        }

        const bool noWheel = !AnyWheelButtonBound(wheel);
        if (!ksMode)
        {
        char value[64], leftText[128], rightText[128];
        // Fixed width, so the box never changes size with the text: "L" at
        // the far left with the left setting after it, a divider in the
        // middle, the right setting after it and "R" at the far right. Text
        // that does not fit is shortened ("..").
        const float halfTextW = renderer.MeasureText("0000000000000000000000000000000000", textPx);   // 34 characters
        const float markW = renderer.MeasureText("L", textPx);
        const float markGap = textPx * 0.6f;
        KnobValue(g_knobSel[0], value, sizeof(value));
        sprintf_s(leftText, "%s: %s", kKnobSettingName[g_knobSel[0]], value);
        const float boxIconW = textPx * 1.4f;   // icon before each side's text
        FitText(renderer, leftText, sizeof(leftText), halfTextW - boxIconW, textPx);
        KnobValue(g_knobSel[1], value, sizeof(value));
        sprintf_s(rightText, "%s: %s", kKnobSettingName[g_knobSel[1]], value);
        FitText(renderer, rightText, sizeof(rightText), halfTextW - boxIconW, textPx);
        const float centerX = screenWidth * cfg.knobBoxCenterXFraction;
        const float centerY = screenHeight * cfg.knobBoxCenterYFraction;
        const float halfW = colGap * 0.5f + halfTextW + markGap + markW + padding;
        const float halfH = textPx * 0.5f + padding;
        Layout::Register("Knob setting", "Shortcuts", "KnobBoxCenterXFraction", "KnobBoxCenterYFraction",
                         &g_shortcutConfig.knobBoxCenterXFraction, &g_shortcutConfig.knobBoxCenterYFraction,
                         centerX, centerY, halfW, halfH,
                         &g_shortcutConfig.knobBoxScale, "KnobBoxScale");
        renderer.AddFilledRoundedRect(centerX, centerY, halfW, halfH, 10.0f * s, 0.0f, 0.08f, 0.08f, 0.08f, 0.6f);
        renderer.AddFilledRect(centerX, centerY, 1.5f * s, textPx * 0.55f, 0.0f, 1.0f, 1.0f, 1.0f, 0.25f);
        float r, g, b;
        const float y = centerY - textPx * 0.5f;
        renderer.AddText(centerX - halfW + padding, y, "L", textPx, 0.6f, 0.6f, 0.6f, 1.0f, Renderer::HAlign::Left);
        renderer.AddText(centerX + halfW - padding, y, "R", textPx, 0.6f, 0.6f, 0.6f, 1.0f, Renderer::HAlign::Right);
        KnobGroupColour(g_knobSel[0], r, g, b);
        DrawKnobIcon(renderer, g_knobSel[0], centerX - colGap * 0.5f - halfTextW + textPx * 0.5f, centerY, textPx * 0.42f, r, g, b, 1.0f);
        renderer.AddText(centerX - colGap * 0.5f - halfTextW + boxIconW, y, leftText, textPx, r, g, b, 1.0f, Renderer::HAlign::Left);
        KnobGroupColour(g_knobSel[1], r, g, b);
        DrawKnobIcon(renderer, g_knobSel[1], centerX + colGap * 0.5f + textPx * 0.5f, centerY, textPx * 0.42f, r, g, b, 1.0f);
        renderer.AddText(centerX + colGap * 0.5f + boxIconW, y, rightText, textPx, r, g, b, 1.0f, Renderer::HAlign::Left);
        if (noWheel)
        {
            // Just above the box, on a small dark strip like the list captions.
            const float capPx = textPx * 0.6f;
            const float capW = renderer.MeasureText(kNoWheelHint, capPx);
            const float capY = centerY - halfH - capPx * 1.6f;
            renderer.AddFilledRoundedRect(centerX, capY + capPx * 0.5f, capW * 0.5f + padding, capPx * 0.5f + padding * 0.4f,
                                          6.0f * s, 0.0f, 0.08f, 0.08f, 0.08f, 0.6f);
            renderer.AddText(centerX, capY, kNoWheelHint, capPx, 0.85f, 0.85f, 0.85f, 1.0f, Renderer::HAlign::Center);
        }

        }
        else
        {
        // Fixed size, so the box never moves with the text: the two button
        // pairs on the first row, the three rotaries on the second. Each cell
        // has its letter and drawing (two buttons / rotary), the function's icon and
        // its value; text that does not fit is shortened (".."). The control
        // used last is lit for a moment.
        const float halfTextW = renderer.MeasureText("0000000000000000000000000000000000", textPx);   // 34 characters
        const float centerX = screenWidth * cfg.knobBoxCenterXFraction;
        const float halfW = colGap * 0.5f + halfTextW + textPx * 1.2f + padding;
        const float rowGap = textPx * 0.45f;
        const float rotPx = textPx * 0.8f;
        const float halfH = (textPx + rowGap + rotPx) * 0.5f + padding;
        // Kept on the screen: the second row (2026-12-12) made it taller than
        // the box people had placed at the bottom edge.
        const float centerY = (std::max)(halfH, (std::min)(screenHeight * cfg.knobBoxCenterYFraction, screenHeight - halfH));
        Layout::Register("Knob setting", "Shortcuts", "KnobBoxCenterXFraction", "KnobBoxCenterYFraction",
                         &g_shortcutConfig.knobBoxCenterXFraction, &g_shortcutConfig.knobBoxCenterYFraction,
                         centerX, centerY, halfW, halfH,
                         &g_shortcutConfig.knobBoxScale, "KnobBoxScale");
        renderer.AddFilledRoundedRect(centerX, centerY, halfW, halfH, 10.0f * s, 0.0f, 0.08f, 0.08f, 0.08f, 0.6f);
        const bool lit = knobRecentlyUsed && SecondsSince(g_knobUseTime) <= 2.0;
        const float inner = 2.0f * (halfW - padding);
        for (int c = 0; c < kCtlCount; ++c)
        {
            const bool rotary = c >= kCtlLeftRotary;
            const int cols = rotary ? 3 : 2, col = rotary ? c - kCtlLeftRotary : c;
            const float px = rotary ? rotPx : textPx;
            const float cellW = inner / cols;
            const float x0 = centerX - halfW + padding + cellW * col;
            const float cy = rotary ? centerY + halfH - padding - rotPx * 0.5f : centerY - halfH + padding + textPx * 0.5f;
            // Choosing a function lights that control instead.
            const bool choosing = assigning && g_asgStage.load() == kMenuFunctions;
            if (choosing ? c == kStickOrder[g_asgRow.load()] : lit && c == g_activeSlot)
                renderer.AddFilledRect(x0 + cellW * 0.5f, cy, cellW * 0.5f, px * 0.5f + rowGap * 0.4f, 0.0f, 1.0f, 1.0f, 1.0f, 0.14f);
            if (col > 0)
                renderer.AddFilledRect(x0, cy, 1.5f * s, px * 0.55f, 0.0f, 1.0f, 1.0f, 1.0f, 0.25f);
            const float markX = x0 + px * 0.55f;
            renderer.AddText(markX, cy - px * 0.5f, kCtlLetter[c], px, 0.8f, 0.8f, 0.8f, 1.0f, Renderer::HAlign::Center);
            const float iconHw = rotary ? px * 0.5f : px * 0.3f;   // drawn half-width
            DrawControlIcon(renderer, c, markX + px * 0.45f + iconHw, cy, rotary ? px * 0.5f : px * 0.62f, 0.8f, 0.8f, 0.8f, 1.0f);
            const int fn = g_ksFn[c];
            float r = 0.9f, g = 0.9f, b = 0.9f;
            float textX = markX + px * 0.45f + iconHw * 2.0f + px * 0.45f;
            if (fn == kFnNone) r = g = b = 0.5f;
            else
            {
                KnobGroupColour(fn, r, g, b);
                DrawKnobIcon(renderer, fn, textX + px * 0.5f, cy, px * 0.42f, r, g, b, 1.0f);
                textX += px * 1.4f;
            }
            char value[64], text[128];
            ControlValue(c, value, sizeof(value));
            const char* fnName = ShortFnName(fn);
            if (value[0]) sprintf_s(text, "%s: %s", fnName, value);
            else strcpy_s(text, fnName);
            // Too long: drawn a bit smaller first, then shortened.
            const float room = x0 + cellW - px * 0.3f - textX;
            const float fullW = renderer.MeasureText(text, px);
            const float tpx = fullW > room ? px * (std::max)(0.8f, room / fullW) : px;
            FitText(renderer, text, sizeof(text), room, tpx);
            renderer.AddText(textX, cy - tpx * 0.5f, text, tpx, r, g, b, 1.0f, Renderer::HAlign::Left);
        }
        }

        // The menu box, placed and sized from [Shortcuts] RotaryLeft* and
        // RotaryListScale (layout mode shows it, so it can be dragged). oneBox
        // is Moza KS mode; without it there is a second list on the right
        // (RotaryRight*).
        const float ls = uiScale * cfg.rotaryListScale;
        const float rlPx = 34.0f * ls;
        const float leftEdgeX = screenWidth * cfg.rotaryLeftXFraction, leftY = screenHeight * cfg.rotaryLeftYFraction;
        const float rightEdgeX = screenWidth * cfg.rotaryRightXFraction, rightY = screenHeight * cfg.rotaryRightYFraction;
        const bool arranging = Layout::Active();
        const bool oneBox = ksMode;
        float rect[4];
        auto regList = [&](bool leftSide) {
            ShortcutConfig& w = g_shortcutConfig;
            if (leftSide)
                Layout::Register(oneBox ? "Wheel menu" : "Rotary list (left)", "Shortcuts", "RotaryLeftXFraction", "RotaryLeftYFraction",
                                 &w.rotaryLeftXFraction, &w.rotaryLeftYFraction, rect[0], rect[1], rect[2], rect[3],
                                 &w.rotaryListScale, "RotaryListScale");
            else
                Layout::Register("Rotary list (right)", "Shortcuts", "RotaryRightXFraction", "RotaryRightYFraction",
                                 &w.rotaryRightXFraction, &w.rotaryRightYFraction, rect[0], rect[1], rect[2], rect[3],
                                 &w.rotaryListScale, "RotaryListScale");
        };
        // A line above each list naming the button that acts on it.
        char elemCaption[96], knobCaption[96];
        if (assigning && g_asgStage.load() == kMenuOnOff)
            strcpy_s(elemCaption, "Up / down: choose     Press: on / off     Left / right: other menus");
        else if (wheel.elementToggleButton > 0)
            sprintf_s(elemCaption, "Button %d or Enter switches on / off", wheel.elementToggleButton);
        else
            strcpy_s(elemCaption, "No on/off button set ([Shortcuts] ElementToggleButton)");
        {
            const int up = g_activeSlot == 0 ? cfg.leftSettingUpButton : cfg.rightSettingUpButton;
            const int dn = g_activeSlot == 0 ? cfg.leftSettingDownButton : cfg.rightSettingDownButton;
            if (up > 0 && dn > 0) sprintf_s(knobCaption, "Buttons %d / %d change the value", up, dn);
            else knobCaption[0] = '\0';
        }
        if (noWheel)
        {
            strcpy_s(elemCaption, kNoWheelHint);
            strcpy_s(knobCaption, kNoWheelHint);
        }
        const bool picking = assigning && g_asgStage.load() == kMenuFunctions;
        const bool onOffShown = elemView > 0.0f && !(oneBox && picking);
        // The right box shows either the on/off list or the right knob's list:
        // both use the size of the bigger one, so it never changes size when
        // they swap (user, 2026-12-01).
        float rightNameW = 0.0f;
        int rightRows = 0;
        if (onOffShown || picking || arranging || nb > 0.0f)   // only while a list is drawn
        {
            char nm[160];
            int n = 0;
            for (int i = 0; i < kListOrderCount; ++i)
            {
                const int idx = kListOrder[i];
                if (idx < 0) continue;
                ++n;
                if (idx == kCloseEntry) sprintf_s(nm, "%2d. %s", n, "<< ESC  (close chat / back to garage)");
                else sprintf_s(nm, "%2d. %s", n, ListEntryLabel(idx));
                rightNameW = (std::max)(rightNameW, renderer.MeasureText(nm, rlPx));
            }
            for (int i = 0; i < kKnobSettingCount; ++i)
            {
                sprintf_s(nm, "%2d. %s", i + 1, kKnobSettingName[i]);
                rightNameW = (std::max)(rightNameW, renderer.MeasureText(nm, rlPx) + rlPx * 1.4f);
            }
            rightRows = (std::max)((std::min)(n, ScrollWin::kRows), (std::min)(static_cast<int>(kKnobSettingCount), ScrollWin::kRows));
        }
        // The six wheel menus share one box (user, 2026-12-14): the on/off list,
        // then the function list of each control, with a strip of tiles on top.
        if (onOffShown || (arranging && !oneBox))
        {
            // Entries only (headings skipped), in list order.
            int flat[kListOrderCount];
            int count = 0, sel = 0;
            for (int i = 0; i < kListOrderCount; ++i)
                if (kListOrder[i] >= 0) { if (i == g_elemIndex) sel = count; flat[count++] = kListOrder[i]; }
            DrawScrollList(renderer, g_elemWin, count, sel, oneBox, oneBox ? leftEdgeX : rightEdgeX, oneBox ? leftY : rightY,
                           rlPx, ls, arranging ? 1.0f : elemView,
                           [&](int i, char* name, char* val, float& r, float& g, float& b)
                           {
                               const int idx = flat[i];
                               val[0] = '\0';
                               if (idx == kCloseEntry) { strcpy_s(name, 128, "<< ESC  (close chat / back to garage)"); r = g = b = 0.9f; return; }
                               if (idx == kResetTowerCode) { strcpy_s(name, 128, ListEntryLabel(idx)); strcpy_s(val, 64, "press to reset"); r = g = b = 0.9f; return; }
                               if (idx == kLayoutsCode) { strcpy_s(name, 128, ListEntryLabel(idx)); strcpy_s(val, 64, "press to open"); r = g = b = 0.9f; return; }
                               const bool on = ListEntryOn(idx);
                               strcpy_s(name, 128, ListEntryLabel(idx));
                               strcpy_s(val, 64, on ? "ON" : "OFF");
                               r = on ? 0.45f : 1.0f; g = on ? 1.0f : 0.45f; b = on ? 0.5f : 0.45f;
                           }, elemCaption, nullptr, rect, rightNameW, rightRows);
            if (!oneBox) regList(false);
        }
        if (oneBox && (picking || (arranging && !onOffShown)))
        {
            const int row = kStickOrder[g_asgRow.load()];
            g_knobWin.wrap = false;
            DrawScrollList(renderer, g_knobWin, kFnCount, picking ? g_asgFn.load() : FnRow(g_ksFn[row]), true, leftEdgeX, leftY,
                           rlPx, ls, 1.0f,
                           [&](int row, char* name, char* val, float& r, float& g, float& b)
                           {
                               const int i = RowFn(row);
                               r = g = b = 0.9f;
                               val[0] = '\0';
                               strcpy_s(name, 128, FnName(i));
                               if (i == kFnNone) return;
                               KnobGroupColour(i, r, g, b);
                               if (!KnobAvailable(i)) { r *= 0.45f; g *= 0.45f; b *= 0.45f; strcpy_s(val, 64, "(panel off)"); }
                               // Already on a control: picking it swaps the two.
                               for (int c = 0; c < kCtlCount; ++c)
                                   if (g_ksFn[c] == i) strcpy_s(val, 64, kCtlName[c]);
                           }, "Up / down: choose     Press: set     Left / right: other menus",
                           [](Renderer& rd, int i, float x, float y, float h, float r, float g, float b, float a)
                           { if (RowFn(i) != kFnNone) DrawKnobIcon(rd, RowFn(i), x, y, h, r, g, b, a); },
                           rect, rightNameW, rightRows);
        }
        if (oneBox && (picking || arranging || onOffShown))
        {
            // Above the list: on/off, then the five controls in the order they
            // sit on the wheel, each as a big letter and a drawing with its
            // function under it; the open menu is lit.
            {
                const float al = onOffShown && !arranging ? elemView : 1.0f;
                const int lit = onOffShown ? 0 : g_asgRow.load() + 1;
                const float hw = rect[2], listTop = rect[1] - rect[3], listBottom = rect[1] + rect[3];
                const float big = rlPx * 2.05f, fnPx = rlPx * 0.72f, pad = rlPx * 0.35f;
                const float tagPx = rlPx * 0.75f;   // "Moza KS wheel only" line on top
                const float hh = (big + fnPx + tagPx + pad * 4.0f) * 0.5f;
                const float sy = listTop - pad - hh;
                const float tileW = 2.0f * hw / (kCtlCount + 1);
                renderer.AddFilledRoundedRect(rect[0], sy, hw, hh, 10.0f * ls, 0.0f, 0.08f, 0.08f, 0.08f, 0.8f * al);
                renderer.AddText(rect[0], sy - hh + pad, "Moza KS wheel only", tagPx, 0.85f, 0.85f, 0.85f, al, Renderer::HAlign::Center);
                const float tileY = sy + (tagPx + pad) * 0.5f, tileHh = hh - (tagPx + pad) * 0.5f;
                for (int i = 0; i <= kCtlCount; ++i)
                {
                    const bool on = i == lit;
                    const float tx = rect[0] - hw + tileW * (i + 0.5f);
                    if (on)
                    {
                        renderer.AddFilledRect(tx, tileY, tileW * 0.5f, tileHh, 0.0f, 1.0f, 0.85f, 0.2f, 0.28f * al);
                        renderer.AddRectOutline(tx, tileY, tileW * 0.5f, tileHh, (std::max)(2.0f, 4.0f * ls), 1.0f, 0.85f, 0.2f, al);
                    }
                    const float v = on ? 1.0f : 0.6f;
                    if (i == 0)
                    {
                        // Two lines in place of the letter and drawing.
                        const float px = big * 0.48f, y = tileY - tileHh + pad;
                        renderer.AddText(tx, y, "ON", px, v, v, v, al, Renderer::HAlign::Center);
                        renderer.AddText(tx, y + px, "OFF", px, v, v, v, al, Renderer::HAlign::Center);
                        renderer.AddText(tx, sy + hh - pad - fnPx, "Boxes", fnPx, 0.9f, 0.9f, 0.9f, on ? al : 0.75f * al, Renderer::HAlign::Center);
                        continue;
                    }
                    const int c = kStickOrder[i - 1];
                    const bool pair = c <= kCtlRightPair;
                    const float ih = pair ? big * 0.56f : big * 0.48f;
                    const float ihw = pair ? ih * 0.46f : ih;
                    const float lw = renderer.MeasureText(kCtlLetter[c], big), gap = big * 0.22f;
                    const float left = tx - (lw + gap + ihw * 2.0f) * 0.5f;
                    const float iy = tileY - tileHh + pad + big * 0.5f;
                    renderer.AddText(left, iy - big * 0.5f, kCtlLetter[c], big, v, v, v, al, Renderer::HAlign::Left);
                    DrawControlIcon(renderer, c, left + lw + gap + ihw, iy, ih, v, v, v, al);
                    float r = 0.9f, g = 0.9f, b = 0.9f;
                    if (g_ksFn[c] != kFnNone) KnobGroupColour(g_ksFn[c], r, g, b);
                    char fnText[64];
                    strcpy_s(fnText, ShortFnName(g_ksFn[c]));
                    const float room = tileW - pad, fw = renderer.MeasureText(fnText, fnPx);
                    const float fpx = fw > room ? fnPx * (std::max)(0.75f, room / fw) : fnPx;
                    FitText(renderer, fnText, sizeof(fnText), room, fpx);
                    renderer.AddText(tx, sy + hh - pad - (fnPx + fpx) * 0.5f, fnText, fpx, r, g, b, on ? al : 0.75f * al,
                                     Renderer::HAlign::Center);
                }
                const float top = sy - hh, bottom = listBottom;
                rect[1] = (top + bottom) * 0.5f;
                rect[3] = (bottom - top) * 0.5f;
            }
            regList(true);
        }
        if (!ksMode && ((nb > 0.0f && elemView <= 0.0f) || arranging))
        {
            const bool leftKnob = arranging ? true : g_activeSlot == 0;
            g_knobWin.wrap = true;
            DrawScrollList(renderer, g_knobWin, kKnobSettingCount, g_knobSetting, leftKnob,
                           leftKnob ? leftEdgeX : rightEdgeX, leftKnob ? leftY : rightY, rlPx, ls, arranging ? 1.0f : nb,
                           [&](int i, char* name, char* val, float& r, float& g, float& b)
                           {
                               KnobGroupColour(i, r, g, b);
                               strcpy_s(name, 128, kKnobSettingName[i]);
                               if (!KnobAvailable(i))
                               {
                                   // Skipped by the knob: its panel is switched off.
                                   r *= 0.45f; g *= 0.45f; b *= 0.45f;
                                   strcpy_s(val, 64, "(panel off)");
                               }
                               else if (i == g_knobSetting) KnobValue(i, val, 64);
                               else val[0] = '\0';
                           }, knobCaption, DrawKnobIcon, rect, leftKnob ? 0.0f : rightNameW, leftKnob ? 0 : rightRows);
            regList(leftKnob);
        }
    }

    renderer.SetTextBackground(prevTextBg);
}
