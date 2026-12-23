// Hovercraft Audio - the ASIO driver that every app loads.
// Copyright (C) 2026 Samz Paul. Licensed under the GNU GPL version 3.
// Uses the Steinberg ASIO SDK under its GPLv3 option.
// ASIO is a registered trademark of Steinberg Media Technologies GmbH.
//
// Two ways to play, chosen each time the app opens the driver:
//
// Through the router ("routed"), while Hovercraft Audio runs: the driver moves no
// audio itself. It takes a slot in the router's shared memory, hands the app
// pointers straight into that slot, and calls the app's bufferSwitch each time
// the router says "go". The router runs the cables between apps.
//
// Straight to the device ("direct"), while Hovercraft Audio is not running: the
// driver opens the device chosen in device.txt itself, inside the app, as if
// the app had chosen that device (Focusrite, or Windows sound). The app still
// sees 32 inputs and 32 outputs; channel k goes to the device's channel k.
// An ASIO interface that takes several apps at once (the Focusrite) plays for
// the next app too; one that takes one app at a time plays for the first, and
// the next app plays on Windows sound (shared) instead.
//
// Moving between the two: when the router starts, a direct driver asks its app
// to restart (kAsioResetRequest), lets go of the device, and the app's new
// start goes through the router; when the router quits or crashes, a routed
// driver asks its app to restart and the new start plays straight again.
// An app that does not restart when asked (butt, through PortAudio, which
// ignores the request: 2026-12-11) is moved by the driver itself after 1.5 s:
// its buffers stay as they are, the router's audio is copied in and out of
// them, and the device stays open but silent until the app lets go of it; when
// the router goes, it is moved back onto the device the same way.
// Who holds the device is kept in a small table (protocol.h DirectTable), so the
// router never opens the device while an app still holds it.
//
// The driver never starts the router (it starts from its icon). An app never
// changes the sample rate through it: the rate is the device's own, or the one
// chosen in Hovercraft Audio's Settings (device.txt), which an interface is set
// to when it is opened, here as in the router (audit of 1.2.0, DEV-11: this
// said the driver never changes a device's rate).
#include <windows.h>
#include <avrt.h>
#include <mmsystem.h>
#include <objbase.h>
#include <olectl.h>

#include <algorithm>
#include <atomic>
#include <cstdarg>
#include <cstdio>
#include <cstring>
#include <memory>
#include <mutex>
#include <new>
#include <string>
#include <vector>

#include "asiosys.h"
#include "asio.h"
#include "iasiodrv.h"

#include "../common/full_speed.h"
#include "../common/protocol.h"
#include "../common/rates.h"
#include "../common/sample_format.h"
#include "../common/state.h"
#include "device.h"
#include "driver_logic.h"
#include "version.h"

namespace {

using namespace ar;

// The class id and name differ between the dev build and the release (names.h).
const CLSID kClsid = AR_CLSID_INIT;
// The name apps list it by ("Hovercraft"; the program is "Hovercraft Audio").
const char kDriverName[] = AR_DRIVER_NAME;
// The version apps are given (0.3.8 -> 308; it was 2 up to 0.3.7, owner 2026-12-12).
const long kDriverVersion = AR_VERSION_NUMBER;
const uint32_t kNoReset = 0xffffffffu;
// An app asked to restart (a router came or went) that has not within this
// long is moved by the driver itself (it ignores the request).
constexpr ULONGLONG kMoveAfterMs = 1500;
// ...and tried again until this long after the router came (it waits up to 8 s
// for the apps that play straight before it opens its device).
constexpr ULONGLONG kMoveGiveUpMs = 12000;
// An app on the router that was asked to restart (the router went, or changed
// its rate or buffer) and has not within this long is put straight onto the
// device by the driver itself (it ignores the request). Longer than the move
// above: an app that does restart (Live) takes a moment for it.
constexpr ULONGLONG kParkAfterMs = 2500;

HMODULE g_module = nullptr;
std::atomic<long> g_objects{0};
std::atomic<long> g_locks{0};

std::wstring ModuleDir() {
    wchar_t path[MAX_PATH];
    GetModuleFileNameW(g_module, path, MAX_PATH);
    std::wstring p = path;
    return p.substr(0, p.find_last_of(L"\\/"));
}

std::wstring AppName() {
    wchar_t buf[kAppNameLen];
    // (A value too long for buf is not written into it: the size needed comes back.)
    const DWORD n = GetEnvironmentVariableW(L"AUDIO_ROUTER_APP_NAME", buf, kAppNameLen);
    if (n > 0 && n < static_cast<DWORD>(kAppNameLen)) return buf;
    wchar_t path[MAX_PATH];
    GetModuleFileNameW(nullptr, path, MAX_PATH);
    std::wstring p = path;
    p = p.substr(p.find_last_of(L"\\/") + 1);
    const size_t dot = p.rfind(L'.');
    if (dot != std::wstring::npos) p = p.substr(0, dot);
    return p;
}

std::string Utf8(const std::wstring& w) {
    if (w.empty()) return {};
    const int n = WideCharToMultiByte(CP_UTF8, 0, w.c_str(), -1, nullptr, 0, nullptr, nullptr);
    std::string s(static_cast<size_t>(n > 0 ? n - 1 : 0), '\0');
    if (n > 1) WideCharToMultiByte(CP_UTF8, 0, w.c_str(), -1, s.data(), n, nullptr, nullptr);
    return s;
}

std::wstring Wide(const std::string& s) {
    if (s.empty()) return {};
    const int n = MultiByteToWideChar(CP_UTF8, 0, s.c_str(), -1, nullptr, 0);
    std::wstring w(static_cast<size_t>(n > 0 ? n - 1 : 0), L'\0');
    if (n > 1) MultiByteToWideChar(CP_UTF8, 0, s.c_str(), -1, w.data(), n);
    return w;
}

void SetSamples(ASIOSamples& s, uint64_t v) {
    s.hi = static_cast<unsigned long>(v >> 32);
    s.lo = static_cast<unsigned long>(v & 0xffffffffu);
}

void SetStamp(ASIOTimeStamp& s, uint64_t v) {
    s.hi = static_cast<unsigned long>(v >> 32);
    s.lo = static_cast<unsigned long>(v & 0xffffffffu);
}

const std::wstring& StateDir() {
    static const std::wstring dir = [] {
        std::wstring d = StateDirFor(ModuleDir());
        // Audio Router's choices come along here too: after a silent install by a
        // deployment tool no router has run yet, and an app plays straight to the
        // device in the copied device.txt (review, 2026-12-12).
        TakeOldState(d);
        return d;
    }();
    return dir;
}

// Our threads keep this DLL loaded until they have ended: an app may release
// the driver (and COM unload the DLL) while one of them still finishes.
HMODULE PinModule() {
    HMODULE m = nullptr;
    GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS, reinterpret_cast<LPCWSTR>(&PinModule), &m);
    return m;
}

void EndPinnedThread(HMODULE m) {
    if (m) FreeLibraryAndExitThread(m, 0);
}

// The router (pid) this process could not join: no use asking the app to
// restart for it again and again (it would only play straight once more).
std::atomic<uint32_t> g_failedRouter{0};
std::atomic<bool> g_failedForGood{false};  // it is of another version: never again

// What a restart request on its way (RestartSoon, below) shares with the driver
// that sent it: the gate, which the driver closes when the app lets go of its
// buffers or of the driver (nothing is called after that), and the callbacks
// the app gave last (never an older set, which it need not keep). The request
// used to call the pointer it was started with, 300 ms later, whatever the app
// had done meanwhile (audit of 1.2.0, DRV-3).
struct RestartAsks {
    CallGate gate;  // driver_logic.h
    std::atomic<ASIOCallbacks*> cb{nullptr};
};

// Asks an app to restart its audio a moment later, from a thread of ours: for
// a createBuffers that had to refuse (the device changed under it), where the
// app's own call is still running.
void RestartSoon(std::shared_ptr<RestartAsks> asks) {
    if (!asks) return;
    struct Arg {
        std::shared_ptr<RestartAsks> asks;
        HMODULE mod;
    };
    auto* a = new Arg{std::move(asks), PinModule()};
    HANDLE t = CreateThread(
        nullptr, 0,
        [](void* p) -> DWORD {
            Arg a = std::move(*static_cast<Arg*>(p));
            delete static_cast<Arg*>(p);
            Sleep(300);
            if (a.asks->gate.Enter()) {
                ASIOCallbacks* cb = a.asks->cb.load();
                if (cb && cb->asioMessage) cb->asioMessage(kAsioResetRequest, 0, nullptr, nullptr);
                a.asks->gate.Leave();
            }
            // (Let go of here: the thread may end inside EndPinnedThread.)
            const HMODULE mod = a.mod;
            a.asks.reset();
            EndPinnedThread(mod);
            return 0;
        },
        a, 0, nullptr);
    if (t) CloseHandle(t);
    else {
        if (a->mod) FreeLibrary(a->mod);
        delete a;
    }
}

// ---------------------------------------------------------------------------
// driver.log in the state folder: what the driver did inside which app, so a
// problem in someone's set can be read afterwards. Never written from an audio
// thread. Kept small: at 512 KB it starts again (the old one as driver.log.old).

CRITICAL_SECTION g_logLock;

