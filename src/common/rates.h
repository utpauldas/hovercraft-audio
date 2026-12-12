// Hovercraft Audio - the router's answer to "rates": which sample rates an app
// alone on the router may ask for.
// Copyright (C) 2026 Samz Paul. Licensed under the GNU GPL version 3.
#pragma once

#include <cstdint>
#include <string>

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

}  // namespace ar
