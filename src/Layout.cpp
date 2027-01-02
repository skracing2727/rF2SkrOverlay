// See Layout.h. Render thread only, so there are no locks here.
#include "Layout.h"
#include "SettingsBox.h"
#include "Renderer.h"
#include "Config.h"
#include "Log.h"
#include "Shortcuts.h"
#include <cstdio>
#include <cstring>
#include <cmath>
#include <algorithm>
#include <vector>

static Renderer* g_markRenderer = nullptr;   // this frame's, for Register's panel marks
static int g_ownerTag = -1;   // box-stats owner tag, see Layout::SetOwnerTag

namespace
{
    struct Panel
    {
        int ownerTag = -1;   // box-stats: which drawn box registered it
        const char* name;
        const char* section;
        const char* xKey;
        const char* yKey;
        float* xFraction;
        float* yFraction;
        // The box, stored RELATIVE TO THE ANCHOR the two fractions place --
        // so it can be reconstructed at any later time from the current
        // fraction values, including on frames where the panel itself is not
        // drawing. See the header for why that matters.
        float offsetX, offsetY;   // box centre minus anchor position, in pixels
        float halfW, halfH;
        // Null on a panel that cannot be resized.
        float* scale;
        const char* scaleKey;
        const char* scaleSection;   // where scaleKey persists -- see Register()
        void (*onDragStart)();
        // Non-null on a box with independent width/height (RegisterBox).
        float* boxW;
        float* boxH;
        const char* wKey;
        const char* hKey;
        // Non-null on a panel with side handles (AddStretch).
        float* stretchW;
        float* stretchH;
        const char* stretchWKey;
        const char* stretchHKey;
        bool seenThisFrame;
        int pushes = 0;             // times KeepOnScreen saved it
        ULONGLONG lastSeenMs = 0;   // last frame it drew (GetTickCount64)
        // The screen the offsets were measured on. A resolution change
        // invalidates a pixel offset, so a stale one is dropped rather than
        // drawn in the wrong place.
        int screenW, screenH;
    };

    // Generous: with everything on there are about 45 draggable panels, cover
    // boxes included. Any over this are dropped (and logged) rather than
    // corrupting anything.
    const int kMaxPanels = 64;
    Panel g_panels[kMaxPanels];
    int g_panelCount = 0;

    bool g_active = false;

    // Backbuffer size, stashed so Register() can turn an absolute box centre
    // into an anchor-relative offset. Set by BeginFrame, which runs before
    // any panel registers.
    int g_lastScreenW = 0;
    int g_lastScreenH = 0;

    // The drag in progress. Identified by the panel's X config float pointer,
    // which is also what Register finds a panel by: unique per box, and the
    // same for the life of the DLL.
    float* g_dragX = nullptr;
    float* g_dragY = nullptr;
    const char* g_dragSection = nullptr;
    const char* g_dragXKey = nullptr;
    const char* g_dragYKey = nullptr;
    // Where in the panel it was grabbed, as a fraction offset -- so the panel
    // does not jump its centre to the cursor on the first frame.
    float g_grabOffsetX = 0.0f;
    float g_grabOffsetY = 0.0f;
    // A box pressed but not moved yet, by its xFraction: it only starts to
    // move a few pixels on. Let go before that and it was a click, which opens
    // its settings (SettingsBox).
    float* g_pressId = nullptr;
    float* g_handleClickId = nullptr;   // a corner/side handle pressed; a release without moving opens the settings
    float g_pressX = 0.0f, g_pressY = 0.0f;
    bool g_prevButtonDown = false;

    // Resize drag, which is a separate gesture from a move: grabbing the
    // corner handle rather than the body. Scale is driven by how far the
    // cursor is from the OPPOSITE corner (g_anchorX/Y) compared with where it
    // started, so the corner tracks the cursor naturally in both axes at once.
    float* g_resizeScale = nullptr;
    const char* g_resizeSection = nullptr;
    const char* g_resizeKey = nullptr;
    float g_resizeStartScale = 1.0f;
    float g_resizeStartDist = 1.0f;
    // Everything a resize is measured from is taken AT THE MOMENT OF THE GRAB,
    // never re-read from the panel during the drag: several panels let their
    // own centre move as they grow, which fed the box's growth back into the
    // distance that drives the growth, and the resize ran away.
    // These two (the centre at the grab) are written but not used any more.
    float g_resizeCenterX = 0.0f;
    float g_resizeCenterY = 0.0f;

    // Width/height resize of a RegisterBox panel: the grabbed corner follows
    // the cursor and the opposite one (g_anchorX/Y) stays where it was.
    // g_boxLeft and g_boxTop are written but not used any more.
    float* g_boxW = nullptr;
    float* g_boxH = nullptr;
    const char* g_boxSection = nullptr;
    const char* g_boxWKey = nullptr;
    const char* g_boxHKey = nullptr;
    float g_boxLeft = 0.0f;
    float g_boxTop = 0.0f;
    const float kMinBoxPx = 20.0f; // at 2160p

    // Side-handle drag (AddStretch): one fraction, one axis. Everything is
    // measured from the state at grab time, so nothing drifts.
    float* g_stretch = nullptr;
    const char* g_stretchSection = nullptr;
    const char* g_stretchKey = nullptr;
    bool g_stretchX = false;            // width, else height
    float g_stretchStart = 0.0f;        // the fraction at grab time
    float g_stretchStartHalf = 1.0f;    // half the box on that axis, pixels
    float g_stretchGrab = 0.0f;         // cursor minus the dragged side, pixels

    float ClampStretch(float v, bool width)
    {
        const float lo = width ? 0.05f : 0.02f, hi = width ? 1.0f : 0.6f;
        return v < lo ? lo : v > hi ? hi : v;
    }

    // Middle of side s: 0 right, 1 left, 2 bottom, 3 top.
    void SideHandle(const Panel& p, float pcx, float pcy, int s, float& hx, float& hy)
    {
        hx = pcx + (s == 0 ? p.halfW : s == 1 ? -p.halfW : 0.0f);
        hy = pcy + (s == 2 ? p.halfH : s == 3 ? -p.halfH : 0.0f);
    }

    // Corner resize, both kinds: the corner OPPOSITE the grabbed handle stays
    // where it was at grab time (screen pixels), and the panel's position is
    // nudged each frame so its box keeps that corner there -- it grows from
    // the dragged corner, not out of its centre.
    float* g_rsXF = nullptr;
    float* g_rsYF = nullptr;
    const char* g_rsSection = nullptr;
    const char* g_rsXKey = nullptr;
    const char* g_rsYKey = nullptr;
    float g_anchorX = 0.0f, g_anchorY = 0.0f;
    float g_anchorSideX = 0.0f, g_anchorSideY = 0.0f; // -1/+1: which side of the centre the anchor is
    float g_rsLastScale = 1.0f;   // scale the panel last registered with

    void SaveResizedPosition()
    {
        if (!g_rsXF || !g_rsYF) return;
        Config::WriteFloat(g_rsSection, g_rsXKey, *g_rsXF);
        Config::WriteFloat(g_rsSection, g_rsYKey, *g_rsYF);
        g_rsXF = g_rsYF = nullptr;
    }

    // Below half, text stops being legible; above 2.5x a panel swallows the
    // screen and buries whatever is under it.
    const float kMinScale = 0.5f;
    const float kMaxScale = 2.5f;

    float ClampScale(float v)
    {
        if (v < kMinScale) return kMinScale;
        if (v > kMaxScale) return kMaxScale;
        return v;
    }

    // A position fraction must stay on the screen, and must never go negative:
    // negative means "automatic place" to many panels.
    float Clamp01(float v)
    {
        if (v < 0.0f) return 0.0f;
        if (v > 1.0f) return 1.0f;
        return v;
    }

    // Cursor position in BACKBUFFER pixels. The window's client area and the
    // backbuffer are usually the same size but need not be (a scaled
    // presentation), so the client-relative position is converted through the
    // client rect rather than used directly.
    bool CursorInBackbuffer(HWND hwnd, int bbW, int bbH, float& outX, float& outY)
    {
        if (!hwnd || bbW <= 0 || bbH <= 0)
            return false;

        // Only when the cursor is actually on screen. GetCursorPos keeps
        // reporting a position while the cursor is hidden, so without this a
        // click would be acted on at wherever the invisible pointer happened
        // to be sitting.
        CURSORINFO ci = {};
        ci.cbSize = sizeof(ci);
        if (!GetCursorInfo(&ci) || (ci.flags & CURSOR_SHOWING) == 0)
            return false;

        POINT p;
        if (!GetCursorPos(&p))
            return false;
        // Only while the game has focus and the pointer is over it: a click
        // in another window on top (or a second monitor) must not land on a
        // panel underneath (review F215).
        const HWND root = GetAncestor(hwnd, GA_ROOT);
        if (GetForegroundWindow() != root || GetAncestor(WindowFromPoint(p), GA_ROOT) != root)
            return false;
        if (!ScreenToClient(hwnd, &p))
            return false;

        RECT client;
        if (!GetClientRect(hwnd, &client))
            return false;
        const int clientW = client.right - client.left;
        const int clientH = client.bottom - client.top;
        if (clientW <= 0 || clientH <= 0)
            return false;

        outX = (static_cast<float>(p.x) / clientW) * bbW;
        outY = (static_cast<float>(p.y) / clientH) * bbH;
        return true;
    }
}

// Edit mode only shows and grabs boxes that are on: drawn within the last
// 1.5 s (throttled or auto-hiding boxes skip frames). User, 2026-11-27.
static bool PanelOn(const Panel& p) { return GetTickCount64() - p.lastSeenMs < 1500; }

// The close button: a square just above the box's top edge, left of the
// top-right resize handle. 'half' = half its side.
static void CloseButton(const Panel& p, float pcx, float pcy, float handlePx, float& bx, float& by, float& half)
{
    half = handlePx * 0.6f;
    bx = pcx + p.halfW - handlePx * 1.6f - half;
    by = pcy - p.halfH - handlePx * 0.9f - half * 0.2f;
    if (by - half < 0.0f) by = pcy - p.halfH + handlePx + half;   // box at the top of the screen: inside it
}

// The right end of a box's name when it is too long to sit beside the close
// button: how far that is left of the box's right edge.
static float NameEnd(float handlePx) { return handlePx * 3.1f; }

