// Hovercraft Audio - the setup: one file that installs, updates and removes it.
// Copyright (C) 2026 Samz Paul. Licensed under the GNU GPL version 3.
// Drawn with Dear ImGui (MIT, (c) Omar Cornut).
// ASIO is a registered trademark of Steinberg Media Technologies GmbH.
//
//   hovercraft_audio_setup.exe              install (or update)
//   hovercraft_audio_setup.exe /update      update at once, keeping every choice (the
//                                       router's Update button starts it so)
//   hovercraft_audio_setup.exe /uninstall   remove (Windows' "Apps" list runs this)
//
// Without a window (/S), for scripts and tests; what was done goes to
// %TEMP%\HovercraftAudioSetup.log and the exit code is 0 when all went well
// (1: failed; 2: installed, but the named device was not found; 3: cancelled;
// 4: another Hovercraft Audio setup was running; 5: Windows too old, see
// ar::WindowsSupported; 6: a newer version is installed and nothing was
// changed, see ar::RefusesOlder):
//   /S [/device="<ASIO driver>"|/device=wasapi] [/autostart] [/noupdates] [/inputs|/noinputs]
//                              (Start with Windows is off unless /autostart;
//                              /noautostart is still taken and changes nothing.
//                              The microphone into the apps' inputs is off on a
//                              new install unless /inputs; over an install it
//                              stays as it was unless /inputs or /noinputs)
//   /S /update                 (keeps the device, Start with Windows, updates)
//   /update /keep-admin        (from the Update button of a router run as administrator:
//                              Hovercraft Audio is started again as administrator)
//   /uninstall /S [/purge]     (/purge also deletes the routes and presets)
//
// Hovercraft Audio starts only from its icon (desktop or Start menu: they open the
// window, which starts the router) or, for a user who turned it on, with
// Windows. A new install never starts it; an update, or the setup run again
// over an install, starts it again only if it was running before. While it is
// off, apps on the driver play straight to the chosen device (owner, 2026-12-10).
// Only one setup runs at a time (AR_SETUP_MUTEX_W).
//
// Over an install (audit of 1.2.0): the setup looks at the version installed.
// It says "Update" only when it is the newer one. When it is the older one,
// its window says so and puts the older version back only if that is chosen
// there; /S and /update change nothing then (exit code 6). Run again by hand
// over an install, it keeps what it does not ask about: the sample rate and
// buffer chosen in the window's Settings (device.txt's other lines).
//
// The window runs as the user. Only the machine part (Program Files, the
// driver, the sign-in entry, the Apps list, the icons) runs as administrator:
// Windows asks "Yes" when Install or Remove is pressed, and that part runs from
// a private copy in a new folder under %TEMP%, so nothing lying next to the
// downloaded file is loaded with admin rights.
//
// The programs travel inside this file as resources (setup_payload.rc). What
// an install puts on the PC, and nothing else:
//   C:\Program Files\Hovercraft Audio\        the programs, licence, this setup
//   HKLM\SOFTWARE\ASIO\Hovercraft and its class id         (the driver, so apps list it)
//   HKLM\...\CurrentVersion\Run\AudioRouter            (kept from Audio Router: router + tray icon at sign-in, only
//                                                       for a user whose autostart.txt says 1)
//   HKLM\...\CurrentVersion\Uninstall\AudioRouter      (kept from Audio Router: the entry in Windows' Apps list)
//   "Hovercraft Audio" icons on the desktop (every user's) and in the Start menu (open the window)
//   %LOCALAPPDATA%\Hovercraft Audio\device.txt, autostart.txt, update.txt   (the choices made here)
// Removing takes all of that away; the routes and presets in
// %LOCALAPPDATA%\Hovercraft Audio stay unless asked otherwise.
#include <windows.h>
#include <d3d11.h>
#include <objbase.h>
#include <shellapi.h>
#include <shlobj.h>
#include <shobjidl.h>

#include <atomic>
#include <cstdio>
#include <filesystem>
#include <thread>
#include <fstream>
#include <sstream>
#include <string>
#include <vector>

#include "imgui.h"
#include "imgui_impl_dx11.h"
#include "imgui_impl_win32.h"
#include "file_ops.h"
#include "names.h"
#include "pipe.h"
#include "state.h"
#include "version.h"

extern IMGUI_IMPL_API LRESULT ImGui_ImplWin32_WndProcHandler(HWND, UINT, WPARAM, LPARAM);

namespace {

namespace fs = std::filesystem;

// ---------------------------------------------------------------------------
// Small helpers

std::string Utf8(const std::wstring& w) {
    const int n = WideCharToMultiByte(CP_UTF8, 0, w.c_str(), -1, nullptr, 0, nullptr, nullptr);
    std::string s(static_cast<size_t>(n > 0 ? n - 1 : 0), '\0');
    if (n > 1) WideCharToMultiByte(CP_UTF8, 0, w.c_str(), -1, s.data(), n, nullptr, nullptr);
    return s;
}

// What did not work on the way, with Windows' own error number: for the
// setup's log, not its pages (audit of 1.2.0, SET-8: the log said "could not"
// without the reason). A number above 65535 is an HRESULT, said in hex.
std::vector<std::string> g_notes;

std::string ErrorText(unsigned long e) {
    if (e <= 0xFFFF) return "Windows error " + std::to_string(e);
    char hex[24];
    std::snprintf(hex, sizeof hex, "error 0x%08lX", e);
    return hex;
}

void Note(const std::string& what, unsigned long e) { g_notes.push_back(what + ": " + ErrorText(e)); }

fs::path KnownFolder(REFKNOWNFOLDERID id) {
    PWSTR p = nullptr;
    fs::path r;
    if (SUCCEEDED(SHGetKnownFolderPath(id, 0, nullptr, &p))) r = p;
    CoTaskMemFree(p);
    return r;
}

const wchar_t* kUninstallKey = L"SOFTWARE\\Microsoft\\Windows\\CurrentVersion\\Uninstall\\" AR_ID_W;
const wchar_t* kRunKey = L"SOFTWARE\\Microsoft\\Windows\\CurrentVersion\\Run";

fs::path InstallDir() { return KnownFolder(FOLDERID_ProgramFiles) / AR_NAME_W; }
fs::path UserDir() { return KnownFolder(FOLDERID_LocalAppData) / AR_STATE_FOLDER; }
fs::path ShortcutPath() { return KnownFolder(FOLDERID_CommonPrograms) / (std::wstring(AR_NAME_W) + L".lnk"); }
fs::path DesktopShortcutPath() { return KnownFolder(FOLDERID_PublicDesktop) / (std::wstring(AR_NAME_W) + L".lnk"); }

bool SetString(HKEY root, const wchar_t* key, const wchar_t* name, const std::wstring& value) {
    const LSTATUS s = RegSetKeyValueW(root, key, name, REG_SZ, value.c_str(), static_cast<DWORD>((value.size() + 1) * sizeof(wchar_t)));
    if (s != ERROR_SUCCESS) Note("registry: could not write " + Utf8(key) + "\\" + Utf8(name), static_cast<unsigned long>(s));
    return s == ERROR_SUCCESS;
}

bool SetDword(HKEY root, const wchar_t* key, const wchar_t* name, DWORD value) {
    const LSTATUS s = RegSetKeyValueW(root, key, name, REG_DWORD, &value, sizeof value);
    if (s != ERROR_SUCCESS) Note("registry: could not write " + Utf8(key) + "\\" + Utf8(name), static_cast<unsigned long>(s));
    return s == ERROR_SUCCESS;
}

// ASIO drivers on this PC (not Hovercraft Audio's own).
std::vector<std::wstring> AsioDrivers() {
    std::vector<std::wstring> names;
    HKEY root;
    if (RegOpenKeyExW(HKEY_LOCAL_MACHINE, L"SOFTWARE\\ASIO", 0, KEY_READ, &root) != ERROR_SUCCESS) return names;
    for (DWORD i = 0;; ++i) {
        wchar_t name[256];
        DWORD len = 256;
        if (RegEnumKeyExW(root, i, name, &len, nullptr, nullptr, nullptr, nullptr) != ERROR_SUCCESS) break;
        wchar_t text[64] = {};
        DWORD size = sizeof text;
        if (RegGetValueW(root, name, L"CLSID", RRF_RT_REG_SZ, nullptr, text, &size) != ERROR_SUCCESS) continue;
        bool own = false;
        for (const wchar_t* c : ar::kOwnClsids) own = own || _wcsicmp(text, c) == 0;
        if (!own) names.push_back(name);
    }
    RegCloseKey(root);
    return names;
}

// Starts a program as the signed-in user from a setup that runs as an
// administrator (only a silent install started from an elevated script needs
// this; the window runs as the user anyway).
bool RunAsUser(const fs::path& exe, const std::wstring& args) {
    HWND shell = GetShellWindow();
    DWORD pid = 0;
    if (!shell || !GetWindowThreadProcessId(shell, &pid) || !pid) return false;
    HANDLE proc = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid);
    if (!proc) return false;
    HANDLE tok = nullptr, dup = nullptr;
    bool ok = false;
    if (OpenProcessToken(proc, TOKEN_DUPLICATE, &tok) &&
        DuplicateTokenEx(tok, TOKEN_QUERY | TOKEN_ASSIGN_PRIMARY | TOKEN_DUPLICATE | TOKEN_ADJUST_DEFAULT | TOKEN_ADJUST_SESSIONID,
                         nullptr, SecurityImpersonation, TokenPrimary, &dup)) {
        STARTUPINFOW si{};
        si.cb = sizeof si;
        wchar_t desktop[] = L"winsta0\\default";  // the user's own desktop, where the tray icon shows
        si.lpDesktop = desktop;
        PROCESS_INFORMATION pi{};
        std::wstring cmd = L"\"" + exe.wstring() + L"\" " + args;
        const std::wstring dir = exe.parent_path().wstring();
        ok = CreateProcessWithTokenW(dup, 0, exe.c_str(), cmd.data(), 0, nullptr, dir.c_str(), &si, &pi);
        if (ok) {
            CloseHandle(pi.hThread);
            CloseHandle(pi.hProcess);
        }
    }
    if (dup) CloseHandle(dup);
    if (tok) CloseHandle(tok);
    CloseHandle(proc);
    return ok;
}

// Starts a program as whoever runs this setup.
bool Run(const fs::path& exe, const std::wstring& args) {
    STARTUPINFOW si{};
    si.cb = sizeof si;
    PROCESS_INFORMATION pi{};
    std::wstring cmd = L"\"" + exe.wstring() + L"\" " + args;
    const std::wstring dir = exe.parent_path().wstring();
    if (!CreateProcessW(exe.c_str(), cmd.data(), nullptr, nullptr, FALSE, 0, nullptr, dir.c_str(), &si, &pi)) return false;
    CloseHandle(pi.hThread);
    CloseHandle(pi.hProcess);
    return true;
}

// The same, waiting until it ends: its exit code, -1 when it could not start.
int RunAndWait(const fs::path& exe, const std::wstring& args) {
    STARTUPINFOW si{};
    si.cb = sizeof si;
    PROCESS_INFORMATION pi{};
    std::wstring cmd = L"\"" + exe.wstring() + L"\" " + args;
    const std::wstring dir = exe.parent_path().wstring();
    if (!CreateProcessW(exe.c_str(), cmd.data(), nullptr, nullptr, FALSE, 0, nullptr, dir.c_str(), &si, &pi)) return -1;
    CloseHandle(pi.hThread);
    WaitForSingleObject(pi.hProcess, INFINITE);
    DWORD code = 1;
    GetExitCodeProcess(pi.hProcess, &code);
    CloseHandle(pi.hProcess);
    return static_cast<int>(code);
}

// One setup at a time, on the whole computer (1.0.0 bug round, 2026-12-13: two
// at once wrote the same files and entries): ar::TakeMutex (file_ops.h). The
// setup holds AR_SETUP_MUTEX_W from its start to its end; the part that runs
// as administrator holds AR_SETUP_MACHINE_MUTEX_W while it works, so a setup's
// own elevated copy never waits for the setup that started it.
using ar::ReleaseTakenMutex;
using ar::TakeMutex;

bool IsElevated() {
    HANDLE tok = nullptr;
    TOKEN_ELEVATION e{};
    DWORD n = 0;
    const bool ok = OpenProcessToken(GetCurrentProcess(), TOKEN_QUERY, &tok) &&
                    GetTokenInformation(tok, TokenElevation, &e, sizeof e, &n) && e.TokenIsElevated;
    if (tok) CloseHandle(tok);
    return ok;
}

