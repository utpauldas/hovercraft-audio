// Hovercraft Audio - talk to the router from the command line.
// Copyright (C) 2026 Samz Paul. Licensed under the GNU GPL version 3.
//
//   hovercraft_audio_ctl status
//   hovercraft_audio_ctl add "VirtualDJ/out/1-16 -> Ableton Live*/in/1-16"
//   hovercraft_audio_ctl routes set < routes.txt
//   hovercraft_audio_ctl routes set routes.txt
#include <windows.h>

#include <cstdio>
#include <fstream>
#include <iostream>
#include <iterator>
#include <string>
#include <vector>

#include "../common/pipe.h"

int wmain(int argc, wchar_t** argv) {
    // --repeat N <request>: ask N times, print how many answered (for tests).
    int repeat = 0, first = 1;
    if (argc > 2 && std::wstring(argv[1]) == L"--repeat") {
        repeat = _wtoi(argv[2]);
        first = 3;
    }
    std::string req;
    for (int i = first; i < argc; ++i) {
        int n = WideCharToMultiByte(CP_UTF8, 0, argv[i], -1, nullptr, 0, nullptr, nullptr);
        std::string a(static_cast<size_t>(n > 0 ? n - 1 : 0), '\0');
        WideCharToMultiByte(CP_UTF8, 0, argv[i], -1, a.data(), n, nullptr, nullptr);
        if (i > first) req += ' ';
        req += a;
    }
    if (req.empty()) {
        // ("log <n>" is the lines after line n, not the last n: the text offered
        // "log 50" as if it were the last fifty, audit of 1.2.0.)
        std::puts("hovercraft_audio_ctl <request>   (for example: status, routes, add \"<route>\", del <n>,\n"
                  "                                 routes set < routes.txt, routes set routes.txt,\n"
                  "                                 log 0 (the log's lines; log <n>: only those after line <n>),\n"
                  "                                 sounds, capture add chrome, capture del chrome, quit)");
        return 64;
    }
    // routes set: the routes from a file named after it, or from what is piped in
    // (a file name was sent as if it were the list, which removed every cable:
    // review, 2026-12-12).
    if (argc - first >= 2 && std::wstring(argv[first]) == L"routes" && std::wstring(argv[first + 1]) == L"set") {
        std::string body;
        if (argc - first == 3) {
            std::ifstream f(argv[first + 2], std::ios::binary);
            if (!f) {
                std::fprintf(stderr, "cannot read that file\n");
                return 1;
            }
            body.assign(std::istreambuf_iterator<char>(f), std::istreambuf_iterator<char>());
        } else if (argc - first == 2) {
            body.assign(std::istreambuf_iterator<char>(std::cin), std::istreambuf_iterator<char>());
        } else {
            std::fprintf(stderr, "routes set takes one file name, or the routes piped in\n");
            return 64;
        }
        req = "routes set\n" + body;
    }
    std::string reply;
    if (repeat > 0) {
        int ok = 0;
        for (int i = 0; i < repeat; ++i) ok += ar::PipeCall(req, reply, 3000) ? 1 : 0;
        std::printf("ok=%d failed=%d\n", ok, repeat - ok);
        return ok == repeat ? 0 : 1;
    }
    if (!ar::PipeCall(req, reply, 3000)) {
        const DWORD e = GetLastError();
        if (e == ERROR_FILE_NOT_FOUND) std::fprintf(stderr, "Hovercraft Audio is not running.\n");
        else std::fprintf(stderr, "Hovercraft Audio did not answer (error %lu).\n", e);
        return 1;
    }
    std::fwrite(reply.data(), 1, reply.size(), stdout);
    return reply.rfind("error", 0) == 0 ? 2 : 0;
}
