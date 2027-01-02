#include "PitWindow.h"
#include "Config.h"
#include "Renderer.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>

PitWindow::Plan PitWindow::Make(double pos, double toGo, double lasts, double full, int stops)
{
    Plan p;
    if (!(pos >= 0.0) || !(toGo >= 0.0) || !(lasts >= 0.0) || !(full > 0.0) || stops < 0) return p;
    p.total = pos + toGo;
    if (stops == 0 || toGo <= 0.0)
    {
        p.state = (lasts + 1e-6 >= toGo) ? Plan::NotNeeded : Plan::TooTight;
        return p;
    }
    // You can only stop at the end of a lap, so whole laps: the first one from
    // which the stops cover the rest, and the last one you still reach. The
    // finish itself is no place to stop.
    p.openAt = (std::max)(0, static_cast<int>(ceil(p.total - stops * full - 1e-6)));
    p.closeAt = static_cast<int>(floor(pos + (std::min)(lasts, toGo) + 1e-6));
    p.closeAt = (std::min)(p.closeAt, static_cast<int>(ceil(p.total - 1e-6)) - 1);
    p.state = p.openAt <= p.closeAt ? Plan::Window : Plan::TooTight;
    return p;
}

bool PitWindow::Keeper::Due(int session, double pos, int stops, double inputs, bool inPits)
{
    const int whole = static_cast<int>(floor(pos));
    const bool newSession = session != m_session;
    if (inPits && !newSession && plan.state != Plan::Unknown) { m_wasInPits = true; return false; }
    if (!newSession && !m_wasInPits && plan.state != Plan::Unknown && whole == m_whole && stops == m_stops && inputs == m_inputs)
        return false;
    m_session = session; m_whole = whole; m_stops = stops; m_inputs = inputs; m_wasInPits = false;
    return true;
}

double PitWindow::Position(const FuelStore::State& fuel, bool held)
{
    return held ? floor(fuel.currentLapFractional) + 1.0 : fuel.currentLapFractional;
}

bool PitWindow::PracticeRaceSet(const FuelStore::State& fuel)
{
    return fuel.valid && !fuel.isRaceSession && (g_fuelSaveConfig.raceMinutes > 0.0f || g_fuelSaveConfig.raceLaps > 0);
}

double PitWindow::PracticeRaceLaps(double lapSeconds)
{
    const FuelSaveConfig& cfg = g_fuelSaveConfig;
    double laps = -1.0;
    if (cfg.raceMinutes > 0.0f && lapSeconds > 5.0) laps = cfg.raceMinutes * 60.0 / lapSeconds + 1.0;
    if (cfg.raceLaps > 0 && (cfg.raceMinutes <= 0.0f || (laps >= 0.0 && cfg.raceLaps < laps))) laps = cfg.raceLaps;
    return laps;
}

PitWindow::Status PitWindow::Describe(const Plan& plan, double pos, double lapSeconds, bool practice, bool inPits,
                                      const char* name, const char* saveWhat)
{
    Status s = {};
    s.r = s.g = s.b = 0.9f;
    auto green = [&] { s.r = 0.35f; s.g = 0.9f; s.b = 0.4f; };
    auto amber = [&] { s.r = 1.0f; s.g = 0.75f; s.b = 0.15f; };
    auto red = [&] { s.r = 1.0f; s.g = 0.35f; s.b = 0.3f; };
    strcpy_s(s.label, name);
    if (plan.state == Plan::Unknown) { strcpy_s(s.value, "--"); return s; }
    if (plan.state == Plan::NotNeeded) { strcpy_s(s.value, "no stop needed"); return s; }
    if (plan.state == Plan::TooTight) { _snprintf_s(s.value, _TRUNCATE, "too tight, save %s", saveWhat); amber(); return s; }
    if (practice) { _snprintf_s(s.value, _TRUNCATE, "lap %d to %d", plan.openAt, plan.closeAt); return s; }
    if (inPits) { strcpy_s(s.value, "in the pits"); return s; }

    const int whole = static_cast<int>(floor(pos));
    auto when = [&](int lap)
    {
        const int n = lap - whole;
        char time[16] = "";
        if (lapSeconds > 5.0)
        {
            const int sec = static_cast<int>((std::max)(0.0, (std::min)(lap - pos, 999.0) * lapSeconds) + 0.5);
            _snprintf_s(time, _TRUNCATE, ", %d:%02d", sec / 60, sec % 60);
        }
        if (n <= 1) _snprintf_s(s.value, _TRUNCATE, "this lap%s", time);
        else _snprintf_s(s.value, _TRUNCATE, "in %d laps%s", n, time);
    };
    const int toClose = plan.closeAt - whole;
    if (toClose <= 0) { strcpy_s(s.value, "PIT NOW"); red(); return s; }
    if (toClose == 1) { strcpy_s(s.value, "PIT THIS LAP"); red(); return s; }
    if (plan.openAt > whole)
    {
        _snprintf_s(s.label, _TRUNCATE, "%s opens", name);
        when(plan.openAt);
        if (plan.openAt == whole + 1) green();   // the end of this lap is already inside
        return s;
    }
    _snprintf_s(s.label, _TRUNCATE, "%s closes", name);
    when(plan.closeAt);
    if (toClose <= 3) amber(); else green();
    return s;
}

