// Hovercraft Audio - the router process.
// Copyright (C) 2026 Samz Paul. Licensed under the GNU GPL version 3.
//
// Owns the real sound device and its clock, and moves audio between the apps
// that opened the driver. See protocol.h for one cycle, step by step.
//
//   hovercraft_audio.exe [--device wasapi|asio|null] [--asio "<driver name>"]
//                    [--rate 48000] [--frames 128] [--capture] [--loopback]
//                    [--state <dir>] [--tray] [--autostart]
//
// It starts only from its icon (desktop or Start menu: the window starts it
// when none runs), or at sign-in when "Start with Windows" is on. Never from
// the driver. While it is not running, apps on Hovercraft Audio play straight to
// the device in device.txt (the driver does that). When it starts, those apps
// are asked to restart: they let go of the device and come through the router.
// When it quits or crashes, they are asked again and play straight once more.
// The device chosen last (in the window or the tray) is kept in
// <state>\device.txt and used at the next start unless --device is given.
// The sample rate and buffer chosen in the window's Settings ("config rate=
// frames=", 0: the device's own) are kept in device.txt too (owner,
// 2026-12-13); --rate is for the test clock only (--device null: dev builds,
// the tests; the release refuses it).
// --tray shows an icon by the clock (open the window, choose the device,
// start with Windows, quit). --autostart is how Windows starts it at sign-in:
// then it quits at once if "Start with Windows" was turned off.
#include <windows.h>
#include <avrt.h>
#include <dbt.h>
#include <mmsystem.h>
#include <objbase.h>
#include <shellapi.h>
#include <xmmintrin.h>

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdarg>
#include <cstdio>
#include <cstring>
#include <ctime>
#include <deque>
#include <filesystem>
#include <fstream>
#include <memory>
#include <mutex>
#include <sstream>
#include <string>
#include <thread>
#include <vector>

#include "../common/full_speed.h"
#include "../common/protocol.h"
#include "../common/rates.h"
#include "../common/routes.h"
#include "../common/state.h"
#include "app_capture.h"
#include "device.h"
#include "router_logic.h"
#include "update_logic.h"
#include "updater.h"
#include "version.h"

namespace ar {
namespace {

// ---------------------------------------------------------------------------
// Settings and log

struct Options {
    std::string device = "wasapi";  // wasapi, asio or null
    bool deviceGiven = false;       // --device on the command line beats device.txt
    DeviceConfig cfg;
    std::wstring stateDir;
    bool tray = false;
    bool autostart = false;
};

std::wstring ExeDir() {
    wchar_t path[MAX_PATH];
    GetModuleFileNameW(nullptr, path, MAX_PATH);
    std::wstring p = path;
    return p.substr(0, p.find_last_of(L"\\/"));
}

// The same folder the driver next to this exe uses (state.h), so both read
// the same device.txt: the driver plays straight to that device while no
// router runs.
std::wstring DefaultStateDir() { return StateDirFor(ExeDir()); }

std::mutex g_logMutex;
// Windows sound stands in for the chosen ASIO interface (it could not be opened).
std::atomic<bool> g_onFallback{false};
FILE* g_log = nullptr;

// The log: router.log on disk, and the last lines in memory for the window's
// Log tab ("log <after>" on the pipe). Problems are marked, so whoever uses
// Hovercraft Audio sees at once what went wrong and what to do about it.
enum LogLevel { kInfo = 0, kWarn = 1, kError = 2 };
struct LogLine {
    uint64_t seq;
    int level;
    std::string text;  // with its time
};
std::deque<LogLine> g_logLines;  // the last 500
uint64_t g_logSeq = 0;
// router.log is kept to about 1 MB, the one before as router.log.old: it grew
// without end, about 10 MB a day while a device could not be opened (1.0.0 bug
// round, 2026-12-13). (g_logMutex)
std::wstring g_logPath;
uint64_t g_logBytes = 0, g_logMoveAt = kLogMostBytes;
// router.log could not be opened or written (at the start, after it was moved
// to router.log.old, a full disk): tried again every 5 s, not at every line,
// and the file then says how many lines it did not get. Before, nothing more
// was written for the rest of the run, and nothing said so (audit of 1.2.0,
// RTR-7). (g_logMutex)
ULONGLONG g_logRetryAt = 0;
uint64_t g_logMissed = 0;

void LogV(int level, const char* fmt, va_list ap) {
    std::lock_guard<std::mutex> lock(g_logMutex);
    char msg[1024];
    std::vsnprintf(msg, sizeof msg, fmt, ap);
    SYSTEMTIME t;
    GetLocalTime(&t);
    // The window and the pipe get the time, the file the date too (router_logic.h).
    const LogText line = LogLineText(t, level, msg);
    std::fputs(line.shown.c_str(), stdout);
    std::fputc('\n', stdout);
    std::fflush(stdout);
    auto keep = [](int lvl, const std::string& shown) {
        g_logLines.push_back({++g_logSeq, lvl, shown});
        while (g_logLines.size() > 500) g_logLines.pop_front();
    };
    keep(level, line.shown);
    auto lost = [&](const char* why) {  // the file is given up for now; said once, in the window's Log
        if (g_log) std::fclose(g_log);
        g_log = nullptr;
        g_logRetryAt = GetTickCount64() + 5000;
        const std::string say = std::string("router.log ") + why + ": until it can be, new lines are only here, in the Log tab";
        keep(kWarn, LogLineText(t, kWarn, say.c_str()).shown);
    };
    if (!g_log && !g_logPath.empty() && GetTickCount64() >= g_logRetryAt) {
        g_log = _wfopen(g_logPath.c_str(), L"a");
        if (g_log) {
            const std::string say = "router.log could not be written for a while: " + std::to_string(g_logMissed) +
                                    " line" + (g_logMissed == 1 ? "" : "s") + " before this one did not get here";
            std::fputs((LogLineText(t, kWarn, say.c_str()).filed + "\n").c_str(), g_log);
            g_logBytes = FileBytes(g_logPath);
            g_logMissed = 0;
        } else {
            g_logRetryAt = GetTickCount64() + 5000;
        }
    }
    if (g_log) {
        const bool wrote = std::fputs(line.filed.c_str(), g_log) >= 0 && std::fputc('\n', g_log) != EOF && std::fflush(g_log) == 0;
        g_logBytes += line.filed.size() + 1;
        if (!wrote) {
            ++g_logMissed;
            lost("could not be written (disk full?)");
        } else if (g_logBytes > g_logMoveAt) {
            std::fclose(g_log);
            const bool moved = RotateLogIfBig(g_logPath);
            g_log = _wfopen(g_logPath.c_str(), L"a");
            g_logBytes = FileBytes(g_logPath);
            // Not moved (someone holds it): tried again a little later, not at every line.
            g_logMoveAt = moved ? kLogMostBytes : g_logBytes + 64 * 1024;
            if (!g_log) lost("could not be opened again after its older part went to router.log.old");
        }
    } else if (!g_logPath.empty()) {
        ++g_logMissed;
    }
}

void Log(const char* fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    LogV(kInfo, fmt, ap);
    va_end(ap);
}

void Warn(const char* fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    LogV(kWarn, fmt, ap);
    va_end(ap);
}

void Problem(const char* fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    LogV(kError, fmt, ap);
    va_end(ap);
}

// "log <after>": the kept lines after that number, one per line: "<seq> <level> <text>".
std::string LogSince(uint64_t after) {
    std::lock_guard<std::mutex> lock(g_logMutex);
    std::string t;
    for (const LogLine& l : g_logLines)
        if (l.seq > after) t += std::to_string(l.seq) + " " + std::to_string(l.level) + " " + l.text + "\n";
    return t.empty() ? "log none " + std::to_string(g_logSeq) + "\n" : t;
}

std::string Narrow(const std::wstring& w) { return WideToUtf8(w.c_str()); }

// ---------------------------------------------------------------------------
// The plan: routes resolved to the apps that are open now.

struct Op {
    bool fromDevice;
    uint8_t srcSlot, srcCh;  // (the sound box's number when fromSound)
    bool toDevice;
    uint8_t dstSlot, dstCh;
    float gain;
    bool fromSound = false;  // an app's own sound from Windows (g_sounds)
};

struct Plan {
    std::vector<Op> toApps;    // filled before the apps run
    std::vector<Op> toDevice;  // filled after
};

Header* g_hdr = nullptr;
ExtraSlots* g_extra = nullptr;  // places 9-16 (protocol.h)
// Place s of the 16 (the first 8 in the Header, as always).
ClientSlot& Slot(int s) { return s < kMainSlots ? g_hdr->slots[s] : g_extra->slots[s - kMainSlots]; }
DirectTable* g_direct = nullptr;  // who plays straight to the device (protocol.h)
HANDLE g_go[kMaxClients] = {};
HANDLE g_done[kMaxClients] = {};
std::atomic<Plan*> g_plan{nullptr};
std::atomic<bool> g_quit{false};
std::atomic<bool> g_restart{false};  // "quit restart": a new router comes right after (an update)
// Why it stops, for the log (the first reason given counts), and "stopping"
// said once. A run's last lines did not tell a Quit from the window turning it
// off, and Windows shutting down left none at all, like a crash (audit of
// 1.2.0, RTR-7 / DOC-5).
std::atomic<const char*> g_quitWhy{nullptr};
std::atomic<bool> g_stoppingSaid{false};

void QuitBecause(const char* why) {
    const char* none = nullptr;
    g_quitWhy.compare_exchange_strong(none, why);
    g_quit.store(true);
}

void SayStopping() {
    if (g_stoppingSaid.exchange(true)) return;
    const char* why = g_quitWhy.load();
    if (g_restart.load()) Log("stopping for a restart: the apps on it wait up to 15 s for the new router");
    else if (why) Log("stopping: %s", why);
    else Log("stopping");
}
std::atomic<bool> g_rebuild{true};
std::atomic<bool> g_reopen{false};
std::atomic<bool> g_deviceArrived{false};  // something was plugged in (the tray window hears it)

std::mutex g_routesMutex;
std::vector<Route> g_routes;
Options g_opt;
std::mutex g_cfgMutex;  // guards g_opt.cfg while the clock thread reopens

std::wstring RoutesFile() { return g_opt.stateDir + L"\\routes.txt"; }
std::wstring DeviceFile() { return g_opt.stateDir + L"\\device.txt"; }
std::wstring AutostartFile() { return g_opt.stateDir + L"\\autostart.txt"; }

// ---------------------------------------------------------------------------
// Apps' own sound from Windows (app_capture.h): boxes "sound:<program>" the
// user chose (sounds.txt), each with two outputs. They take none of the 16
// places of the apps on the driver.

constexpr int kMaxSounds = 8;
struct SoundBox {
    std::string exe;                  // chosen program ("chrome"); empty: a free place (g_soundsMutex)
    std::string state;                // for status: plays / app not running / why not (g_soundsMutex)
    uint32_t pid = 0;                 // (g_soundsMutex)
    std::unique_ptr<AppCapture> cap;  // the copy that runs, or none (mu)
    std::mutex mu;                    // cap, between the sound thread and the audio thread
    float buf[2][kMaxFrames] = {};    // this period (audio thread)
    bool has = false;                 // ...it has sound (audio thread)
    float peak[2] = {};               // meters
    ULONGLONG retryAt = 0;            // after a refusal, tried again from then (sound thread)
};
SoundBox g_sounds[kMaxSounds];
std::mutex g_soundsMutex;
std::wstring SoundsFile() { return g_opt.stateDir + L"\\sounds.txt"; }

// The box of that program, or -1 (g_soundsMutex held).
int SoundIndexLocked(const std::string& exe) {
    for (int k = 0; k < kMaxSounds; ++k)
        if (!g_sounds[k].exe.empty() && g_sounds[k].exe == exe) return k;
    return -1;
}

// What the clock thread found when it last opened the device (for status).
std::mutex g_devInfoMutex;

// The last app that asked for a rate it did not get and closed the driver
// (rates.h RateToTell, "asked" from the driver): said in the window for 10 minutes.
struct LastAsk {
    std::string app;
    uint32_t rate = 0;
    ULONGLONG at = 0;
};
std::mutex g_askMutex;
LastAsk g_lastAsk;
std::vector<ar::AskWait> g_askWaiting;  // asked, not said yet (rates.h AskAdd): g_askMutex
std::string g_deviceError;     // empty: opened as chosen
uint32_t g_devMinFrames = 0, g_devMaxFrames = 0;
std::vector<uint32_t> g_devRates;  // rates the device can be set to (empty: any)
std::vector<uint32_t> g_devSettable;  // rates the Settings page may offer for it
std::string g_devRateNote;            // why the rate chosen in Settings is not playing (empty: it is)
// Windows sound (1.2.2): the buffers Windows shares on the device (0: not known),
// whether Hovercraft Audio has it alone now, and why not when that was asked.
uint32_t g_devSharedMin = 0, g_devSharedMax = 0, g_devAloneMin = 0;
bool g_devAlone = false;
std::string g_devAloneNote;
std::atomic<bool> g_panel{false};  // open the device's own settings window
// For the window: the router's share of the computer's CPU, and how much of a
// period the slowest cycle of the last second took (waiting for the apps
// included): near 100 % a click is close.
std::atomic<int64_t> g_cycleMaxTicks{0}, g_periodTicks{0};
std::atomic<float> g_cpuPct{0.0f}, g_loadPct{0.0f};
std::atomic<uint64_t> g_openedAt{0};  // GetTickCount64 when the device last started
std::atomic<uint32_t> g_aloneLost{0}; // periods lost in the last 10 s while the device is held alone

std::wstring Wide(const std::string& s) {
    const int n = MultiByteToWideChar(CP_UTF8, 0, s.c_str(), -1, nullptr, 0);
    std::wstring w(static_cast<size_t>(n > 0 ? n - 1 : 0), L'\0');
    if (n > 1) MultiByteToWideChar(CP_UTF8, 0, s.c_str(), -1, w.data(), n);
    return w;
}

// device.txt: kind=asio / name=<ASIO driver> / capture=1, one per line (state.h).
// One writer at a time, and whole: written to a new file that then replaces it.
std::mutex g_deviceSaveMutex;
void SaveDevice() {
    std::lock_guard<std::mutex> saving(g_deviceSaveMutex);
    std::string text;
    {
        std::lock_guard<std::mutex> lock(g_cfgMutex);
        text = "kind=" + g_opt.device + "\nname=" + Narrow(g_opt.cfg.asioName) +
               "\ncapture=" + (g_opt.cfg.capture ? "1" : "0") + "\n";
        // The rate and buffer chosen in the window's Settings (0: the device's
        // own), kept for the next start (owner, 2026-12-13: the buffer chosen
        // was lost at every restart). The test clock keeps its own below.
        if (g_opt.device != "null")
            text += "rate=" + std::to_string(g_opt.cfg.chosenRate) +
                    "\nframes=" + std::to_string(g_opt.cfg.forceFrames ? g_opt.cfg.frames : 0) + "\n";
        // Windows sound for Hovercraft Audio alone (a buffer smaller than Windows
        // shares, chosen in Settings; 1.2.2). The line is there only then.
        if (g_opt.device == "wasapi" && g_opt.cfg.mode != "shared") text += "exclusive=1\n";
        // The test clock's own settings too, so an app playing straight to it
        // (no router running) gets the same clock (dev builds, the tests).
        if (g_opt.device == "null")
            text += "rate=" + std::to_string(g_opt.cfg.rate) + "\nframes=" + std::to_string(g_opt.cfg.frames) +
                    "\nloopback=" + (g_opt.cfg.loopback ? "1" : "0") +
                    "\nexclusive=" + (g_opt.cfg.exclusive ? "1" : "0") + "\n";
    }
    // (Checked, and on the disk before it takes the old file's place: audit of 1.2.0, RTR-8.)
    if (!WriteStateFile(DeviceFile(), text))
        Problem("cannot write device.txt (error %lu): the device, rate and buffer chosen now are kept only until "
                "Hovercraft Audio ends",
                GetLastError());
}

// A note in %TEMP%\HovercraftAudio-start.txt, for when the state folder itself
// cannot be written (once, right after a reboot, the router started from the
// sign-in entry read neither device.txt nor wrote its log).
void StartNote(const char* fmt, ...) {
    wchar_t tmp[MAX_PATH];
    if (!GetTempPathW(MAX_PATH, tmp)) return;
    FILE* f = _wfopen((std::wstring(tmp) + L"HovercraftAudio-start.txt").c_str(), L"a");
    if (!f) return;
    char msg[600];
    va_list ap;
    va_start(ap, fmt);
    std::vsnprintf(msg, sizeof msg, fmt, ap);
    va_end(ap);
    SYSTEMTIME t;
    GetLocalTime(&t);
    std::fprintf(f, "%04d-%02d-%02d %02d:%02d:%02d pid %lu: %s\n", t.wYear, t.wMonth, t.wDay, t.wHour, t.wMinute, t.wSecond,
                 GetCurrentProcessId(), msg);
    std::fclose(f);
}

// Right after sign-in a file may be held for a moment by something else
// (a scanner, the profile still loading): try for up to 3 s. (Apps opening the
// driver meanwhile play straight to the device: nobody waits for this.)
template <typename Open>
bool Retry(Open open) {
    for (int i = 0; i < 12; ++i) {
        if (open()) return true;
        Sleep(250);
    }
    return false;
}

// device.txt, read the same way the driver reads it (state.h). Right after
// sign-in it may be held for a moment by something else: tried for up to 3 s.
void LoadDevice() {
    DeviceChoice c;
    if (!ReadDeviceFile(g_opt.stateDir, c)) {
        const DWORD e = GetLastError();
        Problem("cannot read device.txt (error %lu): keeping the default device", e);
        StartNote("cannot read %s (error %lu)", Narrow(DeviceFile()).c_str(), e);
        return;
    }
    if (!c.found && c.capture < 0) return;  // none chosen yet
    {
        std::lock_guard<std::mutex> lock(g_cfgMutex);
        if (c.found) {
            g_opt.device = c.kind;
            g_opt.cfg.asioName = Wide(c.name);
        }
        if (c.capture >= 0) g_opt.cfg.capture = c.capture == 1;
        if (c.found && c.kind != "null") {
            // The rate and buffer chosen in Settings (0 or none: the device's own).
            g_opt.cfg.chosenRate = c.rate >= 8000 && c.rate <= 384000 ? c.rate : 0;
            if (c.frames >= 16) {
                g_opt.cfg.frames = c.frames;
                g_opt.cfg.forceFrames = true;
            }
            // ...and the device for Hovercraft Audio alone, with that buffer
            // (Windows sound only; it plays shared when Windows does not give it).
            if (ar::WasapiAlone(c)) g_opt.cfg.mode = "auto";
        }
        if (c.found && c.kind == "null") {
            // The test clock (dev builds only: the parser takes kind=null nowhere else).
            if (c.rate >= 8000 && c.rate <= 384000) g_opt.cfg.rate = c.rate;
            if (c.frames >= 16) g_opt.cfg.frames = c.frames;
            g_opt.cfg.loopback = c.loopback;
            g_opt.cfg.exclusive = c.exclusive;
        }
    }
    if (c.found)
        Log("device from device.txt: %s%s%s", c.kind.c_str(), c.name.empty() ? "" : " ", c.name.c_str());
    else
        Warn("device.txt names no device this build can use: keeping the default device");
}

// "Start with Windows" for this user. The sign-in entry is for every account
// on the PC; only an account that has said yes (autostart.txt = 1, written by
// the setup, the tray or the window) starts the router at sign-in. Otherwise
// it starts from its icon (or the window), never by itself.
bool AutostartOn() {
    const std::filesystem::path path(AutostartFile());
    if (GetFileAttributesW(path.c_str()) == INVALID_FILE_ATTRIBUTES &&
        (GetLastError() == ERROR_FILE_NOT_FOUND || GetLastError() == ERROR_PATH_NOT_FOUND))
        return false;
    std::ifstream f;
    if (!Retry([&] {
            f.clear();
            f.open(path, std::ios::binary);
            return f.is_open();
        }))
        return false;
    char c = '0';
    f.get(c);
    return c == '1';
}

// From the tray, or the window ("autostart on|off" on the pipe). False: not saved.
bool SetAutostart(bool on) {
    static std::mutex saving;
    std::lock_guard<std::mutex> lock(saving);
    std::ofstream f(std::filesystem::path(AutostartFile()), std::ios::binary | std::ios::trunc);
    f << (on ? "1\n" : "0\n");
    f.flush();
    if (!f) {
        Problem("cannot write autostart.txt: \"Start with Windows\" stays as it was");
        return false;
    }
    Log("Start with Windows: %s", on ? "on" : "off");
    return true;
}

// Choose the device under the router: "wasapi", "null", or "asio" with a driver name.
// where: who chose it, for the log: a choice left no line, so it read like the
// router leaving the interface by itself (audit of 1.2.0, DOC-4).
constexpr const char* kByPipe = "in the window or by a command";
constexpr const char* kByTray = "in the menu of the icon by the clock";
void ChooseDevice(const std::string& kind, const std::wstring& asioName, const char* where) {
    std::string wasKind;
    std::wstring wasAsio;
    {
        std::lock_guard<std::mutex> lock(g_cfgMutex);
        wasKind = g_opt.device;
        wasAsio = g_opt.cfg.asioName;
        g_opt.device = kind;
        g_opt.cfg.asioName = asioName;
        // A new device runs at its own buffer until someone asks otherwise
        // (and always at its own rate).
        g_opt.cfg.forceFrames = false;
        g_opt.cfg.mode = "shared";  // ...and shared with other programs (1.2.2)
    }
    Log("%s", DeviceChosenLine(where, kind, Narrow(asioName), wasKind, Narrow(wasAsio)).c_str());
    SaveDevice();
    g_reopen.store(true);
}

std::mutex g_saveMutex;  // several pipe threads may save at once

// routes.txt (or sounds.txt) is there but could not be read at the start: it
// is never written over until a read of it has worked. Before, it was taken for
// a missing one, the default cables came in, and the next change saved them
// over the user's own (1.0.0 bug round, 2026-12-13). While nothing was changed
// it is tried again every 10 s and read in once it can be; a change made
// meanwhile stays in memory only (said in the log), until the next start.
std::atomic<bool> g_routesUnread{false}, g_soundsUnread{false};
std::atomic<bool> g_routesTouched{false}, g_soundsTouched{false};  // changed since the start
std::atomic<bool> g_routesToldKept{false}, g_soundsToldKept{false};

void SaveRoutes() {
    if (g_routesUnread.load()) {
        if (!g_routesToldKept.exchange(true))
            Problem("routes.txt could not be read at the start, so the cables are not saved over it (it is kept as it was): "
                    "they last until Hovercraft Audio ends. Once routes.txt can be read, start Hovercraft Audio again.");
        return;
    }
    std::lock_guard<std::mutex> saving(g_saveMutex);
    std::string text;
    {
        std::lock_guard<std::mutex> lock(g_routesMutex);
        text = "# Hovercraft Audio routes: <source> -> <destination> [dB]\n" + RoutesText(g_routes);
    }
    // Written beside it and moved over it, as device.txt: a crash or power cut
    // while writing no longer leaves an empty routes.txt (every cable gone at
    // the next start: review, 2026-12-12). On the disk before the move, which
    // the power cut needs (router_logic.h WriteStateFile: audit of 1.2.0, RTR-8).
    if (!WriteStateFile(RoutesFile(), text))
        Problem("cannot write routes.txt (error %lu): the cables are kept until Hovercraft Audio ends", GetLastError());
}

// At the start; again (again = true) every 10 s while routes.txt could not be
// read and nothing was changed: then read in once it can be.
void LoadRoutes(bool again = false) {
    std::string text;
    const TextFile got = ReadTextFile(RoutesFile(), text, again ? 1 : 12);
    if (got == TextFile::Unreadable) {
        if (!again) {
            const DWORD e = GetLastError();
            Problem("cannot read routes.txt (error %lu): the default cables for now. The file is kept as it is (nothing "
                    "is saved over it) and read in once it can be.",
                    e);
            StartNote("cannot read %s (error %lu)", Narrow(RoutesFile()).c_str(), e);
            g_routesUnread.store(true);
            std::lock_guard<std::mutex> lock(g_routesMutex);
            g_routes = DefaultRoutes();
        }
        return;
    }
    std::vector<Route> routes;
    if (got == TextFile::Read) {
        std::vector<std::string> errors;
        routes = ParseRoutes(text, errors);
        for (auto& e : errors) Warn("routes.txt %s (that line is left out)", e.c_str());
    } else {
        routes = DefaultRoutes();
    }
    {
        std::lock_guard<std::mutex> lock(g_routesMutex);
        if (again && g_routesTouched.load()) return;  // changed meanwhile: those stay
        g_routes = routes;
        g_routesUnread.store(false);
    }
    if (got == TextFile::Missing) Log("no routes.txt: default routes");
    else Log(again ? "routes.txt can be read now: %zu routes loaded" : "loaded %zu routes", routes.size());
    if (again) g_rebuild.store(true);
}

Plan* BuildPlan() {
    auto* plan = new Plan;
    std::vector<Route> routes;
    {
        std::lock_guard<std::mutex> lock(g_routesMutex);
        routes = g_routes;
    }
    std::string apps[kMaxClients];
    bool open[kMaxClients] = {};
    for (int s = 0; s < kMaxClients; ++s) {
        open[s] = Slot(s).state.load() != kSlotFree;
        if (open[s]) apps[s] = WideToUtf8(Slot(s).app);
    }
    const uint32_t devIn = g_hdr->deviceIn.load(), devOut = g_hdr->deviceOut.load();
    std::vector<std::pair<int, int>> pairs;
    std::string soundNames[kMaxSounds];
    {
        std::lock_guard<std::mutex> lock(g_soundsMutex);
        for (int k = 0; k < kMaxSounds; ++k) soundNames[k] = g_sounds[k].exe;
    }
    for (const Route& r : routes) {
        RoutePairs(r, pairs);
        const float gain = std::pow(10.0f, r.gainDb / 20.0f);
        if (r.src.sound) {
            // An app's own sound: its box, if it was chosen.
            int k = -1;
            for (int i = 0; i < kMaxSounds && k < 0; ++i)
                if (!soundNames[i].empty() && soundNames[i] == r.src.app) k = i;
            if (k < 0) continue;
            std::vector<int> dsts;
            if (r.dst.device) dsts.push_back(-1);
            for (int s = 0; s < kMaxClients; ++s)
                if (open[s] && !r.dst.device && MatchApp(r.dst.app, apps[s])) dsts.push_back(s);
            for (int ds : dsts) {
                for (auto [sc, dc] : pairs) {
                    if (sc >= 2 || (ds < 0 && static_cast<uint32_t>(dc) >= devOut)) continue;
                    Op op{false, static_cast<uint8_t>(k), static_cast<uint8_t>(sc), ds < 0,
                          static_cast<uint8_t>(ds < 0 ? 0 : ds), static_cast<uint8_t>(dc), gain};
                    op.fromSound = true;
                    (ds < 0 ? plan->toDevice : plan->toApps).push_back(op);
                }
            }
            continue;
        }
        const bool wild = r.src.app.find('*') != std::string::npos || r.dst.app.find('*') != std::string::npos;
        std::vector<int> srcSlots, dstSlots;
        if (r.src.device) srcSlots.push_back(-1);
        if (r.dst.device) dstSlots.push_back(-1);
        for (int s = 0; s < kMaxClients; ++s) {
            if (!open[s]) continue;
            if (!r.src.device && MatchApp(r.src.app, apps[s])) srcSlots.push_back(s);
            if (!r.dst.device && MatchApp(r.dst.app, apps[s])) dstSlots.push_back(s);
        }
        for (int ss : srcSlots) {
            for (int ds : dstSlots) {
                if (ss >= 0 && ss == ds && wild) continue;  // "*" never feeds an app to itself
                for (auto [sc, dc] : pairs) {
                    if (ss < 0 && static_cast<uint32_t>(sc) >= devIn) continue;
                    if (ds < 0 && static_cast<uint32_t>(dc) >= devOut) continue;
                    Op op{ss < 0, static_cast<uint8_t>(ss < 0 ? 0 : ss), static_cast<uint8_t>(sc),
                          ds < 0, static_cast<uint8_t>(ds < 0 ? 0 : ds), static_cast<uint8_t>(dc), gain};
                    (ds < 0 ? plan->toDevice : plan->toApps).push_back(op);
                }
            }
        }
    }
    return plan;
}

// ---------------------------------------------------------------------------
// The clock thread: one cycle per device period.

struct Retired {
    Plan* plan;
    uint64_t cycle;
};

std::atomic<size_t> g_planToApps{0}, g_planToDevice{0};  // for Status, which must not touch a plan

void InstallPlan(std::vector<Retired>& retired) {
    Plan* fresh = BuildPlan();
    g_planToApps.store(fresh->toApps.size());
    g_planToDevice.store(fresh->toDevice.size());
    Plan* old = g_plan.exchange(fresh);
    if (old) retired.push_back({old, g_hdr->cycle.load() + 2});
}

void FreeRetired(std::vector<Retired>& retired, bool all) {
    const uint64_t now = g_hdr->cycle.load();
    for (size_t i = 0; i < retired.size();) {
        if (all || now >= retired[i].cycle) {
            delete retired[i].plan;
            retired.erase(retired.begin() + static_cast<ptrdiff_t>(i));
        } else {
            ++i;
        }
    }
}

float PeakOf(const float* x, uint32_t n) {
    float m = 0.0f;
    for (uint32_t i = 0; i < n; ++i) {
        const float a = std::fabs(SafeSample(x[i]));  // (an inf pinned the meter for good: review, 2026-12-12)
        if (a > m) m = a;
    }
    return m;
}

// A meter falls back slowly. Below 1e-6 (-120 dB) it is 0: otherwise it would
// sink into denormal numbers and stay there, slow to work with.
void Meter(float& slot, float value) {
    const float v = value > slot * 0.85f ? value : slot * 0.85f;
    slot = v < 1e-6f ? 0.0f : v;
}

// Denormal numbers (tiny values near 0) as 0, in and out (FTZ and DAZ): a
// decaying sound would otherwise make every sum on it very slow.
void NoDenormals() {
    const unsigned csr = _mm_getcsr();
    if ((csr & 0x8040u) != 0x8040u) _mm_setcsr(csr | 0x8040u);
}

// One cycle of the router: what the device brought in goes to the apps, the
// apps run, what they play goes out to the device. Runs on the clock thread
// (Windows sound, the test clock), or right inside an ASIO driver's own audio
// thread, which spares two thread switches a period (small buffers).
struct Cycler {
    Device* dev = nullptr;
    uint32_t frames = 0, devIn = 0, devOut = 0;
    HANDLE deadline = nullptr;
    LONGLONG budget100ns = 0;
    int64_t budgetTicks = 0;  // the same in QueryPerformanceCounter ticks
    bool spin = false;        // wait for the apps awake (enough processors)
    int64_t lateTicks = 0, lastWake = 0;
    uint64_t c = 0, samplePos = 0, glitchBase = 0;

