// See CarLayout.h. File: one section per car, lines "Section.Key=value" for the
// rows of kFloats, kInts, the on/off of each Shortcuts element and kBools, plus
// LayoutBuild. A new box needs its rows in kFloats (name on the X row) and, if it
// is not a Shortcuts element, one in kBools.
#include "CarLayout.h"
#include "Layout.h"
#include "EcoThread.h"
#include "PinModule.h"
#include "InternalsPlugin.hpp"
#include "Config.h"
#include "Shortcuts.h"
#include "Log.h"
#include "SettingsBox.h"
#include "Version.h"
#include <atomic>
#include "RealtimeState.h"
#include <Windows.h>
#include <cstdio>
#include <share.h>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <string>
#include <vector>

namespace
{
    // Every panel position and size the layout mode can change, by the INI
    // section/key it is saved under (the same ones Layout::Register gets).
    // 'box', on the row of a box's X position: its name on screen. A layout
    // saved before that box existed says so by it, and the box is moved off
    // the others (not for the ones without a name: cover boxes, the pit
    // limiter bar, the centred delta bar and its strip, the [Shortcuts] boxes).
    struct FloatItem { const char* section; const char* key; float* value; const char* box; };
    const FloatItem kFloats[] =
    {
        { "Radar", "CenterXFraction", &g_radarConfig.centerXFraction, "Radar" },
        { "Radar", "CenterYFraction", &g_radarConfig.centerYFraction },
        { "Radar", "Scale", &g_radarConfig.scale },
        { "PedalTrace", "CenterXFraction", &g_pedalConfig.centerXFraction, "Pedal trace" },
        { "PedalTrace", "CenterYFraction", &g_pedalConfig.centerYFraction },
        { "PedalTrace", "Scale", &g_pedalConfig.scale },
        { "PedalTrace", "WidthFraction", &g_pedalConfig.widthFraction },
        { "PedalTrace", "HeightFraction", &g_pedalConfig.heightFraction },
        { "GearDisplay", "CenterXFraction", &g_gearDisplayConfig.centerXFraction, "Gear / speed" },
        { "GearDisplay", "CenterYFraction", &g_gearDisplayConfig.centerYFraction },
        { "GearDisplay", "Scale", &g_gearDisplayConfig.scale },
        { "GearDisplay", "TyreLockupPosXFraction", &g_gearDisplayConfig.tyreLockupPosXFraction, "Tyre lockup" },
        { "GearDisplay", "TyreLockupPosYFraction", &g_gearDisplayConfig.tyreLockupPosYFraction },
        { "GearDisplay", "TyreLockupScale", &g_gearDisplayConfig.tyreLockupScale },
        { "GearDisplay", "ShiftStatsPosXFraction", &g_gearDisplayConfig.shiftStatsPosXFraction, "Shift stats" },
        { "GearDisplay", "ShiftStatsPosYFraction", &g_gearDisplayConfig.shiftStatsPosYFraction },
        { "GearDisplay", "ShiftStatsScale", &g_gearDisplayConfig.shiftStatsScale },
        { "PitLimiter", "BarXFraction", &g_pitLimiterConfig.barXFraction },
        { "PitLimiter", "BarYFraction", &g_pitLimiterConfig.barYFraction },
        { "PitLimiter", "BarScale", &g_pitLimiterConfig.barScale },
        { "FuelSave", "CenterXFraction", &g_fuelSaveConfig.centerXFraction, "Fuel save" },
        { "FuelSave", "CenterYFraction", &g_fuelSaveConfig.centerYFraction },
        { "FuelSave", "Scale", &g_fuelSaveConfig.scale },
        { "TyreSave", "CenterXFraction", &g_tyreSaveConfig.centerXFraction, "Tyre wear target" },
        { "TyreSave", "CenterYFraction", &g_tyreSaveConfig.centerYFraction },
        { "TyreSave", "Scale", &g_tyreSaveConfig.scale },
        { "EngineTemps", "CenterXFraction", &g_engineTempsConfig.centerXFraction, "Engine temps" },
        { "EngineTemps", "CenterYFraction", &g_engineTempsConfig.centerYFraction },
        { "EngineTemps", "Scale", &g_engineTempsConfig.scale },
        { "BrakeTemps", "CenterXFraction", &g_brakeTempsConfig.centerXFraction, "Brake temps" },
        { "BrakeTemps", "CenterYFraction", &g_brakeTempsConfig.centerYFraction },
        { "BrakeTemps", "Scale", &g_brakeTempsConfig.scale },
        { "Benchmark", "CenterXFraction", &g_benchmarkConfig.centerXFraction, "Benchmark" },
        { "Benchmark", "CenterYFraction", &g_benchmarkConfig.centerYFraction },
        { "Benchmark", "Scale", &g_benchmarkConfig.scale },
        { "FfbLevel", "CenterXFraction", &g_ffbLevelConfig.centerXFraction, "FFB strength" },
        { "FfbLevel", "CenterYFraction", &g_ffbLevelConfig.centerYFraction },
        { "FfbLevel", "Scale", &g_ffbLevelConfig.scale },
        { "SessionMults", "CenterXFraction", &g_sessionMultsConfig.centerXFraction, "Session multipliers" },
        { "SessionMults", "CenterYFraction", &g_sessionMultsConfig.centerYFraction },
        { "SessionMults", "Scale", &g_sessionMultsConfig.scale },
        { "GForce", "CenterXFraction", &g_gForceConfig.centerXFraction, "G-force" },
        { "GForce", "CenterYFraction", &g_gForceConfig.centerYFraction },
        { "GForce", "Scale", &g_gForceConfig.scale },
        { "LastLap", "CenterXFraction", &g_lastLapConfig.centerXFraction, "Last lap notice" },
        { "LastLap", "CenterYFraction", &g_lastLapConfig.centerYFraction },
        { "LastLap", "Scale", &g_lastLapConfig.scale },
        { "ButtonLog", "CenterXFraction", &g_buttonLogConfig.centerXFraction, "Button log" },
        { "ButtonLog", "CenterYFraction", &g_buttonLogConfig.centerYFraction },
        { "ButtonLog", "Scale", &g_buttonLogConfig.scale },
        // The message box, the knob box and the wheel menu (user, 2026-12-30). No
        // name on their X rows: a layout saved before takes the place they have
        // now, and they are not announced as new boxes or moved.
        { "Shortcuts", "MessageCenterXFraction", &g_shortcutConfig.messageCenterXFraction },
        { "Shortcuts", "MessageCenterYFraction", &g_shortcutConfig.messageCenterYFraction },
        { "Shortcuts", "MessageScale", &g_shortcutConfig.messageScale },
        { "Shortcuts", "KnobBoxCenterXFraction", &g_shortcutConfig.knobBoxCenterXFraction },
        { "Shortcuts", "KnobBoxCenterYFraction", &g_shortcutConfig.knobBoxCenterYFraction },
        { "Shortcuts", "KnobBoxScale", &g_shortcutConfig.knobBoxScale },
        { "Shortcuts", "RotaryLeftXFraction", &g_shortcutConfig.rotaryLeftXFraction },
        { "Shortcuts", "RotaryLeftYFraction", &g_shortcutConfig.rotaryLeftYFraction },
        { "Shortcuts", "RotaryRightXFraction", &g_shortcutConfig.rotaryRightXFraction },
        { "Shortcuts", "RotaryRightYFraction", &g_shortcutConfig.rotaryRightYFraction },
        { "Shortcuts", "RotaryListScale", &g_shortcutConfig.rotaryListScale },
        { "WearSpread", "CenterXFraction", &g_wearSpreadConfig.centerXFraction, "Tyre wear spread" },
        { "WearSpread", "CenterYFraction", &g_wearSpreadConfig.centerYFraction },
        { "WearSpread", "Scale", &g_wearSpreadConfig.scale },
        { "Conditions", "CenterXFraction", &g_conditionsConfig.centerXFraction, "Track conditions" },
        { "Conditions", "CenterYFraction", &g_conditionsConfig.centerYFraction },
        { "Conditions", "Scale", &g_conditionsConfig.scale },
        { "LapDelta", "CenterXFraction", &g_lapDeltaConfig.centerXFraction },
        { "LapDelta", "CenterYFraction", &g_lapDeltaConfig.centerYFraction },
        { "LapDelta", "Scale", &g_lapDeltaConfig.scale },
        { "LapDelta", "BestCenterXFraction", &g_lapDeltaConfig.bestCenterXFraction, "PB delta" },
        { "LapDelta", "BestCenterYFraction", &g_lapDeltaConfig.bestCenterYFraction },
        { "LapDelta", "DrsCenterXFraction", &g_lapDeltaConfig.drsCenterXFraction, "DRS" },
        { "LapDelta", "DrsCenterYFraction", &g_lapDeltaConfig.drsCenterYFraction },
        { "LapDelta", "DrsScale", &g_lapDeltaConfig.drsScale },
        { "MiniSector", "CenterXFraction", &g_miniSectorConfig.centerXFraction },
        { "MiniSector", "CenterYFraction", &g_miniSectorConfig.centerYFraction },
        { "MiniSector", "Scale", &g_miniSectorConfig.scale },
        { "BrakeCue", "ReactionStatsCenterXFraction", &g_brakeCueConfig.reactionStatsCenterXFraction, "Brake reaction" },
        { "BrakeCue", "ReactionStatsCenterYFraction", &g_brakeCueConfig.reactionStatsCenterYFraction },
        { "BrakeCue", "ReactionStatsScale", &g_brakeCueConfig.reactionStatsScale },
        { "FrameLatency", "CpuGpuPosXFraction", &g_frameLatencyConfig.cpuGpuPosXFraction, "Perf stats" },
        { "FrameLatency", "CpuGpuPosYFraction", &g_frameLatencyConfig.cpuGpuPosYFraction },
        { "FrameLatency", "Scale", &g_frameLatencyConfig.scale },
        { "Clock", "PosXFraction", &g_clockConfig.posXFraction, "Clock" },
        { "Clock", "PosYFraction", &g_clockConfig.posYFraction },
        { "Clock", "Scale", &g_clockConfig.scale },
        { "DllCost", "PosXFraction", &g_dllCostConfig.posXFraction, "DLL cost" },
        { "DllCost", "PosYFraction", &g_dllCostConfig.posYFraction },
        { "DllCost", "Scale", &g_dllCostConfig.scale },
        { "TyreTemps", "PosXFraction", &g_tyreTempsConfig.posXFraction, "Tyre temps" },
        { "TyreTemps", "PosYFraction", &g_tyreTempsConfig.posYFraction },
        { "TyreTemps", "Scale", &g_tyreTempsConfig.scale },
        { "FfbGraph", "PosXFraction", &g_ffbGraphConfig.posXFraction, "FFB spectrum" },
        { "FfbGraph", "PosYFraction", &g_ffbGraphConfig.posYFraction },
        { "FfbGraph", "Scale", &g_ffbGraphConfig.scale },
        { "TrackMap", "PosXFraction", &g_trackMapConfig.posXFraction, "Track map" },
        { "TrackMap", "PosYFraction", &g_trackMapConfig.posYFraction },
        { "TrackMap", "Scale", &g_trackMapConfig.scale },
        { "RelativeTiming", "PosXFraction", &g_relativeTimingConfig.posXFraction, "Standings" },
        { "RelativeTiming", "PosYFraction", &g_relativeTimingConfig.posYFraction },
        { "RelativeTiming", "Scale", &g_relativeTimingConfig.scale },
        { "RelativeTiming", "GapBoxPosXFraction", &g_relativeTimingConfig.gapPosXFraction, "Gap box" },
        { "RelativeTiming", "GapBoxPosYFraction", &g_relativeTimingConfig.gapPosYFraction },
        { "RelativeTiming", "GapBoxScale", &g_relativeTimingConfig.gapScale },
        { "FuelTyrePanel_Fuel", "PosXFraction", &g_fuelTyrePanelConfig.fuelPosXFraction, "Fuel" },
        { "FuelTyrePanel_Fuel", "PosYFraction", &g_fuelTyrePanelConfig.fuelPosYFraction },
        { "FuelTyrePanel_Fuel", "Scale", &g_fuelTyrePanelConfig.fuelScale },
        { "FuelTyrePanel_Tyres", "PosXFraction", &g_fuelTyrePanelConfig.tyresPosXFraction, "Tyres" },
        { "FuelTyrePanel_Tyres", "PosYFraction", &g_fuelTyrePanelConfig.tyresPosYFraction },
        { "FuelTyrePanel_Tyres", "Scale", &g_fuelTyrePanelConfig.tyresScale },
        { "FuelTyrePanel_BrakeBias", "PosXFraction", &g_fuelTyrePanelConfig.brakeBiasPosXFraction, "Brake bias" },
        { "FuelTyrePanel_BrakeBias", "PosYFraction", &g_fuelTyrePanelConfig.brakeBiasPosYFraction },
        { "FuelTyrePanel_BrakeBias", "Scale", &g_fuelTyrePanelConfig.brakeBiasScale },
        { "CoverBox", "Box1PosXFraction", &g_coverBoxConfig.posXFraction[0] },
        { "CoverBox", "Box1PosYFraction", &g_coverBoxConfig.posYFraction[0] },
        { "CoverBox", "Box1WidthPixels", &g_coverBoxConfig.widthPx[0] },
        { "CoverBox", "Box1HeightPixels", &g_coverBoxConfig.heightPx[0] },
        { "CoverBox", "Box2PosXFraction", &g_coverBoxConfig.posXFraction[1] },
        { "CoverBox", "Box2PosYFraction", &g_coverBoxConfig.posYFraction[1] },
        { "CoverBox", "Box2WidthPixels", &g_coverBoxConfig.widthPx[1] },
        { "CoverBox", "Box2HeightPixels", &g_coverBoxConfig.heightPx[1] },
        { "CoverBox", "Box3PosXFraction", &g_coverBoxConfig.posXFraction[2] },
        { "CoverBox", "Box3PosYFraction", &g_coverBoxConfig.posYFraction[2] },
        { "CoverBox", "Box3WidthPixels", &g_coverBoxConfig.widthPx[2] },
        { "CoverBox", "Box3HeightPixels", &g_coverBoxConfig.heightPx[2] },
        { "CoverBox", "Box4PosXFraction", &g_coverBoxConfig.posXFraction[3] },
        { "CoverBox", "Box4PosYFraction", &g_coverBoxConfig.posYFraction[3] },
        { "CoverBox", "Box4WidthPixels", &g_coverBoxConfig.widthPx[3] },
        { "CoverBox", "Box4HeightPixels", &g_coverBoxConfig.heightPx[3] },
        { "CoverBox", "Grey", &g_coverBoxConfig.grey },
        { "CoverBox", "Alpha", &g_coverBoxConfig.a },
        // Strategy targets are per car too (user, 2026-11-28): a car change
        // brings back that car's stint length, tyre time and tyre wear.
        { "FuelSave", "StintMinutes", &g_fuelSaveConfig.stintMinutes },
        { "TyreSave", "TargetMinutes", &g_tyreSaveConfig.targetMinutes },
        { "TyreSave", "TargetWearPercent", &g_tyreSaveConfig.targetWearPercent },
    };
    const int kFloatCount = static_cast<int>(sizeof(kFloats) / sizeof(kFloats[0]));
    // Whole-number settings, saved alongside as numbers. AbsTrace must stay the
    // last row: Poll finds it by its position (absAt). It is per car only, not
    // in the main INI.
    struct IntItem { const char* section; const char* key; int* value; };
    const IntItem kInts[] =
    {
        { "CoverBox", "Count", &g_coverBoxConfig.count },
        { "PedalTrace", "AbsTrace", &g_pedalConfig.absTrace },
    };
    const int kIntCount = static_cast<int>(sizeof(kInts) / sizeof(kInts[0]));
    // The boxes that are not in the Shortcuts element list: on or off per car
    // too, else a new car (every box on) brought them back in every car. After
    // the elements, so the places above stay as they are.
    struct BoolItem { const char* section; const char* key; bool* value; };
    const BoolItem kBools[] =
    {
        { "FuelSave", "Enabled", &g_fuelSaveConfig.enabled },
        { "TyreSave", "Enabled", &g_tyreSaveConfig.enabled },
        { "EngineTemps", "Enabled", &g_engineTempsConfig.enabled },
        { "FfbLevel", "Enabled", &g_ffbLevelConfig.enabled },
        { "Conditions", "Enabled", &g_conditionsConfig.enabled },
        { "RelativeTiming", "ShowGapBox", &g_relativeTimingConfig.showGapBox },
        { "Benchmark", "Enabled", &g_benchmarkConfig.enabled },
        { "BrakeTemps", "Enabled", &g_brakeTempsConfig.enabled },
        { "SessionMults", "Enabled", &g_sessionMultsConfig.enabled },
        { "GForce", "Enabled", &g_gForceConfig.enabled },
        { "WearSpread", "Enabled", &g_wearSpreadConfig.enabled },
        { "ButtonLog", "Enabled", &g_buttonLogConfig.enabled },
    };
    const int kBoolCount = static_cast<int>(sizeof(kBools) / sizeof(kBools[0]));
    const int kBoolAt = kFloatCount + kIntCount + Shortcuts::ElementCount;
    const int kValueCount = kBoolAt + kBoolCount;
    // How those boxes were before the first new car switched them all on: a
    // layout saved without them gets this instead of the new car's "all on".
    // '_': not a car, so not in the layouts window.
    const char kBoxesBefore[] = "_BoxesBeforeNewCar";

