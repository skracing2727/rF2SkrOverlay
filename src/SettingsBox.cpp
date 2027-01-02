// See SettingsBox.h. A new setting needs nothing here to appear; the tables
// below only say which box it belongs to when a section is shared (kSources),
// its limits (kLimits), named choices (kChoices), whether it is one of the
// main ones, and what is hidden (kUnused).
#include "SettingsBox.h"
#include "Config.h"
#include "Layout.h"
#include "Log.h"
#include "Renderer.h"
#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <string>
#include <vector>

namespace
{
    typedef Config::Setting Setting;

    // ------------------------------------------------ which settings a box has
    // Boxes whose settings share an INI section with another box, or that use
    // more than one section. "+A,B" = only keys containing A or B, "-A,B" = all
    // the others, "" = all. Any box not listed has its own section to itself.
    struct Source { const char* panel; const char* section; const char* keys; const char* title; };
    const Source kSources[] =
    {
        { "Gear / speed", "GearDisplay", "-TyreLockup,ShiftStats", "" },
        { "Gear / speed", "TrackAlerts", "", "Track warnings above it" },
        { "Tyre lockup", "GearDisplay", "+TyreLockup", "" },
        { "Shift stats", "GearDisplay", "+ShiftStats", "" },
        { "Delta bar", "LapDelta", "-Best,Drs", "" },
        { "Delta bar", "MiniSector", "", "Speed strip above it" },
        { "PB delta", "LapDelta", "+Best", "" },
        { "PB delta", "LapDelta", "-Best,Drs", "Shared with the delta bar" },
        { "DRS", "LapDelta", "+Drs", "" },
        { "DRS", "DrsCue", "", "Sound" },
        { "Standings", "RelativeTiming", "-GapBox", "" },
        { "Gap box", "RelativeTiming", "+GapBox", "" },
        { "Gap box", "RelativeTiming", "-GapBox", "Shared with the standings" },
        { "Fuel", "FuelTyrePanel", "+Fuel", "" },
        { "Fuel", "FuelTyrePanel_Fuel", "", "" },
        { "Fuel", "FuelTyrePanel", "-Fuel,Tyre,BrakeBias", "Shared: fuel, tyres, brake bias" },
        { "Tyres", "FuelTyrePanel", "+Tyre", "" },
        { "Tyres", "FuelTyrePanel_Tyres", "", "" },
        { "Tyres", "FuelTyrePanel", "-Fuel,Tyre,BrakeBias", "Shared: fuel, tyres, brake bias" },
        { "Brake bias", "FuelTyrePanel", "+BrakeBias", "" },
        { "Brake bias", "FuelTyrePanel_BrakeBias", "", "" },
        { "Brake bias", "FuelTyrePanel", "-Fuel,Tyre,BrakeBias", "Shared: fuel, tyres, brake bias" },
        { "Perf stats", "FrameLatency", "", "" },
        { "Perf stats", "Performance", "", "All boxes" },
        { "Shortcut list", "Shortcuts", "+ListPos,ListScale,ListTextSize", "" },
        { "Messages", "Shortcuts", "+Message,StartupHint,ResetConfirm", "" },
        { "Knob setting", "Shortcuts", "+KnobBox,KnobNeighbour", "" },
        { "Quick chat", "Shortcuts", "+Chat,EscapeHold", "" },
        { "Wheel menu", "Shortcuts", "+Rotary", "" },
        { "Rotary list (left)", "Shortcuts", "+Rotary", "" },
        { "Rotary list (right)", "Shortcuts", "+Rotary", "" },
        { "Layout banner", "Layout", "", "Layout mode" },
        { "Layout banner", "Text", "", "Plate behind text, all boxes" },
        { "Layout banner", "Performance", "", "All boxes" },
    };

    // Settings the INI still has but nothing reads any more.
    const char* const kUnused[] =
    {
        "PedalTrace.ThrottleActual", "PedalTrace.BrakeActual", "PedalTrace.Lockup", "PedalTrace.SpinR",
        "PedalTrace.SpinG", "PedalTrace.SpinB", "PedalTrace.Steering", "MiniSector.MatchDeltaBarWidth",
        "MiniSector.ScaleStep", "MiniSector.ScalePercentile", "MiniSector.ShowScaleLabels", "MiniSector.ScaleLabel",
        "MiniSector.UseTriColorScale", "MiniSector.TriMid", "MiniSector.NeutralColor", "MiniSector.MidFaster",
        "MiniSector.MidSlower", "MiniSector.NeutralDeadband", "GearDisplay.TyreLockupFadeSeconds",
        "GearDisplay.ShiftRpmFraction", "GearDisplay.ShiftColor", "GearDisplay.DividerColor",
        "GearDisplay.AbsTcFlashColor", "TrackAlerts.FlashWithinMeters", "TyreTemps.SpreadGood",
        "LapDelta.BestScale", "LapDelta.NumberGapPixels", "FuelTyrePanel.TyreLowVsRaceAlpha",
        "FuelTyrePanel.TyreCriticalVsRaceAlpha",
    };

