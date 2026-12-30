#pragma once

// Minimal file logger, to see what happened when something goes wrong inside
// the game process. The file is beside the game's exe (Bin64), not beside the
// DLL; the previous run is kept as .prev.log. Write() from any thread; the
// file is written by the save thread (Persist.cpp).
namespace Log
{
    // Plugin Startup, before anything else logs. The one place that touches
    // the file on a game thread: it renames the old log and starts a new one.
    void Init();

    // Buffers the line in memory and never touches the disk itself (the disk
    // rule, Persist.cpp): file writes from the render or game threads were a
    // real, measured source of Plugin CPU spikes (fopen/write/fclose every
    // call), and this is called from many ordinary event sites during a
    // session, not just rare ones. Out of the car it asks the Persist thread
    // for a pass, so the line still reaches the file within about a second;
    // while driving it waits for the next line crossing or for the car to be
    // left (review F174). A line holds 512 bytes with its time stamp; the
    // rest of a longer one is cut off.
    void Write(const char* fmt, ...);

    // Writes everything buffered by Write() above to disk in one open/write/
    // close, then clears the buffer. Called only from the save pass
    // (Plugin.cpp's PersistPass). For something worth saving at once, like a
    // caught exception in the render hook, call Persist::RequestLearned()
    // instead of this: no file access on the render thread (review F280).
    void FlushBuffered();
}
