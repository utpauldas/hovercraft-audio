// Hovercraft Audio - the shared memory between the router and every app's driver.
// Copyright (C) 2026 Samz Paul. Licensed under the GNU GPL version 3.
//
// One router process owns the real sound device and its clock. Every app that
// opens the driver gets one client slot here. Each period ("cycle") the router
//   1. fills every running slot's in[b] (b = cycle & 1),
//   2. sets goCycle and signals the slot's Go event,
//   3. waits (up to a deadline) for every slot's Done event,
//   4. mixes the slots' out[b] into the device.
// The driver hands the host pointers straight into in[]/out[], so audio is
// never copied on the driver side.
#pragma once

#include <windows.h>

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <string>

#include "names.h"

namespace ar {

constexpr uint32_t kMagic = 0x31545241;  // "ART1"
constexpr uint32_t kVersion = 1;
// Apps on the router at once: 16 (owner, 2026-12-12; 8 up to 0.3.5). The first
// 8 places stay where they always were, in the Header, so a driver of 0.3.5 or
// older still loaded in an app finds them as before; places 9-16 are in a
// second shared memory (ExtraSlots) that only newer drivers know.
constexpr int kMainSlots = 8;
constexpr int kExtraSlots = 8;
constexpr int kMaxClients = kMainSlots + kExtraSlots;
constexpr int kClientChannels = 32;      // per direction, per app
constexpr int kDeviceMaxChannels = 32;
constexpr int kMaxFrames = 4096;
constexpr int kAppNameLen = 64;

// Names of the kernel objects. "Local\" keeps them inside the signed-in session.
// AR_ID_W (names.h) is AudioRouterDev in the dev build, AudioRouter in the release.
constexpr const wchar_t* kShmName = L"Local\\" AR_ID_W L".Shm";
constexpr const wchar_t* kRouterMutexName = L"Local\\" AR_ID_W L".Router";
// The control pipe: one for each Windows session (two signed-in users each
// have their own router; up to 0.3.0 one name served the whole PC, and an
// elevated setup in one session stopped the other user's router: review,
// 2026-12-12). The old name is tried only by a caller that asks for it (PipeCall's
// oldName): no router since 1.0.0 serves it, and any local account could hold
// it (audit of 1.2.0, RTR-2).
constexpr const wchar_t* kOldPipeName = L"\\\\.\\pipe\\" AR_ID_W;
inline std::wstring PipeName() {
    DWORD session = 0;
    ProcessIdToSessionId(GetCurrentProcessId(), &session);
    return std::wstring(kOldPipeName) + L"." + std::to_wstring(session);
}
constexpr const wchar_t* kGoEventFmt = L"Local\\" AR_ID_W L".Go.%d";
constexpr const wchar_t* kDoneEventFmt = L"Local\\" AR_ID_W L".Done.%d";

enum SlotState : uint32_t {
    kSlotFree = 0,
    kSlotClaimed = 1,   // driver open, not streaming
    kSlotRunning = 2,   // streaming: the router sends Go every cycle
};

struct alignas(64) ClientSlot {
    std::atomic<uint32_t> state;
    std::atomic<uint32_t> pid;
    wchar_t app[kAppNameLen];           // the app's name, e.g. "Ableton Live 12 Beta"
    std::atomic<uint32_t> activeIn;     // bit mask: input channels the host uses
    std::atomic<uint32_t> activeOut;    // bit mask: output channels the host uses
    std::atomic<uint64_t> goCycle;      // the cycle the router asked for
    std::atomic<uint64_t> doneCycle;    // the last cycle whose out[] is ready
    std::atomic<uint64_t> lateCount;    // cycles the app missed the deadline
    std::atomic<uint64_t> cyclesDone;
    float peakIn[kClientChannels];      // meters for the GUI (written by the router)
    float peakOut[kClientChannels];
    // A sample rate the app asked for and did not get (0: none), for the window
    // to say so (owner, 2026-12-20: FL Studio asked 44100 on a 48000 device).
    // It sits in what was padding before "in": the layout is the same as 1.0.0's,
    // so drivers and routers of both versions still work together (asserts below).
    std::atomic<uint32_t> askedRate;
    alignas(64) float in[2][kClientChannels][kMaxFrames];   // router -> app
    alignas(64) float out[2][kClientChannels][kMaxFrames];  // app -> router
};
static_assert(offsetof(ClientSlot, peakOut) == 304 && offsetof(ClientSlot, askedRate) == 432 && offsetof(ClientSlot, in) == 448,
              "ClientSlot's layout is shared with the drivers of older versions: it may not move");

// ---------------------------------------------------------------------------
// "Straight to the device" (pass-through). While no router runs, every app on
// Hovercraft Audio plays straight to the device chosen in device.txt, as if it had
// opened that device itself (no cables between apps then). This small table,
// apart from Header (so drivers already loaded keep working with a new router
// after an update), says who holds the device:
//   - a driver writes its pid into a free holder entry BEFORE it looks whether a
//     router is there, and only then opens the device;
//   - the router writes its pid into routerPid BEFORE it looks at the holders,
//     and opens the device only once every holder has let go (or died).
// Each side writes its own mark before it reads the other's, so one of them
// always sees the other. A driver that sees a router asks its app to restart
// (kAsioResetRequest); the app's new start goes through the router.
// A page-file section starts zeroed: whoever creates it first needs no setup.
constexpr const wchar_t* kDirectName = L"Local\\" AR_ID_W L".Direct1";
constexpr int kMaxHolders = 16;

struct DirectHolder {
    std::atomic<uint32_t> pid;       // 0: free. Claimed with compare-exchange.
    std::atomic<uint32_t> holding;   // 1 while the device is open in that app
    // The chosen ASIO device (single-client): 1 holds it to play (others go to
    // Windows sound, the router does not open it); 2 only looks at it for a
    // moment (its rate and buffer, when the app opens the driver).
    std::atomic<uint32_t> asio;
    wchar_t app[kAppNameLen];        // for the window and the router's log
};

// An app's name in a slot or a holder entry also carries its start time, in
// the last places of app[] (names are cut at kStampAt - 1 characters, so a 0
// always comes first: older routers read only the name): a pid that Windows
// has given to another process since (the app crashed and its entry stayed)
// is then told apart from the app (review, 2026-12-12: the router refused the
// interface, "X still plays straight to it", while an unrelated program had
// that pid). Entries of drivers up to 0.3.0 carry none: the pid alone counts.
constexpr int kStampAt = kAppNameLen - 5;
constexpr wchar_t kStampMark = 0x5354;

inline uint64_t ProcessStartTime(uint32_t pid) {
    HANDLE h = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid);
    if (!h) return 0;
    FILETIME created{}, ended{}, kernel{}, user{};
    const bool ok = GetProcessTimes(h, &created, &ended, &kernel, &user) != 0;
    CloseHandle(h);
    return ok ? (static_cast<uint64_t>(created.dwHighDateTime) << 32) | created.dwLowDateTime : 0;
}