void Layout::BeginFrame(int screenWidth, int screenHeight)
{
    g_lastScreenW = screenWidth;
    g_lastScreenH = screenHeight;

    // Deliberately does NOT clear the registry -- see the header. Panels are
    // only marked unseen, so a panel that stops drawing keeps its remembered
    // box and stays draggable.
    for (int i = 0; i < g_panelCount; ++i)
        g_panels[i].seenThisFrame = false;
}

bool Layout::CursorPosition(HWND hwnd, int bbW, int bbH, float& outX, float& outY, bool forSettingsBox)
{
    // Over the settings window: nothing underneath reacts to the mouse.
    if (!forSettingsBox && SettingsBox::OwnsMouse()) return false;
    return CursorInBackbuffer(hwnd, bbW, bbH, outX, outY);
}

bool Layout::IsCursorVisible()
{
    CURSORINFO ci = {};
    ci.cbSize = sizeof(ci);
    return GetCursorInfo(&ci) && (ci.flags & CURSOR_SHOWING) != 0;
}

bool Layout::Preview()
{
    return g_active || Shortcuts::ListOpen();
}

namespace
{
    // Where a remembered panel's box currently sits, rebuilt from its live
    // anchor fractions plus the cached offset.
    void PanelBox(const Panel& p, int screenW, int screenH,
                  float& cx, float& cy)
    {
        cx = screenW * (*p.xFraction) + p.offsetX;
        cy = screenH * (*p.yFraction) + p.offsetY;
    }
}

namespace
{
    // The delta bar is always centred, with the delta-speed strip (which is
    // no panel of its own) on top of it: both count as one block.
    bool IsDeltaBar(const Panel& p) { return p.yFraction == &g_lapDeltaConfig.centerYFraction; }
    float StripAbove(const Panel& p, float ratio, int bbH)
    {
        if (!IsDeltaBar(p) || !Shortcuts::Visible(Shortcuts::MiniSector)) return 0.0f;
        return p.halfH * 2.0f * ratio
             + g_miniSectorConfig.gapAboveDeltaBarPx * (bbH / 2160.0f) * g_lapDeltaConfig.scale * ratio;
    }

    // Moves a box that sticks out of the screen back against that edge; with
    // 'snapPx', one that is that close to an edge goes onto it as well. A box
    // bigger than the screen keeps its top left corner visible. Returns
    // whether it moved.
    bool PushInside(Panel& p, int bbW, int bbH, float snapPx)
    {
        float cx, cy;
        PanelBox(p, bbW, bbH, cx, cy);
        auto shift = [snapPx](float lo, float hi, float size)
        {
            if (lo < snapPx || hi - lo > size) return -lo;
            return hi > size - snapPx ? size - hi : 0.0f;
        };
        const float dx = shift(cx - p.halfW, cx + p.halfW, static_cast<float>(bbW));
        const float dy = shift(cy - p.halfH - StripAbove(p, 1.0f, bbH), cy + p.halfH, static_cast<float>(bbH));
        if (fabsf(dx) < 0.5f && fabsf(dy) < 0.5f) return false;
        *p.xFraction += dx / bbW;
        *p.yFraction += dy / bbH;
        return true;
    }
}

// Every box stays on the screen, whatever put it there: an old saved place, a
// nudge, a bigger size, another resolution (user, 2026-12-14). Every frame.
// Beware: the pushed place is SAVED, in the car's layout too. A box that is
// bigger for a moment only must not register that size, or its place is lost
// for good (this moved the track map until 2026-12-28, see TrackMap.cpp).
void Layout::KeepOnScreen(int bbW, int bbH)
{
    if (bbW <= 0 || bbH <= 0 || g_dragX || g_resizeScale || g_boxW || g_stretch) return;
    for (int i = 0; i < g_panelCount; ++i)
    {
        Panel& p = g_panels[i];
        // Not "this frame": the wheel boxes draw after this runs.
        if (GetTickCount64() - p.lastSeenMs > 300 || p.screenW != bbW || p.screenH != bbH) continue;
        float cx, cy;
        PanelBox(p, bbW, bbH, cx, cy);
        if (cx - p.halfW > -0.5f && cx + p.halfW < bbW + 0.5f
            && cy - p.halfH - StripAbove(p, 1.0f, bbH) > -0.5f && cy + p.halfH < bbH + 0.5f) continue;
        if (*p.xFraction < 0.0f || *p.yFraction < 0.0f)
        {
            // Still follows another box: give it its own place first.
            if (!p.onDragStart) continue;
            p.onDragStart();
            p.offsetX = cx - bbW * (*p.xFraction);
            p.offsetY = cy - bbH * (*p.yFraction);
        }
        if (!PushInside(p, bbW, bbH, 0.0f)) continue;
        *p.xFraction = Clamp01(*p.xFraction);
        *p.yFraction = Clamp01(*p.yFraction);
        // Saved like a drag; a box that keeps being pushed is not saved forever.
        if (p.pushes < 20)
        {
            ++p.pushes;
            Config::WriteFloat(p.section, p.xKey, *p.xFraction);
            Config::WriteFloat(p.section, p.yKey, *p.yFraction);
        }
    }
}

void Layout::Register(const char* name,
                      const char* section, const char* xKey, const char* yKey,
                      float* xFraction, float* yFraction,
                      float centerX, float centerY, float halfW, float halfH,
                      float* scale, const char* scaleKey,
                      void (*onDragStart)(),
                      const char* scaleSection)
{
    if (!xFraction || !yFraction)
        return;

    // Re-registering an already-known panel updates it in place. Identified
    // by its config-float pointer, which is a stable global, rather than by
    // index or by name string.
    Panel* p = nullptr;
    for (int i = 0; i < g_panelCount; ++i)
    {
        if (g_panels[i].xFraction == xFraction && g_panels[i].yFraction == yFraction)
        {
            p = &g_panels[i];
            break;
        }
    }
    if (!p)
    {
        if (g_panelCount >= kMaxPanels)
        {
            static bool s_logged = false;
            if (!s_logged) Log::Write("Layout: no room for box '%s' (%d boxes already) -- it cannot be moved", name ? name : "?", kMaxPanels);
            s_logged = true;
            return;
        }
        p = &g_panels[g_panelCount++];
    }

    if (g_markRenderer) g_markRenderer->MarkPanel(xFraction);
    p->name = name;
    p->ownerTag = g_ownerTag;
    p->section = section;
    p->xKey = xKey;
    p->yKey = yKey;
    p->xFraction = xFraction;
    p->yFraction = yFraction;
    p->halfW = halfW;
    p->halfH = halfH;
    p->scale = scale;
    p->scaleKey = scaleKey;
    p->scaleSection = scaleSection ? scaleSection : section;
    p->onDragStart = onDragStart;
    p->boxW = nullptr;
    p->boxH = nullptr;
    p->wKey = nullptr;
    p->hKey = nullptr;
    p->stretchW = nullptr;
    p->stretchH = nullptr;
    p->stretchWKey = nullptr;
    p->stretchHKey = nullptr;
    p->seenThisFrame = true;
    p->lastSeenMs = GetTickCount64();
    p->screenW = g_lastScreenW;
    p->screenH = g_lastScreenH;
    // The box relative to the anchor, which is the whole point -- an
    // absolute pixel centre would be meaningless on a frame where the panel
    // is not drawing.
    if (g_lastScreenW > 0 && g_lastScreenH > 0)
    {
        p->offsetX = centerX - g_lastScreenW * (*xFraction);
        p->offsetY = centerY - g_lastScreenH * (*yFraction);
    }
}

void Layout::RegisterBox(const char* name,
                         const char* section, const char* xKey, const char* yKey,
                         float* xFraction, float* yFraction,
                         float centerX, float centerY, float halfW, float halfH,
                         float* widthPx, const char* wKey, float* heightPx, const char* hKey)
{
    Register(name, section, xKey, yKey, xFraction, yFraction, centerX, centerY, halfW, halfH);
    for (int i = 0; i < g_panelCount; ++i)
    {
        if (g_panels[i].xFraction == xFraction && g_panels[i].yFraction == yFraction)
        {
            g_panels[i].boxW = widthPx;
            g_panels[i].boxH = heightPx;
            g_panels[i].wKey = wKey;
            g_panels[i].hKey = hKey;
            break;
        }
    }
}

void Layout::AddStretch(float* xFraction, float* yFraction,
                        float* widthFraction, const char* wKey,
                        float* heightFraction, const char* hKey)
{
    for (int i = 0; i < g_panelCount; ++i)
    {
        Panel& p = g_panels[i];
        if (p.xFraction != xFraction || p.yFraction != yFraction) continue;
        p.stretchW = widthFraction;
        p.stretchH = heightFraction;
        p.stretchWKey = wKey;
        p.stretchHKey = hKey;
        break;
    }
}

bool Layout::Active()
{
    return g_active;
}

void Layout::Toggle()
{
    g_active = !g_active;
    if (!g_active)
    {
        // Leaving mid-drag keeps wherever the panel currently sits, but the
        // release that would have saved it never arrives -- so save now.
        if (g_dragX && g_dragY)
        {
            Config::WriteFloat(g_dragSection, g_dragXKey, *g_dragX);
            Config::WriteFloat(g_dragSection, g_dragYKey, *g_dragY);
        }
        if (g_resizeScale)
            Config::WriteFloat(g_resizeSection, g_resizeKey, *g_resizeScale);
        if (g_stretch)
            Config::WriteFloat(g_stretchSection, g_stretchKey, *g_stretch);
        SaveResizedPosition();
        if (g_boxW && g_boxH)
        {
            Config::WriteFloat(g_boxSection, g_boxWKey, *g_boxW);
            Config::WriteFloat(g_boxSection, g_boxHKey, *g_boxH);
        }
        g_dragX = nullptr;
        g_dragY = nullptr;
        g_resizeScale = nullptr;
        g_boxW = nullptr;
        g_boxH = nullptr;
        g_stretch = nullptr;
        g_pressId = nullptr;
        g_prevButtonDown = false;
        SettingsBox::Close();

        // Every Config::Write* call above (and every one made by a panel's
        // own release-handler during this layout session, e.g. the side bar
        // sliders) only QUEUES the write. They used to be forced to disk
        // right here, but that is one whole-INI rewrite per queued key
        // (3-30 ms) on the render thread, and layout mode is routinely turned
        // off while driving. The rule now: disk writes only at the line or
        // out of the car, and only on the Persist thread (Persist.cpp), which
        // writes these queued keys the next time the car is left (or at
        // plugin shutdown). A crash before then loses the changes just made
        // -- the accepted price of never writing mid-lap.
    }
}

