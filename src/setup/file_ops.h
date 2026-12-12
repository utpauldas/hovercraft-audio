// Hovercraft Audio - writing over a file an app holds, and deleting one.
// Shared by the setup and the unit tests.
// Copyright (C) 2026 Samz Paul. Licensed under the GNU GPL version 3.
#pragma once

#include <windows.h>
#include <sddl.h>

#include <filesystem>
#include <fstream>
#include <string>
#include <system_error>
#include <vector>
#include <cwctype>

namespace ar {

inline std::string PathText(const std::wstring& w) {
    const int n = WideCharToMultiByte(CP_UTF8, 0, w.c_str(), -1, nullptr, 0, nullptr, nullptr);
    std::string s(static_cast<size_t>(n > 0 ? n - 1 : 0), '\0');
    if (n > 1) WideCharToMultiByte(CP_UTF8, 0, w.c_str(), -1, s.data(), n, nullptr, nullptr);
    return s;
}

// A file that a running app may hold open (the driver inside Live) cannot be
// written over, but it can be renamed: the new one goes in its place and the
// old one is deleted at the next restart.
inline bool WriteReplacing(const std::filesystem::path& to, const void* data, size_t size, std::string& err) {
    std::error_code ec;
    for (int attempt = 0; attempt < 2; ++attempt) {
        {
            std::ofstream f(to, std::ios::binary | std::ios::trunc);
            if (f) {
                f.write(static_cast<const char*>(data), static_cast<std::streamsize>(size));
                if (f) return true;
            }
        }
        if (attempt == 0 && std::filesystem::exists(to, ec)) {
            const std::filesystem::path old = to.wstring() + L".old" + std::to_wstring(GetTickCount64());
            if (!MoveFileExW(to.c_str(), old.c_str(), MOVEFILE_REPLACE_EXISTING)) break;
            MoveFileExW(old.c_str(), nullptr, MOVEFILE_DELAY_UNTIL_REBOOT);
            continue;
        }
        break;
    }
    err = "could not write " + PathText(to.wstring());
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

// A setup that an Update downloaded: ...\updates\HovercraftAudio-Setup-<v>.exe
// (AudioRouter-Setup-<v>.exe from routers up to 0.2.8). It deletes itself once
// it has ended: its last window stays open until it is closed, so the router's
// clean-up found it still in use (laptop, 2026-12-12). A setup started from
// anywhere else (Downloads) stays where it is.
inline bool IsDownloadedSetup(const std::wstring& path) {
    auto lower = [](std::wstring s) {
        for (wchar_t& c : s) c = static_cast<wchar_t>(towlower(c));
        return s;
    };
    const size_t slash = path.find_last_of(L"\\/");
    if (slash == std::wstring::npos) return false;
    const std::wstring name = lower(path.substr(slash + 1));
    const std::wstring dir = path.substr(0, slash);
    const size_t s2 = dir.find_last_of(L"\\/");
    const std::wstring folder = lower(s2 == std::wstring::npos ? dir : dir.substr(s2 + 1));
    const bool ours = name.rfind(L"hovercraftaudio-setup-", 0) == 0 || name.rfind(L"audiorouter-setup-", 0) == 0;
    return folder == L"updates" && ours && name.size() > 4 && name.compare(name.size() - 4, 4, L".exe") == 0;
}

}  // namespace ar
