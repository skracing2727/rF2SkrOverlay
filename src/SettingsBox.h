#pragma once
#include <Windows.h>

class Renderer;

// The per-box settings window of layout mode (user, 2026-12-14): click a box
// without dragging it and a window opens beside it with every setting that box
// has, changed live and saved like any other setting. The rows are not listed
// by hand: they come from Config::Settings(), which Load() fills while it reads
// the INI, so a new setting shows up here by itself.
namespace SettingsBox
{
    // Opens (or switches) the window for a panel, by its Layout name and INI
    // section. Does nothing if that panel has no settings.
    void Open(const char* panelName, const char* section);
    void Close();
    bool IsOpenFor(const char* panelName);

    // Start of the frame, before any panel draws: reads the mouse and decides
    // whether this window has it.
    void Poll(HWND hwnd, int screenWidth, int screenHeight);
    // The mouse is over this window (or was pressed on it): nothing else may
    // react to it. Checked by Layout::CursorPosition.
    bool OwnsMouse();
    void Draw(Renderer& renderer, int screenWidth, int screenHeight);
}