// /keep-admin: the Update button of a router that ran as administrator started
// this setup (the owner runs the apps as administrator, 2026-12-11).
bool g_keepAdmin = false;

// The router started again as it ran before: as administrator after /keep-admin,
// otherwise as the signed-in user (a setup run as administrator by a script
// must not leave the router running as administrator).
bool StartRouterAgain(const fs::path& router) {
    return (IsElevated() && !g_keepAdmin) ? RunAsUser(router, L"--tray") : Run(router, L"--tray");
}

bool IsSystem() {
    wchar_t name[64];
    DWORD n = 64;
    return GetUserNameW(name, &n) && _wcsicmp(name, L"SYSTEM") == 0;
}

fs::path SelfPath() {
    wchar_t self[MAX_PATH];
    GetModuleFileNameW(nullptr, self, MAX_PATH);
    return self;
}

std::wstring SystemExe(const wchar_t* name) {
    wchar_t sys[MAX_PATH];
    GetSystemDirectoryW(sys, MAX_PATH);
    return std::wstring(sys) + L"\\" + name;
}

// A private copy of this setup in a new folder of its own under %TEMP%. The
// part that runs as administrator runs from there, so a stray DLL lying next
// to the downloaded setup (Downloads) is never loaded with admin rights, and
// removing can delete the installed setup in Program Files.
fs::path TempCopy() {
    wchar_t tmp[MAX_PATH];
    GetTempPathW(MAX_PATH, tmp);
    const fs::path dir = fs::path(tmp) / (L"HovercraftAudioSetup-" + std::to_wstring(GetCurrentProcessId()) + L"-" +
                                          std::to_wstring(GetTickCount64()));
    if (!CreateDirectoryW(dir.c_str(), nullptr)) {
        Note("could not make the folder " + Utf8(dir.wstring()), GetLastError());
        return {};
    }
    const fs::path copy = dir / AR_SETUP_EXE;
    if (!CopyFileW(SelfPath().c_str(), copy.c_str(), TRUE)) {
        Note("could not copy the setup to " + Utf8(copy.wstring()), GetLastError());
        return {};
    }
    // The copy took the download's "came from the internet" mark along (its
    // Zone.Identifier stream), and Windows warned once more for it on a first
    // install. The user already allowed the original (1.0.0 bug round, 2026-12-13).
    DeleteFileW((copy.wstring() + L":Zone.Identifier").c_str());
    return copy;
}

fs::path OldInstallDir();                      // (below)
std::wstring LongPath(const std::wstring& p);  // (below)

// Where a router keeps the setup its Update downloaded (upd::UpdatesDir): the
// "updates" folder in its state folder (run as the user) or in its own folder
// under Program Files (run as administrator); Audio Router's the same (up to
// 0.2.8). The state folder both as Windows names it and as %LOCALAPPDATA%
// says, which is what the router goes by (ar::StateDirFor).
std::vector<std::wstring> OwnUpdatesFolders() {
    const fs::path local = KnownFolder(FOLDERID_LocalAppData);
    std::vector<fs::path> dirs = {UserDir() / L"updates", InstallDir() / L"updates", local / AR_OLD_STATE_FOLDER / L"updates",
                                  OldInstallDir() / L"updates"};
    wchar_t env[MAX_PATH];
    const DWORD n = GetEnvironmentVariableW(L"LOCALAPPDATA", env, MAX_PATH);
    if (n > 0 && n < MAX_PATH)
        for (const wchar_t* f : {AR_STATE_FOLDER, AR_OLD_STATE_FOLDER}) dirs.push_back(fs::path(env) / f / L"updates");
    std::vector<std::wstring> out;
    for (const fs::path& d : dirs)
        if (d.is_absolute()) out.push_back(LongPath(d.wstring()));
    return out;
}

// Deletes this setup's own file once this process has ended, when an Update
// downloaded it (IsDownloadedSetup): as the folder below, the same way. Only
// from one of our own updates folders, by the whole path: a setup kept in any
// folder called "updates" deleted itself too (audit of 1.2.0, UPD-8).
void DeleteSelfAfterExit() {
    const fs::path self = SelfPath();
    if (!ar::IsDownloadedSetup(LongPath(self.wstring()), OwnUpdatesFolders())) return;
    // ...and its updates folder and the one above it when that leaves them empty
    // (after Audio Router: C:\Program Files\Audio Router\updates stayed, empty,
    // studio PC 2026-12-12). rmdir takes only an empty folder.
    const fs::path dir = self.parent_path(), above = dir.parent_path();
    std::wstring cmd = L"\"" + SystemExe(L"cmd.exe") + L"\" /d /c \"\"" + SystemExe(L"PING.EXE") +
                       L"\" -n 4 127.0.0.1 >nul & del /f /q \"" + self.wstring() + L"\" & rmdir \"" + dir.wstring() +
                       L"\" 2>nul & rmdir \"" + above.wstring() + L"\" 2>nul\"";
    STARTUPINFOW si{};
    si.cb = sizeof si;
    PROCESS_INFORMATION pi{};
    const std::wstring cmdExe = SystemExe(L"cmd.exe");
    if (CreateProcessW(cmdExe.c_str(), cmd.data(), nullptr, nullptr, FALSE, CREATE_NO_WINDOW, nullptr, L"C:\\", &si, &pi)) {
        CloseHandle(pi.hThread);
        CloseHandle(pi.hProcess);
    }
}

// Deletes a folder this setup made under %TEMP% once this process has ended:
// only the two files it holds (the setup's copy and result.txt), then the
// folder if that empties it; never a whole tree (1.0.0 bug round, 2026-12-13:
// it was rmdir /s /q).
void DeleteFolderAfterExit(const fs::path& dir) {
    // The whole line in one more pair of quotes: cmd takes the outer pair away
    // (without it the line was cut wrong and no folder was ever deleted: review,
    // 2026-12-12, six 12 MB copies left in %TEMP%).
    std::wstring cmd = L"\"" + SystemExe(L"cmd.exe") + L"\" /d /c \"\"" + SystemExe(L"PING.EXE") +
                       L"\" -n 4 127.0.0.1 >nul & del /f /q \"" + (dir / AR_SETUP_EXE).wstring() + L"\" \"" +
                       (dir / L"result.txt").wstring() + L"\" 2>nul & rmdir \"" + dir.wstring() + L"\" 2>nul\"";
    STARTUPINFOW si{};
    si.cb = sizeof si;
    PROCESS_INFORMATION pi{};
    const std::wstring cmdExe = SystemExe(L"cmd.exe");
    if (CreateProcessW(cmdExe.c_str(), cmd.data(), nullptr, nullptr, FALSE, CREATE_NO_WINDOW, nullptr, L"C:\\", &si, &pi)) {
        CloseHandle(pi.hThread);
        CloseHandle(pi.hProcess);
    }
}

// After a silent removal through a private copy (wWinMain), which waited for
// it: the installed setup's file (this process's own, which the copy could
// only rename aside, to go at the next restart) and the folder, once this
// process has ended. Only those renamed setup files, and the folder only if
// that empties it (1.0.0 bug round, 2026-12-13).
void DropInstalledSetupAfterExit() {
    const fs::path dir = InstallDir();
    std::wstring cmd = L"\"" + SystemExe(L"cmd.exe") + L"\" /d /c \"\"" + SystemExe(L"PING.EXE") +
                       L"\" -n 4 127.0.0.1 >nul & del /f /q \"" + (dir / AR_SETUP_EXE).wstring() + L".old*\" 2>nul & rmdir \"" +
                       dir.wstring() + L"\" 2>nul\"";
    STARTUPINFOW si{};
    si.cb = sizeof si;
    PROCESS_INFORMATION pi{};
    const std::wstring cmdExe = SystemExe(L"cmd.exe");
    if (CreateProcessW(cmdExe.c_str(), cmd.data(), nullptr, nullptr, FALSE, CREATE_NO_WINDOW, nullptr, L"C:\\", &si, &pi)) {
        CloseHandle(pi.hThread);
        CloseHandle(pi.hProcess);
    }
}

// Runs exe with args as administrator (Windows asks "Yes") and waits.
// Returns its exit code; -1 when it could not start, -2 when "No" was pressed.
HWND g_hwnd = nullptr;  // the setup's window, when it has one: Windows' "Yes" belongs to it

int RunElevatedAndWait(const fs::path& exe, const std::wstring& args) {
    SHELLEXECUTEINFOW sei{};
    sei.cbSize = sizeof sei;
    sei.fMask = SEE_MASK_NOCLOSEPROCESS | SEE_MASK_NOASYNC;
    sei.lpVerb = L"runas";
    const std::wstring file = exe.wstring();
    sei.lpFile = file.c_str();
    sei.lpParameters = args.c_str();
    const std::wstring dir = exe.parent_path().wstring();
    sei.lpDirectory = dir.c_str();
    sei.nShow = SW_HIDE;
    sei.hwnd = g_hwnd;
    if (!ShellExecuteExW(&sei)) {
        const DWORD e = GetLastError();
        if (e == ERROR_CANCELLED) return -2;
        Note("could not start " + Utf8(file) + " as administrator", e);
        return -1;
    }
    if (!sei.hProcess) return -1;
    WaitForSingleObject(sei.hProcess, INFINITE);
    DWORD code = 1;
    GetExitCodeProcess(sei.hProcess, &code);
    CloseHandle(sei.hProcess);
    return static_cast<int>(code);
}

// Writing over a file an app holds, deleting one: file_ops.h (the unit tests
// use them too).
using ar::DeleteOrLater;
using ar::WriteReplacing;

// Deletes a folder and what is in it, without ever going through a junction or
// a link into another folder (only the link itself goes).
void RemoveTree(const fs::path& p) {
    const DWORD a = GetFileAttributesW(p.c_str());
    if (a == INVALID_FILE_ATTRIBUTES) return;
    if (a & FILE_ATTRIBUTE_REPARSE_POINT) {
        if (a & FILE_ATTRIBUTE_DIRECTORY) RemoveDirectoryW(p.c_str());
        else DeleteFileW(p.c_str());
        return;
    }
    if (a & FILE_ATTRIBUTE_DIRECTORY) {
        std::vector<fs::path> inside;
        std::error_code ec;
        for (const auto& e : fs::directory_iterator(p, ec)) inside.push_back(e.path());
        for (const fs::path& q : inside) RemoveTree(q);
        RemoveDirectoryW(p.c_str());
    } else {
        SetFileAttributesW(p.c_str(), FILE_ATTRIBUTE_NORMAL);
        DeleteFileW(p.c_str());
    }
}

bool Resource(int id, const void*& data, size_t& size) {
    HRSRC r = FindResourceW(nullptr, MAKEINTRESOURCEW(id), RT_RCDATA);
    if (!r) return false;
    HGLOBAL g = LoadResource(nullptr, r);
    data = g ? LockResource(g) : nullptr;
    size = SizeofResource(nullptr, r);
    return data && size;
}

struct Payload {
    int id;
    const wchar_t* name;
    bool required;
};

// The resource ids match setup_payload.rc (made by CMake).
const Payload kFiles[] = {
    {101, AR_ROUTER_EXE, true},      {102, AR_DRIVER_DLL, true}, {103, AR_GUI_EXE, true},
    {104, AR_CTL_EXE, true},  {106, L"LICENSE.txt", true},             {107, L"README.md", true},
    {108, L"THIRD-PARTY.md", true},  {109, L"Guide.txt", true},  // (the guide: GUIDE.md, plain text)
};

// One request to the router of this Windows session. Never by the old pipe
// name every session shared (up to 0.3.0): any program may hold that name and
// answer there (1.0.0 bug round, 2026-12-13; the owner's two PCs, the only ones
// that had such a router, are past it).
bool RouterCall(const std::string& request, std::string& reply, DWORD timeoutMs) {
    return ar::PipeCall(request, reply, timeoutMs, false, false);
}