    void Run(float* const* inPtr, float* const* outPtr) {
        LARGE_INTEGER now;
        QueryPerformanceCounter(&now);
        struct Timed {  // the cycle's length, for the load in the window
            int64_t from;
            ~Timed() {
                LARGE_INTEGER end;
                QueryPerformanceCounter(&end);
                const int64_t d = end.QuadPart - from;
                int64_t m = g_cycleMaxTicks.load(std::memory_order_relaxed);
                while (d > m && !g_cycleMaxTicks.compare_exchange_weak(m, d, std::memory_order_relaxed)) {
                }
            }
        } timed{now.QuadPart};
        // An ASIO driver runs this on its own audio thread, which the clock
        // thread's setting does not reach (one quick read once it is set).
        NoDenormals();
        if (dev->CountsGlitches()) g_hdr->deviceGlitches.store(glitchBase + dev->Glitches());
        else if (lastWake && now.QuadPart - lastWake > lateTicks) g_hdr->deviceGlitches.fetch_add(1);
        lastWake = now.QuadPart;

        for (uint32_t ch = 0; ch < devIn && ch < kDeviceMaxChannels; ++ch)
            Meter(g_hdr->peakDevIn[ch], PeakOf(inPtr[ch], frames));
        // Apps' own sound from Windows: this period of each box that plays.
        for (int k = 0; k < kMaxSounds; ++k) {
            SoundBox& sb = g_sounds[k];
            sb.has = false;
            // (A moment's wait, not a lost period, when the sound thread holds it: 1.0.0 bug round, 2026-12-13.)
            std::unique_lock<std::mutex> lock(sb.mu, std::defer_lock);
            if (LockBriefly(lock) && sb.cap && sb.cap->Period() == frames) sb.has = sb.cap->Pull(sb.buf[0], sb.buf[1]);
            for (int c = 0; c < 2; ++c) Meter(sb.peak[c], sb.has ? PeakOf(sb.buf[c], frames) : 0.0f);
        }

        const uint32_t b = static_cast<uint32_t>(c & 1);
        Plan* plan = g_plan.load();

        bool running[kMaxClients];
        for (int s = 0; s < kMaxClients; ++s) {
            ClientSlot& sl = Slot(s);
            running[s] = sl.state.load(std::memory_order_acquire) == kSlotRunning;
            if (!running[s]) continue;
            const uint32_t mask = sl.activeIn.load();
            for (int ch = 0; ch < kClientChannels; ++ch)
                if (mask & (1u << ch)) std::memset(sl.in[b][ch], 0, frames * sizeof(float));
        }
        // 1. Into the apps: the device's inputs, and what the apps played last cycle.
        if (plan) {
            for (const Op& op : plan->toApps) {
                if (!running[op.dstSlot]) continue;
                const float* src;
                if (op.fromSound) {
                    if (!g_sounds[op.srcSlot].has) continue;
                    src = g_sounds[op.srcSlot].buf[op.srcCh];
                } else if (op.fromDevice) {
                    if (op.srcCh >= devIn) continue;  // a plan from before a device change
                    src = inPtr[op.srcCh];
                } else {
                    ClientSlot& from = Slot(op.srcSlot);
                    if (!running[op.srcSlot] || from.doneCycle.load(std::memory_order_acquire) + 1 != c ||
                        !(from.activeOut.load() & (1u << op.srcCh)))
                        continue;
                    src = from.out[b ^ 1][op.srcCh];
                }
                // SafeSample: a NaN or infinity from one app (or driver) never reaches another.
                float* dst = Slot(op.dstSlot).in[b][op.dstCh];
                for (uint32_t i = 0; i < frames; ++i) dst[i] += SafeSample(src[i]) * op.gain;
            }
        }
        // 2. Go: every running app processes this cycle.
        g_hdr->samplePos.store(samplePos);
        g_hdr->cycleQpc.store(now.QuadPart);
        g_hdr->cycle.store(c, std::memory_order_release);
        HANDLE wait[kMaxClients];
        int waitSlot[kMaxClients];
        int nWait = 0;
        for (int s = 0; s < kMaxClients; ++s) {
            if (!running[s]) continue;
            Slot(s).goCycle.store(c, std::memory_order_release);
            SetEvent(g_go[s]);
            wait[nWait] = g_done[s];
            waitSlot[nWait] = s;
            ++nWait;
        }
        // 3. Wait for them, until the deadline. Awake, where there are processors
        // enough: on a nearly idle laptop the processor fell asleep while the apps
        // worked, and waking cost Live its period, a click every few seconds; with
        // one core kept busy there was none (laptop test of 1.2.0, 2026-12-22).
        // The router looks at their "done" meanwhile and gives way to anything
        // else ready to run on its processor.
        if (nWait && spin) {
            LARGE_INTEGER t;
            QueryPerformanceCounter(&t);
            const int64_t end = t.QuadPart + budgetTicks;
            while (nWait) {
                for (int i = 0; i < nWait;) {
                    if (Slot(waitSlot[i]).doneCycle.load(std::memory_order_acquire) == c) {
                        wait[i] = wait[nWait - 1];
                        waitSlot[i] = waitSlot[nWait - 1];
                        --nWait;
                    } else {
                        ++i;
                    }
                }
                if (!nWait) break;
                QueryPerformanceCounter(&t);
                if (t.QuadPart >= end) break;
                if (!SwitchToThread())
                    for (int k = 0; k < 32; ++k) _mm_pause();
            }
            if (nWait && GetTickCount64() - g_openedAt.load(std::memory_order_relaxed) > 3000)
                for (int i = 0; i < nWait; ++i) Slot(waitSlot[i]).lateCount.fetch_add(1);
            nWait = 0;
        }
        if (nWait) {
            LARGE_INTEGER due;
            due.QuadPart = budget100ns;
            SetWaitableTimer(deadline, &due, 0, nullptr, nullptr, FALSE);
            while (nWait) {
                HANDLE hs[kMaxClients + 1];
                std::memcpy(hs, wait, sizeof(HANDLE) * nWait);
                hs[nWait] = deadline;
                const DWORD r = WaitForMultipleObjects(nWait + 1, hs, FALSE, 1000);
                if (r >= WAIT_OBJECT_0 && r < WAIT_OBJECT_0 + static_cast<DWORD>(nWait)) {
                    const int i = static_cast<int>(r - WAIT_OBJECT_0);
                    if (Slot(waitSlot[i]).doneCycle.load(std::memory_order_acquire) == c) {
                        wait[i] = wait[nWait - 1];
                        waitSlot[i] = waitSlot[nWait - 1];
                        --nWait;
                    }
                    continue;  // a stale signal from a late cycle: keep waiting
                }
                break;  // deadline (or error)
            }
            // Counted only once the device has run 3 s since it (re)opened, as the
            // log counts them: right after a new buffer or rate every app is
            // restarting or catching up (a test saw 6 "late" cycles there under
            // load, 2026-12-12).
            if (nWait && GetTickCount64() - g_openedAt.load(std::memory_order_relaxed) > 3000)
                for (int i = 0; i < nWait; ++i) Slot(waitSlot[i]).lateCount.fetch_add(1);
            CancelWaitableTimer(deadline);
        }
        // 4. Out to the device.
        for (uint32_t ch = 0; ch < devOut; ++ch) std::memset(outPtr[ch], 0, frames * sizeof(float));
        if (plan) {
            for (const Op& op : plan->toDevice) {
                if (op.dstCh >= devOut) continue;  // a plan from before a device change
                const float* src;
                if (op.fromSound) {
                    if (!g_sounds[op.srcSlot].has) continue;
                    src = g_sounds[op.srcSlot].buf[op.srcCh];
                } else if (op.fromDevice) {
                    if (op.srcCh >= devIn) continue;
                    src = inPtr[op.srcCh];
                } else {
                    ClientSlot& from = Slot(op.srcSlot);
                    if (!running[op.srcSlot] || from.doneCycle.load(std::memory_order_acquire) != c ||
                        !(from.activeOut.load() & (1u << op.srcCh)))
                        continue;
                    src = from.out[b][op.srcCh];
                }
                float* dst = outPtr[op.dstCh];
                for (uint32_t i = 0; i < frames; ++i) dst[i] += SafeSample(src[i]) * op.gain;
            }
        }
        // The sums too: several loud apps (or a big gain) held to what a device can take.
        for (uint32_t ch = 0; ch < devOut; ++ch) MakeSafe(outPtr[ch], frames);
        for (int s = 0; s < kMaxClients; ++s) {
            if (!running[s]) continue;
            ClientSlot& sl = Slot(s);
            const bool done = sl.doneCycle.load() == c;
            const uint32_t mo = sl.activeOut.load(), mi = sl.activeIn.load();
            for (int ch = 0; ch < kClientChannels; ++ch) {
                Meter(sl.peakOut[ch], done && (mo & (1u << ch)) ? PeakOf(sl.out[b][ch], frames) : 0.0f);
                Meter(sl.peakIn[ch], (mi & (1u << ch)) ? PeakOf(sl.in[b][ch], frames) : 0.0f);
            }
        }
        for (uint32_t ch = 0; ch < devOut && ch < kDeviceMaxChannels; ++ch)
            Meter(g_hdr->peakDevOut[ch], PeakOf(outPtr[ch], frames));
        ++c;
        samplePos += frames;
    }
};

// Why RunDevice ended.
enum class RunEnd { Quit, Reopen, DeviceAsked, StartFailed, NeverPlayed, Failed };

// What the clock thread may have to say again and again (a device that cannot
// be opened is tried every 2 s): said the first time, then at most every 5
// minutes while it stays the same; forgotten once a device has played a while.
// router.log grew about 10 MB a day (1.0.0 bug round, 2026-12-13). Clock thread only.
RepeatGate g_clockGate;

void ClockSay(int level, const char* fmt, ...) {
    char msg[1024];
    va_list ap;
    va_start(ap, fmt);
    std::vsnprintf(msg, sizeof msg, fmt, ap);
    va_end(ap);
    if (!g_clockGate.Say(msg, GetTickCount64())) return;
    const unsigned long long skipped = g_clockGate.Skipped();
    char line[1100];
    if (skipped) std::snprintf(line, sizeof line, "%s (again: %llu time%s since this was said last)", msg, skipped, skipped == 1 ? "" : "s");
    else std::snprintf(line, sizeof line, "%s", msg);
    if (level == kError) Problem("%s", line);
    else if (level == kWarn) Warn("%s", line);
    else Log("%s", line);
}

// "the device asks to be opened again (why)".
void SayReopen(const Device& dev, const char* otherwise) {
    const std::string why = dev.ReopenReason();
    Log("the device asks to be opened again (%s)", why.empty() ? otherwise : why.c_str());
}

// Runs the device until it fails, the config changes, or we quit.
RunEnd RunDevice(Device& dev, EarlyAsks& early) {
    Cycler cy;
    cy.dev = &dev;
    cy.frames = dev.Frames();
    cy.devIn = dev.InChannels();
    cy.devOut = dev.OutChannels();
    std::vector<std::vector<float>> inBuf(cy.devIn, std::vector<float>(cy.frames)),
        outBuf(cy.devOut, std::vector<float>(cy.frames));
    std::vector<float*> inPtr(cy.devIn), outPtr(cy.devOut);
    for (uint32_t ch = 0; ch < cy.devIn; ++ch) inPtr[ch] = inBuf[ch].data();
    for (uint32_t ch = 0; ch < cy.devOut; ++ch) outPtr[ch] = outBuf[ch].data();

    cy.deadline = CreateWaitableTimerExW(nullptr, nullptr, 0x00000002 /* high resolution */, TIMER_ALL_ACCESS);
    LARGE_INTEGER qf;
    QueryPerformanceFrequency(&qf);
    const double periodSec = static_cast<double>(cy.frames) / dev.Rate();
    // The apps get 90 % of a period, the router the rest (its own work is well
    // under 1 ms). It was 80 %: Live clicked when a cycle took a little longer
    // (laptop test of 1.2.0, 2026-12-22; native ASIO gives an app nearly all).
    cy.budget100ns = -static_cast<LONGLONG>(periodSec * 0.90 * 1e7);
    cy.budgetTicks = static_cast<int64_t>(periodSec * 0.90 * qf.QuadPart);
    {
        SYSTEM_INFO si;
        GetSystemInfo(&si);
        cy.spin = si.dwNumberOfProcessors >= 4;
    }
    cy.lateTicks = static_cast<int64_t>(periodSec * 1.5 * qf.QuadPart);
    g_periodTicks.store(static_cast<int64_t>(periodSec * qf.QuadPart));
    cy.c = g_hdr->cycle.load();
    cy.samplePos = g_hdr->samplePos.load();
    cy.glitchBase = g_hdr->deviceGlitches.load();
    std::vector<Retired> retired;

    // An ASIO driver calls back on its own audio thread: the cycle runs right there.
    const bool own = dev.RunsCycles();
    if (own) dev.SetCycle([&cy](float* const* in, float* const* out) { cy.Run(in, out); });

    // The plan for THIS device before any cycle runs: one made for the device
    // before could name channels this one does not have (found in review).
    g_rebuild.store(false);
    InstallPlan(retired);

    std::string err;
    if (!dev.Start(err)) {
        ClockSay(kError, "the device would not start: %s", err.c_str());
        if (own) dev.SetCycle(nullptr);
        CloseHandle(cy.deadline);
        return RunEnd::StartFailed;
    }
    g_hdr->streaming.store(1);
    g_openedAt.store(GetTickCount64());
    Log("streaming: %s", dev.Describe().c_str());

    const uint64_t firstCycle = g_hdr->cycle.load();
    uint64_t seen = firstCycle;
    ULONGLONG lastMove = GetTickCount64();
    RunEnd end = RunEnd::Quit;
    while (!g_quit.load() && !g_reopen.load()) {
        if (g_rebuild.exchange(false)) InstallPlan(retired);
        FreeRetired(retired, false);
        if (g_panel.exchange(false)) {
            // (Not "no settings window" while Windows sound stands in for the
            // interface: review, 2026-12-12.)
            if (g_onFallback.load())
                Warn("the chosen interface is not open now (Windows sound stands in): its settings window opens once it is");
            else if (!dev.OpenPanel())
                Warn("the device has no settings window of its own");
        }

        if (own) {
            // The cycles run in the driver; here only the housekeeping above,
            // the driver's window messages, and a check that it still calls.
            if (!dev.Idle(20)) {
                if (dev.NeedsReopen()) {
                    // A driver that asks right after every start (twice in a row
                    // now): this request is ignored and it plays on, instead of
                    // open, start, close again and again (1.0.0 bug round, 2026-12-13).
                    if (early.TooMany(GetTickCount64() - g_openedAt.load())) {
                        if (early.Tell())
                            Log("the device asked to be opened again right after starting, %d times in a row: not "
                                "this time, it plays on",
                                early.InARow() + 1);
                        early.Ignored();
                        dev.ClearReopen();
                        continue;
                    }
                    SayReopen(dev, "its rate, buffer or latency changed");
                    end = RunEnd::DeviceAsked;
                } else {
                    ClockSay(kError, "the device stopped");
                    end = RunEnd::Failed;
                }
                break;
            }
            const uint64_t now = g_hdr->cycle.load();
            if (now != seen) {
                seen = now;
                lastMove = GetTickCount64();
            } else if (GetTickCount64() - lastMove > 2000) {
                if (now == firstCycle) {
                    ClockSay(kError, "the device started but never called for sound (no clock? another program holding it?)");
                    end = RunEnd::NeverPlayed;
                } else {
                    ClockSay(kError, "the device stopped calling for 2 s (unplugged, or its driver hangs): opening it again");
                    end = RunEnd::Failed;
                }
                break;
            }
            continue;
        }
        // A device that went away, a microphone that stopped, or a new default
        // device in Windows is a routine reopen, said as such (not a problem in
        // red: 1.0.0 bug round, 2026-12-13).
        if (!dev.WaitPeriod(2000)) {
            if (dev.NeedsReopen()) {
                SayReopen(dev, "its rate or buffer changed");
                end = RunEnd::DeviceAsked;
            } else {
                ClockSay(kError, "the device stopped answering for 2 s (unplugged, or taken by another program): opening it again");
                end = g_hdr->cycle.load() == firstCycle ? RunEnd::NeverPlayed : RunEnd::Failed;
            }
            break;
        }
        dev.ReadInput(inPtr.data());
        cy.Run(inPtr.data(), outPtr.data());
        if (!dev.WriteOutput(outPtr.data())) {
            if (dev.NeedsReopen()) {
                SayReopen(dev, "it went away");
                end = RunEnd::DeviceAsked;
            } else {
                ClockSay(kError, "the device refused the output: opening it again");
                end = RunEnd::Failed;
            }
            break;
        }
    }
    if (end == RunEnd::Quit && g_reopen.load() && !g_quit.load()) end = RunEnd::Reopen;
    g_hdr->streaming.store(0);
    dev.Stop();  // after this no more cycles run in the driver
    if (own) dev.SetCycle(nullptr);
    g_hdr->cycle.store(cy.c);
    g_hdr->samplePos.store(cy.samplePos);
    FreeRetired(retired, true);
    CloseHandle(cy.deadline);
    return end;
}
// Only one ASIO driver is loaded at a time in this process: the clock thread
// holds this while it opens or closes one, the probe while it tries one.
std::mutex g_asioMutex;
// True only while Windows sound plays because the chosen ASIO device failed.

// While the chosen ASIO device could not open or play (not ready at sign-in,
// unplugged, no clock) and Windows sound plays instead, look now and then
// whether it can be opened now; if so, switch back to it (the apps restart
// once). A look first only loads the driver and calls its init; only when that
// works is it opened fully (never started: no sound). The full open sets the
// rate chosen in Settings, if one is chosen. Each look that fails (or switch back that does not play) makes the
// next come later: 10 s, 30 s, 2 min, then every 5 min. Something plugged in
// starts that over, with a look about a second later.
std::string AsioHolder();

void ProbeThread() {
    CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
    static const int kWaitTenths[] = {100, 300, 1200, 3000};
    int failures = 0;
    while (!g_quit.load()) {
        // The wait counts from when Windows sound took over (the first look
        // came 2 s after the fallback in a test, 2026-12-10).
        int wait = kWaitTenths[std::min(failures, 3)];
        for (int i = 0; i < wait && !g_quit.load(); ++i) {
            Sleep(100);
            if (g_deviceArrived.exchange(false)) {
                failures = 0;
                if (wait - i > 10) wait = i + 10;  // give a new interface a second to get ready
            }
            if (!g_onFallback.load()) {
                i = -1;
                wait = kWaitTenths[std::min(failures, 3)];
            }
        }
        if (g_quit.load()) continue;
        std::string kind;
        std::wstring name;
        DeviceConfig cfg;
        {
            std::lock_guard<std::mutex> lock(g_cfgMutex);
            kind = g_opt.device;
            name = g_opt.cfg.asioName;
            cfg = g_opt.cfg;
        }
        if (kind != "asio") continue;
        bool canOpen = false;
        {
            std::lock_guard<std::mutex> lock(g_asioMutex);
            if (!g_onFallback.load() || g_reopen.load()) continue;  // things moved on meanwhile
            // An app plays straight to the interface: do not even look (a look
            // loads its driver next to that app's stream). Try again later.
            if (!AsioHolder().empty()) continue;
            std::string err;
            canOpen = ProbeAsioDriver(name, err);  // its init only
            if (canOpen) {
                auto probe = MakeAsioDevice();
                canOpen = probe->Open(cfg, err);  // opened and closed again, never started: no sound
            }
        }
        if (!canOpen) {
            ++failures;
            continue;
        }
        {
            std::lock_guard<std::mutex> lock(g_cfgMutex);
            if (g_opt.device != "asio" || g_opt.cfg.asioName != name) continue;  // another device was chosen
        }
        Log("'%s' can be opened now: switching back to it", Narrow(name).c_str());
        g_reopen.store(true);
        // See whether it then plays; if not, look again later than before.
        for (int i = 0; i < 80 && !g_quit.load(); ++i) Sleep(100);
        if (g_onFallback.load()) ++failures;
        else failures = 0;
    }
    CoUninitialize();
}
std::unique_ptr<Device> MakeDevice(const std::string& kind) {
    if (kind == "null") {
        // The silent test clock: dev builds only (state.h DeviceKindUsable). The
        // pipe and the command line refuse it in the release; should it be
        // asked for here all the same, Windows sound plays, never silence
        // (audit of 1.2.0, RTR-6). (Clock thread: said once, not every 2 s.)
        if (DeviceKindUsable(kind)) return MakeNullDevice();
        ClockSay(kWarn, "the silent test clock is not part of this build: playing on Windows sound");
    }
    if (kind == "asio") return MakeAsioDevice();
    return MakeWasapiDevice();
}

// Whether process `pid` has surely ended. Unsure (no right to look at it: it
// runs as another user, or with more rights) counts as still running.
bool ProcessEnded(uint32_t pid) {
    HANDLE h = OpenProcess(SYNCHRONIZE, FALSE, pid);
    if (h) {
        const bool ended = WaitForSingleObject(h, 0) == WAIT_OBJECT_0;
        CloseHandle(h);
        return ended;
    }
    if (GetLastError() == ERROR_INVALID_PARAMETER) return true;  // no such process
    // No right to wait on it: its exit code may still say.
    h = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid);
    if (!h) return GetLastError() == ERROR_INVALID_PARAMETER;
    DWORD code = STILL_ACTIVE;
    const bool ended = GetExitCodeProcess(h, &code) && code != STILL_ACTIVE;
    CloseHandle(h);
    return ended;
}

// An app's name in the "straight to the device" table (written by its driver).
std::string HolderName(const DirectHolder& h) {
    wchar_t name[kAppNameLen + 1];
    std::memcpy(name, h.app, sizeof h.app);
    name[kAppNameLen] = 0;
    return WideToUtf8(name);
}

// The name of an app (still running) that plays straight to the chosen ASIO
// interface; empty: none.
std::string AsioHolder() {
    for (int i = 0; i < kMaxHolders; ++i) {
        DirectHolder& h = g_direct->holders[i];
        const uint32_t pid = h.pid.load();
        if (!pid || h.asio.load() != 1 || !h.holding.load() || ProcessEnded(pid) || HolderPidReused(h, pid)) continue;
        const std::string app = HolderName(h);
        return app.empty() ? "an app (pid " + std::to_string(pid) + ")" : app;
    }
    return {};
}

// Before the router opens the device: apps that play straight to it (no
// router ran when they started) are asked by their driver to restart and come
// through the router. Wait until each has let go of the device (or has ended),
// at most 8 s.
void WaitForDirectApps() {
    std::vector<uint32_t> told;
    const ULONGLONG until = GetTickCount64() + 8000;
    for (;;) {
        std::vector<std::string> still;
        for (int i = 0; i < kMaxHolders; ++i) {
            DirectHolder& h = g_direct->holders[i];
            uint32_t pid = h.pid.load();
            if (!pid) continue;
            if (ProcessEnded(pid) || HolderPidReused(h, pid)) {
                // Closed or crashed while it held its place (its pid may belong to
                // another program by now): free it.
                h.holding.store(0);
                h.asio.store(0);
                h.pid.compare_exchange_strong(pid, 0);
                continue;
            }
            std::string app = HolderName(h);
            if (app.empty()) app = "an app (pid " + std::to_string(pid) + ")";
            if (std::find(told.begin(), told.end(), pid) == told.end()) {
                told.push_back(pid);
                Log("waiting for %s to let go of the device (it plays straight to it)", app.c_str());
            }
            still.push_back(app);
        }
        if (still.empty()) {
            if (!told.empty()) Log("every app let go of the device");
            return;
        }
        if (g_quit.load()) return;
        if (GetTickCount64() >= until) {
            for (const std::string& app : still) Warn("%s did not let go of the device in 8 s: opening it anyway", app.c_str());
            return;
        }
        Sleep(50);
    }
}

void ClockThread() {
    // A single-threaded apartment: ASIO drivers are apartment-threaded COM
    // objects and must be loaded and called from one such thread. (WASAPI works
    // in it as well.)
    CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
    DWORD taskIndex = 0;
    HANDLE mm = AvSetMmThreadCharacteristicsW(L"Pro Audio", &taskIndex);
    if (mm) AvSetMmThreadPriority(mm, AVRT_PRIORITY_CRITICAL);
    else SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_TIME_CRITICAL);
    ar::FullSpeedThread();
    _mm_setcsr(_mm_getcsr() | 0x8040);  // denormals as 0 (FTZ, DAZ): see NoDenormals