// The app's name and start time into an entry it has claimed (before it sets
// it to playing): the mark goes last, so a half-written stamp is never read.
inline void WriteAppStamp(wchar_t* app, const std::wstring& name, uint64_t started) {
    volatile wchar_t* a = app;
    a[kStampAt] = 0;
    std::atomic_thread_fence(std::memory_order_seq_cst);
    for (int i = 0; i < kStampAt; ++i) a[i] = i < kStampAt - 1 && i < static_cast<int>(name.size()) ? name[i] : 0;
    for (int i = 0; i < 4; ++i) a[kStampAt + 1 + i] = static_cast<wchar_t>((started >> (16 * i)) & 0xffff);
    std::atomic_thread_fence(std::memory_order_seq_cst);
    a[kStampAt] = started ? kStampMark : 0;
}

inline bool AppStarted(const wchar_t* app, uint64_t& started) {
    const volatile wchar_t* a = app;
    if (a[kStampAt] != kStampMark) return false;
    std::atomic_thread_fence(std::memory_order_seq_cst);
    uint64_t t = 0;
    for (int i = 0; i < 4; ++i) t |= static_cast<uint64_t>(static_cast<uint16_t>(a[kStampAt + 1 + i])) << (16 * i);
    std::atomic_thread_fence(std::memory_order_seq_cst);
    if (a[kStampAt] != kStampMark) return false;  // rewritten meanwhile
    started = t;
    return true;
}