// Whether a process is our router: the installed one, or Audio Router's in its
// old folder. The pid comes from whoever answers on the pipe, so it is looked
// at before anything is ended (1.0.0 bug round, 2026-12-13).
bool IsOurRouter(HANDLE proc) {
    wchar_t buf[2 * MAX_PATH];
    DWORD n = 2 * MAX_PATH;
    if (!QueryFullProcessImageNameW(proc, 0, buf, &n)) return false;
    const std::wstring image(buf, n);
    const std::vector<std::wstring> ours = {(InstallDir() / AR_ROUTER_EXE).wstring(),
                                            (OldInstallDir() / L"audio_router.exe").wstring()};
    if (ar::SameProgram(image, ours)) return true;
    std::error_code ec;
    for (const std::wstring& o : ours)
        if (fs::equivalent(image, o, ec)) return true;
    return false;
}

// Asks this session's router to quit and waits until its process has ended
// (it may take a few seconds to let an interface go). One that hangs is ended,
// only when it is our own router (IsOurRouter).
// forUpdate: "quit restart", so the apps on it wait (up to 15 s) for the new
// router instead of going straight to the device and back again; otherwise
// "quit", and they go straight to the device at once.
void StopRouter(bool forUpdate) {
    std::string reply;
    if (!RouterCall("status", reply, 1500)) return;  // not running
    const size_t p = reply.find("pid=");
    const DWORD pid = p == std::string::npos ? 0 : static_cast<DWORD>(std::strtoul(reply.c_str() + p + 4, nullptr, 10));
    HANDLE proc = pid ? OpenProcess(SYNCHRONIZE | PROCESS_TERMINATE | PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid) : nullptr;
    if (proc && !IsOurRouter(proc)) {  // not ours: never ended; its mutex is watched instead
        CloseHandle(proc);
        proc = nullptr;
    }
    RouterCall(forUpdate ? "quit restart" : "quit", reply, 1500);
    if (proc) {
        if (WaitForSingleObject(proc, 15000) == WAIT_TIMEOUT) {
            TerminateProcess(proc, 1);
            WaitForSingleObject(proc, 3000);
        }
        CloseHandle(proc);
        return;
    }
    for (int i = 0; i < 150; ++i) {  // no handle: watch its single-instance mutex instead
        HANDLE m = OpenMutexW(SYNCHRONIZE, FALSE, ar::kRouterMutexName);
        if (!m) {
            // (Another account's administrator may not open it: it is still there, review 2026-12-10.)
            if (GetLastError() != ERROR_ACCESS_DENIED) return;
        } else {
            CloseHandle(m);
        }
        Sleep(100);
    }
}

// Waits (up to ms) until no router of this session is left, so the new one
// starting now is not turned away by the old one's single-instance mutex.
void WaitRouterGone(DWORD ms) {
    for (DWORD waited = 0; waited < ms; waited += 100) {
        HANDLE m = OpenMutexW(SYNCHRONIZE, FALSE, ar::kRouterMutexName);
        if (!m && GetLastError() == ERROR_FILE_NOT_FOUND) return;
        if (m) CloseHandle(m);
        Sleep(100);
    }
}

// A shortcut that opens target, with target's own icon (its first) and its
// folder as the working folder.
bool MakeShortcut(const fs::path& lnk, const fs::path& target) {
    IShellLinkW* sl = nullptr;
    HRESULT hr = CoCreateInstance(CLSID_ShellLink, nullptr, CLSCTX_INPROC_SERVER, IID_IShellLinkW, reinterpret_cast<void**>(&sl));
    if (FAILED(hr)) {
        Note("could not make the icon " + Utf8(lnk.wstring()), static_cast<unsigned long>(hr));
        return false;
    }
    sl->SetPath(target.c_str());
    sl->SetWorkingDirectory(target.parent_path().c_str());
    sl->SetIconLocation(target.c_str(), 0);
    sl->SetDescription(L"Starts Hovercraft Audio and opens its window: cables between your music apps and the sound device");
    IPersistFile* pf = nullptr;
    hr = sl->QueryInterface(IID_IPersistFile, reinterpret_cast<void**>(&pf));
    if (SUCCEEDED(hr)) {
        hr = pf->Save(lnk.c_str(), TRUE);
        pf->Release();
    }
    sl->Release();
    if (FAILED(hr)) Note("could not make the icon " + Utf8(lnk.wstring()), static_cast<unsigned long>(hr));
    return SUCCEEDED(hr);
}

// ---------------------------------------------------------------------------
// Install and remove. Each comes in two parts:
//   the machine part (Program Files, the driver, the sign-in entry, the Apps
//   list, the icons on the desktop and in the Start menu) runs as
//   administrator, from a private copy;
//   the user part (the choices in %LOCALAPPDATA%\Hovercraft Audio, after an
//   update starting the router again) runs as the
//   signed-in user, so it lands in that user's own folders.

struct Choices {
    int device = 0;  // 0: Windows sound, 1..: ASIO driver n-1
    // Start with Windows: off unless ticked (owner, 2026-12-10). It can be
    // turned on or off later by the icon by the clock or in the window.
    bool autostart = false;
    bool keepSettings = true;  // when removing
    // The computer's microphone into the apps' inputs: off on a new install,
    // otherwise as the device.txt there was says (1.0.0 bug round, 2026-12-13:
    // it was on for every new install, with no switch).
    bool capture = false;
    bool updates = true;       // look for updates once a week (update.txt)
    bool keep = false;         // an update (/update): the user's files stay as they are
};

std::vector<std::string> g_steps;  // what was done, shown on the last page
bool g_routerStarted = false;      // the router was started again at the end

void Step(const std::string& s) { g_steps.push_back(s); }

// Said where a file could not be written or is missing (1.0.0 bug round, 2026-12-13).
const char* kAntivirus = " (an antivirus may have blocked it)";

// The steps on a page, each a bullet whose text wraps inside the window (a
// long one ran off its right edge: studio PC, 2026-12-12).
void ShowSteps() {
    for (const std::string& s : g_steps) {
        ImGui::Bullet();
        ImGui::TextWrapped("%s", s.c_str());
    }
}

// Installed with updates off for every user (a deployment's /noupdates): the
// router then starts with them off, until a user turns them on.
fs::path UpdatesOffMarker() { return InstallDir() / L"updates-off.txt"; }

// Whether this user's router looks for updates: update.txt's on=0 / on=1 if it
// says, else on unless they were turned off for every user.
bool UpdatesOn() {
    std::ifstream f(UserDir() / L"update.txt", std::ios::binary);
    std::string line;
    while (std::getline(f, line)) {
        while (!line.empty() && (line.back() == '\r' || line.back() == ' ')) line.pop_back();
        if (line == "on=0") return false;
        if (line == "on=1") return true;
    }
    std::error_code ec;
    return !fs::exists(UpdatesOffMarker(), ec);
}

// For every user (only an administrator, or a deployment tool, may): the marker.
void SetUpdatesForEveryone(bool on) {
    std::error_code ec;
    if (on) {
        fs::remove(UpdatesOffMarker(), ec);
    } else {
        std::ofstream f(UpdatesOffMarker(), std::ios::binary | std::ios::trunc);
        f << "Hovercraft Audio was installed with updates off for every user. A user's own choice in the Update panel still counts.\n";
    }
}

// The cable window holds its program open: it is asked to close before the
// programs are put in place (the setup offers to open it again at the end).
void CloseWindows() {
    for (int i = 0; i < 20; ++i) {
        HWND w = FindWindowW(AR_ID_W L"Gui", nullptr);
        if (!w) return;
        PostMessageW(w, WM_CLOSE, 0, 0);
        Sleep(150);
    }
}

// The program was called Audio Router up to 0.2.8 (renamed by the owner,
// 2026-12-12; an older, unrelated program has that name). Its install is ours
// only when its router says "Samz Paul" in its Properties.
fs::path OldInstallDir() { return KnownFolder(FOLDERID_ProgramFiles) / AR_OLD_NAME_W; }

bool OurOldInstall() {
    const fs::path exe = OldInstallDir() / L"audio_router.exe";
    DWORD unused = 0;
    const DWORD size = GetFileVersionInfoSizeW(exe.c_str(), &unused);
    if (!size) return false;
    std::vector<unsigned char> info(size);
    if (!GetFileVersionInfoW(exe.c_str(), 0, size, info.data())) return false;
    wchar_t* company = nullptr;
    UINT len = 0;
    return VerQueryValueW(info.data(), L"\\StringFileInfo\\040904b0\\CompanyName", reinterpret_cast<void**>(&company), &len) &&
           company && std::wstring(company) == L"Samz Paul";
}

// Where a shortcut leads (empty if it cannot be read).
fs::path ShortcutTarget(const fs::path& lnk) {
    fs::path target;
    IShellLinkW* sl = nullptr;
    if (FAILED(CoCreateInstance(CLSID_ShellLink, nullptr, CLSCTX_INPROC_SERVER, IID_IShellLinkW, reinterpret_cast<void**>(&sl))))
        return target;
    IPersistFile* pf = nullptr;
    if (SUCCEEDED(sl->QueryInterface(IID_IPersistFile, reinterpret_cast<void**>(&pf)))) {
        wchar_t path[MAX_PATH] = {};
        if (SUCCEEDED(pf->Load(lnk.c_str(), STGM_READ)) && SUCCEEDED(sl->GetPath(path, MAX_PATH, nullptr, 0))) target = path;
        pf->Release();
    }
    sl->Release();
    return target;
}

bool Inside(const fs::path& p, const fs::path& dir) {
    std::wstring a = p.wstring(), b = dir.wstring();
    for (auto* s : {&a, &b})
        for (wchar_t& c : *s) c = c == L'/' ? L'\\' : static_cast<wchar_t>(towlower(c));
    if (!b.empty() && b.back() != L'\\') b += L'\\';
    return a.rfind(b, 0) == 0;
}

// Audio Router's install goes, once Hovercraft Audio is in its place: only
// its own files (the programs, licence, readme, its updates-off marker, the
// setups its Update kept, leftovers of files an app held), the folder if that
// empties it, and its icons only when they open a program in that folder. A
// file still held (the old driver inside Live, or this very setup when it runs
// from that folder: a 0-byte uninstaller came from that, review 2026-12-12)
// goes at the next restart. "Updates off for every user" carries over.
// Windows' Apps-list and sign-in entries are the same ones, already updated;
// the driver dropped its old name when it registered. Returns whether there
// was an old install.
bool RemoveOldInstall() {
    std::error_code ec;
    const fs::path old = OldInstallDir();
    if (old.empty() || fs::equivalent(old, InstallDir(), ec)) return false;
    // Empty folders an earlier update from Audio Router left (its setup ran from
    // updates\ in there until it ended: studio PC, 2026-12-12). Only empty ones.
    RemoveDirectoryW((old / L"updates").c_str());
    RemoveDirectoryW(old.c_str());
    if (!OurOldInstall()) return false;
    if (fs::exists(old / L"updates-off.txt", ec)) SetUpdatesForEveryone(false);
    const fs::path self = SelfPath();
    auto drop = [&](const fs::path& f) {
        if (fs::equivalent(f, self, ec)) MoveFileExW(f.c_str(), nullptr, MOVEFILE_DELAY_UNTIL_REBOOT);
        else ar::DeleteOrLater(f);
    };
    for (const wchar_t* f : ar::kOldFiles) drop(old / f);
    for (const wchar_t* f : {L"LICENSE.txt", L"README.md", L"THIRD-PARTY.md", L"updates-off.txt"}) drop(old / f);
    for (const fs::path& d : {old, old / L"updates"}) {
        std::vector<fs::path> files;
        for (const auto& e : fs::directory_iterator(d, ec))
            if (e.is_regular_file(ec)) files.push_back(e.path());
        for (const fs::path& f : files) {
            const std::wstring n = f.filename().wstring();
            if (n.rfind(L"AudioRouter-Setup-", 0) == 0 || n.rfind(L"HovercraftAudio-Setup-", 0) == 0 ||
                n.find(L".old") != std::wstring::npos)
                drop(f);
        }
    }
    // A folder not empty yet (a file of ours goes at the next restart) is
    // deleted at the restart too, after its files: Windows does those in the
    // order given (1.0.0 bug round, 2026-12-13: an empty "Audio Router" stayed
    // after the restart). One that holds files of others stays then.
    for (const fs::path& d : {old / L"updates", old})
        if (fs::exists(d, ec) && !RemoveDirectoryW(d.c_str())) MoveFileExW(d.c_str(), nullptr, MOVEFILE_DELAY_UNTIL_REBOOT);
    for (const fs::path& lnk : {KnownFolder(FOLDERID_CommonPrograms) / (std::wstring(AR_OLD_NAME_W) + L".lnk"),
                                KnownFolder(FOLDERID_PublicDesktop) / (std::wstring(AR_OLD_NAME_W) + L".lnk")}) {
        if (!fs::exists(lnk, ec) || !Inside(ShortcutTarget(lnk), old)) continue;
        fs::remove(lnk, ec);
        // The desktop shows a removed icon until it is told (laptop, 2026-12-12:
        // "Audio Router" stayed on the desktop after the update, its file gone).
        SHChangeNotify(SHCNE_DELETE, SHCNF_PATHW, lnk.c_str(), nullptr);
        SHChangeNotify(SHCNE_UPDATEDIR, SHCNF_PATHW, lnk.parent_path().c_str(), nullptr);
    }
    return true;
}