void DLog(const char* fmt, ...) {
    char msg[600];
    va_list ap;
    va_start(ap, fmt);
    std::vsnprintf(msg, sizeof msg, fmt, ap);
    va_end(ap);
    SYSTEMTIME t;
    GetLocalTime(&t);
    static const std::string app = Utf8(AppName());
    char line[800];
    const int n = std::snprintf(line, sizeof line, "%04d-%02d-%02d %02d:%02d:%02d.%03d pid %lu %s: %s\r\n", t.wYear, t.wMonth,
                                t.wDay, t.wHour, t.wMinute, t.wSecond, t.wMilliseconds, GetCurrentProcessId(), app.c_str(), msg);
    if (n <= 0) return;
    EnterCriticalSection(&g_logLock);
    CreateDirectoryW(StateDir().c_str(), nullptr);
    const std::wstring path = StateDir() + L"\\driver.log";
    WIN32_FILE_ATTRIBUTE_DATA fa;
    if (GetFileAttributesExW(path.c_str(), GetFileExInfoStandard, &fa) && (fa.nFileSizeHigh || fa.nFileSizeLow > 512 * 1024))
        MoveFileExW(path.c_str(), (path + L".old").c_str(), MOVEFILE_REPLACE_EXISTING);
    HANDLE h = CreateFileW(path.c_str(), FILE_APPEND_DATA, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr,
                           OPEN_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (h != INVALID_HANDLE_VALUE) {
        DWORD wrote = 0;
        WriteFile(h, line, static_cast<DWORD>(std::min(n, static_cast<int>(sizeof line) - 1)), &wrote, nullptr);
        CloseHandle(h);
    }
    LeaveCriticalSection(&g_logLock);
}

// ---------------------------------------------------------------------------
// Whether a process runs. Unknown (no right to look, e.g. it runs as
// administrator): taken as running.

bool ProcessGone(uint32_t pid) {
    if (!pid) return true;
    HANDLE h = OpenProcess(SYNCHRONIZE, FALSE, pid);
    if (!h) return GetLastError() == ERROR_INVALID_PARAMETER;
    const bool gone = WaitForSingleObject(h, 0) == WAIT_OBJECT_0;
    CloseHandle(h);
    return gone;
}

// The same, for one process looked at again and again (keeps its handle).
class PidWatch {
public:
    ~PidWatch() { Reset(); }
    void Reset() {
        if (h_) CloseHandle(h_);
        h_ = nullptr;
        pid_ = 0;
        gone_ = false;
    }
    bool Alive(uint32_t pid) {
        if (!pid) return false;
        if (pid != pid_) {
            Reset();
            pid_ = pid;
            h_ = OpenProcess(SYNCHRONIZE, FALSE, pid);
            gone_ = !h_ && GetLastError() == ERROR_INVALID_PARAMETER;
        }
        if (h_) return WaitForSingleObject(h_, 0) == WAIT_TIMEOUT;
        return !gone_;
    }

private:
    HANDLE h_ = nullptr;
    uint32_t pid_ = 0;
    bool gone_ = false;
};

// ---------------------------------------------------------------------------
// The device opened inside the app ("direct").
//
// An ASIO interface is opened, started, stopped and closed on the app's own
// thread (it is an apartment-threaded COM object, like this driver); it calls
// the cycle on its own audio thread. Windows sound and the test clock run on a
// thread of ours, which also opens and closes them.

class DirectEngine {
public:
    ~DirectEngine() { Close(); }

    // standIn: not the chosen device but what an app plays on when that one
    // cannot be used (taken, or not plugged in): Windows sound (shared, with its
    // microphone when inputs are asked for: DirectMicrophone), or for the test
    // clock a second test clock anyone may use.
    // For a device the driver opens by itself, off the app's thread (an app on
    // the router that went): an ASIO interface then runs on a thread of ours as
    // well, which opens and closes it (an apartment-threaded COM object with a
    // window of its own); frames: the buffer the app has already.
    void OffAppThread(uint32_t frames) {
        ownThread_ = true;
        wantFrames_ = frames;
    }

    bool Open(const DeviceChoice& c, bool standIn, HWND parent, std::string& error) {
        Close();
        // The rate and buffer chosen in the window's Settings (device.txt; 0:
        // the device's own), as the router uses them (owner, 2026-12-13).
        const uint32_t chosenRate = c.rate >= 8000 && c.rate <= 384000 ? c.rate : 0;
        const uint32_t chosenFrames = c.frames >= 16 ? c.frames : 0;
        if (!standIn && c.kind == "asio" && !ownThread_) {
            DeviceConfig cfg;
            cfg.asioName = Wide(c.name);
            cfg.parent = parent;
            cfg.boost = false;  // the interface's own thread, inside the app: left as it is
            cfg.chosenRate = chosenRate;
            cfg.frames = chosenFrames;
            cfg.forceFrames = chosenFrames != 0;
            asio_ = MakeAsioDevice();
            if (!asio_->Open(cfg, error)) {
                asio_.reset();
                return false;
            }
            isAsio_ = true;
            Take(*asio_);
            name_ = cfg.asioName;
            return true;
        }
        isAsio_ = !standIn && c.kind == "asio";  // (here only off the app's thread)
        loop_ = std::make_shared<Loop>();
        Loop& l = *loop_;
        l.asio = isAsio_;
        l.null = !l.asio && c.kind == "null";
        if (l.asio) {
            l.cfg.asioName = Wide(c.name);
            l.cfg.boost = false;
            l.cfg.frames = wantFrames_;
            l.cfg.forceFrames = wantFrames_ != 0;
            l.cfg.chosenRate = chosenRate;
        } else if (l.null) {
            l.cfg.rate = c.rate ? c.rate : 48000;
            l.cfg.frames = wantFrames_ ? wantFrames_ : c.frames ? c.frames : 128;
            l.cfg.loopback = c.loopback;
            l.cfg.exclusive = c.exclusive && !standIn;
        } else {
            l.cfg.mode = "shared";  // other programs keep their sound on it
            // the smallest period Windows offers at or above this
            l.cfg.frames = wantFrames_ ? wantFrames_ : chosenFrames ? chosenFrames : 128;
            l.cfg.capture = DirectMicrophone(c, standIn);
            l.cfg.chosenRate = chosenRate;  // Windows converts to its own
        }
        l.cmd = CreateEventW(nullptr, FALSE, FALSE, nullptr);
        l.ack = CreateEventW(nullptr, FALSE, FALSE, nullptr);
        auto* keep = new LoopArg{loop_, PinModule()};
        l.thread = CreateThread(nullptr, 0, &DirectEngine::LoopEntry, keep, 0, nullptr);
        if (!l.thread) {
            if (keep->mod) FreeLibrary(keep->mod);
            delete keep;
            loop_.reset();
            error = "no thread for the device";
            return false;
        }
        if (WaitForSingleObject(l.ack, 8000) != WAIT_OBJECT_0) {
            error = "the device did not answer in 8 s";
            Close();
            return false;
        }
        if (!l.opened) {
            error = l.error;
            Close();
            return false;
        }
        rate_ = l.rate;
        frames_ = l.frames;
        in_ = l.in;
        out_ = l.out;
        inLat_ = l.inLat;
        outLat_ = l.outLat;
        name_ = standIn && l.null ? L"Test clock (stand-in)" : l.name;
        return true;
    }

    void Close() {
        Stop();
        asio_.reset();  // on the app's thread, where it was opened
        if (loop_) {
            Loop& l = *loop_;
            if (l.thread) {
                l.order.store(kClose);
                SetEvent(l.cmd);
                if (WaitForSingleObject(l.thread, 4000) == WAIT_OBJECT_0) CloseHandle(l.thread);
                // else: it hangs in the device; it ends by itself and frees its share
            }
            loop_.reset();
        }
    }

    bool Start(Device::Cycle fn, std::string& error) {
        if (asio_) {
            asio_->SetCycle([this, fn](float* const* in, float* const* out) {
                fn(in, out);
                periods_.fetch_add(1, std::memory_order_relaxed);
            });
            if (!asio_->Start(error)) {
                asio_->SetCycle(nullptr);
                return false;
            }
            started_ = true;
            return true;
        }
        if (!loop_) return false;
        Loop& l = *loop_;
        l.fn = [this, fn](float* const* in, float* const* out) {
            fn(in, out);
            periods_.fetch_add(1, std::memory_order_relaxed);
        };
        l.order.store(kStart);
        SetEvent(l.cmd);
        if (WaitForSingleObject(l.ack, 4000) != WAIT_OBJECT_0 || !l.started) {
            error = l.error.empty() ? "the device would not start" : l.error;
            return false;
        }
        started_ = true;
        return true;
    }

    void Stop() {
        if (!started_) return;
        started_ = false;
        if (asio_) {
            asio_->Stop();  // waits for a cycle under way
            asio_->SetCycle(nullptr);
            return;
        }
        if (loop_) {
            Loop& l = *loop_;
            l.order.store(kStop);
            SetEvent(l.cmd);
            WaitForSingleObject(l.ack, 3000);
        }
    }

    // A device on our own thread passes these on through its Loop (only the one
    // on the app's thread did: 1.0.0 bug round, 2026-12-13).
    bool NeedsReopen() const {
        if (asio_) return asio_->NeedsReopen();
        return loop_ && loop_->asks.reopen.load();
    }
    bool SettingsChanged() const {
        if (asio_) return asio_->SettingsChanged();
        return loop_ && loop_->asks.settingsChanged.load();
    }
    void ClearReopen() {
        if (asio_) {
            asio_->ClearReopen();
        } else if (loop_) {
            loop_->asks.reopen.store(false);
            loop_->asks.settingsChanged.store(false);
        }
    }
    uint32_t TakeNotes() {
        if (asio_) return asio_->TakeNotes();
        return loop_ ? loop_->asks.notes.exchange(0) : 0;
    }
    // Times Windows sound was opened again on a new default device since the last call.
    uint32_t TakeSwitched() { return loop_ ? loop_->asks.switched.exchange(0) : 0; }
    bool OpenPanel() { return asio_ && asio_->OpenPanel(); }
    uint64_t Periods() const { return periods_.load(std::memory_order_relaxed); }
    bool IsAsio() const { return isAsio_; }
    bool Started() const { return started_; }
    bool OwnThread() const { return ownThread_; }
    uint32_t Rate() const { return rate_; }
    uint32_t Frames() const { return frames_; }
    uint32_t In() const { return in_; }
    uint32_t Out() const { return out_; }
    uint32_t InLat() const { return inLat_; }
    uint32_t OutLat() const { return outLat_; }
    const std::wstring& Name() const { return name_; }

private:
    enum : int { kNone = 0, kStart = 1, kStop = 2, kClose = 3 };

    // Shared with the device's thread, which may outlive this object for a
    // moment if a device hangs.
    struct Loop {
        bool null = false;
        bool asio = false;  // an ASIO interface, opened off the app's thread (OffAppThread)
        DeviceConfig cfg;
        HANDLE cmd = nullptr, ack = nullptr, thread = nullptr;
        std::atomic<int> order{kNone};
        Device::Cycle fn;
        bool opened = false, started = false;
        std::string error;
        uint32_t rate = 0, frames = 0, in = 0, out = 0, inLat = 0, outLat = 0;
        std::wstring name;
        DeviceAsks asks;  // what the device asked for, to the watcher (driver_logic.h)
        ~Loop() {
            if (cmd) CloseHandle(cmd);
            if (ack) CloseHandle(ack);
        }
    };

    struct LoopArg {
        std::shared_ptr<Loop> loop;
        HMODULE mod;
    };

    static DWORD WINAPI LoopEntry(void* p) {
        LoopArg* a = static_cast<LoopArg*>(p);
        std::shared_ptr<Loop> keep = std::move(a->loop);
        const HMODULE mod = a->mod;
        delete a;
        Run(*keep);
        keep.reset();
        EndPinnedThread(mod);
        return 0;
    }

    // Waits for an order; an ASIO interface's window gets its messages meanwhile.
    static void WaitOrder(Loop& l) {
        if (!l.asio) {
            WaitForSingleObject(l.cmd, INFINITE);
            return;
        }
        while (MsgWaitForMultipleObjects(1, &l.cmd, FALSE, INFINITE, QS_ALLINPUT) == WAIT_OBJECT_0 + 1) {
            MSG m;
            while (PeekMessageW(&m, nullptr, 0, 0, PM_REMOVE)) {
                TranslateMessage(&m);
                DispatchMessageW(&m);
            }
        }
    }

    static void Run(Loop& l) {
        // An ASIO driver makes this thread a single-threaded apartment itself.
        if (!l.asio) CoInitializeEx(nullptr, COINIT_MULTITHREADED);
        std::unique_ptr<Device> dev = l.asio ? MakeAsioDevice() : l.null ? MakeNullDevice() : MakeWasapiDevice();
        l.opened = dev->Open(l.cfg, l.error);
        if (l.opened) {
            l.rate = dev->Rate();
            l.frames = dev->Frames();
            l.in = dev->InChannels();
            l.out = dev->OutChannels();
            l.inLat = dev->InLatency();
            l.outLat = dev->OutLatency();
            l.name = dev->Name();
        }
        SetEvent(l.ack);
        if (!l.opened) {
            dev.reset();
            if (!l.asio) CoUninitialize();
            return;
        }
        std::vector<std::vector<float>> inBuf(l.in, std::vector<float>(l.frames)), outBuf(l.out, std::vector<float>(l.frames));
        std::vector<float*> inP(l.in), outP(l.out);
        for (uint32_t c = 0; c < l.in; ++c) inP[c] = inBuf[c].data();
        for (uint32_t c = 0; c < l.out; ++c) outP[c] = outBuf[c].data();
        for (;;) {
            WaitOrder(l);
            const int order = l.order.load();
            if (order == kClose) break;
            if (order != kStart) continue;
            if (dev->RunsCycles()) {
                // ASIO: the interface calls the cycle on its own thread; this one
                // passes its window's messages until told to stop.
                dev->SetCycle(l.fn);
                l.started = dev->Start(l.error);
                SetEvent(l.ack);
                if (l.started) {
                    // What it asks for (a reset, new latencies, a resync) goes to the
                    // watcher, and its window keeps getting its messages (it only
                    // slept from its first such ask on: 1.0.0 bug round, 2026-12-13).
                    while (l.order.load() == kStart) IdleAndPassOn(*dev, l.asks, 50);
                    dev->Stop();
                }
                dev->SetCycle(nullptr);
                const bool was = l.started;
                l.started = false;
                l.fn = nullptr;
                if (was) SetEvent(l.ack);
                if (l.order.load() == kClose) break;
                continue;
            }
            l.started = dev->Start(l.error);
            SetEvent(l.ack);
            if (!l.started) continue;
            DWORD task = 0;
            HANDLE mm = AvSetMmThreadCharacteristicsW(L"Pro Audio", &task);
            if (mm) AvSetMmThreadPriority(mm, AVRT_PRIORITY_CRITICAL);
            ar::FullSpeedThread();
            bool lost = false;      // Windows sound went, and none at the app's format came back yet
            ULONGLONG retryAt = 0;  // ...looked for again from then
            while (l.order.load() == kStart) {
                if (!l.null && (lost || dev->NeedsReopen())) {
                    // Windows' default device changed (or the device went): Windows
                    // sound opened again here, on the default now. At the app's rate
                    // and buffer the app plays on as before, without a restart (it
                    // stopped for good: 1.0.0 bug round, 2026-12-13); else the
                    // watcher asks it to restart, and this looks again every second.
                    const ULONGLONG now = GetTickCount64();
                    if (now < retryAt) {
                        Sleep(20);
                        continue;
                    }
                    const bool back = ReopenAtFormat(dev, l.rate, l.frames, [&l]() -> std::unique_ptr<Device> {
                        std::unique_ptr<Device> d = MakeWasapiDevice();
                        std::string err;
                        if (!d->Open(l.cfg, err)) d.reset();
                        return d;
                    });
                    if (!back) {
                        lost = true;
                        retryAt = now + 1000;
                        l.asks.settingsChanged.store(true);
                        l.asks.reopen.store(true);
                        continue;
                    }
                    lost = false;
                    // Its channels may differ: room for them, and silence where it has none.
                    FitBuffers(l.frames, dev->InChannels(), inBuf, inP);
                    FitBuffers(l.frames, dev->OutChannels(), outBuf, outP);
                    l.asks.switched.fetch_add(1);
                }
                if (!dev->WaitPeriod(200)) continue;  // no period: the watcher sees the stall
                if (l.order.load() != kStart) break;
                dev->ReadInput(inP.data());
                l.fn(inP.data(), outP.data());
                dev->WriteOutput(outP.data());
            }
            dev->Stop();
            if (mm) AvRevertMmThreadCharacteristics(mm);
            l.started = false;
            l.fn = nullptr;
            SetEvent(l.ack);
            if (l.order.load() == kClose) break;
        }
        dev.reset();
        if (!l.asio) CoUninitialize();
    }

    // The loop's buffers, at least `channels` of them (a device opened again may
    // have more), all silent.
    static void FitBuffers(uint32_t frames, uint32_t channels, std::vector<std::vector<float>>& buf, std::vector<float*>& ptr) {
        if (buf.size() < channels) buf.resize(channels, std::vector<float>(frames));
        ptr.resize(buf.size());
        for (size_t c = 0; c < buf.size(); ++c) {
            std::fill(buf[c].begin(), buf[c].end(), 0.0f);
            ptr[c] = buf[c].data();
        }
    }

    void Take(Device& d) {
        rate_ = d.Rate();
        frames_ = d.Frames();
        in_ = d.InChannels();
        out_ = d.OutChannels();
        inLat_ = d.InLatency();
        outLat_ = d.OutLatency();
    }

    std::unique_ptr<Device> asio_;
    std::shared_ptr<Loop> loop_;
    bool isAsio_ = false, started_ = false;
    bool ownThread_ = false;   // OffAppThread
    uint32_t wantFrames_ = 0;  // (0: the device's own)
    uint32_t rate_ = 0, frames_ = 0, in_ = 0, out_ = 0, inLat_ = 0, outLat_ = 0;
    std::wstring name_;
    std::atomic<uint64_t> periods_{0};
};

// ---------------------------------------------------------------------------
// What the last real look at the device found, in this process, for 5 s. An
// app only looking (its settings page, its list of devices) opens and closes
// the driver many times in a row: butt, through PortAudio, about 14 times in
// two seconds, and each time the device itself was opened (seconds with an
// ASIO interface; butt's Settings seemed not to open, 2026-12-11). Within those
// 5 s, a look at the same device answers from here without opening it; the
// device is opened when the app really plays (createBuffers), as before.
// (How long: driver_logic.h LookFresh. A look at the stand-in is kept shorter.)

struct LookMemory {
    std::mutex mu;
    ULONGLONG at = 0;  // 0: nothing kept
    DeviceChoice choice;
    bool standIn = false;
    uint32_t rate = 0, frames = 0, inLat = 0, outLat = 0;
    std::wstring name;
};
LookMemory g_look;

// An interface that let this app share it with another (a multi-client
// driver) but then would not start or stopped calling: not tried again in
// this process; Windows sound stands in.
std::atomic<bool> g_noSharing{false};

bool SameChoice(const DeviceChoice& a, const DeviceChoice& b) {
    return a.found == b.found && a.kind == b.kind && a.name == b.name && a.capture == b.capture && a.rate == b.rate &&
           a.frames == b.frames && a.loopback == b.loopback && a.exclusive == b.exclusive;
}

// The stop flag of the driver's watcher thread, on that thread (null on every
// other): Driver::AppLock never waits there for a lock whose holder waits for
// the watcher to end.
thread_local const std::atomic<bool>* t_watchStop = nullptr;

// ---------------------------------------------------------------------------

class Driver final : public IASIO {
public:
    Driver() { ++g_objects; }
    ~Driver() {
        EndRestartAsks();  // no restart request reaches the app from here on (audit of 1.2.0, DRV-3)
        if (buffersReady_) disposeBuffers();
        // Asked about one rate, told no, and closed without playing (FL Studio):
        // the router says it in the window (rates.h RateToTell).
        if (mode_ == Mode::Routed)
            if (const uint32_t r = ar::RateToTell(madeBuffers_, saidYes_, refused_)) TellRouterAsked(r);
        // The way it plays first, then the router's memory (see EnsureMode).
        const bool opened = mode_ != Mode::None;
        mode_ = Mode::None;
        TearDownRouted();
        engine_.reset();
        ReleaseParked();
        ReleaseHolder();
        if (table_) UnmapViewOfFile(table_);
        if (tableMap_) CloseHandle(tableMap_);
        if (opened) DLog("closed");
        --g_objects;
    }

    // IUnknown. Hosts ask for the driver's own CLSID as the interface id.
    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID riid, void** ppv) override {
        if (!ppv) return E_POINTER;
        if (IsEqualIID(riid, IID_IUnknown) || IsEqualIID(riid, kClsid)) {
            *ppv = static_cast<IASIO*>(this);
            AddRef();
            return S_OK;
        }
        *ppv = nullptr;
        return E_NOINTERFACE;
    }
    ULONG STDMETHODCALLTYPE AddRef() override { return static_cast<ULONG>(++refs_); }
    ULONG STDMETHODCALLTYPE Release() override {
        const long n = --refs_;
        if (n == 0) delete this;
        return static_cast<ULONG>(n);
    }

    // IASIO
    ASIOBool init(void* sysHandle) override {
        hwnd_ = static_cast<HWND>(sysHandle);
        if (mode_ != Mode::None) return ASIOTrue;  // asked twice
        // An app that takes whole-number samples only gets those (sample_format.h).
        int32_ = ar::WantsIntegerSamples(Utf8(AppName()));
        if (int32_) DLog("takes whole-number samples only: given 32-bit integer");
        if (!MapTable()) DLog("no direct table (%lu): playing without telling the router", GetLastError());
        return EnsureMode() ? ASIOTrue : ASIOFalse;
    }

    void getDriverName(char* name) override { std::strcpy(name, kDriverName); }
    long getDriverVersion() override { return kDriverVersion; }
    void getErrorMessage(char* string) override {
        std::strncpy(string, error_, 123);
        string[123] = 0;
    }

    // The app's calls take modeMu_ against a move done meanwhile on the driver's
    // own threads (it tore down what stop() was using: review, 2026-12-12), but
    // not from inside the app's callback: a move never runs then, and the app's
    // own thread may be waiting for that callback to end.
    std::unique_lock<std::recursive_mutex> AppLock() {
        const DWORD me = GetCurrentThreadId();
        if (me == workerTid_ || me == cbThread_.load()) return std::unique_lock<std::recursive_mutex>(modeMu_, std::defer_lock);
        if (const std::atomic<bool>* stop = t_watchStop) {
            // On the watcher's thread: the app calls us from inside its restart
            // request, or a message of the device passed on. Its own thread may
            // hold the lock while it waits for the watcher to end (disposeBuffers):
            // then on without the lock, as nothing is let go before the watcher
            // has ended (1.0.0 bug round, 2026-12-13: more calls take the lock now).
            std::unique_lock<std::recursive_mutex> l(modeMu_, std::try_to_lock);
            while (!l.owns_lock() && !stop->load()) {
                Sleep(1);
                (void)l.try_lock();
            }
            return l;
        }
        return std::unique_lock<std::recursive_mutex>(modeMu_);
    }

    ASIOError start() override {
        const auto lock = AppLock();
        if (!buffersReady_) return ASE_NotPresent;
        if (running_.load()) return ASE_OK;
        // It plays at Hovercraft Audio's rate after all (Live and VirtualDJ ask for
        // their last rate, are told no and play on): nothing for the window to say
        // (laptop test of 1.1.0, 2026-12-22). One that gives up says it (RateToTell).
        if (askedRate_) TellAskedRate(0);
        if (mode_ == Mode::Routed) {
            for (int ch = 0; ch < kClientChannels; ++ch) {
                if (slot_->activeOut.load() & (1u << ch)) {
                    std::memset(slot_->out[0][ch], 0, sizeof slot_->out[0][ch]);
                    std::memset(slot_->out[1][ch], 0, sizeof slot_->out[1][ch]);
                }
            }
            lastCycle_ = hdr_->cycle.load();
            slot_->doneCycle.store(lastCycle_);
            running_.store(true);
            slot_->state.store(kSlotRunning, std::memory_order_seq_cst);
            return ASE_OK;
        }
        if (mode_ != Mode::Direct || !engine_) return ASE_NotPresent;
        if (engineDeferred_) {
            // Stopped from inside its own callback last time: stop it properly now.
            engine_->Stop();
            engineDeferred_ = false;
        }
        if (engine_->Started()) {
            // Still running since a move back from the router (it stayed open,
            // silent): the app is called again from its next period on (it was
            // started a second time under its own thread: review, 2026-12-12).
            running_.store(true);
            return ASE_OK;
        }
        for (int h = 0; h < 2; ++h)
            for (int ch = 0; ch < kClientChannels; ++ch) std::memset(dOut_[h][ch], 0, frames_ * sizeof(float));
        dHalf_ = 0;
        dPos_.store(0);
        lastPos_.store(0);
        startedAt_ = GetTickCount64();
        running_.store(true);
        std::string err;
        if (!engine_->Start([this](float* const* in, float* const* out) { DirectCycle(in, out); }, err)) {
            running_.store(false);
            SetError("'" + Utf8(engine_->Name()) + "' would not start: " + err);
            DLog("start failed: %s", err.c_str());
            if (sharing_) {
                // It let this app in beside another, but will not start for it:
                // Windows sound from now on in this app.
                g_noSharing.store(true);
                ForgetLook();
                DLog("'%s' would not play for two apps at once: Windows sound stands in from now on", choice_.name.c_str());
                AskSoon(callbacks_);
            }
            return ASE_HWMalfunction;
        }
        return ASE_OK;
    }

    ASIOError stop() override {
        const auto lock = AppLock();
        if (mode_ == Mode::None) return ASE_NotPresent;
        if (!running_.exchange(false)) return ASE_OK;
        if (mode_ == Mode::Routed) {
            slot_->state.store(kSlotClaimed, std::memory_order_seq_cst);
            // Let a callback that is under way finish before we return (unless
            // the app stops from inside that very callback).
            if (GetCurrentThreadId() != workerTid_)
                for (int i = 0; i < 2000 && inCallback_.load(); ++i) Sleep(1);
        } else if (engine_) {
            // From inside the app's own callback (on the device's audio thread):
            // only stop calling it; the device itself stops at the next call from
            // the app's thread (stopping it here would wait on itself).
            if (GetCurrentThreadId() == cbThread_.load()) engineDeferred_ = true;
            else engine_->Stop();
        }
        return ASE_OK;
    }

    ASIOError getChannels(long* numInputChannels, long* numOutputChannels) override {
        if (mode_ == Mode::None) return ASE_NotPresent;
        *numInputChannels = ChannelCount();
        *numOutputChannels = ChannelCount();
        return ASE_OK;
    }

    ASIOError getLatencies(long* inputLatency, long* outputLatency) override {
        const auto lock = AppLock();
        if (mode_ == Mode::Routed) {
            const long frames = static_cast<long>(hdr_->bufferFrames.load());
            *inputLatency = frames + static_cast<long>(hdr_->inputLatency.load());
            *outputLatency = frames + static_cast<long>(hdr_->outputLatency.load());
            return ASE_OK;
        }
        if (mode_ != Mode::Direct) return ASE_NotPresent;
        *inputLatency = static_cast<long>(frames_ + inLat_);
        *outputLatency = static_cast<long>(frames_ + outLat_);
        return ASE_OK;
    }

    ASIOError getBufferSize(long* minSize, long* maxSize, long* preferredSize, long* granularity) override {
        const auto lock = AppLock();
        if (mode_ == Mode::None) return ASE_NotPresent;
        const long frames = static_cast<long>(CurrentFrames());
        *minSize = *maxSize = *preferredSize = frames;
        *granularity = 0;
        return ASE_OK;
    }

    // Only the rate the device runs at: an app does not change it; the rate is
    // chosen in Hovercraft Audio's Settings for every app at once.
    // These calls take the lock too: a host that asks for the rate from its
    // window while the driver moves it (parks it, or puts it back) read the
    // router's memory as it was let go (1.0.0 bug round, 2026-12-13).
    ASIOError canSampleRate(ASIOSampleRate sampleRate) override {
        const auto lock = AppLock();
        if (mode_ == Mode::None) return ASE_NotPresent;
        if (static_cast<uint32_t>(sampleRate + 0.5) != CurrentRate()) {
            if (refused_.size() < 32) {
                refused_.push_back(static_cast<uint32_t>(sampleRate + 0.5));
                DLog("asked whether %.0f Hz would do: no (it plays at %u Hz)", sampleRate, CurrentRate());
            }
            return ASE_NoClock;
        }
        toldRate_ = CurrentRate();
        saidYes_ = true;
        return ASE_OK;
    }

    ASIOError getSampleRate(ASIOSampleRate* sampleRate) override {
        const auto lock = AppLock();
        if (mode_ == Mode::None) return ASE_NotPresent;
        toldRate_ = CurrentRate();
        *sampleRate = static_cast<double>(toldRate_);
        return ASE_OK;
    }

    ASIOError setSampleRate(ASIOSampleRate sampleRate) override {
        const auto lock = AppLock();
        if (mode_ == Mode::None) return ASE_NotPresent;
        const uint32_t want = static_cast<uint32_t>(sampleRate + 0.5);
        if (want == 0 || want == CurrentRate()) {
            toldRate_ = CurrentRate();
            if (want) TellAskedRate(0);
            return ASE_OK;
        }
        // Windows sound has no settings window of its own to name (1.0.0 bug round, 2026-12-13).
        SetError(RateRefusalText(PlaysOnInterface()));
        TellAskedRate(want);
        if (refused_.size() < 32) refused_.push_back(want);
        DLog("asked for %u Hz: refused (it plays at %u Hz)", want, CurrentRate());
        return ASE_NoClock;
    }

    ASIOError getClockSources(ASIOClockSource* clocks, long* numSources) override {
        const auto lock = AppLock();  // (see canSampleRate)
        if (!clocks || !numSources || *numSources < 1) return ASE_InvalidParameter;
        clocks[0].index = 0;
        clocks[0].associatedChannel = -1;
        clocks[0].associatedGroup = -1;
        clocks[0].isCurrentSource = ASIOTrue;
        // Tells which way it plays (tests and support read it).
        std::string name = mode_ == Mode::Direct ? "Direct: " + Utf8(dName_) : "Hovercraft Audio cables";
        std::snprintf(clocks[0].name, sizeof clocks[0].name, "%s", name.c_str());
        *numSources = 1;
        return ASE_OK;
    }

    ASIOError setClockSource(long reference) override { return reference == 0 ? ASE_OK : ASE_InvalidParameter; }

    ASIOError getSamplePosition(ASIOSamples* sPos, ASIOTimeStamp* tStamp) override {
        if (!running_.load()) return ASE_SPNotAdvancing;
        SetSamples(*sPos, lastPos_.load());
        SetStamp(*tStamp, lastTimeNs_.load());
        return ASE_OK;
    }

    ASIOError getChannelInfo(ASIOChannelInfo* info) override {
        const auto lock = AppLock();
        if (mode_ == Mode::None) return ASE_NotPresent;
        if (info->channel < 0 || info->channel >= ChannelCount()) return ASE_InvalidParameter;
        uint32_t mask = 0;
        if (mode_ == Mode::Routed) mask = info->isInput ? slot_->activeIn.load() : slot_->activeOut.load();
        else mask = info->isInput ? inMask_ : outMask_;
        info->isActive = (mask & (1u << info->channel)) ? ASIOTrue : ASIOFalse;
        info->channelGroup = 0;
        info->type = int32_ ? ASIOSTInt32LSB : ASIOSTFloat32LSB;
        std::snprintf(info->name, sizeof info->name, "%s",
                      ar::ChannelName(info->isInput == ASIOTrue, info->channel, int32_).c_str());
        return ASE_OK;
    }

    ASIOError createBuffers(ASIOBufferInfo* bufferInfos, long numChannels, long bufferSize,
                            ASIOCallbacks* callbacks) override {
        if (mode_ == Mode::None) return ASE_NotPresent;
        if (!callbacks || !bufferInfos || numChannels < 0) return ASE_InvalidParameter;
        std::lock_guard<std::recursive_mutex> lock(modeMu_);
        if (buffersReady_) disposeBuffers();
        // A restart request still on its way (RestartSoon) goes to the callbacks
        // given now, never to an older set the app need not keep (audit of 1.2.0, DRV-3).
        if (restartAsks_) restartAsks_->cb.store(callbacks);
        // A router may have come or gone since init: play the way it is now.
        if (!EnsureMode()) return ASE_NotPresent;
        // The router's generation BEFORE its rate and buffer are looked at, and
        // that one kept: read after them, a change in between went unseen and the
        // app kept buffers of the old size (1.0.0 bug round, 2026-12-13).
        const uint32_t gen = mode_ == Mode::Routed ? hdr_->configGeneration.load(std::memory_order_acquire) : 0;
        const uint32_t frames = CurrentFrames(), rate = CurrentRate();
        if (bufferSize != static_cast<long>(frames) || bufferSize <= 0 || bufferSize > kMaxFrames) {
            // The way it plays changed since init (a router came or went) and with
            // it the buffer: the app is asked to start once more, with the new one.
            SetError("The buffer size changed: open the audio settings again.");
            DLog("createBuffers: %ld frames asked, the %s way runs at %u: asking the app to restart", bufferSize,
                 mode_ == Mode::Direct ? "direct" : "routed", frames);
            if (mode_ == Mode::Direct) ReleaseHolder();
            RestartOnce(callbacks, gen, frames, rate);
            return ASE_InvalidMode;
        }
        if (toldRate_ && toldRate_ != rate) {
            // The same for the rate: the app would play at the wrong speed and pitch
            // (only the buffer was looked at: review, 2026-12-12). Asked once.
            SetError("The sample rate changed: open the audio settings again.");
            DLog("createBuffers: the app was told %u Hz, the %s way runs at %u Hz: asking the app to restart", toldRate_,
                 mode_ == Mode::Direct ? "direct" : "routed", rate);
            toldRate_ = 0;
            if (mode_ == Mode::Direct) ReleaseHolder();
            AskSoon(callbacks);
            return ASE_InvalidMode;
        }
        for (long i = 0; i < numChannels; ++i) {
            const ASIOBufferInfo& bi = bufferInfos[i];
            if (bi.channelNum < 0 || bi.channelNum >= ChannelCount()) return ASE_InvalidParameter;
        }
        callbacks_ = callbacks;
        useTimeInfo_ = callbacks->asioMessage &&
                       callbacks->asioMessage(kAsioSelectorSupported, kAsioSupportsTimeInfo, nullptr, nullptr) == 1 &&
                       callbacks->asioMessage(kAsioSupportsTimeInfo, 0, nullptr, nullptr) == 1;
        const bool resetSupported =
            callbacks->asioMessage && callbacks->asioMessage(kAsioSelectorSupported, kAsioResetRequest, nullptr, nullptr) == 1;
        asked_.store(0);
        shadows_.clear();
        const ASIOError made = mode_ == Mode::Routed
                                   ? CreateRouted(bufferInfos, numChannels, bufferSize, resetSupported, gen, rate)
                                   : CreateDirect(bufferInfos, numChannels, bufferSize, resetSupported);
        if (made == ASE_OK && int32_) GiveIntegerBuffers(bufferInfos, numChannels, bufferSize);
        return made;
    }

    // An app that takes whole numbers (int32_) gets buffers of its own; the ones
    // made for it above (float, the router's or the device's) stay as they are,
    // and CallApp turns one into the other around each of its calls. So every
    // way of playing, and every move between them, works as for any other app.
    // The channels an app sees: fewer for an app that takes whole numbers
    // (sample_format.h kIntegerAppChannels).
    long ChannelCount() const { return int32_ ? ar::kIntegerAppChannels : kClientChannels; }

    void GiveIntegerBuffers(ASIOBufferInfo* bufferInfos, long numChannels, long bufferSize) {
        const size_t frames = static_cast<size_t>(bufferSize);
        intMem_.assign(2 * static_cast<size_t>(numChannels) * frames, 0);
        intFrames_ = static_cast<uint32_t>(bufferSize);
        std::vector<Shadow> s;
        for (long i = 0; i < numChannels; ++i) {
            ASIOBufferInfo& bi = bufferInfos[i];
            for (long h = 0; h < 2; ++h) {
                int32_t* own = intMem_.data() + (static_cast<size_t>(i) * 2 + h) * frames;
                s.push_back({h, bi.isInput == ASIOTrue, static_cast<float*>(bi.buffers[h]), own});
                bi.buffers[h] = own;
            }
        }
        shadows_ = std::move(s);
    }

    ASIOError disposeBuffers() override {
        std::lock_guard<std::recursive_mutex> lock(modeMu_);
        // (No buffers: a host tidying up after a createBuffers that refused, as
        // JUCE does. The restart request on its way stays: it brings that host back.)
        if (!buffersReady_) return mode_ == Mode::None ? ASE_NotPresent : ASE_OK;
        // The app's callbacks end with its buffers: no restart request still on
        // its way (RestartSoon) reaches them after this (audit of 1.2.0, DRV-3).
        EndRestartAsks();
        if (running_.load()) stop();
        if (mode_ == Mode::Direct && GetCurrentThreadId() == cbThread_.load()) {
            // From inside the app's own callback: the buffers are in use right
            // now. Keep them (silent) until the app's next call from its thread.
            engineDeferred_ = true;
            return ASE_OK;
        }
        shadows_.clear();  // (kept above: those buffers stay until the app's next call)
        if (mode_ == Mode::Routed) {
            StopWorker();
            if (slot_) {
                // (Also when a stop() met a move under way: the router waited for
                // a slot marked running every cycle: review, 2026-12-12.)
                slot_->state.store(kSlotClaimed, std::memory_order_seq_cst);
                slot_->activeIn.store(0);
                slot_->activeOut.store(0);
            }
            if (internal_.load()) {
                // Moved here by the driver: its direct side goes too, on the app's
                // thread (where the device was opened). Stopped first, while engine_
                // is still set: reset() clears it before the device has stopped.
                StopWatcher();
                if (engine_) engine_->Stop();
                engine_.reset();
                engineDeferred_ = false;
                ReleaseHolder();
                inMask_ = outMask_ = 0;
                dMem_.clear();
                dMem_.shrink_to_fit();
                internal_.store(false);
                devQuiet_.store(false);
            }
        } else {
            StopWatcher();
            if (engine_) engine_->Stop();  // (before reset: see above)
            engine_.reset();  // lets go of the device, on the app's thread
            engineDeferred_ = false;
            ReleaseHolder();
            inMask_ = outMask_ = 0;
            dMem_.clear();
            dMem_.shrink_to_fit();
        }
        ReleaseParked();  // (the device is closed by now: nothing writes into it)
        buffersReady_ = false;
        callbacks_ = nullptr;
        return ASE_OK;
    }

    ASIOError controlPanel() override {
        // (The lock: a move meanwhile let go of engine_ under it; 1.0.0 bug round,
        // 2026-12-13. A move only tries the lock, so an open panel only delays it.)
        const auto lock = AppLock();
        // Playing straight to an ASIO interface: its own settings window, as if
        // the app used it directly. Otherwise Hovercraft Audio's window.
        if (mode_ == Mode::Direct && engine_ && engine_->IsAsio() && engine_->OpenPanel()) return ASE_OK;
        const std::wstring gui = ModuleDir() + L"\\" AR_GUI_EXE;
        if (GetFileAttributesW(gui.c_str()) == INVALID_FILE_ATTRIBUTES) return ASE_NotPresent;
        STARTUPINFOW si{sizeof si};
        PROCESS_INFORMATION pi{};
        // --from-driver: the window only; Hovercraft Audio starts only from its icon.
        std::wstring cmd = L"\"" + gui + L"\" --from-driver";
        if (!CreateProcessW(gui.c_str(), cmd.data(), nullptr, nullptr, FALSE, 0, nullptr, nullptr, &si, &pi))
            return ASE_NotPresent;
        CloseHandle(pi.hThread);
        CloseHandle(pi.hProcess);
        return ASE_OK;
    }

    ASIOError future(long selector, void*) override {
        switch (selector) {
            case kAsioCanTimeInfo: return ASE_SUCCESS;
            default: return ASE_NotPresent;
        }
    }

    ASIOError outputReady() override { return ASE_NotPresent; }

private:
    enum class Mode { None, Routed, Direct };

    void SetError(const std::string& text) { std::snprintf(error_, sizeof error_, "%s", text.c_str()); }

    // "asked <rate> <app>" to the router, at most 300 ms (the app is closing the driver).
    void TellRouterAsked(uint32_t rate) {
        const std::string req = "asked " + std::to_string(rate) + " " + Utf8(AppName());
        char reply[64];
        DWORD got = 0;
        const std::wstring pipe = ar::PipeName();
        if (!CallNamedPipeW(pipe.c_str(), const_cast<char*>(req.data()), static_cast<DWORD>(req.size()), reply, sizeof reply,
                            &got, 300))
            DLog("could not tell Hovercraft Audio that the app asked for %u Hz (%lu)", rate, GetLastError());
        else
            DLog("asked for %u Hz and closed: told Hovercraft Audio", rate);
    }

    // The rate the app asked for and did not get, for the window to say (protocol.h
    // askedRate): kept, and put in each slot the app takes.
    void TellAskedRate(uint32_t rate) {
        askedRate_ = rate;
        if (slot_) slot_->askedRate.store(rate);
    }

    // A createBuffers that refuses asks the app to restart, once for each format
    // it should come back with (driver_logic.h RestartAsk; 1.0.0 bug round,
    // 2026-12-13): a host that keeps its buffer size is not asked for ever.
    void RestartOnce(ASIOCallbacks* cb, uint32_t gen, uint32_t frames, uint32_t rate) {
        if (restartAsk_.Should(mode_ == Mode::Routed, gen, frames, rate)) AskSoon(cb);
        else DLog("createBuffers: the app was asked to restart for this already, and came back the same: not asked again");
    }

    // A restart request a moment later (RestartSoon), to these callbacks, through
    // the gate this driver closes when they end (EndRestartAsks).
    void AskSoon(ASIOCallbacks* cb) {
        if (!cb || !cb->asioMessage) return;
        if (!restartAsks_) restartAsks_ = std::make_shared<RestartAsks>();
        restartAsks_->cb.store(cb);
        RestartSoon(restartAsks_);
    }

    // The app let go of its buffers, or of the driver: a restart request still
    // on its way is not sent any more, and one being sent right now (on another
    // thread) is waited for, so nothing of the app's is called after this
    // returns (audit of 1.2.0, DRV-3).
    void EndRestartAsks() {
        if (!restartAsks_) return;
        restartAsks_->gate.Close();
        restartAsks_.reset();
    }

    uint32_t CurrentFrames() const {
        if (mode_ == Mode::Routed) return std::min<uint32_t>(hdr_->bufferFrames.load(), kMaxFrames);
        return frames_;
    }
    uint32_t CurrentRate() const {
        if (mode_ == Mode::Routed) return hdr_->sampleRate.load();
        return rate_;
    }

    // The rate is an ASIO interface's (Hovercraft Audio's Settings or its own
    // settings window set it), not Windows sound's. Through the router: the
    // device chosen for it.
    bool PlaysOnInterface() const {
        if (mode_ == Mode::Direct) return engine_ ? engine_->IsAsio() : choice_.kind == "asio" && !standIn_;
        DeviceChoice c;
        return ReadDeviceFile(StateDir(), c) && c.found && c.kind == "asio";
    }

    // --- the direct table -------------------------------------------------

    bool MapTable() {
        if (table_) return true;
        tableMap_ = CreateFileMappingW(INVALID_HANDLE_VALUE, SharedObjectSecurity(), PAGE_READWRITE, 0, sizeof(DirectTable),
                                       kDirectName);
        if (!tableMap_) return false;
        table_ = static_cast<DirectTable*>(MapViewOfFile(tableMap_, FILE_MAP_ALL_ACCESS, 0, 0, sizeof(DirectTable)));
        if (!table_) {
            CloseHandle(tableMap_);
            tableMap_ = nullptr;
            return false;
        }
        return true;
    }

    // A router is running and past its start checks. (The single-instance mutex
    // alone is not enough: a router started at sign-in with "Start with Windows"
    // off holds it for a moment.)
    bool RouterReady() {
        if (!table_) {
            // No table (should not happen): the router's single-instance mutex
            // is the next best sign, rather than opening the device under it.
            HANDLE m = OpenMutexW(SYNCHRONIZE, FALSE, kRouterMutexName);
            if (!m) return false;
            CloseHandle(m);
            return true;
        }
        const uint32_t pid = table_->routerPid.load();
        return pid && hostWatch_.Alive(pid) && RouterMutexThere();
    }

    // A router is ready and this process has not already failed to join that
    // one (it may be full, older, or run as administrator): no use trying it
    // again and again, which would only restart the app over and over.
    bool JoinableRouter() {
        if (!RouterReady()) return false;
        return !table_ || !RouterRefused(table_->routerPid.load());
    }

    // That router refused this process: for good (another version), or until it
    // has a device and a free place again (it was full, or had no device yet:
    // remembered for good before, so the app never joined it: review,
    // 2026-12-12). Looked at once a second at most.
    bool RouterRefused(uint32_t rp) {
        if (!rp || rp != g_failedRouter.load()) return false;
        if (g_failedForGood.load()) return true;
        const ULONGLONG now = GetTickCount64();
        if (now - roomLookAt_.load() >= 1000) {
            roomLookAt_.store(now);
            roomSeen_.store(RouterHasRoom());
        }
        return !roomSeen_.load();
    }

    // A holder entry: written BEFORE looking for a router (see protocol.h).
    bool ClaimHolder() {
        if (!table_) return true;  // no table: nothing to tell
        if (holder_ >= 0) return true;
        const uint32_t me = GetCurrentProcessId();
        for (int pass = 0; pass < 2; ++pass) {
            for (int i = 0; i < kMaxHolders; ++i) {
                uint32_t free = 0;
                DirectHolder& h = table_->holders[i];
                if (h.pid.load() != 0) continue;
                // A free entry may still carry the start time of the app that had it
                // (the router frees a dead app's entry without clearing it): cleared
                // before our pid goes in, or the entry looks like a reused pid until
                // ours is written, and is freed under us (1.0.0 bug round, 2026-12-13).
                // Clearing another claimer's fresh stamp only makes its pid count alone.
                ClearAppStamp(h.app);
                if (h.pid.compare_exchange_strong(free, me)) {
                    h.asio.store(0);
                    // The name and this process's start time (see protocol.h).
                    WriteHolderApp(h, AppName(), ProcessStartTime(me));
                    h.holding.store(1);
                    holder_ = i;
                    return true;
                }
            }
            // All taken: free the entries of apps that are gone, then try once more.
            for (int i = 0; i < kMaxHolders; ++i) {
                uint32_t p = table_->holders[i].pid.load();
                if (p && (ProcessGone(p) || HolderPidReused(table_->holders[i], p))) {
                    ClearAppStamp(table_->holders[i].app);  // (before the pid: see above)
                    table_->holders[i].pid.compare_exchange_strong(p, 0);
                }
            }
        }
        return false;
    }

    void ReleaseHolder() {
        if (!table_ || holder_ < 0) return;
        DirectHolder& h = table_->holders[holder_];
        h.holding.store(0);
        h.asio.store(0);
        // The start time too, before the pid: the next app to claim the entry was
        // taken for a reused pid of ours meanwhile (1.0.0 bug round, 2026-12-13).
        ClearAppStamp(h.app);
        h.pid.store(0);
        holder_ = -1;
    }

    // Our mark on the chosen ASIO interface is written; does another app have
    // it? A single-client driver would refuse us, or worse, disturb that app's
    // stream: then Windows sound. Another app that only looks at it for a
    // moment (mark 2, its init) is waited for, up to 2 s; when both only look,
    // the lower entry goes first. (Two apps started together: review, 2026-12-11.)
    // ownProcess: the one playing on it is another driver in this very app,
    // which must never be shared (one ASIO device per process: it took the
    // first one's place: review, 2026-12-12).
    bool AsioTakenByOther(uint32_t mine, bool& ownProcess) {
        ownProcess = false;
        if (!table_ || holder_ < 0) return false;
        const uint32_t me = GetCurrentProcessId();
        const ULONGLONG until = GetTickCount64() + 2000;
        for (;;) {
            bool wait = false;
            for (int i = 0; i < kMaxHolders; ++i) {
                if (i == holder_) continue;
                const DirectHolder& h = table_->holders[i];
                const uint32_t p = h.pid.load();
                const uint32_t mark = h.asio.load();
                if (!p || !mark || !h.holding.load() || ProcessGone(p) || HolderPidReused(h, p)) continue;
                if (p == me) {
                    ownProcess = true;
                    return true;
                }
                if (mark == 1) return true;                 // it plays on it
                if (mine == 1 || i < holder_) wait = true;  // it only looks: let it finish first
            }
            if (!wait) return false;
            if (GetTickCount64() >= until) return true;
            Sleep(20);
        }
    }

    // --- choosing the way ------------------------------------------------

    // Routed when a router is ready, else direct. Called in init and again in
    // createBuffers (things may have moved on since init), always on the app's
    // thread and never while buffers exist.
    bool EnsureMode() {
        if (mode_ == Mode::Routed) {
            if (!routerGone_.load() && RouterReady()) return true;
            // The mode first, then the router's memory: a call that reads the mode
            // without the lock (from inside the app's callback, on a thread that
            // hangs there) found Routed and a let-go memory (1.0.0 bug round,
            // 2026-12-13; the same in every move).
            mode_ = Mode::None;
            TearDownRouted();
        } else if (mode_ == Mode::Direct) {
            if (!JoinableRouter()) return true;
            mode_ = Mode::None;
        }
        // Through the router when one runs; if it cannot be joined (no room, an
        // older version, it runs as administrator), straight to the device rather
        // than no sound at all.
        bool tried = false;
        if (JoinableRouter()) {
            if (BeRouted()) return true;
            tried = true;
        }
        // Direct: the holder mark first, then look for a router once more.
        if (!ClaimHolder()) {
            SetError("Too many apps play straight to the device. Start Hovercraft Audio from its icon.");
            return false;
        }
        if (!tried && JoinableRouter()) {
            ReleaseHolder();
            if (BeRouted()) return true;
            if (!ClaimHolder()) return false;
        }
        // Looked at a moment ago in this process: answered from that look.
        if (const ULONGLONG ago = RecallLook()) {
            ReleaseHolder();
            mode_ = Mode::Direct;
            DLog("straight to '%s' (%u Hz, %u frames), as looked at %llu ms ago%s", Utf8(dName_).c_str(), rate_, frames_,
                 static_cast<unsigned long long>(ago - 1), standIn_ ? ": the chosen device cannot be used now (taken, or not plugged in), this stands in" : "");
            return true;
        }
        // Open the device once to learn its rate, buffer and channels, and let go
        // again: an app that only looks (its settings page) holds nothing.
        DirectEngine probe;
        std::string err;
        const bool ok = OpenDevice(probe, err, true);
        if (ok) TakeFormat(probe);
        probe.Close();
        ReleaseHolder();
        if (!ok) {
            ForgetLook();
            SetError(err);
            DLog("cannot play straight to the device: %s", err.c_str());
            return false;
        }
        KeepLook();
        mode_ = Mode::Direct;
        DLog("straight to '%s' (%u Hz, %u frames)%s", Utf8(dName_).c_str(), rate_, frames_,
             standIn_ ? ": the chosen device cannot be used now (taken, or not plugged in), this stands in" : "");
        return true;
    }

    // This process could not join the router now in the table: not tried again
    // until it has a device and a free place (RouterRefused), or never (forGood).
    void NoteRouterRefused(bool forGood) {
        if (!table_) return;
        g_failedForGood.store(forGood);
        roomLookAt_.store(GetTickCount64());
        roomSeen_.store(false);
        g_failedRouter.store(table_->routerPid.load());
    }

    bool BeRouted() {
        if (!ConnectRouted()) {
            NoteRouterRefused(refusedForGood_);
            DLog("cannot join Hovercraft Audio: %s; playing straight to the device instead", error_);
            return false;
        }
        g_failedRouter.store(0);
        mode_ = Mode::Routed;
        probed_ = false;  // straight again later: read device.txt afresh (another device may be chosen by then)
        DLog("through Hovercraft Audio (router pid %u, %u Hz, %u frames)", routerPid_, hdr_->sampleRate.load(),
             hdr_->bufferFrames.load());
        return true;
    }

    // Opens what this app plays on straight: the chosen device, or the stand-in
    // when that one is taken. Needs a holder entry. Remembers the choice, so
    // createBuffers opens the same as init saw. probe: only to look (init).
    bool OpenDevice(DirectEngine& e, std::string& error, bool probe) {
        if (!probed_) {
            probed_ = true;
            if (!ReadDeviceFile(StateDir(), choice_)) DLog("device.txt could not be read: Windows sound");
            if (!choice_.found) {
                choice_ = DeviceChoice{};
                choice_.kind = "wasapi";
            }
            standIn_ = false;
        }
        std::string first;
        bool takenByOther = false;  // the chosen interface plays for another app (its rate and buffer count, not ours)
        if (!standIn_) {
            const bool asio = choice_.kind == "asio";
            const uint32_t mark = probe ? 2 : 1;
            // Our mark first, then look at the others' (as with the router).
            if (asio && table_ && holder_ >= 0) table_->holders[holder_].asio.store(mark);
            bool ownProcess = false;
            if (asio && AsioTakenByOther(mark, ownProcess)) {
                // Another app plays on it. Many interfaces take several apps at once
                // (the Focusrite does: a second program played beside the first, at
                // its buffer, 2026-12-11): try it. A driver that takes one app at a
                // time refuses, and Windows sound stands in (owner: as now there).
                std::string shareErr;
                if (!ownProcess && !g_noSharing.load() && e.Open(choice_, false, hwnd_, shareErr)) {
                    sharing_ = true;
                    DLog("'%s' plays for another app too: this app shares it (its driver takes several apps)",
                         choice_.name.c_str());
                    if (table_) {
                        table_->lastRate.store(e.Rate());
                        table_->lastFrames.store(e.Frames());
                    }
                    return true;
                }
                takenByOther = true;
                first = "'" + choice_.name + (ownProcess ? "' is open already in this app" : "' is in use by another app") +
                        (shareErr.empty() ? std::string() : " and its driver takes one at a time (" + shareErr + ")");
                if (table_ && holder_ >= 0) table_->holders[holder_].asio.store(0);
            } else {
                sharing_ = false;
                // Right after the router went away (a crash) the interface may be
                // free only a moment later: try a little longer then.
                const uint64_t left = table_ ? table_->routerLeftAt.load() : 0;
                const bool justLeft = left && GetTickCount64() - left < 5000;
                for (int attempt = 0;; ++attempt) {
                    first.clear();
                    if (e.Open(choice_, false, hwnd_, first)) {
                        if (table_) {
                            table_->lastRate.store(e.Rate());
                            table_->lastFrames.store(e.Frames());
                        }
                        return true;
                    }
                    if (!asio || !justLeft || attempt >= 3) break;
                    Sleep(300);
                }
                if (asio && table_ && holder_ >= 0) table_->holders[holder_].asio.store(0);
            }
            if (choice_.kind == "wasapi") {  // nothing else to stand in for Windows sound
                error = first;
                return false;
            }
            DLog("'%s' cannot be used (%s): playing on %s instead", choice_.kind == "asio" ? choice_.name.c_str() : "the test clock",
                 first.c_str(), choice_.kind == "null" ? "a stand-in test clock" : "Windows sound");
            standIn_ = true;
        }
        std::string second;
        if (e.Open(choice_, true, hwnd_, second)) {
            // The chosen interface is not there (unplugged): the router, when it
            // comes, plays on this stand-in too. Its rate and buffer, so the router
            // starts from them and an app moved onto it finds them at once (the
            // owner's laptop without its Focusrite, 2026-12-11: butt stayed
            // outside). Not when another app plays on the interface: its own count.
            if (table_ && !takenByOther) {
                table_->lastRate.store(e.Rate());
                table_->lastFrames.store(e.Frames());
            }
            return true;
        }
        error = (first.empty() ? std::string() : first + "; ") + "Windows sound: " + second;
        return false;
    }

    void TakeFormat(const DirectEngine& e) {
        rate_ = e.Rate();
        frames_ = std::min<uint32_t>(e.Frames(), kMaxFrames);
        inLat_ = e.InLat();
        outLat_ = e.OutLat();
        dName_ = e.Name();
    }

    // --- the look kept for a moment (g_look) ---------------------------------

    // Answers this look from one a moment ago at the same device: 0 if there is
    // none, else how many ms ago, plus 1.
    ULONGLONG RecallLook() {
        DeviceChoice c;
        if (!ReadDeviceFile(StateDir(), c) || !c.found) {
            c = DeviceChoice{};
            c.kind = "wasapi";
        }
        std::lock_guard<std::mutex> l(g_look.mu);
        const ULONGLONG now = GetTickCount64();
        if (!LookFresh(g_look.at, now, g_look.standIn) || !SameChoice(c, g_look.choice)) return 0;
        probed_ = true;
        choice_ = c;
        standIn_ = g_look.standIn;
        rate_ = g_look.rate;
        frames_ = std::min<uint32_t>(g_look.frames, kMaxFrames);
        inLat_ = g_look.inLat;
        outLat_ = g_look.outLat;
        dName_ = g_look.name;
        return now - g_look.at + 1;
    }

    // What this app just found on the device (a look, or a real open).
    void KeepLook() {
        std::lock_guard<std::mutex> l(g_look.mu);
        g_look.at = GetTickCount64();
        g_look.choice = choice_;
        g_look.standIn = standIn_;
        g_look.rate = rate_;
        g_look.frames = frames_;
        g_look.inLat = inLat_;
        g_look.outLat = outLat_;
        g_look.name = dName_;
    }

    void ForgetLook() {
        std::lock_guard<std::mutex> l(g_look.mu);
        g_look.at = 0;
    }

    // --- routed ------------------------------------------------------------

    // The router's rate and buffer, only read (0: no router, or no device yet).
    static void RouterFormat(uint32_t& rate, uint32_t& frames) {
        rate = frames = 0;
        HANDLE m = OpenFileMappingW(FILE_MAP_READ, FALSE, kShmName);
        if (!m) return;
        if (const auto* h = static_cast<const Header*>(MapViewOfFile(m, FILE_MAP_READ, 0, 0, sizeof(Header)))) {
            if (h->magic == kMagic && h->version == kVersion) {
                rate = h->sampleRate.load();
                frames = h->bufferFrames.load();
            }
            UnmapViewOfFile(h);
        }
        CloseHandle(m);
    }

    // The router has a sound device and a free place for an app.
    static bool RouterHasRoom() {
        bool room = false;
        HANDLE m = OpenFileMappingW(FILE_MAP_READ, FALSE, kShmName);
        if (!m) return false;
        bool ready = false;
        if (const auto* h = static_cast<const Header*>(MapViewOfFile(m, FILE_MAP_READ, 0, 0, sizeof(Header)))) {
            ready = h->magic == kMagic && h->version == kVersion && h->sampleRate.load() && h->bufferFrames.load();
            for (int s = 0; ready && s < kMainSlots && !room; ++s) room = h->slots[s].state.load() == kSlotFree;
            UnmapViewOfFile(h);
        }
        CloseHandle(m);
        // ...or among places 9-16.
        if (ready && !room) {
            if (HANDLE x = OpenFileMappingW(FILE_MAP_READ, FALSE, kExtraShmName)) {
                if (const auto* e = static_cast<const ExtraSlots*>(MapViewOfFile(x, FILE_MAP_READ, 0, 0, sizeof(ExtraSlots)))) {
                    if (e->magic == kExtraMagic)
                        for (int s = 0; s < kExtraSlots && !room; ++s) room = e->slots[s].state.load() == kSlotFree;
                    UnmapViewOfFile(e);
                }
                CloseHandle(x);
            }
        }
        return room;
    }

    bool ConnectRouted() {
        refusedForGood_ = false;
        map_ = OpenFileMappingW(FILE_MAP_ALL_ACCESS, FALSE, kShmName);
        if (!map_) {
            SetError("Hovercraft Audio is starting. Try again in a moment.");
            return false;
        }
        hdr_ = static_cast<Header*>(MapViewOfFile(map_, FILE_MAP_ALL_ACCESS, 0, 0, sizeof(Header)));
        if (!hdr_ || hdr_->magic != kMagic || hdr_->version != kVersion) {
            SetError("Hovercraft Audio has a different version than this driver.");
            refusedForGood_ = true;
            TearDownRouted();
            return false;
        }
        // Rate and buffer are known at once unless the router has never run a
        // device yet (it fills them in from the apps that played straight).
        for (int i = 0; i < 60 && (!hdr_->sampleRate.load() || !hdr_->bufferFrames.load()); ++i) Sleep(50);
        if (!hdr_->sampleRate.load() || !hdr_->bufferFrames.load()) {
            SetError("Hovercraft Audio has no sound device yet. Open its window to choose one.");
            TearDownRouted();
            return false;
        }
        // Places 9-16 (a router of 0.3.6 or later makes them).
        xmap_ = OpenFileMappingW(FILE_MAP_ALL_ACCESS, FALSE, kExtraShmName);
        if (xmap_) {
            extra_ = static_cast<ExtraSlots*>(MapViewOfFile(xmap_, FILE_MAP_ALL_ACCESS, 0, 0, sizeof(ExtraSlots)));
            if (extra_ && extra_->magic != kExtraMagic) {
                UnmapViewOfFile(extra_);
                extra_ = nullptr;
            }
        }
        const DWORD pid = GetCurrentProcessId();
        const std::wstring app = AppName();
        for (int s = 0; s < kMaxClients; ++s) {
            ClientSlot* place = SlotIn(hdr_, extra_, s);
            if (!place) continue;
            uint32_t expected = kSlotFree;
            if (place->state.compare_exchange_strong(expected, kSlotClaimed)) {
                ClientSlot& sl = *place;
                WriteAppStamp(sl.app, app, ProcessStartTime(pid));  // its name and start time (protocol.h)
                sl.activeIn.store(0);
                sl.activeOut.store(0);
                sl.lateCount.store(0);
                sl.cyclesDone.store(0);
                sl.askedRate.store(askedRate_);
                sl.pid.store(pid);
                slot_ = &sl;
                slotIndex_ = s;
                break;
            }
        }
        if (!slot_) {
            SetError("Hovercraft Audio: too many apps are open on it already.");
            TearDownRouted();
            return false;
        }
        wchar_t name[96];
        wsprintfW(name, kGoEventFmt, slotIndex_);
        go_ = OpenEventW(SYNCHRONIZE | EVENT_MODIFY_STATE, FALSE, name);
        wsprintfW(name, kDoneEventFmt, slotIndex_);
        done_ = OpenEventW(SYNCHRONIZE | EVENT_MODIFY_STATE, FALSE, name);
        if (!go_ || !done_) {
            SetError("Hovercraft Audio: cannot reach the router's events.");
            TearDownRouted();
            return false;
        }
        routerPid_ = table_ ? table_->routerPid.load() : hdr_->routerPid.load();
        routerGone_.store(false);
        return true;
    }

    void TearDownRouted() {
        const bool stuck = !StopWorker();
        Release_Slot();
        if (stuck) {
            // The worker hangs inside the app: leave what it uses in place rather
            // than pull it from under it (a small leak beats a crash).
            hdr_ = nullptr;
            extra_ = nullptr;
            map_ = xmap_ = go_ = done_ = nullptr;
            return;
        }
        if (hdr_) UnmapViewOfFile(hdr_);
        hdr_ = nullptr;
        if (map_) CloseHandle(map_);
        map_ = nullptr;
        if (extra_) UnmapViewOfFile(extra_);
        extra_ = nullptr;
        if (xmap_) CloseHandle(xmap_);
        xmap_ = nullptr;
        if (go_) CloseHandle(go_);
        if (done_) CloseHandle(done_);
        go_ = done_ = nullptr;
    }

    void Release_Slot() {
        if (!slot_) return;
        slot_->activeIn.store(0);
        slot_->activeOut.store(0);
        slot_->askedRate.store(0);
        ClearAppStamp(slot_->app);  // before the pid (as ReleaseHolder; 1.0.0 bug round, 2026-12-13)
        slot_->pid.store(0);
        slot_->state.store(kSlotFree, std::memory_order_release);
        slot_ = nullptr;
        slotIndex_ = -1;
    }

    // gen, rate: the router's generation and rate, read before its buffer was
    // compared with the app's (generation first: see createBuffers).
    ASIOError CreateRouted(ASIOBufferInfo* bufferInfos, long numChannels, long bufferSize, bool resetSupported, uint32_t gen,
                           uint32_t rate) {
        uint32_t inMask = 0, outMask = 0;
        for (long i = 0; i < numChannels; ++i) {
            ASIOBufferInfo& bi = bufferInfos[i];
            if (bi.isInput) {
                bi.buffers[0] = slot_->in[0][bi.channelNum];
                bi.buffers[1] = slot_->in[1][bi.channelNum];
                inMask |= 1u << bi.channelNum;
            } else {
                bi.buffers[0] = slot_->out[0][bi.channelNum];
                bi.buffers[1] = slot_->out[1][bi.channelNum];
                outMask |= 1u << bi.channelNum;
            }
        }
        slot_->activeIn.store(inMask);
        slot_->activeOut.store(outMask);
        lastGeneration_ = gen;
        buffersFrames_ = static_cast<uint32_t>(bufferSize);
        buffersRate_ = rate;
        buffersReady_ = true;
        madeBuffers_ = true;
        restartAsk_.Clear();
        DLog("routed buffers: %ld frames, %u in, %u out channels; restart on request %s", bufferSize,
             static_cast<unsigned>(__builtin_popcount(inMask)), static_cast<unsigned>(__builtin_popcount(outMask)),
             resetSupported ? "supported" : "not said");
        StartWorker();
        return ASE_OK;
    }

    void StartWorker() {
        workerStop_ = std::make_shared<std::atomic<bool>>(false);
        auto* arg = new WorkerArg{this, workerStop_, PinModule()};
        DWORD tid = 0;
        inCallback_.store(false);
        worker_ = CreateThread(nullptr, 0, &Driver::WorkerEntry, arg, 0, &tid);
        workerTid_ = worker_ ? tid : 0;
        if (!worker_) {
            if (arg->mod) FreeLibrary(arg->mod);
            delete arg;
        }
    }

    // False: the worker did not end (it hangs inside the app's callback).
    bool StopWorker() {
        if (!worker_) return true;
        workerStop_->store(true);
        if (GetCurrentThreadId() == workerTid_) {
            // The app closes the driver from inside our own call to it (its
            // restart request, or bufferSwitch): the worker ends by itself as
            // soon as that call returns, touching nothing of ours.
            CloseHandle(worker_);
            worker_ = nullptr;
            workerTid_ = 0;
            return true;
        }
        if (go_) SetEvent(go_);
        const bool ended = WaitForSingleObject(worker_, 3000) == WAIT_OBJECT_0;
        workerTid_ = 0;
        CloseHandle(worker_);
        worker_ = nullptr;
        if (!ended) DLog("the audio thread did not end in 3 s (the app's callback hangs)");
        return ended;
    }

    struct WorkerArg {
        Driver* self;
        std::shared_ptr<std::atomic<bool>> stop;
        HMODULE mod;
    };

    static DWORD WINAPI WorkerEntry(void* p) {
        std::unique_ptr<WorkerArg> a(static_cast<WorkerArg*>(p));
        a->self->Work(*a->stop);
        const HMODULE mod = a->mod;
        a.reset();
        EndPinnedThread(mod);
        return 0;
    }

    // Why an app is asked to restart: each cause asks once (until the app has
    // made its buffers again), so one cause never hides another.
    enum : uint32_t { kAskRouterCame = 1, kAskRouterGone = 2, kAskConfig = 4, kAskDevice = 8, kAskStall = 16 };

    // Asks the app to start its audio again (it closes and opens the driver).
    // From our own threads only, never the app's.
    void AskRestart(const char* why, uint32_t cause) {
        if (asked_.fetch_or(cause) & cause) return;
        DLog("asking the app to restart its audio: %s", why);
        ASIOCallbacks* cb = callbacks_;
        if (cb && cb->asioMessage) cb->asioMessage(kAsioResetRequest, 0, nullptr, nullptr);
    }

    // Passes a message of the device's own on to the app (from our threads).
    void Tell(long selector) {
        ASIOCallbacks* cb = callbacks_;
        if (cb && cb->asioMessage && cb->asioMessage(kAsioSelectorSupported, selector, nullptr, nullptr) == 1)
            cb->asioMessage(selector, 0, nullptr, nullptr);
    }

    void Work(const std::atomic<bool>& stop) {
        DWORD taskIndex = 0;
        HANDLE mm = AvSetMmThreadCharacteristicsW(L"Pro Audio", &taskIndex);
        if (mm) AvSetMmThreadPriority(mm, AVRT_PRIORITY_CRITICAL);
        else SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_TIME_CRITICAL);
        ar::FullSpeedThread();  // (laptop test of 1.2.0, 2026-12-22)
        LARGE_INTEGER qf;
        QueryPerformanceFrequency(&qf);
        PidWatch router;
        uint32_t resetFor = kNoReset;  // the generation a restart was asked for
        ULONGLONG lastLook = 0;
        ULONGLONG goneAt = 0, cfgAt = 0;  // when the app was asked to restart for that
        bool parkDone = false;            // putting it onto the device: done or given up (router gone)
        uint32_t parkGen = kNoReset;      // ...for this generation (rate or buffer changed)
        while (!stop.load()) {
            if (WaitForSingleObject(go_, 200) != WAIT_OBJECT_0) {
                if (stop.load()) break;
                // No "go" for a while: is the router still there?
                const ULONGLONG now = GetTickCount64();
                // Moved here by the driver and the router went: back onto the device it
                // still holds, at once (it has shown it ignores restart requests;
                // waiting would only be silence).
                if (internal_.load() && routerGone_.load() && MoveBackToDevice()) break;  // this thread ends
                // Joined the router, which went, and the app does not restart when
                // asked: straight onto the device by the driver itself.
                if (!internal_.load() && routerGone_.load() && goneAt && !parkDone && now - goneAt >= kParkAfterMs) {
                    const Move m = MoveRoutedToDevice(false);
                    if (m == Move::Done) break;  // this thread ends
                    parkDone = m == Move::No;
                }
                if (now - lastLook >= 200 && !routerGone_.load()) {
                    lastLook = now;
                    // Read in the opposite order to the router's writes (restartUntil,
                    // then routerPid): a restart is always seen one way or the other.
                    const bool restarting = table_ && table_->restartUntil.load() > now;
                    const uint32_t listed = table_ ? table_->routerPid.load() : hdr_->routerPid.load();
                    bool alive = hdr_->routerPid.load() != 0 && router.Alive(routerPid_);
                    if (!alive && listed && listed != routerPid_ && router.Alive(listed)) {
                        // A new router (an update's restart) took over our place.
                        routerPid_ = listed;
                        alive = true;
                    }
                    if (!alive && !restarting) {
                        if (table_) table_->routerLeftAt.store(now);
                        routerGone_.store(true);
                        goneAt = now;
                        parkDone = false;
                        AskRestart("Hovercraft Audio quit", kAskRouterGone);
                        if (stop.load()) break;
                    }
                }
                continue;
            }
            if (stop.load()) break;
            if (!running_.load()) {
                // The app stopped after the router read its slot as running for this
                // cycle and sent "go": answered with silence, or the router waited
                // until its deadline and counted a false "late" ("X was late ...
                // clicked") (1.0.0 bug round, 2026-12-13).
                const uint64_t c = slot_->goCycle.load(std::memory_order_acquire);
                if (slot_->doneCycle.load() != c) {
                    AnswerWithSilence(*slot_, c, hdr_->bufferFrames.load());
                    lastCycle_ = c;
                    SetEvent(done_);
                }
                continue;
            }
            const uint32_t gen = hdr_->configGeneration.load();
            if (gen != lastGeneration_ && internal_.load()) {
                // Moved here by the driver (it ignores restart requests): a new rate
                // or buffer left it silent for good. The same format: on as before;
                // another: back onto its device, still open (review, 2026-12-12).
                if (hdr_->sampleRate.load() == rate_ &&
                    std::min<uint32_t>(hdr_->bufferFrames.load(), kMaxFrames) == buffersFrames_)
                    lastGeneration_ = gen;
                else if (MoveBackToDevice())
                    break;  // this thread ends
            }
            if (gen != lastGeneration_ && !internal_.load() &&
                FitsBuffers(hdr_->sampleRate.load(), hdr_->bufferFrames.load(), buffersRate_, buffersFrames_)) {
                // Joined the router, which went to another rate or buffer and is back
                // at this app's own (Windows sound stood in for the interface for a
                // minute; a buffer set and set back in Settings): the generation is
                // higher, the format the app's again. An app that does not restart
                // when asked (butt) was left silent for good, as only an app the
                // driver moved itself was looked at above (audit of 1.2.0, DRV-1;
                // the owner's stream, 2026-12-22). Its buffers are its own slot's
                // and fit again: on as before, and no restart asked for this one.
                // This cycle is still answered with silence, on time; then the line
                // for the log (a file); the app is called again from the next cycle.
                const uint64_t c = slot_->goCycle.load(std::memory_order_acquire);
                if (slot_->doneCycle.load() != c) {
                    AnswerWithSilence(*slot_, c, hdr_->bufferFrames.load());
                    lastCycle_ = c;
                    SetEvent(done_);
                }
                lastGeneration_ = gen;
                DLog("Hovercraft Audio runs at this app's rate and buffer again (%u Hz, %u frames): it plays on, without a "
                     "restart", buffersRate_, buffersFrames_);
                continue;
            }
            if (gen != lastGeneration_) {
                // Rate or buffer size changed under us: the app must start again.
                if (resetFor != gen) {
                    resetFor = gen;
                    cfgAt = GetTickCount64();
                    asked_.fetch_and(~static_cast<uint32_t>(kAskConfig));
                    AskRestart("Hovercraft Audio's rate or buffer changed", kAskConfig);
                    if (stop.load()) break;  // the app closed us from inside that request
                }
                // Until the app has started again, its slot gives silence on time:
                // the router neither waits for it nor counts it late. (Live takes
                // seconds to restart, and every cycle of it was logged as late,
                // 2026-12-10.)
                const uint64_t c = slot_->goCycle.load(std::memory_order_acquire);
                if (slot_->doneCycle.load() != c) {
                    AnswerWithSilence(*slot_, c, hdr_->bufferFrames.load());
                    lastCycle_ = c;
                    SetEvent(done_);
                }
                // Not restarted a while later (it ignores the request): straight onto
                // the device by the driver itself, if the router does not hold it
                // (after this cycle was answered: the router counts none late).
                if (!internal_.load() && parkGen != gen && GetTickCount64() - cfgAt >= kParkAfterMs) {
                    const Move m = MoveRoutedToDevice(true);
                    if (m == Move::Done) break;  // this thread ends
                    if (m == Move::No) parkGen = gen;
                }
                continue;
            }
            const uint64_t c = slot_->goCycle.load(std::memory_order_acquire);
            if (c == lastCycle_ && slot_->doneCycle.load() == c) continue;
            lastCycle_ = c;
            const long index = static_cast<long>(c & 1);

            // Time of this cycle: the router's position, in the host's system time (ns).
            const uint64_t pos = hdr_->samplePos.load();
            LARGE_INTEGER now;
            QueryPerformanceCounter(&now);
            const int64_t sinceCycle = now.QuadPart - hdr_->cycleQpc.load();
            const uint64_t nowNs = static_cast<uint64_t>(timeGetTime()) * 1000000ull;
            const uint64_t cycleNs = nowNs - static_cast<uint64_t>(sinceCycle * 1e9 / qf.QuadPart);
            lastPos_.store(pos);
            lastTimeNs_.store(cycleNs);

            inCallback_.store(true);
            // Moved here by the driver: the app's own (direct) buffers, filled from
            // the slot and emptied into it.
            const bool own = internal_.load();
            const uint32_t n = std::min<uint32_t>(buffersFrames_, kMaxFrames);
            if (own) {
                for (uint32_t ch = 0; ch < static_cast<uint32_t>(kClientChannels); ++ch)
                    if (inMask_ & (1u << ch)) std::memcpy(dIn_[index][ch], slot_->in[index][ch], n * sizeof(float));
            }
            const bool called = running_.load() && callbacks_;
            if (called) CallApp(index, pos, cycleNs, hdr_->sampleRate.load());
            if (stop.load()) break;  // the app stopped and closed us from inside its callback
            if (!called) {
                // Stopped just now: silence for this cycle, never what the app played
                // two cycles ago (1.0.0 bug round, 2026-12-13).
                SilenceOut(*slot_, c, hdr_->bufferFrames.load());
            } else if (own) {
                for (uint32_t ch = 0; ch < static_cast<uint32_t>(kClientChannels); ++ch)
                    if (outMask_ & (1u << ch)) std::memcpy(slot_->out[index][ch], dOut_[index][ch], n * sizeof(float));
            }
            inCallback_.store(false);
            slot_->doneCycle.store(c, std::memory_order_release);
            slot_->cyclesDone.fetch_add(1);
            SetEvent(done_);
        }
        if (mm) AvRevertMmThreadCharacteristics(mm);
    }

    void CallApp(long index, uint64_t pos, uint64_t ns, uint32_t rate) {
        // Whole numbers in for an app that takes them (see GiveIntegerBuffers).
        for (const Shadow& s : shadows_)
            if (s.input && s.half == index) ar::FloatsToInt32(s.f, s.i, intFrames_);
        CallAppNow(index, pos, ns, rate);
        // ...and out. Not if the app let go of its buffers inside its call.
        for (const Shadow& s : shadows_)
            if (!s.input && s.half == index) ar::Int32ToFloats(s.i, s.f, intFrames_);
    }

    void CallAppNow(long index, uint64_t pos, uint64_t ns, uint32_t rate) {
        if (useTimeInfo_) {
            ASIOTime t;
            std::memset(&t, 0, sizeof t);
            t.timeInfo.speed = 1.0;
            SetSamples(t.timeInfo.samplePosition, pos);
            SetStamp(t.timeInfo.systemTime, ns);
            t.timeInfo.sampleRate = static_cast<double>(rate);
            t.timeInfo.flags = kSystemTimeValid | kSamplePositionValid | kSampleRateValid;
            callbacks_->bufferSwitchTimeInfo(&t, index, ASIOTrue);
        } else {
            callbacks_->bufferSwitch(index, ASIOTrue);
        }
    }

    // --- direct ------------------------------------------------------------

    ASIOError CreateDirect(ASIOBufferInfo* bufferInfos, long numChannels, long bufferSize, bool resetSupported) {
        if (!ClaimHolder()) {
            SetError("Too many apps play straight to the device. Start Hovercraft Audio from its icon.");
            return ASE_NotPresent;
        }
        // The mark is written: look for a router once more (it may have got past
        // its wait for holders since EnsureMode looked).
        if (JoinableRouter()) {
            ReleaseHolder();
            mode_ = Mode::None;
            if (BeRouted()) {
                // The generation first (see createBuffers), and the rate the app was
                // told looked at too, not only the buffer (1.0.0 bug round, 2026-12-13).
                const uint32_t gen = hdr_->configGeneration.load(std::memory_order_acquire);
                const uint32_t frames = CurrentFrames(), rate = CurrentRate();
                if (bufferSize == static_cast<long>(frames) && (!toldRate_ || toldRate_ == rate))
                    return CreateRouted(bufferInfos, numChannels, bufferSize, resetSupported, gen, rate);
                SetError("Hovercraft Audio just started: open the audio settings again.");
                DLog("createBuffers: Hovercraft Audio started meanwhile, at %u Hz, %u frames (the app: %u Hz, %ld frames): "
                     "asking the app to restart",
                     rate, frames, toldRate_, bufferSize);
                toldRate_ = 0;  // (asked once for the rate, as in createBuffers)
                RestartOnce(callbacks_, gen, frames, rate);
                return ASE_InvalidMode;
            }
            // It cannot be joined: straight to the device after all (the format
            // init reported still holds).
            mode_ = Mode::Direct;
            if (!ClaimHolder()) {
                SetError("Too many apps play straight to the device. Start Hovercraft Audio from its icon.");
                return ASE_NotPresent;
            }
        }
        // device.txt afresh, and the chosen device tried again: a stand-in (the
        // interface was not plugged in when the app opened the driver) stayed for
        // as long as the app ran, through every restart of its audio (1.0.0 bug
        // round, 2026-12-13). Another format than the app was told: the restart
        // below.
        probed_ = false;
        auto e = std::make_unique<DirectEngine>();
        std::string err;
        if (!OpenDevice(*e, err, false)) {
            ReleaseHolder();
            SetError(err);
            DLog("createBuffers: cannot open the device: %s", err.c_str());
            return ASE_NotPresent;
        }
        if (e->Frames() != static_cast<uint32_t>(bufferSize) || e->Rate() != rate_) {
            // The device was changed meanwhile (its panel, or the chosen one was
            // taken): report what it runs at now, and ask the app to start once
            // more, so its next try fits.
            const std::string what = "'" + Utf8(e->Name()) + "' now runs at " + std::to_string(e->Rate()) + " Hz, " +
                                     std::to_string(e->Frames()) + " frames";
            TakeFormat(*e);
            KeepLook();  // the next look tells the app this format at once
            e.reset();
            ReleaseHolder();
            SetError(what + ": open the audio settings again.");
            DLog("createBuffers: %s (%ld frames asked): asking the app to restart", what.c_str(), bufferSize);
            RestartOnce(callbacks_, 0, frames_, rate_);
            return ASE_InvalidMode;
        }
        engine_ = std::move(e);
        dName_ = engine_->Name();
        inLat_ = engine_->InLat();
        outLat_ = engine_->OutLat();
        KeepLook();
        const size_t frames = static_cast<size_t>(bufferSize);
        dMem_.assign(2 * 2 * kClientChannels * frames, 0.0f);
        for (int h = 0; h < 2; ++h) {
            for (int ch = 0; ch < kClientChannels; ++ch) {
                dIn_[h][ch] = dMem_.data() + ((h * 2 + 0) * kClientChannels + ch) * frames;
                dOut_[h][ch] = dMem_.data() + ((h * 2 + 1) * kClientChannels + ch) * frames;
            }
        }
        uint32_t inMask = 0, outMask = 0;
        for (long i = 0; i < numChannels; ++i) {
            ASIOBufferInfo& bi = bufferInfos[i];
            if (bi.isInput) {
                bi.buffers[0] = dIn_[0][bi.channelNum];
                bi.buffers[1] = dIn_[1][bi.channelNum];
                inMask |= 1u << bi.channelNum;
            } else {
                bi.buffers[0] = dOut_[0][bi.channelNum];
                bi.buffers[1] = dOut_[1][bi.channelNum];
                outMask |= 1u << bi.channelNum;
            }
        }
        inMask_ = inMask;
        outMask_ = outMask;
        // The device's own cycle reads these, never engine_ (reset under it while
        // a cycle was under way: review, 2026-12-12).
        devInCh_ = engine_->In();
        devOutCh_ = engine_->Out();
        buffersFrames_ = static_cast<uint32_t>(bufferSize);
        buffersRate_ = rate_;
        buffersReady_ = true;
        madeBuffers_ = true;
        restartAsk_.Clear();
        DLog("direct buffers on '%s': %ld frames, %u in, %u out channels (device %u in, %u out); restart on request %s",
             Utf8(dName_).c_str(), bufferSize, static_cast<unsigned>(__builtin_popcount(inMask)),
             static_cast<unsigned>(__builtin_popcount(outMask)), engine_->In(), engine_->Out(),
             resetSupported ? "supported" : "not said");
        StartWatcher();
        return ASE_OK;
    }

    // One period of the device, on its audio thread: its inputs to the app's
    // channels of the same number, the app, the app's outputs to the device.
    void DirectCycle(float* const* devIn, float* const* devOut) {
        const uint32_t n = frames_;
        const uint32_t devInN = devInCh_, devOutN = devOutCh_;
        // Marked as under way BEFORE devQuiet_ is read: a move onto the router
        // sets devQuiet_, then waits until no cycle is under way (the other way
        // round a cycle could slip past and call the app beside the router's
        // worker: review, 2026-12-12).
        cbThread_.store(GetCurrentThreadId(), std::memory_order_seq_cst);
        if (devQuiet_.load(std::memory_order_seq_cst)) {
            // The app is fed through the router now: the device only plays silence.
            for (uint32_t ch = 0; ch < devOutN; ++ch) std::memset(devOut[ch], 0, n * sizeof(float));
            cbThread_.store(0);
            return;
        }
        const long half = dHalf_;
        dHalf_ ^= 1;
        const uint32_t inMask = inMask_, outMask = outMask_;
        for (uint32_t ch = 0; ch < static_cast<uint32_t>(kClientChannels); ++ch) {
            if (!(inMask & (1u << ch))) continue;
            if (ch < devInN) std::memcpy(dIn_[half][ch], devIn[ch], n * sizeof(float));
            else std::memset(dIn_[half][ch], 0, n * sizeof(float));
        }
        const uint64_t pos = dPos_.load(std::memory_order_relaxed);
        const uint64_t ns = static_cast<uint64_t>(timeGetTime()) * 1000000ull;
        lastPos_.store(pos);
        lastTimeNs_.store(ns);
        // Not called (stopping): silence, never its buffer from two periods ago.
        const bool called = running_.load() && callbacks_;
        if (called) CallApp(half, pos, ns, rate_);
        for (uint32_t ch = 0; ch < devOutN; ++ch) {
            float* out = devOut[ch];
            if (called && ch < static_cast<uint32_t>(kClientChannels) && (outMask & (1u << ch))) {
                const float* src = dOut_[half][ch];
                for (uint32_t i = 0; i < n; ++i) out[i] = SafeSample(src[i]);
            } else {
                std::memset(out, 0, n * sizeof(float));
            }
        }
        dPos_.store(pos + n, std::memory_order_relaxed);
        cbThread_.store(0);
    }

    // While buffers exist straight on the device: ask the app to restart when a
    // router starts (it then plays through it), when the device's own settings
    // changed, or when the device stopped calling (unplugged).
    void StartWatcher() {
        watchStop_ = std::make_shared<std::atomic<bool>>(false);
        auto* arg = new WorkerArg{this, watchStop_, PinModule()};
        DWORD tid = 0;
        watcher_ = CreateThread(nullptr, 0, &Driver::WatchEntry, arg, 0, &tid);
        watcherTid_ = watcher_ ? tid : 0;
        if (!watcher_) {
            if (arg->mod) FreeLibrary(arg->mod);
            delete arg;
        }
    }

    void StopWatcher() {
        if (!watcher_) return;
        watchStop_->store(true);
        // From inside its own restart request: it ends by itself when that returns.
        if (GetCurrentThreadId() != watcherTid_ && WaitForSingleObject(watcher_, 3000) != WAIT_OBJECT_0)
            DLog("the watcher did not end in 3 s (the app's restart request hangs)");
        CloseHandle(watcher_);
        watcher_ = nullptr;
        watcherTid_ = 0;
    }

    static DWORD WINAPI WatchEntry(void* p) {
        std::unique_ptr<WorkerArg> a(static_cast<WorkerArg*>(p));
        std::shared_ptr<std::atomic<bool>> stop = a->stop;
        t_watchStop = stop.get();  // (AppLock)
        a->self->Watch(*stop);
        t_watchStop = nullptr;
        const HMODULE mod = a->mod;
        a.reset();
        stop.reset();
        EndPinnedThread(mod);
        return 0;
    }

    void Watch(const std::atomic<bool>& stop) {
        PidWatch router;
        uint64_t seen = engine_->Periods();
        ULONGLONG lastMove = GetTickCount64();
        ULONGLONG cameAt = 0;  // when a router came and the app was asked to restart
        ULONGLONG lastTry = 0;  // the last try to move it
        bool moveDone = false;  // moving it by the driver was done (or given up) for this router
        while (!stop.load()) {
            Sleep(50);
            if (stop.load()) break;
            const ULONGLONG now = GetTickCount64();
            const uint32_t rp = table_ ? table_->routerPid.load() : 0;
            // A router this process could not join is no reason to restart again.
            if (rp && !RouterRefused(rp) && router.Alive(rp) && RouterMutexThere()) {
                if (mode_ == Mode::Direct && !internal_.load()) {
                    AskRestart("Hovercraft Audio started", kAskRouterCame);
                    // Not restarted 1.5 s later (butt, through PortAudio, never does):
                    // the driver moves it onto the router by itself, as soon as the
                    // router runs at its rate and buffer (a try every 250 ms).
                    if (!cameAt) cameAt = now;
                    else if (!moveDone && now - cameAt >= kMoveAfterMs && now - lastTry >= 250) {
                        lastTry = now;
                        const bool last = now - cameAt >= kMoveGiveUpMs;
                        if (parkedSlot_) {
                            // Put straight onto the device by the driver when the router
                            // went: back into its own place there (not a second one).
                            const Move m = UnparkToRouter(last);
                            if (m == Move::Done) break;  // engine_ is gone: this thread ends here
                            moveDone = m != Move::Later;
                        } else {
                            moveDone = MoveOntoRouter(last) != Move::Later;
                        }
                    }
                }
                continue;
            }
            cameAt = lastTry = 0;
            moveDone = false;
            if (internal_.load()) continue;  // fed through the router: the device only plays silence
            // The device's own messages: a new rate or buffer in its panel means a
            // restart (not in the first 2 s: some drivers say so once right after
            // starting); a resync or new latencies are only passed on.
            if (const uint32_t notes = engine_->TakeNotes()) {
                if (notes & Device::kNoteResync) Tell(kAsioResyncRequest);
                if (notes & Device::kNoteLatency) Tell(kAsioLatenciesChanged);
            }
            // Windows sound followed Windows' default device by itself (DirectEngine's Loop).
            if (engine_->TakeSwitched())
                DLog("Windows' default sound device changed: playing on it now, at the same rate and buffer");
            if (engine_->NeedsReopen()) {
                if (engine_->SettingsChanged() && running_.load() && now - startedAt_ > 2000) {
                    AskRestart(engine_->IsAsio() ? "the device's own settings changed"
                                                 : "Windows' sound device changed, and not at the same rate and buffer",
                               kAskDevice);
                    continue;
                }
                engine_->ClearReopen();
            }
            const uint64_t p = engine_->Periods();
            if (p != seen || !running_.load()) {
                seen = p;
                lastMove = now;
            } else if (now - lastMove > 2000) {
                if (sharing_ && !g_noSharing.exchange(true)) {
                    // Shared with another app, it stopped calling this one: Windows
                    // sound stands in from the restart on.
                    ForgetLook();
                    DLog("'%s' stopped calling while shared with another app: Windows sound stands in from now on",
                         choice_.name.c_str());
                }
                AskRestart("the device stopped calling for 2 s (unplugged?)", kAskStall);
            }
        }
    }

    // --- moved by the driver itself (the app ignores restart requests) ------

    enum class Move { Done, No, Later };

    // On the watcher's thread: the app plays straight, a router runs, and the
    // app did not restart when asked. Its buffers stay; the router's audio is
    // copied in and out of them; the device stays open, silent, until the app
    // lets go of it (closing it here, off the app's thread, would not be safe
    // with an ASIO interface). Only when the router runs at the app's rate and
    // buffer: until then Later (it may have no device yet: it waits for the apps
    // playing straight first), and at the last try it plays straight on until it
    // restarts.
    Move MoveOntoRouter(bool last) {
        if (mode_ != Mode::Direct || internal_.load() || !buffersReady_ || !engine_) return Move::No;
        // Only while the app plays: the device then runs, and keeps running,
        // silent, until the app lets go (a device stopped at the move was never
        // started again by a move back: review, 2026-12-12).
        if (!running_.load()) return last ? Move::No : Move::Later;
        // A look at the router's rate and buffer first: nothing is claimed and
        // the app plays on meanwhile (laptop, 2026-12-11: the old way waited 3 s
        // in silence for a router without a device, then gave up for good).
        uint32_t rate = 0, frames = 0;
        RouterFormat(rate, frames);
        frames = std::min<uint32_t>(frames, kMaxFrames);
        if (!rate || !frames || rate != rate_ || frames != buffersFrames_) {
            if (!last) return Move::Later;
            if (!rate || !frames)
                DLog("the app did not restart when asked, and Hovercraft Audio has no sound device: it plays straight on");
            else
                DLog("the app did not restart when asked; Hovercraft Audio runs at %u Hz, %u frames and this app at %u Hz, "
                     "%u frames: it plays straight on until it restarts",
                     rate, frames, rate_, buffersFrames_);
            return Move::No;
        }
        // A free place there first, before the device is quieted: a router with
        // all its places taken silenced the device for a moment at every try (a
        // click every 250 ms for 10 s), and the refusal was not kept (1.0.0 bug
        // round, 2026-12-13). Kept now: tried again once it has room.
        if (!RouterHasRoom()) {
            NoteRouterRefused(false);
            DLog("the app did not restart when asked, and Hovercraft Audio has no free place for it: it plays straight on");
            return Move::No;
        }
        // The device stops calling the app first; a call under way ends (no lock
        // is held while waiting for it: the app may call us from inside it).
        devQuiet_.store(true);
        for (int i = 0; i < 500 && cbThread_.load(); ++i) Sleep(1);
        std::unique_lock<std::recursive_mutex> lock(modeMu_, std::try_to_lock);
        if (!lock.owns_lock() || mode_ != Mode::Direct || internal_.load() || !buffersReady_ || !engine_ || !running_.load() ||
            engineDeferred_ || !engine_->Started()) {
            devQuiet_.store(false);
            return Move::Later;  // the app is busy with its buffers: next time
        }
        if (!ConnectRouted()) {
            devQuiet_.store(false);
            NoteRouterRefused(refusedForGood_);  // (the place was taken meanwhile: as above)
            if (!last) return Move::Later;
            DLog("the app did not restart when asked, and Hovercraft Audio cannot be joined (%s): it plays straight on", error_);
            return Move::No;
        }
        // The generation before the rate and buffer (see createBuffers).
        const uint32_t gen = hdr_->configGeneration.load(std::memory_order_acquire);
        rate = hdr_->sampleRate.load();
        frames = std::min<uint32_t>(hdr_->bufferFrames.load(), kMaxFrames);
        if (rate != rate_ || frames != buffersFrames_) {  // changed in between
            TearDownRouted();
            devQuiet_.store(false);
            return Move::Later;
        }
        slot_->activeIn.store(inMask_);
        slot_->activeOut.store(outMask_);
        lastGeneration_ = gen;
        if (running_.load()) {
            for (int h = 0; h < 2; ++h)
                for (int ch = 0; ch < kClientChannels; ++ch)
                    if (outMask_ & (1u << ch)) std::memset(slot_->out[h][ch], 0, sizeof slot_->out[h][ch]);
            lastCycle_ = hdr_->cycle.load();
            slot_->doneCycle.store(lastCycle_);
            slot_->state.store(kSlotRunning, std::memory_order_seq_cst);
        }
        internal_.store(true);
        mode_ = Mode::Routed;
        ReleaseHolder();  // the router may take the device now (an interface for several apps plays for both)
        asked_.fetch_and(~static_cast<uint32_t>(kAskRouterCame | kAskRouterGone));
        StartWorker();
        DLog("the app did not restart when asked: moved onto Hovercraft Audio by itself (router pid %u); '%s' stays open, "
             "silent, until the app lets go of it",
             routerPid_, Utf8(dName_).c_str());
        return Move::Done;
    }

    // On the worker's own thread, which ends right after: the router went, or
    // changed its rate or buffer, while the app, moved here by the driver, does
    // not restart when asked. Back onto the device it still holds open.
    bool MoveBackToDevice() {
        std::unique_lock<std::recursive_mutex> lock(modeMu_, std::try_to_lock);
        if (!lock.owns_lock()) return false;  // the app is busy with its buffers: next time
        if (!internal_.load() || !buffersReady_ || !engine_) return false;
        if (!ClaimHolder()) return false;
        if (engine_->IsAsio() && table_ && holder_ >= 0) table_->holders[holder_].asio.store(1);
        internal_.store(false);
        mode_ = Mode::Direct;
        TearDownRouted();  // (from this very thread: the worker's handle is closed, it ends after this)
        routerGone_.store(false);
        asked_.fetch_and(~static_cast<uint32_t>(kAskRouterCame | kAskRouterGone));
        dPos_.store(lastPos_.load() + buffersFrames_);  // on from the router's last period, not one back
        devQuiet_.store(false);        // the device calls the app again
        DLog("Hovercraft Audio went or changed its rate or buffer, and the app did not restart: back straight on '%s' by "
             "itself", Utf8(dName_).c_str());
        return true;
    }

    // On the worker's own thread, which ends right after Done: the app joined the
    // router, which went (or, routerThere, changed its rate or buffer), and the
    // app does not restart when asked (butt, through PortAudio). It got no more
    // calls and was silent until its stream was started again (review,
    // 2026-12-12). Now the driver opens the device by itself, off the app's
    // thread (an ASIO interface on a thread of its own, which also closes it),
    // at the app's rate and buffer, and the app plays straight on it with its
    // buffers where they are: in its slot of the router's memory, kept (the
    // slot parked: no router calls or mixes it) until the app lets go.
    // Later: the app is busy with its buffers. No: not possible (another rate
    // or buffer, no device; with the router there, an ASIO interface it holds).
    Move MoveRoutedToDevice(bool routerThere) {
        std::unique_lock<std::recursive_mutex> lock(modeMu_, std::try_to_lock);
        if (!lock.owns_lock()) return Move::Later;
        if (mode_ != Mode::Routed || internal_.load() || !buffersReady_ || !slot_ || !hdr_) return Move::No;
        if (!running_.load()) return Move::Later;  // stopped: it may be restarting after all
        probed_ = false;  // device.txt afresh
        if (routerThere) {
            DeviceChoice c;
            if (ReadDeviceFile(StateDir(), c) && c.found && c.kind == "asio") {
                DLog("the app did not restart when asked; Hovercraft Audio has the interface: it stays silent until it restarts, "
                     "or until Hovercraft Audio runs at its rate and buffer again");
                return Move::No;
            }
        }
        if (!ClaimHolder()) return Move::No;
        auto e = std::make_unique<DirectEngine>();
        e->OffAppThread(buffersFrames_);
        std::string err;
        if (!OpenDevice(*e, err, false)) {
            ReleaseHolder();
            DLog("the app did not restart when asked, and the device cannot be opened (%s): it stays silent until it "
                 "restarts", err.c_str());
            return Move::No;
        }
        if (e->Rate() != buffersRate_ || e->Frames() != buffersFrames_) {
            DLog("the app did not restart when asked; '%s' runs at %u Hz, %u frames and the app at %u Hz, %u frames: it "
                 "stays silent until it restarts",
                 Utf8(e->Name()).c_str(), e->Rate(), e->Frames(), buffersRate_, buffersFrames_);
            e.reset();
            ReleaseHolder();
            return Move::No;
        }
        if (e->IsAsio() && table_ && holder_ >= 0) table_->holders[holder_].asio.store(1);
        // The app's buffers: its slot. The slot is parked (no Go, nothing mixed).
        const uint32_t inMask = slot_->activeIn.load(), outMask = slot_->activeOut.load();
        for (int h = 0; h < 2; ++h)
            for (int ch = 0; ch < kClientChannels; ++ch) {
                dIn_[h][ch] = slot_->in[h][ch];
                dOut_[h][ch] = slot_->out[h][ch];
            }
        slot_->activeIn.store(0);
        slot_->activeOut.store(0);
        slot_->state.store(kSlotClaimed, std::memory_order_seq_cst);
        // Direct (at the device's format, the app's own) BEFORE the router's memory
        // is taken away: hdr_ was null while the mode still said Routed, and a host
        // asking for the rate meanwhile read it (1.0.0 bug round, 2026-12-13).
        TakeFormat(*e);
        mode_ = Mode::Direct;
        parkedMap_ = map_;
        parkedHdr_ = hdr_;
        parkedXMap_ = xmap_;
        parkedExtra_ = extra_;
        parkedSlot_ = slot_;
        map_ = nullptr;
        hdr_ = nullptr;
        xmap_ = nullptr;
        extra_ = nullptr;
        slot_ = nullptr;
        slotIndex_ = -1;
        StopWorker();  // (from this very thread: its handle is closed, it ends after this)
        if (go_) CloseHandle(go_);
        if (done_) CloseHandle(done_);
        go_ = done_ = nullptr;
        engine_ = std::move(e);
        devInCh_ = engine_->In();
        devOutCh_ = engine_->Out();
        inMask_ = inMask;
        outMask_ = outMask;
        routerGone_.store(false);
        asked_.fetch_and(~static_cast<uint32_t>(kAskRouterCame | kAskRouterGone | kAskConfig));
        dHalf_ = static_cast<long>((lastCycle_ + 1) & 1);
        dPos_.store(lastPos_.load() + buffersFrames_);
        devQuiet_.store(false);
        engineDeferred_ = false;
        startedAt_ = GetTickCount64();
        if (!engine_->Start([this](float* const* in, float* const* out) { DirectCycle(in, out); }, err))
            DLog("'%s' would not start for the app: %s", Utf8(dName_).c_str(), err.c_str());
        StartWatcher();
        DLog("Hovercraft Audio %s, and the app did not restart: straight on '%s' by itself",
             routerThere ? "changed its rate or buffer" : "went", Utf8(dName_).c_str());
        return Move::Done;
    }

    // On the watcher's thread: an app the driver put straight onto the device
    // (MoveRoutedToDevice) does not restart now that a router runs again, in the
    // memory its buffers are in (it kept the place), at their rate and buffer:
    // back into its own place there, and the device closed (it was opened off
    // the app's thread, so closing it here is safe too).
    Move UnparkToRouter(bool last) {
        if (!parkedSlot_ || !parkedHdr_ || mode_ != Mode::Direct || internal_.load() || !engine_ || !engine_->OwnThread())
            return Move::No;
        const uint32_t rp = table_ ? table_->routerPid.load() : 0;
        if (parkedHdr_->magic != kMagic || parkedHdr_->version != kVersion || !rp || parkedHdr_->routerPid.load() != rp)
            return last ? Move::No : Move::Later;
        // The generation before the rate and buffer, and that one kept (see
        // createBuffers; 1.0.0 bug round, 2026-12-13).
        const uint32_t gen = parkedHdr_->configGeneration.load(std::memory_order_acquire);
        const uint32_t rate = parkedHdr_->sampleRate.load();
        const uint32_t frames = std::min<uint32_t>(parkedHdr_->bufferFrames.load(), kMaxFrames);
        if (rate != buffersRate_ || frames != buffersFrames_) {
            if (!last) return Move::Later;
            DLog("the app did not restart when asked; Hovercraft Audio runs at %u Hz, %u frames and this app at %u Hz, "
                 "%u frames: it plays straight on until it restarts",
                 rate, frames, buffersRate_, buffersFrames_);
            return Move::No;
        }
        // Its place among the 16: in the Header, or among places 9-16.
        const bool inMain = parkedSlot_ >= parkedHdr_->slots && parkedSlot_ < parkedHdr_->slots + kMainSlots;
        if (!inMain && !parkedExtra_) return Move::No;
        const int idx = inMain ? static_cast<int>(parkedSlot_ - parkedHdr_->slots)
                               : kMainSlots + static_cast<int>(parkedSlot_ - parkedExtra_->slots);
        wchar_t name[96];
        wsprintfW(name, kGoEventFmt, idx);
        HANDLE go = OpenEventW(SYNCHRONIZE | EVENT_MODIFY_STATE, FALSE, name);
        wsprintfW(name, kDoneEventFmt, idx);
        HANDLE done = OpenEventW(SYNCHRONIZE | EVENT_MODIFY_STATE, FALSE, name);
        auto drop = [&] {
            if (go) CloseHandle(go);
            if (done) CloseHandle(done);
        };
        if (!go || !done) {
            drop();
            return last ? Move::No : Move::Later;
        }
        // The device stops calling the app first (as in MoveOntoRouter).
        devQuiet_.store(true);
        for (int i = 0; i < 500 && cbThread_.load(); ++i) Sleep(1);
        std::unique_lock<std::recursive_mutex> lock(modeMu_, std::try_to_lock);
        if (!lock.owns_lock() || !parkedSlot_ || mode_ != Mode::Direct || internal_.load() || !engine_) {
            devQuiet_.store(false);
            drop();
            return Move::Later;
        }
        engine_->Stop();
        engine_.reset();
        ReleaseHolder();
        map_ = parkedMap_;
        hdr_ = parkedHdr_;
        xmap_ = parkedXMap_;
        extra_ = parkedExtra_;
        slot_ = parkedSlot_;
        slotIndex_ = idx;
        parkedMap_ = nullptr;
        parkedHdr_ = nullptr;
        parkedXMap_ = nullptr;
        parkedExtra_ = nullptr;
        parkedSlot_ = nullptr;
        go_ = go;
        done_ = done;
        routerPid_ = rp;
        routerGone_.store(false);
        slot_->activeIn.store(inMask_);
        slot_->activeOut.store(outMask_);
        lastGeneration_ = gen;
        if (running_.load()) {
            for (int h = 0; h < 2; ++h)
                for (int ch = 0; ch < kClientChannels; ++ch)
                    if (outMask_ & (1u << ch)) std::memset(slot_->out[h][ch], 0, sizeof slot_->out[h][ch]);
            lastCycle_ = hdr_->cycle.load();
            slot_->doneCycle.store(lastCycle_);
            slot_->state.store(kSlotRunning, std::memory_order_seq_cst);
        }
        mode_ = Mode::Routed;
        devQuiet_.store(false);
        asked_.fetch_and(~static_cast<uint32_t>(kAskRouterCame | kAskRouterGone | kAskConfig));
        StartWorker();
        StopWatcher();  // (this very thread, which ends right after: its handle is closed)
        DLog("Hovercraft Audio is back, and the app did not restart: back into its place on it by itself (router pid %u)", rp);
        return Move::Done;
    }

    // The parked slot and the router's memory it is in (MoveRoutedToDevice).
    void ReleaseParked() {
        if (parkedSlot_) {
            parkedSlot_->activeIn.store(0);
            parkedSlot_->activeOut.store(0);
            parkedSlot_->askedRate.store(0);
            ClearAppStamp(parkedSlot_->app);  // before the pid (as ReleaseHolder; 1.0.0 bug round, 2026-12-13)
            parkedSlot_->pid.store(0);
            parkedSlot_->state.store(kSlotFree, std::memory_order_release);
            parkedSlot_ = nullptr;
        }
        if (parkedHdr_) UnmapViewOfFile(parkedHdr_);
        parkedHdr_ = nullptr;
        if (parkedMap_) CloseHandle(parkedMap_);
        parkedMap_ = nullptr;
        if (parkedExtra_) UnmapViewOfFile(parkedExtra_);
        parkedExtra_ = nullptr;
        if (parkedXMap_) CloseHandle(parkedXMap_);
        parkedXMap_ = nullptr;
    }

    // The router's single-instance mutex is there: with the pid in the table,
    // a running router for sure (a pid alone may belong to another program by
    // now, after a crash).
    static bool RouterMutexThere() {
        HANDLE m = OpenMutexW(SYNCHRONIZE, FALSE, kRouterMutexName);
        if (!m) return GetLastError() == ERROR_ACCESS_DENIED;  // there, but not ours to open
        CloseHandle(m);
        return true;
    }

    // --- state ---------------------------------------------------------------

    std::atomic<long> refs_{1};
    HWND hwnd_ = nullptr;
    std::atomic<Mode> mode_{Mode::None};
    char error_[124] = "";

    // the direct table
    HANDLE tableMap_ = nullptr;
    DirectTable* table_ = nullptr;
    int holder_ = -1;
    PidWatch hostWatch_;  // looks for the router from the app's thread

    // routed
    HANDLE map_ = nullptr;
    Header* hdr_ = nullptr;
    HANDLE xmap_ = nullptr;          // places 9-16 (protocol.h ExtraSlots)
    ExtraSlots* extra_ = nullptr;
    ClientSlot* slot_ = nullptr;
    int slotIndex_ = -1;
    HANDLE go_ = nullptr, done_ = nullptr, worker_ = nullptr;
    DWORD workerTid_ = 0;
    std::shared_ptr<std::atomic<bool>> workerStop_;
    uint32_t routerPid_ = 0;
    std::atomic<bool> routerGone_{false};
    uint64_t lastCycle_ = 0;
    uint32_t lastGeneration_ = 0;

    // direct
    bool probed_ = false, standIn_ = false;
    bool sharing_ = false;  // the chosen ASIO interface, shared with another app that plays on it
    // Moved by the driver itself (the app did not restart when asked): its
    // direct buffers, fed through the router; the device open but silent.
    std::atomic<bool> internal_{false};
    std::atomic<bool> devQuiet_{false};  // the device's cycle does not call the app
    std::recursive_mutex modeMu_;        // the moves done off the app's thread, and the app's buffer calls
    DeviceChoice choice_;
    std::unique_ptr<DirectEngine> engine_;
    std::wstring dName_;
    uint32_t rate_ = 0, frames_ = 0, inLat_ = 0, outLat_ = 0;
    std::vector<float> dMem_;
    float* dIn_[2][kClientChannels] = {};
    float* dOut_[2][kClientChannels] = {};
    // Whole-number samples (an app that takes no others: see init).
    struct Shadow {
        long half;
        bool input;
        float* f;    // the buffer made for it, as for any app
        int32_t* i;  // the one it was given
    };
    bool int32_ = false;
    std::vector<Shadow> shadows_;
    std::vector<int32_t> intMem_;
    uint32_t intFrames_ = 0;
    uint32_t inMask_ = 0, outMask_ = 0;
    uint32_t devInCh_ = 0, devOutCh_ = 0;  // the device's channels (DirectCycle)
    uint32_t toldRate_ = 0;                 // the rate the app was told (0: not yet)
    uint32_t askedRate_ = 0;                // a rate it asked for and did not get (TellAskedRate)
    std::vector<uint32_t> refused_;         // the rates it asked about and was told no (RateToTell)
    bool madeBuffers_ = false;              // it made its buffers once (it plays)
    bool saidYes_ = false;                  // a rate it asked about would do
    RestartAsk restartAsk_;                 // the format a refusing createBuffers last asked a restart for
    std::shared_ptr<RestartAsks> restartAsks_;  // restart requests on their way (RestartSoon): their gate and callbacks
    std::atomic<ULONGLONG> roomLookAt_{0};
    std::atomic<bool> roomSeen_{false};
    bool refusedForGood_ = false;           // the last join failed for good (another version)
    long dHalf_ = 0;
    std::atomic<uint64_t> dPos_{0};
    HANDLE watcher_ = nullptr;
    DWORD watcherTid_ = 0;
    std::shared_ptr<std::atomic<bool>> watchStop_;

    // both
    ASIOCallbacks* callbacks_ = nullptr;
    bool useTimeInfo_ = false;
    bool buffersReady_ = false;
    uint32_t buffersFrames_ = 0;  // the size this app's buffers were made with
    uint32_t buffersRate_ = 0;    // ...and the rate they run at
    // An app put straight onto the device by the driver (MoveRoutedToDevice):
    // its buffers stay in its slot of the router's memory, kept until it lets go.
    HANDLE parkedMap_ = nullptr;
    Header* parkedHdr_ = nullptr;
    HANDLE parkedXMap_ = nullptr;      // (places 9-16, when the slot is one of them)
    ExtraSlots* parkedExtra_ = nullptr;
    ClientSlot* parkedSlot_ = nullptr;
    std::atomic<bool> running_{false};
    std::atomic<bool> inCallback_{false};
    std::atomic<uint32_t> asked_{0};             // kAsk... causes already asked since the buffers were made
    std::atomic<DWORD> cbThread_{0};             // the thread inside the app's callback now (direct)
    bool engineDeferred_ = false;                // stopped or closed from inside that callback: finish later
    ULONGLONG startedAt_ = 0;
    std::atomic<uint64_t> lastPos_{0}, lastTimeNs_{0};
};