    // Limits for the settings whose sensible range is not obvious from the
    // default -- above all those Load() clamps, which a live change bypasses.
    struct Limit { const char* id; float lo, hi; };
    const Limit kLimits[] =
    {
        { "PedalTrace.SpinAxle", 0, 2 }, { "PedalTrace.LineSmoothing", 0, 8 }, { "PedalTrace.WindowSeconds", 3, 20 },
        { "TyreTemps.ShowMeans", 0, 2 }, { "FfbGraph.BandsPerDecade", 0, 30 }, { "FfbGraph.WindowSeconds", 1, 30 },
        { "FfbGraph.MinPercent", 0.1f, 50 }, { "FfbGraph.MaxPercent", 60, 1000 }, { "CoverBox.Count", 0, 4 },
        { "TrackMap.DeltaColourMode", 0, 3 }, { "TrackMap.DeltaSectorCount", 10, 200 }, { "TrackMap.RotationDegrees", 0, 360 },
        { "RelativeTiming.PitTimeMode", 0, 1 }, { "RelativeTiming.TimeDecimals", 1, 3 }, { "RelativeTiming.VisibleCars", 3, 12 },
        { "FuelSave.FuelBoxMode", 0, 1 }, { "FuelSave.RequiredStops", 0, 9 }, { "FuelSave.RaceMinutes", 0, 1440 }, { "FuelSave.RaceLaps", 0, 999 }, { "FuelSave.StintMinutes", -1, 240 },
        { "FuelSave.ReserveLitres", 0, 10 }, { "BrakeCue.MinSpeedDropKmh", 0, 150 }, { "Performance.UpdateHz", 0.2f, 30 },
        { "FuelTyrePanel.TyreMinPercent", 0, 90 }, { "FuelTyrePanel.FuelMarginMinutes", 0, 10 },
        { "FuelTyrePanel.FuelMarginLaps", 0, 10 }, { "MiniSector.SegmentCount", 8, 256 }, { "Shortcuts.ListTextSize", 0, 2 },
        { "GForce.TrailSeconds", 0.5f, 10 }, { "GForce.MaxG", 0.5f, 8 }, { "TyreSave.TargetWearPercent", 5, 100 },
        { "TyreSave.TargetMinutes", 0, 600 }, { "TyreSave.View", 0, 1 }, { "TyreSave.RemainIn", 0, 1 }, { "BrakeCue.BeepFrequencyHz", 100, 4000 }, { "DrsCue.BeepFrequencyHz", 100, 4000 },
        { "BrakeCue.BeepDurationMs", 10, 2000 }, { "DrsCue.BeepDurationMs", 10, 2000 }, { "DrsCue.GapMs", 0, 1000 },
        { "Radar.SideBarTooCloseFlashHzMax", 1.5f, 20 }, { "Radar.SideBarTooCloseMetersMax", 0.5f, 20 },
        { "Radar.FootprintBufferMeters", 0, 3 },
        { "PitLimiter.OffsetYFraction", -1, 1 }, { "Benchmark.GpuBusyWarnPercent", 1, 100 },
        { "Layout.GridMinorPixels", 4, 400 }, { "LastLap.ShowSeconds", 1, 60 }, { "Shortcuts.EscapeHoldMs", 100, 3000 },
        { "Shortcuts.ResetConfirmSeconds", 1, 15 },
    };

    // Whole-number settings that are really a choice.
    struct Choice { const char* id; const char* names[5]; };
    const Choice kChoices[] =
    {
        { "PedalTrace.SpinAxle", { "All wheels", "Rear", "Front" } },
        { "TyreTemps.ShowMeans", { "Nothing", "Mean", "Max and min" } },
        { "TrackMap.DeltaColourMode", { "Off", "My PB", "My SB", "Fastest" } },
        { "RelativeTiming.PitTimeMode", { "Pit lane time", "Standing time" } },
        { "FuelSave.FuelBoxMode", { "Simple", "Advanced" } },
        { "TyreSave.View", { "By tyre", "By data" } },
        { "TyreSave.RemainIn", { "Laps", "Time" } },
        { "Shortcuts.ListTextSize", { "Small", "Medium", "Large" } },
    };

    // Only read when the game (or the track) loads.
    const char* const kNeedsRestart[] = { "BrakeCue.Beep", "DrsCue.Beep", "DrsCue.GapMs" };
    const char* const kNeedsTrackLoad[] = { "TrackMap.UseTrackAiw", "TrackMap.RotationDegrees" };

    std::string Id(const Setting& s) { return s.section + "." + s.key; }
    bool Has(const std::string& s, const char* part) { return s.find(part) != std::string::npos; }
    bool EndsWith(const std::string& s, const char* tail)
    {
        const size_t n = strlen(tail);
        return s.size() >= n && s.compare(s.size() - n, n, tail) == 0;
    }
    template <size_t N> bool StartsWithAny(const std::string& id, const char* const (&list)[N])
    {
        for (const char* p : list)
            if (id.compare(0, strlen(p), p) == 0) return true;
        return false;
    }

    bool KeyWanted(const std::string& key, const char* keys)
    {
        if (!keys[0]) return true;
        const bool only = keys[0] == '+';
        const std::string list = keys + 1;
        size_t at = 0;
        while (at <= list.size())
        {
            size_t end = list.find(',', at);
            if (end == std::string::npos) end = list.size();
            if (Has(key, list.substr(at, end - at).c_str())) return only;
            at = end + 1;
        }
        return !only;
    }

    const char* const* ChoiceNames(const std::string& id)
    {
        for (const Choice& c : kChoices) if (id == c.id) return c.names;
        return nullptr;
    }