bool Layout::NudgeFraction(float* fraction, const char* section, const char* key, float delta)
{
    if (!fraction)
        return true;
    StopTiling();   // the user is arranging
    *fraction = Clamp01(*fraction + delta);
    return Config::WriteFloat(section, key, *fraction);
}

namespace { bool g_pressClaimed = false; }

void Layout::SwallowClick()
{
    g_prevButtonDown = true;           // a button still held is not a new press
    g_pressId = nullptr;
    g_handleClickId = nullptr;
    g_dragX = nullptr;
    g_dragY = nullptr;
    g_resizeScale = nullptr;
    g_boxW = nullptr;
    g_boxH = nullptr;
    g_stretch = nullptr;
}

void Layout::SetOwnerTag(int tag) { g_ownerTag = tag; }
int Layout::OwnerTagOf(int index) { return (index >= 0 && index < g_panelCount) ? g_panels[index].ownerTag : -1; }

int Layout::RegisteredCount()
{
    return g_panelCount;
}

bool Layout::GetRegistered(int index, const char** name, float* centerX, float* centerY,
                           float* halfW, float* halfH, bool* seenThisFrame)
{
    if (index < 0 || index >= g_panelCount)
        return false;
    const Panel& p = g_panels[index];
    if (p.screenW != g_lastScreenW || p.screenH != g_lastScreenH)
        return false;   // offsets measured at another resolution
    float cx, cy;
    PanelBox(p, g_lastScreenW, g_lastScreenH, cx, cy);
    *name = p.name; *centerX = cx; *centerY = cy;
    *halfW = p.halfW; *halfH = p.halfH; *seenThisFrame = p.seenThisFrame;
    return true;
}

bool Layout::Shown(int index)
{
    return index >= 0 && index < g_panelCount && PanelOn(g_panels[index]);
}

const char* Layout::HandleAt(float x, float y)
{
    if (!g_active) return nullptr;
    const float handlePx = 22.0f * (static_cast<float>(g_lastScreenH) / 2160.0f);   // as in Poll
    for (int i = 0; i < g_panelCount; ++i)
    {
        const Panel& p = g_panels[i];
        if (p.screenW != g_lastScreenW || p.screenH != g_lastScreenH || !PanelOn(p)) continue;
        float cx, cy;
        PanelBox(p, g_lastScreenW, g_lastScreenH, cx, cy);
        if (Shortcuts::CanClosePanel(p.name))
        {
            float bx, by, half;
            CloseButton(p, cx, cy, handlePx, bx, by, half);
            if (fabsf(x - bx) <= half * 1.2f && fabsf(y - by) <= half * 1.2f) return "#close";
        }
        if ((p.scale || p.boxW) && fabsf(fabsf(x - cx) - p.halfW) <= handlePx && fabsf(fabsf(y - cy) - p.halfH) <= handlePx)
            return "#resize";
    }
    return nullptr;
}

void Layout::ClaimPress()
{
    g_pressClaimed = true;
}