    // Scoring -> render handoff, under g_lock.
    SRWLOCK g_lock = SRWLOCK_INIT;
    char g_vehicleName[64] = {};
    char g_vehicleClass[32] = {};
    char g_plrFileName[64] = {};
    bool g_carChanged = false;
    std::string g_lastVehicleKey;   // render thread (Poll)
    ULONGLONG g_keyCheckAtMs = 0;   // same; 0 = nothing to check

    // The car whose layout is live, and what was last saved for it (both
    // under g_lock: Poll runs on the render thread, FlushIfDirty on the
    // Persist thread).
    std::string g_currentKey;
    std::vector<float> g_saved;
    // A car-change worker is running (also under g_lock). FlushIfDirty stays
    // out of the way meanwhile: the worker saves the car being left itself,
    // and g_currentKey is about to change.
    bool g_jobBusy = false;
    // The car just left, when the worker could not save it: retried by
    // FlushIfDirty (review F422). Under g_lock.
    std::string g_retryKey;
    std::vector<float> g_retryVals;

    void LayoutsPath(char* out, size_t outSize)
    {
        static char s_cached[MAX_PATH] = "";
        if (s_cached[0]) { strcpy_s(out, outSize, s_cached); return; }
        HMODULE self = nullptr;
        GetModuleHandleExA(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                           reinterpret_cast<LPCSTR>(&LayoutsPath), &self);
        char path[MAX_PATH] = {};
        GetModuleFileNameA(self, path, MAX_PATH);
        char* slash = strrchr(path, '\\');
        if (slash) *(slash + 1) = 0;
        sprintf_s(out, outSize, "%srF2SkrOverlayPublic_Layouts.ini", path);
        strcpy_s(s_cached, out);
    }

