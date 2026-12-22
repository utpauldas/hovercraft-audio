// Hovercraft Audio - the router's answer to "rates": which sample rates an app
// alone on the router may ask for.
// Copyright (C) 2026 Samz Paul. Licensed under the GNU GPL version 3.
#pragma once

#include <algorithm>
#include <cstdint>
#include <set>
#include <string>
#include <vector>

namespace ar {

// "rates any" or "rates 44100 48000 ...": whether rate is one of them (whole
// numbers only: 4410 is not 44100).
inline bool RateListed(const std::string& reply, uint32_t rate) {
    if (reply.rfind("rates", 0) != 0) return false;
    if (reply.find(" any") != std::string::npos) return true;
    const std::string r = " " + std::to_string(rate);
    for (size_t p = reply.find(r); p != std::string::npos; p = reply.find(r, p + 1)) {
        const size_t e = p + r.size();
        if (e >= reply.size() || reply[e] == ' ' || reply[e] == '\n' || reply[e] == '\r') return true;
    }
    return false;
}

// An app that asked whether one rate would do, was told no, and closed the
// driver without ever making its buffers (FL Studio does this: its warning, and
// no sound; laptop test of 1.1.0, 2026-12-22): that rate, to be said in the
// window. 0 when it made buffers (it plays), or asked about several rates (an app
// listing what the driver takes, as some do when they look at drivers), or was
// also told yes for another (it looked at both, as a test does).
inline uint32_t RateToTell(bool madeBuffers, bool saidYes, std::vector<uint32_t> refused) {
    if (madeBuffers || saidYes || refused.empty()) return 0;
    std::sort(refused.begin(), refused.end());
    refused.erase(std::unique(refused.begin(), refused.end()), refused.end());
    return refused.size() == 1 ? refused[0] : 0;
}

// "asked <rate> <app>", the driver's word to the router: false when not that.
inline bool ParseAsked(const std::string& arg, uint32_t& rate, std::string& app) {
    const size_t sp = arg.find(' ');
    if (sp == std::string::npos || sp == 0) return false;
    for (size_t i = 0; i < sp; ++i)
        if (arg[i] < '0' || arg[i] > '9') return false;
    if (sp > 7) return false;
    rate = static_cast<uint32_t>(std::stoul(arg.substr(0, sp)));
    app = arg.substr(sp + 1);
    if (rate < 8000 || rate > 768000 || app.empty() || app.size() > 64) return false;
    for (char& c : app)
        if (c == '"' || c == '\n' || c == '\r' || c == '\t') c = '\'';
    return true;
}

// An app asked for a sample rate Hovercraft Audio does not play at (protocol.h
// askedRate; owner, 2026-12-20: FL Studio asked 44100 on a 48000 device). The
// short line for the window, and the longer one for the log.
// A rate an app asked for when it closed the driver ("asked" from the driver),
// waited on before it is said: butt (through PortAudio) opens the driver once for
// each rate it tries, ten of them, and plays at the router's rate a moment later.
// Each was said: ten warnings in the Log, and the window kept "butt asks for 96000
// Hz" after butt had closed (laptop test of 1.2.0, 2026-12-22). Now one that comes
// onto the cables within the wait asked for nothing; one that does not (FL Studio,
// which gives up) is said, with the first rate it asked for.
struct AskWait {
    std::string app;
    uint32_t rate = 0;  // the first rate it asked for
    uint64_t at = 0;    // its last ask (the wait runs from there)
};

constexpr uint64_t kAskWaitMs = 3000;

inline void AskAdd(std::vector<AskWait>& waiting, const std::string& app, uint32_t rate, uint64_t now) {
    for (AskWait& w : waiting)
        if (w.app == app) {
            w.at = now;
            return;
        }
    waiting.push_back({app, rate, now});
}

// Every second or so: an app now on the cables (`playing`, by name) drops out;
// one waited on long enough is moved into `tell`.
inline void AskStep(std::vector<AskWait>& waiting, const std::set<std::string>& playing, uint64_t now,
                    std::vector<AskWait>& tell) {
    for (size_t i = 0; i < waiting.size();) {
        if (playing.count(waiting[i].app)) {
            waiting.erase(waiting.begin() + static_cast<long>(i));
        } else if (now - waiting[i].at >= kAskWaitMs) {
            tell.push_back(waiting[i]);
            waiting.erase(waiting.begin() + static_cast<long>(i));
        } else {
            ++i;
        }
    }
}

inline std::string AskedRateLine(const std::string& app, uint32_t asked, uint32_t rate) {
    return app + " asks for " + std::to_string(asked) + " Hz; Hovercraft Audio plays at " + std::to_string(rate) + " Hz.";
}

inline std::string AskedRateHelp(const std::string& app, uint32_t asked, uint32_t rate) {
    return "Set " + app + " to " + std::to_string(rate) + " Hz in its audio settings, or choose " + std::to_string(asked) +
           " Hz in Hovercraft Audio's Settings tab (every app then plays at " + std::to_string(asked) +
           " Hz, if the sound device takes it).";
}

}  // namespace ar