void Layout::Poll(HWND hwnd, int bbW, int bbH)
{
    // Outside layout mode the mouse is not read at all -- no cursor query, no
    // button query, nothing. This is the whole reason layout mode exists.
    if (!g_active)
    {
        g_prevButtonDown = false;
        g_pressId = nullptr;
        g_dragX = nullptr;
        g_dragY = nullptr;
        g_resizeScale = nullptr;
        g_boxW = nullptr;
        g_boxH = nullptr;
        g_stretch = nullptr;
        return;
    }

    float cx = 0.0f, cy = 0.0f;
    const bool haveCursor = CursorInBackbuffer(hwnd, bbW, bbH, cx, cy);
    // No cursor counts as button up, so a gesture whose release was never
    // seen (cursor hidden first) still ends here instead of hijacking the
    // next click (review F159).
    const bool buttonDown = haveCursor && (GetAsyncKeyState(VK_LBUTTON) & 0x8000) != 0;
    const bool gestureActive = g_pressId || g_dragX || g_resizeScale || g_boxW || g_stretch;
    // A claim lasts for the press it was made in (review F124).
    const bool claimed = g_pressClaimed;
    if (!buttonDown)
        g_pressClaimed = false;

    if (!haveCursor && !gestureActive)
    {
        g_prevButtonDown = false;
        return;
    }

    const float fx = cx / bbW;
    const float fy = cy / bbH;

    // Handle size in pixels, matching what Draw paints.
    const float handlePx = 22.0f * (static_cast<float>(bbH) / 2160.0f);

    // A small box is mostly handles (user, 2026-12-19: clicking the tyre wear
    // spread opened nothing), so a click on a handle without moving opens the
    // box's settings too.
    if (g_handleClickId)
    {
        if (buttonDown && hypotf(cx - g_pressX, cy - g_pressY) >= 8.0f * (static_cast<float>(bbH) / 2160.0f))
            g_handleClickId = nullptr;
        else if (!buttonDown)
        {
            for (int i = 0; i < g_panelCount && haveCursor; ++i)
                if (g_panels[i].xFraction == g_handleClickId) { SettingsBox::Open(g_panels[i].name, g_panels[i].section); break; }
            g_handleClickId = nullptr;
        }
    }

    if (buttonDown && !g_prevButtonDown && !claimed)
    {
        // The close buttons first: they sit outside the boxes, over nothing
        // else draggable. A click switches the panel off (user, 2026-12-03).
        for (int i = 0; i < g_panelCount; ++i)
        {
            Panel& p = g_panels[i];
            if (p.screenW != bbW || p.screenH != bbH || !PanelOn(p) || !Shortcuts::CanClosePanel(p.name)) continue;
            float pcx, pcy, bx, by, half;
            PanelBox(p, bbW, bbH, pcx, pcy);
            CloseButton(p, pcx, pcy, handlePx, bx, by, half);
            if (fabsf(cx - bx) <= half * 1.2f && fabsf(cy - by) <= half * 1.2f)
            {
                Shortcuts::ClosePanel(p.name);
                p.lastSeenMs = 0;              // gone from layout mode at once
                g_pressClaimed = true;
                g_prevButtonDown = buttonDown;
                return;
            }
        }
        // Corner handles are tested BEFORE panel bodies: a handle sits on its
        // own panel's edge, so body-first would always win and resizing
        // would be unreachable.
        for (int i = 0; i < g_panelCount; ++i)
        {
            Panel& p = g_panels[i];
            if ((!p.scale && !p.boxW) || p.screenW != bbW || p.screenH != bbH || !PanelOn(p)) continue;
            float pcx, pcy;
            PanelBox(p, bbW, bbH, pcx, pcy);
            // Any corner resizes; the opposite one stays put.
            int corner = -1;
            for (int c = 0; c < 4 && corner < 0; ++c)
            {
                const float hx = pcx + ((c & 1) ? -p.halfW : p.halfW);
                const float hy = pcy + ((c & 2) ? -p.halfH : p.halfH);
                if (cx >= hx - handlePx && cx <= hx + handlePx &&
                    cy >= hy - handlePx && cy <= hy + handlePx)
                    corner = c;
            }
            if (corner < 0) continue;
            // A panel still on a negative "place me automatically" sentinel
            // has no real anchor to resize from: it would jump to 0,0 and
            // save that (review F157). Give it a chance to resolve, else skip.
            if (p.onDragStart && (*p.xFraction < 0.0f || *p.yFraction < 0.0f)) p.onDragStart();
            if (*p.xFraction < 0.0f || *p.yFraction < 0.0f)
            {
                Log::Write("Layout: '%s' has no resolved position yet -- resize ignored", p.name ? p.name : "?");
                break;
            }
            // The anchor is the opposite corner.
            g_anchorSideX = (corner & 1) ? 1.0f : -1.0f;
            g_anchorSideY = (corner & 2) ? 1.0f : -1.0f;
            g_anchorX = pcx + g_anchorSideX * p.halfW;
            g_anchorY = pcy + g_anchorSideY * p.halfH;
            g_rsXF = p.xFraction;
            g_rsYF = p.yFraction;
            g_rsSection = p.section;
            g_rsXKey = p.xKey;
            g_rsYKey = p.yKey;

            if (p.boxW && p.boxH)
            {
                if (p.onDragStart) p.onDragStart();
                g_boxW = p.boxW;
                g_boxH = p.boxH;
                g_boxSection = p.section;
                g_boxWKey = p.wKey;
                g_boxHKey = p.hKey;
                g_boxLeft = pcx - p.halfW;
                g_boxTop = pcy - p.halfH;
                break;
            }

            const float dx = cx - g_anchorX, dy = cy - g_anchorY;
            const float dist = sqrtf(dx * dx + dy * dy);
            if (dist < 1.0f) { g_rsXF = g_rsYF = nullptr; continue; }
            g_rsLastScale = *p.scale;

            if (p.onDragStart) p.onDragStart();
            g_resizeScale = p.scale;
            g_resizeSection = p.scaleSection;
            g_resizeKey = p.scaleKey;
            g_resizeStartScale = *p.scale;
            g_resizeStartDist = dist;
            g_resizeCenterX = pcx;
            g_resizeCenterY = pcy;
            break;
        }
        // Side handles, after the corners (which win where the two overlap on
        // a small box) and before the bodies.
        for (int i = 0; i < g_panelCount && !g_resizeScale && !g_boxW && !g_stretch; ++i)
        {
            Panel& p = g_panels[i];
            if (!p.stretchW || !p.stretchH || p.screenW != bbW || p.screenH != bbH || !PanelOn(p)) continue;
            float pcx, pcy;
            PanelBox(p, bbW, bbH, pcx, pcy);
            for (int s = 0; s < 4; ++s)
            {
                float hx, hy;
                SideHandle(p, pcx, pcy, s, hx, hy);
                if (fabsf(cx - hx) > handlePx || fabsf(cy - hy) > handlePx) continue;
                g_stretchX = s < 2;
                g_stretch = g_stretchX ? p.stretchW : p.stretchH;
                g_stretchKey = g_stretchX ? p.stretchWKey : p.stretchHKey;
                g_stretchSection = p.section;
                g_stretchStart = *g_stretch;
                g_stretchStartHalf = (std::max)(1.0f, g_stretchX ? p.halfW : p.halfH);
                g_stretchGrab = g_stretchX ? cx - hx : cy - hy;
                // The anchor is the opposite side.
                g_anchorSideX = s == 0 ? -1.0f : 1.0f;
                g_anchorSideY = s == 2 ? -1.0f : 1.0f;
                g_anchorX = pcx + g_anchorSideX * p.halfW;
                g_anchorY = pcy + g_anchorSideY * p.halfH;
                g_rsXF = p.xFraction;
                g_rsYF = p.yFraction;
                g_rsSection = p.section;
                g_rsXKey = p.xKey;
                g_rsYKey = p.yKey;
                break;
            }
        }
        if (g_resizeScale || g_boxW || g_stretch)
        {
            g_handleClickId = g_rsXF;
            g_pressX = cx;
            g_pressY = cy;
            g_prevButtonDown = buttonDown;
            return;
        }

        // Press: grab the SMALLEST panel under the cursor. Panels overlap --
        // the clock and the shortcut list sit over the fuel panel, the gear
        // box sits inside the radar's reach -- and the smaller one is
        // invariably the one being aimed at.
        float bestArea = 0.0f;
        Panel* best = nullptr;
        for (int i = 0; i < g_panelCount; ++i)
        {
            Panel& p = g_panels[i];
            if (p.screenW != bbW || p.screenH != bbH || !PanelOn(p)) continue; // other resolution, or off
            float pcx, pcy;
            PanelBox(p, bbW, bbH, pcx, pcy);
            if (cx < pcx - p.halfW || cx > pcx + p.halfW) continue;
            if (cy < pcy - p.halfH || cy > pcy + p.halfH) continue;
            const float area = p.halfW * p.halfH;
            if (!best || area < bestArea)
            {
                best = &p;
                bestArea = area;
            }
        }

        if (best)
        {
            g_pressId = best->xFraction;
            g_pressX = cx;
            g_pressY = cy;
        }
    }
    else if (buttonDown && g_pressId)
    {
        if (hypotf(cx - g_pressX, cy - g_pressY) < 8.0f * (static_cast<float>(bbH) / 2160.0f)) return;
        Panel* best = nullptr;
        for (int i = 0; i < g_panelCount && !best; ++i)
            if (g_panels[i].xFraction == g_pressId) best = &g_panels[i];
        g_pressId = nullptr;
        if (best)
        {
            if (best->onDragStart) best->onDragStart();
            // Still on a negative sentinel after the hook: the grab offset
            // would pin it to 0,0 for the whole drag and save that (F157).
            if (*best->xFraction < 0.0f || *best->yFraction < 0.0f)
            {
                Log::Write("Layout: '%s' has no resolved position yet -- drag ignored", best->name ? best->name : "?");
                best = nullptr;
            }
        }
        if (best)
        {
            g_dragX = best->xFraction;
            g_dragY = best->yFraction;
            g_dragSection = best->section;
            g_dragXKey = best->xKey;
            g_dragYKey = best->yKey;
            // The offset between the cursor and the anchor, which is what
            // gets held constant for the rest of the drag.
            g_grabOffsetX = g_pressX / bbW - *best->xFraction;
            g_grabOffsetY = g_pressY / bbH - *best->yFraction;
        }
    }
    else if (buttonDown && g_resizeScale)
    {
        // Distance from the fixed opposite corner, against the same at grab.
        const float dx = cx - g_anchorX, dy = cy - g_anchorY;
        const float dist = sqrtf(dx * dx + dy * dy);
        // Never bigger than fits between the fixed corner and the screen edge.
        float newScale = ClampScale(g_resizeStartScale * (dist / g_resizeStartDist));
        // Keep the opposite corner put: the panel's half size scales with its
        // scale, so predict this frame's box from last frame's and shift.
        for (int i = 0; i < g_panelCount; ++i)
        {
            Panel& p = g_panels[i];
            if (p.xFraction != g_rsXF || p.yFraction != g_rsYF) continue;
            float pcx, pcy;
            PanelBox(p, bbW, bbH, pcx, pcy);
            if (g_rsLastScale > 0.0f && p.halfW > 0.0f && p.halfH > 0.0f)
            {
                const float roomW = g_anchorSideX < 0.0f ? bbW - g_anchorX : g_anchorX;
                const float roomH = g_anchorSideY < 0.0f ? bbH - g_anchorY : g_anchorY;
                const float most = g_rsLastScale * (std::min)(roomW / (p.halfW * 2.0f), roomH / (p.halfH * 2.0f));
                newScale = ClampScale((std::min)(newScale, most));
            }
            const float k = g_rsLastScale > 0.0f ? newScale / g_rsLastScale : 1.0f;
            const float hw = p.halfW * k, hh = p.halfH * k;
            const float wantCx = g_anchorX - g_anchorSideX * hw;
            const float wantCy = g_anchorY - g_anchorSideY * hh;
            // Clamped like drag and nudge, so a resize near an edge can't
            // save an off-screen position (review F409).
            *p.xFraction = Clamp01(*p.xFraction + (wantCx - pcx) / bbW);
            *p.yFraction = Clamp01(*p.yFraction + (wantCy - pcy) / bbH);
            break;
        }
        *g_resizeScale = newScale;
        g_rsLastScale = newScale;
    }
    else if (buttonDown && g_stretch)
    {
        const float side = g_stretchX ? g_anchorSideX : g_anchorSideY;
        const float anchor = g_stretchX ? g_anchorX : g_anchorY;
        const float dist = (std::max)(0.0f, ((g_stretchX ? cx : cy) - g_stretchGrab - anchor) * -side);
        const float room = side < 0.0f ? (g_stretchX ? bbW : bbH) - anchor : anchor;   // up to the screen edge
        const float v = ClampStretch(g_stretchStart * ((std::min)(dist, room) * 0.5f / g_stretchStartHalf), g_stretchX);
        const float half = g_stretchStart > 0.0f ? g_stretchStartHalf * v / g_stretchStart : g_stretchStartHalf;
        for (int i = 0; i < g_panelCount; ++i)
        {
            Panel& p = g_panels[i];
            if (p.xFraction != g_rsXF || p.yFraction != g_rsYF) continue;
            float pcx, pcy;
            PanelBox(p, bbW, bbH, pcx, pcy);
            const float want = anchor - side * half;
            if (g_stretchX) *p.xFraction = Clamp01(*p.xFraction + (want - pcx) / bbW);
            else            *p.yFraction = Clamp01(*p.yFraction + (want - pcy) / bbH);
            break;
        }
        *g_stretch = v;
    }
    else if (buttonDown && g_boxW && g_boxH)
    {
        // Size from the fixed opposite corner to the cursor; the box's centre
        // moves to the middle of the two.
        const float px = static_cast<float>(bbH) / 2160.0f; // sizes are kept at 2160p
        float w = fabsf(cx - g_anchorX) / px;
        float h = fabsf(cy - g_anchorY) / px;
        w = w > kMinBoxPx ? w : kMinBoxPx;
        h = h > kMinBoxPx ? h : kMinBoxPx;
        *g_boxW = w;
        *g_boxH = h;
        for (int i = 0; i < g_panelCount; ++i)
        {
            Panel& p = g_panels[i];
            if (p.xFraction != g_rsXF || p.yFraction != g_rsYF) continue;
            float pcx, pcy;
            PanelBox(p, bbW, bbH, pcx, pcy);
            const float wantCx = g_anchorX - g_anchorSideX * w * px * 0.5f;
            const float wantCy = g_anchorY - g_anchorSideY * h * px * 0.5f;
            *p.xFraction = Clamp01(*p.xFraction + (wantCx - pcx) / bbW);   // F409
            *p.yFraction = Clamp01(*p.yFraction + (wantCy - pcy) / bbH);
            break;
        }
    }
    else if (buttonDown && g_dragX && g_dragY)
    {
        *g_dragX = fx - g_grabOffsetX;
        *g_dragY = fy - g_grabOffsetY;
        for (int i = 0; i < g_panelCount; ++i)
            if (g_panels[i].xFraction == g_dragX && g_panels[i].yFraction == g_dragY)
            {
                // Sticks to a screen edge when close to it, never past it.
                PushInside(g_panels[i], bbW, bbH, 30.0f * (static_cast<float>(bbH) / 2160.0f));
                break;
            }
        *g_dragX = Clamp01(*g_dragX);
        *g_dragY = Clamp01(*g_dragY);
    }
    else if (!buttonDown && g_pressId)
    {
        for (int i = 0; i < g_panelCount && haveCursor; ++i)
            if (g_panels[i].xFraction == g_pressId) { SettingsBox::Open(g_panels[i].name, g_panels[i].section); break; }
        g_pressId = nullptr;
    }
    else if (!buttonDown && g_resizeScale)   // no prev-state test: F159
    {
        if (!Config::WriteFloat(g_resizeSection, g_resizeKey, *g_resizeScale))
            Log::Write("Layout: failed to write [%s] %s to the INI", g_resizeSection, g_resizeKey);
        else
            Log::Write("Layout: saved [%s] %s=%.3f", g_resizeSection, g_resizeKey, *g_resizeScale);
        g_resizeScale = nullptr;
        SaveResizedPosition();
    }
    else if (!buttonDown && g_stretch)
    {
        if (!Config::WriteFloat(g_stretchSection, g_stretchKey, *g_stretch))
            Log::Write("Layout: failed to write [%s] %s to the INI", g_stretchSection, g_stretchKey);
        else
            Log::Write("Layout: saved [%s] %s=%.4f", g_stretchSection, g_stretchKey, *g_stretch);
        g_stretch = nullptr;
        SaveResizedPosition();
    }
    else if (!buttonDown && g_boxW && g_boxH)
    {
        const bool okW = Config::WriteFloat(g_boxSection, g_boxWKey, *g_boxW);
        const bool okH = Config::WriteFloat(g_boxSection, g_boxHKey, *g_boxH);
        if (!okW || !okH)
            Log::Write("Layout: failed to write [%s] %s/%s to the INI", g_boxSection, g_boxWKey, g_boxHKey);
        g_boxW = nullptr;
        g_boxH = nullptr;
        SaveResizedPosition();
    }
    else if (!buttonDown && g_dragX && g_dragY)
    {
        // Release: persist once, rather than writing to the INI on every
        // frame of the drag.
        const bool okX = Config::WriteFloat(g_dragSection, g_dragXKey, *g_dragX);
        const bool okY = Config::WriteFloat(g_dragSection, g_dragYKey, *g_dragY);
        if (!okX || !okY)
            Log::Write("Layout: failed to write [%s] %s/%s to the INI (read-only? UAC?)",
                       g_dragSection, g_dragXKey, g_dragYKey);
        else
            Log::Write("Layout: saved [%s] %s=%.4f %s=%.4f",
                       g_dragSection, g_dragXKey, *g_dragX, g_dragYKey, *g_dragY);
        g_dragX = nullptr;
        g_dragY = nullptr;
    }

    g_prevButtonDown = buttonDown;
}