    // rF2's root, two folders up from Bin64\Plugins\ where the DLL lives.
    void GameRoot(char* out, size_t outSize)
    {
        HMODULE self = nullptr;
        GetModuleHandleExA(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                           reinterpret_cast<LPCSTR>(&GameRoot), &self);
        char path[MAX_PATH] = {};
        GetModuleFileNameA(self, path, MAX_PATH);
        for (int up = 0; up < 3; ++up)
        {
            char* slash = strrchr(path, '\\');
            if (!slash) break;
            *slash = 0;
        }
        sprintf_s(out, outSize, "%s\\", path);
    }

    // The car model folder from the player profile's "Vehicle File", e.g.
    // ...\Installed\Vehicles\Porsche_992_GT3_Cup_2022\1.22gtc\X.VEH ->
    // "Porsche_992_GT3_Cup_2022". Empty if it cannot be found.
    std::string ReadVehicleFolder(const char* plrFileName)
    {
        char root[MAX_PATH];
        GameRoot(root, sizeof(root));
        const char* plr = (plrFileName && plrFileName[0]) ? plrFileName : "player";
        char path[MAX_PATH];
        sprintf_s(path, "%sUserData\\%s\\%s.JSON", root, plr, plr);

        // Shared open, so rF2 can still save its profile meanwhile (review F281).
        FILE* f = _fsopen(path, "rb", _SH_DENYNO);
        if (!f)
        {
            Log::Write("CarLayout: could not open '%s'", path);
            return std::string();
        }
        std::string text;
        char buf[8192];
        size_t got;
        while ((got = fread(buf, 1, sizeof(buf), f)) > 0)
            text.append(buf, got);
        fclose(f);

        const char* tag = "\"Vehicle File\":\"";
        const size_t at = text.find(tag);
        if (at == std::string::npos)
            return std::string();
        const size_t start = at + strlen(tag);
        const size_t end = text.find('"', start);
        if (end == std::string::npos)
            return std::string();
        // JSON escapes each backslash; reduce to one per separator.
        std::string file;
        for (size_t i = start; i < end; ++i)
        {
            if (text[i] == '\\' && i + 1 < end && text[i + 1] == '\\')
                ++i;
            file += text[i];
        }
        std::string lower = file;
        for (char& c : lower) c = static_cast<char>(tolower(static_cast<unsigned char>(c)));
        const char* marker = "\\vehicles\\";
        const size_t v = lower.find(marker);
        if (v == std::string::npos)
            return std::string();
        const size_t fStart = v + strlen(marker);
        const size_t fEnd = file.find('\\', fStart);
        return file.substr(fStart, fEnd == std::string::npos ? std::string::npos : fEnd - fStart);
    }