    // Apps that restart to come through the router are told the device's rate
    // and buffer at once, as an app playing straight to it last saw them; the
    // real ones follow when the device is open (a change then restarts them once).
    if (g_hdr->sampleRate.load() == 0 || g_hdr->bufferFrames.load() == 0) {
        const uint32_t rate = g_direct->lastRate.load(), frames = g_direct->lastFrames.load();
        if (rate && frames && frames <= static_cast<uint32_t>(kMaxFrames)) {
            g_hdr->sampleRate.store(rate);
            g_hdr->bufferFrames.store(frames);
        }
    }
    WaitForDirectApps();

    bool skipAsio = false;  // the ASIO device opened but did not play last time: Windows sound now
    std::string skipWhy;
    EarlyAsks early;         // reopen requests right after each start (RunDevice)
    std::string lastChoice;  // ...counted for one chosen device
    while (!g_quit.load()) {
        g_reopen.store(false);
        g_onFallback.store(false);
        DeviceConfig cfg;
        std::string kind;
        {
            std::lock_guard<std::mutex> lock(g_cfgMutex);
            cfg = g_opt.cfg;
            kind = g_opt.device;
        }
        const std::string choice = kind + "|" + Narrow(cfg.asioName);
        if (choice != lastChoice) {
            early.Reset();
            lastChoice = choice;
        }
        std::unique_ptr<Device> dev;
        std::string err;
        bool opened = false, usingFallback = false;
        const std::string holder = kind == "asio" ? AsioHolder() : std::string();
        if (kind == "asio" && skipAsio) {
            err = skipWhy;
            skipAsio = false;
        } else if (!holder.empty()) {
            // An app still plays straight to the interface (it did not let go when
            // asked): never open it under that app (a single-client driver could
            // drop or disturb its stream). Windows sound until it lets go.
            err = holder + " still plays straight to it";
        } else {
            std::unique_lock<std::mutex> asioLock(g_asioMutex, std::defer_lock);
            if (kind == "asio") asioLock.lock();
            dev = MakeDevice(kind);
            opened = dev->Open(cfg, err);
            if (!opened) dev.reset();  // close a half-opened driver while still holding the lock
        }
        if (!opened && kind == "asio") {
            // The interface is unplugged, busy or without a clock: play on Windows'
            // sound meanwhile, so the apps keep running. The probe brings it back.
            // A passing warning, not a problem (owner, 2026-12-11): it stays chosen.
            // (Once, not every 2 s while Windows sound cannot be opened either.)
            ClockSay(kWarn, "%s is not available (%s): playing on Windows sound until it is", Narrow(cfg.asioName).c_str(),
                     err.c_str());
            {
                std::lock_guard<std::mutex> lock(g_devInfoMutex);
                g_deviceError = err;
            }
            // Windows' shared mode here: it works on every device. (Exclusive mode
            // on an interface whose own driver is set up for ASIO lost half its
            // periods in a test, 2026-12-10.) Lower latency comes back with the device.
            DeviceConfig shared = cfg;
            shared.mode = "shared";
            dev = MakeDevice("wasapi");
            std::string err2;
            opened = dev->Open(shared, err2);
            if (!opened) err = err2;
            usingFallback = opened;
        } else if (opened) {
            std::lock_guard<std::mutex> lock(g_devInfoMutex);
            g_deviceError.clear();
        }
        if (!opened) {
            ClockSay(kError, "cannot open the device: %s (trying again every 2 s)", err.c_str());
            for (int i = 0; i < 20 && !g_quit.load() && !g_reopen.load(); ++i) Sleep(100);
            continue;
        }
        {
            std::lock_guard<std::mutex> lock(g_devInfoMutex);
            g_devMinFrames = dev->MinFrames();
            g_devMaxFrames = dev->MaxFrames();
            g_devRates = dev->Rates();
            g_devSettable = dev->SettableRates();
            g_devRateNote = dev->RateNote();
            g_devSharedMin = dev->SharedMinFrames();
            g_devSharedMax = dev->SharedMaxFrames();
            g_devAloneMin = dev->AloneMinFrames();
            g_devAlone = dev->Alone();
            g_devAloneNote = dev->AloneNote();
        }
        const bool changed = g_hdr->sampleRate.load() != dev->Rate() || g_hdr->bufferFrames.load() != dev->Frames();
        g_hdr->sampleRate.store(dev->Rate());
        g_hdr->bufferFrames.store(dev->Frames());
        g_hdr->deviceIn.store(dev->InChannels());
        g_hdr->deviceOut.store(dev->OutChannels());
        g_hdr->inputLatency.store(dev->InLatency());
        g_hdr->outputLatency.store(dev->OutLatency());
        const std::wstring name = dev->Name();
        wcsncpy(g_hdr->deviceName, name.c_str(), 127);
        g_hdr->deviceName[127] = 0;
        if (changed) g_hdr->configGeneration.fetch_add(1);
        g_rebuild.store(true);
        const ULONGLONG ranFrom = GetTickCount64();
        const bool fallback = usingFallback;
        g_onFallback.store(fallback);
        const RunEnd end = RunDevice(*dev, early);
        g_onFallback.store(false);
        const bool asked = end == RunEnd::DeviceAsked;
        const bool started = end != RunEnd::StartFailed;
        const uint64_t ran = started ? GetTickCount64() - g_openedAt.load() : 0;
        // Windows sound asking again right after each start (twice in a row
        // now): opened again only after 2 s from now on (1.0.0 bug round, 2026-12-13).
        const bool waitFirst = asked && !dev->RunsCycles() && early.TooMany(ran);
        early.Ended(asked, ran);
        // It played a while: what went wrong before is said again at once if it comes back.
        if (started && end != RunEnd::NeverPlayed && ran > 10000) g_clockGate.Reset();
        if (asked && dev->SettingsChanged() && GetTickCount64() - ranFrom > 2000) {
            // The rate or buffer was changed in the interface's own settings:
            // from now on its buffer counts, not the one asked of it before.
            // (Some drivers ask once right after starting; that one is ignored.
            // A resync or a latency change keeps what was asked.)
            {
                std::lock_guard<std::mutex> lock(g_cfgMutex);
                g_opt.cfg.forceFrames = false;
                // ...and its rate: the one set in its panel counts now, not the
                // one chosen in Settings before (it would be set back otherwise).
                g_opt.cfg.chosenRate = 0;
            }
            SaveDevice();
        }
        if (kind == "asio" && !fallback && (end == RunEnd::StartFailed || end == RunEnd::NeverPlayed)) {
            // It opened but would not play: go to Windows sound rather than
            // trying the same thing again and again in silence.
            skipAsio = true;
            skipWhy = end == RunEnd::StartFailed ? "it would not start" : "it started but never called for sound (no clock?)";
        }
        {
            std::unique_lock<std::mutex> asioLock(g_asioMutex, std::defer_lock);
            if (kind == "asio" && !fallback) asioLock.lock();
            dev.reset();  // close it before opening anything again
        }
        if (waitFirst) {
            if (early.Tell())
                Log("the device asked to be opened again right after starting, %d times in a row: from now on it is "
                    "opened again after 2 s",
                    early.InARow());
            for (int i = 0; i < 20 && !g_quit.load() && !g_reopen.load(); ++i) Sleep(100);
        }
        if (!g_quit.load() && !g_reopen.load() && !asked && !skipAsio) Sleep(500);  // the device went away: try again
    }
    if (mm) AvRevertMmThreadCharacteristics(mm);
    CoUninitialize();
}