// The box being moved or resized this frame (DrawBacking), where it is, and
// what its widgets drew; -1 = none. See Layout::Moving.
static int g_held = -1;
static float g_heldCx = 0.0f, g_heldCy = 0.0f, g_heldHw = 0.0f, g_heldHh = 0.0f;
static Renderer::Cache g_content[2];
static void DrawBanner(Renderer& renderer, int screenWidth, int screenHeight, bool inCar);

static void DrawGrid(Renderer& renderer, int screenWidth, int screenHeight)
{
    const LayoutConfig& lcfg = g_layoutConfig;
    // --- Alignment grid. Minor lines are deliberately faint: at 4K a 100px
    // spacing is already ~38 columns, and anything more prominent reads as a
    // grey wash rather than a grid. The major lines every fifth are what the
    // eye actually counts by, and the centre lines are brightest because
    // "centred" is the alignment asked for most often.
    if (lcfg.gridEnabled && lcfg.gridMinorPx >= 4.0f)
    {
        const float minor = lcfg.gridMinorPx;
        const float major = (lcfg.gridMajorPx >= minor) ? lcfg.gridMajorPx : minor;
        const float thin = 1.0f;
        const float centerXf = screenWidth * 0.5f;
        const float centerYf = screenHeight * 0.5f;

        // Anchored to the screen CENTRE rather than the top-left corner, so
        // there is always a line exactly on centre (odd count either side of
        // it) instead of two edge-anchored grids that only coincide with the
        // separately-drawn centre crosshair when the resolution happens to
        // divide evenly by the spacing -- at a typical 3840px width, half
        // (1920) is not a multiple of 100, so the old edge-anchored grid
        // never actually had a line at the middle at all. Stepping in whole
        // multiples of 'minor' from centre also guarantees every major line
        // is exactly one of the minor positions, so the two always overlap.
        const int majorStep = (minor > 0.0f) ? static_cast<int>(major / minor + 0.5f) : 1;
        const int maxKX = static_cast<int>(centerXf / minor) + 1;
        for (int k = -maxKX; k <= maxKX; ++k)
        {
            const float x = centerXf + static_cast<float>(k) * minor;
            if (x < 0.0f || x > screenWidth) continue;
            const bool isMajor = (majorStep > 0) && (k % majorStep == 0);
            const float a = isMajor ? lcfg.gridMajorAlpha : lcfg.gridMinorAlpha;
            renderer.AddFilledRect(x, centerYf, thin * 0.5f, centerYf, 0.0f,
                                   lcfg.gridR, lcfg.gridG, lcfg.gridB, a);
        }
        const int maxKY = static_cast<int>(centerYf / minor) + 1;
        for (int k = -maxKY; k <= maxKY; ++k)
        {
            const float y = centerYf + static_cast<float>(k) * minor;
            if (y < 0.0f || y > screenHeight) continue;
            const bool isMajor = (majorStep > 0) && (k % majorStep == 0);
            const float a = isMajor ? lcfg.gridMajorAlpha : lcfg.gridMinorAlpha;
            renderer.AddFilledRect(centerXf, y, centerXf, thin * 0.5f, 0.0f,
                                   lcfg.gridR, lcfg.gridG, lcfg.gridB, a);
        }

        // Screen centre, brightest of the three.
        renderer.AddFilledRect(screenWidth * 0.5f, screenHeight * 0.5f, 1.0f, screenHeight * 0.5f, 0.0f,
                               lcfg.gridR, lcfg.gridG, lcfg.gridB, lcfg.gridCenterAlpha);
        renderer.AddFilledRect(screenWidth * 0.5f, screenHeight * 0.5f, screenWidth * 0.5f, 1.0f, 0.0f,
                               lcfg.gridR, lcfg.gridG, lcfg.gridB, lcfg.gridCenterAlpha);
    }
}

void Layout::Draw(Renderer& renderer, int screenWidth, int screenHeight, bool inCar)
{
    // Leaving the car switches layout mode off (a tester, 2026-12-05: its red
    // close crosses showed over the rF2 menu). Turning it on in the menu
    // still works -- only the in-car -> out-of-car step closes it.
    static bool s_wasInCar = false;
    const bool left = s_wasInCar && !inCar;
    s_wasInCar = inCar;
    if (g_active && left)
        Toggle();
    if (!g_active)
        return;
    // Moving a box: ApplyDragView draws the grid and plain shapes instead.
    // The banner is the one box that only exists in here.
    if (Moving())
    {
        if (g_panels[g_held].yFraction == &g_layoutConfig.bannerPosYFraction)
        {
            ContentScope content(renderer, g_panels[g_held].ownerTag);
            DrawBanner(renderer, screenWidth, screenHeight, inCar);
        }
        return;
    }

    DrawGrid(renderer, screenWidth, screenHeight);

    const float uiScale = static_cast<float>(screenHeight) / 2160.0f;
    const float outlinePx = 3.0f * uiScale;
    const float labelPx = 26.0f * uiScale;

    for (int i = 0; i < g_panelCount; ++i)
    {
        const Panel& p = g_panels[i];
        if (p.screenW != screenWidth || p.screenH != screenHeight || !PanelOn(p))
            continue; // other resolution, or the box is off

        float cx, cy;
        PanelBox(p, screenWidth, screenHeight, cx, cy);

        const bool dragging = (p.xFraction == g_dragX);
        // Three states: amber = being dragged, or its settings window is
        // open; light blue = drawing right now; grey = not drawn this frame
        // but within the last 1.5 s (PanelOn), so still draggable.
        float r, g, b;
        if (dragging || SettingsBox::IsOpenFor(p.name)) { r = 1.0f;  g = 0.85f; b = 0.20f; }
        else if (p.seenThisFrame){ r = 0.35f; g = 0.85f; b = 1.00f; }
        else                     { r = 0.45f; g = 0.45f; b = 0.60f; }

        renderer.AddFilledRect(cx, cy - p.halfH, p.halfW, outlinePx * 0.5f, 0.0f, r, g, b, 0.9f);
        renderer.AddFilledRect(cx, cy + p.halfH, p.halfW, outlinePx * 0.5f, 0.0f, r, g, b, 0.9f);
        renderer.AddFilledRect(cx - p.halfW, cy, outlinePx * 0.5f, p.halfH, 0.0f, r, g, b, 0.9f);
        renderer.AddFilledRect(cx + p.halfW, cy, outlinePx * 0.5f, p.halfH, 0.0f, r, g, b, 0.9f);

        float nameY = cy - p.halfH - labelPx * 1.2f;
        if (nameY < 0.0f) nameY = cy - p.halfH + labelPx * 0.2f;
        float nameX = cx;
        const bool closable = Shortcuts::CanClosePanel(p.name);
        const float nameHalfW = renderer.MeasureText(p.name, labelPx) * 0.5f;
        const float nameRight = cx + p.halfW - NameEnd(22.0f * uiScale);
        if (closable && cx + nameHalfW > nameRight)
        {
            nameX = nameRight - nameHalfW;
            if (nameX < nameHalfW)   // no room on the left either: under the box
            {
                nameX = (std::max)(cx, nameHalfW);
                nameY = (std::min)(cy + p.halfH + 14.0f * uiScale, static_cast<float>(screenHeight) - labelPx * 1.3f);
            }
        }
        renderer.AddText(nameX, nameY, p.name, labelPx,
                         r, g, b, 1.0f, Renderer::HAlign::Center);

        // Close button (switches the panel off).
        if (closable)
        {
            float bx, by, half;
            CloseButton(p, cx, cy, 22.0f * uiScale, bx, by, half);
            renderer.AddFilledRoundedRect(bx, by, half, half, half * 0.25f, 0.0f, 0.70f, 0.12f, 0.10f, 0.92f);
            const float arm = half * 0.62f, thick = (std::max)(1.5f, half * 0.16f);
            renderer.AddFilledRect(bx, by, arm, thick, 0.785398f, 1.0f, 1.0f, 1.0f, 1.0f);
            renderer.AddFilledRect(bx, by, arm, thick, -0.785398f, 1.0f, 1.0f, 1.0f, 1.0f);
        }

        // Side handles: width only / height only.
        if (p.stretchW && p.stretchH)
        {
            for (int s = 0; s < 4; ++s)
            {
                const bool isX = s < 2;
                const bool held = g_stretch && g_stretch == (isX ? p.stretchW : p.stretchH);
                float hx, hy;
                SideHandle(p, cx, cy, s, hx, hy);
                renderer.AddFilledRect(hx, hy, (isX ? 5.0f : 18.0f) * uiScale, (isX ? 18.0f : 5.0f) * uiScale, 0.0f,
                                       held ? 1.0f : r, held ? 0.85f : g, held ? 0.20f : b, 0.95f);
            }
            if (g_stretch && (g_stretch == p.stretchW || g_stretch == p.stretchH))
            {
                char sz[32];
                sprintf_s(sz, "%.0f x %.0f", p.halfW * 2.0f, p.halfH * 2.0f);
                renderer.AddText(cx + p.halfW, (std::min)(cy + p.halfH + 22.0f * uiScale, static_cast<float>(screenHeight) - labelPx * 1.3f), sz, labelPx,
                                 1.0f, 0.85f, 0.20f, 1.0f, Renderer::HAlign::Center);
            }
        }

        // Resize handles, one per corner. Solid rather than an outline so it
        // reads as a grabbable thing rather than more panel edge.
        if (p.scale || p.boxW)
        {
            const float handlePx = 22.0f * uiScale;
            const bool resizing = p.scale ? (p.scale == g_resizeScale) : (p.boxW == g_boxW);
            const float hr = resizing ? 1.0f : r;
            const float hg = resizing ? 0.85f : g;
            const float hb = resizing ? 0.20f : b;
            for (int c = 0; c < 4; ++c)
                renderer.AddFilledRect(cx + ((c & 1) ? -p.halfW : p.halfW), cy + ((c & 2) ? -p.halfH : p.halfH),
                                       handlePx * 0.5f, handlePx * 0.5f, 0.0f, hr, hg, hb, 0.95f);
            if (resizing)
            {
                char sc[32];
                if (p.scale)
                    sprintf_s(sc, "%.2fx", *p.scale);
                else
                    sprintf_s(sc, "%.0f x %.0f", *p.boxW, *p.boxH);
                renderer.AddText(cx + p.halfW, (std::min)(cy + p.halfH + handlePx, static_cast<float>(screenHeight) - labelPx * 1.3f), sc, labelPx,
                                 hr, hg, hb, 1.0f, Renderer::HAlign::Center);
            }
        }

        // The exact fractions, on the panel being dragged -- these are the
        // numbers going into the INI, so matching one panel to another (or
        // typing an exact value in later) does not have to be done by eye.
        if (dragging)
        {
            char pos[48];
            sprintf_s(pos, "x %.4f   y %.4f", *p.xFraction, *p.yFraction);
            renderer.AddText(cx, (std::min)(cy + p.halfH + labelPx * 0.3f, static_cast<float>(screenHeight) - labelPx * 1.3f), pos, labelPx,
                             r, g, b, 1.0f, Renderer::HAlign::Center);
        }
    }

    DrawBanner(renderer, screenWidth, screenHeight, inCar);
}

