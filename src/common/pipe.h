// Hovercraft Audio - one request to the router's control pipe, one reply.
// Copyright (C) 2026 Samz Paul. Licensed under the GNU GPL version 3.
#pragma once

#include <windows.h>

#include <string>
#include <vector>

#include "protocol.h"

namespace ar {

// Tries again while every listening end of the pipe is busy (the router keeps
// a few; between two requests one may briefly not exist yet).
// False only when the router is really not there, or does not answer.
// quick: no pipe at all is answered at once (the window asks every frame: it
// ran at 3 frames a second while the router was off, review 2026-12-12).
// oldName: also the old name every session shared (a router of 0.3.0 or
// older). The setup never asks there: any program can hold that name and
// answer with a pid of its choosing (1.0.0 bug round, 2026-12-13). Nor do
// the window and hovercraft_audio_ctl any more, unless asked to: they asked
// there whenever no router of this session answered, and no router since 1.0.0
// has served that name (audit of 1.2.0, RTR-2 / GUI-5).
inline bool PipeCall(const std::string& request, std::string& reply, DWORD timeoutMs = 1000, bool quick = false,
                     bool oldName = false) {
    thread_local std::vector<char> buf(1 << 20);  // (not made again for every call)
    const std::wstring names[2] = {PipeName(), kOldPipeName};
    const int count = oldName ? 2 : 1;
    const ULONGLONG start = GetTickCount64(), until = start + timeoutMs;
    for (;;) {
        DWORD e = ERROR_FILE_NOT_FOUND;
        for (int n = 0; n < count; ++n) {
            const std::wstring& name = names[n];
            DWORD got = 0;
            if (CallNamedPipeW(name.c_str(), const_cast<char*>(request.data()), static_cast<DWORD>(request.size()),
                               buf.data(), static_cast<DWORD>(buf.size()), &got, timeoutMs)) {
                reply.assign(buf.data(), got);
                return true;
            }
            e = GetLastError();
            if (e != ERROR_FILE_NOT_FOUND) break;  // that one is there (busy, or it failed)
        }
        if ((e != ERROR_FILE_NOT_FOUND && e != ERROR_PIPE_BUSY) || GetTickCount64() >= until) return false;
        // Not there at all for a while: the router is not running.
        if (e == ERROR_FILE_NOT_FOUND && (quick || GetTickCount64() - start > 300)) return false;
        Sleep(5);
    }
}

}  // namespace ar