void PitWindow::DrawBar(Renderer& renderer, float x0, float x1, float y, float barH, float labelPx,
                        const Plan& plan, double pos, double extraAt, const char* area)
{
    // Whole pixels: nothing shimmers when an edge moves a little.
    auto snap = [](float v) { return floorf(v + 0.5f); };
    x0 = snap(x0); x1 = snap(x1); y = snap(y); barH = (std::max)(2.0f, snap(barH));
    auto at = [&](double lap)
    {
        const double f = plan.total > 0.0 ? lap / plan.total : 0.0;
        return snap(x0 + (x1 - x0) * static_cast<float>(f < 0.0 ? 0.0 : f > 1.0 ? 1.0 : f));
    };
    auto rect = [&](float a, float b, float top, float h, float r, float g, float bl)
    {
        if (b > a) renderer.AddFilledRect((a + b) * 0.5f, top + h * 0.5f, (b - a) * 0.5f, h * 0.5f, 0.0f, r, g, bl, 1.0f);
    };
    renderer.NoteArea(x0, y, x1, y + barH + labelPx, area);
    rect(x0, x1, y, barH, 0.27f, 0.29f, 0.32f);
    const float over = snap(barH * 0.25f), lineW = (std::max)(2.0f, snap(barH * 0.16f));
    if (plan.state == Plan::Window)
    {
        const float open = at(plan.openAt), close = at(plan.closeAt);
        rect(open, (std::max)(close, open + lineW), y, barH, 0.18f, 0.62f, 0.31f);
        rect((std::max)(close, open + lineW), x1, y, barH, 0.45f, 0.14f, 0.14f);

        char a[24] = "", b[24];
        if (plan.openAt > 0) _snprintf_s(a, _TRUNCATE, "lap %d", plan.openAt);
        _snprintf_s(b, _TRUNCATE, "lap %d", plan.closeAt);
        const float ly = y + barH + labelPx * 0.1f, space = labelPx * 0.5f;
        const float wa = a[0] ? renderer.MeasureText(a, labelPx) : 0.0f, wb = renderer.MeasureText(b, labelPx);
        auto keepIn = [&](float c, float w) { return (std::max)(x0 + w * 0.5f, (std::min)(c, x1 - w * 0.5f)); };
        float ca = keepIn(open, wa), cb = keepIn(close, wb);
        if (a[0] && cb - wb * 0.5f - (ca + wa * 0.5f) < space)
        {
            // Too close together: side by side around their middle.
            const float all = wa + space + wb, mid = keepIn((open + close) * 0.5f, all);
            ca = mid - all * 0.5f + wa * 0.5f;
            cb = mid + all * 0.5f - wb * 0.5f;
        }
        if (a[0]) renderer.AddText(ca, ly, a, labelPx, 0.35f, 0.9f, 0.4f, 1.0f, Renderer::HAlign::Center);
        renderer.AddText(cb, ly, b, labelPx, 1.0f, 0.5f, 0.45f, 1.0f, Renderer::HAlign::Center);
    }
    auto mark = [&](double lap, float r, float g, float b)
    {
        const float c = (std::min)((std::max)(at(lap) - snap(lineW * 0.5f), x0), x1 - lineW);
        rect(c, c + lineW, y - over, barH + 2.0f * over, r, g, b);
    };
    if (plan.total > 0.0 && extraAt >= 0.0) mark(extraAt, 1.0f, 0.75f, 0.15f);
    if (plan.total > 0.0 && pos >= 0.0) mark(pos, 1.0f, 1.0f, 1.0f);
}