static void DrawBanner(Renderer& renderer, int screenWidth, int screenHeight, bool inCar)
{
    const LayoutConfig& lcfg = g_layoutConfig;
    const float uiScale = static_cast<float>(screenHeight) / 2160.0f;
    // Banner, top centre -- deliberately loud, since layout mode changes what
    // a mouse click means and must never be left on by accident.
    const float bannerPx = 40.0f * uiScale;
    const float hintPx = 30.0f * uiScale;
    // Built from the LIVE key binding rather than a fixed string -- this
    // used to say "Ctrl+Shift+5" unconditionally, which went stale the
    // first time that binding was ever changed in the INI (it did, when the
    // key moved to make room for List/LayoutMode at the front).
    char layoutKeyName[48];
    Config::ShortcutText(g_shortcutConfig.layoutMode, layoutKeyName, sizeof(layoutKeyName));
    char banner[208];
    sprintf_s(banner, "LAYOUT MODE -- drag a panel to move it, a corner square to resize, click it for its settings. %s to exit.",
              layoutKeyName);

    // Read live rather than assumed: this used to hardcode "F9", which was
    // simply wrong the moment a driver rebound rF2's own Toggle Cursor
    // control away from its default (see Config::ReadToggleCursorKeyName).
    // A cached copy, kept fresh off the render thread by Shortcuts' input
    // thread: reading rF2's controller file here took 8-26 ms.
    char cursorKeyName[16];
    Shortcuts::ToggleCursorKeyName(cursorKeyName, sizeof(cursorKeyName));
    char hint2Buf[96];
    sprintf_s(hint2Buf, "Get in the car and press %s (rF2 Controls: \"Toggle Cursor\") to free the mouse.",
              cursorKeyName);

    // Layout mode is really meant to be used FROM THE COCKPIT -- lining
    // panels up against the car's own dash, mirrors and HUD only means
    // something once you can see them, and the boxes shown out of the car
    // are just remembered positions, not a preview of what you'll see while
    // driving. Say both things out of the car; once in the car, just remind
    // how to get the mouse cursor so a panel can actually be dragged.
    const char* hint1 = "Not in the car -- these are remembered positions. Layout mode works best while driving.";
    const char* hint2 = hint2Buf;
    char hint3Buf[80];
    sprintf_s(hint3Buf, "Toggle Cursor (%s) to show/hide the mouse for dragging.", cursorKeyName);
    const char* hint3 = hint3Buf;

    float bannerW = renderer.MeasureText(banner, bannerPx);
    {
        const float w1 = inCar ? 0.0f : renderer.MeasureText(hint1, hintPx);
        const float w2 = inCar ? 0.0f : renderer.MeasureText(hint2, hintPx);
        const float w3 = inCar ? renderer.MeasureText(hint3, hintPx) : 0.0f;
        if (w1 > bannerW) bannerW = w1;
        if (w2 > bannerW) bannerW = w2;
        if (w3 > bannerW) bannerW = w3;
    }

    const float lineStep = hintPx * 1.35f;
    const float blockH = bannerPx + lineStep * (inCar ? 1.0f : 2.0f);
    const float bannerX = screenWidth * lcfg.bannerPosXFraction;
    const float bannerY = screenHeight * lcfg.bannerPosYFraction;
    const float pad = 20.0f * uiScale;
    Layout::Register("Layout banner", "Layout", "BannerPosXFraction", "BannerPosYFraction",
             &g_layoutConfig.bannerPosXFraction, &g_layoutConfig.bannerPosYFraction,
             bannerX, bannerY + blockH * 0.5f, bannerW * 0.5f + pad, blockH * 0.5f + pad);

    renderer.AddFilledRoundedRect(bannerX, bannerY + blockH * 0.5f,
                                  bannerW * 0.5f + pad, blockH * 0.5f + pad,
                                  10.0f * uiScale, 0.0f, 0.08f, 0.08f, 0.08f, 0.6f);
    renderer.AddText(bannerX, bannerY, banner, bannerPx,
                     1.0f, 0.85f, 0.2f, 1.0f, Renderer::HAlign::Center);
    if (!inCar)
    {
        renderer.AddText(bannerX, bannerY + bannerPx + lineStep * 0.0f, hint1, hintPx,
                         1.0f, 0.6f, 0.3f, 1.0f, Renderer::HAlign::Center);
        renderer.AddText(bannerX, bannerY + bannerPx + lineStep * 1.0f, hint2, hintPx,
                         1.0f, 0.6f, 0.3f, 1.0f, Renderer::HAlign::Center);
    }
    else
    {
        renderer.AddText(bannerX, bannerY + bannerPx + lineStep * 0.0f, hint3, hintPx,
                         1.0f, 0.6f, 0.3f, 1.0f, Renderer::HAlign::Center);
    }
}

void Layout::DrawBacking(Renderer& renderer)
{
    g_markRenderer = &renderer;
    g_held = -1;
    g_content[0].valid = g_content[1].valid = false;
    if (!g_active || !(g_dragX || g_resizeScale || g_boxW || g_stretch)) return;
    for (int i = 0; i < g_panelCount; ++i)
    {
        const Panel& p = g_panels[i];
        const bool held = (g_dragX && p.xFraction == g_dragX)
                       || (g_resizeScale && p.scale == g_resizeScale)
                       || (g_boxW && p.boxW == g_boxW)
                       || (g_stretch && (p.stretchW == g_stretch || p.stretchH == g_stretch));
        if (!held || p.screenW != g_lastScreenW || p.screenH != g_lastScreenH) continue;
        float cx, cy;
        PanelBox(p, g_lastScreenW, g_lastScreenH, cx, cy);
        const float pad = 6.0f * (static_cast<float>(g_lastScreenH) / 2160.0f);
        renderer.AddFilledRoundedRect(cx, cy, p.halfW + pad, p.halfH + pad, pad * 2.0f, 0.0f, 0.04f, 0.05f, 0.07f, 0.85f);
        if (g_held >= 0) continue;   // one size for two lists: the first
        g_held = i;
        g_heldCx = cx; g_heldCy = cy; g_heldHw = p.halfW; g_heldHh = p.halfH;
    }
}

bool Layout::Moving() { return g_held >= 0; }

// slot: where the capture goes. The speed strip belongs to the delta bar but
// is drawn by another widget, so it has a slot of its own.
Layout::ContentScope::ContentScope(Renderer& renderer, int tag, bool deltaStrip) : r(renderer), slot(-1), mark{}
{
    if (g_held < 0) return;
    if (deltaStrip ? IsDeltaBar(g_panels[g_held]) : tag == g_panels[g_held].ownerTag) slot = deltaStrip ? 1 : 0;
    if (slot < 0) return;
    const Renderer::CaptureMark m = r.BeginCapture();
    mark[0] = m.shapeCount; mark[1] = m.textCount; mark[2] = m.insertCount; mark[3] = m.markCount;
}

Layout::ContentScope::~ContentScope()
{
    if (slot >= 0) r.EndCapture(Renderer::CaptureMark{ mark[0], mark[1], mark[2], mark[3], r.Notes().size() }, g_content[slot]);
}