// Our entry under HKLM\SOFTWARE\ASIO by that name: it names our class id.
bool AsioEntryIsOurs(const wchar_t* name) {
    wchar_t text[64] = {};
    DWORD size = sizeof text;
    const std::wstring key = std::wstring(L"SOFTWARE\\ASIO\\") + name;
    if (RegGetValueW(HKEY_LOCAL_MACHINE, key.c_str(), L"CLSID", RRF_RT_REG_SZ, nullptr, text, &size) != ERROR_SUCCESS)
        return false;
    return _wcsicmp(text, AR_CLSID_TEXT) == 0;
}

bool MachineInstall(bool update, std::string& err) {
    std::error_code ec;
    const fs::path dir = InstallDir();
    CloseWindows();
    StopRouter(update);
    fs::create_directories(dir, ec);
    // This setup goes first, for removing it later from Windows' Apps list: the
    // Apps-list entry then always leads to it, whatever fails later.
    const fs::path setupCopy = dir / AR_SETUP_EXE;
    if (!fs::equivalent(SelfPath(), setupCopy, ec)) {
        std::vector<char> bytes;
        if (!ar::ReadWholeFile(SelfPath().wstring(), bytes) || bytes.empty()) {
            const DWORD e = GetLastError();
            err = "could not read this setup file (" + Utf8(SelfPath().wstring()) + ")" + (e ? ": " + ErrorText(e) : "") + kAntivirus;
            return false;
        }
        if (!WriteReplacing(setupCopy, bytes.data(), bytes.size(), err)) {
            err += kAntivirus;
            return false;
        }
    }
    const std::wstring setupCmd = L"\"" + setupCopy.wstring() + L"\" /uninstall";
    // (The version is written further down, once the programs are in place:
    // up to 1.2.0 it was written here, and after an update that failed on a
    // file the Apps list already said the new version: audit of 1.2.0, SET-3.)
    SetString(HKEY_LOCAL_MACHINE, kUninstallKey, L"DisplayName", AR_NAME_W);
    SetString(HKEY_LOCAL_MACHINE, kUninstallKey, L"Publisher", L"Samz Paul");
    SetString(HKEY_LOCAL_MACHINE, kUninstallKey, L"DisplayIcon", (dir / AR_ROUTER_EXE).wstring() + L",0");
    SetString(HKEY_LOCAL_MACHINE, kUninstallKey, L"InstallLocation", dir.wstring());
    SetString(HKEY_LOCAL_MACHINE, kUninstallKey, L"UninstallString", setupCmd);
    SetDword(HKEY_LOCAL_MACHINE, kUninstallKey, L"NoModify", 1);
    SetDword(HKEY_LOCAL_MACHINE, kUninstallKey, L"NoRepair", 1);
    for (const Payload& p : kFiles) {
        const void* data;
        size_t size;
        if (!Resource(p.id, data, size)) {
            if (p.required) {
                err = "this setup file is incomplete (" + Utf8(p.name) + " missing)";
                return false;
            }
            continue;
        }
        if (!WriteReplacing(dir / p.name, data, size, err)) {
            err += kAntivirus;
            return false;
        }
    }
    // Every program is there now: one an antivirus took away right after it was
    // written is named here, not later as a driver that does not register.
    for (const Payload& p : kFiles) {
        if (!p.required || GetFileAttributesW((dir / p.name).c_str()) != INVALID_FILE_ATTRIBUTES) continue;
        err = Utf8(p.name) + " is missing in " + Utf8(dir.wstring()) + " after it was written: " + ErrorText(GetLastError()) +
              kAntivirus;
        return false;
    }
    // Only now does the Apps list say this version: it is also what the next
    // setup reads as the version installed (InstalledVersion).
    SetString(HKEY_LOCAL_MACHINE, kUninstallKey, L"DisplayVersion", AR_WIDEN(AR_VERSION_TEXT));
    std::uintmax_t bytes = 0;
    for (const auto& e : fs::directory_iterator(dir, ec))
        if (e.is_regular_file(ec)) bytes += e.file_size(ec);
    SetDword(HKEY_LOCAL_MACHINE, kUninstallKey, L"EstimatedSize", static_cast<DWORD>(bytes / 1024));
    Step("Programs copied to " + Utf8(dir.wstring()));

    // The driver: Windows' list of ASIO drivers, where every app finds it.
    // Its own folder and System32 only, when it loads what it needs.
    HMODULE drv = LoadLibraryExW((dir / AR_DRIVER_DLL).c_str(), nullptr,
                                 LOAD_LIBRARY_SEARCH_DLL_LOAD_DIR | LOAD_LIBRARY_SEARCH_SYSTEM32);
    // (Why not, for the log: Windows' error when it does not load, else what
    // its DllRegisterServer answered: audit of 1.2.0, SET-8.)
    unsigned long why = drv ? 0 : GetLastError();
    using RegFn = HRESULT(STDAPICALLTYPE*)();
    RegFn reg = drv ? reinterpret_cast<RegFn>(reinterpret_cast<void*>(GetProcAddress(drv, "DllRegisterServer"))) : nullptr;
    if (drv && !reg) why = GetLastError();
    const HRESULT hr = reg ? reg() : E_FAIL;
    if (reg && FAILED(hr)) why = static_cast<unsigned long>(hr);
    const bool registered = reg && SUCCEEDED(hr);
    if (drv) FreeLibrary(drv);
    if (!registered) {
        err = fs::exists(dir / AR_DRIVER_DLL, ec) ? "the driver could not be registered: " + ErrorText(why)
                                                  : "the driver (" + Utf8(AR_DRIVER_DLL) + ") is missing" + kAntivirus;
        return false;
    }
    Step("ASIO driver \"" AR_DRIVER_NAME "\" registered");

    // Start at sign-in, only for each user who has said yes to it (autostart.txt;
    // without one the router ends at once).
    SetString(HKEY_LOCAL_MACHINE, kRunKey, AR_ID_W, L"\"" + (dir / AR_ROUTER_EXE).wstring() + L"\" --tray --autostart");
    // The icons that start Hovercraft Audio: both open the window, which starts the
    // router when none runs (owner, 2026-12-10). The desktop one is on every
    // user's desktop (an update puts it back if it was deleted).
    const fs::path gui = dir / AR_GUI_EXE;
    const bool menu = MakeShortcut(ShortcutPath(), gui);
    const bool desk = MakeShortcut(DesktopShortcutPath(), gui);
    // Windows keeps the icons it has shown: after the update from 1.0.0 the
    // desktop icon stayed the old picture while the one by the clock was new
    // (owner, studio PC, 2026-12-22). Tell it the shortcuts and the program
    // changed, and to draw its icons again (what installers do for this).
    for (const fs::path& f : {ShortcutPath(), DesktopShortcutPath(), gui})
        SHChangeNotify(SHCNE_UPDATEITEM, SHCNF_PATHW, f.c_str(), nullptr);
    SHChangeNotify(SHCNE_ASSOCCHANGED, SHCNF_IDLIST | SHCNF_FLUSH, nullptr, nullptr);
    Step(menu && desk ? "In Windows' Apps list; its icon \"" AR_NAME "\" on the desktop and in the Start menu"
         : menu       ? "In Windows' Apps list and the Start menu (the desktop icon could not be made)"
         : desk       ? "In Windows' Apps list and on the desktop (the Start menu icon could not be made)"
                      : "In Windows' Apps list (the icons on the desktop and in the Start menu could not be made)");
    // Only now that Hovercraft Audio is whole: Audio Router (its old name) goes.
    if (RemoveOldInstall()) {
        Step("Audio Router (its old name) taken away: Hovercraft Audio is in its place");
        Step("In Live and other apps that remember the driver by its name, choose the ASIO driver \"" AR_DRIVER_NAME
             "\" once (it was \"" AR_OLD_NAME "\"); VirtualDJ finds it by itself");
    }
    return true;
}

// One of the user's small files (autostart.txt, device.txt, update.txt),
// written whole. One that cannot be written is noted in the log with Windows'
// error number (audit of 1.2.0, SET-8).
void WriteUserFile(const wchar_t* name, const std::string& text) {
    const fs::path file = UserDir() / name;
    DWORD e = 0;
    if (!ar::WriteWholeFile(file, text.data(), text.size(), e)) Note("could not write " + Utf8(file.wstring()), e);
}

// restartRouter: an update, or the setup run again over an install, and a
// router was running before the setup stopped it: it is started again
// (1.0.0 bug round, 2026-12-13: run again, it was left stopped). Otherwise the
// router is left off; it starts from its icon (owner, 2026-12-10).
bool UserInstall(const Choices& ch, const std::vector<std::wstring>& drivers, bool restartRouter) {
    std::error_code ec;
    if (IsSystem()) {  // an install by a deployment tool: no user here
        // /noupdates holds for every user's router (review, 2026-12-10: it was lost here).
        if (!ch.keep) SetUpdatesForEveryone(ch.updates);
        Step(std::string("No user signed in here: each user chooses the device in Hovercraft Audio's window") +
             (ch.updates ? "" : "; updates off for every user"));
        return true;
    }
    fs::create_directories(UserDir(), ec);
    if (ar::TakeOldState(UserDir().wstring())) Step("Your choices, cables and presets moved over from Audio Router");
    if (ch.keep) {
        // An update: the router's own files already hold the user's choices
        // (review, 2026-12-10: they were written again from a snapshot).
        Step("Kept: the sound device, Start with Windows, updates, every cable and preset");
    } else {
        WriteUserFile(L"autostart.txt", ch.autostart ? "1\n" : "0\n");
        {
            // The device and the microphone as chosen here; what the setup does
            // not ask about stays as it is in the device.txt there was: the
            // sample rate and buffer chosen in the window's Settings (audit of
            // 1.2.0, RTR-9: the setup run again over an install dropped them).
            std::vector<char> was;
            ar::ReadWholeFile((UserDir() / L"device.txt").wstring(), was);
            const bool asio = ch.device > 0 && ch.device <= static_cast<int>(drivers.size());
            WriteUserFile(L"device.txt", ar::MergeDeviceText(std::string(was.begin(), was.end()), asio ? "asio" : "wasapi",
                                                             asio ? Utf8(drivers[ch.device - 1]) : std::string(), ch.capture));
        }
        Step(std::string("Sound device: ") + (ch.device > 0 ? Utf8(drivers[ch.device - 1]) + " (ASIO)" : "Windows sound") +
             (ch.autostart ? "; starts with Windows" : "; starts from its icon (not with Windows)"));
        // Updates: the router's update.txt. Off keeps nothing; on, the router
        // makes the install's number at its first look. Left alone when unchanged.
        // A silent install by an administrator sets it for every user as well.
        if (IsElevated()) SetUpdatesForEveryone(ch.updates);
        if (ch.updates != UpdatesOn()) WriteUserFile(L"update.txt", ch.updates ? "on=1\n" : "on=0\n");
        Step(ch.updates ? "Looks for updates once a week" : "Does not look for updates");
    }

    if (!restartRouter) {
        if (ch.keep) Step("Hovercraft Audio was not running, so it was not started");
        return true;
    }
    // The router again, with its icon by the clock: as it ran before (as
    // administrator after /keep-admin; otherwise as the signed-in user, by way
    // of their own desktop when this setup runs as administrator).
    const fs::path router = InstallDir() / AR_ROUTER_EXE;
    WaitRouterGone(15000);  // (the old one may still be letting the interface go)
    const bool started = StartRouterAgain(router);
    g_routerStarted = started;
    if (started) Step("Hovercraft Audio started again (its icon is by the clock)");
    else Step("Hovercraft Audio could not be started again: start it from its icon on the desktop or in the Start menu");
    return true;
}

