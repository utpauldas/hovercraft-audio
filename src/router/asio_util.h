// Hovercraft Audio - small pieces of the ASIO device, kept apart so tests reach them.
// Copyright (C) 2026 Samz Paul. Licensed under the GNU GPL version 3.
#pragma once

#include <algorithm>
#include <cstdlib>
#include <string>

namespace ar {

// The buffer size nearest to want that an ASIO driver allows: min..max in steps
// of gran, or powers of two when gran is -1 (as getBufferSize reports them).
// A driver that reports a smallest size of 0 or less counts from 1, and the
// doubling stops before it could pass the largest (a huge largest overflowed
// it, and from 0 it never grew: the app hung; 1.0.0 bug round, 2026-12-13).
inline long NearestBuffer(long want, long minSize, long maxSize, long gran) {
    if (minSize < 1) minSize = 1;
    if (maxSize < minSize) maxSize = minSize;
    if (want <= minSize) return minSize;
    if (want >= maxSize) return maxSize;
    if (gran == -1) {
        long best = minSize;
        for (long v = minSize;; v *= 2) {
            if (std::abs(v - want) < std::abs(best - want)) best = v;
            if (v > maxSize / 2) break;  // the next would pass maxSize
        }
        return best;
    }
    if (gran <= 0) return minSize;
    const long long steps = (static_cast<long long>(want) - minSize + gran / 2) / gran;
    return static_cast<long>(std::min<long long>(maxSize, minSize + steps * gran));
}

// A driver's own error text on one line: some end it with a line break, which
// broke the router's one-line status (Focusrite, 2026-12-10).
inline std::string OneLine(const char* msg) {
    std::string s;
    for (const char* p = msg; *p; ++p) s += (*p == '\r' || *p == '\n' || *p == '\t' || *p == '"') ? ' ' : *p;
    while (!s.empty() && s.back() == ' ') s.pop_back();
    while (!s.empty() && s.front() == ' ') s.erase(s.begin());
    return s;
}

}  // namespace ar