    // INI section names cannot hold ']' and keys cannot hold '='.
    std::string Sanitise(const std::string& s)
    {
        std::string out = s;
        for (char& c : out)
            if (c == '[' || c == ']' || c == '=' || c == ';' || c == '\r' || c == '\n') c = '_';
        return out;
    }

    void Snapshot(std::vector<float>& out)
    {
        out.resize(kValueCount);
        for (int i = 0; i < kFloatCount; ++i)
            out[i] = *kFloats[i].value;
        for (int i = 0; i < kIntCount; ++i)
            out[kFloatCount + i] = static_cast<float>(*kInts[i].value);
        for (int e = 0; e < Shortcuts::ElementCount; ++e)
            out[kFloatCount + kIntCount + e] = Shortcuts::Toggled(static_cast<Shortcuts::Element>(e)) ? 1.0f : 0.0f;
        for (int b = 0; b < kBoolCount; ++b)
            out[kBoolAt + b] = *kBools[b].value ? 1.0f : 0.0f;
    }

    void ItemKey(int i, char* out, size_t outSize)
    {
        if (i < kFloatCount)
            sprintf_s(out, outSize, "%s.%s", kFloats[i].section, kFloats[i].key);
        else if (i < kFloatCount + kIntCount)
            sprintf_s(out, outSize, "%s.%s", kInts[i - kFloatCount].section, kInts[i - kFloatCount].key);
        else if (i >= kBoolAt)
            sprintf_s(out, outSize, "%s.%s", kBools[i - kBoolAt].section, kBools[i - kBoolAt].key);
        else
            sprintf_s(out, outSize, "Shortcuts.%s", Shortcuts::IniKey(static_cast<Shortcuts::Element>(i - kFloatCount - kIntCount)));
    }

    void ItemNames(std::vector<std::string>& names)
    {
        names.resize(kValueCount);
        for (int i = 0; i < kValueCount; ++i)
        {
            char k[96];
            ItemKey(i, k, sizeof(k));
            names[i] = k;
        }
    }

    // Writes a car's whole section in ONE file write (WritePrivateProfile-
    // Section). It used to be one WritePrivateProfileString per changed
    // value, each rereading and rewriting the whole layouts file -- ~120 of
    // them for a new car. That call replaces the section, so every value is
    // written, and any line already there that this build does not know (a
    // key from another version) is carried over as it was. Caller holds
    // g_fileLock; never called with g_lock held. False if the write failed,
    // so the caller keeps the layout dirty and retries (review F422).
    bool SaveSection(const std::string& key, const std::vector<float>& now)
    {
        if (static_cast<int>(now.size()) != kValueCount)
            return false;
        char path[MAX_PATH];
        LayoutsPath(path, sizeof(path));
        std::vector<std::string> names;
        ItemNames(names);

        std::string block;
        block.reserve(static_cast<size_t>(kValueCount) * 48);
        for (int i = 0; i < kValueCount; ++i)
        {
            char v[32];
            sprintf_s(v, "%.4f", now[i]);
            block += names[i];
            block += '=';
            block += v;
            block += '\0';
        }
        std::vector<char> old(64 * 1024);
        if (GetPrivateProfileSectionA(key.c_str(), old.data(), static_cast<DWORD>(old.size()), path) > 0)
        {
            for (const char* line = old.data(); *line; line += strlen(line) + 1)
            {
                const char* eq = strchr(line, '=');
                const std::string name = eq ? std::string(line, eq - line) : std::string(line);
                bool ours = name == "LayoutBuild";
                for (const std::string& n : names)
                    if (n == name) { ours = true; break; }
                if (!ours)
                {
                    block += line;
                    block += '\0';
                }
            }
        }
        // The build that saved it. A layout from another build is loaded as it
        // is and only saved again with the new number (user, 2026-12-22: no
        // reset after an update; from 2026-12-20 until then it was tiled afresh).
        block += "LayoutBuild=" RF2RO_VERSION;
        block += '\0';
        block += '\0';   // the list ends with an empty string
        if (!WritePrivateProfileSectionA(key.c_str(), block.c_str(), path))
        {
            Log::Write("CarLayout: could not save [%s] (error %lu) -- will retry", key.c_str(), GetLastError());
            return false;
        }
        return true;
    }

    // Keeps 'vals' as the state before the first new car (kBoxesBefore), once.
    // Caller holds g_fileLock; worker or Persist thread.
    void SaveBoxesBefore(const std::vector<float>& vals)
    {
        if (static_cast<int>(vals.size()) != kValueCount) return;
        char path[MAX_PATH], buf[1024];
        LayoutsPath(path, sizeof(path));
        if (GetPrivateProfileSectionA(kBoxesBefore, buf, sizeof(buf), path) > 0) return;
        std::string block;
        for (int i = kBoolAt; i < kValueCount; ++i)
        {
            char k[96];
            ItemKey(i, k, sizeof(k));
            block += k;
            block += vals[i] > 0.5f ? "=1" : "=0";
            block += '\0';
        }
        block += '\0';
        WritePrivateProfileSectionA(kBoxesBefore, block.c_str(), path);
    }

