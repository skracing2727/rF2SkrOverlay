// See ButtonLog.h.
#include "ButtonLog.h"
#include "Config.h"
#include "Layout.h"
#include "Renderer.h"
#include <algorithm>
#include <cstdio>
#include <cstring>
#include <vector>

namespace
{
    // rF2's binding for a wheel button: [device, code] with device = the
    // number N of "Device Name N" (1-based) and code = button + 31
    // (confirmed on a real wheel: button 23 = code 54). Codes below 32 are axes.
    const int kButtonCodeOffset = 31;

    struct Binding { GUID device; int button; std::string names; bool shift; };

    struct Line
    {
        int button = 0;
        int count = 0;
        ULONGLONG lastMs = 0;
        char text[96] = "";
        bool bound = false;
    };
    const int kMaxLines = 10;

    SRWLOCK g_lock = SRWLOCK_INIT;
    std::vector<Binding> g_bindings;       // under g_lock (written on the input thread)
    std::vector<GUID> g_rf2Devices;        // the controllers rF2's file names, under g_lock
    Line g_lines[kMaxLines];               // newest first, under g_lock
    int g_lineCount = 0;

    bool ParseGuid(const char* s, GUID& out)
    {
        unsigned long d1 = 0;
        unsigned int d2 = 0, d3 = 0, b[8] = {};
        if (sscanf_s(s, "%8lx-%4x-%4x-%2x%2x-%2x%2x%2x%2x%2x%2x", &d1, &d2, &d3,
                     &b[0], &b[1], &b[2], &b[3], &b[4], &b[5], &b[6], &b[7]) != 11)
            return false;
        out.Data1 = d1;
        out.Data2 = static_cast<unsigned short>(d2);
        out.Data3 = static_cast<unsigned short>(d3);
        for (int i = 0; i < 8; ++i) out.Data4[i] = static_cast<unsigned char>(b[i]);
        return true;
    }

    // Is button 'b' in [ButtonLog] IgnoreButtons ("12, 13, 40")?
    bool Ignored(int b)
    {
        const char* p = g_buttonLogConfig.ignoreButtons;
        while (*p)
        {
            while (*p && (*p < '0' || *p > '9')) ++p;
            if (!*p) break;
            int v = 0;
            while (*p >= '0' && *p <= '9') v = v * 10 + (*p++ - '0');
            if (v == b) return true;
        }
        return false;
    }
}

bool ButtonLog::Wanted()
{
    return g_buttonLogConfig.enabled;
}

void ButtonLog::OnControllerJson(const std::string& j)
{
    // "Device Name N":"<name>=#<vidpid>#<instance GUID>"
    GUID dev[17] = {};
    bool haveDev[17] = {};
    for (int n = 1; n <= 16; ++n)
    {
        char key[32];
        sprintf_s(key, "\"Device Name %d\":\"", n);
        size_t at = j.find(key);
        if (at == std::string::npos) continue;
        at += strlen(key);
        const size_t end = j.find('"', at);
        if (end == std::string::npos) continue;
        const std::string v = j.substr(at, end - at);
        const size_t hash = v.rfind('#');
        if (hash == std::string::npos) continue;
        haveDev[n] = ParseGuid(v.c_str() + hash + 1, dev[n]);
    }

    std::vector<Binding> list;
    const std::string tag = "Control - ";
    for (size_t at = j.find(tag); at != std::string::npos; at = j.find(tag, at + 1))
    {
        const size_t nameStart = at + tag.size();
        const size_t nameEnd = j.find('"', nameStart);
        if (nameEnd == std::string::npos) break;
        const size_t br = j.find('[', nameEnd);
        if (br == std::string::npos || br - nameEnd > 8) continue;
        int d = -1, code = -1;
        if (sscanf_s(j.c_str() + br + 1, " %d , %d", &d, &code) != 2) continue;
        if (d < 1 || d > 16 || !haveDev[d] || code <= kButtonCodeOffset) continue;
        const std::string name = j.substr(nameStart, nameEnd - nameStart);
        const int button = code - kButtonCodeOffset;
        const bool shift = name == "Shift Up" || name == "Shift Down" || name == "Alt Shift Up" || name == "Alt Shift Down";
        bool merged = false;
        for (Binding& b : list)
            if (b.button == button && IsEqualGUID(b.device, dev[d]))
            {
                b.names += " / " + name;
                b.shift = b.shift || shift;
                merged = true;
                break;
            }
        if (!merged) list.push_back({ dev[d], button, name, shift });
    }
    std::vector<GUID> devs;
    for (int n = 1; n <= 16; ++n)
        if (haveDev[n]) devs.push_back(dev[n]);
    AcquireSRWLockExclusive(&g_lock);
    g_bindings.swap(list);
    g_rf2Devices.swap(devs);
    ReleaseSRWLockExclusive(&g_lock);
}

