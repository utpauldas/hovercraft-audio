// Hovercraft Audio: the audio threads at full speed.
#pragma once
#include <windows.h>

namespace ar {

// Tells Windows this thread is to run at full speed, never slowed down to save
// power (EcoQoS, "power throttling"), also while its program is in the
// background (laptop test of 1.2.0, 2026-12-22: Live clicked on a nearly idle
// laptop). Windows 10 1709 and later; nothing on older ones.
inline void FullSpeedThread() {
    struct State {
        ULONG version, controlMask, stateMask;  // THREAD_POWER_THROTTLING_STATE
    };
    using Fn = BOOL(WINAPI*)(HANDLE, int, LPVOID, DWORD);
    static const Fn set = reinterpret_cast<Fn>(
        reinterpret_cast<void*>(GetProcAddress(GetModuleHandleW(L"kernel32.dll"), "SetThreadInformation")));
    if (!set) return;
    State s{1, 1, 0};  // version 1; EXECUTION_SPEED: not throttled
    set(GetCurrentThread(), 3 /* ThreadPowerThrottling */, &s, sizeof s);
}

}  // namespace ar
