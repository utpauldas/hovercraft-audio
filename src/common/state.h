// Hovercraft Audio - where the state lives, and the chosen device (device.txt).
// Copyright (C) 2026 Samz Paul. Licensed under the GNU GPL version 3.
//
// Shared by the router and the driver: the driver reads device.txt itself to
// play straight to the device while no router runs.
#pragma once

#include <windows.h>
#include <sddl.h>

#include <chrono>
#include <cstdint>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <string>
#include <vector>

#include "names.h"

namespace ar {

// The state folder (device.txt, routes.txt, router.log, ...) for a program
// whose exe or DLL sits in moduleDir:
//   release: %LOCALAPPDATA%\Hovercraft Audio (%LOCALAPPDATA%\Audio Router up to 0.2.8)
//   dev build in <project>\build\bin: <project>\.dev-state\router
//   dev build with AUDIO_ROUTER_STATE set: that folder (the tests' own state).
// (Never the dev rule in the release: in Program Files it would look at C:\dev,
// which anyone can make; and a stray variable must not send an installed driver
// to another device.txt.)
inline std::wstring StateDirFor(const std::wstring& moduleDir) {
#if !(defined(AR_RELEASE) && AR_RELEASE)
    wchar_t forced[MAX_PATH];
    const DWORD f = GetEnvironmentVariableW(L"AUDIO_ROUTER_STATE", forced, MAX_PATH);
    if (f > 0 && f < MAX_PATH) return forced;
    const std::wstring project = moduleDir + L"\\..\\..";
    if (GetFileAttributesW((project + L"\\dev\\switch.ps1").c_str()) != INVALID_FILE_ATTRIBUTES)
        return project + L"\\.dev-state\\router";
#endif
    wchar_t buf[MAX_PATH];
    const DWORD n = GetEnvironmentVariableW(L"LOCALAPPDATA", buf, MAX_PATH);
    return (n > 0 && n < MAX_PATH ? std::wstring(buf) : moduleDir) + L"\\" AR_STATE_FOLDER;
}

// The choices kept as Audio Router (up to 0.2.8) come along once: when the
// new state folder has no device.txt yet and the old folder (next to it, same
// parent) has one, its files are copied over: the device, cables, Start with
// Windows, the update settings (with the install's number) and the presets.
// The old folder stays (an app may still have the old driver loaded, reading
// it until it restarts), marked as moved: never copied a second time (a purge
// and a new install brought the old cables back: review, 2026-12-12).
// Returns whether anything was copied.
constexpr const wchar_t* kMovedMarker = L"moved to Hovercraft Audio.txt";
inline bool TakeOldState(const std::wstring& stateDir) {
    namespace fs = std::filesystem;
    std::error_code ec;
    const fs::path now(stateDir);
    const fs::path old = now.parent_path() / AR_OLD_STATE_FOLDER;
    if (now.filename() != fs::path(AR_STATE_FOLDER) || fs::exists(now / L"device.txt", ec) ||
        !fs::exists(old / L"device.txt", ec) || fs::exists(old / kMovedMarker, ec))
        return false;
    fs::create_directories(now, ec);
    bool any = false;
    for (const wchar_t* f : {L"device.txt", L"routes.txt", L"autostart.txt", L"update.txt"}) {
        if (fs::exists(old / f, ec) && !fs::exists(now / f, ec)) {
            fs::copy_file(old / f, now / f, ec);
            any = any || !ec;
        }
    }
    // The window's own settings (box positions), under its new file name.
    if (fs::exists(old / L"audio_router_gui.ini", ec) && !fs::exists(now / L"hovercraft_audio_gui.ini", ec))
        fs::copy_file(old / L"audio_router_gui.ini", now / L"hovercraft_audio_gui.ini", ec);
    if (fs::is_directory(old / L"presets", ec) && !fs::exists(now / L"presets", ec))
        fs::copy(old / L"presets", now / L"presets", fs::copy_options::recursive, ec);
    if (any) {
        HANDLE f = CreateFileW((old / kMovedMarker).c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
        if (f != INVALID_HANDLE_VALUE) {
            const char text[] = "Audio Router is now Hovercraft Audio: these choices were copied to the Hovercraft Audio folder.\r\n";
            DWORD n = 0;
            WriteFile(f, text, sizeof text - 1, &n, nullptr);
            CloseHandle(f);
        }
    }
    return any;
}

// The setups Audio Router's Update kept in its own folder (12 MB each): no
// longer needed once Hovercraft Audio runs. A file still in use stays.
// A whole file into bytes: false if it cannot be opened or was not read to its
// last byte (its size known first). (A stream's eof() tells nothing after an
// istreambuf_iterator: every 0.3.1 setup said "could not read this setup
// file", laptop 2026-12-12.)
inline bool ReadWholeFile(const std::wstring& path, std::vector<char>& bytes) {
    namespace fs = std::filesystem;
    bytes.clear();
    std::error_code ec;
    const std::uintmax_t size = fs::file_size(fs::path(path), ec);
    if (ec) return false;
    std::ifstream in(fs::path(path), std::ios::binary);
    if (!in) return false;
    bytes.resize(static_cast<size_t>(size));
    if (size && !in.read(bytes.data(), static_cast<std::streamsize>(size))) {
        bytes.clear();
        return false;
    }
    return true;
}

// The copies older setups left in %TEMP% (12 MB each: their clean-up never ran
// up to 0.3.0; six on the laptop, owner 2026-12-12): folders named
// AudioRouterSetup-* or HovercraftAudioSetup-*, at least minAge old (a setup
// running now keeps its own), holding only a setup copy and its result.txt.
// Anything else in one, a link, or a file in use: that folder stays. Returns
// how many went.
inline int DropOldSetupCopies(const std::wstring& tempDir, std::chrono::milliseconds minAge = std::chrono::hours(1)) {
    namespace fs = std::filesystem;
    std::error_code ec;
    const auto now = fs::file_time_type::clock::now();
    std::vector<fs::path> dirs;
    for (const auto& e : fs::directory_iterator(fs::path(tempDir), ec)) {
        std::error_code ec2;
        if (!e.is_directory(ec2) || e.is_symlink(ec2)) continue;
        const std::wstring name = e.path().filename().wstring();
        if (name.rfind(L"AudioRouterSetup-", 0) != 0 && name.rfind(L"HovercraftAudioSetup-", 0) != 0) continue;
        if (GetFileAttributesW(e.path().c_str()) & FILE_ATTRIBUTE_REPARSE_POINT) continue;
        const auto t = fs::last_write_time(e.path(), ec2);
        if (ec2 || now - t < minAge) continue;
        dirs.push_back(e.path());
    }
    int gone = 0;
    for (const fs::path& d : dirs) {
        std::vector<fs::path> files;
        bool ours = true;
        for (const auto& f : fs::directory_iterator(d, ec)) {
            std::error_code ec2;
            const std::wstring n = f.path().filename().wstring();
            const bool setup = n.size() > 10 && n.compare(n.size() - 10, 10, L"_setup.exe") == 0;
            if (!f.is_regular_file(ec2) || f.is_symlink(ec2) || !(setup || n == L"result.txt")) {
                ours = false;
                break;
            }
            files.push_back(f.path());
        }
        if (!ours) continue;
        bool all = true;
        for (const fs::path& f : files) all = DeleteFileW(f.c_str()) && all;
        if (all && RemoveDirectoryW(d.c_str())) ++gone;
    }
    return gone;
}

inline void DropOldDownloads(const std::wstring& stateDir) {
    namespace fs = std::filesystem;
    std::error_code ec;
    const fs::path now(stateDir);
    if (now.filename() != fs::path(AR_STATE_FOLDER)) return;
    const fs::path updates = now.parent_path() / AR_OLD_STATE_FOLDER / L"updates";
    std::vector<fs::path> files;
    for (const auto& e : fs::directory_iterator(updates, ec))
        if (e.is_regular_file(ec) && e.path().filename().wstring().rfind(L"AudioRouter-Setup-", 0) == 0) files.push_back(e.path());
    for (const fs::path& f : files) DeleteFileW(f.c_str());
    RemoveDirectoryW(updates.c_str());
}

// device.txt, one "key=value" per line:
//   kind=asio|wasapi   name=<ASIO driver, as under HKLM\SOFTWARE\ASIO>   capture=0|1
//   rate=, frames=     chosen in the window's Settings (0: the device's own)
//   exclusive=1        kind=wasapi: the device for Hovercraft Audio alone (WasapiAlone)
// Dev builds also take kind=null (the silent test clock) with rate=, frames=,
// loopback=1 and exclusive=1 (only one program at a time, like a single-client
// ASIO driver), for the tests.
struct DeviceChoice {
    bool found = false;          // a usable kind was named
    std::string kind = "wasapi";
    std::string name;            // the ASIO driver's name (UTF-8)
    int capture = -1;            // -1: not said
    uint32_t rate = 0, frames = 0;
    bool loopback = false, exclusive = false;
};

// Windows sound opened straight inside an app (the driver while no router
// runs): the chosen device, or the stand-in for an interface that cannot be
// used now. Its microphone too when device.txt asks for inputs (capture=1), the
// stand-in included, as the router's own stand-in does: an app on it (Live
// recording, butt streaming) got silence before (owner's laptop without its
// Focusrite, 2026-12-11). A microphone that cannot be opened only means no inputs.
inline bool DirectMicrophone(const DeviceChoice& c, bool standIn) {
    (void)standIn;  // the same either way
    return c.capture == 1;
}

// device.txt asks for Windows sound for Hovercraft Audio alone (exclusive=1
// beside kind=wasapi; 1.2.2: a buffer smaller than Windows shares, chosen in
// the window's Settings). The router then tries that first, and plays shared
// when Windows does not give the device. Never with an interface (kind=asio),
// and never for the driver playing straight to the device while no router
// runs: that one always shares it. (On the silent test clock, kind=null, the
// same key means "one program at a time".)
inline bool WasapiAlone(const DeviceChoice& c) { return c.found && c.kind == "wasapi" && c.exclusive; }

// Whether a build can run on that kind of device: Windows sound and ASIO
// always, the silent test clock ("null") in dev builds only. device.txt was
// read that way already; "device null" on the pipe and --device null were not,
// so on an installed release every app went silent with an "ok", and the
// interface chosen before was written over (audit of 1.2.0, RTR-6 / DEV-3).
#if defined(AR_RELEASE) && AR_RELEASE
constexpr bool kReleaseBuild = true;
#else
constexpr bool kReleaseBuild = false;
#endif

inline bool DeviceKindUsable(const std::string& kind, bool releaseBuild = kReleaseBuild) {
    return kind == "wasapi" || kind == "asio" || (kind == "null" && !releaseBuild);
}

inline DeviceChoice ParseDeviceFile(const std::string& text) {
    DeviceChoice c;
    std::string kind, name;
    size_t at = text.rfind("\xEF\xBB\xBF", 0) == 0 ? 3 : 0;  // a byte-order mark (Notepad, Set-Content -Encoding UTF8)
    while (at <= text.size()) {
        size_t nl = text.find('\n', at);
        if (nl == std::string::npos) nl = text.size();
        std::string line = text.substr(at, nl - at);
        at = nl + 1;
        while (!line.empty() && (line.back() == '\r' || line.back() == ' ')) line.pop_back();
        const size_t eq = line.find('=');
        if (eq == std::string::npos) continue;
        const std::string k = line.substr(0, eq), v = line.substr(eq + 1);
        if (k == "kind") kind = v;
        else if (k == "name") name = v;
        else if (k == "capture") c.capture = v == "1" ? 1 : 0;
        else if (k == "rate") c.rate = static_cast<uint32_t>(std::strtoul(v.c_str(), nullptr, 10));
        else if (k == "frames") c.frames = static_cast<uint32_t>(std::strtoul(v.c_str(), nullptr, 10));
        else if (k == "loopback") c.loopback = v == "1";
        else if (k == "exclusive") c.exclusive = v == "1";
    }
    if (kind == "wasapi" || (kind == "asio" && !name.empty())) {
        c.found = true;
        c.kind = kind;
        c.name = kind == "asio" ? name : "";
    }
#if !(defined(AR_RELEASE) && AR_RELEASE)
    else if (kind == "null") {
        c.found = true;
        c.kind = kind;
    }
#endif
    if (c.frames > 4096) c.frames = 4096;
    return c;
}

// Reads <stateDir>\device.txt, trying for up to `tries` x 250 ms (right after
// sign-in a scanner may hold it). False: there but unreadable; missing counts
// as read (nothing chosen: c.found stays false).
inline bool ReadDeviceFile(const std::wstring& stateDir, DeviceChoice& c, int tries = 12) {
    const std::wstring path = stateDir + L"\\device.txt";
    for (int i = 0; i < tries; ++i) {
        HANDLE h = CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr,
                               OPEN_EXISTING, 0, nullptr);
        if (h == INVALID_HANDLE_VALUE) {
            const DWORD e = GetLastError();
            if (e == ERROR_FILE_NOT_FOUND || e == ERROR_PATH_NOT_FOUND) {
                c = DeviceChoice{};
                return true;
            }
            Sleep(250);
            continue;
        }
        std::string text;
        char buf[1024];
        DWORD got = 0;
        while (text.size() < 16384 && ReadFile(h, buf, sizeof buf, &got, nullptr) && got) text.append(buf, got);
        CloseHandle(h);
        c = ParseDeviceFile(text);
        return true;
    }
    return false;
}

// Security for the objects the router and the drivers share (the shared
// memory, the direct table, the events): whoever makes one first, an app run as
// administrator or not, the others can still open it. Signed-in users, SYSTEM
// and Administrators get full access, and the integrity label is medium, so a
// normal process may write to one an elevated process made. (An elevated
// VirtualDJ that opened the driver first made the table only admins could open,
// and the router could not start: review, 2026-12-11.) Null if it cannot be
// built: then Windows' default.
// The account this process runs as, as text ("S-1-5-21-..."); empty if unknown.
inline std::wstring UserSidText() {
    std::wstring out;
    HANDLE tok = nullptr;
    if (!OpenProcessToken(GetCurrentProcess(), TOKEN_QUERY, &tok)) return out;
    DWORD size = 0;
    GetTokenInformation(tok, TokenUser, nullptr, 0, &size);
    std::vector<unsigned char> buf(size);
    wchar_t* text = nullptr;
    if (size && GetTokenInformation(tok, TokenUser, buf.data(), size, &size) &&
        ConvertSidToStringSidW(reinterpret_cast<TOKEN_USER*>(buf.data())->User.Sid, &text)) {
        out = text;
        LocalFree(text);
    }
    CloseHandle(tok);
    return out;
}

// This user (as administrator or not: the same account), SYSTEM and
// Administrators; not every signed-in user (another user's session could open
// them by their Session\<n>\ name: review, 2026-12-12). Interactive users only
// if the account cannot be read.
inline std::wstring SharedObjectSddl() {
    const std::wstring user = UserSidText();
    return L"D:(A;;GA;;;" + (user.empty() ? std::wstring(L"IU") : user) + L")(A;;GA;;;SY)(A;;GA;;;BA)S:(ML;;NW;;;ME)";
}

inline SECURITY_ATTRIBUTES* SharedObjectSecurity() {
    static SECURITY_ATTRIBUTES sa = [] {
        SECURITY_ATTRIBUTES s{sizeof s, nullptr, FALSE};
        PSECURITY_DESCRIPTOR sd = nullptr;
        if (ConvertStringSecurityDescriptorToSecurityDescriptorW(SharedObjectSddl().c_str(), SDDL_REVISION_1, &sd, nullptr))
            s.lpSecurityDescriptor = sd;  // kept for the life of the process
        return s;
    }();
    return sa.lpSecurityDescriptor ? &sa : nullptr;
}

// A sample an app or a device driver handed over: anything not a number (NaN,
// infinity) becomes silence, and very loud sums are held at +-4 (12 dB over full
// scale) so one broken app can never push a full-scale DC into the speakers
// (an integer device format turns NaN into its most negative value).
inline float SafeSample(float v) {
    if (!(v == v)) return 0.0f;           // NaN
    if (v > 4.0f) return 4.0f;            // also +infinity
    if (v < -4.0f) return -4.0f;          // also -infinity
    return v;
}

}  // namespace ar