    // Reads a car's whole section in ONE file read (GetPrivateProfileSection)
    // and matches it to the value list. It used to be one
    // GetPrivateProfileString per value -- dozens of re-opens and re-parses
    // of the file, on the render thread, at every car change.
    bool ReadSection(const std::string& key, std::vector<float>& vals, std::vector<char>& have)
    {
        vals.assign(kValueCount, 0.0f);
        have.assign(kValueCount, 0);
        char path[MAX_PATH];
        LayoutsPath(path, sizeof(path));
        std::vector<char> buf(64 * 1024);
        const DWORD got = GetPrivateProfileSectionA(key.c_str(), buf.data(), static_cast<DWORD>(buf.size()), path);
        if (got == 0)
            return false;
        std::vector<std::string> names;
        ItemNames(names);
        for (const char* line = buf.data(); *line; line += strlen(line) + 1)
        {
            const char* eq = strchr(line, '=');
            if (!eq) continue;
            const std::string name(line, eq - line);
            for (int i = 0; i < kValueCount; ++i)
                if (names[i] == name) { vals[i] = static_cast<float>(atof(eq + 1)); have[i] = 1; break; }
        }
        // Saved before these boxes were per car, see kBoxesBefore.
        for (int i = kBoolAt; i < kValueCount; ++i)
        {
            if (have[i]) continue;
            const UINT v = GetPrivateProfileIntA(kBoxesBefore, names[i].c_str(), 2, path);
            if (v > 1) break;   // no new car yet: they stay as they are now
            vals[i] = static_cast<float>(v);
            have[i] = 1;
        }
        return true;
    }

    // Puts a car's saved layout live, and into the main INI so it is also
    // what loads next time (queued writes). Values the section lacks are left
    // as they are. Render thread.
    void ApplyValues(const std::vector<float>& vals, const std::vector<char>& have)
    {
        for (int i = 0; i < kValueCount; ++i)
        {
            if (!have[i]) continue;
            const float value = vals[i];
            // Hand-edited or blank entries (atof gives 0): never put a
            // non-number, a scale of 0 or less, or an out-of-range cover box
            // value live, nor into the main INI (review F410).
            if (!std::isfinite(value)) continue;
            if (i < kFloatCount)
            {
                const char* k = kFloats[i].key;
                const size_t kl = strlen(k);
                if (kl >= 5 && strcmp(k + kl - 5, "Scale") == 0 && value <= 0.0f) continue;
                if (strcmp(kFloats[i].section, "PedalTrace") == 0 && (strcmp(k, "WidthFraction") == 0 || strcmp(k, "HeightFraction") == 0)
                    && (value < 0.02f || value > 1.0f)) continue;
                if (strcmp(kFloats[i].section, "CoverBox") == 0
                    && (strcmp(k, "Grey") == 0 || strcmp(k, "Alpha") == 0) && (value < 0.0f || value > 1.0f)) continue;
                if (*kFloats[i].value != value)
                {
                    *kFloats[i].value = value;
                    Config::WriteFloat(kFloats[i].section, kFloats[i].key, value);
                }
            }
            else if (i < kFloatCount + kIntCount)
            {
                const IntItem& it = kInts[i - kFloatCount];
                const int iv = static_cast<int>(floorf(value + 0.5f));
                if (it.value == &g_coverBoxConfig.count && (iv < 0 || iv > CoverBoxConfig::kMaxBoxes)) continue;
                if (it.value == &g_pedalConfig.absTrace) { *it.value = iv != 0; continue; }   // only in the car's own section
                if (*it.value != iv)
                {
                    *it.value = iv;
                    Config::WriteFloat(it.section, it.key, static_cast<float>(iv));
                }
            }
            else if (i >= kBoolAt)
            {
                const BoolItem& it = kBools[i - kBoolAt];
                const bool on = value > 0.5f;
                if (*it.value != on)
                {
                    *it.value = on;
                    Config::WriteBool(it.section, it.key, on);
                }
            }
            else
            {
                Shortcuts::SetVisible(static_cast<Shortcuts::Element>(i - kFloatCount - kIntCount), value > 0.5f);
            }
        }
    }

    // One layout for all numbers of a car (user, 2026-12-30): an entry name
    // without its number, "Porsche 992 Cup #27" -> "Porsche 992 Cup". Empty if
    // it starts with the number: what follows is a driver or a team.
    std::string WithoutNumber(const std::string& name)
    {
        size_t at = name.find('#');
        while (at != std::string::npos && !(at + 1 < name.size() && name[at + 1] >= '0' && name[at + 1] <= '9'))
            at = name.find('#', at + 1);
        if (at == std::string::npos) return name;
        while (at > 0 && (name[at - 1] == ' ' || name[at - 1] == '-' || name[at - 1] == '_')) --at;
        return name.substr(0, at);
    }

    // A car without a section under its key, whose layout was saved per number
    // before that: the section of the number in use now, else the newest of
    // the other numbers. Empty if there is none. Caller holds g_fileLock.
    std::string NumberedSection(const std::string& key)
    {
        char path[MAX_PATH], vk[128] = {};
        LayoutsPath(path, sizeof(path));
        VehicleKey::Get(vk, sizeof(vk));
        const std::string mine = "car:" + Sanitise(vk);
        // Not for a key from the player profile: the name can be the last car's.
        const bool byName = WithoutNumber(mine) == key || (mine.compare(0, 5, "car:#") == 0 && key.compare(0, 6, "class:") == 0);
        std::vector<char> buf(64 * 1024);
        const DWORD got = GetPrivateProfileSectionNamesA(buf.data(), static_cast<DWORD>(buf.size()), path);
        std::string found;
        for (const char* n = buf.data(); got && *n; n += strlen(n) + 1)
        {
            // Only the number in use for a key by class: others may be other cars.
            if (byName && _stricmp(n, mine.c_str()) == 0) return n;
            if (strncmp(n, "car:", 4) == 0 && WithoutNumber(n) == key) found = n;   // new sections go at the end
        }
        return found;
    }

    // When the player profile can't be trusted: the car model rF2's web
    // interface reported (VehicleKey, the key PB/fuel use), if
    // it belongs to this car's class; else "class:<class>" (2026-11-24). If
    // that name is only a number and a driver: the class, under a key of its
    // own, so that a layout saved for the number is found and taken over.
    std::string FallbackKey(const std::string& cls)
    {
        char vk[128] = {}, vkClass[64] = {};
        VehicleKey::Get(vk, sizeof(vk));
        VehicleKey::GetClass(vkClass, sizeof(vkClass));
        const std::string car = Sanitise(vk);
        if (!car.empty() && Sanitise(vkClass) == cls)
        {
            const std::string model = WithoutNumber(car);
            return model.empty() ? "class:" + cls + " (all numbers)" : "car:" + model;
        }
        return "class:" + cls;
    }

