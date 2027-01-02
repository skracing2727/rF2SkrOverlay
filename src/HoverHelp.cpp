#include "HoverHelp.h"
#include "HoverHelpText.h"
#include "Renderer.h"
#include "Config.h"
#include "Layout.h"
#include "SettingsBox.h"
#include "Shortcuts.h"
#include <algorithm>
#include <cmath>
#include <cstring>
#include <string>
#include <vector>

namespace
{
    bool g_on = false;
    float g_mx = 0.0f, g_my = 0.0f;
    bool g_pressed = false;

    bool Same(const char* a, const char* b) { return _stricmp(a, b) == 0; }

    // The lists that all show the same names: the shortcut list, the wheel
    // menus and the knob box. They share the "@list" texts.
    bool IsList(const char* box)
    {
        return Same(box, "Shortcut list") || Same(box, "Wheel menu") || Same(box, "Knob setting")
            || Same(box, "Rotary list (left)") || Same(box, "Rotary list (right)");
    }
    // Boxes that come up over the others.
    bool IsOnTop(const char* box) { return IsList(box) || Same(box, "Quick chat"); }

    bool BoxIs(const HelpText& h, const char* box)
    {
        if (h.box[0] == '@') return IsList(box);
        // "Cover box" stands for Cover box 1 to 4.
        return Same(h.box, box) || (Same(h.box, "Cover box") && _strnicmp(box, "Cover box", 9) == 0);
    }

    bool Contains(const char* text, const char* part)
    {
        const size_t n = strlen(part);
        for (; *text; ++text) if (_strnicmp(text, part, n) == 0) return true;
        return false;
    }

    // See HoverHelpText.h for what the first character of a pattern means.
    bool Matches(const char* p, const char* text)
    {
        if (*p == '!' || *p == '^') ++p;
        while (*text == ' ') ++text;
        if (*p == '*') return Contains(text, p + 1);
        if (*p == '=') return Same(text, p + 1);
        return *p && _strnicmp(text, p, strlen(p)) == 0;
    }

    enum Where { kDirect, kRow, kColumn };
    const HelpText* Find(const char* box, const char* text, Where where)
    {
        for (const HelpText& h : kHelp)
        {
            if (!h.match[0] || !BoxIs(h, box)) continue;
            if (where == kRow && (h.match[0] == '!' || h.match[0] == '^')) continue;
            if (where == kColumn && h.match[0] != '^') continue;
            if (Matches(h.match, text)) return &h;
        }
        return nullptr;
    }
    const HelpText* General(const char* box)
    {
        for (const HelpText& h : kHelp) if (!h.match[0] && BoxIs(h, box)) return &h;
        return nullptr;
    }

    struct Box { const char* name = nullptr; float l = 0, t = 0, r = 0, b = 0; };
    // The box under the pointer: a list that is up, else the smallest one (the
    // one a drag in layout mode would take).
    Box BoxUnderPointer()
    {
        Box best;
        float bestSize = 0.0f;
        bool bestTop = false;
        for (int i = 0; i < Layout::RegisteredCount(); ++i)
        {
            const char* name; float cx, cy, hw, hh; bool seen;
            if (!Layout::Shown(i) || !Layout::GetRegistered(i, &name, &cx, &cy, &hw, &hh, &seen) || !name) continue;
            if (fabsf(g_mx - cx) > hw || fabsf(g_my - cy) > hh) continue;
            const bool top = IsOnTop(name);
            const float size = hw * hh;
            if (best.name && (bestTop != top ? bestTop : size >= bestSize)) continue;
            best.name = name; best.l = cx - hw; best.t = cy - hh; best.r = cx + hw; best.b = cy + hh;
            bestSize = size; bestTop = top;
        }
        return best;
    }

    typedef Renderer::Note Note;
    bool Inside(const Note& n, float x, float y) { return x >= n.x0 && x <= n.x1 && y >= n.y0 && y <= n.y1; }

