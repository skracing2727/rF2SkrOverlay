#pragma once
#include <Windows.h>

class Renderer;

// Floating notes that explain the HUD (user, 2027-01-02: "floating helpers over
// every piece of the hud when mouse goes over something"). Hold the mouse
// pointer still over a label, a value, a bar or a box and a small note says
// what it is. The explanations are in HoverHelpText.h.
//
// Only while you are not driving (the pointer is often left showing while
// driving): the car stands still, or layout mode or the shortcut list is open.
// Otherwise nothing is recorded and nothing is looked up.
//
// How it finds what is under the pointer: while it is on, the renderer notes
// where every text is drawn, and the widgets note areas that have no text
// (Renderer::NoteArea). Render thread only. INI [Layout] HoverHelp.
namespace HoverHelp
{
    // Start of the frame, before anything draws. 'allowed': not driving.
    void Begin(Renderer& renderer, HWND hwnd, int screenWidth, int screenHeight, bool allowed);
    // End of the frame, above everything else.
    void Draw(Renderer& renderer, int screenWidth, int screenHeight);
}