bool MachineUninstall(std::string& err) {
    std::error_code ec;
    const fs::path dir = InstallDir();
    // The window first (it would start the router again), as an install does
    // (1.0.0 bug round, 2026-12-13: it stayed open after removing).
    CloseWindows();
    StopRouter(false);
    // Our entries only (another product may use a name alike): checked by class id.
    // (One that is there and cannot be taken away is noted in the log with
    // Windows' error number: audit of 1.2.0, SET-8.)
    auto dropKey = [](const wchar_t* key) {
        const LSTATUS s = RegDeleteTreeW(HKEY_LOCAL_MACHINE, key);
        if (s != ERROR_SUCCESS && s != ERROR_FILE_NOT_FOUND)
            Note("registry: could not delete " + Utf8(key), static_cast<unsigned long>(s));
    };
    if (AsioEntryIsOurs(AR_DRIVER_NAME_W)) dropKey(L"SOFTWARE\\ASIO\\" AR_DRIVER_NAME_W);
    if (AsioEntryIsOurs(AR_OLD_NAME_W)) dropKey(L"SOFTWARE\\ASIO\\" AR_OLD_NAME_W);
    dropKey(L"SOFTWARE\\Classes\\CLSID\\" AR_CLSID_TEXT);
    RemoveOldInstall();  // Audio Router's leftovers, if any
    Step("ASIO driver removed from Windows' list");
    HKEY run;
    if (RegOpenKeyExW(HKEY_LOCAL_MACHINE, kRunKey, 0, KEY_SET_VALUE, &run) == ERROR_SUCCESS) {
        RegDeleteValueW(run, AR_ID_W);
        RegCloseKey(run);
    }
    dropKey(kUninstallKey);
    for (const fs::path& lnk : {ShortcutPath(), DesktopShortcutPath()}) {
        if (!fs::remove(lnk, ec)) continue;
        // The desktop shows a removed icon until it is told, as for Audio
        // Router's old icon (1.0.0 bug round, 2026-12-13).
        SHChangeNotify(SHCNE_DELETE, SHCNF_PATHW, lnk.c_str(), nullptr);
        SHChangeNotify(SHCNE_UPDATEDIR, SHCNF_PATHW, lnk.parent_path().c_str(), nullptr);
    }
    // The programs. Nothing runs from that folder now (this runs from a private
    // copy): what an app still holds (the driver inside Live) goes at the next restart.
    bool later = false;
    std::vector<fs::path> files;
    for (const auto& e : fs::directory_iterator(dir, ec)) files.push_back(e.path());
    for (const fs::path& p : files) {
        bool renamed = false;  // (only renamed, to go at the restart: said so below, 1.0.0 bug round)
        if (fs::is_directory(p, ec)) RemoveTree(p);
        else if (!DeleteOrLater(p, &renamed)) {
            Note("could not delete " + Utf8(p.wstring()), GetLastError());
            later = true;
        }
        if (renamed || fs::exists(p, ec)) later = true;
    }
    if (fs::exists(dir, ec) && !RemoveDirectoryW(dir.c_str())) {
        MoveFileExW(dir.c_str(), nullptr, MOVEFILE_DELAY_UNTIL_REBOOT);
        later = true;
    }
    Step(later ? "Programs removed from " + Utf8(dir.wstring()) + " (what an app still held goes at the next restart)"
               : "Programs removed from " + Utf8(dir.wstring()));
    (void)err;
    return true;
}

void UserUninstall(const Choices& ch) {
    if (IsSystem()) return;
    if (!ch.keepSettings) {
        RemoveTree(UserDir());
        // Audio Router's folder (its old name) too, when it is ours.
        const fs::path oldUser = KnownFolder(FOLDERID_LocalAppData) / AR_OLD_STATE_FOLDER;
        std::error_code ec;
        const bool oldOurs = fs::exists(oldUser / L"device.txt", ec) || fs::exists(oldUser / ar::kMovedMarker, ec);
        if (oldOurs) RemoveTree(oldUser);
        // Said as it is: a file an open app holds stays (1.0.0 bug round, 2026-12-13).
        std::string left;
        if (fs::exists(UserDir(), ec)) left = Utf8(UserDir().wstring());
        if (oldOurs && fs::exists(oldUser, ec)) left += (left.empty() ? "" : " and ") + Utf8(oldUser.wstring());
        if (left.empty()) Step("Your routes, presets and settings deleted");
        else Step("Your routes, presets and settings deleted, except files an open app still holds: they are in " + left +
                  ". Delete that folder once the app is closed.");
    } else {
        Step("Your routes, presets, chosen device and settings kept in " + Utf8(UserDir().wstring()));
    }
}

// The machine part as administrator: here if this setup already is one, else
// from a private copy that Windows asks "Yes" for. Its steps come back
// through a result file. update: an update (/update), which stops the router
// with "quit restart".
const char* kMachineBusy = "another Hovercraft Audio setup is making changes now: nothing was changed. Try again once it is done.";

bool MachinePart(bool uninstall, bool update, std::string& err) {
    if (IsElevated()) {
        HANDLE busy = TakeMutex(AR_SETUP_MACHINE_MUTEX_W, 60000);  // (1.0.0 bug round, 2026-12-13)
        if (!busy) {
            err = kMachineBusy;
            return false;
        }
        const bool ok = uninstall ? MachineUninstall(err) : MachineInstall(update, err);
        ReleaseTakenMutex(busy);
        return ok;
    }
    const fs::path copy = TempCopy();
    if (copy.empty()) {
        err = "could not make a copy of the setup in the TEMP folder";
        return false;
    }
    const fs::path result = copy.parent_path() / L"result.txt";
    const int code = RunElevatedAndWait(copy, std::wstring(uninstall ? L"/machine-uninstall" : L"/machine-install") +
                                                  (update && !uninstall ? L" /update" : L"") + L" \"/result=" +
                                                  result.wstring() + L"\"");
    std::ifstream in(result, std::ios::binary);
    std::string line;
    while (std::getline(in, line)) {
        while (!line.empty() && line.back() == '\r') line.pop_back();
        if (line.rfind("step ", 0) == 0) Step(line.substr(5));
        else if (line.rfind("note ", 0) == 0) g_notes.push_back(line.substr(5));  // (for the log)
        else if (line.rfind("error ", 0) == 0) err = line.substr(6);
    }
    in.close();
    DeleteFolderAfterExit(copy.parent_path());
    if (code == -2) {
        err = "Windows was not allowed to make the changes (\"No\" was pressed): nothing was changed.";
        return false;
    }
    if (code != 0 && err.empty()) err = code == -1 ? "the part that needs administrator rights could not start" : "it did not finish";
    return code == 0;
}

// The worker that runs as administrator (/machine-install [/update], /machine-uninstall).
int MachineWorker(bool uninstall, bool update, const fs::path& result) {
    std::string err;
    // Not the setup's own mutex (the setup that started this copy holds it):
    // the one for the part that makes changes (1.0.0 bug round, 2026-12-13).
    HANDLE busy = TakeMutex(AR_SETUP_MACHINE_MUTEX_W, 60000);
    bool ok = false;
    if (!busy) err = kMachineBusy;
    else ok = uninstall ? MachineUninstall(err) : MachineInstall(update, err);
    ReleaseTakenMutex(busy);
    std::ofstream out(result, std::ios::binary | std::ios::trunc);
    for (const std::string& s : g_steps) out << "step " << s << "\n";
    for (const std::string& s : g_notes) out << "note " << s << "\n";
    if (!ok) out << "error " << err << "\n";
    return ok ? 0 : 1;
}

bool InstallAll(const Choices& ch, const std::vector<std::wstring>& drivers, std::string& err) {
    // Whether a router runs now, before the machine part stops it: only then is
    // it started again afterwards (an update, the setup run again, or a
    // failure). A new install never starts it: Hovercraft Audio starts from its
    // icon (owner, 2026-12-10).
    std::string reply;
    const bool wasRunning = !IsSystem() && RouterCall("status", reply, 1500);
    // Run again over an install whose router ran (not only /update): it is
    // stopped as for an update (the apps wait for it) and started again after
    // (1.0.0 bug round, 2026-12-13: it was left stopped). Start with Windows
    // still starts unticked on every install (owner, 2026-12-10).
    if (!MachinePart(false, ch.keep || wasRunning, err)) {
        // The machine part may have stopped the router before it failed: the
        // installed one is started again, as it was (review, 2026-12-10: a
        // failed update left it stopped).
        const fs::path router = InstallDir() / AR_ROUTER_EXE;
        std::error_code ec;
        if (wasRunning && fs::exists(router, ec) && !RouterCall("status", reply, 1500)) {
            WaitRouterGone(15000);
            if (StartRouterAgain(router))
                Step("Hovercraft Audio started again, as it was before");
        }
        return false;
    }
    return UserInstall(ch, drivers, wasRunning);
}

bool UninstallAll(const Choices& ch, std::string& err) {
    if (!MachinePart(true, false, err)) return false;
    UserUninstall(ch);
    return true;
}

// ---------------------------------------------------------------------------
// The window

const unsigned kBg = 0x232323, kAccent = 0xf8b6d3, kOnAccent = 0x2e1a26, kLit = 0x48e4f6, kText = 0xe8eef2,
               kLabel = 0xc4ccd4, kHint = 0xa4a8b4, kWell = 0x16161c, kBlock = 0x2c2c34, kMuted = 0x4a4a56;

ImVec4 Col(unsigned rgb, float a = 1.0f) {
    return ImVec4(((rgb >> 16) & 0xff) / 255.0f, ((rgb >> 8) & 0xff) / 255.0f, (rgb & 0xff) / 255.0f, a);
}

void Style() {
    ImGuiStyle& s = ImGui::GetStyle();
    ImVec4* c = s.Colors;
    c[ImGuiCol_WindowBg] = Col(kBg);
    c[ImGuiCol_ChildBg] = Col(kBg);
    c[ImGuiCol_PopupBg] = Col(kBlock);
    c[ImGuiCol_Border] = Col(kMuted);
    c[ImGuiCol_Text] = Col(kText);
    c[ImGuiCol_TextDisabled] = Col(kHint);
    c[ImGuiCol_FrameBg] = Col(kWell);
    c[ImGuiCol_FrameBgHovered] = Col(kBlock);
    c[ImGuiCol_FrameBgActive] = Col(kBlock);
    c[ImGuiCol_CheckMark] = Col(kAccent);
    c[ImGuiCol_Button] = Col(kBg);
    c[ImGuiCol_ButtonHovered] = Col(kBlock);
    c[ImGuiCol_ButtonActive] = Col(kAccent, 0.35f);
    c[ImGuiCol_Header] = Col(kAccent, 0.25f);
    c[ImGuiCol_HeaderHovered] = Col(kAccent, 0.35f);
    c[ImGuiCol_HeaderActive] = Col(kAccent, 0.45f);
    c[ImGuiCol_Separator] = Col(kMuted);
    s.WindowRounding = 0.0f;
    s.FrameRounding = 5.0f;
    s.FrameBorderSize = 1.0f;
    s.WindowPadding = ImVec2(22, 18);
    s.ItemSpacing = ImVec2(10, 9);
}

bool Pill(const char* label, bool on, bool enabled = true) {
    ImGui::BeginDisabled(!enabled);
    ImGui::PushStyleColor(ImGuiCol_Button, on ? Col(kAccent) : Col(kBg));
    ImGui::PushStyleColor(ImGuiCol_ButtonHovered, on ? Col(kAccent, 0.85f) : Col(kBlock));
    ImGui::PushStyleColor(ImGuiCol_Text, on ? Col(kOnAccent) : Col(kText));
    ImGui::PushStyleColor(ImGuiCol_Border, on ? Col(kAccent) : Col(kMuted));
    const bool pressed = ImGui::Button(label, ImVec2(0, 0));
    ImGui::PopStyleColor(4);
    ImGui::EndDisabled();
    return pressed;
}

enum class Page { Welcome, Options, Working, Done, Failed, ConfirmRemove };