// ---------------------------------------------------------------------------
// Housekeeping: notice apps that closed or crashed, and rebuild the plan.

uint64_t FileTimeTicks(const FILETIME& f) { return (static_cast<uint64_t>(f.dwHighDateTime) << 32) | f.dwLowDateTime; }

void LoadSounds(bool again);

void HousekeepingThread() {
    // Each app's process, to see it end. When it cannot be waited on (no right
    // to: another user, or more rights), it is asked again once a second.
    HANDLE proc[kMaxClients] = {};
    uint32_t procPid[kMaxClients] = {};
    ULONGLONG procRetry[kMaxClients] = {};
    std::string seen[kMaxClients];
    // Who the log last said is in each place (router_logic.h SlotChange).
    uint32_t toldPid[kMaxClients] = {};
    uint64_t toldCycles[kMaxClients] = {};
    std::string toldApp[kMaxClients];
    SYSTEM_INFO si;
    GetSystemInfo(&si);
    const double cpus = si.dwNumberOfProcessors ? si.dwNumberOfProcessors : 1;
    uint64_t lastBusy = 0;
    ULONGLONG lastWall = GetTickCount64();
    // Problems for the log: lost periods and late apps, at most one report
    // every 10 s (the first one at once).
    uint64_t lastGlitch = g_hdr->deviceGlitches.load(), pendingGlitch = 0;
    ar::AloneLost aloneLost;  // the same, second by second, while the device is held alone
    uint64_t countedOpen = g_openedAt.load();
    uint64_t lastLate[kMaxClients] = {}, pendingLate[kMaxClients] = {};
    uint32_t latePid[kMaxClients] = {};
    uint32_t askedSaid[kMaxClients] = {}, askedPid[kMaxClients] = {};  // the asked rate the log told, for whom
    ULONGLONG lastReport = 0, lastFileLook = GetTickCount64();
    while (!g_quit.load()) {
        const ULONGLONG wall = GetTickCount64();
        if (wall - lastFileLook >= 10000) {
            // routes.txt / sounds.txt that could not be read at the start, while
            // nothing was changed: read in once they can be (1.0.0 bug round, 2026-12-13).
            lastFileLook = wall;
            if (g_routesUnread.load() && !g_routesTouched.load()) LoadRoutes(true);
            if (g_soundsUnread.load() && !g_soundsTouched.load()) LoadSounds(true);
        }
        if (wall - lastWall >= 1000) {
            const uint64_t g = g_hdr->deviceGlitches.load();
            // Right after the device (re)starts some wake-ups come late on their own: not a problem.
            const uint64_t openedAt = g_openedAt.load();
            const bool settled = g_hdr->streaming.load() && wall - openedAt > 3000;
            if (openedAt != countedOpen) {
                // The sound started again (another buffer, rate or device): what
                // was lost before and not yet told belongs to the old one, and
                // was told as lost at the new one (2026-12-29: "186 periods lost
                // at 480 frames" right after going back from 384).
                countedOpen = openedAt;
                pendingGlitch = 0;
                aloneLost.Clear();
            }
            const uint64_t lostNow = g >= lastGlitch && settled ? g - lastGlitch : 0;
            pendingGlitch += lostNow;
            lastGlitch = g;
            {
                bool alone;
                {
                    std::lock_guard<std::mutex> lock(g_devInfoMutex);
                    alone = g_devAlone;
                }
                if (!alone) aloneLost.Clear();
                g_aloneLost.store(alone ? aloneLost.Add(lostNow) : 0);
            }
            for (int s = 0; s < kMaxClients; ++s) {
                ClientSlot& sl = Slot(s);
                const uint32_t pid = sl.pid.load();
                const uint64_t late = sl.lateCount.load();
                if (sl.state.load() == kSlotFree || pid != latePid[s]) {
                    latePid[s] = pid;
                    lastLate[s] = late;
                    pendingLate[s] = 0;
                    continue;
                }
                if (late >= lastLate[s] && settled) pendingLate[s] += late - lastLate[s];
                lastLate[s] = late;
            }
            // A rate asked for at closing: said once the app has not come onto the
            // cables within the wait; an app that plays takes back what it asked
            // (rates.h AskStep; the window's line goes too).
            {
                std::set<std::string> playing;
                for (int s = 0; s < kMaxClients; ++s) {
                    ClientSlot& sl = Slot(s);
                    if (sl.state.load() == kSlotRunning) playing.insert(WideToUtf8(sl.app));
                }
                std::vector<ar::AskWait> tell;
                {
                    std::lock_guard<std::mutex> lock(g_askMutex);
                    ar::AskStep(g_askWaiting, playing, wall, tell);
                    if (!tell.empty()) g_lastAsk = {tell.back().app, tell.back().rate, wall};
                    if (g_lastAsk.at && playing.count(g_lastAsk.app)) g_lastAsk = {};
                }
                const uint32_t now = g_hdr->sampleRate.load();
                for (const ar::AskWait& w : tell)
                    if (now && w.rate != now)
                        Warn("%s %s", AskedRateLine(w.app, w.rate, now).c_str(), AskedRateHelp(w.app, w.rate, now).c_str());
            }
            // An app that asked for a rate it did not get: told in the log once.
            for (int s = 0; s < kMaxClients; ++s) {
                ClientSlot& sl = Slot(s);
                const uint32_t pid = sl.state.load() == kSlotFree ? 0 : sl.pid.load();
                const uint32_t rate = g_hdr->sampleRate.load();
                uint32_t asked = pid ? sl.askedRate.load() : 0;
                if (asked == rate) asked = 0;
                if (pid != askedPid[s] || asked != askedSaid[s]) {
                    if (asked && rate) {
                        const std::string app = WideToUtf8(sl.app);
                        Warn("%s %s", AskedRateLine(app, asked, rate).c_str(), AskedRateHelp(app, asked, rate).c_str());
                    }
                    askedPid[s] = pid;
                    askedSaid[s] = asked;
                }
            }
            bool any = pendingGlitch > 0;
            for (uint64_t p : pendingLate) any = any || p > 0;
            if (any && (lastReport == 0 || wall - lastReport >= 10000)) {
                const uint32_t frames = g_hdr->bufferFrames.load(), rate = g_hdr->sampleRate.load();
                const double ms = rate ? 1000.0 * frames / rate : 0.0;
                if (pendingGlitch)
                    Warn("%llu period%s lost on '%s' at %u frames (%.1f ms): a click in the sound. If it keeps "
                         "happening, pick a bigger buffer.",
                         static_cast<unsigned long long>(pendingGlitch), pendingGlitch == 1 ? "" : "s",
                         WideToUtf8(g_hdr->deviceName).c_str(), frames, ms);
                for (int s = 0; s < kMaxClients; ++s) {
                    if (!pendingLate[s]) continue;
                    Warn("%s was late %llu time%s (it did not finish its buffer in time, so its sound clicked). A bigger "
                         "buffer, or less work in %s, helps.",
                         WideToUtf8(Slot(s).app).c_str(), static_cast<unsigned long long>(pendingLate[s]),
                         pendingLate[s] == 1 ? "" : "s", WideToUtf8(Slot(s).app).c_str());
                    pendingLate[s] = 0;
                }
                pendingGlitch = 0;
                lastReport = wall;
            }
            FILETIME c0, e0, k0, u0;
            if (GetProcessTimes(GetCurrentProcess(), &c0, &e0, &k0, &u0)) {
                const uint64_t busy = FileTimeTicks(k0) + FileTimeTicks(u0);  // 100 ns units
                if (lastBusy) g_cpuPct.store(static_cast<float>((busy - lastBusy) / 1e4 / (wall - lastWall) / cpus * 100.0));
                lastBusy = busy;
            }
            const int64_t period = g_periodTicks.load();
            const int64_t worst = g_cycleMaxTicks.exchange(0);
            g_loadPct.store(period > 0 && g_hdr->streaming.load() ? static_cast<float>(100.0 * worst / period) : 0.0f);
            lastWall = wall;
        }
        bool changed = false;
        for (int s = 0; s < kMaxClients; ++s) {
            ClientSlot& sl = Slot(s);
            const uint32_t st = sl.state.load();
            const uint32_t pid = sl.pid.load();
            if (st != kSlotFree && pid) {
                if (procPid[s] != pid) {
                    if (proc[s]) CloseHandle(proc[s]);
                    proc[s] = nullptr;
                    procPid[s] = pid;
                    procRetry[s] = 0;  // look now
                }
                // Freed only when the process has surely ended; unsure keeps its place.
                bool ended = false;
                if (proc[s]) {
                    ended = WaitForSingleObject(proc[s], 0) == WAIT_OBJECT_0;
                } else if (GetTickCount64() >= procRetry[s]) {
                    proc[s] = OpenProcess(SYNCHRONIZE, FALSE, pid);
                    // (Its pid may belong to another program by now: the app's start
                    // time in its slot tells: review, 2026-12-12.)
                    if (proc[s]) {
                        ended = WaitForSingleObject(proc[s], 0) == WAIT_OBJECT_0 || AppPidReused(sl.app, pid);
                    } else {
                        ended = ProcessEnded(pid) || AppPidReused(sl.app, pid);
                        procRetry[s] = GetTickCount64() + 1000;
                    }
                }
                if (ended) {
                    Warn("%s (pid %u) went away without closing the driver (closed or crashed): its place is freed", WideToUtf8(sl.app).c_str(), pid);
                    FreeLeftSlot(sl);
                    if (toldPid[s] == pid) toldPid[s] = 0;  // said just now: not "closed the driver" as well
                }
            }
            const std::string now = sl.state.load() == kSlotFree
                                        ? std::string()
                                        : std::to_string(sl.state.load()) + ":" + WideToUtf8(sl.app) + ":" +
                                              std::to_string(sl.activeIn.load()) + ":" +
                                              std::to_string(sl.activeOut.load());
            if (now != seen[s]) {
                seen[s] = now;
                changed = true;
            }
            // An app's leaving is said as plainly as its arrival, once each, and
            // so is one that closed the driver and opened it again between two
            // looks (audit of 1.2.0, DOC-5). Its pid is written last when it takes
            // a place and its periods start at 0 again (the driver), so the name
            // is whole by the time the pid is seen.
            const uint32_t pidNow = sl.state.load() == kSlotFree ? 0 : sl.pid.load();
            const uint64_t cyclesNow = pidNow ? sl.cyclesDone.load() : 0;
            const SlotNews news = SlotChange(toldPid[s], toldCycles[s], pidNow, cyclesNow);
            if (news.closed) Log("%s", SlotLine(s, toldApp[s], toldPid[s], false).c_str());
            if (news.closed || news.opened) {
                toldPid[s] = pidNow;
                toldApp[s] = pidNow ? WideToUtf8(sl.app) : std::string();
            }
            if (news.opened) Log("%s", SlotLine(s, toldApp[s], pidNow, true).c_str());
            toldCycles[s] = cyclesNow;
        }
        if (changed) g_rebuild.store(true);
        Sleep(50);
    }
    for (HANDLE h : proc)
        if (h) CloseHandle(h);
}