    const HelpText* Look(Renderer& renderer)
    {
        if (const char* handle = Layout::HandleAt(g_mx, g_my))
            return General(handle);

        const std::vector<Note>& notes = renderer.Notes();
        const Box box = BoxUnderPointer();
        const bool top = box.name && IsOnTop(box.name);
        // Under a list that is up there may be other boxes: only what was drawn
        // in a top layer counts then.
        auto usable = [&](const Note& n) { return !top || n.layer > 0; };

        // The text itself; the last one drawn is on top.
        for (size_t i = notes.size(); i-- > 0;)
        {
            const Note& n = notes[i];
            if (n.area || !usable(n) || !Inside(n, g_mx, g_my)) continue;
            if (box.name)
                if (const HelpText* h = Find(box.name, n.text.c_str(), kDirect)) return h;
            if (!top)
                if (const HelpText* h = Find("", n.text.c_str(), kDirect)) return h;
        }
        // A marked area: the smallest.
        {
            const Note* best = nullptr;
            for (const Note& n : notes)
                if (n.area && usable(n) && Inside(n, g_mx, g_my)
                    && (!best || (n.x1 - n.x0) * (n.y1 - n.y0) <= (best->x1 - best->x0) * (best->y1 - best->y0))) best = &n;
            if (best && !top)
                if (const HelpText* h = General(best->text.c_str())) return h;
        }
        if (!box.name) return nullptr;
        // A value: the label left of it on the same line, and in a list (where
        // the key stands first) also right of it.
        const HelpText* found = nullptr;
        float nearest = 1e9f;
        for (const Note& n : notes)
        {
            if (n.area || !usable(n) || g_my < n.y0 || g_my > n.y1 || n.x0 < box.l || n.x1 > box.r + 1.0f) continue;
            const bool left = n.x0 <= g_mx;
            if (!left && !top) continue;
            const float d = left ? (std::max)(0.0f, g_mx - n.x1) : n.x0 - g_mx;
            if (d >= nearest) continue;
            if (const HelpText* h = Find(box.name, n.text.c_str(), kRow)) { found = h; nearest = d; }
        }
        if (found) return found;
        // A number in a grid: the heading above it.
        for (const Note& n : notes)
        {
            if (n.area || !usable(n) || n.y1 > g_my || n.y0 < box.t || n.x1 < box.l || n.x0 > box.r) continue;
            const float d = (g_my - n.y1) + (std::max)(0.0f, (std::max)(n.x0 - g_mx, g_mx - n.x1));
            if (d >= nearest) continue;
            if (const HelpText* h = Find(box.name, n.text.c_str(), kColumn)) { found = h; nearest = d; }
        }
        return found ? found : General(box.name);
    }

    bool EndsWith(const std::string& s, const char* tail)
    {
        const size_t n = strlen(tail);
        return s.size() >= n && s.compare(s.size() - n, n, tail) == 0;
    }

    // A row of the settings window: its own text, else what its kind of setting
    // does, else the INI file's comment.
    std::string SettingText(const std::string& section, const std::string& key)
    {
        const std::string id = section + "." + key;
        for (const SettingText_& s : kSettingHelp) if (id == s.id) return s.text;
        if (EndsWith(key, "XFraction") || EndsWith(key, "PosX")) return "Where the box sits across the screen: 0 is the left edge, 1 the right edge. Easier: drag the box.";
        if (EndsWith(key, "YFraction") || EndsWith(key, "PosY")) return "Where the box sits down the screen: 0 is the top edge, 1 the bottom edge. Easier: drag the box.";
        if (EndsWith(key, "Scale") && !EndsWith(key, "FullScale") && !EndsWith(key, "HeightScale"))
            return "Size of the whole box, text included. 1 is the normal size. Easier: drag a corner square of the box.";
        if (key == "Enabled") return "Shows or hides this box.";
        if (key.find("Background") != std::string::npos || key.find("Bg") != std::string::npos || key.find("BoxColor") != std::string::npos)
        {
            if (EndsWith(key, "Enabled")) return "Draws a background behind it.";
            if (key.find("Padding") != std::string::npos) return "Empty space between the contents and the edge of the background.";
            if (key.find("Corner") != std::string::npos) return "How round the corners of the background are.";
            return "Colour and opacity of the background behind this box.";
        }
        if (key.find("TextHeight") != std::string::npos || key.find("TextSize") != std::string::npos) return "Height of the text in this box.";
        if (key.find("Gap") != std::string::npos) return "Empty space between the parts of this box.";
        if (key.find("Padding") != std::string::npos) return "Empty space around the contents.";
        if (key.find("Alpha") != std::string::npos) return "How solid it is drawn: 0 is invisible, 1 is solid.";
        if (EndsWith(key, "R")) return "The colour this part is drawn in: red, green and blue, each from 0 to 1.";
        return Config::SettingHelp(section.c_str(), key.c_str());   // the comment in the INI file
    }