void Layout::ApplyDragView(Renderer& renderer, int screenWidth, int screenHeight)
{
    if (g_held < 0) return;
    const Panel& held = g_panels[g_held];
    const float px = static_cast<float>(screenHeight) / 2160.0f;

    renderer.DropQueued();
    DrawGrid(renderer, screenWidth, screenHeight);

    // The others: just their shape.
    for (int i = 0; i < g_panelCount; ++i)
    {
        const Panel& p = g_panels[i];
        if (i == g_held || p.screenW != screenWidth || p.screenH != screenHeight || !PanelOn(p)
            || p.yFraction == &g_layoutConfig.bannerPosYFraction) continue;
        float cx, cy;
        PanelBox(p, screenWidth, screenHeight, cx, cy);
        // Fainter: the boxes that only come up now and then (messages, menus).
        const float r = 0.36f, g = 0.42f, b = 0.50f, a = strcmp(p.section, "Shortcuts") == 0 ? 0.30f : 0.80f;
        if (p.yFraction == &g_radarConfig.centerYFraction)
        {
            renderer.AddFilledCircle(cx, cy, p.halfW, r, g, b, a, 64);
            continue;
        }
        const float strip = StripAbove(p, 1.0f, screenHeight);
        renderer.AddFilledRoundedRect(cx, cy - strip * 0.5f, p.halfW, p.halfH + strip * 0.5f, 8.0f * px, 0.0f, r, g, b, a);
    }

    // The one being held: its dark backing and its own contents. Several boxes
    // can come from one widget (fuel, tyres, brake bias): keep what this one
    // drew, and nothing outside its box.
    const float pad = 6.0f * px, strip = StripAbove(held, 1.0f, screenHeight);
    renderer.AddFilledRoundedRect(g_heldCx, g_heldCy - strip * 0.5f, g_heldHw + pad, g_heldHh + strip * 0.5f + pad,
                                  pad * 2.0f, 0.0f, 0.04f, 0.05f, 0.07f, 0.85f);
    const float slack = 6.0f * px + g_heldHw * 0.04f;   // the box may be a frame behind while resizing
    auto keep = [&](const void* id, float x, float y)
    {
        if (fabsf(x - g_heldCx) > g_heldHw + slack
            || y < g_heldCy - g_heldHh - strip - slack || y > g_heldCy + g_heldHh + slack) return false;
        if (!id || id == held.xFraction) return true;
        // Drawn after another box of the same widget: that box's, if it is in it.
        for (int i = 0; i < g_panelCount; ++i)
        {
            const Panel& p = g_panels[i];
            if (p.xFraction != id) continue;
            float cx, cy;
            PanelBox(p, screenWidth, screenHeight, cx, cy);
            return fabsf(x - cx) > p.halfW || fabsf(y - cy) > p.halfH;
        }
        return true;
    };
    for (Renderer::Cache& c : g_content)
    {
        if (!c.valid) continue;
        renderer.FilterCache(c, keep);
        renderer.Replay(c);
    }

    // The numbers that go into the INI, or the size.
    char t[48];
    if (g_resizeScale)  sprintf_s(t, "%.2fx", *g_resizeScale);
    else if (g_dragX)   sprintf_s(t, "x %.4f   y %.4f", *held.xFraction, *held.yFraction);
    else                sprintf_s(t, "%.0f x %.0f", g_heldHw * 2.0f, g_heldHh * 2.0f);
    const float labelPx = 26.0f * px;
    renderer.AddText(g_heldCx, (std::min)(g_heldCy + g_heldHh + labelPx * 0.5f, screenHeight - labelPx * 1.3f), t, labelPx,
                     1.0f, 0.85f, 0.20f, 1.0f, Renderer::HAlign::Center);
}

namespace
{
    // New-car tiling (user, 2026-12-03; redone 2026-12-14, when boxes ended up
    // on top of each other). Full passes: the first gives every box the same
    // size, the largest at which they all fit, and places it at its predicted
    // size; the next ones use the sizes the boxes then really have. After that,
    // once a second, a box that only now shows up (or grew into another) is
    // given a free spot of its own -- until the user moves something.
    struct TileRect { float l, t, r, b; };
    ULONGLONG g_tileAtMs = 0;       // next step, 0 = not tiling
    int g_tilePass = 0;             // 0..2 full passes, then watching
    bool g_tiled[kMaxPanels] = {};
    int g_tileMoves[kMaxPanels] = {};
    const int kTilePasses = 3;
    const float kTileMaxScale = 1.0f, kTileStep = 0.1f;
    float g_tileScale = kTileMaxScale;   // the size all boxes get; only goes down
    // Boxes a loaded layout did not have (PlaceNew), until they are looked at.
    struct NewBox { const float* x; ULONGLONG sinceMs, dueMs; };
    std::vector<NewBox> g_newBoxes;

    // Temporary boxes (messages, knob, rotary lists, shortcut list) are not
    // tiled, nor is the layout-mode banner (one place for all cars); the pit
    // limiter bar covers the gear box by itself.
    bool Tileable(const Panel& p, int bbW, int bbH)
    {
        return p.screenW == bbW && p.screenH == bbH
            && strcmp(p.section, "Shortcuts") != 0 && strcmp(p.section, "PitLimiter") != 0
            && p.yFraction != &g_layoutConfig.bannerPosYFraction;
    }

    // The knob strip stays on the screen, unlike the other "Shortcuts" boxes.
    // Its place counts while the shortcut list is open too: it is only hidden then.
    bool IsKnobStrip(const Panel& p, int bbW, int bbH)
    {
        return p.yFraction == &g_shortcutConfig.knobBoxCenterYFraction && p.screenW == bbW && p.screenH == bbH
            && (PanelOn(p) || Shortcuts::ListOpen());
    }

    TileRect RectNow(const Panel& p, int bbW, int bbH)
    {
        float cx, cy;
        PanelBox(p, bbW, bbH, cx, cy);
        return TileRect{ cx - p.halfW, cy - p.halfH - StripAbove(p, 1.0f, bbH), cx + p.halfW, cy + p.halfH };
    }

    bool Hits(const TileRect& a, const TileRect& b, float gap)
    {
        return a.l < b.r + gap && b.l < a.r + gap && a.t < b.b + gap && b.t < a.b + gap;
    }

    // The highest, then leftmost, free spot: against the screen edge or the
    // side / underside of a box already there.
    bool FindSpot(const std::vector<TileRect>& used, float w, float h, int bbW, int bbH, float gap, TileRect& out)
    {
        std::vector<float> xs{ gap }, ys{ bbH * 0.07f };   // below the layout-mode banner
        for (const TileRect& u : used) { xs.push_back(u.r + gap); ys.push_back(u.b + gap); }
        std::sort(xs.begin(), xs.end());
        std::sort(ys.begin(), ys.end());
        for (float y : ys)
        {
            if (y + h > bbH - gap) break;
            for (float x : xs)
            {
                if (x + w > bbW - gap) break;
                const TileRect r{ x, y, x + w, y + h };
                bool free = true;
                for (const TileRect& u : used)
                    if (Hits(r, u, gap - 0.5f)) { free = false; break; }
                if (free) { out = r; return true; }
            }
        }
        return false;
    }

    // Puts the panel's box (w x h, strip included) at r. The anchor sits at the
    // same scaled offset from the box centre.
    void MoveTo(Panel& p, const TileRect& r, float ratio, int bbW, int bbH)
    {
        const float cx = (r.l + r.r) * 0.5f, cy = r.b - p.halfH * ratio;
        if (!IsDeltaBar(p))
        {
            *p.xFraction = Clamp01((cx - p.offsetX * ratio) / bbW);
            Config::WriteFloat(p.section, p.xKey, *p.xFraction);
        }
        *p.yFraction = Clamp01((cy - p.offsetY * ratio) / bbH);
        Config::WriteFloat(p.section, p.yKey, *p.yFraction);
    }

    // Gives a box that follows another one (no place of its own yet) or is held
    // by an alignment setting a position that can be moved, where it is now.
    void OwnPosition(Panel& p, int bbW, int bbH)
    {
        if (!p.onDragStart) return;
        float cx, cy;
        PanelBox(p, bbW, bbH, cx, cy);
        p.onDragStart();
        p.offsetX = cx - bbW * (*p.xFraction);
        p.offsetY = cy - bbH * (*p.yFraction);
    }

    void SetScale(Panel& p, float scale)
    {
        if (!p.scale || *p.scale == scale) return;
        *p.scale = scale;
        Config::WriteFloat(p.scaleSection, p.scaleKey, scale);
    }

    float ScaleRatio(const Panel& p, float scale) { return p.scale && *p.scale > 0.0f ? scale / *p.scale : 1.0f; }

    float TileGap(int bbH) { return 24.0f * (bbH / 2160.0f); }

    // Room kept around a box of width w for its name and close button in layout
    // mode: above it, and left of it where the name is wider than the box.
    float LabelAbove(int bbH) { return 24.0f * (bbH / 2160.0f); }
    float LabelLeft(const Panel& p, float w, int bbH)
    {
        if (!g_markRenderer || IsDeltaBar(p)) return 0.0f;
        const float px = bbH / 2160.0f;
        return (std::max)(0.0f, g_markRenderer->MeasureText(p.name, 26.0f * px) + NameEnd(22.0f * px) - w);
    }
    TileRect WithLabel(const Panel& p, TileRect r, int bbH)
    {
        r.l -= LabelLeft(p, r.r - r.l, bbH);
        r.t -= LabelAbove(bbH);
        return r;
    }

    // A free spot for one box, with room for its name if there is any.
    bool FindBoxSpot(const Panel& p, const std::vector<TileRect>& used, float ratio, int bbW, int bbH, TileRect& out)
    {
        const float w = p.halfW * 2.0f * ratio, h = p.halfH * 2.0f * ratio + StripAbove(p, ratio, bbH), gap = TileGap(bbH);
        if (!FindSpot(used, w + LabelLeft(p, w, bbH), h + LabelAbove(bbH), bbW, bbH, gap, out)
            && !FindSpot(used, w, h, bbW, bbH, gap, out)) return false;
        out.l = out.r - w;
        out.t = out.b - h;
        return true;
    }

    struct TileItem { int i; float w, h, ratio; TileRect at; bool placed; };

    // Works out where every box goes at this size, moving nothing: rows, left
    // to right, tallest first, under the delta bar. Returns how many have no
    // place above 'bottom'. 'fillGaps': those may go in a gap left between the
    // others. 'labels': with room for the names.
    int PlanTiles(std::vector<TileItem>& items, float scale, bool labels, bool fillGaps, float bottom, int bbW, int bbH)
    {
        const float gap = TileGap(bbH), top = bbH * 0.07f, above = labels ? LabelAbove(bbH) : 0.0f;
        for (TileItem& it : items)
        {
            const Panel& p = g_panels[it.i];
            // Cover boxes keep their size (they have no scale), but get a place too.
            it.ratio = ScaleRatio(p, scale);
            it.w = p.halfW * 2.0f * it.ratio;
            it.h = p.halfH * 2.0f * it.ratio + StripAbove(p, it.ratio, bbH);
            it.placed = false;
        }
        std::sort(items.begin(), items.end(), [](const TileItem& a, const TileItem& b) { return a.h > b.h; });

        std::vector<TileRect> used;
        float x = gap, y = top, rowH = 0.0f;
        for (TileItem& it : items)
            if (IsDeltaBar(g_panels[it.i]))
            {
                it.at = TileRect{ (bbW - it.w) * 0.5f, top, (bbW + it.w) * 0.5f, top + it.h };
                it.placed = true;
                used.push_back(it.at);
                y = it.at.b + gap;
            }
        int noRoom = 0;
        for (TileItem& it : items)
        {
            if (it.placed) continue;
            const float w = it.w + (labels ? LabelLeft(g_panels[it.i], it.w, bbH) : 0.0f), h = it.h + above;
            if (x + w > bbW - gap && x > gap) { x = gap; y += rowH + gap; rowH = 0.0f; }
            TileRect r{ x, y, x + w, y + h };
            bool inRow = r.b <= bottom - gap && (fillGaps || !g_panels[it.i].scale || r.r <= bbW - gap);
            for (const TileRect& u : used) if (inRow && Hits(r, u, 0.0f)) inRow = false;   // one that filled a gap
            if (inRow) { x += w + gap; rowH = (std::max)(rowH, h); }
            else if (!fillGaps || !FindSpot(used, w, h, bbW, bbH, gap, r)) { ++noRoom; continue; }
            used.push_back(r);
            it.at = TileRect{ r.r - it.w, r.b - it.h, r.r, r.b };
            it.placed = true;
        }
        return noRoom;
    }