// ---------------------------------------------------------------------------
// Control pipe: one text request, one text reply.

// ---------------------------------------------------------------------------
// The chosen apps' sound: kept in sounds.txt, one program a line.

void SaveSounds() {
    if (g_soundsUnread.load()) {  // (see g_routesUnread)
        if (!g_soundsToldKept.exchange(true))
            Problem("sounds.txt could not be read at the start, so the apps' sound boxes are not saved over it (it is kept "
                    "as it was): they last until Hovercraft Audio ends. Once sounds.txt can be read, start Hovercraft Audio again.");
        return;
    }
    std::string text = "# Hovercraft Audio: apps whose own sound comes in as a box (sound:<program>)\n";
    {
        std::lock_guard<std::mutex> lock(g_soundsMutex);
        for (const SoundBox& sb : g_sounds)
            if (!sb.exe.empty()) text += sb.exe + "\n";
    }
    if (!WriteStateFile(SoundsFile(), text)) Problem("cannot write sounds.txt (error %lu)", GetLastError());
}

// At the start; again (again = true) every 10 s while sounds.txt could not be
// read and no box was changed (as LoadRoutes).
void LoadSounds(bool again) {
    std::string text;
    const TextFile got = ReadTextFile(SoundsFile(), text, again ? 1 : 12);
    if (got == TextFile::Unreadable) {
        if (!again) {
            const DWORD e = GetLastError();
            Problem("cannot read sounds.txt (error %lu): no app's sound box for now. The file is kept as it is (nothing "
                    "is saved over it) and read in once it can be.",
                    e);
            g_soundsUnread.store(true);
        }
        return;
    }
    std::istringstream in(text);
    std::string line;
    int k = 0;
    {
        std::lock_guard<std::mutex> lock(g_soundsMutex);
        if (again && g_soundsTouched.load()) return;  // changed meanwhile: those stay
        g_soundsUnread.store(false);
        while (k < kMaxSounds && std::getline(in, line)) {
            if (!line.empty() && line[0] == '#') continue;
            const std::string exe = SoundAppName(line);
            // (Never Hovercraft Audio itself, even when written in by hand: its
            // sound would come back into it: 1.0.0 bug round, 2026-12-13.)
            if (exe.empty() || IsHovercraftItself(exe) || SoundIndexLocked(exe) >= 0) continue;
            g_sounds[k].exe = exe;
            g_sounds[k].state = "waiting";
            g_sounds[k].retryAt = 0;
            ++k;
        }
    }
    if (k) Log("apps' own sound: %d box%s from sounds.txt", k, k == 1 ? "" : "es");
    else if (again) Log("sounds.txt can be read now");
    if (again) g_rebuild.store(true);
}

// Keeps each chosen app's sound coming in: started when the app runs and the
// device plays, again when the app was started anew (another process) or the
// rate or buffer changed, stopped when the app is gone.
void SoundThread() {
    CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    std::string told[kMaxSounds];  // the last thing the log said about each box
    while (!g_quit.load()) {
        const bool streaming = g_hdr->streaming.load() != 0;
        const uint32_t rate = g_hdr->sampleRate.load();
        const uint32_t frames = std::min<uint32_t>(g_hdr->bufferFrames.load(), kMaxFrames);
        for (int k = 0; k < kMaxSounds && !g_quit.load(); ++k) {
            SoundBox& sb = g_sounds[k];
            std::string exe;
            {
                std::lock_guard<std::mutex> lock(g_soundsMutex);
                exe = sb.exe;
            }
            uint32_t keep = 0;
            {
                std::lock_guard<std::mutex> lock(sb.mu);
                if (sb.cap) keep = sb.cap->Pid();
            }
            const uint32_t pid = !exe.empty() && streaming && rate && frames ? TopProcessOf(exe, keep) : 0;
            bool same;
            {
                std::lock_guard<std::mutex> lock(sb.mu);
                // (Alive: a copy that Windows stopped giving is started again; it
                // said "plays" in silence before: 1.0.0 bug round, 2026-12-13.)
                same = pid && sb.cap && sb.cap->Alive() && sb.cap->Pid() == pid && sb.cap->Rate() == rate &&
                       sb.cap->Period() == frames;
            }
            if (same) continue;
            std::unique_ptr<AppCapture> old;
            {
                std::lock_guard<std::mutex> lock(sb.mu);
                old = std::move(sb.cap);
            }
            const std::string broke = old && !old->Alive() ? old->BrokenText() : std::string();
            old.reset();  // (outside the audio thread's lock: it waits for its own thread)
            if (!broke.empty() && !exe.empty() && pid) {  // (an app that ended is only "not running")
                Warn("sound:%s: %s: starting it again", exe.c_str(), broke.c_str());
                told[k] = "broke";
                std::lock_guard<std::mutex> lock(g_soundsMutex);
                if (sb.exe == exe) {
                    sb.state = broke + ": starting it again";
                    sb.pid = 0;
                }
            }
            std::string state;
            if (exe.empty()) {
                told[k].clear();
            } else if (!streaming) {
                state = "no sound device yet";
            } else if (!pid) {
                state = "the app is not running";
            } else if (GetTickCount64() < sb.retryAt) {
                continue;  // refused a moment ago: state stays as it was
            } else if (StartedThisProcess(pid)) {
                // Hovercraft Audio was started from this app (its settings page):
                // the app's sound, with that of every process it started, would
                // carry the router's own mix back in (1.0.0 bug round, 2026-12-13).
                state = "not taken: Hovercraft Audio was started from this app, so its sound would bring Hovercraft "
                        "Audio's own back in. Start Hovercraft Audio from its icon to take it";
                sb.retryAt = GetTickCount64() + 10000;
            } else {
                auto cap = std::make_unique<AppCapture>();
                std::string err;
                if (cap->Start(pid, rate, frames, err)) {
                    {
                        std::lock_guard<std::mutex> lock(sb.mu);
                        sb.cap = std::move(cap);
                    }
                    state = "plays";
                } else {
                    state = err;
                    sb.retryAt = GetTickCount64() + 10000;
                }
            }
            {
                std::lock_guard<std::mutex> lock(g_soundsMutex);
                if (sb.exe == exe) {
                    sb.state = state;
                    sb.pid = state == "plays" ? pid : 0;
                }
            }
            if (!exe.empty() && state != told[k]) {
                told[k] = state;
                if (state == "plays") Log("sound:%s: its own sound comes in (pid %u)", exe.c_str(), pid);
                else if (state.rfind("Windows", 0) == 0 || state.rfind("this Windows", 0) == 0 || state.rfind("not taken", 0) == 0)
                    Warn("sound:%s: %s", exe.c_str(), state.c_str());
                else Log("sound:%s: %s", exe.c_str(), state.c_str());
            }
        }
        for (int i = 0; i < 10 && !g_quit.load(); ++i) Sleep(100);
    }
    for (SoundBox& sb : g_sounds) {
        std::unique_ptr<AppCapture> old;
        {
            std::lock_guard<std::mutex> lock(sb.mu);
            old = std::move(sb.cap);
        }
    }
    CoUninitialize();
}