    // "TextHeightPixels" -> "Text height (px)".
    std::string Pretty(std::string key)
    {
        if (key == "Enabled") return "Switched on";
        if (key == "RequiredStops") return "Planned stops (0 = auto)";
        if (EndsWith(key, "Enabled")) key.resize(key.size() - 7);
        static const struct { const char* from; const char* to; } kPos[] =
        {
            { "PosXFraction", "PosAcross" }, { "PosYFraction", "PosDown" },
            { "CenterXFraction", "PosAcross" }, { "CenterYFraction", "PosDown" },
            { "BarXFraction", "PosAcross" }, { "BarYFraction", "PosDown" },
            { "LeftXFraction", "LeftPosAcross" }, { "LeftYFraction", "LeftPosDown" },
            { "RightXFraction", "RightPosAcross" }, { "RightYFraction", "RightPosDown" },
        };
        for (const auto& p : kPos)
            if (EndsWith(key, p.from)) { key.resize(key.size() - strlen(p.from)); key += p.to; break; }
        static const struct { const char* tail; const char* unit; } kUnits[] =
        {
            { "Pixels", " (px)" }, { "MetersPerSec", " (m/s)" }, { "Seconds", " (s)" }, { "Meters", " (m)" }, { "Kmh", " (km/h)" },
            { "Percent", " (%)" }, { "Minutes", " (min)" }, { "Litres", " (l)" }, { "Degrees", " (deg)" }, { "Ms", " (ms)" },
            { "Mps", " (m/s)" }, { "Fraction", "" },
        };
        const char* unit = "";
        for (const auto& u : kUnits)
            if (key.size() > strlen(u.tail) && EndsWith(key, u.tail)) { key.resize(key.size() - strlen(u.tail)); unit = u.unit; break; }

        std::string out;
        size_t i = 0;
        while (i < key.size())
        {
            size_t j = i + 1;
            while (j < key.size() && !(key[j] >= 'A' && key[j] <= 'Z')) ++j;
            std::string w = key.substr(i, j - i);
            i = j;
            static const struct { const char* from; const char* to; } kWords[] =
            {
                { "Abs", "ABS" }, { "Tc", "TC" }, { "Fps", "FPS" }, { "Cpu", "CPU" }, { "Gpu", "GPU" }, { "Ram", "RAM" }, { "Vram", "VRAM" },
                { "Rpm", "RPM" }, { "Drs", "DRS" }, { "Dll", "DLL" }, { "Hz", "Hz" }, { "Pc", "PC" }, { "Best", "PB" }, { "Aiw", "AIW" },
                { "G", "G" }, { "Color", "colour" }, { "Center", "centre" }, { "Pos", "position" }, { "Bg", "background" },
                { "Ref", "reference" }, { "Alpha", "opacity" }, { "Scale", "size" }, { "A", "opacity" }, { "C", "(C)" },
            };
            bool fixed = false;
            for (const auto& k : kWords) if (w == k.from) { w = k.to; fixed = true; break; }
            if (!fixed) w[0] = static_cast<char>(tolower(static_cast<unsigned char>(w[0])));
            if (!out.empty()) out += ' ';
            out += w;
        }
        if (!out.empty()) out[0] = static_cast<char>(toupper(static_cast<unsigned char>(out[0])));
        return out + unit;
    }

    void Range(const Setting& s, float& lo, float& hi)
    {
        const std::string id = Id(s);
        for (const Limit& l : kLimits) if (id == l.id) { lo = l.lo; hi = l.hi; return; }
        if (s.hasRange) { lo = s.lo; hi = s.hi; return; }
        const std::string& k = s.key;
        if (s.type == Setting::Int) { lo = 0; hi = EndsWith(k, "Button") ? 128.0f : (std::max)(10.0f, s.def * 3.0f); return; }
        if (EndsWith(k, "Scale") && !EndsWith(k, "FullScale")) { lo = 0.5f; hi = 2.5f; return; }
        if (EndsWith(k, "Fraction") || Has(k, "Alpha") || EndsWith(k, "Throttle") || Has(k, "Strength") || EndsWith(k, "BackgroundA")
            || EndsWith(k, "Share") || EndsWith(k, "Grey") || EndsWith(k, "Wetness") || k == "NearMargin")
        {
            // A width or height of nothing is not wanted.
            lo = Has(k, "Width") || Has(k, "Height") ? 0.02f : 0.0f; hi = 1.0f; return;
        }
        hi = s.def > 0.0f ? s.def * 3.0f : 10.0f;
        if (s.def > 0.0f && s.def <= 1.0f && Has(k, "Threshold")) hi = 1.0f;
        // Zero only where zero is a size of nothing rather than a division.
        static const char* const kZero[] = { "Padding", "Gap", "Radius", "Deadzone", "Deadband", "Threshold", "Margin", "Offset", "Thickness" };
        lo = (std::max)(0.0f, s.def * 0.1f);
        for (const char* z : kZero) if (Has(k, z)) lo = 0.0f;
    }

    // ------------------------------------------------------------- rows
    struct Row
    {
        enum Kind { Header, Switch, Number, Colour, Action } kind = Header;
        int action = -1;             // Action rows: what the callback is given
        std::string label;
        const Setting* s[4] = {};
        bool main = false;
        float lo = 0, hi = 1, step = 0.01f;
        int decimals = 2;
        const char* const* names = nullptr;
    };

    // The ones shown first: what is in the box, its text and size, and the few
    // numbers people actually change.
    bool IsMain(const Setting& s)
    {
        const std::string& k = s.key;
        if (Has(k, "Log") || Has(k, "Debug") || Has(k, "Align") || Has(k, "Flip") || Has(k, "Swap")) return false;
        if (k == "Enabled" || EndsWith(k, "Fraction")) return false;
        if (s.type == Setting::Bool) return true;
        if (ChoiceNames(Id(s))) return true;
        static const char* const kMain[] = { "TextHeight", "TextSize", "VisibleCars", "TimeDecimals", "WindowSeconds", "LineThickness",
                                             "LineSmoothing", "FillAlpha", "BackgroundAlpha", "Range", "MaxG", "SizePixels",
                                             "StintMinutes", "Target", "RequiredStops", "RaceMinutes", "RaceLaps", "TrailSeconds", "UpdateHz" };
        for (const char* m : kMain) if (Has(k, m)) return true;
        return EndsWith(k, "Scale") && !EndsWith(k, "FullScale") && !Has(k, "HeightScale");
    }

    std::vector<Row> g_rows;

    void MakeNumber(Row& r)
    {
        const Setting& s = *r.s[0];
        Range(s, r.lo, r.hi);
        if (s.type == Setting::Int || s.key == "VisibleCars") { r.step = 1.0f; r.decimals = 0; return; }
        const float mag = (std::max)(fabsf(s.def), (r.hi - r.lo) / 5.0f);
        int e = static_cast<int>(floorf(log10f((std::max)(mag, 0.0001f)) + 0.001f)) - 1;
        if (r.hi - r.lo <= 2.0f && e > -2) e = -2;   // positions, sizes, opacities: in hundredths
        r.step = powf(10.0f, static_cast<float>(e));
        r.decimals = (std::min)(5, (std::max)(0, -e));
    }