class Factory final : public IClassFactory {
public:
    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID riid, void** ppv) override {
        if (!ppv) return E_POINTER;
        if (IsEqualIID(riid, IID_IUnknown) || IsEqualIID(riid, IID_IClassFactory)) {
            *ppv = static_cast<IClassFactory*>(this);
            return S_OK;
        }
        *ppv = nullptr;
        return E_NOINTERFACE;
    }
    ULONG STDMETHODCALLTYPE AddRef() override { return 2; }
    ULONG STDMETHODCALLTYPE Release() override { return 1; }
    HRESULT STDMETHODCALLTYPE CreateInstance(IUnknown* outer, REFIID riid, void** ppv) override {
        if (outer) return CLASS_E_NOAGGREGATION;
        Driver* d = new (std::nothrow) Driver;
        if (!d) return E_OUTOFMEMORY;
        const HRESULT hr = d->QueryInterface(riid, ppv);
        d->Release();
        return hr;
    }
    HRESULT STDMETHODCALLTYPE LockServer(BOOL lock) override {
        lock ? ++g_locks : --g_locks;
        return S_OK;
    }
};

Factory g_factory;

// Self-registration, for an installer (the dev build uses dev\switch.ps1).
LONG SetKeyValue(HKEY root, const wchar_t* key, const wchar_t* name, const wchar_t* value) {
    HKEY h;
    LONG r = RegCreateKeyExW(root, key, 0, nullptr, 0, KEY_WRITE, nullptr, &h, nullptr);
    if (r != ERROR_SUCCESS) return r;
    r = RegSetValueExW(h, name, 0, REG_SZ, reinterpret_cast<const BYTE*>(value),
                       static_cast<DWORD>((wcslen(value) + 1) * sizeof(wchar_t)));
    RegCloseKey(h);
    return r;
}