struct App {
    bool uninstall = false;
    bool update = false;  // /update: no pages to go through, every choice kept
    int code = 3;         // the exit code: 0 done, 1 failed, 3 closed before it was done
    Page page = Page::Welcome;
    Choices ch;
    std::vector<std::wstring> drivers;
    bool installed = false;
    // The version installed now ("" when not known) and what this setup is to
    // it; goBack: the older version was chosen on the first page (audit of
    // 1.2.0, GAP-2).
    std::string installedVersion;
    ar::OverInstall over = ar::OverInstall::New;
    bool goBack = false;
    bool fromOldName = false;  // Audio Router (0.2.x, its old name) is installed here
    std::string error;
    ImFont* big = nullptr;
    bool quit = false;
};

void Hint(const char* t) {
    ImGui::PushStyleColor(ImGuiCol_Text, Col(kHint));
    ImGui::TextWrapped("%s", t);
    ImGui::PopStyleColor();
}

void Title(App& a, const char* t) {
    if (a.big) ImGui::PushFont(a.big, 26.0f);
    ImGui::TextColored(Col(0xbad8e4), "%s", t);
    if (a.big) ImGui::PopFont();
    ImGui::Spacing();
}

void Bottom(float h) {
    const float y = ImGui::GetWindowHeight() - h - ImGui::GetStyle().WindowPadding.y;
    if (ImGui::GetCursorPosY() < y) ImGui::SetCursorPosY(y);
    ImGui::Separator();
}

void Frame(App& a) {
    const ImGuiViewport* vp = ImGui::GetMainViewport();
    ImGui::SetNextWindowPos(vp->WorkPos);
    ImGui::SetNextWindowSize(vp->WorkSize);
    ImGui::Begin("setup", nullptr, ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoSavedSettings);
    const float btnH = ImGui::GetFrameHeightWithSpacing() + 12.0f;

    switch (a.page) {
        case Page::Welcome: {
            // "Update" only when this setup is the newer one: an older setup
            // said it too, and put the old programs back (audit of 1.2.0, GAP-2).
            const bool older = a.over == ar::OverInstall::Older, again = a.over == ar::OverInstall::Again;
            Title(a, older           ? "Hovercraft Audio " AR_VERSION_TEXT
                     : a.fromOldName ? "Audio Router becomes Hovercraft Audio " AR_VERSION_TEXT
                     : again         ? "Install Hovercraft Audio " AR_VERSION_TEXT " again"
                     : a.installed   ? "Update Hovercraft Audio " AR_VERSION_TEXT
                                     : "Hovercraft Audio " AR_VERSION_TEXT);
            // ("64-bit": the driver is for 64-bit apps only, 1.0.0 bug round, 2026-12-13.)
            ImGui::TextWrapped(
                "A free ASIO driver and audio router for Windows. Several music apps (Ableton Live, VirtualDJ, "
                "any 64-bit ASIO app) open the driver \"Hovercraft\" at the same time, each with 32 inputs and 32 "
                "outputs, and cables in its window send any channel anywhere.");
            ImGui::Spacing();
            ImGui::TextWrapped(
                "Underneath, Hovercraft Audio plays through the computer's own sound, or through an interface's own "
                "ASIO driver (Focusrite, ASIO4ALL, ...): then it takes that driver's sample rate and buffer size, "
                "and every app runs at them. Its window's Settings choose another sample rate or buffer. Windows "
                "sound is always shared, so other programs keep playing.");
            ImGui::Spacing();
            ImGui::TextColored(Col(kHint), "Free software under the GNU General Public License version 3.");
            ImGui::TextColored(Col(kHint), "ASIO is a registered trademark of Steinberg Media Technologies GmbH.");
            if (older) {
                // The older version goes back only when that is ticked here.
                ImGui::Spacing();
                ImGui::PushStyleColor(ImGuiCol_Text, Col(kAccent));
                ImGui::TextWrapped("A newer version is installed: Hovercraft Audio %s. This setup is the older " AR_VERSION_TEXT
                                   ", and installing it puts the older version back.",
                                   a.installedVersion.c_str());
                ImGui::PopStyleColor();
                ImGui::Checkbox("Go back to the older version " AR_VERSION_TEXT, &a.goBack);
            } else if (again) {
                ImGui::Spacing();
                ImGui::TextColored(Col(kLit), "Hovercraft Audio " AR_VERSION_TEXT " is installed already: this installs it again.");
            } else if (a.installed) {
                ImGui::Spacing();
                ImGui::TextColored(Col(kLit), a.fromOldName ? "Audio Router is installed: Hovercraft Audio (its new name) takes its "
                                                              "place, keeping every choice. In Live, choose the driver \"" AR_DRIVER_NAME
                                                              "\" once."
                                                            : "Hovercraft Audio is installed already: this puts the new version in its place.");
            }
            Bottom(btnH);
            if (Pill("Next", true, !older || a.goBack)) a.page = Page::Options;
            ImGui::SameLine();
            if (Pill("Cancel", false)) {
                a.code = 3;
                a.quit = true;
            }
            break;
        }
        case Page::Options: {
            Title(a, "Choose");
            ImGui::TextColored(Col(kLabel), "What Hovercraft Audio plays through");
            const std::string sel = a.ch.device == 0 ? "Windows sound (this computer's own)"
                                                     : Utf8(a.drivers[a.ch.device - 1]) + "  (ASIO)";
            ImGui::SetNextItemWidth(420.0f);
            if (ImGui::BeginCombo("##dev", sel.c_str())) {
                if (ImGui::Selectable("Windows sound (this computer's own)", a.ch.device == 0)) a.ch.device = 0;
                for (size_t i = 0; i < a.drivers.size(); ++i) {
                    const std::string l = Utf8(a.drivers[i]) + "  (ASIO)";
                    if (ImGui::Selectable(l.c_str(), a.ch.device == static_cast<int>(i) + 1)) a.ch.device = static_cast<int>(i) + 1;
                }
                ImGui::EndCombo();
            }
            Hint(a.drivers.empty() ? "No other ASIO driver is installed: Windows sound it is."
                                   : "An interface's own ASIO driver gives the smallest delay. "
                                     "It can be changed later in Hovercraft Audio's window.");
            // The microphone into the apps' inputs: off unless ticked (1.0.0 bug
            // round, 2026-12-13: every new install opened it, with no switch).
            if (a.ch.device == 0)
                ImGui::Checkbox("Use the computer's microphone (its sound goes into the apps' inputs)", &a.ch.capture);
            ImGui::Spacing();
            ImGui::Checkbox("Start with Windows (can be changed later in Hovercraft Audio's settings)", &a.ch.autostart);
            Hint("Off: Hovercraft Audio starts only from its icon on the desktop or in the Start menu. "
                 "While it is off, apps on it play straight to the device.");
            ImGui::Checkbox("Look for updates once a week", &a.ch.updates);
            // Privacy, said during the install (owner, 2026-12-20).
            Hint("Its Update button then downloads and installs a new version. A look sends only: a random number "
                 "made for this install, the app's name, its version and \"Windows\". Nothing else leaves this "
                 "computer, your sound neither. Privacy policy: hovercraftaudio.com/privacy");
            ImGui::Spacing();
            ImGui::TextColored(Col(kHint), "Installs into %s", Utf8(InstallDir().wstring()).c_str());
            Bottom(btnH);
            if (Pill("Install", true)) a.page = Page::Working;
            ImGui::SameLine();
            if (Pill("Back", false)) a.page = Page::Welcome;
            break;
        }
        case Page::ConfirmRemove: {
            Title(a, "Remove Hovercraft Audio");
            ImGui::TextWrapped("This takes the driver, the router and its icons off this computer. Close Live, "
                               "VirtualDJ and the like first: once the driver is gone, they cannot use it.");
            ImGui::Spacing();
            ImGui::Checkbox("Keep my routes and presets", &a.ch.keepSettings);
            // What it keeps, said (1.0.0 bug round, 2026-12-13).
            Hint(a.ch.keepSettings
                     ? ("Kept: your routes (the cables), presets, the chosen sound device and your settings, in " +
                        Utf8(UserDir().wstring()) + ". A new install finds them there.")
                           .c_str()
                     : "All of them are deleted too: routes (the cables), presets, the chosen sound device and settings.");
            Bottom(btnH);
            if (Pill("Remove", true)) a.page = Page::Working;
            ImGui::SameLine();
            if (Pill("Cancel", false)) {
                a.code = 3;
                a.quit = true;
            }
            break;
        }
        case Page::Working:
            Title(a, a.uninstall ? "Removing..." : a.update ? "Updating Hovercraft Audio to " AR_VERSION_TEXT "..." : "Installing...");
            if (a.update)
                Hint(IsElevated() ? "Every cable, preset and setting stays as it is; if Hovercraft Audio was running, it "
                                    "starts again by itself."
                                  : "Windows asks \"Yes\" once. Every cable, preset and setting stays as it is; if "
                                    "Hovercraft Audio was running, it starts again by itself.");
            break;
        case Page::Done: {
            Title(a, a.uninstall ? "Removed" : a.update ? "Updated to " AR_VERSION_TEXT : "Installed");
            ShowSteps();
            if (a.update) {
                ImGui::Spacing();
                // (After Audio Router the apps were open on that name: studio PC, 2026-12-12.)
                if (a.fromOldName)
                    ImGui::TextWrapped("Apps that were open on Audio Router get the new driver when they are started "
                                       "again: in Live, choose the ASIO driver \"" AR_DRIVER_NAME "\" once.");
                else
                    ImGui::TextWrapped("Apps that were open on Hovercraft Audio (Live, VirtualDJ) get the new driver when "
                                       "they are started again.");
            } else if (!a.uninstall) {
                const std::string dev = a.ch.device > 0 && a.ch.device <= static_cast<int>(a.drivers.size())
                                            ? Utf8(a.drivers[a.ch.device - 1])
                                            : std::string("Windows sound");
                ImGui::Spacing();
                ImGui::TextWrapped("In Live, VirtualDJ or any 64-bit ASIO app, choose the ASIO driver \"" AR_DRIVER_NAME "\".");
                if (!g_routerStarted)  // (run again over a running one, it was started again: 1.0.0 bug round)
                    ImGui::TextWrapped("Start Hovercraft Audio from its icon on the desktop or in the Start menu. Until "
                                       "then, apps that use Hovercraft Audio play straight to %s.",
                                       dev.c_str());
                ImGui::TextWrapped("Its window connects the apps with cables.");
            }
            Bottom(btnH);
            // The window starts the router when none runs. (As the signed-in
            // user even from an elevated setup: a router running as admin would
            // be out of the apps' reach.)
            if (!a.uninstall && Pill("Open Hovercraft Audio", true)) {
                const fs::path gui = InstallDir() / AR_GUI_EXE;
                if (IsElevated()) RunAsUser(gui, L"");
                else Run(gui, L"");
                a.quit = true;
            }
            if (!a.uninstall) ImGui::SameLine();
            if (Pill("Close", a.uninstall)) a.quit = true;
            break;
        }
        case Page::Failed: {
            Title(a, "Something went wrong");
            ImGui::PushStyleColor(ImGuiCol_Text, Col(kAccent));
            ImGui::TextWrapped("%s", a.error.c_str());
            ImGui::PopStyleColor();
            ShowSteps();
            Bottom(btnH);
            if (Pill("Close", true)) {
                a.code = 1;
                a.quit = true;
            }
            break;
        }
    }
    ImGui::End();
}

// --- Direct3D (as in Dear ImGui's win32 + DirectX 11 example)

ID3D11Device* g_dev = nullptr;
ID3D11DeviceContext* g_ctx = nullptr;
IDXGISwapChain* g_swap = nullptr;
ID3D11RenderTargetView* g_rtv = nullptr;
UINT g_resizeW = 0, g_resizeH = 0;

void CreateTarget() {
    ID3D11Texture2D* back = nullptr;
    g_swap->GetBuffer(0, IID_PPV_ARGS(&back));
    g_dev->CreateRenderTargetView(back, nullptr, &g_rtv);
    back->Release();
}

void ReleaseTarget() {
    if (g_rtv) g_rtv->Release();
    g_rtv = nullptr;
}

