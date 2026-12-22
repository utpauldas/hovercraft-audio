// Hovercraft Audio: the kind of samples an app gets.
// Copyright (C) 2026 Samz Paul. Licensed under the GNU GPL version 3.
#pragma once

#include <cctype>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <string>

namespace ar {

// Apps that take whole-number samples only (ASIOSTInt32LSB, as most sound cards
// give): they refuse 32-bit floating point, which every other app gets. KV331
// Audio's SynthMaster said "Unsupported ASIO channel type!" (GitHub issue #1,
// 2026-12-22; tested: the same with FL Studio ASIO, fine with ASIO4ALL). By the
// start of the program's file name, capitals or not. The owner chose these
// apps only, not whole numbers for every app (2026-12-22).
inline bool WantsIntegerSamples(const std::string& app) {
    static const char* const kApps[] = {"synthmaster"};
    std::string a;
    for (const char c : app) a += static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    for (const char* p : kApps)
        if (a.rfind(p, 0) == 0) return true;
    return false;
}

// SynthMaster's I/O Setup also lists the channels sorted by name ("Out 1, Out
// 10, Out 11 ... Out 2"), with empty rows past its 16th, but keeps the choice by
// place in the unsorted list: "Out 1" picked was saved as "Out 16" (tested
// 2026-12-22). So such an app sees 16 channels a side, named so that sorting
// keeps their order ("Out 01" ... "Out 16"); enough for any of them.
constexpr long kIntegerAppChannels = 16;

inline std::string ChannelName(bool input, long channel, bool integerApp) {
    char buf[32];
    std::snprintf(buf, sizeof buf, integerApp ? "%s %02ld" : "%s %ld", input ? "In" : "Out", channel + 1);
    return buf;
}

// One sample as a whole number (full scale 2^31) and back. Above full scale it
// stops at the largest; not a number (a broken app) is silence.
inline int32_t ToInt32(float v) {
    if (!(v == v)) return 0;
    const double d = static_cast<double>(v) * 2147483648.0;
    if (d >= 2147483647.0) return INT32_MAX;
    if (d <= -2147483648.0) return INT32_MIN;
    return static_cast<int32_t>(std::lrint(d));
}
inline float FromInt32(int32_t v) { return static_cast<float>(static_cast<double>(v) * (1.0 / 2147483648.0)); }

inline void FloatsToInt32(const float* f, int32_t* i, uint32_t n) {
    for (uint32_t k = 0; k < n; ++k) i[k] = ToInt32(f[k]);
}
inline void Int32ToFloats(const int32_t* i, float* f, uint32_t n) {
    for (uint32_t k = 0; k < n; ++k) f[k] = FromInt32(i[k]);
}

}  // namespace ar