    void AddRows(const Source& src)
    {
        const std::vector<Setting>& all = Config::Settings();
        std::vector<const Setting*> list;
        for (const Setting& s : all)
        {
            if (s.section != src.section || !KeyWanted(s.key, src.keys) || StartsWithAny(Id(s), kUnused)) continue;
            // One value can be read under an old key and then under its new
            // one; the last read is the one that counts.
            bool newer = false;
            for (const Setting& o : all) if (o.value == s.value && &o > &s) newer = true;
            if (!newer) list.push_back(&s);
        }
        if (list.empty()) return;
        if (src.title[0]) { Row h; h.label = src.title; g_rows.push_back(h); }
        for (size_t i = 0; i < list.size(); ++i)
        {
            if (!list[i]) continue;          // already in a colour row
            const Setting& s = *list[i];
            Row r;
            r.s[0] = &s;
            r.main = IsMain(s);
            // A colour: the same key ending in R, G, B (and A) becomes one row.
            if (s.type == Setting::Float && EndsWith(s.key, "R"))
            {
                const std::string stem = s.key.substr(0, s.key.size() - 1);
                size_t at[3] = {};
                for (int c = 0; c < 3; ++c)
                    for (size_t k = 0; k < list.size(); ++k)
                        if (list[k] && list[k]->key == stem + "GBA"[c]) at[c] = k;
                if (at[0] && at[1])
                {
                    r.kind = Row::Colour;
                    for (int c = 0; c < 3; ++c)
                        if (at[c]) { r.s[c + 1] = list[at[c]]; list[at[c]] = nullptr; }
                    r.label = Pretty(stem);
                    if (!Has(stem, "Color")) r.label += " colour";
                    r.main = false;
                    g_rows.push_back(r);
                    continue;
                }
            }
            r.label = Pretty(s.key);
            if (s.type == Setting::Bool) r.kind = Row::Switch;
            else
            {
                r.kind = Row::Number;
                r.names = ChoiceNames(Id(s));
                MakeNumber(r);
            }
            g_rows.push_back(r);
        }
    }

    // ------------------------------------------------------------- state
    bool g_open = false;
    std::string g_panel;
    bool g_all = false;              // "All settings" rather than the main ones
    bool g_canExpand = false;
    bool g_place = false;            // put it beside its box on the next Draw
    void (*g_onAction)(int) = nullptr;   // list mode (OpenList): a row was clicked
    std::string g_footer;            // list mode: the line under the rows
    float g_x = 0, g_y = 0, g_w = 0, g_h = 0;   // top-left and size, pixels
    float g_scroll = 0;              // pixels
    int g_hot = -1;                  // row a control of which is held
    int g_hotPart = 0;               // Number: 0 slider, -1/+1 buttons; Colour: channel
    ULONGLONG g_repeatAt = 0;
    bool g_dirty = false;            // the held control changed something: saved on release
    bool g_moving = false, g_scrolling = false;
    float g_grabX = 0, g_grabY = 0;

    bool g_down = false, g_prevDown = false, g_press = false, g_mine = false;
    float g_mx = 0, g_my = 0;

    // What the mouse is on, for the floating notes (UnderMouse).
    std::string g_noteLabel, g_noteSection, g_noteKey;
    void NotePart(const char* key) { g_noteLabel.clear(); g_noteSection.clear(); g_noteKey = key; }

    // The wheel: there is no state to poll for it, so while the window is open
    // the game window's own messages are watched (nothing is taken away from
    // the game). Without it the scroll bar still works.
    HHOOK g_wheelHook = nullptr;
    std::atomic<int> g_wheel{ 0 };
    LRESULT CALLBACK WheelProc(int code, WPARAM wParam, LPARAM lParam)
    {
        if (code == HC_ACTION && wParam == PM_REMOVE)
        {
            const MSG* m = reinterpret_cast<const MSG*>(lParam);
            if (m && m->message == WM_MOUSEWHEEL) g_wheel.fetch_add(GET_WHEEL_DELTA_WPARAM(m->wParam), std::memory_order_relaxed);
        }
        return CallNextHookEx(nullptr, code, wParam, lParam);
    }
    void HookWheel(HWND hwnd)
    {
        static HWND s_failed = nullptr;
        if (g_wheelHook || !hwnd || s_failed == hwnd) return;
        g_wheel.store(0, std::memory_order_relaxed);
        g_wheelHook = SetWindowsHookExW(WH_GETMESSAGE, &WheelProc, nullptr, GetWindowThreadProcessId(hwnd, nullptr));
        if (!g_wheelHook) { s_failed = hwnd; Log::Write("Settings: no mouse wheel (error %lu), the scroll bar still works", GetLastError()); }
    }
    void UnhookWheel()
    {
        if (g_wheelHook) UnhookWindowsHookEx(g_wheelHook);
        g_wheelHook = nullptr;
    }

    float Get(const Setting& s)
    {
        if (s.type == Setting::Bool) return *static_cast<bool*>(s.value) ? 1.0f : 0.0f;
        if (s.type == Setting::Int) return static_cast<float>(*static_cast<int*>(s.value));
        return *static_cast<float*>(s.value);
    }
    void Save(const Setting& s)
    {
        if (s.type == Setting::Bool) Config::WriteBool(s.section.c_str(), s.key.c_str(), Get(s) != 0.0f);
        else Config::WriteFloat(s.section.c_str(), s.key.c_str(), Get(s));
    }
    bool Set(Renderer& renderer, const Setting& s, float v)
    {
        if (Get(s) == v) return false;
        if (s.type == Setting::Bool) *static_cast<bool*>(s.value) = v != 0.0f;
        else if (s.type == Setting::Int) *static_cast<int*>(s.value) = static_cast<int>(lroundf(v));
        else *static_cast<float*>(s.value) = v;
        // The spin bars divide by the distance between these two (Load keeps
        // them apart the same way).
        if (g_pedalConfig.spinFullScale <= g_pedalConfig.spinDeadzone)
            g_pedalConfig.spinFullScale = g_pedalConfig.spinDeadzone + 0.05f;
        renderer.InvalidateCaches();     // every throttled box redraws now
        return true;
    }
    void SaveRow(const Row& r) { for (const Setting* s : r.s) if (s) Save(*s); }
    bool AtDefault(const Row& r)
    {
        for (const Setting* s : r.s) if (s && fabsf(Get(*s) - s->def) > 0.00005f) return false;
        return true;
    }
    float Snap(const Row& r, float v)
    {
        v = roundf(v / r.step) * r.step;
        return (std::min)(r.hi, (std::max)(r.lo, v));
    }
    bool Shown(const Row& r, size_t i)
    {
        if (r.kind != Row::Header) return g_all || r.main;
        if (g_all) return true;
        for (size_t k = i + 1; k < g_rows.size() && g_rows[k].kind != Row::Header; ++k) if (g_rows[k].main) return true;
        return false;
    }
    void ReleaseHeld()
    {
        if (g_dirty && g_hot >= 0 && g_hot < static_cast<int>(g_rows.size())) SaveRow(g_rows[g_hot]);
        g_dirty = false;
        g_hot = -1;
        g_moving = g_scrolling = false;
    }
}

