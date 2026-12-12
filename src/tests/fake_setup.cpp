// Hovercraft Audio's tests: stands for the setup that the Update button starts.
// It notes how it was started (in "<itself>.ran.txt") and ends with 1, as a
// setup that failed does (5 is the setup's "Windows too old" since 1.0.0). No window, no console.
// Copyright (C) 2026 Samz Paul. Licensed under the GNU GPL version 3.
#include <windows.h>
#include <shellapi.h>

#include <cstdio>
#include <string>

int WINAPI wWinMain(HINSTANCE, HINSTANCE, PWSTR, int) {
    int argc = 0;
    LPWSTR* argv = CommandLineToArgvW(GetCommandLineW(), &argc);
    wchar_t self[MAX_PATH];
    GetModuleFileNameW(nullptr, self, MAX_PATH);
    const std::wstring note = std::wstring(self) + L".ran.txt";
    FILE* f = _wfopen(note.c_str(), L"w");
    if (f) {
        for (int i = 1; argv && i < argc; ++i) std::fwprintf(f, L"%ls\n", argv[i]);
        std::fclose(f);
    }
    if (argv) LocalFree(argv);
    return 1;
}