    // "car:<model folder>" when the profile can be trusted, else FallbackKey.
    std::string ResolveKey(const char* vehicleClass, const char* plrFileName)
    {
        const std::string cls = Sanitise(vehicleClass);
        const std::string folder = Sanitise(ReadVehicleFolder(plrFileName));
        if (folder.empty())
            return FallbackKey(cls);

        // Each model folder remembers the class it first came with. A
        // different class now means the profile still names the previous car.
        char path[MAX_PATH];
        LayoutsPath(path, sizeof(path));
        char seen[64] = {};
        GetPrivateProfileStringA("_ModelClass", folder.c_str(), "", seen, sizeof(seen), path);
        if (seen[0] == 0)
            WritePrivateProfileStringA("_ModelClass", folder.c_str(), cls.c_str(), path);
        else if (cls != seen)
        {
            Log::Write("CarLayout: profile names '%s' (class %s) but the car is class %s -- using the class",
                       folder.c_str(), seen, cls.c_str());
            return FallbackKey(cls);
        }
        return "car:" + folder;
    }
}

namespace
{
    // A car change does its file work (reading the player profile, saving
    // the old car's section, reading the new one) on a worker thread; the
    // render thread only starts it and applies the result. It used to all
    // run on the render thread, a hitch of tens of ms per car change.
    SRWLOCK g_fileLock = SRWLOCK_INIT;   // the layouts file: worker vs FlushIfDirty
    // Touched only by the render thread (Poll), and by the worker while it
    // runs; Poll reads the results only once the thread has exited.
    struct Job
    {
        HANDLE thread = nullptr;
        // in
        std::string vehicleName, vehicleClass, plr, prevKey;
        std::vector<float> now, prevSaved;
        std::vector<float> before;   // before a reset switched every box on; empty = none
        // out
        std::string key;
        bool same = false, known = false, stale = false;
        bool prevSaveFailed = false, newSaveOk = false;
        std::vector<float> vals;
        std::vector<char> have;
    } g_job;

    // An exception must not leave a thread: std::terminate would take the
    // game down (review F271). The real body is JobProcBody below.
    DWORD JobProcBody(LPVOID param);
    DWORD WINAPI JobProc(LPVOID param)
    {
        try { return JobProcBody(param); }
        catch (...) { return 0; }
    }

    DWORD JobProcBody(LPVOID)
    {
        AcquireSRWLockExclusive(&g_fileLock);
        g_job.key = ResolveKey(g_job.vehicleClass.c_str(), g_job.plr.c_str());
        g_job.same = g_job.key == g_job.prevKey;
        if (!g_job.same)
        {
            // The car being left keeps what was on screen for it (unless
            // nothing changed since it was last saved).
            g_job.prevSaveFailed = !g_job.prevKey.empty() && g_job.now != g_job.prevSaved
                                   && !SaveSection(g_job.prevKey, g_job.now);
            if (!g_job.before.empty()) SaveBoxesBefore(g_job.before);
            g_job.known = ReadSection(g_job.key, g_job.vals, g_job.have);
            if (!g_job.known)
            {
                // Saved under the new key by the next pass: LayoutBuild is not
                // there yet, so it counts as stale below.
                const std::string old = NumberedSection(g_job.key);
                g_job.known = !old.empty() && ReadSection(old, g_job.vals, g_job.have);
                if (g_job.known) Log::Write("CarLayout: [%s] starts from [%s]", g_job.key.c_str(), old.c_str());
            }
            g_job.stale = false;
            if (g_job.known)
            {
                char path[MAX_PATH], built[32] = {};
                LayoutsPath(path, sizeof(path));
                GetPrivateProfileStringA(g_job.key.c_str(), "LayoutBuild", "", built, sizeof(built), path);
                if (strcmp(built, RF2RO_VERSION) != 0)
                    g_job.stale = true;   // loaded as it is (user, 2026-12-22: no reset after a new build)
            }
            else
            {
                if (g_layoutConfig.newCarTiled) SaveBoxesBefore(g_job.now);
                g_job.newSaveOk = SaveSection(g_job.key, g_job.now); // a new car starts from the current layout
            }
        }
        ReleaseSRWLockExclusive(&g_fileLock);
        return 0;
    }
}

void CarLayout::OnScoring(const ScoringInfoV01& info)
{
    if (!info.mVehicle)
        return;
    for (long i = 0; i < info.mNumVehicles; ++i)
    {
        const VehicleScoringInfoV01& v = info.mVehicle[i];
        if (!v.mIsPlayer)
            continue;
        AcquireSRWLockExclusive(&g_lock);
        // sizeof-1: strncpy_s keeps at most that many, so a full-length name
        // compared whole looked "changed" on every tick (review F172).
        if (strncmp(g_vehicleName, v.mVehicleName, sizeof(g_vehicleName) - 1) != 0
            || strncmp(g_vehicleClass, v.mVehicleClass, sizeof(g_vehicleClass) - 1) != 0)
        {
            strncpy_s(g_vehicleName, v.mVehicleName, _TRUNCATE);
            strncpy_s(g_vehicleClass, v.mVehicleClass, _TRUNCATE);
            strncpy_s(g_plrFileName, info.mPlrFileName, _TRUNCATE);
            g_carChanged = true;
        }
        ReleaseSRWLockExclusive(&g_lock);
        return;
    }
}

namespace
{
    // ------------------------------------------- the HUD layouts window
    // Opened from the shortcut list (user, 2026-12-20): reset to tiled, or
    // copy any saved layout onto the car being driven.
    std::atomic<bool> g_chooserWanted{ false };
    std::vector<std::string> g_chooserKeys;   // render thread only
    std::vector<float> g_beforeReset;         // set under g_lock; for the next car change's worker or save

    bool AtBuiltIn(const float* v)
    {
        for (const Config::Setting& st : Config::Settings())
            if (st.value == v) return fabsf(*v - st.def) < 0.0001f;
        return false;
    }

    // "car:Porsche..." -> "Porsche...", for the messages.
    const char* CarName(const std::string& key)
    {
        const size_t colon = key.find(':');
        return key.c_str() + (colon == std::string::npos ? 0 : colon + 1);
    }