void SettingsBox::Open(const char* panelName, const char* section)
{
    if (!panelName || !section || IsOpenFor(panelName)) return;
    ReleaseHeld();
    g_rows.clear();
    g_onAction = nullptr;
    g_footer.clear();
    bool listed = false;
    for (const Source& s : kSources)
        if (strcmp(s.panel, panelName) == 0) { listed = true; AddRows(s); }
    if (!listed) AddRows(Source{ panelName, section, "", "" });
    if (g_rows.empty()) { Close(); return; }

    int rows = 0, mains = 0;
    for (const Row& r : g_rows) if (r.kind != Row::Header) { ++rows; mains += r.main; }
    // Few enough to show them all at once.
    g_canExpand = rows > 12 && mains > 0 && mains < rows;
    g_all = !g_canExpand;
    g_open = true;
    g_panel = panelName;
    g_place = true;
    g_scroll = 0.0f;
    Log::Write("Settings: '%s' opened (%d rows, %d main)", panelName, rows, mains);
}

void SettingsBox::Close()
{
    ReleaseHeld();
    UnhookWheel();
    g_open = g_mine = g_press = false;
    g_panel.clear();
    g_rows.clear();
    g_onAction = nullptr;
    g_footer.clear();
}

void SettingsBox::OpenList(const char* title, const std::vector<ListItem>& items, void (*onClick)(int), const char* footer)
{
    Close();
    for (const ListItem& it : items)
    {
        Row r;
        r.label = it.label;
        r.kind = it.action < 0 ? Row::Header : Row::Action;
        r.action = it.action;
        r.main = true;
        g_rows.push_back(r);
    }
    if (g_rows.empty() || !onClick) { Close(); return; }
    g_onAction = onClick;
    g_prevDown = true;   // the click that asked for the list must not pick a row
    g_footer = footer ? footer : "";
    g_canExpand = false;
    g_all = true;
    g_open = true;
    g_panel = title;
    g_place = true;
    g_scroll = 0.0f;
}

bool SettingsBox::IsOpenFor(const char* panelName) { return g_open && panelName && g_panel == panelName; }
bool SettingsBox::OwnsMouse() { return g_open && g_mine; }

bool SettingsBox::UnderMouse(std::string& label, std::string& section, std::string& key)
{
    if (!OwnsMouse() || g_noteKey.empty()) return false;
    label = g_noteLabel; section = g_noteSection; key = g_noteKey;
    return true;
}

void SettingsBox::Poll(HWND hwnd, int screenWidth, int screenHeight)
{
    if (!g_open) return;
    if (!Layout::Active()) { Close(); return; }
    HookWheel(hwnd);
    const bool haveMouse = Layout::CursorPosition(hwnd, screenWidth, screenHeight, g_mx, g_my, true);
    g_down = haveMouse && (GetAsyncKeyState(VK_LBUTTON) & 0x8000) != 0;
    const bool over = haveMouse && !g_place && g_mx >= g_x && g_mx <= g_x + g_w && g_my >= g_y && g_my <= g_y + g_h;
    g_press = g_down && !g_prevDown && over;
    // A press belongs to whatever it started on until it is let go.
    if (!g_down || !g_prevDown) g_mine = over;
    if (g_down && g_mine) Layout::ClaimPress();   // no drag of the box underneath
    g_prevDown = g_down;
}