// Our entry under HKLM\SOFTWARE\ASIO (by name), if there is one, names one of
// our own class ids (or nothing): never overwrite or delete another product's
// entry that happens to use the same name.
bool AsioKeyIsOurs(const wchar_t* name = AR_DRIVER_NAME_W) {
    wchar_t text[64] = {};
    DWORD size = sizeof text;
    const std::wstring key = std::wstring(L"SOFTWARE\\ASIO\\") + name;
    const LONG r = RegGetValueW(HKEY_LOCAL_MACHINE, key.c_str(), L"CLSID", RRF_RT_REG_SZ, nullptr, text, &size);
    if (r == ERROR_FILE_NOT_FOUND) return true;
    if (r != ERROR_SUCCESS) return false;
    for (const wchar_t* own : kOwnClsids)
        if (_wcsicmp(text, own) == 0) return true;
    return false;
}

}  // namespace

extern "C" {

BOOL WINAPI DllMain(HINSTANCE inst, DWORD reason, void*) {
    if (reason == DLL_PROCESS_ATTACH) {
        g_module = inst;
        InitializeCriticalSection(&g_logLock);
        DisableThreadLibraryCalls(inst);
    }
    return TRUE;
}

STDAPI DllGetClassObject(REFCLSID rclsid, REFIID riid, void** ppv) {
    if (!IsEqualCLSID(rclsid, kClsid)) return CLASS_E_CLASSNOTAVAILABLE;
    return g_factory.QueryInterface(riid, ppv);
}

STDAPI DllCanUnloadNow() { return (g_objects.load() == 0 && g_locks.load() == 0) ? S_OK : S_FALSE; }

STDAPI DllRegisterServer() {
    if (!AsioKeyIsOurs()) return SELFREG_E_CLASS;
    wchar_t path[MAX_PATH];
    GetModuleFileNameW(g_module, path, MAX_PATH);
    const wchar_t* clsid = AR_CLSID_TEXT;
    const std::wstring clsKey = std::wstring(L"SOFTWARE\\Classes\\CLSID\\") + clsid;
    const std::wstring inproc = clsKey + L"\\InprocServer32";
    const std::wstring asioKey = L"SOFTWARE\\ASIO\\" AR_DRIVER_NAME_W;
    if (SetKeyValue(HKEY_LOCAL_MACHINE, clsKey.c_str(), nullptr, AR_DRIVER_NAME_W) ||
        SetKeyValue(HKEY_LOCAL_MACHINE, inproc.c_str(), nullptr, path) ||
        SetKeyValue(HKEY_LOCAL_MACHINE, inproc.c_str(), L"ThreadingModel", L"Apartment") ||
        SetKeyValue(HKEY_LOCAL_MACHINE, asioKey.c_str(), L"CLSID", clsid) ||
        SetKeyValue(HKEY_LOCAL_MACHINE, asioKey.c_str(), L"Description", AR_DRIVER_NAME_W))
        return SELFREG_E_CLASS;
    // The same driver's entry under its old name (Audio Router, up to 0.2.8)
    // goes, so apps do not list it twice.
    if (AsioKeyIsOurs(AR_OLD_NAME_W)) RegDeleteTreeW(HKEY_LOCAL_MACHINE, L"SOFTWARE\\ASIO\\" AR_OLD_NAME_W);
    return S_OK;
}

STDAPI DllUnregisterServer() {
    if (AsioKeyIsOurs()) RegDeleteTreeW(HKEY_LOCAL_MACHINE, L"SOFTWARE\\ASIO\\" AR_DRIVER_NAME_W);
    if (AsioKeyIsOurs(AR_OLD_NAME_W)) RegDeleteTreeW(HKEY_LOCAL_MACHINE, L"SOFTWARE\\ASIO\\" AR_OLD_NAME_W);
    RegDeleteTreeW(HKEY_LOCAL_MACHINE, L"SOFTWARE\\Classes\\CLSID\\" AR_CLSID_TEXT);
    return S_OK;
}

}  // extern "C"