    // All boxes that are on, tallest first. Returns how many there were.
    int TileAll(int bbW, int bbH)
    {
        std::vector<TileItem> items;
        float bottom = static_cast<float>(bbH);
        for (int i = 0; i < g_panelCount; ++i)
        {
            Panel& p = g_panels[i];
            if (IsKnobStrip(p, bbW, bbH))
            {
                const float t = RectNow(p, bbW, bbH).t;   // the rows end above it
                if (t > bbH * 0.5f) bottom = t;
            }
            if (!Tileable(p, bbW, bbH) || !(PanelOn(p) || g_tiled[i])) continue;
            OwnPosition(p, bbW, bbH);
            items.push_back(TileItem{ i });
        }
        // The largest size at which they all fit. Never up again in a later
        // pass: that one only corrects for sizes that were predicted wrong.
        const float full = static_cast<float>(bbH);
        int noRoom = PlanTiles(items, g_tileScale, true, false, bottom, bbW, bbH);
        while (noRoom && g_tileScale > kMinScale)
        {
            g_tileScale = (std::max)(kMinScale, g_tileScale - kTileStep);
            noRoom = PlanTiles(items, g_tileScale, true, false, bottom, bbW, bbH);
        }
        if (noRoom) noRoom = PlanTiles(items, g_tileScale, true, true, full, bbW, bbH);
        if (noRoom) noRoom = PlanTiles(items, g_tileScale, false, true, full, bbW, bbH);
        for (const TileItem& it : items)
        {
            Panel& p = g_panels[it.i];
            SetScale(p, g_tileScale);
            if (!it.placed) continue;
            MoveTo(p, it.at, it.ratio, bbW, bbH);
            g_tiled[it.i] = true;
        }
        Log::Write("Layout: new-car layout, pass %d -- %d boxes at size %.1f, side by side%s", g_tilePass + 1,
                   static_cast<int>(items.size()), g_tileScale, noRoom ? " (no room for some)" : "");
        return static_cast<int>(items.size());
    }

    // One box per call: a new one, or the smaller of two that overlap.
    void TileWatch(int bbW, int bbH)
    {
        const float gap = TileGap(bbH);
        int pick = -1;
        for (int i = 0; i < g_panelCount && pick < 0; ++i)
            if (!g_tiled[i] && g_tileMoves[i] < 3 && Tileable(g_panels[i], bbW, bbH) && PanelOn(g_panels[i])) pick = i;
        for (int i = 0; i < g_panelCount && pick < 0; ++i)
            for (int j = i + 1; j < g_panelCount && pick < 0; ++j)
            {
                if (!g_tiled[i] || !g_tiled[j]) continue;
                const Panel& a = g_panels[i]; const Panel& b = g_panels[j];
                if (!Tileable(a, bbW, bbH) || !Tileable(b, bbW, bbH) || !PanelOn(a) || !PanelOn(b)) continue;
                if (!Hits(RectNow(a, bbW, bbH), RectNow(b, bbW, bbH), -1.0f)) continue;
                const bool aSmaller = !IsDeltaBar(a) && (IsDeltaBar(b) || a.halfW * a.halfH < b.halfW * b.halfH);
                const int move = aSmaller ? i : j;
                if (g_tileMoves[move] < 3) pick = move;
            }
        if (pick < 0) return;

        ++g_tileMoves[pick];
        Panel& p = g_panels[pick];
        OwnPosition(p, bbW, bbH);
        std::vector<TileRect> used;
        for (int i = 0; i < g_panelCount; ++i)
        {
            const Panel& q = g_panels[i];
            if (i == pick) continue;
            if ((g_tiled[i] && Tileable(q, bbW, bbH)) || IsKnobStrip(q, bbW, bbH))
                used.push_back(WithLabel(q, RectNow(q, bbW, bbH), bbH));
        }
        // Smaller than the others if that is the only way to fit it in.
        float scale = g_tileScale, ratio = 1.0f;
        TileRect r;
        bool found = false;
        for (;; scale = (std::max)(kMinScale, scale - kTileStep))
        {
            ratio = ScaleRatio(p, scale);
            if (IsDeltaBar(p))
            {
                // Centred only: the first free height.
                const float w = p.halfW * 2.0f * ratio, h = p.halfH * 2.0f * ratio + StripAbove(p, ratio, bbH);
                for (float y = bbH * 0.07f; y + h < bbH - gap && !found; y += gap)
                {
                    r = TileRect{ (bbW - w) * 0.5f, y, (bbW + w) * 0.5f, y + h };
                    found = true;
                    for (const TileRect& u : used) if (Hits(r, u, gap * 0.5f)) { found = false; break; }
                }
            }
            else
                found = FindBoxSpot(p, used, ratio, bbW, bbH, r);
            if (found || scale <= kMinScale || !p.scale) break;
        }
        SetScale(p, scale);
        if (found) MoveTo(p, r, ratio, bbW, bbH);
        g_tiled[pick] = true;
    }

    // One box a loaded layout did not have (PlaceNew): moved to a free spot if
    // it is on top of another one, else left alone. All others stay put.
    void PlaceNewStep(int bbW, int bbH)
    {
        const ULONGLONG now = GetTickCount64();
        for (size_t k = 0; k < g_newBoxes.size(); ++k)
        {
            NewBox& n = g_newBoxes[k];
            Panel* p = nullptr;
            for (int i = 0; i < g_panelCount && !p; ++i)
                if (g_panels[i].xFraction == n.x) p = &g_panels[i];
            // Off, or not drawn since the layout was loaded: looked at once it is.
            if (!p || p->screenW != bbW || p->screenH != bbH || !PanelOn(*p) || p->lastSeenMs <= n.sinceMs) { n.dueMs = 0; continue; }
            // The boxes switched on with it get time to be drawn too.
            if (!n.dueMs) n.dueMs = now + 1500;
            if (now < n.dueMs) continue;
            g_newBoxes.erase(g_newBoxes.begin() + k);
            if (SettingsBox::IsOpenFor(p->name)) return;   // the user is setting it up

            bool covered = false;
            std::vector<TileRect> used;
            for (int i = 0; i < g_panelCount; ++i)
            {
                const Panel& q = g_panels[i];
                if (&q == p || !((PanelOn(q) && Tileable(q, bbW, bbH)) || IsKnobStrip(q, bbW, bbH))) continue;
                // Boxes are put on a cover box on purpose.
                if (!q.boxW && Hits(RectNow(*p, bbW, bbH), RectNow(q, bbW, bbH), -1.0f)) covered = true;
                used.push_back(WithLabel(q, RectNow(q, bbW, bbH), bbH));
            }
            if (!covered) return;
            OwnPosition(*p, bbW, bbH);
            TileRect r;
            const bool ok = *p->xFraction >= 0.0f && *p->yFraction >= 0.0f && FindBoxSpot(*p, used, 1.0f, bbW, bbH, r);
            if (ok) MoveTo(*p, r, 1.0f, bbW, bbH);
            Log::Write("Layout: new box '%s' was on top of another one -- %s", p->name, ok ? "moved to a free spot" : "no free spot, left there");
            return;
        }
    }
}

void Layout::PlaceNew(const float* xFraction)
{
    g_newBoxes.push_back(NewBox{ xFraction, GetTickCount64(), 0 });
}

void Layout::RequestTile()
{
    g_tileAtMs = GetTickCount64() + 2000;
    g_tilePass = 0;
    g_tileScale = kTileMaxScale;
    g_newBoxes.clear();
    for (int i = 0; i < kMaxPanels; ++i) { g_tiled[i] = false; g_tileMoves[i] = 0; }
    // Back over the gear box, wherever that goes.
    g_pitLimiterConfig.barXFraction = g_pitLimiterConfig.barYFraction = -1.0f;
    Config::WriteFloat("PitLimiter", "BarXFraction", -1.0f);
    Config::WriteFloat("PitLimiter", "BarYFraction", -1.0f);
}

void Layout::StopTiling() { g_tileAtMs = 0; g_newBoxes.clear(); }

void Layout::TilePoll(int bbW, int bbH, bool boxesShown)
{
    if (!g_tileAtMs && g_newBoxes.empty()) return;
    if (g_dragX || g_resizeScale || g_boxW || g_stretch)
    {
        // The user is arranging: theirs from here on.
        g_newBoxes.clear();
        if (g_tilePass > 0) g_tileAtMs = 0;
        return;
    }
    if (!g_tileAtMs)
    {
        if (boxesShown) PlaceNewStep(bbW, bbH);
        return;
    }
    const ULONGLONG now = GetTickCount64();
    // Out of the car the boxes do not draw: wait until they have, for 2 s.
    if (!boxesShown) { if (g_tileAtMs < now + 2000) g_tileAtMs = now + 2000; return; }
    if (now < g_tileAtMs) return;
    if (g_tilePass < kTilePasses)
    {
        // Longer than the slowest box takes to draw again at its new size.
        if (TileAll(bbW, bbH) > 0) ++g_tilePass;
        g_tileAtMs = now + 1200;
        return;
    }
    TileWatch(bbW, bbH);
    g_tileAtMs = now + 1200;
}
