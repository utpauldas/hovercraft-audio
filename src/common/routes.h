// Hovercraft Audio - routes: which channel goes where, and how loud.
// Copyright (C) 2026 Samz Paul. Licensed under the GNU GPL version 3.
//
// A route is one line of text:
//
//     VirtualDJ/out/1-16 -> Ableton Live*/in/1-16  -6
//
// A port is <app>/<out|in>/<channels>. The app "dev" is the real sound device:
// dev/in are its inputs (sources), dev/out its outputs (destinations). Any
// other app name matches the apps that opened the driver, case-insensitively;
// '*' matches any run of characters. Channels are 1-based, one number or a
// range. The last, optional number is the level in dB (0 if left out).
//
// "sound:<program>" is an app's own sound from Windows (its program file's
// name without .exe, e.g. sound:chrome/out/1-2): a source only, two channels.
#pragma once

#include <string>
#include <vector>

namespace ar {

struct PortSpec {
    bool device = false;     // "dev"
    bool sound = false;      // "sound:<program>": an app's own sound from Windows
    std::string app;         // pattern, when not the device (the program's name for sound:)
    bool output = false;     // the "out" side (app out / dev out)
    int first = 1, last = 1; // 1-based channel range
    int count() const { return last - first + 1; }
};

struct Route {
    PortSpec src;   // dev/in or <app>/out
    PortSpec dst;   // dev/out or <app>/in
    float gainDb = 0.0f;
    std::string text() const;
};

// Parses one route line. On failure returns false and says why in `error`.
bool ParseRoute(const std::string& line, Route& out, std::string& error);

// Parses a whole routes file (blank lines and '#' comments ignored).
// Lines that fail are skipped and reported in `errors`.
std::vector<Route> ParseRoutes(const std::string& text, std::vector<std::string>& errors);

std::string RoutesText(const std::vector<Route>& routes);
std::vector<Route> DefaultRoutes();

// Case-insensitive match with '*' wildcards.
bool MatchApp(const std::string& pattern, const std::string& name);

// The channel pairs of a route: (srcChannel, dstChannel), 0-based.
// Equal counts pair one to one; one source fans out; one destination sums.
bool RoutePairs(const Route& r, std::vector<std::pair<int, int>>& pairs);

std::string WideToUtf8(const wchar_t* w);

}  // namespace ar