std::string Status() {
    std::ostringstream o;
    o << "router pid=" << GetCurrentProcessId() << " state=\"" << Narrow(g_opt.stateDir) << "\"\n";
    std::string chosenKind, devError, rateNote, aloneNote;
    std::wstring chosenAsio;
    uint32_t fmin, fmax, chosenRate, chosenFrames, sharedMin, sharedMax, aloneMin;
    bool capture, aloneChosen, aloneNow;
    std::vector<uint32_t> settable;
    {
        std::lock_guard<std::mutex> lock(g_cfgMutex);
        chosenKind = g_opt.device;
        chosenAsio = g_opt.cfg.asioName;
        chosenRate = g_opt.cfg.chosenRate;
        chosenFrames = g_opt.cfg.forceFrames ? g_opt.cfg.frames : 0;
        capture = g_opt.cfg.capture;
        aloneChosen = g_opt.device == "wasapi" && g_opt.cfg.mode != "shared";
    }
    {
        std::lock_guard<std::mutex> lock(g_devInfoMutex);
        sharedMin = g_devSharedMin;
        sharedMax = g_devSharedMax;
        aloneMin = g_devAloneMin;
        aloneNow = g_devAlone;
        aloneNote = g_devAloneNote;
        devError = g_deviceError;
        fmin = g_devMinFrames;
        fmax = g_devMaxFrames;
        settable = g_devSettable;
        rateNote = g_devRateNote;
    }
    // kind: what was chosen; running: what plays now (Windows sound if the ASIO device failed).
    const std::string running = !devError.empty() && chosenKind == "asio" ? "wasapi" : chosenKind;
    o << "device name=\"" << WideToUtf8(g_hdr->deviceName) << "\" kind=" << chosenKind << " running=" << running
      << " asio=\"" << Narrow(chosenAsio) << "\" error=\"" << devError << "\" fmin=" << fmin << " fmax=" << fmax
      << " rate=" << g_hdr->sampleRate.load() << " frames=" << g_hdr->bufferFrames.load()
      << " in=" << g_hdr->deviceIn.load() << " out=" << g_hdr->deviceOut.load()
      << " inlat=" << g_hdr->inputLatency.load() << " outlat=" << g_hdr->outputLatency.load()
      << " streaming=" << g_hdr->streaming.load() << " glitches=" << g_hdr->deviceGlitches.load()
      << " cpu=" << g_cpuPct.load() << " load=" << static_cast<int>(g_loadPct.load() + 0.5f)
      << " cycle=" << g_hdr->cycle.load() << "\n";
    // What the window's Settings show: the rate and buffer chosen there (0: the
    // device's own), the microphone, the rates it may offer,
    // and why a chosen rate is not playing (owner, 2026-12-13).
    std::string offer;
    for (uint32_t r : settable) offer += (offer.empty() ? "" : ",") + std::to_string(r);
    for (char& ch : rateNote)
        if (ch == '"') ch = '\'';
    o << "settings rate=" << chosenRate << " frames=" << chosenFrames << " capture=" << (capture ? 1 : 0)
      << " rates=\"" << offer << "\" note=\"" << rateNote << "\""
      // Windows sound (1.2.2): alone = a buffer smaller than Windows shares was
      // chosen (the device for Hovercraft Audio alone); smin..smax = the buffers
      // Windows shares; alonenow = it has the device alone; alonelost = periods
      // lost in the last 10 s while it has; alonenote = why not.
      << AloneFields(aloneChosen, sharedMin, sharedMax, aloneMin, aloneNow, aloneNote, aloneNow ? g_aloneLost.load() : 0)
      << "\n";
    for (int s = 0; s < kMaxClients; ++s) {
        ClientSlot& sl = Slot(s);
        const uint32_t st = sl.state.load();
        if (st == kSlotFree) continue;
        o << "app slot=" << s << " name=\"" << WideToUtf8(sl.app) << "\" pid=" << sl.pid.load()
          << " state=" << (st == kSlotRunning ? "running" : "open") << " late=" << sl.lateCount.load()
          << " cycles=" << sl.cyclesDone.load() << " inmask=" << sl.activeIn.load() << " outmask=" << sl.activeOut.load();
        // A rate it asked for and did not get (protocol.h askedRate): the window says so.
        const uint32_t asked = sl.askedRate.load();
        if (asked && asked != g_hdr->sampleRate.load()) o << " asked=" << asked;
        o << "\n";
    }
    // An app that asked for another rate and closed (said for 10 minutes).
    {
        std::lock_guard<std::mutex> lock(g_askMutex);
        const ULONGLONG ago = g_lastAsk.at ? (GetTickCount64() - g_lastAsk.at) / 1000 : 0;
        if (g_lastAsk.at && ago < 600 && g_lastAsk.rate != g_hdr->sampleRate.load())
            o << "ask app=\"" << g_lastAsk.app << "\" rate=" << g_lastAsk.rate << " secs=" << ago << "\n";
    }
    // Apps on the "straight to the device" list (while they let go of it, or
    // when one did not).
    for (int i = 0; i < kMaxHolders; ++i) {
        const DirectHolder& h = g_direct->holders[i];
        const uint32_t pid = h.pid.load();
        if (!pid) continue;
        o << "direct slot=" << i << " name=\"" << HolderName(h) << "\" pid=" << pid
          << " holding=" << (h.holding.load() ? 1 : 0) << " asio=" << (h.asio.load() ? 1 : 0) << "\n";
    }
    {
        // Apps' own sound boxes.
        std::lock_guard<std::mutex> lock(g_soundsMutex);
        for (int k = 0; k < kMaxSounds; ++k) {
            const SoundBox& sb = g_sounds[k];
            if (sb.exe.empty()) continue;
            o << "sound slot=" << k << " name=\"" << sb.exe << "\" pid=" << sb.pid << " state=\"" << sb.state << "\"\n";
        }
    }
    o << "plan toApps=" << g_planToApps.load() << " toDevice=" << g_planToDevice.load() << "\n";
    return o.str();
}

std::string Peaks() {
    std::ostringstream o;
    o.precision(3);
    o << "dev in";
    for (uint32_t c = 0; c < g_hdr->deviceIn.load() && c < kDeviceMaxChannels; ++c) o << ' ' << g_hdr->peakDevIn[c];
    o << "\ndev out";
    for (uint32_t c = 0; c < g_hdr->deviceOut.load() && c < kDeviceMaxChannels; ++c) o << ' ' << g_hdr->peakDevOut[c];
    o << "\n";
    for (int s = 0; s < kMaxClients; ++s) {
        ClientSlot& sl = Slot(s);
        if (sl.state.load() == kSlotFree) continue;
        o << "app " << s << " out";
        for (int c = 0; c < kClientChannels; ++c) o << ' ' << sl.peakOut[c];
        o << "\napp " << s << " in";
        for (int c = 0; c < kClientChannels; ++c) o << ' ' << sl.peakIn[c];
        o << "\n";
    }
    for (int k = 0; k < kMaxSounds; ++k) {
        bool chosen;
        {
            std::lock_guard<std::mutex> lock(g_soundsMutex);
            chosen = !g_sounds[k].exe.empty();
        }
        if (chosen) o << "sound " << k << " out " << g_sounds[k].peak[0] << ' ' << g_sounds[k].peak[1] << "\n";
    }
    return o.str();
}

std::string Handle(const std::string& request) {
    std::string req = request;
    while (!req.empty() && (req.back() == '\n' || req.back() == '\r' || req.back() == ' ')) req.pop_back();
    const size_t sp = req.find(' ');
    const std::string cmd = req.substr(0, sp);
    const std::string arg = sp == std::string::npos ? "" : req.substr(sp + 1);

    if (cmd == "status") return Status();
    if (cmd == "peaks") return Peaks();
    if (cmd == "sounds") {
        // Apps with a sound session in Windows now: what "capture add" can take.
        // sound app="<program>" pid=<n> title="<title>": the program quoted (it
        // may have spaces: "serato dj pro"; 1.0.0 bug round, 2026-12-13).
        std::string t;
        for (const SoundApp& a : AppsWithSound()) t += SoundsReplyLine(a.exe, a.pid, a.title);
        return t.empty() ? "(no app has sound in Windows now)\n" : t;
    }
    if (cmd == "capture") {
        // capture: the chosen apps; capture add <program> / capture del <program>
        // (the program as it is, spaces and all, or in quotes).
        if (arg.rfind("add ", 0) == 0 || arg.rfind("del ", 0) == 0) {
            const bool add = arg[0] == 'a';
            const std::string exe = CaptureProgram(arg.substr(4));
            if (exe.empty()) return "error give the program's name, e.g. capture add chrome\n";
            if (add && IsHovercraftItself(exe)) return "error that is Hovercraft Audio itself (its sound would come back into it)\n";
            {
                std::lock_guard<std::mutex> lock(g_soundsMutex);
                const int k = SoundIndexLocked(exe);
                if (add) {
                    if (k >= 0) return "ok (it is there already)\n";
                    int free = -1;
                    for (int i = 0; i < kMaxSounds && free < 0; ++i)
                        if (g_sounds[i].exe.empty()) free = i;
                    if (free < 0) return "error " + std::to_string(kMaxSounds) + " apps' sound at most\n";
                    g_sounds[free].exe = exe;
                    g_sounds[free].state = "waiting";
                    g_sounds[free].retryAt = 0;
                } else {
                    if (k < 0) return "error no box for " + exe + "\n";
                    g_sounds[k].exe.clear();
                    g_sounds[k].state.clear();
                    g_sounds[k].pid = 0;
                }
                g_soundsTouched.store(true);  // (sounds.txt, if it could not be read, is no longer read in)
            }
            SaveSounds();
            g_rebuild.store(true);
            Log(add ? "sound:%s added: its own sound becomes a box" : "sound:%s taken away", exe.c_str());
            return "ok\n";
        }
        if (!arg.empty()) return "error capture takes: add <program>, del <program>, or nothing\n";
        std::string t;
        std::lock_guard<std::mutex> lock(g_soundsMutex);
        for (int k = 0; k < kMaxSounds; ++k)
            if (!g_sounds[k].exe.empty())
                t += "sound slot=" + std::to_string(k) + " name=\"" + g_sounds[k].exe + "\" pid=" + std::to_string(g_sounds[k].pid) +
                     " state=\"" + g_sounds[k].state + "\"\n";
        return t.empty() ? "(no app's sound chosen)\n" : t;
    }
    if (cmd == "devices") {
        // One line each: the kinds the router can run on.
        std::string t = "device kind=wasapi name=\"Windows sound\"\n";
        for (const std::wstring& n : ListAsioDrivers()) t += "device kind=asio name=\"" + Narrow(n) + "\"\n";
        return t;
    }
    if (cmd == "device") {
        // device wasapi | device asio <driver name> | device null (the silent
        // test clock: dev builds only, for the tests. The release took it too,
        // answered ok, and every app went silent: audit of 1.2.0, RTR-6.)
        const size_t s2 = arg.find(' ');
        const std::string kind = arg.substr(0, s2);
        const std::string name = s2 == std::string::npos ? "" : arg.substr(s2 + 1);
        if (kind == "null" && !DeviceKindUsable(kind))
            return "error the silent test clock is not part of this build (nothing was changed). Use: device wasapi | "
                   "device asio <driver name>\n";
        if (kind == "wasapi" || kind == "null") {
            ChooseDevice(kind, L"", kByPipe);
            return "ok reopening on " + kind + "\n";
        }
        if (kind == "asio" && !name.empty()) {
            bool known = false;
            for (const std::wstring& n : ListAsioDrivers()) known = known || Narrow(n) == name;
            if (!known) return "error no ASIO driver called '" + name + "'\n";
            ChooseDevice(kind, Wide(name), kByPipe);
            return "ok reopening on " + name + "\n";
        }
        return "error use: device wasapi | device asio <driver name>\n";
    }
    if (cmd == "log") return LogSince(std::strtoull(arg.c_str(), nullptr, 10));
    if (cmd == "asked") {
        uint32_t rate = 0;
        std::string app;
        if (!ParseAsked(arg, rate, app)) return "error use: asked <rate> <app>\n";
        const uint32_t now = g_hdr->sampleRate.load();
        if (rate == now) return "ok\n";
        // Said only when the app has not come onto the cables within a few
        // seconds (HousekeepingThread): one trying rate after rate plays a moment later.
        std::lock_guard<std::mutex> lock(g_askMutex);
        ar::AskAdd(g_askWaiting, app, rate, GetTickCount64());
        return "ok\n";
    }
    if (cmd == "update") return updater::Command(arg);
    if (cmd == "rates") {
        // The rates an app alone on the router may ask for: "rates any" or a list.
        std::lock_guard<std::mutex> lock(g_devInfoMutex);
        if (g_devRates.empty()) return "rates any\n";
        std::string t = "rates";
        for (uint32_t r : g_devRates) t += " " + std::to_string(r);
        return t + "\n";
    }
    if (cmd == "panel") {
        g_panel.store(true);
        return "ok\n";
    }
    if (cmd == "routes") {
        if (arg == "set" || arg.rfind("set\n", 0) == 0 || arg.rfind("set\r\n", 0) == 0) {
            // (Only so: "routes set routes.txt" once removed every cable and said ok:
            // review, 2026-12-12.)
            const size_t nl = arg.find('\n');
            std::vector<std::string> errors;
            auto routes = ParseRoutes(nl == std::string::npos ? "" : arg.substr(nl + 1), errors);
            if (!errors.empty()) return "error " + errors.front() + "\n";
            {
                std::lock_guard<std::mutex> lock(g_routesMutex);
                g_routes = routes;
                g_routesTouched.store(true);  // (routes.txt, if it could not be read, is no longer read in)
            }
            SaveRoutes();
            g_rebuild.store(true);
            return "ok " + std::to_string(routes.size()) + " routes\n";
        }
        if (arg == "default") {
            {
                std::lock_guard<std::mutex> lock(g_routesMutex);
                g_routes = DefaultRoutes();
                g_routesTouched.store(true);
            }
            SaveRoutes();
            g_rebuild.store(true);
            return "ok\n";
        }
        if (!arg.empty()) return "error routes takes: set (the routes on the lines after it), default, or nothing\n";
        std::lock_guard<std::mutex> lock(g_routesMutex);
        std::string t;
        for (size_t i = 0; i < g_routes.size(); ++i) t += std::to_string(i + 1) + ": " + g_routes[i].text() + "\n";
        return t.empty() ? "(no routes)\n" : t;
    }
    if (cmd == "add") {
        Route r;
        std::string err;
        if (!ParseRoute(arg, r, err)) return "error " + err + "\n";
        {
            std::lock_guard<std::mutex> lock(g_routesMutex);
            // The same source and destination twice would play it twice as loud.
            for (const Route& have : g_routes) {
                Route a = have, b = r;
                a.gainDb = b.gainDb = 0.0f;
                if (a.text() == b.text()) return "error that route is there already: " + have.text() + "\n";
            }
            g_routes.push_back(r);
            g_routesTouched.store(true);
        }
        SaveRoutes();
        g_rebuild.store(true);
        return "ok " + r.text() + "\n";
    }
    if (cmd == "del") {
        const int n = std::atoi(arg.c_str());
        {
            std::lock_guard<std::mutex> lock(g_routesMutex);
            if (n < 1 || n > static_cast<int>(g_routes.size())) return "error no route " + arg + "\n";
            g_routes.erase(g_routes.begin() + (n - 1));
            g_routesTouched.store(true);
        }
        SaveRoutes();
        g_rebuild.store(true);
        return "ok\n";
    }
    if (cmd == "config") {
        // config frames=128|0 rate=44100|0 capture=0|1 mode=shared. rate and
        // frames are the window's Settings (0: the device's own), kept in
        // device.txt (owner, 2026-12-13: the user sets the rate, and the buffer
        // chosen was lost at every restart). On the test clock rate is its rate.
        std::istringstream in(arg);
        std::string kv;
        bool save = false;
        uint32_t rateNow = 0, framesNow = 0;
        bool micNow = false, aloneNowChosen = false;
        {
        std::lock_guard<std::mutex> lock(g_cfgMutex);
        // All checked first: a bad one changes nothing at all.
        {
            std::istringstream look(arg);
            while (look >> kv) {
                const size_t eq = kv.find('=');
                if (eq == std::string::npos) return "error use key=value\n";
                const std::string k = kv.substr(0, eq);
                const long v = std::atol(kv.c_str() + eq + 1);
                if (k == "rate" && !(v == 0 || (v >= 8000 && v <= 384000))) return "error no such rate: " + kv + "\n";
                if (k == "frames" && !(v == 0 || (v >= 16 && v <= static_cast<long>(kMaxFrames))))
                    return "error a buffer is 16 to " + std::to_string(kMaxFrames) + " frames\n";
                if (k == "mode" && !ModeKnown(kv.substr(eq + 1))) return "error mode is shared, auto or exclusive: " + kv + "\n";
            }
        }
        while (in >> kv) {
            const size_t eq = kv.find('=');
            if (eq == std::string::npos) return "error use key=value\n";
            const std::string k = kv.substr(0, eq);
            const long v = std::atol(kv.c_str() + eq + 1);
            if (k == "rate") {
                if (g_opt.device == "null") {
                    if (v) g_opt.cfg.rate = static_cast<uint32_t>(v);  // the test clock
                } else {
                    g_opt.cfg.chosenRate = static_cast<uint32_t>(v);
                }
                save = true;
            } else if (k == "frames") {
                if (v) {
                    g_opt.cfg.frames = static_cast<uint32_t>(v);
                    g_opt.cfg.forceFrames = true;
                } else {
                    g_opt.cfg.forceFrames = false;  // the device's own
                    if (g_opt.device != "asio") g_opt.cfg.frames = 128;
                }
                save = true;
            }
            else if (k == "capture") {
                g_opt.cfg.capture = v != 0;
                save = true;
            } else if (k == "mode") {
                // Windows sound: shared, or the device for Hovercraft Audio alone
                // ("auto": shared when Windows does not give it). Kept in device.txt
                // from 1.2.2 (it was lost at the next start, and left no line).
                g_opt.cfg.mode = kv.substr(eq + 1);
                save = true;
            }
            else return "error bad " + kv + "\n";
        }
        rateNow = g_opt.device == "null" ? g_opt.cfg.rate : g_opt.cfg.chosenRate;
        framesNow = g_opt.cfg.forceFrames ? g_opt.cfg.frames : 0;
        micNow = g_opt.cfg.capture;
        aloneNowChosen = g_opt.device == "wasapi" && g_opt.cfg.mode != "shared";
        }
        // Said as chosen: a new rate or buffer restarts every app, and the log
        // did not tell who had asked for it (audit of 1.2.0, DOC-4).
        if (save) {
            Log("%s", SettingsChosenLine(rateNow, framesNow, micNow, aloneNowChosen).c_str());
            SaveDevice();
        }
        g_reopen.store(true);
        return "ok reopening\n";
    }
    if (cmd == "autostart") {
        // "Start with Windows" for this user, as in the tray's menu.
        if (arg.empty()) return AutostartOn() ? "autostart on\n" : "autostart off\n";
        if (arg == "on" || arg == "off")
            return SetAutostart(arg == "on") ? "ok\n" : "error cannot write autostart.txt\n";
        return "error use: autostart | autostart on | autostart off\n";
    }
    if (cmd == "quit") {
        // "quit restart": a new router follows at once (an update). The apps
        // on it then wait for that one (up to 15 s) instead of going straight
        // to the device and back again.
        if (arg == "restart") g_restart.store(true);
        QuitBecause("it was turned off by the window, the setup or a command");
        return "ok bye\n";
    }
    return "error commands: status, peaks, devices, device wasapi|asio <name>, panel, rates, log <n>, routes, "
           "sounds, capture [add|del <program>], "
           "routes set\\n<lines>, routes default, add <route>, del <n>, config rate=.. frames=.. capture=0|1 "
           "(rate and frames 0: the device's own), autostart [on|off], update [check|on|off|install], quit [restart]\n";
}

