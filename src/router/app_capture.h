// Hovercraft Audio - an app's own sound from Windows (Chrome, Edge, any app
// that plays through Windows sound), as a box with two outputs.
// Copyright (C) 2026 Samz Paul. Licensed under the GNU GPL version 3.
//
// Windows 10 (2004) and later can give one app's sound, and that of the
// processes it started, to another program (process loopback): a browser's
// sound comes from a helper process of it. The app still plays on its own
// Windows output as before: muting it there silences this copy too (measured
// 2026-12-12), so to hear it only through Hovercraft Audio the app's output is
// set to another device in Windows' Volume mixer.
//
// The copy comes in 10 ms packets on Windows' clock; a DriftBuffer hands the
// router one period of it at a time on the device's clock.
#pragma once

#include <windows.h>

#include <atomic>
#include <cstdint>
#include <mutex>
#include <string>
#include <vector>

#include "drift_buffer.h"

namespace ar {

// An app that has a sound session in Windows now (on any playback device).
struct SoundApp {
    std::string exe;    // its program file's name, lower case, without ".exe" ("chrome")
    uint32_t pid = 0;   // its top process (the one its helpers come from)
    std::string title;  // the program's own description ("Google Chrome"), or the exe
};

// Apps with a sound session now, one entry each (this router itself left out).
std::vector<SoundApp> AppsWithSound();

// The top process of a running app by its exe name (0: not running). With
// several, the one playing in Windows now (keep: the one listened to already,
// kept while it is as good as any), else the oldest.
uint32_t TopProcessOf(const std::string& exe, uint32_t keep = 0);

// "Chrome.EXE " -> "chrome"; empty if it is no usable name (a path, a
// pattern, anything a route line or the window cannot take).
inline std::string SoundAppName(const std::string& text) {
    std::string s;
    for (char c : text) s += static_cast<char>(c >= 'A' && c <= 'Z' ? c - 'A' + 'a' : c);
    while (!s.empty() && (s.back() == ' ' || s.back() == '\t' || s.back() == '\r' || s.back() == '\n')) s.pop_back();
    size_t start = 0;
    while (start < s.size() && (s[start] == ' ' || s[start] == '\t')) ++start;
    s = s.substr(start);
    if (s.size() > 4 && s.compare(s.size() - 4, 4, ".exe") == 0) s.resize(s.size() - 4);
    if (s.empty() || s.size() > 60) return {};
    for (char c : s)
        if (c == '/' || c == '\\' || c == ':' || c == '*' || c == '#' || c == '"' || static_cast<unsigned char>(c) < 32) return {};
    return s;
}

// Hovercraft Audio's own programs: never offered, never taken in (its router
// plays the mix on Windows sound: taking that in again would feed it back).
inline bool IsHovercraftItself(const std::string& exe) {
    return exe.rfind("hovercraft_audio", 0) == 0 || exe.rfind("audio_router", 0) == 0;
}

// Whether process `pid` started this one, directly or through others (an
// app's settings page that started Hovercraft Audio). Taking that app's sound
// would take in the router's own too: Windows gives an app's sound with that
// of every process it started (1.0.0 bug round, 2026-12-13).
bool StartedThisProcess(uint32_t pid);

// The lock between a sound box's copy thread and the router's audio thread.
// A plain try_lock lost the whole period whenever the other side held the lock
// at that moment (a click). The other side holds it only for a copy and never
// waits under it: wait for it a little, spinning (never sleeping), at most `us`
// microseconds (1.0.0 bug round, 2026-12-13). `lock` comes unlocked (defer_lock).
inline bool LockBriefly(std::unique_lock<std::mutex>& lock, uint32_t us = 50) {
    if (lock.try_lock()) return true;
    static const LONGLONG freq = [] {
        LARGE_INTEGER f;
        QueryPerformanceFrequency(&f);
        return f.QuadPart;
    }();
    LARGE_INTEGER t0, t;
    QueryPerformanceCounter(&t0);
    const LONGLONG most = freq * us / 1000000;
    for (;;) {
        for (int i = 0; i < 16; ++i) YieldProcessor();
        if (lock.try_lock()) return true;
        QueryPerformanceCounter(&t);
        if (t.QuadPart - t0.QuadPart > most) return false;
    }
}

class AppCapture {
public:
    AppCapture() = default;
    AppCapture(const AppCapture&) = delete;
    AppCapture& operator=(const AppCapture&) = delete;
    ~AppCapture() { Stop(); }

    // Starts the copy of pid's sound (and its children's) at this rate, handed
    // out `period` frames at a time. False: Windows refused (said in error).
    bool Start(uint32_t pid, uint32_t rate, uint32_t period, std::string& error);
    void Stop();

    // One period into l and r, on the router's audio thread. False: nothing to
    // give (not started yet, or it ran dry): l and r are silent.
    bool Pull(float* l, float* r);

    uint32_t Pid() const { return pid_; }
    uint32_t Rate() const { return rate_; }
    uint32_t Period() const { return period_; }
    // Still coming in. False once Windows stopped giving it (its audio service
    // restarted, the app's stream went away): the copy is started again then
    // (1.0.0 bug round, 2026-12-13; before, the box said "plays" in silence).
    bool Alive() const { return ok_.load(); }
    // Why it broke off, for the box's state ("" while it runs).
    std::string BrokenText() const;

private:
    static DWORD WINAPI Entry(void* self);
    void Run();

    uint32_t pid_ = 0, rate_ = 0, period_ = 0;
    HANDLE thread_ = nullptr, stop_ = nullptr, ready_ = nullptr;
    std::atomic<bool> ok_{false};
    std::atomic<long> broken_{0};  // the failing HRESULT once Windows stopped giving it
    std::string error_;
    std::mutex mu_;  // the drift buffer, between the capture thread and the audio thread
    DriftBuffer drift_;
};

}  // namespace ar
