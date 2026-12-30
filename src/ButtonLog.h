#pragma once
#include <Windows.h>
#include <string>

class Renderer;

// Button log (user, 2026-12-19): a box listing the wheel buttons just pressed,
// newest at the top, so a TC or brake-bias button hit by accident in a tight
// corner does not go unnoticed. Each line is "B<n>  <what rF2 has on it>",
// from rF2's own bindings (UserData\player\Controller.JSON), or
// "B<n> pressed - not bound". The same button again while its line is still
// up adds to it ("x3") instead of a new line. Each line stays
// [ButtonLog] VisibleSeconds, then fades; at most MaxLines lines.
//
// The buttons are read by the Shortcuts input thread (DirectInput, ~100 Hz,
// every controller); it calls OnPress for each new press and OnControllerJson
// when rF2's controller file changed. The box is drawn on the render thread; one
// lock guards the lines and bindings. Nothing here touches the disk.
namespace ButtonLog
{
    bool Wanted();                                        // box on: the input thread reads the wheel for it
    void OnControllerJson(const std::string& json);       // input thread
    void OnPress(const GUID& device, int button);         // input thread; button 1-based
    void Clear();
    bool Draw(Renderer& renderer, int screenWidth, int screenHeight);
}