// Waits for an overlapped pipe call, at most ms; one that does not finish is
// called off. Every wait on a client is bounded: one that connected and never
// wrote, or never read the answer, held a listening end for good (four of them
// locked the window out: review, 2026-12-12).
bool PipeDone(HANDLE pipe, OVERLAPPED& ov, DWORD& got, DWORD ms) {
    if (WaitForSingleObject(ov.hEvent, ms) != WAIT_OBJECT_0) {
        CancelIoEx(pipe, &ov);
        GetOverlappedResult(pipe, &ov, &got, TRUE);
        return false;
    }
    return GetOverlappedResult(pipe, &ov, &got, FALSE) != 0;
}

// 1: a whole message (or its last part) read; 2: more of it follows; 0: failed.
int PipeRead(HANDLE pipe, OVERLAPPED& ov, char* buf, DWORD size, DWORD& got, DWORD ms) {
    got = 0;
    ResetEvent(ov.hEvent);
    if (!ReadFile(pipe, buf, size, nullptr, &ov)) {
        const DWORD e = GetLastError();
        if (e != ERROR_IO_PENDING && e != ERROR_MORE_DATA) return 0;
    }
    if (PipeDone(pipe, ov, got, ms)) return 1;
    return GetLastError() == ERROR_MORE_DATA ? 2 : 0;
}

void PipeThread() {
    // This session's pipe, for this user (as administrator or not), SYSTEM and
    // Administrators: a router run as administrator answers the window too.
    const std::wstring name = PipeName();
    OVERLAPPED ov{};
    ov.hEvent = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    for (;;) {
        HANDLE pipe = CreateNamedPipeW(name.c_str(), PIPE_ACCESS_DUPLEX | FILE_FLAG_OVERLAPPED,
                                       PIPE_TYPE_MESSAGE | PIPE_READMODE_MESSAGE | PIPE_WAIT | PIPE_REJECT_REMOTE_CLIENTS,
                                       PIPE_UNLIMITED_INSTANCES, 65536, 65536, 0, SharedObjectSecurity());
        if (pipe == INVALID_HANDLE_VALUE || !ov.hEvent) {
            Problem("the control pipe failed (%lu): the window cannot reach the router", GetLastError());
            return;
        }
        DWORD got = 0;
        ResetEvent(ov.hEvent);
        bool ok = ConnectNamedPipe(pipe, &ov) != 0;
        if (!ok) {
            const DWORD e = GetLastError();
            if (e == ERROR_PIPE_CONNECTED) ok = true;
            else if (e == ERROR_IO_PENDING) ok = PipeDone(pipe, ov, got, INFINITE);
        }
        if (ok) {
            std::string req;
            char buf[4096];
            int r;
            do {
                r = PipeRead(pipe, ov, buf, sizeof buf, got, 2000);
                req.append(buf, got);
            } while (r == 2 && req.size() < (1u << 20));
            if (r == 1) {
                const std::string reply = Handle(req);
                ResetEvent(ov.hEvent);
                if (WriteFile(pipe, reply.data(), static_cast<DWORD>(reply.size()), nullptr, &ov) ||
                    GetLastError() == ERROR_IO_PENDING) {
                    if (PipeDone(pipe, ov, got, 2000)) {
                        // The client reads the answer, then hangs up: wait for that
                        // (at most 2 s) before this end is let go, which would drop
                        // an answer not yet read.
                        PipeRead(pipe, ov, buf, sizeof buf, got, 2000);
                    }
                }
            }
        }
        DisconnectNamedPipe(pipe);
        CloseHandle(pipe);
        if (g_quit.load()) return;
    }
}

// ---------------------------------------------------------------------------
// The tray icon (--tray): open the window, choose the device, start with
// Windows, quit. Runs on the main thread.

constexpr UINT kTrayMsg = WM_APP + 1;
constexpr UINT kCmdOpen = 1, kCmdPanel = 2, kCmdAutostart = 3, kCmdQuit = 4, kCmdUpdate = 5, kCmdUpdateCheck = 6,
               kCmdUpdateOn = 7, kCmdWasapi = 10, kCmdAsio0 = 100;
HWND g_trayWnd = nullptr;
UINT g_taskbarCreated = 0;
std::wstring g_lastTip;

void OpenWindow() {
    const std::wstring gui = ExeDir() + L"\\" AR_GUI_EXE;
    ShellExecuteW(nullptr, L"open", gui.c_str(), nullptr, ExeDir().c_str(), SW_SHOWNORMAL);
}

// Windows shows 127 characters at most: the device name is cut to 36 so the
// version (first line) and an update note (last) always fit.
std::wstring TrayTip() {
    wchar_t b[128];
    const uint32_t rate = g_hdr->sampleRate.load(), frames = g_hdr->bufferFrames.load();
    const updater::View u = updater::Get();
    const std::wstring more = u.behind > 0 ? L"\nUpdate: " + Wide(u.latest) + L" is out" : L"";
    swprintf(b, 128, L"%ls %ls\n%.36ls\n%u Hz, %u frames (%.1f ms)%ls%ls", AR_NAME_W, Wide(AR_VERSION_TEXT).c_str(), g_hdr->deviceName, rate, frames,
             rate ? 1000.0 * frames / rate : 0.0, g_hdr->streaming.load() ? L"" : L", stopped", more.c_str());
    return b;
}

// A note by the clock (once per new version, and when an update fails).
void TrayNote(const std::wstring& title, const std::wstring& text) {
    NOTIFYICONDATAW nid{};
    nid.cbSize = sizeof nid;
    nid.hWnd = g_trayWnd;
    nid.uID = 1;
    nid.uFlags = NIF_INFO;
    nid.dwInfoFlags = NIIF_INFO;
    wcsncpy(nid.szInfoTitle, title.c_str(), 63);
    wcsncpy(nid.szInfo, text.c_str(), 255);
    Shell_NotifyIconW(NIM_MODIFY, &nid);
}

int g_trayFails = 0;  // failed updates the tray has told of
// Whether Windows has taken the icon, and how often it has refused it since
// (router_logic.h TrayRetryDue). Main thread.
bool g_trayOn = false;
int g_trayTries = 0, g_trayTicks = 0;

bool UpdateBusy(const updater::View& u) {
    return u.job == "downloading" || u.job == "checking" || u.job == "starting" || u.job == "started";
}

void TrayWatchUpdate() {
    // (A note needs the icon: told once it is there, not lost. Audit of 1.2.0, RTR-11.)
    if (!g_trayOn) return;
    const updater::View u = updater::Get();
    // (Also after an earlier failed update: review, 2026-12-10.)
    if (u.behind > 0 && u.canInstall && !u.noticed && !u.seen && !UpdateBusy(u)) {
        updater::Command("noticed");
        TrayNote(L"Hovercraft Audio " + Wide(u.latest) + L" is out",
                 L"Click here, or choose \"Update to " + Wide(u.latest) + L"\" in the menu of the icon by the clock.");
    }
    // Each failure once, however quickly one follows another (counted, not by the job's name).
    if (u.fails > g_trayFails) {
        g_trayFails = u.fails;
        if (u.job == "error") TrayNote(L"The update did not go through", Wide(u.error));
    }
}

void TrayIcon(DWORD what) {
    NOTIFYICONDATAW nid{};
    nid.cbSize = sizeof nid;
    nid.hWnd = g_trayWnd;
    nid.uID = 1;
    nid.uFlags = NIF_ICON | NIF_MESSAGE | NIF_TIP;
    nid.uCallbackMessage = kTrayMsg;
    // Loaded once: a new one at every change of the tip was never freed (a
    // flaky interface made thousands in a few hours: review, 2026-12-12).
    static const HICON icon = [] {
        HICON i = static_cast<HICON>(LoadImageW(GetModuleHandleW(nullptr), MAKEINTRESOURCEW(1), IMAGE_ICON,
                                                GetSystemMetrics(SM_CXSMICON), GetSystemMetrics(SM_CYSMICON), 0));
        return i ? i : LoadIconW(nullptr, IDI_APPLICATION);
    }();
    nid.hIcon = icon;
    g_lastTip = TrayTip();
    wcsncpy(nid.szTip, g_lastTip.c_str(), 127);
    if (what == NIM_DELETE) {
        Shell_NotifyIconW(NIM_DELETE, &nid);
        g_trayOn = false;
        return;
    }
    // Windows' answer counts: at sign-in, when it is at its busiest, it may
    // refuse the icon and send no "taskbar created" afterwards. The icon was
    // added once and the answer never looked at, so the router then ran with
    // no icon, no menu and no Quit until the next sign-in (audit of 1.2.0,
    // RTR-11). Refused: tried again from the timer (TrayProc).
    bool ok;
    if (what == NIM_MODIFY && g_trayOn) {
        ok = Shell_NotifyIconW(NIM_MODIFY, &nid) != 0;
    } else {
        // Added. Or it is there already, although Windows said no to an
        // earlier adding (its answer came too late): then a change of it works.
        ok = Shell_NotifyIconW(NIM_ADD, &nid) != 0 || Shell_NotifyIconW(NIM_MODIFY, &nid) != 0;
    }
    g_trayOn = ok;
    g_trayTicks = 0;
    if (ok) {
        if (g_trayTries) Log("the icon by the clock is there now (try %d)", g_trayTries + 1);
        g_trayTries = 0;
    } else if (g_trayTries++ == 0) {
        Warn("Windows did not take the icon by the clock (it is busy, or there is no taskbar yet): trying again. "
             "Meanwhile the window opens from the Start menu or the desktop icon.");
    }
}

bool AppsOpen() {
    for (int s = 0; s < kMaxClients; ++s)
        if (Slot(s).state.load() != kSlotFree) return true;
    return false;
}

// The device the apps play straight to once the router has quit: the chosen
// one (the ASIO device even while Windows sound stands in for it).
std::wstring StraightDeviceName() {
    std::string kind;
    std::wstring asio;
    {
        std::lock_guard<std::mutex> lock(g_cfgMutex);
        kind = g_opt.device;
        asio = g_opt.cfg.asioName;
    }
    if (kind == "asio" && !asio.empty()) return asio;
    wchar_t name[128];
    std::memcpy(name, g_hdr->deviceName, sizeof name);
    name[127] = 0;
    return name[0] ? std::wstring(name) : std::wstring(L"Windows sound");
}

void TrayMenu() {
    std::string kind;
    std::wstring asio;
    {
        std::lock_guard<std::mutex> lock(g_cfgMutex);
        kind = g_opt.device;
        asio = g_opt.cfg.asioName;
    }
    const std::vector<std::wstring> drivers = ListAsioDrivers();
    HMENU m = CreatePopupMenu();
    HMENU dev = CreatePopupMenu();
    AppendMenuW(dev, MF_STRING | (kind == "wasapi" ? MF_CHECKED : 0), kCmdWasapi, L"Windows sound");
    for (size_t i = 0; i < drivers.size() && i < 50; ++i)
        AppendMenuW(dev, MF_STRING | (kind == "asio" && asio == drivers[i] ? MF_CHECKED : 0),
                    kCmdAsio0 + static_cast<UINT>(i), drivers[i].c_str());
    AppendMenuW(m, MF_STRING, kCmdOpen, L"Open " AR_NAME_W);
    AppendMenuW(m, MF_POPUP, reinterpret_cast<UINT_PTR>(dev), L"Sound device");
    AppendMenuW(m, MF_STRING | (kind == "asio" && !g_onFallback.load() ? 0 : MF_GRAYED), kCmdPanel, L"Device settings...");
    AppendMenuW(m, MF_SEPARATOR, 0, nullptr);
    AppendMenuW(m, MF_STRING | (AutostartOn() ? MF_CHECKED : 0), kCmdAutostart, L"Start with Windows");
    // Updates: "Update to x.y.z..." when one is out; look now; once a week on or off.
    const updater::View u = updater::Get();
    if (u.available) {
        AppendMenuW(m, MF_SEPARATOR, 0, nullptr);
        const bool busy = UpdateBusy(u);
        if (busy)
            AppendMenuW(m, MF_STRING | MF_GRAYED, kCmdUpdate,
                        (u.job == "downloading" ? L"Downloading the update... " + std::to_wstring(u.percent) + L"%"
                                                : std::wstring(L"Installing the update...")).c_str());
        else if (u.canInstall)
            AppendMenuW(m, MF_STRING, kCmdUpdate, (L"Update to " + Wide(u.latest) + L"...").c_str());
        HMENU up = CreatePopupMenu();
        AppendMenuW(up, MF_STRING | (u.on && !u.checking ? 0 : MF_GRAYED), kCmdUpdateCheck,
                    u.checking ? L"Looking..." : L"Look for updates now");
        AppendMenuW(up, MF_STRING | (u.on ? MF_CHECKED : 0) | (busy ? MF_GRAYED : 0), kCmdUpdateOn, L"Look once a week");
        AppendMenuW(m, MF_POPUP, reinterpret_cast<UINT_PTR>(up),
                    u.behind > 0 ? L"Updates (one is out)" : (L"Updates (this is " + Wide(u.version) + L")").c_str());
    }
    AppendMenuW(m, MF_SEPARATOR, 0, nullptr);
    AppendMenuW(m, MF_STRING, kCmdQuit, L"Quit");
    SetMenuDefaultItem(m, kCmdOpen, FALSE);
    POINT p;
    GetCursorPos(&p);
    SetForegroundWindow(g_trayWnd);
    const UINT cmd = TrackPopupMenu(m, TPM_RETURNCMD | TPM_RIGHTBUTTON | TPM_NONOTIFY, p.x, p.y, 0, g_trayWnd, nullptr);
    PostMessageW(g_trayWnd, WM_NULL, 0, 0);
    DestroyMenu(m);
    if (cmd == kCmdOpen) OpenWindow();
    else if (cmd == kCmdPanel) g_panel.store(true);
    else if (cmd == kCmdAutostart) SetAutostart(!AutostartOn());
    else if (cmd == kCmdUpdate) {
        if (AppsOpen() && MessageBoxW(g_trayWnd, (L"Hovercraft Audio " + Wide(u.latest) +
                                                  L" is downloaded and installed now, keeping every setting. " + Wide(upd::AskYesText(updater::RunsElevated())) + L"\n\n"
                                                  L"Apps playing through Hovercraft Audio lose their sound for a moment; they get the new "
                                                  L"driver when they are started again.\n\nUpdate now?").c_str(),
                                      AR_NAME_W, MB_OKCANCEL | MB_ICONINFORMATION) != IDOK) {
        } else {
            const std::string r = updater::Command("install");
            if (r.rfind("ok", 0) == 0) TrayNote(L"Downloading Hovercraft Audio " + Wide(u.latest),
                                                     updater::RunsElevated() ? L"It installs as administrator, without a question from Windows."
                                                                             : L"Windows asks \"Yes\" when it is ready to install.");
            else TrayNote(L"The update did not start", Wide(r.substr(r.find(' ') + 1)));
        }
    } else if (cmd == kCmdUpdateCheck) updater::Command("check");
    else if (cmd == kCmdUpdateOn) updater::Command(u.on ? "off" : "on");
    else if (cmd == kCmdWasapi) ChooseDevice("wasapi", L"", kByTray);
    else if (cmd >= kCmdAsio0 && cmd < kCmdAsio0 + drivers.size()) ChooseDevice("asio", drivers[cmd - kCmdAsio0], kByTray);
    else if (cmd == kCmdQuit) {
        // Asked only while apps are open. They keep their sound (their driver
        // plays straight to the device then); only the cables between apps stop.
        if (!AppsOpen() || MessageBoxW(g_trayWnd,
                                       (L"Apps on Hovercraft Audio keep playing, straight to " + StraightDeviceName() +
                                        L". Cables between apps stop until Hovercraft Audio is started again from its "
                                        L"icon.\n\nQuit Hovercraft Audio?").c_str(),
                                       AR_NAME_W, MB_OKCANCEL | MB_ICONINFORMATION) == IDOK)
            QuitBecause("Quit was chosen in the menu of the icon by the clock");
    }
}