    void OnChoose(int a)
    {
        char msg[160];
        if (a == 0)
        {
            AcquireSRWLockExclusive(&g_lock);
            if (g_beforeReset.empty()) Snapshot(g_beforeReset);
            ReleaseSRWLockExclusive(&g_lock);
            Shortcuts::ShowAllPanels();
            Layout::RequestTile();
            strcpy_s(msg, "HUD layout reset: every box on -- close what you do not want");
            Log::Write("CarLayout: reset to tiled from the layouts window");
        }
        else
        {
            if (a < 1 || a > static_cast<int>(g_chooserKeys.size())) return;
            const std::string key = g_chooserKeys[a - 1];
            std::vector<float> vals;
            std::vector<char> have;
            AcquireSRWLockExclusive(&g_fileLock);
            const bool ok = ReadSection(key, vals, have);
            ReleaseSRWLockExclusive(&g_fileLock);
            if (!ok) return;
            // An older layout picked right after a reset: kBoxesBefore may not be written yet.
            for (int i = kBoolAt; i < kValueCount && !g_beforeReset.empty(); ++i)
                if (!have[i]) { vals[i] = g_beforeReset[i]; have[i] = 1; }
            Layout::StopTiling();
            AcquireSRWLockExclusive(&g_lock);
            // The boxes of another car, not its strategy targets or ABS trace.
            if (key != g_currentKey)
                for (int i = 0; i < kFloatCount + kIntCount; ++i)
                {
                    const void* v = i < kFloatCount ? static_cast<const void*>(kFloats[i].value) : kInts[i - kFloatCount].value;
                    if (v == &g_fuelSaveConfig.stintMinutes || v == &g_tyreSaveConfig.targetMinutes
                        || v == &g_tyreSaveConfig.targetWearPercent || v == &g_pedalConfig.absTrace) have[i] = 0;
                }
            ApplyValues(vals, have);   // g_saved is left alone: saved for this car by the next pass
            ReleaseSRWLockExclusive(&g_lock);
            _snprintf_s(msg, sizeof(msg), _TRUNCATE, "HUD layout of %s now used for this car", CarName(key));
            Log::Write("CarLayout: layout [%s] copied from the layouts window", key.c_str());
        }
        Shortcuts::ShowMessage(msg, 5.0);
    }

    void OpenChooser()
    {
        char path[MAX_PATH];
        LayoutsPath(path, sizeof(path));
        std::vector<char> buf(64 * 1024);
        AcquireSRWLockExclusive(&g_fileLock);
        const DWORD got = GetPrivateProfileSectionNamesA(buf.data(), static_cast<DWORD>(buf.size()), path);
        ReleaseSRWLockExclusive(&g_fileLock);
        AcquireSRWLockShared(&g_lock);
        const std::string current = g_currentKey;
        ReleaseSRWLockShared(&g_lock);
        g_chooserKeys.clear();
        std::vector<SettingsBox::ListItem> items;
        items.push_back({ "Reset to tiled (every box on, side by side)", 0 });
        items.push_back({ "Use a saved layout for this car", -1 });
        for (const char* n = buf.data(); got && *n; n += strlen(n) + 1)
        {
            if (n[0] == '_') continue;   // [_ModelClass] and the like
            g_chooserKeys.push_back(n);
            std::string label = n;
            if (label.compare(0, 4, "car:") == 0) label.erase(0, 4);
            else if (label.compare(0, 6, "class:") == 0) label = "class " + label.substr(6);
            if (current == n) label += "   (this car)";
            items.push_back({ label, static_cast<int>(g_chooserKeys.size()) });
        }
        if (!Layout::Active()) Layout::Toggle();   // the window needs the mouse of layout mode
        Layout::SwallowClick();   // the click on the list row must not also open a box's settings
        SettingsBox::OpenList("HUD layouts", items, &OnChoose, "Click a row: the layout is used for the car you are in, and saved for it.");
    }
}

void CarLayout::RequestChooser() { g_chooserWanted = true; }

