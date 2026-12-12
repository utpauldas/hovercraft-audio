// Hovercraft Audio - routes.
// Copyright (C) 2026 Samz Paul. Licensed under the GNU GPL version 3.
#include "routes.h"

#include <windows.h>

#include "protocol.h"

#include <cctype>
#include <cstdio>
#include <cstdlib>
#include <sstream>

namespace ar {

namespace {

std::string Trim(const std::string& s) {
    size_t a = 0, b = s.size();
    while (a < b && std::isspace(static_cast<unsigned char>(s[a]))) ++a;
    while (b > a && std::isspace(static_cast<unsigned char>(s[b - 1]))) --b;
    return s.substr(a, b - a);
}

std::string Lower(std::string s) {
    for (auto& c : s) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    return s;
}

bool ParseChannels(const std::string& s, int& first, int& last) {
    char* end = nullptr;
    long a = std::strtol(s.c_str(), &end, 10);
    if (end == s.c_str()) return false;
    long b = a;
    if (*end == '-') {
        const char* p = end + 1;
        b = std::strtol(p, &end, 10);
        if (end == p) return false;
    }
    if (*end != '\0') return false;
    if (a < 1 || b < a || b > 64) return false;
    first = static_cast<int>(a);
    last = static_cast<int>(b);
    return true;
}

bool ParsePort(const std::string& text, PortSpec& p, std::string& error) {
    std::string s = Trim(text);
    size_t slash2 = s.rfind('/');
    if (slash2 == std::string::npos || slash2 == 0) {
        error = "a port is <app>/<out|in>/<channels>: '" + s + "'";
        return false;
    }
    size_t slash1 = s.rfind('/', slash2 - 1);
    if (slash1 == std::string::npos) {
        error = "a port is <app>/<out|in>/<channels>: '" + s + "'";
        return false;
    }
    std::string app = Trim(s.substr(0, slash1));
    std::string dir = Lower(Trim(s.substr(slash1 + 1, slash2 - slash1 - 1)));
    std::string ch = Trim(s.substr(slash2 + 1));
    if (app.empty()) {
        error = "no app name in '" + s + "'";
        return false;
    }
    if (dir != "in" && dir != "out") {
        error = "'" + dir + "' must be in or out";
        return false;
    }
    if (!ParseChannels(ch, p.first, p.last)) {
        error = "bad channels '" + ch + "' (use 3 or 1-16)";
        return false;
    }
    p.device = Lower(app) == "dev";
    p.sound = Lower(app).rfind("sound:", 0) == 0;
    p.app = p.device ? "" : p.sound ? Lower(Trim(app.substr(6))) : app;
    if (p.sound && (p.app.empty() || p.app.find('*') != std::string::npos)) {
        error = "sound: needs the program's name, e.g. sound:chrome";
        return false;
    }
    p.output = dir == "out";
    return true;
}

std::string PortText(const PortSpec& p) {
    std::ostringstream o;
    o << (p.device ? "dev" : p.sound ? "sound:" + p.app : p.app) << '/' << (p.output ? "out" : "in") << '/' << p.first;
    if (p.last != p.first) o << '-' << p.last;
    return o.str();
}

}  // namespace

std::string Route::text() const {
    std::string t = PortText(src) + " -> " + PortText(dst);
    if (gainDb != 0.0f) {
        char buf[32];
        std::snprintf(buf, sizeof buf, "  %g", gainDb);
        t += buf;
    }
    return t;
}

bool ParseRoute(const std::string& line, Route& r, std::string& error) {
    size_t arrow = line.find("->");
    if (arrow == std::string::npos) {
        error = "a route is <source> -> <destination> [dB]";
        return false;
    }
    std::string left = line.substr(0, arrow);
    std::string right = Trim(line.substr(arrow + 2));
    // An optional level in dB after the destination, separated by space.
    r.gainDb = 0.0f;
    size_t sp = right.find_last_of(" \t");
    if (sp != std::string::npos) {
        std::string tail = Trim(right.substr(sp + 1));
        char* end = nullptr;
        double db = std::strtod(tail.c_str(), &end);
        if (end != tail.c_str() && *end == '\0' && tail.find('/') == std::string::npos) {
            if (!(db >= -96.0 && db <= 12.0)) {  // (also "nan", which passed before: review, 2026-12-12)
                error = "level must be between -96 and +12 dB";
                return false;
            }
            r.gainDb = static_cast<float>(db);
            right = Trim(right.substr(0, sp));
        }
    }
    if (!ParsePort(left, r.src, error) || !ParsePort(right, r.dst, error)) return false;
    if (r.src.device ? r.src.output : !r.src.output) {
        error = "a source is dev/in/... or <app>/out/...";
        return false;
    }
    if (r.dst.device ? !r.dst.output : r.dst.output) {
        error = "a destination is dev/out/... or <app>/in/...";
        return false;
    }
    if (r.dst.sound) {
        error = "an app's sound (sound:...) is a source only";
        return false;
    }
    if (r.src.sound && r.src.last > 2) {
        error = "an app's sound has two channels (1-2)";
        return false;
    }
    if (r.src.last > kClientChannels || r.dst.last > kClientChannels) {
        error = "channels go up to 32";
        return false;
    }
    std::vector<std::pair<int, int>> pairs;
    if (!RoutePairs(r, pairs)) {
        error = "channel counts differ: " + std::to_string(r.src.count()) + " to " +
                std::to_string(r.dst.count());
        return false;
    }
    return true;
}

std::vector<Route> ParseRoutes(const std::string& text, std::vector<std::string>& errors) {
    std::vector<Route> routes;
    // Notepad and PowerShell put a UTF-8 byte-order mark in front: drop it.
    std::istringstream in(text.rfind("\xEF\xBB\xBF", 0) == 0 ? text.substr(3) : text);
    std::string line;
    int n = 0;
    while (std::getline(in, line)) {
        ++n;
        // '#' begins a comment at the start of a line (spaces before it
        // allowed). After a space it does only when no port follows it (no
        // '/' after it), or when what is before it is a whole route ("...  #
        // main L/R"): "Synth #2/out/1-2 -> dev/out/1-2" was cut at " #" and
        // that app could never be cabled (1.0.0 bug round, 2026-12-13). Inside
        // a word it is part of an app's name (review, 2026-12-12).
        for (size_t hash = line.find('#'); hash != std::string::npos; hash = line.find('#', hash + 1)) {
            const std::string before = line.substr(0, hash);
            bool comment = Trim(before).empty();
            if (!comment && (line[hash - 1] == ' ' || line[hash - 1] == '\t')) {
                Route whole;
                std::string ignored;
                comment = line.find('/', hash + 1) == std::string::npos || ParseRoute(before, whole, ignored);
            }
            if (comment) {
                line = before;
                break;
            }
        }
        if (Trim(line).empty()) continue;
        Route r;
        std::string err;
        if (ParseRoute(line, r, err)) {
            routes.push_back(r);
        } else {
            errors.push_back("line " + std::to_string(n) + ": " + err);
        }
    }
    return routes;
}

std::string RoutesText(const std::vector<Route>& routes) {
    std::string t;
    for (const auto& r : routes) t += r.text() + "\n";
    return t;
}

std::vector<Route> DefaultRoutes() {
    std::vector<std::string> errors;
    return ParseRoutes(
        "*/out/1-2 -> dev/out/1-2\n"
        "dev/in/1-2 -> */in/1-2\n",
        errors);
}

bool MatchApp(const std::string& pattern, const std::string& name) {
    std::string p = Lower(pattern), n = Lower(name);
    size_t pi = 0, ni = 0, star = std::string::npos, mark = 0;
    while (ni < n.size()) {
        if (pi < p.size() && p[pi] == '*') {
            star = pi++;
            mark = ni;
        } else if (pi < p.size() && p[pi] == n[ni]) {
            ++pi;
            ++ni;
        } else if (star != std::string::npos) {
            pi = star + 1;
            ni = ++mark;
        } else {
            return false;
        }
    }
    while (pi < p.size() && p[pi] == '*') ++pi;
    return pi == p.size();
}

bool RoutePairs(const Route& r, std::vector<std::pair<int, int>>& pairs) {
    pairs.clear();
    int ns = r.src.count(), nd = r.dst.count();
    if (ns == nd) {
        for (int i = 0; i < ns; ++i) pairs.emplace_back(r.src.first - 1 + i, r.dst.first - 1 + i);
    } else if (ns == 1) {
        for (int i = 0; i < nd; ++i) pairs.emplace_back(r.src.first - 1, r.dst.first - 1 + i);
    } else if (nd == 1) {
        for (int i = 0; i < ns; ++i) pairs.emplace_back(r.src.first - 1 + i, r.dst.first - 1);
    } else {
        return false;
    }
    return true;
}

std::string WideToUtf8(const wchar_t* w) {
    int n = WideCharToMultiByte(CP_UTF8, 0, w, -1, nullptr, 0, nullptr, nullptr);
    if (n <= 1) return {};
    std::string s(static_cast<size_t>(n - 1), '\0');
    WideCharToMultiByte(CP_UTF8, 0, w, -1, s.data(), n, nullptr, nullptr);
    return s;
}

}  // namespace ar
