// Hovercraft Audio - writing over a file an app holds, and deleting one.
// Shared by the setup and the unit tests.
// Copyright (C) 2026 Samz Paul. Licensed under the GNU GPL version 3.
#pragma once

#include <windows.h>
#include <sddl.h>

#include <cstdio>
#include <filesystem>
#include <fstream>
#include <string>
#include <system_error>
#include <vector>
#include <cwctype>

#include "update_logic.h"  // (which of two versions is the newer: the setup over an install)

namespace ar {

inline std::string PathText(const std::wstring& w) {
    const int n = WideCharToMultiByte(CP_UTF8, 0, w.c_str(), -1, nullptr, 0, nullptr, nullptr);
    std::string s(static_cast<size_t>(n > 0 ? n - 1 : 0), '\0');
    if (n > 1) WideCharToMultiByte(CP_UTF8, 0, w.c_str(), -1, s.data(), n, nullptr, nullptr);
    return s;
}

// A file written whole; what was there is cut off first. Opened as a stream
// opens it (others may read and write it meanwhile: a scanner looking at the
// file does not turn the setup away). False with Windows' own error number in
// e, for the setup's log (audit of 1.2.0, SET-8: "could not write" said nothing
// of why). The bytes go straight to Windows, so "written" means all of them.
inline bool WriteWholeFile(const std::filesystem::path& to, const void* data, size_t size, DWORD& e) {
    HANDLE f = CreateFileW(to.c_str(), GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr, CREATE_ALWAYS,
                           FILE_ATTRIBUTE_NORMAL, nullptr);
    if (f == INVALID_HANDLE_VALUE) {
        e = GetLastError();
        return false;
    }
    const char* at = static_cast<const char*>(data);
    bool ok = true;
    while (ok && size) {
        const DWORD part = size > (1u << 24) ? (1u << 24) : static_cast<DWORD>(size);
        DWORD done = 0;
        ok = WriteFile(f, at, part, &done, nullptr) && done == part;
        if (!ok) e = GetLastError() ? GetLastError() : ERROR_WRITE_FAULT;
        at += done;
        size -= done;
    }
    if (!CloseHandle(f) && ok) {
        e = GetLastError();
        ok = false;
    }
    return ok;
}

// A file that a running app may hold open (the driver inside Live) cannot be
// written over, but it can be renamed: the new one goes in its place and the
// old one is deleted at the next restart.
// When the new one cannot be written either (an antivirus that lets no new
// program file be made), the old one goes back under its own name and stays:
// up to 1.2.0 it was left renamed aside, already marked to be deleted at the
// restart, so no driver was there any more (audit of 1.2.0, SET-3). It is
// marked to go only once the new one is whole. A file that was not there
// before is not left cut off under its name. err ends with Windows' error
// number (SET-8).
inline bool WriteReplacing(const std::filesystem::path& to, const void* data, size_t size, std::string& err) {
    std::error_code ec;
    const bool wasThere = std::filesystem::exists(to, ec);
    std::filesystem::path old;  // what was there, renamed aside
    DWORD e = 0;
    for (int attempt = 0; attempt < 2; ++attempt) {
        if (WriteWholeFile(to, data, size, e)) {
            if (!old.empty()) MoveFileExW(old.c_str(), nullptr, MOVEFILE_DELAY_UNTIL_REBOOT);
            return true;
        }
        if (attempt == 0 && std::filesystem::exists(to, ec)) {
            old = to.wstring() + L".old" + std::to_wstring(GetTickCount64());
            if (MoveFileExW(to.c_str(), old.c_str(), MOVEFILE_REPLACE_EXISTING)) continue;
            e = GetLastError();
            old.clear();
        }
        break;
    }
    if (!wasThere) {
        DeleteFileW(to.c_str());
        if (!old.empty()) DeleteFileW(old.c_str());
    } else if (!old.empty()) {
        DeleteFileW(to.c_str());  // (what was written of the new one)
        MoveFileExW(old.c_str(), to.c_str(), MOVEFILE_REPLACE_EXISTING);
    }
    err = "could not write " + PathText(to.wstring()) + ": Windows error " + std::to_string(e);
    return false;
}

// Deletes a file; if an app holds it, renames it out of the way (an app no
// longer finds it under its own name) and deletes
// that renamed file at the next restart. Never schedules the file's own name:
// a reinstall before the restart would lose it. *later (if given) says whether
// it was only renamed, to go at the next restart (1.0.0 bug round, 2026-12-13:
// the uninstall said "removed" without the restart note then).
inline bool DeleteOrLater(const std::filesystem::path& p, bool* later = nullptr) {
    std::error_code ec;
    if (later) *later = false;
    if (!std::filesystem::exists(p, ec)) return true;
    SetFileAttributesW(p.c_str(), FILE_ATTRIBUTE_NORMAL);
    if (DeleteFileW(p.c_str())) return true;
    for (int i = 0; i < 5; ++i) {
        const std::filesystem::path old = p.wstring() + L".old" + std::to_wstring(GetTickCount64() + i);
        if (MoveFileExW(p.c_str(), old.c_str(), 0)) {
            MoveFileExW(old.c_str(), nullptr, MOVEFILE_DELAY_UNTIL_REBOOT);
            if (later) *later = true;
            return true;
        }
        Sleep(200);
    }
    return false;
}

// A path in one form for comparing: '\' only, lower case, no '\' at the end.
inline std::wstring NormalPath(std::wstring s) {
    for (wchar_t& c : s) c = c == L'/' ? L'\\' : static_cast<wchar_t>(towlower(c));
    while (s.size() > 3 && s.back() == L'\\') s.pop_back();
    return s;
}

// Whether a private copy of the setup made by TempCopy runs (1.0.0 bug round,
// 2026-12-13): exe is <tempDir>\HovercraftAudioSetup-<...>\<setupName>, its
// folder's parent is the TEMP folder itself (compared normalised), and the
// folder holds nothing but that setup and result.txt (as DropOldSetupCopies
// asks). Up to 0.3.8 the folder's name alone was looked at, and a setup run
// from any folder of that name deleted the whole folder (rmdir /s /q).
inline bool IsPrivateSetupCopy(const std::wstring& exe, const std::wstring& tempDir, const std::wstring& setupName,
                               const std::vector<std::wstring>& inFolder) {
    const std::wstring e = NormalPath(exe), t = NormalPath(tempDir);
    const size_t slash = e.find_last_of(L'\\');
    if (slash == std::wstring::npos || t.empty() || e.substr(slash + 1) != NormalPath(setupName)) return false;
    const std::wstring dir = e.substr(0, slash);
    const size_t s2 = dir.find_last_of(L'\\');
    if (s2 == std::wstring::npos || dir.substr(0, s2) != t) return false;
    const std::wstring prefix = L"hovercraftaudiosetup-", name = dir.substr(s2 + 1);
    if (name.size() <= prefix.size() || name.compare(0, prefix.size(), prefix) != 0 || name.find(L"..") != std::wstring::npos)
        return false;
    bool self = false;
    for (const std::wstring& f : inFolder) {
        const std::wstring n = NormalPath(f);
        if (n == NormalPath(setupName)) self = true;
        else if (n != L"result.txt") return false;
    }
    return self;
}

// Whether a process's image is one of these programs (the setup stops only its
// own router: 1.0.0 bug round, 2026-12-13).
inline bool SameProgram(const std::wstring& image, const std::vector<std::wstring>& ours) {
    if (image.empty()) return false;
    for (const std::wstring& o : ours)
        if (!o.empty() && NormalPath(image) == NormalPath(o)) return true;
    return false;
}

// A named mutex, taken: waits up to waitMs for whoever holds it; null when
// another still holds it then (also one this process may not open). One that
// ended without letting go counts as free. Anyone signed in may wait on it and
// let go of it, whoever made it (a setup run as administrator, or not). For
// one setup at a time (names.h, AR_SETUP_MUTEX_W; 1.0.0 bug round, 2026-12-13).
inline HANDLE TakeMutex(const wchar_t* name, DWORD waitMs) {
    SECURITY_ATTRIBUTES sa{sizeof sa, nullptr, FALSE};
    PSECURITY_DESCRIPTOR sd = nullptr;
    // SYSTEM and Administrators all; signed-in users SYNCHRONIZE | MUTEX_MODIFY_STATE.
    if (ConvertStringSecurityDescriptorToSecurityDescriptorW(L"D:(A;;GA;;;SY)(A;;GA;;;BA)(A;;0x00100001;;;AU)", SDDL_REVISION_1,
                                                             &sd, nullptr))
        sa.lpSecurityDescriptor = sd;
    const ULONGLONG until = GetTickCount64() + waitMs;
    HANDLE got = nullptr;
    for (;;) {
        HANDLE m = CreateMutexExW(sa.lpSecurityDescriptor ? &sa : nullptr, name, 0, SYNCHRONIZE | MUTEX_MODIFY_STATE);
        if (m) {
            const ULONGLONG now = GetTickCount64();
            const DWORD w = WaitForSingleObject(m, now >= until ? 0 : static_cast<DWORD>(until - now));
            if (w == WAIT_OBJECT_0 || w == WAIT_ABANDONED) got = m;
            else CloseHandle(m);
            break;
        }
        if (GetTickCount64() >= until) break;  // there, and not to be opened: another holds it
        Sleep(100);
    }
    if (sd) LocalFree(sd);
    return got;
}

inline void ReleaseTakenMutex(HANDLE m) {
    if (!m) return;
    ReleaseMutex(m);
    CloseHandle(m);
}

// The microphone box's first state in the setup (device.txt's capture=): on
// only when the device.txt there was says capture=1; a new install (no
// device.txt) and one that says nothing start with it off (1.0.0 bug round,
// 2026-12-13: every new install had it on).
inline bool CaptureFromDeviceText(const std::string& text) {
    size_t at = 0;
    bool on = false;
    while (at <= text.size()) {
        size_t nl = text.find('\n', at);
        if (nl == std::string::npos) nl = text.size();
        std::string line = text.substr(at, nl - at);
        at = nl + 1;
        while (!line.empty() && (line.back() == '\r' || line.back() == ' ')) line.pop_back();
        if (line.rfind("capture=", 0) == 0) on = line == "capture=1";
    }
    return on;
}

// The Windows the setup installs on (1.0.0 bug round, 2026-12-13): Windows 10
// version 1803 (build 17134) or newer. (Windows sound needs Windows 10; apps'
// own sound needs Windows 10 version 2004, build 19041, which the router checks
// itself.)
constexpr unsigned long kLeastWindowsBuild = 17134;
inline bool WindowsSupported(unsigned long major, unsigned long minor, unsigned long build) {
    (void)minor;
    return major > 10 || (major == 10 && build >= kLeastWindowsBuild);
}

// A setup that an Update downloaded: <one of our own updates folders>\
// HovercraftAudio-Setup-<v>.exe (AudioRouter-Setup-<v>.exe from routers up to
// 0.2.8). It deletes itself once it has ended: its last window stays open
// until it is closed, so the router's clean-up found it still in use (laptop,
// 2026-12-12). A setup started from anywhere else (Downloads) stays where it is.
// ownUpdatesFolders: where the router keeps a download (upd::UpdatesDir), whole
// paths, compared normalised as IsPrivateSetupCopy does. Up to 1.2.0 only the
// folder's last name was looked at: a setup someone kept in a folder of their
// own called "Updates" deleted itself after every run, and that folder too if
// it was left empty (audit of 1.2.0, UPD-8).
inline bool IsDownloadedSetup(const std::wstring& path, const std::vector<std::wstring>& ownUpdatesFolders) {
    const std::wstring p = NormalPath(path);
    const size_t slash = p.find_last_of(L'\\');
    if (slash == std::wstring::npos || p.find(L"..") != std::wstring::npos) return false;
    const std::wstring name = p.substr(slash + 1), dir = p.substr(0, slash);
    const bool ours = name.rfind(L"hovercraftaudio-setup-", 0) == 0 || name.rfind(L"audiorouter-setup-", 0) == 0;
    if (!ours || name.size() <= 4 || name.compare(name.size() - 4, 4, L".exe") != 0) return false;
    for (const std::wstring& f : ownUpdatesFolders)
        if (!f.empty() && NormalPath(f) == dir) return true;
    return false;
}

// device.txt as the setup writes it (audit of 1.2.0, RTR-9): the three lines
// the setup asks about (kind, name, capture), then every other line of the
// device.txt there was, as it was: the sample rate and buffer chosen in the
// window's Settings (rate=, frames=, which the router keeps there) and anything
// a later version may add. Up to 1.2.0 the setup run again over an install
// wrote its three lines alone, and the chosen rate and buffer were gone.
// Only when another device is chosen here does the buffer go back to that
// device's own (frames= is left out), as when the device is changed in the
// window (the router's ChooseDevice); the rate stays, as it does there.
inline std::string MergeDeviceText(const std::string& was, const std::string& kind, const std::string& name, bool capture) {
    std::vector<std::string> rest;
    std::string oldKind, oldName;
    size_t at = was.rfind("\xEF\xBB\xBF", 0) == 0 ? 3 : 0;  // a byte-order mark, as ParseDeviceFile takes it
    while (at < was.size()) {
        size_t nl = was.find('\n', at);
        if (nl == std::string::npos) nl = was.size();
        std::string line = was.substr(at, nl - at);
        at = nl + 1;
        while (!line.empty() && (line.back() == '\r' || line.back() == ' ')) line.pop_back();
        if (line.empty()) continue;
        const size_t eq = line.find('=');
        const std::string key = eq == std::string::npos ? std::string() : line.substr(0, eq);
        if (key == "kind") oldKind = line.substr(eq + 1);
        else if (key == "name") oldName = line.substr(eq + 1);
        else if (key != "capture") rest.push_back(line);
    }
    const bool sameDevice = oldKind == kind && (kind != "asio" || oldName == name);
    std::string text = "kind=" + kind + "\nname=" + name + "\ncapture=" + (capture ? "1" : "0") + "\n";
    // (1.2.2: with the buffer goes "the device for Hovercraft Audio alone",
    // exclusive=1, which belongs to a buffer of that Windows sound device.)
    for (const std::string& line : rest)
        if (sameDevice || (line.rfind("frames=", 0) != 0 && line.rfind("exclusive=", 0) != 0)) text += line + "\n";
    return text;
}

// What the setup finds when it starts, by the versions (audit of 1.2.0, GAP-2:
// it never looked, so an older setup run over a newer install put the old
// programs back and called that an "Update"):
//   New      nothing installed
//   Update   an older version is installed (or one whose version is not known)
//   Again    this very version is installed
//   Older    a newer version is installed: this setup is the older one
enum class OverInstall { New, Update, Again, Older };
inline OverInstall OverInstalled(bool installed, const std::string& installedVersion, const std::string& setupVersion) {
    if (!installed) return OverInstall::New;
    if (!upd::ValidVersion(installedVersion) || !upd::ValidVersion(setupVersion)) return OverInstall::Update;
    const int c = upd::CompareVersions(setupVersion, installedVersion);
    return c > 0 ? OverInstall::Update : c == 0 ? OverInstall::Again : OverInstall::Older;
}

// An older setup puts the older version back only when that is chosen in its
// window. Without a window (/S), and as an update (/update), it changes
// nothing and ends with this exit code.
constexpr int kExitNewerInstalled = 6;
inline bool RefusesOlder(OverInstall found, bool silent, bool update) {
    return found == OverInstall::Older && (silent || update);
}

// The setup's log (audit of 1.2.0, SET-8: it had no date, time, user or
// switches, and three runs in a row could not be told apart). Every line
// starts with the date and time...
inline std::string SetupLogLine(const SYSTEMTIME& t, const std::string& text) {
    char stamp[40];
    std::snprintf(stamp, sizeof stamp, "%04d-%02d-%02d %02d:%02d:%02d  ", t.wYear, t.wMonth, t.wDay, t.wHour, t.wMinute,
                  t.wSecond);
    return stamp + text + "\n";
}

// ...and a run's first lines say which setup it is, the switches it was
// started with, the user and whether it runs as administrator.
inline std::vector<std::string> SetupLogStart(const std::string& name, const std::string& version,
                                              const std::vector<std::wstring>& switches, const std::string& user,
                                              bool elevated) {
    std::string given;
    for (const std::wstring& s : switches) {
        const std::string one = PathText(s);
        given += (given.empty() ? "" : " ") + (one.find(' ') == std::string::npos ? one : "\"" + one + "\"");
    }
    return {"---- " + name + " setup " + version + " started; switches: " + (given.empty() ? "none" : given),
            "user: " + (user.empty() ? "?" : user) + "; runs as administrator: " + (elevated ? "yes" : "no")};
}

}  // namespace ar