bool CreateDevice(HWND hwnd) {
    DXGI_SWAP_CHAIN_DESC sd{};
    sd.BufferCount = 2;
    sd.BufferDesc.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
    sd.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT;
    sd.OutputWindow = hwnd;
    sd.SampleDesc.Count = 1;
    sd.Windowed = TRUE;
    sd.SwapEffect = DXGI_SWAP_EFFECT_DISCARD;
    const D3D_FEATURE_LEVEL levels[] = {D3D_FEATURE_LEVEL_11_0, D3D_FEATURE_LEVEL_10_0};
    D3D_FEATURE_LEVEL got;
    HRESULT hr = D3D11CreateDeviceAndSwapChain(nullptr, D3D_DRIVER_TYPE_HARDWARE, nullptr, 0, levels, 2, D3D11_SDK_VERSION, &sd,
                                               &g_swap, &g_dev, &got, &g_ctx);
    if (FAILED(hr))
        hr = D3D11CreateDeviceAndSwapChain(nullptr, D3D_DRIVER_TYPE_WARP, nullptr, 0, levels, 2, D3D11_SDK_VERSION, &sd, &g_swap,
                                           &g_dev, &got, &g_ctx);
    if (FAILED(hr)) return false;
    CreateTarget();
    return true;
}

LRESULT WINAPI WndProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    if (ImGui_ImplWin32_WndProcHandler(hwnd, msg, wp, lp)) return true;
    switch (msg) {
        case WM_SIZE:
            if (wp != SIZE_MINIMIZED) {
                g_resizeW = LOWORD(lp);
                g_resizeH = HIWORD(lp);
            }
            return 0;
        case WM_DESTROY:
            PostQuitMessage(0);
            return 0;
    }
    return DefWindowProcW(hwnd, msg, wp, lp);
}

// The command line, one argument each, quotes taken off by Windows' own rules.
std::vector<std::wstring> Args() {
    std::vector<std::wstring> v;
    int n = 0;
    LPWSTR* a = CommandLineToArgvW(GetCommandLineW(), &n);
    for (int i = 1; a && i < n; ++i) v.push_back(a[i]);
    if (a) LocalFree(a);
    return v;
}

bool HasArg(const std::vector<std::wstring>& args, const wchar_t* flag) {
    for (const std::wstring& a : args)
        if (_wcsicmp(a.c_str(), flag) == 0) return true;
    return false;
}

// The value of /name=value, or "" if not given.
std::wstring ArgValue(const std::vector<std::wstring>& args, const std::wstring& name) {
    const std::wstring k = L"/" + name + L"=";
    for (const std::wstring& a : args)
        if (a.size() >= k.size() && _wcsnicmp(a.c_str(), k.c_str(), k.size()) == 0) return a.substr(k.size());
    return {};
}

// The setup's log, %TEMP%\HovercraftAudioSetup.log (the router's Update points
// there when an update did not finish): for the silent and the windowed setup.
// Every line starts with the date and time, and a run's first lines say which
// setup it is, the switches it was started with, the user and whether it runs
// as administrator (ar::SetupLogLine, ar::SetupLogStart; audit of 1.2.0, SET-8:
// three runs in a row could not be told apart, nor when or as whom they ran).
std::vector<std::wstring> g_switches;  // as this setup was started
bool g_logStarted = false;

void SetupLog(std::vector<std::string> lines) {
    if (!g_logStarted) {
        g_logStarted = true;
        wchar_t user[257] = {};
        DWORD n = 257;
        GetUserNameW(user, &n);
        const std::vector<std::string> first = ar::SetupLogStart(AR_NAME, AR_VERSION_TEXT, g_switches, Utf8(user), IsElevated());
        lines.insert(lines.begin(), first.begin(), first.end());
    }
    SYSTEMTIME now;
    GetLocalTime(&now);
    wchar_t tmp[MAX_PATH];
    GetTempPathW(MAX_PATH, tmp);
    // Audio Router 0.2.x's Update tells to look in AudioRouterSetup.log when the
    // setup it started does not finish: an update from it writes there too.
    std::vector<std::wstring> names = {L"HovercraftAudioSetup.log"};
    if (SelfPath().filename().wstring().rfind(L"AudioRouter-Setup-", 0) == 0) names.push_back(L"AudioRouterSetup.log");
    for (const std::wstring& name : names) {
        std::ofstream log(fs::path(tmp) / name, std::ios::binary | std::ios::app);
        for (const std::string& l : lines) log << ar::SetupLogLine(now, l);
    }
}

// What was done: the result, the steps shown on the last page, and what did
// not work on the way with Windows' error number (g_notes).
void WriteSetupLog(const App& a, bool ok) {
    std::vector<std::string> lines = {std::string(a.uninstall ? "remove " : a.update ? "update to " : "install ") +
                                      AR_NAME " " AR_VERSION_TEXT + (ok ? ": ok" : ": FAILED: " + a.error)};
    if (!a.uninstall && a.goBack) lines.push_back("  over the newer " + a.installedVersion + ": chosen in the window");
    for (const std::string& s : g_steps) lines.push_back("  " + s);
    for (const std::string& s : g_notes) lines.push_back("  note: " + s);
    SetupLog(lines);
}

int Silent(App& a, const std::vector<std::wstring>& args) {
    int code = 0;
    if (!a.uninstall) {
        const std::wstring dev = ArgValue(args, L"device");
        if (!dev.empty() && _wcsicmp(dev.c_str(), L"wasapi") != 0) {
            a.ch.device = 0;
            for (size_t i = 0; i < a.drivers.size(); ++i)
                if (_wcsicmp(a.drivers[i].c_str(), dev.c_str()) == 0) a.ch.device = static_cast<int>(i) + 1;
            if (a.ch.device == 0) {
                Step("no ASIO driver called " + Utf8(dev) + ": Windows sound");
                code = 2;  // installed, but not as asked
            }
        } else if (!dev.empty()) {
            a.ch.device = 0;
        }
        if (!a.update) {
            // Start with Windows: off unless /autostart (/noautostart, the old
            // way to say off, is still taken).
            a.ch.autostart = HasArg(args, L"/autostart") && !HasArg(args, L"/noautostart");
            if (HasArg(args, L"/noupdates")) a.ch.updates = false;
            // The microphone into the apps' inputs: off on a new install unless
            // /inputs; over an install as it was (1.0.0 bug round, 2026-12-13).
            if (HasArg(args, L"/inputs")) a.ch.capture = true;
            if (HasArg(args, L"/noinputs")) a.ch.capture = false;
        }
    } else {
        a.ch.keepSettings = !HasArg(args, L"/purge");
    }
    const bool ok = a.uninstall ? UninstallAll(a.ch, a.error) : InstallAll(a.ch, a.drivers, a.error);
    WriteSetupLog(a, ok);
    return ok ? code : 1;
}

// A path with its short (8.3) names written out, as GetTempPathW may give it.
std::wstring LongPath(const std::wstring& p) {
    std::vector<wchar_t> b(32768);
    const DWORD n = GetLongPathNameW(p.c_str(), b.data(), static_cast<DWORD>(b.size()));
    return n && n < b.size() ? std::wstring(b.data(), n) : p;
}

// True when this exe runs from a private copy made by TempCopy: in a folder
// of that name right inside the TEMP folder, holding nothing but this setup
// and result.txt (ar::IsPrivateSetupCopy; 1.0.0 bug round, 2026-12-13: the
// name alone was looked at, and the folder is deleted at the end).
bool RunsFromTempCopy() {
    const fs::path self = SelfPath(), dir = self.parent_path();
    wchar_t tmp[MAX_PATH];
    const DWORD n = GetTempPathW(MAX_PATH, tmp);
    if (n == 0 || n >= MAX_PATH) return false;
    const DWORD attr = GetFileAttributesW(dir.c_str());
    if (attr == INVALID_FILE_ATTRIBUTES || !(attr & FILE_ATTRIBUTE_DIRECTORY) || (attr & FILE_ATTRIBUTE_REPARSE_POINT)) return false;
    std::vector<std::wstring> inside;
    std::error_code ec;
    for (const auto& e : fs::directory_iterator(dir, ec)) {
        std::error_code ec2;
        const std::wstring name = e.path().filename().wstring();
        // (Anything but a plain file counts as something else: the folder is not ours then.)
        inside.push_back(e.is_regular_file(ec2) && !e.is_symlink(ec2) ? name : L"\\" + name);
    }
    if (ec) return false;
    return ar::IsPrivateSetupCopy(LongPath(self.wstring()), LongPath(tmp), AR_SETUP_EXE, inside);
}

// The version installed now, "" when there is none or it cannot be told: what
// Windows' Apps list says (DisplayVersion, which an install writes once its
// programs are in place); without that, the installed router's own version
// (its file's Properties).
std::string InstalledVersion() {
    wchar_t text[64] = {};
    DWORD size = sizeof text - sizeof(wchar_t);
    if (RegGetValueW(HKEY_LOCAL_MACHINE, kUninstallKey, L"DisplayVersion", RRF_RT_REG_SZ, nullptr, text, &size) == ERROR_SUCCESS &&
        ar::upd::ValidVersion(Utf8(text)))
        return Utf8(text);
    const fs::path exe = InstallDir() / AR_ROUTER_EXE;
    DWORD unused = 0;
    const DWORD n = GetFileVersionInfoSizeW(exe.c_str(), &unused);
    if (!n) return {};
    std::vector<unsigned char> info(n);
    VS_FIXEDFILEINFO* fixed = nullptr;
    UINT len = 0;
    if (!GetFileVersionInfoW(exe.c_str(), 0, n, info.data()) ||
        !VerQueryValueW(info.data(), L"\\", reinterpret_cast<void**>(&fixed), &len) || !fixed || len < sizeof *fixed)
        return {};
    return std::to_string(HIWORD(fixed->dwFileVersionMS)) + "." + std::to_string(LOWORD(fixed->dwFileVersionMS)) + "." +
           std::to_string(HIWORD(fixed->dwFileVersionLS));
}

// The Windows version, from RtlGetVersion (GetVersionEx says 6.2 to a program
// without a manifest that names Windows 10). False when it cannot be read.
bool WindowsVersion(unsigned long& major, unsigned long& minor, unsigned long& build) {
    using Fn = LONG(WINAPI*)(OSVERSIONINFOW*);
    const HMODULE nt = GetModuleHandleW(L"ntdll.dll");
    const Fn get = nt ? reinterpret_cast<Fn>(reinterpret_cast<void*>(GetProcAddress(nt, "RtlGetVersion"))) : nullptr;
    OSVERSIONINFOW v{};
    v.dwOSVersionInfoSize = sizeof v;
    if (!get || get(&v) != 0) return false;
    major = v.dwMajorVersion;
    minor = v.dwMinorVersion;
    build = v.dwBuildNumber;
    return true;
}

}  // namespace