void ButtonLog::OnPress(const GUID& device, int button)
{
    const ButtonLogConfig& cfg = g_buttonLogConfig;
    if (!cfg.enabled || button < 1 || Ignored(button)) return;
    const ULONGLONG nowMs = GetTickCount64();
    const ULONGLONG holdMs = static_cast<ULONGLONG>((cfg.visibleSeconds > 0.5f ? cfg.visibleSeconds : 0.5f) * 1000.0f);
    AcquireSRWLockExclusive(&g_lock);
    const Binding* bind = nullptr;
    for (const Binding& b : g_bindings)
        if (b.button == button && IsEqualGUID(b.device, device)) { bind = &b; break; }
    // A controller rF2's file does not name (its id written differently):
    // matched on the button number alone rather than called "not bound".
    if (!bind)
    {
        bool known = false;
        for (const GUID& g : g_rf2Devices)
            if (IsEqualGUID(g, device)) { known = true; break; }
        if (!known)
            for (const Binding& b : g_bindings)
                if (b.button == button) { bind = &b; break; }
    }
    if (bind && bind->shift && cfg.ignoreShifts)
    {
        ReleaseSRWLockExclusive(&g_lock);
        return;
    }
    // Same button while its line is still up: counted on that line, which
    // becomes the newest again (index 0; drawn at the top).
    int at = -1;
    for (int i = 0; i < g_lineCount; ++i)
        if (g_lines[i].button == button && nowMs - g_lines[i].lastMs < holdMs) { at = i; break; }
    Line line;
    if (at >= 0)
    {
        line = g_lines[at];
        for (int i = at; i > 0; --i) g_lines[i] = g_lines[i - 1];
    }
    else
    {
        const int keep = (std::min)(g_lineCount, kMaxLines - 1);
        for (int i = keep; i > 0; --i) g_lines[i] = g_lines[i - 1];
        g_lineCount = keep + 1;
        line.button = button;
        line.count = 0;
        line.bound = bind != nullptr;
        if (bind) sprintf_s(line.text, "B%d  %s", button, bind->names.c_str());
        else sprintf_s(line.text, "B%d pressed - not bound", button);
    }
    ++line.count;
    line.lastMs = nowMs;
    g_lines[0] = line;
    ReleaseSRWLockExclusive(&g_lock);
}

void ButtonLog::Clear()
{
    AcquireSRWLockExclusive(&g_lock);
    g_lineCount = 0;
    ReleaseSRWLockExclusive(&g_lock);
}