    // Breaks a text into lines no wider than 'width'.
    std::vector<std::string> Wrap(Renderer& r, const std::string& text, float px, float width)
    {
        std::vector<std::string> lines;
        std::string line;
        size_t at = 0;
        while (at < text.size())
        {
            size_t end = text.find(' ', at);
            if (end == std::string::npos) end = text.size();
            const std::string word = text.substr(at, end - at);
            at = end + 1;
            if (word.empty()) continue;
            const std::string longer = line.empty() ? word : line + " " + word;
            if (!line.empty() && r.MeasureText(longer.c_str(), px) > width) { lines.push_back(line); line = word; }
            else line = longer;
        }
        if (!line.empty()) lines.push_back(line);
        return lines;
    }
}

void HoverHelp::Begin(Renderer& renderer, HWND hwnd, int screenWidth, int screenHeight, bool allowed)
{
    g_on = allowed && g_layoutConfig.hoverHelp
        && Layout::CursorPosition(hwnd, screenWidth, screenHeight, g_mx, g_my, true);
    g_pressed = g_on && (GetAsyncKeyState(VK_LBUTTON) & 0x8000) != 0;
    renderer.SetNotes(g_on);
}

void HoverHelp::Draw(Renderer& renderer, int screenWidth, int screenHeight)
{
    static std::string s_title;      // what the pointer is on, and since when
    static ULONGLONG s_since = 0;
    if (!g_on || g_pressed || Layout::Moving()) { s_title.clear(); return; }

    std::string title, text;
    if (SettingsBox::OwnsMouse())
    {
        std::string label, section, key;
        if (SettingsBox::UnderMouse(label, section, key))
        {
            if (section.empty())
            {
                if (const HelpText* h = General(key.c_str())) { title = h->title; text = h->text; }
            }
            else { title = label; text = SettingText(section, key); }
        }
    }
    else if (const HelpText* h = Look(renderer))
    {
        title = h->title; text = h->text;
        if (!h->match[0] && Layout::Active() && h->box[0] != '#')
            text += " -- Drag it to move it, a corner square to resize it, click it for its settings.";
    }
    const ULONGLONG now = GetTickCount64();
    if (title != s_title) { s_title = title; s_since = now; }
    // Rests on it for a moment first, so nothing pops up while passing over.
    if (text.empty() || now - s_since < 350) return;

    const float u = screenHeight / 2160.0f;
    const float titlePx = 32.0f * u, textPx = 29.0f * u, lineH = textPx * 1.25f, pad = 18.0f * u;
    const std::vector<std::string> lines = Wrap(renderer, text, textPx, 780.0f * u);
    float w = renderer.MeasureText(title.c_str(), titlePx);
    for (const std::string& l : lines) w = (std::max)(w, renderer.MeasureText(l.c_str(), textPx));
    w += 2.0f * pad;
    const float h = 2.0f * pad + titlePx * 1.35f + lineH * lines.size();
    // Below and right of the pointer; on the other side where it would leave
    // the screen.
    const float off = 34.0f * u;
    float x = g_mx + off, y = g_my + off;
    if (x + w > screenWidth) x = g_mx - off * 0.5f - w;
    if (y + h > screenHeight) y = g_my - off * 0.5f - h;
    x = (std::max)(0.0f, (std::min)(screenWidth - w, x));
    y = (std::max)(0.0f, (std::min)(screenHeight - h, y));

    const bool hadPlate = renderer.TextBackgroundEnabled();
    renderer.SetTextBackground(false);
    renderer.BeginTopLayer();
    const float rim = (std::max)(1.0f, 2.0f * u);
    renderer.AddFilledRoundedRect(x + w * 0.5f, y + h * 0.5f, w * 0.5f + rim, h * 0.5f + rim, 10.0f * u, 0.0f, 0.45f, 0.72f, 1.0f, 0.95f);
    renderer.AddFilledRoundedRect(x + w * 0.5f, y + h * 0.5f, w * 0.5f, h * 0.5f, 9.0f * u, 0.0f, 0.05f, 0.06f, 0.08f, 1.0f);
    renderer.AddText(x + pad, y + pad, title.c_str(), titlePx, 0.60f, 0.82f, 1.0f, 1.0f);
    float ly = y + pad + titlePx * 1.35f;
    for (const std::string& l : lines)
    {
        renderer.AddText(x + pad, ly, l.c_str(), textPx, 0.95f, 0.95f, 0.95f, 1.0f);
        ly += lineH;
    }
    renderer.SetTextBackground(hadPlate);
}