void CarLayout::Poll()
{
    if (g_chooserWanted.exchange(false)) OpenChooser();
    if (!g_job.thread)
    {
        char vehicleName[64], vehicleClass[32], plrFileName[64];
        // The web-interface car name can arrive up to ~3 s after the car
        // change; a layout that fell back to the class then re-resolves.
        char vk[128] = {};
        VehicleKey::Get(vk, sizeof(vk));
        const bool vkChanged = g_lastVehicleKey != vk;
        if (vkChanged) g_lastVehicleKey = vk;
        AcquireSRWLockExclusive(&g_lock);
        const std::string current = g_currentKey;
        const bool changed = g_carChanged
                             || (vkChanged && g_currentKey.compare(0, 6, "class:") == 0);
        g_carChanged = false;
        strcpy_s(vehicleName, g_vehicleName);
        strcpy_s(vehicleClass, g_vehicleClass);
        strcpy_s(plrFileName, g_plrFileName);
        // A blank class (some mods) falls back to the entry name, as
        // VehicleKey does; with neither, no layout is live, so edits are not
        // saved into the previous car's section (review F172).
        if (changed && !vehicleClass[0] && !vehicleName[0])
            g_currentKey.clear();
        if (changed && (vehicleClass[0] || vehicleName[0]))
        {
            g_job.vehicleName = vehicleName;
            g_job.vehicleClass = vehicleClass[0] ? vehicleClass : vehicleName;
            g_job.plr = plrFileName;
            g_job.prevKey = g_currentKey;
            g_job.prevSaveFailed = g_job.newSaveOk = false;
            Snapshot(g_job.now);
            g_job.prevSaved = g_saved;
            g_job.before = g_beforeReset;
            g_job.thread = CreateThread(nullptr, 0, JobProc, nullptr, 0, nullptr);
            MakeThreadEfficient(g_job.thread);
            g_jobBusy = g_job.thread != nullptr;
        }
        ReleaseSRWLockExclusive(&g_lock);
        // Only logged: does the player profile really name the previous car
        // for a while? Checked once the web interface has had its ~3 s.
        if (changed)
            g_keyCheckAtMs = GetTickCount64() + 6000;
        else if (g_keyCheckAtMs && GetTickCount64() >= g_keyCheckAtMs)
        {
            g_keyCheckAtMs = 0;
            char vkClass[64] = {};
            VehicleKey::GetClass(vkClass, sizeof(vkClass));
            // Not when it is just the entry name (no answer), or cut short.
            if (current.compare(0, 4, "car:") == 0 && strcmp(vkClass, vehicleClass) == 0 && strcmp(vk, vehicleName) != 0
                && _strnicmp(current.c_str() + 4, Sanitise(vk).c_str(), 63) != 0)
                Log::Write("CarLayout: layout [%s] is in use, but rF2's web interface says '%s' is the car '%s' -- late player profile?",
                           current.c_str(), vehicleName, vk);
        }
        return;
    }
    // Polled, never waited for: a thread's exit can sit behind the loader
    // lock for a while during a session load, and an INFINITE wait here was
    // the frame waiting with it. The results are used once it has exited.
    if (WaitForSingleObject(g_job.thread, 0) != WAIT_OBJECT_0)
        return;                         // still working
    CloseHandle(g_job.thread);
    g_job.thread = nullptr;
    if (g_job.same)
    {
        AcquireSRWLockExclusive(&g_lock);
        g_jobBusy = false;
        ReleaseSRWLockExclusive(&g_lock);
        return;
    }

    const std::string key = g_job.key;
    const bool known = g_job.known;
    const char* vehicleName = g_job.vehicleName.c_str();
    const char* vehicleClass = g_job.vehicleClass.c_str();
    AcquireSRWLockExclusive(&g_lock);
    if (g_job.prevSaveFailed)
    {
        g_retryKey = g_job.prevKey;
        g_retryVals = g_job.now;
    }
    // Edits made while the worker ran (review F423): g_job.now is what the
    // worker saw, so any value that differs now was changed meanwhile.
    std::vector<float> live;
    Snapshot(live);
    const int n = static_cast<int>(g_job.now.size()) < kValueCount ? static_cast<int>(g_job.now.size()) : kValueCount;
    // ABS in the pedal trace is on for a car with nothing saved about it,
    // not carried over from the last car.
    const int absAt = kFloatCount + kIntCount - 1;   // last of kInts
    if ((!known || !g_job.have[absAt]) && absAt < n && live[absAt] == g_job.now[absAt])
        g_pedalConfig.absTrace = 1;
    if (known)
    {
        // Keep those edits instead of overwriting them with the saved
        // layout, and leave them dirty so the next pass saves them.
        std::vector<char> have = g_job.have;
        for (int i = 0; i < n; ++i)
            if (live[i] != g_job.now[i]) have[i] = 0;
        ApplyValues(g_job.vals, have);
        Snapshot(g_saved);
        for (int i = 0; i < n; ++i)
            if (live[i] != g_job.now[i] && g_job.have[i]) g_saved[i] = g_job.vals[i];
        if (g_job.stale) g_saved.clear();   // saved again, with this build's boxes and number
    }
    else if (g_job.newSaveOk)
        g_saved = g_job.now;   // what the file holds; later edits stay dirty
    else
        g_saved.clear();       // not saved: dirty, retried by the next pass
    g_currentKey = key;
    g_jobBusy = false;
    ReleaseSRWLockExclusive(&g_lock);

    Log::Write("CarLayout: '%s' (%s) -> layout [%s]%s", vehicleName, vehicleClass, key.c_str(),
               known ? "" : " (new)");
    if (known && g_job.stale) Log::Write("CarLayout: that layout was saved by an older build; kept");
    // Say so on screen, with a reminder that what is set up now sticks to
    // this car (review F303). _TRUNCATE: a long mod folder
    // name overflowed sprintf_s, which kills the game (review F171).
    const char* carName = CarName(key);
    // Short: a longer message is drawn smaller.
    char msg[160];
    Layout::StopTiling();
    // Boxes this car's layout has never had: said by name, and moved if they
    // are on top of another one.
    std::string added, all;
    int more = 0;
    for (int i = 0; known && i < kFloatCount; ++i)
    {
        if (g_job.have[i] || !kFloats[i].box) continue;
        // The last lap notice is up for a few seconds only: it stays put.
        // So does one the user has placed in another car (user: layouts are never
        // moved by an update): only a box still at its built-in place moves.
        if (kFloats[i].value != &g_lastLapConfig.centerXFraction && AtBuiltIn(kFloats[i].value)) Layout::PlaceNew(kFloats[i].value);
        all += (all.empty() ? "" : ", ") + std::string(kFloats[i].box);
        if (added.size() < 40) added += (added.empty() ? "" : ", ") + std::string(kFloats[i].box);
        else ++more;
    }
    if (more) added += " +" + std::to_string(more) + " more";
    if (!added.empty())
    {
        Log::Write("CarLayout: boxes new since that layout was saved: %s", all.c_str());
        _snprintf_s(msg, sizeof(msg), _TRUNCATE, "HUD layout loaded. New boxes: %s", added.c_str());
    }
    else if (known)
        _snprintf_s(msg, sizeof(msg), _TRUNCATE, "%s: saved HUD layout loaded", carName);
    else if (g_layoutConfig.newCarTiled)
    {
        // Every box on, side by side: easy to pick apart.
        Shortcuts::ShowAllPanels();
        Layout::RequestTile();
        _snprintf_s(msg, sizeof(msg), _TRUNCATE, "New car: %s -- all boxes on, arrange them in layout mode", carName);
    }
    else
        _snprintf_s(msg, sizeof(msg), _TRUNCATE, "New car: %s -- HUD layout now saved per car", carName);
    Shortcuts::ShowMessage(msg, 6.0);
}

void CarLayout::FlushIfDirty()
{
    // Persist thread. Copy what to save under g_lock (which Poll takes every
    // frame), then write with it released -- holding it across the file
    // write would make that frame wait for the disk.
    //
    // g_fileLock is taken first and held to the end: a car-change worker
    // started after the copy then waits for this write, and its own, newer
    // copy of the same car lands on top rather than under it. (Lock order is
    // always g_fileLock, then g_lock; Poll and the worker each take only one.)
    AcquireSRWLockExclusive(&g_fileLock);
    std::string key;
    std::vector<float> now;
    std::string retryKey;
    std::vector<float> retryVals;
    std::vector<float> before;
    AcquireSRWLockExclusive(&g_lock);
    before = g_beforeReset;
    if (!g_jobBusy && !g_retryKey.empty())
    {
        retryKey.swap(g_retryKey);
        retryVals.swap(g_retryVals);
    }
    if (!g_currentKey.empty() && !g_jobBusy)
    {
        Snapshot(now);
        if (now != g_saved)
            key = g_currentKey;
    }
    ReleaseSRWLockExclusive(&g_lock);
    if (!before.empty()) SaveBoxesBefore(before);   // also when the game closes before another car change
    // The car left earlier whose save failed (review F422). If it fails
    // again, keep it for the next pass unless a newer failure replaced it.
    if (!retryKey.empty() && retryKey != key && !SaveSection(retryKey, retryVals))
    {
        AcquireSRWLockExclusive(&g_lock);
        if (g_retryKey.empty())
        {
            g_retryKey.swap(retryKey);
            g_retryVals.swap(retryVals);
        }
        ReleaseSRWLockExclusive(&g_lock);
    }
    if (key.empty())
    {
        ReleaseSRWLockExclusive(&g_fileLock);
        return;
    }
    const bool ok = SaveSection(key, now);
    ReleaseSRWLockExclusive(&g_fileLock);

    // Only remember it as saved if it was written, that car is still the
    // live one and no car change has started since (which takes over
    // g_saved itself). A failed save stays dirty and is retried (review F422).
    AcquireSRWLockExclusive(&g_lock);
    if (ok && !g_jobBusy && g_currentKey == key)
        g_saved.swap(now);
    ReleaseSRWLockExclusive(&g_lock);
}

void CarLayout::Shutdown()
{
    // Called after the Present hook is removed, so Poll no longer touches
    // the handle; the worker saves its own sections, so just let it finish.
    if (g_job.thread)
        WaitOrPin(g_job.thread, 3000, "CarLayout");
}