void SettingsBox::Draw(Renderer& renderer, int screenWidth, int screenHeight)
{
    if (!g_open || Layout::Moving()) return;
    const float u = screenHeight / 2160.0f;
    const float textPx = 30.0f * u, rowH = 50.0f * u, pad = 22.0f * u, titleH = 64.0f * u, footH = 84.0f * u;
    const float tabsH = g_canExpand ? 58.0f * u : 0.0f;
    const float barW = 22.0f * u;

    float listH = 0.0f;
    for (size_t i = 0; i < g_rows.size(); ++i) if (Shown(g_rows[i], i)) listH += rowH;
    const float maxView = screenHeight * 0.74f - titleH - tabsH - footH;
    const float viewH = (std::min)(listH, floorf(maxView / rowH) * rowH);
    g_w = 1060.0f * u;
    g_h = titleH + tabsH + viewH + footH;

    if (g_place)
    {
        g_place = false;
        g_x = (screenWidth - g_w) * 0.5f;
        g_y = (screenHeight - g_h) * 0.5f;
        for (int i = 0; i < Layout::RegisteredCount(); ++i)
        {
            const char* name; float cx, cy, hw, hh; bool seen;
            if (!Layout::GetRegistered(i, &name, &cx, &cy, &hw, &hh, &seen) || g_panel != name) continue;
            const float gap = 40.0f * u;
            g_y = cy - g_h * 0.5f;
            // Beside it, on the side with room; a box as wide as the screen
            // gets it above or below.
            if (cx + hw + gap + g_w <= screenWidth) g_x = cx + hw + gap;
            else if (cx - hw - gap - g_w >= 0.0f) g_x = cx - hw - gap - g_w;
            else
            {
                g_x = cx - g_w * 0.5f;
                g_y = cy > screenHeight * 0.5f ? cy - hh - gap * 1.5f - g_h : cy + hh + gap;
            }
            break;
        }
    }

    // The window itself: moved by its title, scrolled.
    if (!g_down) ReleaseHeld();
    if (g_moving) { g_x = g_mx - g_grabX; g_y = g_my - g_grabY; }
    g_x = (std::max)(0.0f, (std::min)(screenWidth - g_w, g_x));
    g_y = (std::max)(0.0f, (std::min)(screenHeight - g_h, g_y));
    const float maxScroll = listH - viewH;
    const float viewTop = g_y + titleH + tabsH;
    const float thumbH = maxScroll > 0.5f ? (std::max)(rowH, viewH * viewH / listH) : viewH;
    if (g_scrolling && viewH > thumbH) g_scroll = (g_my - g_grabY - viewTop) / (viewH - thumbH) * maxScroll;
    const int wheel = g_wheel.exchange(0, std::memory_order_relaxed);
    if (wheel && g_mine && g_hot < 0) g_scroll -= rowH * 3.0f * wheel / static_cast<float>(WHEEL_DELTA);
    g_scroll = roundf((std::max)(0.0f, (std::min)(maxScroll, g_scroll)) / rowH) * rowH;

    const bool hadPlate = renderer.TextBackgroundEnabled();
    renderer.SetTextBackground(false);
    renderer.BeginTopLayer();
    auto rect = [&](float l, float t, float w, float h, float r, float g, float b, float a, float round)
    { renderer.AddFilledRoundedRect(l + w * 0.5f, t + h * 0.5f, w * 0.5f, h * 0.5f, round, 0.0f, r, g, b, a); };
    auto in = [&](float l, float t, float w, float h)
    { return g_mine && g_mx >= l && g_mx <= l + w && g_my >= t && g_my <= t + h; };
    auto text = [&](float x, float y, float h, const char* s, float px, float c, Renderer::HAlign al = Renderer::HAlign::Left)
    { renderer.AddText(x, y + (h - px) * 0.5f, s, px, c, c, c, 1.0f, al); };

    rect(g_x - 2.0f * u, g_y - 2.0f * u, g_w + 4.0f * u, g_h + 4.0f * u, 0.95f, 0.78f, 0.20f, 0.9f, 14.0f * u);
    rect(g_x, g_y, g_w, g_h, 0.055f, 0.065f, 0.085f, 1.0f, 12.0f * u);

    NotePart("");
    // Title and close button.
    text(g_x + pad, g_y, titleH, g_panel.c_str(), 38.0f * u, 1.0f);
    const float cb = 40.0f * u, cbx = g_x + g_w - pad - cb, cby = g_y + (titleH - cb) * 0.5f;
    const bool overClose = in(cbx, cby, cb, cb);
    if (in(g_x, g_y, g_w, titleH)) NotePart(overClose ? "#set.close" : "#set.title");
    rect(cbx, cby, cb, cb, overClose ? 0.85f : 0.60f, 0.14f, 0.12f, 1.0f, 6.0f * u);
    for (int d = -1; d <= 1; d += 2)
        renderer.AddFilledRect(cbx + cb * 0.5f, cby + cb * 0.5f, cb * 0.32f, (std::max)(1.2f, 2.6f * u), 0.785398f * d, 1, 1, 1, 1);
    if (g_press && overClose)
    {
        renderer.SetTextBackground(hadPlate);
        Close();
        return;
    }
    if (g_press && in(g_x, g_y, g_w, titleH)) { g_moving = true; g_grabX = g_mx - g_x; g_grabY = g_my - g_y; }

    // Main / all.
    if (g_canExpand)
    {
        const float tw = (g_w - pad * 2.0f) * 0.5f, th = tabsH - 12.0f * u;
        const bool all = g_all;
        for (int t = 0; t < 2; ++t)
        {
            const float tx = g_x + pad + tw * t, ty = g_y + titleH;
            const bool on = (t == 1) == all, over = in(tx, ty, tw, th);
            rect(tx + 2.0f * u, ty, tw - 4.0f * u, th, on ? 0.20f : 0.11f, on ? 0.42f : over ? 0.17f : 0.13f, on ? 0.75f : over ? 0.22f : 0.16f, 1.0f, 8.0f * u);
            text(tx + tw * 0.5f, ty, th, t ? "All settings" : "Main settings", textPx, on ? 1.0f : 0.75f, Renderer::HAlign::Center);
            if (over) NotePart(t ? "#set.all" : "#set.main");
            if (g_press && over && !on) { g_all = t == 1; g_scroll = 0.0f; g_press = false; }
        }
    }

    // Rows.
    const float rowL = g_x + pad, rowR = g_x + g_w - pad - barW;
    const float resetW = 78.0f * u, ctrlR = rowR - resetW - 14.0f * u, ctrlW = 450.0f * u, ctrlL = ctrlR - ctrlW;
    int hover = -1;
    float y = viewTop - g_scroll;
    for (size_t i = 0; i < g_rows.size(); ++i)
    {
        const Row& r = g_rows[i];
        if (!Shown(r, i)) continue;
        const float top = y;
        y += rowH;
        if (top < viewTop - 0.5f || top + rowH > viewTop + viewH + 0.5f) continue;
        if (r.kind == Row::Header)
        {
            renderer.AddText(rowL, top + rowH - textPx * 1.15f, r.label.c_str(), textPx * 0.92f, 0.95f, 0.78f, 0.20f, 1.0f);
            continue;
        }
        const bool held = g_hot == static_cast<int>(i);
        if (held || (g_hot < 0 && !g_moving && !g_scrolling && in(rowL, top, rowR - rowL, rowH - 0.5f)))
        {
            hover = static_cast<int>(i);
            if (r.kind == Row::Action) NotePart("#set.use");
            else { g_noteLabel = r.label; g_noteSection = r.s[0]->section; g_noteKey = r.s[0]->key; }
            rect(rowL - 8.0f * u, top + 2.0f * u, rowR - rowL + 12.0f * u, rowH - 4.0f * u, 0.12f, 0.14f, 0.18f, 1.0f, 6.0f * u);
        }
        const float labelW = ctrlL - rowL - 12.0f * u;
        float lp = textPx;
        const float lw = renderer.MeasureText(r.label.c_str(), lp);
        if (lw > labelW) lp *= labelW / lw;
        text(rowL, top, rowH, r.label.c_str(), lp, 0.92f);

        const float cy = top + rowH * 0.5f;
        auto hold = [&](int part) { g_hot = static_cast<int>(i); g_hotPart = part; };

        if (r.kind == Row::Action)
        {
            const float bw = 150.0f * u, bh = 38.0f * u, bx = ctrlR - bw;
            const bool over = hover == static_cast<int>(i);
            rect(bx, cy - bh * 0.5f, bw, bh, over ? 0.20f : 0.16f, over ? 0.42f : 0.18f, over ? 0.75f : 0.22f, 1.0f, 6.0f * u);
            text(bx + bw * 0.5f, top, rowH, "Use", textPx * 0.85f, 1.0f, Renderer::HAlign::Center);
            if (g_press && in(rowL, top, rowR - rowL, rowH - 0.5f) && g_onAction)
            {
                void (*cb)(int) = g_onAction;
                const int a = r.action;
                renderer.SetTextBackground(hadPlate);
                Close();
                cb(a);
                renderer.InvalidateCaches();
                return;
            }
        }
        else if (r.kind == Row::Switch)
        {
            const bool on = Get(*r.s[0]) != 0.0f;
            const float sw = 74.0f * u, sh = 34.0f * u, sx = ctrlR - sw;
            rect(sx, cy - sh * 0.5f, sw, sh, on ? 0.18f : 0.26f, on ? 0.62f : 0.28f, on ? 0.30f : 0.32f, 1.0f, sh * 0.5f);
            renderer.AddFilledCircle(on ? sx + sw - sh * 0.5f : sx + sh * 0.5f, cy, sh * 0.38f, 1, 1, 1, 1, 24);
            text(sx - 14.0f * u, top, rowH, on ? "on" : "off", textPx * 0.9f, on ? 0.9f : 0.6f, Renderer::HAlign::Right);
            // The whole row: easier to hit.
            if (g_press && in(rowL, top, ctrlR - rowL, rowH - 0.5f) && Set(renderer, *r.s[0], on ? 0.0f : 1.0f)) SaveRow(r);
        }
        else if (r.kind == Row::Number && r.names)
        {
            int n = 0;
            while (r.names[n]) ++n;
            const int now = static_cast<int>(Get(*r.s[0]));
            const float bw = ctrlW / n, bh = 38.0f * u;
            for (int c = 0; c < n; ++c)
            {
                const float bx = ctrlL + bw * c;
                const bool on = c == now, over = in(bx, cy - bh * 0.5f, bw, bh);
                rect(bx + 2.0f * u, cy - bh * 0.5f, bw - 4.0f * u, bh, on ? 0.20f : over ? 0.22f : 0.16f, on ? 0.42f : over ? 0.24f : 0.18f,
                     on ? 0.75f : over ? 0.28f : 0.22f, 1.0f, 6.0f * u);
                float np = textPx * 0.8f;
                const float nw = renderer.MeasureText(r.names[c], np);
                if (nw > bw - 14.0f * u) np *= (bw - 14.0f * u) / nw;
                text(bx + bw * 0.5f, top, rowH, r.names[c], np, on ? 1.0f : 0.75f, Renderer::HAlign::Center);
                if (g_press && over && Set(renderer, *r.s[0], static_cast<float>(c))) SaveRow(r);
            }
        }
        else if (r.kind == Row::Number)
        {
            const Setting& s = *r.s[0];
            const float v = Get(s);
            const float bs = 36.0f * u, valW = 120.0f * u;
            const float plusL = ctrlR - bs, valL = plusL - 8.0f * u - valW, minusL = valL - 8.0f * u - bs;
            const float slL = ctrlL + 10.0f * u, slW = minusL - 24.0f * u - slL;
            for (int d = -1; d <= 1; d += 2)
            {
                const float bx = d < 0 ? minusL : plusL;
                const bool over = in(bx, cy - bs * 0.5f, bs, bs);
                rect(bx, cy - bs * 0.5f, bs, bs, over ? 0.30f : 0.20f, over ? 0.34f : 0.23f, over ? 0.42f : 0.28f, 1.0f, 6.0f * u);
                renderer.AddFilledRect(bx + bs * 0.5f, cy, bs * 0.26f, (std::max)(1.0f, 1.8f * u), 0, 1, 1, 1, 1);
                if (d > 0) renderer.AddFilledRect(bx + bs * 0.5f, cy, (std::max)(1.0f, 1.8f * u), bs * 0.26f, 0, 1, 1, 1, 1);
                const ULONGLONG now = GetTickCount64();
                const bool first = g_press && over;
                if (first) { hold(d); g_repeatAt = now + 400; }
                if (first || (held && g_hotPart == d && over && now >= g_repeatAt))
                {
                    if (!first) g_repeatAt = now + 60;
                    if (Set(renderer, s, Snap(r, v + d * r.step))) g_dirty = true;
                }
            }
            if (g_press && in(slL - 10.0f * u, top, slW + 20.0f * u, rowH - 0.5f)) hold(0);
            if (g_hot == static_cast<int>(i) && g_hotPart == 0 && g_down)
            {
                const float f = (std::min)(1.0f, (std::max)(0.0f, (g_mx - slL) / slW));
                if (Set(renderer, s, Snap(r, r.lo + (r.hi - r.lo) * f))) g_dirty = true;
            }
            const float shown = Get(s);
            const float f = (std::min)(1.0f, (std::max)(0.0f, (shown - r.lo) / (r.hi - r.lo)));
            rect(slL, cy - 4.0f * u, slW, 8.0f * u, 0.22f, 0.25f, 0.30f, 1.0f, 4.0f * u);
            if (f > 0.02f) rect(slL, cy - 4.0f * u, slW * f, 8.0f * u, 0.25f, 0.55f, 0.95f, 1.0f, 4.0f * u);
            renderer.AddFilledCircle(slL + slW * f, cy, 12.0f * u, 1, 1, 1, 1, 24);
            char t[32];
            if (shown < 0.0f && r.lo >= 0.0f) strcpy_s(t, "auto");   // not placed yet
            else sprintf_s(t, "%.*f", r.decimals, shown);
            text(valL + valW * 0.5f, top, rowH, t, textPx, 1.0f, Renderer::HAlign::Center);
        }
        else
        {
            const int n = r.s[3] ? 4 : 3;
            const float sw = 56.0f * u, sh = 34.0f * u;
            float c[4] = { 0, 0, 0, 1 };
            const float chL = ctrlL + sw + 24.0f * u, chW = (ctrlR - chL + 24.0f * u) / n;
            for (int k = 0; k < n; ++k)
            {
                const float l = chL + chW * k, w = chW - 24.0f * u;
                if (g_press && in(l - 12.0f * u, top, w + 24.0f * u - 0.5f, rowH - 0.5f)) hold(k);
                if (g_hot == static_cast<int>(i) && g_hotPart == k && g_down)
                {
                    const float f = (std::min)(1.0f, (std::max)(0.0f, (g_mx - l) / w));
                    if (Set(renderer, *r.s[k], roundf(f * 100.0f) / 100.0f)) g_dirty = true;
                }
                c[k] = (std::min)(1.0f, (std::max)(0.0f, Get(*r.s[k])));
                rect(l, cy - 4.0f * u, w, 8.0f * u, k == 0 ? 0.85f : k == 3 ? 0.60f : 0.15f, k == 1 ? 0.75f : k == 3 ? 0.60f : 0.20f,
                     k == 2 ? 0.95f : k == 3 ? 0.60f : 0.15f, 1.0f, 4.0f * u);
                renderer.AddFilledCircle(l + w * c[k], cy, 10.0f * u, 1, 1, 1, 1, 20);
            }
            rect(ctrlL - 2.0f * u, cy - sh * 0.5f - 2.0f * u, sw + 4.0f * u, sh + 4.0f * u, 0.5f, 0.5f, 0.5f, 1.0f, 6.0f * u);
            rect(ctrlL, cy - sh * 0.5f, sw, sh, c[0], c[1], c[2], 1.0f, 5.0f * u);
        }

        if (!AtDefault(r))
        {
            const float rx = rowR - resetW, rh = 36.0f * u;
            const bool over = in(rx, cy - rh * 0.5f, resetW, rh);
            if (over) NotePart("#set.reset");
            rect(rx, cy - rh * 0.5f, resetW, rh, over ? 0.30f : 0.17f, over ? 0.32f : 0.19f, over ? 0.38f : 0.23f, 1.0f, 6.0f * u);
            text(rx + resetW * 0.5f, top, rowH, "Reset", textPx * 0.78f, 0.85f, Renderer::HAlign::Center);
            if (g_press && over)
            {
                for (const Setting* s : r.s) if (s) Set(renderer, *s, s->def);
                SaveRow(r);
            }
        }
    }

    // Scroll bar.
    if (maxScroll > 0.5f)
    {
        const float bx = g_x + g_w - pad * 0.5f - barW * 0.5f, bw = barW * 0.55f;
        const float ty = viewTop + (viewH - thumbH) * (g_scroll / maxScroll);
        rect(bx, viewTop, bw, viewH, 0.14f, 0.16f, 0.20f, 1.0f, bw * 0.5f);
        rect(bx, ty, bw, thumbH, g_scrolling ? 1.0f : 0.55f, g_scrolling ? 0.85f : 0.58f, g_scrolling ? 0.2f : 0.64f, 1.0f, bw * 0.5f);
        if (g_press && in(bx - 8.0f * u, viewTop, barW + 10.0f * u, viewH))
        {
            if (g_my >= ty && g_my <= ty + thumbH) { g_scrolling = true; g_grabY = g_my - ty; }
            else g_scroll += (g_my < ty ? -1.0f : 1.0f) * (viewH - rowH);
        }
    }

    // What the row under the mouse is: its name in the INI and its default.
    const float fy = viewTop + viewH + 8.0f * u;
    renderer.AddFilledRect(g_x + g_w * 0.5f, fy, g_w * 0.5f - pad, (std::max)(0.5f, 0.8f * u), 0.0f, 1, 1, 1, 0.25f);
    char l1[200] = "Changes show at once and are kept.", l2[200] = "";
    if (g_onAction) strncpy_s(l1, g_footer.c_str(), _TRUNCATE);
    if (hover >= 0 && g_rows[hover].kind != Row::Action)
    {
        const Row& r = g_rows[hover];
        const Setting& s = *r.s[0];
        const std::string id = Id(s);
        if (r.kind == Row::Colour)
            sprintf_s(l1, "[%s] %s to %s", s.section.c_str(), s.key.c_str(), r.s[r.s[3] ? 3 : 2]->key.c_str());
        else if (r.names)
            sprintf_s(l1, "[%s] %s   default: %s", s.section.c_str(), s.key.c_str(), r.names[static_cast<int>(s.def)]);
        else if (r.kind == Row::Switch)
            sprintf_s(l1, "[%s] %s   default: %s", s.section.c_str(), s.key.c_str(), s.def != 0.0f ? "on" : "off");
        else if (s.def < 0.0f && r.lo >= 0.0f)
            sprintf_s(l1, "[%s] %s   default: auto", s.section.c_str(), s.key.c_str());
        else
            sprintf_s(l1, "[%s] %s   default: %.4g", s.section.c_str(), s.key.c_str(), s.def);
        if (StartsWithAny(id, kNeedsRestart)) strcpy_s(l2, "Takes effect after restarting rFactor 2.");
        else if (StartsWithAny(id, kNeedsTrackLoad)) strcpy_s(l2, "Takes effect the next time a track loads.");
        else if (const char* note = Config::SettingNote(s.section.c_str(), s.key.c_str())) strncpy_s(l2, note, _TRUNCATE);
    }
    const char* lines[2] = { l1, l2 };
    for (int k = 0; k < 2; ++k)
    {
        if (!lines[k][0]) continue;
        float px = textPx * 0.78f;
        const float w = renderer.MeasureText(lines[k], px), room = g_w - pad * 2.0f;
        if (w > room) px *= room / w;
        text(g_x + pad, fy + 6.0f * u + 32.0f * u * k, 32.0f * u, lines[k], px, k ? 0.85f : 0.62f);
    }
    renderer.SetTextBackground(hadPlate);
}