bool ButtonLog::Draw(Renderer& renderer, int screenWidth, int screenHeight)
{
    ButtonLogConfig& cfg = g_buttonLogConfig;
    if (!cfg.enabled) return false;
    const bool preview = Layout::Preview();
    const int maxLines = (std::max)(1, (std::min)(kMaxLines, cfg.maxLines));
    const float holdS = cfg.visibleSeconds > 0.5f ? cfg.visibleSeconds : 0.5f;
    const float fadeS = 0.4f;
    const ULONGLONG nowMs = GetTickCount64();

    Line lines[kMaxLines];
    int n = 0;
    AcquireSRWLockShared(&g_lock);
    for (int i = 0; i < g_lineCount && n < maxLines; ++i)
        if ((nowMs - g_lines[i].lastMs) / 1000.0f < holdS + fadeS) lines[n++] = g_lines[i];
    ReleaseSRWLockShared(&g_lock);
    if (preview && n == 0)
    {
        const char* const sample[3] = { "B48  Traction Control Up", "B46  Bias Rearward", "B17 pressed - not bound" };
        for (int i = 0; i < 3 && n < maxLines; ++i)
        {
            strcpy_s(lines[n].text, sample[i]);
            lines[n].bound = i < 2;
            lines[n].count = i == 0 ? 3 : 1;
            lines[n].lastMs = nowMs;
            ++n;
        }
    }

    const float sc = static_cast<float>(screenHeight) / 2160.0f * (cfg.scale > 0.05f ? cfg.scale : 0.05f);
    const float textPx = 40.0f * sc;
    const float pad = 14.0f * sc;
    const float lineH = textPx * 1.25f;
    const float countW = renderer.MeasureText("  x88", textPx);
    const float textW = renderer.MeasureText("B128  Traction Control Slip Angle Down", textPx);
    const float halfW = (textW + countW) * 0.5f + pad;
    const float fullHalfH = (maxLines * lineH) * 0.5f + pad;
    const float cx = screenWidth * cfg.centerXFraction;
    const float cy = screenHeight * cfg.centerYFraction;
    // Registered at its full size (MaxLines lines); the lines fill it from the top.
    Layout::Register("Button log", "ButtonLog", "CenterXFraction", "CenterYFraction",
                     &cfg.centerXFraction, &cfg.centerYFraction, cx, cy, halfW, fullHalfH, &cfg.scale, "Scale");
    if (n == 0) return false;

    float boxA = 0.0f;
    float alpha[kMaxLines];
    for (int i = 0; i < n; ++i)
    {
        const float age = preview ? 0.0f : (nowMs - lines[i].lastMs) / 1000.0f;
        alpha[i] = age <= holdS ? 1.0f : (std::max)(0.0f, 1.0f - (age - holdS) / fadeS);
        boxA = (std::max)(boxA, alpha[i]);
    }
    const float top = cy - fullHalfH;
    const float halfH = (n * lineH) * 0.5f + pad;
    const Config::BoxStyle& bs = Config::Box("ButtonLog");
    const bool prevBg = renderer.TextBackgroundEnabled();
    renderer.SetTextBackground(false);
    renderer.AddFilledRoundedRect(cx, top + halfH, halfW, halfH, 8.0f * sc, 0.0f, bs.r, bs.g, bs.b, bs.a * boxA);
    const float left = cx - halfW + pad;
    const float maxTextW = textW;
    for (int i = 0; i < n; ++i)
    {
        const float y = top + pad + i * lineH + (lineH - textPx) * 0.5f;
        const float a = alpha[i];
        // Bound: white; not bound: amber, so a stray press stands out.
        const float r = 1.0f, g = lines[i].bound ? 1.0f : 0.75f, b = lines[i].bound ? 1.0f : 0.3f;
        float px = textPx;
        const float w = renderer.MeasureText(lines[i].text, textPx);
        if (w > maxTextW) px = textPx * (maxTextW / w);
        renderer.AddText(left, y + (textPx - px) * 0.5f, lines[i].text, px, r, g, b, a, Renderer::HAlign::Left);
        if (lines[i].count > 1)
        {
            char cnt[16];
            sprintf_s(cnt, "x%d", lines[i].count);
            renderer.AddText(cx + halfW - pad, y, cnt, textPx, 1.0f, 0.85f, 0.3f, a, Renderer::HAlign::Right);
        }
    }
    renderer.SetTextBackground(prevBg);
    return true;
}