LRESULT CALLBACK TrayProc(HWND h, UINT msg, WPARAM wp, LPARAM lp) {
    if (msg == kTrayMsg) {
        if (lp == WM_LBUTTONDBLCLK) OpenWindow();
        else if (lp == WM_RBUTTONUP || lp == WM_LBUTTONUP) TrayMenu();
        else if (lp == NIN_BALLOONUSERCLICK) OpenWindow();  // the note about an update: its window has the Update button
        return 0;
    }
    if (msg == g_taskbarCreated && g_taskbarCreated) {  // Explorer started again: the icon is gone
        TrayIcon(NIM_ADD);
        return 0;
    }
    switch (msg) {
        case WM_DEVICECHANGE:
            // Something was plugged in (maybe the interface the router waits
            // for): the probe looks in about a second, its wait started over.
            if (wp == DBT_DEVICEARRIVAL || wp == DBT_DEVNODES_CHANGED) g_deviceArrived.store(true);
            return TRUE;
        case WM_QUERYENDSESSION:
            return TRUE;  // (never the one that holds Windows up)
        case WM_ENDSESSION:
            // Windows shuts down or restarts, or the user signs out. Said here
            // and now: Windows may end the process any time after this message,
            // so the rest of the stop runs only as far as it lets it. Before,
            // such a run's log just ended, like one of a crash: 13 of 22 in the
            // owner's own (audit of 1.2.0, RTR-7 / DOC-5).
            if (wp) {
                QuitBecause((lp & ENDSESSION_LOGOFF) ? "the user is signing out of Windows"
                                                     : "Windows is shutting down or restarting");
                SayStopping();
            }
            return 0;
        case WM_TIMER:
            if (g_quit.load()) DestroyWindow(h);
            else {
                if (!g_trayOn) {
                    if (TrayRetryDue(g_trayTries, ++g_trayTicks)) TrayIcon(NIM_ADD);
                } else if (TrayTip() != g_lastTip) {
                    TrayIcon(NIM_MODIFY);
                }
                TrayWatchUpdate();
            }
            return 0;
        case WM_DESTROY:
            TrayIcon(NIM_DELETE);
            PostQuitMessage(0);
            return 0;
    }
    return DefWindowProcW(h, msg, wp, lp);
}

void RunTray() {
    // What this thread shows (the icon by the clock, its menu, the Update and
    // Quit questions) is drawn for the screen's own scale, as the window is.
    // On a screen at 150 % or 200 % the icon was a small picture stretched by
    // Windows, and the menu and the questions were blurred (audit of 1.2.0,
    // GAP-9). This thread only, not the whole program: the windows an ASIO
    // driver makes inside the router (its settings panel, on the clock
    // thread) stay as they were, scaled by Windows, since a panel not written
    // for a scaled screen would come out tiny.
    SetThreadDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
    WNDCLASSW wc{};
    wc.lpfnWndProc = TrayProc;
    wc.hInstance = GetModuleHandleW(nullptr);
    wc.lpszClassName = AR_ID_W L"Tray";
    RegisterClassW(&wc);
    g_taskbarCreated = RegisterWindowMessageW(L"TaskbarCreated");
    g_trayWnd = CreateWindowW(wc.lpszClassName, AR_NAME_W, 0, 0, 0, 0, 0, nullptr, nullptr, wc.hInstance, nullptr);
    TrayIcon(NIM_ADD);
    SetTimer(g_trayWnd, 1, 500, nullptr);
    MSG m;
    while (GetMessageW(&m, nullptr, 0, 0) > 0) {
        TranslateMessage(&m);
        DispatchMessageW(&m);
    }
    QuitBecause("another program closed its hidden window (End task, or taskkill)");
}

// ---------------------------------------------------------------------------

bool ParseArgs(int argc, wchar_t** argv, Options& o) {
    for (int i = 1; i < argc; ++i) {
        const std::wstring a = argv[i];
        auto next = [&](std::wstring& v) {
            if (i + 1 >= argc) return false;
            v = argv[++i];
            return true;
        };
        std::wstring v;
        if (a == L"--device" && next(v)) {
            o.device = Narrow(v);
            o.deviceGiven = true;
            // wasapi or asio; null (the silent test clock) in dev builds only:
            // the release started on it and nothing was heard (audit of 1.2.0,
            // RTR-6). Said where it can be read: the log is not open yet.
            if (!DeviceKindUsable(o.device)) {
                std::fwprintf(stderr,
                              L"--device %ls: this build has no such device. Use --device wasapi, or --device asio "
                              L"--asio \"<driver name>\".\n",
                              v.c_str());
                StartNote("not started: --device %s is not a device of this build (use wasapi, or asio with --asio "
                          "\"<driver name>\")",
                          o.device.c_str());
                return false;
            }
        } else if (a == L"--asio" && next(v)) o.cfg.asioName = v;
        else if (a == L"--tray") o.tray = true;
        else if (a == L"--autostart") o.autostart = true;
        else if (a == L"--rate" && next(v)) o.cfg.rate = static_cast<uint32_t>(_wtoi(v.c_str()));
        else if (a == L"--frames" && next(v)) o.cfg.frames = static_cast<uint32_t>(_wtoi(v.c_str()));
        else if (a == L"--state" && next(v)) o.stateDir = v;
        else if (a == L"--mode" && next(v)) o.cfg.mode = Narrow(v);
        else if (a == L"--capture") o.cfg.capture = true;
        else if (a == L"--loopback") o.cfg.loopback = true;
        else {
            std::fwprintf(stderr, L"unknown argument %ls\n", a.c_str());
            return false;
        }
    }
    if (o.stateDir.empty()) o.stateDir = DefaultStateDir();
    // Audio Router's choices (its old name, up to 0.2.8) come along once, and
    // the setups its Update kept go.
    ar::TakeOldState(o.stateDir);
    ar::DropOldDownloads(o.stateDir);
    {
        // ...and the copies older setups left in TEMP (12 MB each).
        wchar_t tmp[MAX_PATH];
        if (GetTempPathW(MAX_PATH, tmp)) ar::DropOldSetupCopies(tmp);
    }
    return true;
}

BOOL WINAPI OnConsoleEvent(DWORD) {
    QuitBecause("its console was closed (or Ctrl+C)");
    return TRUE;
}

}  // namespace
}  // namespace ar

int wmain(int argc, wchar_t** argv) {
    using namespace ar;
    if (!ParseArgs(argc, argv, g_opt)) return 64;

    // "Start with Windows" is off: quit before anything else, so a sign-in never
    // looks like a running router, not even for a moment. Before the state
    // folder is made: every account's sign-in made one, even where Hovercraft
    // Audio was never used (1.0.0 bug round, 2026-12-13). (No folder: no
    // autostart.txt, so off.)
    if (g_opt.autostart && !AutostartOn()) return 0;
    {
        // Make the state folder, one level at a time.
        std::wstring d = g_opt.stateDir;
        for (size_t i = 3; i <= d.size(); ++i) {
            if (i == d.size() || d[i] == L'\\' || d[i] == L'/') CreateDirectoryW(d.substr(0, i).c_str(), nullptr);
        }
    }

    // Made so that a router run as administrator or not finds the other's: one
    // made by an elevated router answered a normal one "access denied", and two
    // routers drove the same apps (review, 2026-12-12).
    HANDLE single = CreateMutexW(SharedObjectSecurity(), TRUE, kRouterMutexName);
    if (GetLastError() == ERROR_ALREADY_EXISTS || (!single && GetLastError() == ERROR_ACCESS_DENIED)) {
        std::puts("Hovercraft Audio is already running.");
        return 2;
    }

    // The log before the shared memory, so what is found there reaches the file.
    const std::wstring logPath = g_opt.stateDir + L"\\router.log";
    RotateLogIfBig(logPath);  // (the one before as router.log.old when it passed 1 MB: see LogV)
    const bool logOpen = Retry([&] { return (g_log = _wfopen(logPath.c_str(), L"a")) != nullptr; });
    const int logErrno = errno;
    const DWORD logError = GetLastError();
    {
        std::lock_guard<std::mutex> lock(g_logMutex);
        g_logPath = logPath;
        g_logBytes = FileBytes(logPath);
    }
    if (!logOpen) {
        StartNote("cannot write %s (errno %d, error %lu)", Narrow(logPath).c_str(), logErrno, logError);
        // Said in the window's Log too, and LogV tries the file again every
        // 5 s (it stayed shut for the whole run: audit of 1.2.0, RTR-7).
        Problem("cannot write router.log (error %lu): until it can be written, the log is only here, in the Log tab", logError);
    }
    {
        // The version, the day and "as administrator" on a run's first line
        // (router_logic.h StartLine: audit of 1.2.0, DOC-3).
        SYSTEMTIME now;
        GetLocalTime(&now);
        Log("%s", StartLine(AR_NAME, AR_VERSION_TEXT, now, GetCurrentProcessId(), updater::RunsElevated(), g_opt.autostart)
                      .c_str());
    }

    // Who plays straight to the device (protocol.h). Created zeroed if no
    // driver has made it yet.
    HANDLE directMap = CreateFileMappingW(INVALID_HANDLE_VALUE, SharedObjectSecurity(), PAGE_READWRITE, 0, sizeof(DirectTable), kDirectName);
    if (!directMap) {
        Problem("no shared memory for the apps that play straight to the device (%lu)", GetLastError());
        return 3;
    }
    g_direct = static_cast<DirectTable*>(MapViewOfFile(directMap, FILE_MAP_ALL_ACCESS, 0, 0, sizeof(DirectTable)));
    if (!g_direct) {
        Problem("no shared memory for the apps that play straight to the device (%lu)", GetLastError());
        return 3;
    }

    // The shared memory, the events and the pipe come before the router says
    // it is there (below): an app that then restarts to come through it finds
    // everything ready (not streaming yet) instead of being turned away.
    HANDLE map = CreateFileMappingW(INVALID_HANDLE_VALUE, SharedObjectSecurity(), PAGE_READWRITE, 0, sizeof(Header), kShmName);
    if (!map) {
        Problem("no shared memory (%lu)", GetLastError());
        return 3;
    }
    const bool existed = GetLastError() == ERROR_ALREADY_EXISTS;
    g_hdr = static_cast<Header*>(MapViewOfFile(map, FILE_MAP_ALL_ACCESS, 0, 0, sizeof(Header)));
    if (!g_hdr) {
        // (It ended here with no line at all: audit of 1.2.0, RTR-15.)
        Problem("the shared memory is there but cannot be used (%lu): Hovercraft Audio cannot start. Close the apps that "
                "play through it, then start it again.",
                GetLastError());
        return 3;
    }
    if (!existed || g_hdr->magic != kMagic || g_hdr->version != kVersion) {
        std::memset(static_cast<void*>(g_hdr), 0, sizeof(Header));
        g_hdr->magic = kMagic;
        g_hdr->version = kVersion;
    } else {
        Log("apps still hold the shared memory from before: keeping their places");
    }
    // Places 9-16, beside it (kept, too, when apps still hold them).
    HANDLE extraMap = CreateFileMappingW(INVALID_HANDLE_VALUE, SharedObjectSecurity(), PAGE_READWRITE, 0, sizeof(ExtraSlots),
                                         kExtraShmName);
    if (!extraMap) {
        Problem("no shared memory for apps 9-16 (%lu)", GetLastError());
        return 3;
    }
    const bool extraExisted = GetLastError() == ERROR_ALREADY_EXISTS;
    g_extra = static_cast<ExtraSlots*>(MapViewOfFile(extraMap, FILE_MAP_ALL_ACCESS, 0, 0, sizeof(ExtraSlots)));
    if (!g_extra) {
        Problem("the shared memory for apps 9-16 is there but cannot be used (%lu): Hovercraft Audio cannot start. Close "
                "the apps that play through it, then start it again.",
                GetLastError());
        return 3;
    }
    if (!extraExisted || g_extra->magic != kExtraMagic || g_extra->version != kVersion) {
        std::memset(static_cast<void*>(g_extra), 0, sizeof(ExtraSlots));
        g_extra->magic = kExtraMagic;
        g_extra->version = kVersion;
    }
    g_hdr->routerPid.store(GetCurrentProcessId());
    g_hdr->streaming.store(0);
    for (int s = 0; s < kMaxClients; ++s) {
        wchar_t name[96];
        wsprintfW(name, kGoEventFmt, s);
        g_go[s] = CreateEventW(SharedObjectSecurity(), FALSE, FALSE, name);
        wsprintfW(name, kDoneEventFmt, s);
        g_done[s] = CreateEventW(SharedObjectSecurity(), FALSE, FALSE, name);
    }
    // The Update button, before the pipe answers for it: the release asks the
    // Update server; a dev build only one named by AR_UPDATE_SERVER (the tests'
    // server on this computer). AR_UPDATE_SERVER=off never asks, in any build
    // (as HARMONY_UPDATE_SERVER=off in the other apps); the release takes no
    // other server from it (review, 2026-12-10).
    {
        updater::Config uc;
        uc.stateDir = g_opt.stateDir;
        uc.version = AR_VERSION_TEXT;
        // Installed with updates off for every user (a deployment's /noupdates):
        // off until the user turns it on.
        uc.startOn = GetFileAttributesW((ExeDir() + L"\\updates-off.txt").c_str()) == INVALID_FILE_ATTRIBUTES;
#if defined(AR_RELEASE) && AR_RELEASE
        uc.server = "https://harmony-plus.samzpaul.workers.dev";
#endif
        wchar_t env[512];
        const DWORD n = GetEnvironmentVariableW(L"AR_UPDATE_SERVER", env, 512);
        if (n > 0 && n < 512) {
            const std::string named = Narrow(env);
            if (named == "off") uc.server.clear();
#if !(defined(AR_RELEASE) && AR_RELEASE)
            else {
                uc.server = named;
                uc.allowLocalHttp = named.rfind("http://127.0.0.1:", 0) == 0 || named.rfind("http://localhost:", 0) == 0;
            }
#endif
        }
        while (!uc.server.empty() && uc.server.back() == '/') uc.server.pop_back();
        uc.log = [](int level, const std::string& t) {
            if (level >= 2) Problem("%s", t.c_str());
            else if (level == 1) Warn("%s", t.c_str());
            else Log("%s", t.c_str());
        };
        updater::Start(uc);
    }

    // Now the router is there for the apps. Apps playing straight to the
    // device see this, are asked to restart, let go of the device and come
    // through the router; the clock thread opens the device once they have.
    // (Our mark before reading theirs: see protocol.h.) No return below this
    // point before the end, which clears it again.
    g_direct->routerPid.store(GetCurrentProcessId(), std::memory_order_seq_cst);
    g_direct->restartUntil.store(0);  // after routerPid: an app waiting for us always sees one of the two

    if (!g_opt.deviceGiven) LoadDevice();
    LoadRoutes();
    LoadSounds(false);
    // Several listening ends, so a client never finds the pipe missing while
    // another request is being answered. They wait for clients and end with the
    // process. Only now: a change asked before the cables were loaded was saved
    // over them (review, 2026-12-12).
    for (int i = 0; i < 4; ++i) std::thread(PipeThread).detach();
    SetConsoleCtrlHandler(OnConsoleEvent, TRUE);
    timeBeginPeriod(1);

    std::thread clock(ClockThread);
    std::thread house(HousekeepingThread);
    std::thread sounds(SoundThread);
    std::thread probe(ProbeThread);


    if (g_opt.tray) RunTray();
    while (!g_quit.load()) Sleep(100);
    const bool restart = g_restart.load();
    SayStopping();
    updater::Stop();
    clock.join();
    house.join();
    sounds.join();
    probe.join();
    // The device is closed now. The apps on the router are asked (by their
    // driver) to restart and play straight to it again; after "quit restart"
    // they first wait for the new router instead (set before routerPid goes).
    if (restart) g_direct->restartUntil.store(GetTickCount64() + 15000);
    g_direct->routerLeftAt.store(GetTickCount64());
    g_direct->routerPid.store(0);
    g_hdr->routerPid.store(0);
    timeEndPeriod(1);
    ReleaseMutex(single);
    CloseHandle(single);
    Log("stopped");
    {
        std::lock_guard<std::mutex> lock(g_logMutex);
        if (g_log) std::fclose(g_log);
        g_log = nullptr;
    }
    std::fflush(nullptr);
    // The process ends here, its pipe threads with it: the shared memory, the
    // plan and every global stay as they are until then (they were freed under
    // a request still being answered, which crashed the router at its end:
    // review, 2026-12-12).
    (void)map;
    (void)extraMap;
    ExitProcess(0);
}