// The name and start time taken out of an entry, BEFORE its pid is cleared (or
// before a free one is claimed): an entry that kept the last app's start time
// was taken for a reused pid while the next app had claimed it but not yet
// written its own, and freed under it (1.0.0 bug round, 2026-12-13).
inline void ClearAppStamp(wchar_t* app) {
    volatile wchar_t* a = app;
    a[kStampAt] = 0;  // the mark first: a half-cleared stamp is never read
    std::atomic_thread_fence(std::memory_order_seq_cst);
    for (int i = 0; i < 4; ++i) a[kStampAt + 1 + i] = 0;
    a[0] = 0;
    std::atomic_thread_fence(std::memory_order_seq_cst);
}

// The entry's pid belongs to another process now than the app that wrote it.
inline bool AppPidReused(const wchar_t* app, uint32_t pid) {
    uint64_t want = 0;
    if (!pid || !AppStarted(app, want)) return false;
    const uint64_t now = ProcessStartTime(pid);
    return now && now != want;
}

inline void WriteHolderApp(DirectHolder& h, const std::wstring& name, uint64_t started) { WriteAppStamp(h.app, name, started); }
inline bool HolderStarted(const DirectHolder& h, uint64_t& started) { return AppStarted(h.app, started); }
inline bool HolderPidReused(const DirectHolder& h, uint32_t pid) { return AppPidReused(h.app, pid); }

struct DirectTable {
    // 0: no router. Set once the router is past its start checks (so a router
    // started at sign-in with "Start with Windows" off never shows up here),
    // cleared after it has closed the device.
    std::atomic<uint32_t> routerPid;
    // GetTickCount64 until which a router that quit for an update is expected
    // back: drivers wait for it instead of going straight to the device.
    std::atomic<uint64_t> restartUntil;
    // The device as an app playing straight to it last saw it, so the router can
    // tell apps its rate and buffer before it has opened the device itself.
    std::atomic<uint32_t> lastRate;
    std::atomic<uint32_t> lastFrames;
    // GetTickCount64 when a router last went away (quit or crashed): right after
    // it an ASIO interface may be free only a moment later, so drivers retry.
    std::atomic<uint64_t> routerLeftAt;
    DirectHolder holders[kMaxHolders];
};

struct Header {
    uint32_t magic;
    uint32_t version;
    std::atomic<uint32_t> routerPid;
    std::atomic<uint32_t> streaming;     // 1 while the router's clock runs
    std::atomic<uint32_t> sampleRate;
    std::atomic<uint32_t> bufferFrames;
    std::atomic<uint32_t> deviceIn;      // channels
    std::atomic<uint32_t> deviceOut;
    std::atomic<uint32_t> inputLatency;  // frames the device adds on top of one buffer
    std::atomic<uint32_t> outputLatency;
    std::atomic<uint32_t> configGeneration;  // changes when rate or buffer changes
    std::atomic<uint64_t> cycle;
    std::atomic<uint64_t> samplePos;     // frames at the start of the current cycle
    std::atomic<int64_t> cycleQpc;       // QueryPerformanceCounter at the cycle's start
    std::atomic<uint64_t> deviceGlitches;
    wchar_t deviceName[128];
    float peakDevIn[kDeviceMaxChannels];
    float peakDevOut[kDeviceMaxChannels];
    ClientSlot slots[kMainSlots];
};

// Places 9-16 (see kMaxClients). Made by the router next to the Header.
constexpr const wchar_t* kExtraShmName = L"Local\\" AR_ID_W L".Shm2";
constexpr uint32_t kExtraMagic = 0x32545241;  // "ART2"
struct ExtraSlots {
    uint32_t magic;
    uint32_t version;
    ClientSlot slots[kExtraSlots];
};

// Place s (0..kMaxClients-1) in the Header or in ExtraSlots; null when it is in
// ExtraSlots and that is not there.
inline ClientSlot* SlotIn(Header* h, ExtraSlots* x, int s) {
    if (s < kMainSlots) return h ? &h->slots[s] : nullptr;
    return x ? &x->slots[s - kMainSlots] : nullptr;
}

}  // namespace ar