int WINAPI wWinMain(HINSTANCE inst, HINSTANCE, PWSTR, int) {
    // Libraries this setup loads itself come from System32 only, never the
    // current folder, PATH or its own folder (Downloads). The ones it is linked
    // with are found in System32 too (CMakeLists.txt: --dependent-load-flag=0x800,
    // LOAD_LIBRARY_SEARCH_SYSTEM32), also when it is started as administrator
    // straight away (1.0.0 bug round, 2026-12-13: its own folder came first).
    SetDefaultDllDirectories(LOAD_LIBRARY_SEARCH_SYSTEM32);
    CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
    const std::vector<std::wstring> args = Args();
    g_switches = args;  // (for the log's first lines)
    const bool silent = HasArg(args, L"/S") || HasArg(args, L"/s");

    // The part that runs as administrator, started by MachinePart.
    if (HasArg(args, L"/machine-install") || HasArg(args, L"/machine-uninstall")) {
        const int code = MachineWorker(HasArg(args, L"/machine-uninstall"), HasArg(args, L"/update"), ArgValue(args, L"result"));
        CoUninitialize();
        return code;
    }

    App a;
    a.uninstall = HasArg(args, L"/uninstall") || HasArg(args, L"--uninstall");
    a.update = !a.uninstall && HasArg(args, L"/update");
    g_keepAdmin = a.update && HasArg(args, L"/keep-admin");
    // A setup that ends before it starts: said in a box (or only in the log with /S).
    auto refuse = [&](const std::string& why, int code) {
        a.error = why;
        WriteSetupLog(a, false);
        if (!silent) {
            const int n = MultiByteToWideChar(CP_UTF8, 0, why.c_str(), -1, nullptr, 0);
            std::wstring w(static_cast<size_t>(n > 0 ? n : 1), L'\0');
            MultiByteToWideChar(CP_UTF8, 0, why.c_str(), -1, w.data(), n);
            MessageBoxW(nullptr, w.c_str(), a.uninstall ? L"Remove " AR_NAME_W : AR_NAME_W L" setup", MB_OK | MB_ICONINFORMATION);
        }
        CoUninitialize();
        return code;
    };
    // Windows 10 version 1803 or newer (1.0.0 bug round, 2026-12-13). Removing
    // is never refused.
    unsigned long major = 0, minor = 0, build = 0;
    if (!a.uninstall && WindowsVersion(major, minor, build) && !ar::WindowsSupported(major, minor, build)) {
        return refuse("Hovercraft Audio needs Windows 10 version 1803 (build " + std::to_string(ar::kLeastWindowsBuild) +
                          ") or newer; this computer has Windows " + std::to_string(major) + "." + std::to_string(minor) +
                          " (build " + std::to_string(build) +
                          "). Nothing was installed. (Windows sound needs Windows 10; the apps' own sound needs Windows 10 "
                          "version 2004, build 19041.)",
                      5);
    }
    // Removing from Windows' Apps list starts the copy in Program Files, which
    // cannot delete itself: hand over to a private copy and end here. With /S
    // it waits for the copy and says its exit code (1.0.0 bug round,
    // 2026-12-13: it said 0 at once); the copy can only rename this running
    // file aside, so it goes once this process has ended.
    std::error_code ec;
    if (a.uninstall && !RunsFromTempCopy() && fs::equivalent(SelfPath(), InstallDir() / AR_SETUP_EXE, ec)) {
        const fs::path copy = TempCopy();
        std::wstring rest;
        for (const std::wstring& s : args) rest += L"\"" + s + L"\" ";
        if (!copy.empty()) {
            if (silent) {
                const int code = RunAndWait(copy, rest);
                if (code != -1) {
                    if (code == 0) DropInstalledSetupAfterExit();
                    CoUninitialize();
                    return code;
                }
            } else if (Run(copy, rest)) {
                CoUninitialize();
                return 0;
            }
        }
    }
    // The log's first lines now, so a run that ends badly later is still in it
    // (the setup that only handed over above writes none: its copy does).
    SetupLog({});
    // One setup at a time (1.0.0 bug round, 2026-12-13); taken after the
    // hand-over above, so the copy it starts is not kept waiting by it. Held
    // until this setup ends.
    if (!TakeMutex(AR_SETUP_MUTEX_W, 5000))
        return refuse("Another Hovercraft Audio setup is running. Finish or close it, then start this one again.", 4);
    a.page = a.uninstall ? Page::ConfirmRemove : a.update ? Page::Working : Page::Welcome;
    a.drivers = AsioDrivers();
    HKEY k;
    a.installed = RegOpenKeyExW(HKEY_LOCAL_MACHINE, kUninstallKey, 0, KEY_READ, &k) == ERROR_SUCCESS;
    if (a.installed) RegCloseKey(k);
    // The version installed now, and what this setup is to it (audit of 1.2.0,
    // GAP-2: it never looked). An older setup puts the older version back only
    // when that is chosen in its window: without one (/S), and as an update
    // (/update), it changes nothing. Removing is never refused.
    a.installedVersion = InstalledVersion();
    a.over = ar::OverInstalled(a.installed || !a.installedVersion.empty(), a.installedVersion, AR_VERSION_TEXT);
    SetupLog({a.installedVersion.empty() ? std::string(a.installed ? "installed now: a version that is not known"
                                                                   : "installed now: nothing")
                                         : "installed now: " AR_NAME " " + a.installedVersion});
    if (!a.uninstall && ar::RefusesOlder(a.over, silent, a.update))
        return refuse("A newer version is installed: Hovercraft Audio " + a.installedVersion +
                          ". This setup is the older " AR_VERSION_TEXT ", so nothing was changed. To go back to the older "
                          "version all the same, start this setup by itself (without /S or /update) and choose it in its window.",
                      ar::kExitNewerInstalled);
    // Over Audio Router (its old name, up to 0.2.8): its choices are offered
    // here; they are copied over only once the install has gone through (a
    // setup cancelled here must not leave a snapshot behind: review 2026-12-12).
    a.fromOldName = !a.uninstall && OurOldInstall();
    const fs::path oldUser = KnownFolder(FOLDERID_LocalAppData) / AR_OLD_STATE_FOLDER;
    std::error_code fec;
    const fs::path choices = fs::exists(UserDir() / L"device.txt", fec) || !fs::exists(oldUser / L"device.txt", fec)
                                 ? UserDir() / L"device.txt"
                                 : oldUser / L"device.txt";
    // The device and capture chosen before are offered again (an update keeps
    // them as they are). Start with Windows is not: it starts unticked on every
    // install (owner, 2026-12-10), and an update leaves autostart.txt alone.
    {
        std::vector<char> bytes;
        ar::ReadWholeFile(choices.wstring(), bytes);
        const std::string text(bytes.begin(), bytes.end());
        // The microphone: on only if that device.txt said so; off on a new install (1.0.0 bug round, 2026-12-13).
        a.ch.capture = ar::CaptureFromDeviceText(text);
        std::istringstream f(text);
        std::string line, kind, name;
        while (std::getline(f, line)) {
            while (!line.empty() && (line.back() == '\r' || line.back() == ' ')) line.pop_back();
            if (line.rfind("kind=", 0) == 0) kind = line.substr(5);
            if (line.rfind("name=", 0) == 0) name = line.substr(5);
        }
        for (size_t i = 0; kind == "asio" && i < a.drivers.size(); ++i)
            if (Utf8(a.drivers[i]) == name) a.ch.device = static_cast<int>(i) + 1;
        a.ch.updates = UpdatesOn();
        a.ch.keep = a.update;
    }
    if (silent) {
        const int code = Silent(a, args);
        if (RunsFromTempCopy()) DeleteFolderAfterExit(SelfPath().parent_path());
        else DeleteSelfAfterExit();
        CoUninitialize();
        return code;
    }
    ImGui_ImplWin32_EnableDpiAwareness();
    const float dpi = ImGui_ImplWin32_GetDpiScaleForMonitor(MonitorFromPoint(POINT{0, 0}, MONITOR_DEFAULTTOPRIMARY));
    const wchar_t* kClass = AR_ID_W L"Setup";
    WNDCLASSEXW wc{sizeof wc, CS_CLASSDC, WndProc, 0, 0, inst, nullptr, nullptr, nullptr, nullptr, kClass, nullptr};
    wc.hIcon = LoadIconW(inst, MAKEINTRESOURCEW(1));
    RegisterClassExW(&wc);
    // (500 high: room for the microphone's box on the Choose page, 1.0.0 bug round.)
    const int w = static_cast<int>(640 * dpi), h = static_cast<int>(500 * dpi);
    RECT wa;
    SystemParametersInfoW(SPI_GETWORKAREA, 0, &wa, 0);
    HWND hwnd = CreateWindowW(kClass, a.uninstall ? L"Remove " AR_NAME_W : AR_NAME_W L" setup",
                              WS_OVERLAPPED | WS_CAPTION | WS_SYSMENU | WS_MINIMIZEBOX, (wa.left + wa.right - w) / 2,
                              (wa.top + wa.bottom - h) / 2, w, h, nullptr, nullptr, inst, nullptr);
    if (!CreateDevice(hwnd)) {
        SetupLog({"FAILED: the setup's window could not be made (Direct3D); nothing was changed"});
        return 1;
    }
    g_hwnd = hwnd;
    ShowWindow(hwnd, SW_SHOWDEFAULT);
    UpdateWindow(hwnd);
    SetForegroundWindow(hwnd);  // (an update is started by the router, in the background)

    IMGUI_CHECKVERSION();
    ImGui::CreateContext();
    ImGuiIO& io = ImGui::GetIO();
    io.IniFilename = nullptr;
    Style();
    ImGuiStyle& style = ImGui::GetStyle();
    style.ScaleAllSizes(dpi);
    style.FontScaleDpi = dpi;
    style.FontSizeBase = 16.0f;
    if (GetFileAttributesW(L"C:\\Windows\\Fonts\\segoeui.ttf") != INVALID_FILE_ATTRIBUTES) {
        io.Fonts->AddFontFromFileTTF("C:\\Windows\\Fonts\\segoeui.ttf");
        // Letters Segoe UI has none of (a driver's name, a user folder's name)
        // from the fonts Windows has for them, as the window does: Nirmala UI
        // (Bengali and the other Indian scripts), a Chinese or Japanese font,
        // and Malgun Gothic (Korean). They showed as "?" (1.0.0 bug round, 2026-12-13).
        ImFontConfig more;
        more.MergeMode = true;
        auto merge = [&](const wchar_t* wide, const char* path) {
            if (GetFileAttributesW(wide) == INVALID_FILE_ATTRIBUTES) return false;
            io.Fonts->AddFontFromFileTTF(path, 0.0f, &more);
            return true;
        };
        merge(L"C:\\Windows\\Fonts\\Nirmala.ttc", "C:\\Windows\\Fonts\\Nirmala.ttc");
        if (!merge(L"C:\\Windows\\Fonts\\msyh.ttc", "C:\\Windows\\Fonts\\msyh.ttc"))
            merge(L"C:\\Windows\\Fonts\\YuGothM.ttc", "C:\\Windows\\Fonts\\YuGothM.ttc");
        merge(L"C:\\Windows\\Fonts\\malgun.ttf", "C:\\Windows\\Fonts\\malgun.ttf");
    }
    if (GetFileAttributesW(L"C:\\Windows\\Fonts\\seguisb.ttf") != INVALID_FILE_ATTRIBUTES)
        a.big = io.Fonts->AddFontFromFileTTF("C:\\Windows\\Fonts\\seguisb.ttf");
    ImGui_ImplWin32_Init(hwnd);
    ImGui_ImplDX11_Init(g_dev, g_ctx);

    bool done = false;
    int workFrames = 0;
    std::thread work;
    bool workOk = false;
    std::atomic<bool> workDone{false};
    while (!done && !a.quit) {
        MSG msg;
        while (PeekMessageW(&msg, nullptr, 0, 0, PM_REMOVE)) {
            TranslateMessage(&msg);
            DispatchMessageW(&msg);
            if (msg.message == WM_QUIT) done = true;
        }
        if (done) break;
        if (g_resizeW) {
            ReleaseTarget();
            g_swap->ResizeBuffers(0, g_resizeW, g_resizeH, DXGI_FORMAT_UNKNOWN, 0);
            g_resizeW = g_resizeH = 0;
            CreateTarget();
        }
        // The work runs once the "Working" page has been shown, on a thread of
        // its own: the window keeps answering while Windows asks "Yes".
        if (a.page == Page::Working && !work.joinable() && ++workFrames == 3) {
            work = std::thread([&a, &workOk, &workDone] {
                CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
                workOk = a.uninstall ? UninstallAll(a.ch, a.error) : InstallAll(a.ch, a.drivers, a.error);
                CoUninitialize();
                workDone.store(true);
            });
        }
        if (work.joinable() && workDone.load()) {
            work.join();
            a.page = workOk ? Page::Done : Page::Failed;
            a.code = workOk ? 0 : 1;
            WriteSetupLog(a, workOk);
        }
        ImGui_ImplDX11_NewFrame();
        ImGui_ImplWin32_NewFrame();
        ImGui::NewFrame();
        Frame(a);
        ImGui::Render();
        const ImVec4 bg = Col(kBg);
        const float clear[4] = {bg.x, bg.y, bg.z, 1.0f};
        g_ctx->OMSetRenderTargets(1, &g_rtv, nullptr);
        g_ctx->ClearRenderTargetView(g_rtv, clear);
        ImGui_ImplDX11_RenderDrawData(ImGui::GetDrawData());
        g_swap->Present(1, 0);
    }
    if (work.joinable()) {  // closed while it works: it finishes first
        work.join();
        a.code = workOk ? 0 : 1;
        WriteSetupLog(a, workOk);
    }
    // (A run that was closed on its first pages is told apart from one that broke off.)
    if (!workDone.load()) SetupLog({"closed before anything was changed"});
    ImGui_ImplDX11_Shutdown();
    ImGui_ImplWin32_Shutdown();
    ImGui::DestroyContext();
    ReleaseTarget();
    if (g_swap) g_swap->Release();
    if (g_ctx) g_ctx->Release();
    if (g_dev) g_dev->Release();
    DestroyWindow(hwnd);
    if (RunsFromTempCopy()) DeleteFolderAfterExit(SelfPath().parent_path());
    else DeleteSelfAfterExit();
    CoUninitialize();
    return a.code;
}
