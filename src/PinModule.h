#pragma once
#include <Windows.h>
#include "Log.h"

// For Shutdown: waits for one of the plugin's own threads to end. If it takes
// longer than 'ms', this DLL is kept loaded until the game closes (pinned):
// the game may unload it after Shutdown, and a thread still running then would
// run code that is no longer there. true = the thread has ended. The handle is
// left to the caller. (Shortcuts, Sound, PerfStats and Weather do the same by
// hand, with their own extra steps.)
inline bool WaitOrPin(HANDLE thread, DWORD ms, const char* who)
{
    if (!thread || WaitForSingleObject(thread, ms) == WAIT_OBJECT_0)
        return true;
    HMODULE self = nullptr;
    GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_PIN,
                       reinterpret_cast<LPCWSTR>(&WaitOrPin), &self);
    Log::Write("%s: thread still busy after %lu ms at shutdown -- DLL pinned", who, ms);
    return false;
}
