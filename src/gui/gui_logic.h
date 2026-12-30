// Hovercraft Audio - the window's logic that needs no screen: cables from the
// routes and routes from cables, presets on disk, when to read the router.
// Copyright (C) 2026 Samz Paul. Licensed under the GNU GPL version 3.
//
// Kept apart from gui.cpp (which draws with Dear ImGui) so the unit tests can
// check it: every bug fixed here has a test in src/tests/gui_logic_tests.inc
// (review, 2026-12-12).
#pragma once

#include <windows.h>

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cwchar>
#include <filesystem>
#include <fstream>
#include <limits>
#include <map>
#include <set>
#include <sstream>
#include <string>
#include <tuple>
#include <vector>

#include "routes.h"

namespace ar::gui {

inline std::string Utf8(const std::wstring& w) {
    const int n = WideCharToMultiByte(CP_UTF8, 0, w.c_str(), -1, nullptr, 0, nullptr, nullptr);
    std::string s(static_cast<size_t>(n > 0 ? n - 1 : 0), '\0');
    if (n > 1) WideCharToMultiByte(CP_UTF8, 0, w.c_str(), -1, s.data(), n, nullptr, nullptr);
    return s;
}

inline std::wstring Wide(const std::string& s) {
    const int n = MultiByteToWideChar(CP_UTF8, 0, s.c_str(), -1, nullptr, 0);
    std::wstring w(static_cast<size_t>(n > 0 ? n - 1 : 0), L'\0');
    if (n > 1) MultiByteToWideChar(CP_UTF8, 0, s.c_str(), -1, w.data(), n);
    return w;
}

// One field of a router line: key=value, or key="value with spaces".
inline std::string Field(const std::string& line, const std::string& key) {
    const std::string k = " " + key + "=";
    size_t p = (" " + line).find(k);
    if (p == std::string::npos) return {};
    p += k.size() - 1;
    if (p < line.size() && line[p] == '"') {
        const size_t e = line.find('"', p + 1);
        return line.substr(p + 1, e == std::string::npos ? std::string::npos : e - p - 1);
    }
    const size_t e = line.find(' ', p);
    return line.substr(p, e == std::string::npos ? std::string::npos : e - p);
}

inline long Num(const std::string& line, const std::string& key) { return std::atol(Field(line, key).c_str()); }

inline std::string Lower(std::string s) {
    for (char& c : s) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    return s;
}

// ---------------------------------------------------------------------------
// Boxes, ports and cables

// A box as the logic sees it (gui.cpp's Box adds its title and place). "dev:in"
// is the device's inputs (it sends), "dev:out" its outputs (it receives),
// "sound:<program>" an app's own sound from Windows (it sends, two channels),
// any other an app on the driver: it sends from its outputs and receives into
// its inputs.
struct Node {
    std::string key;
    std::string app;  // the name the router knows the app by (empty for the device; the program for a sound box)
    bool devIn = false, devOut = false;
    bool sound = false;            // an app's own sound from Windows ("sound:<program>" in routes)
    int slot = -1;                 // the app's slot in the router (the sound box's number for a sound box); -1 for the device
    std::vector<int> inCh, outCh;  // channels shown on the left (receive) and right (send), 0-based
};

struct PortRef {
    std::string box;
    bool send = false;  // right side: an output that sends
    int ch = 0;         // 0-based
    bool operator<(const PortRef& o) const { return std::tie(box, send, ch) < std::tie(o.box, o.send, o.ch); }
    bool operator==(const PortRef& o) const { return box == o.box && send == o.send && ch == o.ch; }
};

using PortPair = std::pair<PortRef, PortRef>;  // (send side, receive side)

struct Cable {
    int route = -1;  // which route makes it
    PortRef from;    // send side
    PortRef to;      // receive side
};

inline const std::vector<int>& Chans(const Node& b, bool send) { return send ? b.outCh : b.inCh; }

inline int RowOf(const Node& b, bool send, int ch) {
    const auto& v = Chans(b, send);
    const auto it = std::find(v.begin(), v.end(), ch);
    return it == v.end() ? -1 : static_cast<int>(it - v.begin());
}

template <class B>
const B* FindBox(const std::vector<B>& boxes, const std::string& key) {
    for (const B& b : boxes)
        if (b.key == key) return &b;
    return nullptr;
}

// An app's own sound ("sound:chrome") is only ever its own box, by the
// program's name as the router compares it: an app on the driver called
// "chrome" never gets its cables, and "*" never takes the sound boxes in, as
// in the router's plan.
inline bool SpecMatches(const ar::PortSpec& spec, const Node& b) {
    if (spec.device) return spec.output ? b.devOut : b.devIn;
    if (spec.sound || b.sound) return spec.sound && b.sound && Lower(spec.app) == Lower(b.app);
    return !b.devIn && !b.devOut && ar::MatchApp(spec.app, b.app);
}

// Two boxes the router tells apart by name only: two copies of one program on
// the driver. A sound box is never one of them with an app (same name or not).
inline bool SameToRouter(const Node& a, const Node& b) {
    return !a.app.empty() && a.sound == b.sound && a.app == b.app;
}

inline bool IsWild(const ar::Route& r) {
    return r.src.app.find('*') != std::string::npos || r.dst.app.find('*') != std::string::npos;
}

// Box keys for the apps, in the order the router lists them: "app:<name>",
// and "app:<name>#2" for a second copy of the same program. Keyed by name
// alone, two copies shared one box: drawn on top of each other, every cable
// listed twice, and a disconnect then wrote overlapping routes that played
// channels twice (review, 2026-12-12). The first copy keeps the plain key, so
// its box stays where it was put last time.
struct AppKey {
    std::string key;
    int copy = 1;
};

inline std::vector<AppKey> AppKeys(const std::vector<std::string>& names) {
    std::vector<AppKey> out;
    std::map<std::string, int> seen;
    for (const std::string& n : names) {
        const int copy = ++seen[n];
        out.push_back({"app:" + n + (copy > 1 ? "#" + std::to_string(copy) : std::string()), copy});
    }
    return out;
}

// Calls f(sendBox, receiveBox) for every pair of boxes a route joins. "*"
// never feeds an app to itself; like the router, "itself" is the same slot, so
// two copies of one program do feed each other (review, 2026-12-12: the
// window compared names and showed no cable where the router played one). A
// sound box's number is not an app's slot: "sound:chrome/out/1-2 -> */in/1-2"
// feeds the app in slot 0 too.
template <class B, class F>
void ForBoxPairs(const ar::Route& r, const std::vector<B>& boxes, F&& f) {
    const bool wild = IsWild(r);
    for (const Node& sb : boxes) {
        if (!SpecMatches(r.src, sb) || sb.devOut) continue;
        for (const Node& db : boxes) {
            if (!SpecMatches(r.dst, db) || db.devIn || db.sound) continue;
            if (wild && !sb.sound && sb.slot >= 0 && sb.slot == db.slot) continue;
            f(sb, db);
        }
    }
}

// The cables every route makes for the boxes there are now (only between
// channels the boxes show).
template <class B>
std::vector<Cable> Resolve(const std::vector<ar::Route>& routes, const std::vector<B>& boxes) {
    std::vector<Cable> out;
    std::vector<std::pair<int, int>> pairs;
    for (size_t i = 0; i < routes.size(); ++i) {
        ar::RoutePairs(routes[i], pairs);
        ForBoxPairs(routes[i], boxes, [&](const Node& sb, const Node& db) {
            for (const auto& [a, b] : pairs) {
                if (RowOf(sb, true, a) < 0 || RowOf(db, false, b) < 0) continue;
                out.push_back({static_cast<int>(i), {sb.key, true, a}, {db.key, false, b}});
            }
        });
    }
    return out;
}

// ---------------------------------------------------------------------------
// Routes from channel pairs

// The route side for a box: dev/in, <app>/out or sound:<program>/out when it
// sends, dev/out or <app>/in when it receives (channels still to be set). A
// sound box stays sound:<program>: made into a plain "<program>/out" it would
// have been a route from an app on the driver of that name.
inline ar::PortSpec SideOf(const Node& b, bool send) {
    ar::PortSpec p;
    p.device = b.devIn || b.devOut;
    p.sound = !p.device && b.sound;
    p.app = p.device ? std::string() : b.app;
    p.output = p.device ? !send : send;
    return p;
}

// What the router tells a side by: routes know apps by name (in any case),
// so two copies of one program are one side to them; an app's own sound is
// another side than an app on the driver with the same name.
inline std::string PortKey(const ar::PortSpec& p) {
    const std::string app = p.device ? std::string("dev") : (p.sound ? "sound:" : "") + Lower(p.app);
    return app + (p.output ? "/out" : "/in");
}

inline std::string SideKey(const Node& b, bool send) { return PortKey(SideOf(b, send)); }

// Channel pairs (send, receive; 0-based) joined into runs a route can hold:
// one to one (1-4 -> 3-6), one fanned out (1 -> 1-4) or summed (1-4 -> 1).
struct Run {
    int s0, s1, d0, d1;  // 0-based, inclusive
};

inline std::vector<Run> JoinRuns(std::vector<std::pair<int, int>> pairs) {
    std::sort(pairs.begin(), pairs.end());
    pairs.erase(std::unique(pairs.begin(), pairs.end()), pairs.end());
    std::vector<Run> runs;
    size_t i = 0;
    while (i < pairs.size()) {
        Run run{pairs[i].first, pairs[i].first, pairs[i].second, pairs[i].second};
        size_t j = i + 1;
        int ds = 0, dd = 0;  // the run's step, from its second pair
        if (j < pairs.size()) {
            const int a = pairs[j].first - run.s1, b = pairs[j].second - run.d1;
            if ((a == 1 && b == 1) || (a == 0 && b == 1) || (a == 1 && b == 0)) ds = a, dd = b;
        }
        if (ds || dd) {
            while (j < pairs.size() && pairs[j].first == run.s1 + ds && pairs[j].second == run.d1 + dd) {
                run.s1 += ds;
                run.d1 += dd;
                ++j;
            }
        }
        runs.push_back(run);
        i = j;
    }
    return runs;
}

// Routes between two sides for a set of channel pairs, all at one level.
inline std::vector<ar::Route> RoutesFromPairs(const ar::PortSpec& src, const ar::PortSpec& dst,
                                              const std::vector<std::pair<int, int>>& pairs, float gainDb) {
    std::vector<ar::Route> out;
    for (const Run& run : JoinRuns(pairs)) {
        ar::Route r;
        r.src = src;
        r.dst = dst;
        r.src.first = run.s0 + 1;
        r.src.last = run.s1 + 1;
        r.dst.first = run.d0 + 1;
        r.dst.last = run.d1 + 1;
        r.gainDb = gainDb;
        out.push_back(r);
    }
    return out;
}

// Routes for a set of (send, receive) port pairs, runs of channels joined.
// Pairs that are one to the router (two copies of one program) give one route,
// never two that overlap and play twice (review, 2026-12-12).
template <class B>
std::vector<ar::Route> RoutesFor(const std::vector<B>& boxes, const std::vector<PortPair>& pairs, float gainDb) {
    struct Group {
        const Node* src = nullptr;
        const Node* dst = nullptr;
        std::vector<std::pair<int, int>> chans;
    };
    std::map<std::pair<std::string, std::string>, Group> groups;
    for (const auto& [from, to] : pairs) {
        const B* sb = FindBox(boxes, from.box);
        const B* db = FindBox(boxes, to.box);
        if (!sb || !db) continue;
        Group& g = groups[{SideKey(*sb, true), SideKey(*db, false)}];
        if (!g.src) g.src = sb, g.dst = db;
        g.chans.push_back({from.ch, to.ch});
    }
    std::vector<ar::Route> out;
    for (const auto& [key, g] : groups)
        for (const ar::Route& r : RoutesFromPairs(SideOf(*g.src, true), SideOf(*g.dst, false), g.chans, gainDb)) out.push_back(r);
    return out;
}

// Every cable drawn between the same two ports as one of `chosen` (two routes
// that overlap draw one cable twice): taking it out takes out both.
inline std::vector<Cable> SameCables(const std::vector<Cable>& all, const std::vector<Cable>& chosen) {
    std::vector<Cable> out;
    for (const Cable& c : all)
        for (const Cable& x : chosen)
            if (c.from == x.from && c.to == x.to) {
                out.push_back(c);
                break;
            }
    for (const Cable& x : chosen) {  // (one no longer drawn still names its route)
        bool there = false;
        for (const Cable& c : out) there = there || (c.route == x.route && c.from == x.from && c.to == x.to);
        if (!there) out.push_back(x);
    }
    return out;
}

// The routes with some cables taken out.
struct Cut {
    std::vector<ar::Route> routes;
    bool pinned = false;  // a route for several apps kept a taken-out channel for the others, as routes of their own
    bool shared = false;  // a cable of a program open twice: both copies lose it (routes know apps by name)
    // Routes with a '*' that lost channel pairs: apps that open later no
    // longer get them; only the apps open now keep them, as routes of their
    // own. The message said "the other apps keep it" (1.0.0 bug round, 2026-12-13).
    struct Narrowed {
        std::string route;                      // the route as it was
        std::vector<std::pair<int, int>> pairs;  // the pairs it lost (send, receive; 0-based)
    };
    std::vector<Narrowed> narrowed;
};

// Only the taken-out channel pairs leave a route: it keeps its other channels
// (also those an app has not switched on, or the device does not have now),
// its own app pattern ("Ableton Live*", "*") and its level; a range is split
// where a pair left from its middle. Before, a touched route was made again
// from the cables shown at that moment, under the app's exact name, and lost
// the rest (review, 2026-12-12). When a route joins several apps, the other
// apps open now keep a taken-out pair through routes of their own.
template <class B>
Cut WithoutCables(const std::vector<B>& boxes, const std::vector<ar::Route>& routes, const std::vector<Cable>& remove) {
    Cut out;
    std::vector<std::pair<int, int>> pairs;
    for (size_t i = 0; i < routes.size(); ++i) {
        const ar::Route& r = routes[i];
        std::set<std::pair<int, int>> cutPairs;
        std::set<std::tuple<std::string, int, std::string, int>> cutSides;  // as the router tells them apart
        for (const Cable& c : remove) {
            if (c.route != static_cast<int>(i)) continue;
            const B* sb = FindBox(boxes, c.from.box);
            const B* db = FindBox(boxes, c.to.box);
            if (!sb || !db) continue;
            cutPairs.insert({c.from.ch, c.to.ch});
            cutSides.insert({SideKey(*sb, true), c.from.ch, SideKey(*db, false), c.to.ch});
            for (const Node& o : boxes)
                if (o.key != sb->key && o.key != db->key && (SameToRouter(o, *sb) || SameToRouter(o, *db)))
                    out.shared = true;
        }
        if (cutPairs.empty()) {
            out.routes.push_back(r);
            continue;
        }
        ar::RoutePairs(r, pairs);
        std::vector<std::pair<int, int>> keep;
        for (const auto& p : pairs)
            if (!cutPairs.count(p)) keep.push_back(p);
        for (const ar::Route& k : RoutesFromPairs(r.src, r.dst, keep, r.gainDb)) out.routes.push_back(k);
        if (IsWild(r)) out.narrowed.push_back({r.text(), std::vector<std::pair<int, int>>(cutPairs.begin(), cutPairs.end())});

        struct Group {
            const Node* src = nullptr;
            const Node* dst = nullptr;
            std::vector<std::pair<int, int>> chans;
        };
        std::map<std::pair<std::string, std::string>, Group> pinned;
        ForBoxPairs(r, boxes, [&](const Node& sb, const Node& db) {
            // (Never a route from a program to the same name: without the '*'
            // it would feed each copy to itself. An app's own sound into an
            // app on the driver of that name is no such loop.)
            if (IsWild(r) && !sb.sound && !sb.app.empty() && ar::MatchApp(sb.app, db.app)) return;
            const std::string s = SideKey(sb, true), d = SideKey(db, false);
            for (const auto& p : pairs) {
                if (!cutPairs.count(p) || cutSides.count({s, p.first, d, p.second})) continue;
                Group& g = pinned[{s, d}];
                if (!g.src) g.src = &sb, g.dst = &db;
                g.chans.push_back(p);
            }
        });
        for (const auto& [key, g] : pinned) {
            for (const ar::Route& k : RoutesFromPairs(SideOf(*g.src, true), SideOf(*g.dst, false), g.chans, r.gainDb))
                out.routes.push_back(k);
            out.pinned = true;
        }
    }
    return out;
}

// ---------------------------------------------------------------------------
// What a change of cables says (1.0.0 bug round, 2026-12-13)

// "1", "5→7": a channel pair of a route, 1-based.
inline std::string PairText(const std::pair<int, int>& p) {
    return p.first == p.second ? std::to_string(p.first + 1)
                               : std::to_string(p.first + 1) + "\xE2\x86\x92" + std::to_string(p.second + 1);
}

// Taking a cable out of a route with a '*' takes that channel from every app
// the route will match later too: said, instead of "the other apps on that
// route keep it" (they keep it only while they are open).
inline std::string DisconnectMessage(size_t cables, const Cut& cut) {
    std::string m = "Disconnected " + std::to_string(cables) + (cables == 1 ? " cable." : " cables.");
    if (cut.pinned) m += " The other apps open now keep those channels, as routes of their own.";
    for (size_t i = 0; i < cut.narrowed.size() && i < 2; ++i) {
        const Cut::Narrowed& n = cut.narrowed[i];
        std::string list;
        for (size_t k = 0; k < n.pairs.size() && k < 4; ++k) list += (k ? ", " : "") + PairText(n.pairs[k]);
        if (n.pairs.size() > 4) list += " and " + std::to_string(n.pairs.size() - 4) + " more";
        m += " Apps that open later no longer get channel" + std::string(n.pairs.size() == 1 ? " " : "s ") + list + " from " +
             n.route + ".";
    }
    if (cut.narrowed.size() > 2)
        m += " The same goes for " + std::to_string(cut.narrowed.size() - 2) + " more route" +
             (cut.narrowed.size() == 3 ? "" : "s") + " with a *.";
    if (cut.shared) m += " Two copies of one program share their cables.";
    return m;
}

// Whether a box of these pairs has a twin: a program open twice is one name
// to the routes, so both copies get the cable (Connect said "1 cable").
template <class B>
bool PairsShared(const std::vector<B>& boxes, const std::vector<PortPair>& pairs) {
    for (const auto& [from, to] : pairs)
        for (const std::string* key : {&from.box, &to.box}) {
            const B* b = FindBox(boxes, *key);
            if (!b) continue;
            for (const Node& o : boxes)
                if (o.key != b->key && SameToRouter(o, *b)) return true;
        }
    return false;
}

inline std::string ConnectMessage(size_t made, size_t asked, bool shared) {
    std::string m = made == asked ? "Connected " + std::to_string(made) + (made == 1 ? " cable." : " cables.")
                                  : "Connected " + std::to_string(made) + " of " + std::to_string(asked) + " cables.";
    if (shared && made) m += " Two copies of one program share their cables.";
    return m;
}

// How a level is set, said in its tooltip (owner, 2026-12-22: in the new look the
// number has a box of its own beside the slider; before, a click on the slider
// opened one, and the slider jumped first).
inline constexpr const char* kLevelHow = "Drag the slider (double-click it for 0 dB), or type a number in the box beside it.";

// The level slider's tooltip: a route with a '*' is the level for every app
// it matches, now and later (it said "the level of this cable").
inline std::string LevelTip(const ar::Route& r, int cables) {
    std::string t;
    if (IsWild(r)) t = "The level of this route, for every app it matches (also apps that open later):\n" + r.text();
    else if (cables > 1) t = "The level of this cable's route; it sets all " + std::to_string(cables) + " cables of the route.";
    else t = "The level of this cable.";
    return t + "\n" + kLevelHow;
}

// ---------------------------------------------------------------------------
// Where boxes go

// Where app boxes never moved by hand go: a grid that wraps after `columns`,
// from column `firstColumn` on, each row as tall as its tallest box. They all
// went in one row, and with many apps Fit to window could not fit them (1.0.0 bug
// round, 2026-12-13). Up to `columns` apps it is the one row of before.
struct GridSpot {
    float x = 0.0f, y = 0.0f;
};

inline std::vector<GridSpot> AppGrid(const std::vector<float>& heights, int firstColumn, int columns, float columnW, float top,
                                     float gapY) {
    std::vector<GridSpot> out;
    if (columns < 1) columns = 1;
    float rowY = top, rowH = 0.0f;
    for (size_t i = 0; i < heights.size(); ++i) {
        const int c = static_cast<int>(i % static_cast<size_t>(columns));
        if (c == 0 && i > 0) {
            rowY += rowH + gapY;
            rowH = 0.0f;
        }
        out.push_back({(firstColumn + c) * columnW, rowY});
        rowH = std::max(rowH, heights[i]);
    }
    return out;
}

// The columns the apps take (the device's outputs go in the next one).
inline int GridColumnsUsed(size_t apps, int columns) { return static_cast<int>(std::min<size_t>(apps, static_cast<size_t>(columns))); }

// A box's place and size on the canvas.
struct Area {
    float x = 0.0f, y = 0.0f, w = 0.0f, h = 0.0f;
};

inline bool Overlap(const Area& a, const Area& b) {
    return a.x < b.x + b.w && b.x < a.x + a.w && a.y < b.y + b.h && b.y < a.y + a.h;
}

// The name a box shows for an app: the driver knows apps by their program's file
// name, which for some is not the name people know (laptop test of 1.1.0,
// 2026-12-22: "FL64", "reaper", "BitwigAudioEngine-X64-AVX2", Bitwig's sound
// running in a program of its own). Cables and the Log keep the file name.
inline std::string ShownAppName(const std::string& app) {
    const std::string l = Lower(app);
    struct Known {
        const char* file;
        bool prefix;
        const char* shown;
    };
    static const Known known[] = {
        {"fl64", false, "FL Studio"},           {"fl", false, "FL Studio"},
        {"bitwigaudioengine", true, "Bitwig Studio"}, {"reaper", false, "REAPER"},
        {"virtualdj", false, "VirtualDJ"},     {"mixxx", false, "Mixxx"},
        {"obs64", false, "OBS Studio"},        {"cubase", true, "Cubase"},
        {"studio one", false, "Studio One"},   {"rekordbox", false, "rekordbox"},
        {"serato dj pro", false, "Serato DJ Pro"},
    };
    for (const Known& k : known)
        if (k.prefix ? l.rfind(k.file, 0) == 0 : l == k.file) return k.shown;
    return app;
}

// Where a box not placed by hand goes: its own spot, or else straight below
// whatever box already lies there (also one moved by hand). A new app's box
// went to the spot a moved "Device out" had kept, and was drawn under it:
// the user saw only its cables looping back (GitHub issue #1, 2026-12-21).
inline GridSpot Unblocked(GridSpot want, float w, float h, const std::vector<Area>& taken, float gapY) {
    for (int guard = 0; guard < 1000; ++guard) {
        const Area me{want.x, want.y, w, h};
        const Area* hit = nullptr;
        for (const Area& t : taken)
            if (Overlap(me, t) && (!hit || t.y + t.h > hit->y + hit->h)) hit = &t;
        if (!hit) break;
        want.y = hit->y + hit->h + gapY;
    }
    return want;
}

// Where the boxes go (owner, 2026-12-21): "Device in" always at the left
// side, "Device out" always at the right side, both half way down (owner,
// 2026-12-22; they were at the top), the apps
// in between one after another, and no box on another. A box moved by hand
// keeps its place; every other one is put round it: the devices to the side of
// everything (never pushed down), the others down below what is in their way.
struct LayoutBox {
    enum Kind { App, DevIn, DevOut, Sound };
    Area a;              // its place as the grid gives it (or as moved by hand)
    bool moved = false;  // moved by hand
    Kind kind = App;
};

// view: the part of the canvas the window shows (w 0: not known). Then the two
// device boxes keep to its left and right sides, `margin` in, half way down
// (owner, 2026-12-22: alone, Device out stood at the left of the window; then:
// both in the middle of their side, until dragged).
// The apps not moved by hand then go in rows between the two, as many to a row
// as fit (at most maxColumns), so Device out stays in sight (a narrow window had
// pushed it out to the right).
inline void PlaceBoxes(std::vector<LayoutBox>& boxes, float gapX, float gapY, Area view = {}, float margin = 0.0f,
                       int maxColumns = 6) {
    const bool docked = view.w > 0.0f;
    if (docked) {
        std::vector<LayoutBox*> apps;
        const float top = view.y + margin;  // (level with the two device boxes)
        float outW = 0.0f, colW = 0.0f;
        for (LayoutBox& b : boxes) {
            if (b.kind == LayoutBox::DevOut) outW = b.a.w;
            if (b.kind != LayoutBox::App || b.moved) continue;
            apps.push_back(&b);
            colW = std::max(colW, b.a.w + gapX);
        }
        if (!apps.empty()) {
            const float left = view.x + margin + colW;  // (the first column is Device in's)
            const float right = view.x + view.w - margin - outW;
            const int fit = static_cast<int>((right - left) / colW);
            std::vector<float> heights;
            for (const LayoutBox* b : apps) heights.push_back(b->a.h);
            const std::vector<GridSpot> grid = AppGrid(heights, 0, std::clamp(fit, 1, std::max(1, maxColumns)), colW, top, gapY);
            for (size_t i = 0; i < apps.size(); ++i) {
                apps[i]->a.x = left + grid[i].x;
                apps[i]->a.y = grid[i].y;
            }
        }
    }
    // Device in: at the left side, and left of every box moved by hand.
    LayoutBox* in = nullptr;
    for (LayoutBox& b : boxes)
        if (b.kind == LayoutBox::DevIn && !b.moved) in = &b;
    if (in) {
        const float x0 = in->a.x, y0 = in->a.y;
        if (docked) {
            // Half way down, with the apps' own sounds under it (as one column).
            float bottom = y0 + in->a.h;
            for (const LayoutBox& b : boxes)
                if (b.kind == LayoutBox::Sound && !b.moved) bottom = std::max(bottom, b.a.y + b.a.h);
            in->a.x = view.x + margin;
            in->a.y = view.y + std::max(margin, (view.h - (bottom - y0)) * 0.5f);
        }
        for (const LayoutBox& b : boxes)
            if (b.moved) in->a.x = std::min(in->a.x, b.a.x - in->a.w - gapX);
        for (LayoutBox& b : boxes)  // an app's own sound: under it, moved with it
            if (b.kind == LayoutBox::Sound && !b.moved) {
                b.a.x = in->a.x;
                b.a.y += in->a.y - y0;
            }
        (void)x0;
    }
    std::vector<Area> taken;
    for (const LayoutBox& b : boxes)
        if (b.moved || &b == in) taken.push_back(b.a);
    for (LayoutBox& b : boxes) {
        if (b.moved || &b == in || b.kind == LayoutBox::DevOut) continue;
        const GridSpot at = Unblocked({b.a.x, b.a.y}, b.a.w, b.a.h, taken, gapY);
        b.a.x = at.x;
        b.a.y = at.y;
        taken.push_back(b.a);
    }
    // Device out: at the right side, and right of every other box.
    for (LayoutBox& o : boxes) {
        if (o.kind != LayoutBox::DevOut || o.moved) continue;
        if (docked) {
            o.a.x = view.x + view.w - o.a.w - margin;
            o.a.y = view.y + std::max(margin, (view.h - o.a.h) * 0.5f);
        }
        for (const LayoutBox& b : boxes)
            if (&b != &o) o.a.x = std::max(o.a.x, b.a.x + b.a.w + gapX);
    }
}

// The view's zoom: the wheel and Zoom In/Out stay within these. Fit to window may go
// as low as what fits every box (it stopped at 0.3 and could not fit many
// apps), never above 1.5 (1.0.0 bug round, 2026-12-13).
constexpr float kZoomMin = 0.1f, kZoomMax = 2.5f, kFitZoomMax = 1.5f;

// The zoom the window starts at (owner, 2026-12-22: boxes far apart left the
// window at a zoom where nothing could be read; 1.05 is the zoom the owner chose
// as clear): never smaller on opening, a bigger one kept.
constexpr float kStartZoom = 1.05f;
inline float StartZoom(float saved) { return std::clamp(std::max(saved, kStartZoom), kZoomMin, kZoomMax); }

inline float FitZoom(float canvasW, float canvasH, float worldW, float worldH, float dpi) {
    return std::clamp(std::min(canvasW / (worldW * dpi), canvasH / (worldH * dpi)), kZoomMin, kFitZoomMax);
}

// Fit to window (laptop test of 1.2.0, 2026-12-22): it fitted every box where it stood,
// the device boxes too, which keep to the window's sides, so it never zoomed in
// (five apps in a big window: every box tiny, half the window empty). Now: the
// largest zoom (at most kFitZoomMax) at which every box is in the window, laid
// out as the window lays them out (PlaceBoxes); the view's top left in x, y.
// Boxes placed by hand stay where they are: the view starts left of and above
// them, with room for Device in's column.
struct Fit {
    float zoom = 1.0f, x = 0.0f, y = 0.0f;
};

inline Fit FitView(const std::vector<LayoutBox>& boxes, float canvasW, float canvasH, float dpi, float gapX, float gapY,
                   float marginPx) {
    bool moved = false;
    float mx = 0.0f, my = 0.0f, colW = 0.0f;
    for (const LayoutBox& b : boxes) {
        colW = std::max(colW, b.a.w + gapX);
        if (!b.moved) continue;
        mx = moved ? std::min(mx, b.a.x) : b.a.x;
        my = moved ? std::min(my, b.a.y) : b.a.y;
        moved = true;
    }
    Fit f;
    for (float z = kFitZoomMax;; z = std::max(kZoomMin, z / 1.06f)) {
        const float s = z * dpi, m = marginPx / s;
        Area view{0.0f, 0.0f, canvasW / s, canvasH / s};
        if (moved) {
            view.x = mx - m - colW;
            view.y = my - m;
        }
        std::vector<LayoutBox> lay = boxes;
        PlaceBoxes(lay, gapX, gapY, view, m);
        bool fits = true;
        for (const LayoutBox& b : lay)
            fits = fits && b.a.x >= view.x - 0.5f && b.a.y >= view.y - 0.5f && b.a.x + b.a.w <= view.x + view.w + 0.5f &&
                   b.a.y + b.a.h <= view.y + view.h + 0.5f;
        f = {z, view.x, view.y};
        if (fits || z <= kZoomMin) return f;
    }
}

// The empty part of the cables' area (owner, 2026-12-22: a hand, to grab and
// move the whole view; it drew a box before). A left press there: the hand
// (a drag moves the view, a click alone clears the choice); with Ctrl a box
// that chooses the ports in it (Ctrl+Shift: added to the ones chosen). Turned
// off, nothing is chosen: the hand only.
enum class EmptyPress { Hand, Box, BoxAdd };
inline EmptyPress OnEmptyPress(bool ctrl, bool shift, bool off) {
    if (ctrl && !off) return shift ? EmptyPress::BoxAdd : EmptyPress::Box;
    return EmptyPress::Hand;
}
// The cursor there: 2 the closed hand while the view moves, 1 the open hand
// over the empty space (not with Ctrl, which draws a box), 0 as usual.
inline int HandCursor(bool viewMoving, bool overEmpty, bool ctrl) {
    if (viewMoving) return 2;
    return overEmpty && !ctrl ? 1 : 0;
}

// Center (owner, 2026-12-22: Center and Fit to window, both): the boxes in the
// middle of the window at the zoom they have; the view's top left. The boxes
// never moved by hand keep to the view by themselves (PlaceBoxes), so the
// middle of the boxes moved by hand goes to the middle of the window; with
// none, the view stays where it is.
struct ViewAt {
    float x = 0.0f, y = 0.0f;
};

inline ViewAt CenterView(const std::vector<LayoutBox>& boxes, float canvasW, float canvasH, float zoom, float dpi,
                         ViewAt now) {
    float l = 0.0f, t = 0.0f, r = 0.0f, b = 0.0f;
    bool any = false;
    for (const LayoutBox& x : boxes) {
        if (!x.moved) continue;
        l = any ? std::min(l, x.a.x) : x.a.x;
        t = any ? std::min(t, x.a.y) : x.a.y;
        r = any ? std::max(r, x.a.x + x.a.w) : x.a.x + x.a.w;
        b = any ? std::max(b, x.a.y + x.a.h) : x.a.y + x.a.h;
        any = true;
    }
    const float s = zoom * dpi;
    if (!any || s <= 0.0f) return now;
    return {(l + r) * 0.5f - canvasW / s * 0.5f, (t + b) * 0.5f - canvasH / s * 0.5f};
}

// ---------------------------------------------------------------------------
// Choosing

// Every cable between two boxes, both ways (Disconnect with two boxes chosen;
// it took out only 1-1, 2-2..., review 2026-12-12).
inline std::vector<Cable> CablesBetween(const std::vector<Cable>& cables, const std::string& a, const std::string& b) {
    std::vector<Cable> out;
    for (const Cable& c : cables)
        if ((c.from.box == a && c.to.box == b) || (c.from.box == b && c.to.box == a)) out.push_back(c);
    return out;
}

// Connect with two boxes chosen: the first one's outputs into the second
// one's inputs, channel by channel; `pairs` gets those not made yet. Cables
// from the first to the second that run another way already are left alone:
// 1-1, 2-2 was added on top of them (review, 2026-12-12).
enum class BoxPlan { None, Some, Already, OtherWay };

template <class B>
BoxPlan PlanBoxes(const B& a, const B& b, const std::vector<Cable>& cables, std::vector<PortPair>& pairs) {
    pairs.clear();
    std::vector<PortPair> plan;
    for (size_t i = 0; i < std::min(a.outCh.size(), b.inCh.size()); ++i)
        plan.push_back({{a.key, true, a.outCh[i]}, {b.key, false, b.inCh[i]}});
    if (plan.empty()) return BoxPlan::None;
    auto planned = [&](const Cable& c) {
        for (const PortPair& p : plan)
            if (p.first == c.from && p.second == c.to) return true;
        return false;
    };
    for (const Cable& c : cables)
        if (c.from.box == a.key && c.to.box == b.key && !planned(c)) return BoxPlan::OtherWay;
    for (const PortPair& p : plan) {
        bool made = false;
        for (const Cable& c : cables) made = made || (c.from == p.first && c.to == p.second);
        if (!made) pairs.push_back(p);
    }
    return pairs.empty() ? BoxPlan::Already : BoxPlan::Some;
}

// How many of the pairs asked for are cables now ("Connected N cables" said
// what was asked, not what was made: review, 2026-12-12).
inline size_t CountMade(const std::vector<PortPair>& pairs, const std::vector<Cable>& cables) {
    size_t n = 0;
    for (const PortPair& p : pairs)
        for (const Cable& c : cables)
            if (c.from == p.first && c.to == p.second) {
                ++n;
                break;
            }
    return n;
}

// Chosen ports and boxes of apps that left (or channels switched off) are
// chosen no more: Connect and Disconnect acted on them (review, 2026-12-12).
template <class B>
void PrunePicks(const std::vector<B>& boxes, std::set<PortRef>& picked, std::vector<std::string>& pickedBoxes) {
    for (auto it = picked.begin(); it != picked.end();) {
        const B* b = FindBox(boxes, it->box);
        if (!b || RowOf(*b, it->send, it->ch) < 0) it = picked.erase(it);
        else ++it;
    }
    pickedBoxes.erase(std::remove_if(pickedBoxes.begin(), pickedBoxes.end(),
                                     [&](const std::string& k) { return !FindBox(boxes, k); }),
                      pickedBoxes.end());
}

// ---------------------------------------------------------------------------
// Talking to the router

// The routes from the router's "routes" reply ("1: <route>" lines, or "(no
// routes)"). False when no answer came: the window keeps the routes it has
// (review, 2026-12-12: one lost answer emptied the list, and a level or a
// disconnect made then would have written that empty list back).
inline bool RoutesFromReply(const std::string& reply, std::vector<ar::Route>& routes) {
    if (reply.empty() || reply.rfind("error", 0) == 0) return false;
    std::istringstream in(reply);
    std::string line, text;
    while (std::getline(in, line)) {
        const size_t colon = line.find(": ");
        if (colon != std::string::npos && std::isdigit(static_cast<unsigned char>(line[0])))
            text += line.substr(colon + 2) + "\n";
    }
    std::vector<std::string> errors;
    routes = ar::ParseRoutes(text, errors);
    return true;
}

// The router's log numbers its lines from 1 again when another router runs
// (turned off and on, updated, or after a crash). The window kept asking for
// lines after the old number and missed the new router's (review, 2026-12-12).
inline bool NewRouterRun(unsigned long seenPid, unsigned long pid) { return seenPid && pid && pid != seenPid; }

// A warning or problem in the router's log is new on the Log tab unless the
// tab is open, or it was already there when the tab was last looked at: the
// same router run (its pid) at or below the line seen then. The window kept
// that only while it was open, so on every opening old lines lit the tab again
// (owner, 2026-12-12); a router run never seen (restarted, updated, crashed
// while the window was closed) still shows all of its own.
inline bool LogLineIsNew(int level, bool logOpen, unsigned long pid, unsigned long long seq, unsigned long seenPid,
                         unsigned long long seenSeq) {
    if (level < 1 || logOpen) return false;
    return !(pid && pid == seenPid && seq <= seenSeq);
}

// "log none <newest>" with a newest number below the one already read.
inline bool LogNumbersBelow(const std::string& reply, unsigned long long logSeq) {
    if (reply.rfind("log none ", 0) != 0) return false;
    return std::strtoull(reply.c_str() + 9, nullptr, 10) < logSeq;
}

// When to read the router again: every 150 ms while it runs, every 500 ms
// while it is off or starting (or the window is hidden); never in the middle
// of a drag on the cables or of the level slider. Only those: any field with
// the keyboard (the preset's name) blocked every read, even the router
// starting (review, 2026-12-12).
inline bool RefreshDue(unsigned long long now, unsigned long long last, bool fast, bool dragging, bool levelEditing) {
    if (dragging || levelEditing) return false;
    return now - last >= (fast ? 150u : 500u);
}

// The level a cable may have: what the slider shows, rounded to 0.1 dB. A
// typed +20 went to the router, which refused it unseen (review, 2026-12-12).
constexpr float kLevelMin = -60.0f, kLevelMax = 12.0f;

inline float LevelToSend(float db) { return std::clamp(std::round(db * 10.0f) / 10.0f, kLevelMin, kLevelMax); }

// The slider follows how far the mouse moved since it was pressed, not where the
// mouse is: pressing it never makes it jump (owner, 2026-12-22). width: its
// length on screen.
inline float LevelFromDrag(float from, float dx, float width) {
    if (width <= 0.0f) return from;
    return std::clamp(from + dx / width * (kLevelMax - kLevelMin), kLevelMin, kLevelMax);
}

// Where the slider's knob stands: 0 at the left end, 1 at the right.
inline float LevelShare(float db) { return (std::clamp(db, kLevelMin, kLevelMax) - kLevelMin) / (kLevelMax - kLevelMin); }

// A number typed into a level's box: "-6", "-6 dB", "+3.5db", "-6,5"; false when
// it is not one. Kept within the slider.
inline bool ParseLevel(const std::string& text, float& db) {
    std::string s;
    for (char c : text) s += c == ',' ? '.' : c;
    const char* p = s.c_str();
    while (*p == ' ') ++p;
    char* end = nullptr;
    const float v = std::strtof(p, &end);
    if (end == p || !std::isfinite(v)) return false;
    std::string rest;
    for (const char* q = end; *q; ++q)
        if (*q != ' ') rest += static_cast<char>(std::tolower(static_cast<unsigned char>(*q)));
    if (!rest.empty() && rest != "db") return false;
    db = std::clamp(v, kLevelMin, kLevelMax);
    return true;
}

// The router's words on one line, without "error" in front.
inline std::string Refusal(std::string r) {
    while (!r.empty() && (r.back() == '\n' || r.back() == '\r')) r.pop_back();
    if (r.rfind("error", 0) == 0) r.erase(0, 5);
    while (!r.empty() && r.front() == ' ') r.erase(0, 1);
    return r;
}

// "<what>: <the router's words>", or that it did not answer only when nothing
// came back. "Update: error ..." with a line break, "Start with Windows: error
// cannot write autostart.txt" were shown raw (1.0.0 bug round, 2026-12-13).
inline std::string ReplyProblem(const std::string& what, const std::string& reply) {
    return what + ": " + (reply.empty() ? std::string("Hovercraft Audio did not answer.") : Refusal(reply));
}

// Turning off refused: "did not answer: " with nothing after it, or "did not
// answer: error ..." (1.0.0 bug round, 2026-12-13).
inline std::string TurnOffProblem(const std::string& reply) {
    return reply.empty() ? std::string("Hovercraft Audio did not answer: it is still on.")
                         : "Hovercraft Audio did not turn off: " + Refusal(reply);
}

// hovercraft_audio.exe could not be started: Windows' own reason (it always
// said "missing"), and the likely cause when the file is gone or refused
// (1.0.0 bug round, 2026-12-13).
inline std::string StartFailedMessage(unsigned long err, std::string windowsText) {
    while (!windowsText.empty() && (windowsText.back() == '\n' || windowsText.back() == '\r' || windowsText.back() == ' ' ||
                                    windowsText.back() == '.'))
        windowsText.pop_back();
    const bool missing = err == ERROR_FILE_NOT_FOUND || err == ERROR_PATH_NOT_FOUND;
    const bool blocked = err == ERROR_ACCESS_DENIED || err == 225 /*ERROR_VIRUS_INFECTED*/ ||
                         err == 226 /*ERROR_VIRUS_DELETED*/ || err == 1260 /*ERROR_ACCESS_DISABLED_BY_POLICY*/;
    std::string m = std::string("Hovercraft Audio could not be started: ") +
                    (missing ? "hovercraft_audio.exe is missing next to this window's program"
                             : "Windows did not start hovercraft_audio.exe") +
                    " (Windows error " + std::to_string(err) + (windowsText.empty() ? "" : ": " + windowsText) + ").";
    if (missing || blocked) m += " An antivirus may have removed or blocked it: run the setup again.";
    return m;
}

// The message line under the cables, numbered each time something is said
// (the same words again too). Whatever was chosen, a cable or several or a
// sound box, took that line, and what was said meanwhile (a preset refused, a
// save, a device change) went unseen: said since the choice was made, it is
// shown in the chosen thing's row (1.0.0 bug round, 2026-12-13).
struct MessageLine {
    std::string text;
    unsigned long seq = 0;
    MessageLine& operator=(const std::string& t) {
        text = t;
        ++seq;
        return *this;
    }
    bool empty() const { return text.empty(); }
    const char* c_str() const { return text.c_str(); }
};

// "N cables chosen..." said for a right-drag: once those cables are gone (their
// app closed) it is not true any more, and goes (laptop test of 1.1.0, 2026-12-22).
inline bool ChosenCablesSaid(const MessageLine& m) {
    const size_t sp = m.text.find(' ');
    if (sp == std::string::npos || sp == 0) return false;
    for (size_t i = 0; i < sp; ++i)
        if (m.text[i] < '0' || m.text[i] > '9') return false;
    return m.text.compare(sp, 15, " cables chosen.") == 0;
}

// Whether the message was said after `seenSeq` (the number when the choice
// was made).
inline bool MessageIsNew(const MessageLine& m, unsigned long seenSeq) { return !m.empty() && m.seq != seenSeq; }

// ---------------------------------------------------------------------------
// Apps' own sound from Windows (Chrome, Spotify, any app that plays through
// Windows sound): a third kind of box beside the device and the apps on the
// driver, with two outputs, "sound:<program>/out/1-2" in routes. The program's
// name is what the router keys it by (lower case, no ".exe"): the title Windows
// gives ("Google Chrome") is known only while the app has sound.

// The box's key: never one of the apps' ("app:<name>"), so an app on the
// driver called "chrome" and Chrome's own sound are two boxes.
inline std::string SoundKey(const std::string& program) { return "sound:" + program; }

// A "sound slot=K name="chrome" pid=1234 state="plays"" line of "status".
struct SoundBoxInfo {
    int slot = -1;
    std::string name, state;
    unsigned long pid = 0;
};

inline bool SoundLine(const std::string& line, SoundBoxInfo& out) {
    if (line.rfind("sound slot=", 0) != 0) return false;
    out = SoundBoxInfo();
    out.slot = static_cast<int>(Num(line, "slot"));
    out.name = Field(line, "name");
    out.pid = std::strtoul(Field(line, "pid").c_str(), nullptr, 10);
    out.state = Field(line, "state");
    return !out.name.empty();
}

// A "sound K out L R" line of "peaks": the box's number and its two meters.
inline bool SoundPeaksLine(const std::string& line, int& slot, std::vector<float>& peaks) {
    std::istringstream in(line);
    std::string kind, number, side;
    if (!(in >> kind >> number >> side) || kind != "sound" || side != "out") return false;
    char* end = nullptr;
    const long k = std::strtol(number.c_str(), &end, 10);
    if (end == number.c_str() || *end || k < 0) return false;
    slot = static_cast<int>(k);
    peaks.clear();
    float f;
    while (in >> f) peaks.push_back(f);
    return true;
}

// An app that has sound in Windows now: a line of "sounds".
struct SoundApp {
    std::string app;    // the program ("chrome")
    std::string title;  // what Windows calls it ("Google Chrome")
    unsigned long pid = 0;
};

// The program of a "sound app=" line: quoted (app="serato dj pro"), or as
// routers before 1.0.0 wrote it, unquoted up to " pid=". Read up to the first
// space, a program whose name has one (Serato DJ Pro) could not be brought in
// (1.0.0 bug round, 2026-12-13).
inline std::string SoundAppProgram(const std::string& line) {
    const std::string k = "sound app=";
    if (line.rfind(k, 0) != 0) return {};
    if (line.size() > k.size() && line[k.size()] == '"') return Field(line, "app");
    const size_t e = line.find(" pid=", k.size());
    return line.substr(k.size(), e == std::string::npos ? std::string::npos : e - k.size());
}

// The apps "sounds" lists ("(no app has sound in Windows now)": none). False
// when no answer came, or the router refused.
inline bool SoundAppsFromReply(const std::string& reply, std::vector<SoundApp>& apps) {
    apps.clear();
    if (reply.empty() || reply.rfind("error", 0) == 0) return false;
    std::istringstream in(reply);
    std::string line;
    while (std::getline(in, line)) {
        if (line.rfind("sound app=", 0) != 0) continue;
        SoundApp a;
        a.app = SoundAppProgram(line);
        a.title = Field(line, "title");
        a.pid = std::strtoul(Field(line, "pid").c_str(), nullptr, 10);
        if (!a.app.empty()) apps.push_back(a);
    }
    return true;
}

// "Google Chrome (chrome)" in the list; "Spotify" alone when the title is
// the program's name.
inline std::string SoundMenuLabel(const SoundApp& a) {
    if (a.title.empty() || Lower(a.title) == Lower(a.app)) return a.title.empty() ? a.app : a.title;
    return a.title + " (" + a.app + ")";
}

// The app as the user knows it: Windows' title when it is known (the Volume
// mixer lists apps by it), else the program's name with a capital.
inline std::string SoundDisplayName(const std::string& program, const std::string& title) {
    if (!title.empty()) return title;
    std::string s = program;
    if (!s.empty()) s[0] = static_cast<char>(std::toupper(static_cast<unsigned char>(s[0])));
    return s;
}

// The router's state for a box, in a few letters for the box itself (empty
// while it plays) and in a sentence for its tooltip and menu.
inline std::string SoundStateShort(const std::string& state) {
    if (state.empty() || state == "plays") return {};
    if (state == "waiting") return "waiting";
    if (state == "the app is not running") return "not running";
    if (state == "no sound device yet") return "no device yet";
    if (state.rfind("Windows", 0) == 0 || state.rfind("this Windows", 0) == 0) return "refused";
    return "not playing";
}

inline std::string SoundStateLong(const std::string& state) {
    if (state.empty() || state == "plays") return "Its sound comes in.";
    if (state == "waiting") return "Waiting for its sound.";
    if (state == "the app is not running") return "The app is not running: its sound comes in when it is started.";
    if (state == "no sound device yet") return "No sound device yet: its sound comes in once Hovercraft Audio plays.";
    std::string s = state;
    s[0] = static_cast<char>(std::toupper(static_cast<unsigned char>(s[0])));
    return s.back() == '.' ? s : s + ".";
}

// The one thing to know: the app still plays on its own Windows output, so it
// is heard twice when that is Hovercraft Audio's output too. Muting it in
// Windows silences the copy as well (measured 2026-12-12), so the way is
// another output for it in Windows' Volume mixer.
inline std::string SoundAlsoPlays(const std::string& display) { return display + " also still plays on Windows."; }

inline std::string SoundOnlyHere(const std::string& display) {
    return "To hear it only through Hovercraft Audio, give " + display + " another output in Windows' Volume mixer.";
}

inline std::string SoundHint(const std::string& display) { return SoundAlsoPlays(display) + " " + SoundOnlyHere(display); }

// The command that brings an app's sound in, or takes it away. The router
// takes the whole rest of the line as the program's name, spaces and all, and
// refuses a '"': the name goes unquoted (1.0.0 bug round, 2026-12-13).
inline std::string CaptureCommand(bool add, const std::string& program) {
    return std::string(add ? "capture add " : "capture del ") + program;
}

// What "capture add <program>" and "capture del <program>" answered, said.
inline std::string CaptureAddMessage(const std::string& reply, const std::string& program, const std::string& display) {
    if (reply.empty()) return "Hovercraft Audio did not answer.";
    if (reply.rfind("ok (it is there already)", 0) == 0) return "Sound: " + program + " is there already.";
    if (reply.rfind("ok", 0) == 0)
        return "Sound: " + program + " is added: cable it like any other box. " + SoundAlsoPlays(display) +
               " (Press its box to see what to do.)";
    return "App sound: " + Refusal(reply);
}

inline std::string CaptureDelMessage(const std::string& reply, const std::string& program) {
    if (reply.empty()) return "Hovercraft Audio did not answer.";
    if (reply.rfind("ok", 0) == 0)
        return "Sound: " + program + " is taken out. Its cables stay in the routes: they come back if it is added again.";
    return "App sound: " + Refusal(reply);
}

// ---------------------------------------------------------------------------
// Presets: <state>\presets\<name>.txt, names in UTF-8 here and wide on disk.
// stem().string() turned them into the ANSI code page: a Bengali name threw
// (the window closed as the list opened), "Café" came back broken, so loading
// read nothing and took out every cable, and delete said done and kept the
// file (review, 2026-12-12).

// The folder, also before the router has said where its state is (then the
// one next to the window's program, as the Log tab does; it was "presets"
// under whatever folder the window was started in: review, 2026-12-12).
inline std::filesystem::path PresetDir(const std::string& stateDir, const std::wstring& fallbackStateDir) {
    return std::filesystem::path(stateDir.empty() ? fallbackStateDir : Wide(stateDir)) / L"presets";
}

inline std::filesystem::path PresetFile(const std::filesystem::path& dir, const std::string& name) {
    return dir / (Wide(name) + L".txt");
}

// Why a name cannot be a preset's file name, or empty when it can.
inline std::string PresetNameProblem(const std::string& name) {
    if (name.find_first_not_of(' ') == std::string::npos) return "Type a name for the preset first.";
    for (unsigned char c : name)
        if (c < 0x20 || std::string("\\/:*?\"<>|").find(static_cast<char>(c)) != std::string::npos)
            return "A preset's name cannot hold \\ / : * ? \" < > |";
    if (name.front() == '.' || name.front() == ' ' || name.back() == '.' || name.back() == ' ')
        return "A preset's name cannot start or end with a dot or a space.";
    // Names Windows keeps for devices, also with something after a dot ("nul.x").
    std::string base = name.substr(0, name.find('.'));
    while (!base.empty() && base.back() == ' ') base.pop_back();
    for (char& c : base) c = static_cast<char>(std::toupper(static_cast<unsigned char>(c)));
    static const char* kReserved[] = {"CON", "PRN", "AUX", "NUL", "COM1", "COM2", "COM3", "COM4", "COM5", "COM6", "COM7",
                                      "COM8", "COM9", "LPT1", "LPT2", "LPT3", "LPT4", "LPT5", "LPT6", "LPT7", "LPT8", "LPT9"};
    for (const char* r : kReserved)
        if (base == r) return "\"" + name + "\" is a name Windows keeps for itself: pick another.";
    return {};
}

// The user's presets, by name, sorted.
inline std::vector<std::string> ListPresets(const std::filesystem::path& dir) {
    std::vector<std::string> names;
    std::error_code ec;
    for (std::filesystem::directory_iterator it(dir, ec), end; !ec && it != end; it.increment(ec)) {
        std::error_code fe;
        if (!it->is_regular_file(fe)) continue;
        const std::filesystem::path& p = it->path();
        if (_wcsicmp(p.extension().c_str(), L".txt") == 0) names.push_back(Utf8(p.stem().wstring()));
    }
    std::sort(names.begin(), names.end());
    return names;
}

// False when the file cannot be read.
inline bool ReadPreset(const std::filesystem::path& file, std::string& text) {
    std::ifstream f(file, std::ios::binary);
    if (!f) return false;
    std::ostringstream ss;
    ss << f.rdbuf();
    if (f.bad()) return false;
    text = ss.str();
    return true;
}

// A preset's routes, or why not. Never every cable taken out because a file
// could not be read or holds a line the router would refuse.
inline bool PresetRoutes(const std::string& text, std::vector<ar::Route>& routes, std::string& why) {
    std::vector<std::string> errors;
    routes = ar::ParseRoutes(text, errors);
    if (!errors.empty()) {
        why = errors.front();
        return false;
    }
    return true;
}

// Writes next to it first and checks what was written, then puts it in
// place: a failed save never leaves half a preset (or none) behind.
inline bool WritePreset(const std::filesystem::path& file, const std::string& text, std::string& why) {
    std::error_code ec;
    std::filesystem::create_directories(file.parent_path(), ec);
    std::filesystem::path part = file;
    part += L".new";
    {
        std::ofstream f(part, std::ios::binary | std::ios::trunc);
        if (!f) {
            why = "cannot write in " + Utf8(file.parent_path().wstring());
            return false;
        }
        f << text;
        f.close();
        if (f.fail()) {
            why = "cannot write " + Utf8(part.filename().wstring());
            return false;
        }
    }
    std::string back;
    if (!ReadPreset(part, back) || back != text) {
        std::filesystem::remove(part, ec);
        why = "what was written does not read back";
        return false;
    }
    if (!MoveFileExW(part.c_str(), file.c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)) {
        // Read before the clean-up below, which sets its own (1.0.0 bug round, 2026-12-13).
        const DWORD err = GetLastError();
        std::filesystem::remove(part, ec);
        why = "cannot replace " + Utf8(file.filename().wstring()) + " (error " + std::to_string(err) + ")";
        return false;
    }
    return true;
}

// False, with why, when nothing was deleted.
inline bool DeletePreset(const std::filesystem::path& file, std::string& why) {
    std::error_code ec;
    if (std::filesystem::remove(file, ec)) return true;
    why = ec ? "Windows refused (error " + std::to_string(ec.value()) + ")" : std::string("it is not there any more");
    return false;
}

// The version, small beside the name in the window, so a user can say which
// one they have (owner, 2026-12-12). The window and the router come from one
// setup; when the running router is another version (started before an update
// and not since), both are named.
inline std::string VersionLabel(const std::string& window, const std::string& router) {
    if (router.empty() || router == window) return window;
    return window + " (running " + router + ")";
}

inline std::string VersionTip(const std::string& window, const std::string& router) {
    std::string t = "Hovercraft Audio " + window + ".";
    if (!router.empty() && router != window)
        t += " The Hovercraft Audio running now is " + router + ": it becomes " + window +
             " when it is turned off and on again (the ON/OFF switch at the right).";
    return t;
}

// ---------------------------------------------------------------------------
// The Settings tab (owner, 2026-12-13): the sample rate, the buffer, the
// microphone and Start with Windows, kept until changed there again.

// What the router has: its status' "settings" line. 0: the device's own.
struct ChosenSettings {
    bool known = false;      // the router said (an older one has no such line)
    int rate = 0, frames = 0;
    bool capture = false;
    std::vector<int> rates;  // the rates it may offer for this device
    std::string note;        // why the chosen rate is not the one playing
    // Windows sound (1.2.2): a buffer for Hovercraft Audio alone is chosen; the
    // buffers Windows shares on the device (0: an older router, or not known);
    // whether it has the device alone now; why Windows did not give it alone.
    bool alone = false;
    int smin = 0, smax = 0;
    int amin = 0;            // the smallest buffer the device runs at when held alone (0: not known)
    bool aloneNow = false;
    int aloneLost = 0;       // periods lost in the last 10 seconds while it has the device alone
    std::string aloneNote;
};

inline bool SettingsLine(const std::string& line, ChosenSettings& c) {
    if (line.rfind("settings ", 0) != 0) return false;
    c = ChosenSettings();
    c.known = true;
    c.rate = std::atoi(Field(line, "rate").c_str());
    c.frames = std::atoi(Field(line, "frames").c_str());
    c.capture = Field(line, "capture") == "1";
    std::string list = Field(line, "rates");
    size_t at = 0;
    while (at < list.size()) {
        size_t comma = list.find(',', at);
        if (comma == std::string::npos) comma = list.size();
        const int r = std::atoi(list.substr(at, comma - at).c_str());
        if (r > 0) c.rates.push_back(r);
        at = comma + 1;
    }
    c.note = Field(line, "note");
    c.alone = Field(line, "alone") == "1";
    c.smin = std::atoi(Field(line, "smin").c_str());
    c.smax = std::atoi(Field(line, "smax").c_str());
    c.amin = std::atoi(Field(line, "amin").c_str());
    c.aloneNow = Field(line, "alonenow") == "1";
    c.aloneLost = std::atoi(Field(line, "alonelost").c_str());
    c.aloneNote = Field(line, "alonenote");
    return true;
}

// The one "config" command Save sends: only what changed ("" when nothing
// did). The microphone is Windows sound's only (an interface's inputs are
// always there).
// alone (Windows sound, 1.2.2): the buffer chosen needs the device for
// Hovercraft Audio alone ("mode=auto": shared when Windows does not give it).
inline std::string SettingsCommand(const ChosenSettings& now, int rate, int frames, bool capture, bool windowsSound,
                                   bool alone = false) {
    std::string c;
    if (rate != now.rate) c += " rate=" + std::to_string(rate);
    if (frames != now.frames) c += " frames=" + std::to_string(frames);
    if (windowsSound && capture != now.capture) c += std::string(" capture=") + (capture ? "1" : "0");
    if (windowsSound && alone != now.alone) c += std::string(" mode=") + (alone ? "auto" : "shared");
    return c.empty() ? c : "config" + c;
}

// "480 frames (10.0 ms)" at that rate.
inline std::string FramesText(int frames, int rate) {
    char t[64];
    if (rate > 0) std::snprintf(t, sizeof t, "%d frames (%.1f ms)", frames, 1000.0 * frames / rate);
    else std::snprintf(t, sizeof t, "%d frames", frames);
    return t;
}

// ---------------------------------------------------------------------------
// Smaller buffers on Windows sound (1.2.2; owner, 2026-12-28, after a review:
// "the lowest buffer was 480 ... while Windows Audio goes down much more").
// Shared with other programs, Windows gives a built-in chip one buffer, most
// often 480 frames. Smaller ones need the device for Hovercraft Audio alone
// (Windows' exclusive mode): no other program plays on it then, which is the
// very thing sharing was chosen for (owner, 2026-12-10). So the Buffer list
// marks the shared sizes with a tick, offers the smaller ones below them, and
// asks before one is taken, saying what it costs.

// What a size in the Buffer list is on the device chosen:
//   No      not possible here: left out
//   Plain   an interface's (ASIO) size: no tick, nothing to warn of
//   Shared  Windows shares the device at it: a tick
//   Alone   smaller than Windows shares: the device for Hovercraft Audio alone
// fmin..fmax: the sizes the device allows as opened now (0: any); smin..smax:
// the sizes Windows shares (0: a router older than 1.2.2, which has no way to
// keep the device alone: the list is then as it was).
// amin: the smallest size the device runs at when held alone (0: not known);
// smaller ones are left out (asked for, they became that one: a laptop's
// Realtek chip took 144 frames for 128, 96 and 64).
enum class BufferKind { No, Plain, Shared, Alone };
inline BufferKind BufferKindOf(int frames, bool asio, int fmin, int fmax, int smin, int smax, int amin = 0) {
    if (asio) return fmax && (frames < fmin || frames > fmax) ? BufferKind::No : BufferKind::Plain;
    const int lo = smin ? smin : fmin, hi = smin ? smax : fmax;
    if (!hi) return BufferKind::Shared;  // not known: every size, Windows rounds it
    if (frames > hi) return BufferKind::No;
    if (frames >= lo) return BufferKind::Shared;
    if (!smin || (amin && frames < amin)) return BufferKind::No;
    return BufferKind::Alone;
}

// The sizes the Buffer list goes through, smallest first: the usual ones, and
// the device's own smallest when held alone if that is none of them (3 ms is
// 144 frames at 48 kHz, 133 at 44.1 kHz).
inline std::vector<int> BufferSizes(int smin, int amin) {
    std::vector<int> sizes = {64, 96, 128, 144, 192, 256, 384, 480, 512, 1024, 2048};
    if (smin > 0 && amin > 0 && amin < smin && std::find(sizes.begin(), sizes.end(), amin) == sizes.end()) {
        sizes.push_back(amin);
        std::sort(sizes.begin(), sizes.end());
    }
    return sizes;
}

// The Buffer field's own text: the size, and that it is for Hovercraft Audio alone.
inline std::string BufferText(int frames, int rate, bool alone) {
    return FramesText(frames, rate) + (alone ? ", alone" : "");
}

// The warning shown before a size that needs the device alone is taken.
inline std::string AloneWarning(int frames, int rate, int smin) {
    return "Windows shares this sound device with other programs down to " + FramesText(smin, rate) + ".\n\n" +
           "At " + FramesText(frames, rate) + " Hovercraft Audio takes the device for itself alone:\n" +
           "other programs (your browser, a video, Windows' own sounds) are silent on it,\n" +
           "and an app's own sound cannot come in as a box (App sound).\n" +
           "The apps on Hovercraft Audio play together as before.\n\n" +
           "A buffer with a tick shares the device again.";
}

// Under the Buffer field: what the sizes mean on this device.
inline std::string BufferHint(bool asio, int fmin, int fmax, int smin, int smax, int rate) {
    if (asio)
        return "Frames per buffer for every app; the interface may round it. Smaller: less delay; larger: safer "
               "against clicks.";
    if (smin > 0) {
        const std::string shared = smin == smax ? FramesText(smin, rate) + " only"
                                                : FramesText(smin, rate) + " and larger";
        return "With a tick, Windows shares the device and other programs keep their sound: here " + shared +
               ". A smaller buffer is less delay, and takes the device for Hovercraft Audio alone.";
    }
    if (fmin > 0 && fmin == fmax)
        return "On this device Windows gives " + FramesText(fmin, rate) +
               " only: a bigger or smaller buffer needs an interface's own ASIO driver.";
    return "Frames per buffer for every app; Windows may round it. Smaller: less delay; larger: safer against clicks.";
}

// Held alone, a device does not always keep time at the small buffers it
// offers (the studio's interface through its Windows driver, 2026-12-29: at
// 144, 256 and 384 frames hundreds of periods lost every 10 seconds; a
// laptop's own chip: none, or one in minutes). From this many periods lost in
// the last 10 seconds (one a second) the Settings say that the buffer does not
// work on this device.
constexpr int kAloneLostMany = 10;
inline bool AloneLosing(const ChosenSettings& c) { return c.alone && c.aloneNow && c.aloneLost >= kAloneLostMany; }

// Under that, once saved: what came of a buffer for Hovercraft Audio alone.
// warn: Windows did not give the device (it plays shared), with what to do
// (again: "Try again" helps); or it has the device and loses periods at this
// buffer all the time.
struct AloneSaid {
    std::string text;
    bool warn = false;
    bool again = false;
};
inline AloneSaid AloneLine(const ChosenSettings& c, int framesNow, int rateNow) {
    AloneSaid said;
    if (!c.alone) return said;
    if (c.aloneNow) {
        if (AloneLosing(c)) {
            said.warn = true;
            said.text = "This sound device does not keep time at " + FramesText(framesNow, rateNow) + ": " +
                        std::to_string(c.aloneLost) + " periods lost in the last 10 seconds, and each one is a click in "
                        "the sound. Choose a bigger buffer. If every buffer without a tick does this here, this device "
                        "has no smaller one that works: take the one with a tick.";
            return said;
        }
        said.text = "Hovercraft Audio has the sound device for itself: other programs are silent on it. A buffer with a "
                    "tick shares it again.";
        if (c.frames > 0 && framesNow > 0 && framesNow != c.frames)
            said.text += " The device took " + FramesText(framesNow, rateNow) + ", the nearest it has to " +
                         std::to_string(c.frames) + ".";
        return said;
    }
    if (c.aloneNote.empty()) return said;  // (not opened yet: nothing to say)
    said.warn = true;
    said.again = true;
    const std::string& n = c.aloneNote;
    const bool off = n.find("turned off in Windows") != std::string::npos;
    const bool held = n.find("held by another program") != std::string::npos;
    const bool rate = n.find("does not take") != std::string::npos;
    const std::string why = off ? "that is turned off in Windows' sound settings"
                          : held ? "another program holds the device"
                          : rate ? "the device does not take this sample rate that way" : n;
    said.text = "Windows did not give Hovercraft Audio the device alone (" + why + "): it plays shared, at " +
                FramesText(framesNow, rateNow) + ".";
    if (off)
        said.text += " To allow it: Windows' Sound settings > More sound settings > your device > Properties > Advanced > "
                     "tick \"Allow applications to take exclusive control of this device\", then press \"Try again\" "
                     "here.";
    else if (held)
        said.text += " Close the program that holds it, then press \"Try again\" here.";
    else if (rate)
        said.text += " Choose \"Windows' own\" sample rate and Save.";
    return said;
}


// ---------------------------------------------------------------------------
// Cable links (owner, 2026-12-20): several chosen cables get one more level of
// their own, a link level, added to each cable's own level, as a mixer's group
// fader does. Each linked cable gets a route of its own, so its own level can
// still be set alone (L and R one by one). Unlink keeps the sound as it is:
// the link's level stays in each cable's level.

struct Link {
    float gainDb = 0.0f;               // the link's level, added to each member's own
    std::vector<std::string> members;  // CableKey of each linked cable
    // Each member's own level, in the members' order; not a number where it is
    // not known (a link from a file of 1.2.0 or older: SyncOwnLevels works it out).
    // It was never kept, only worked out as the route's level less the link's:
    // once their sum had met the slider's end (-60 or +12 dB) it was lost, and
    // the link moved back played quiet cables far louder (audit of 1.2.0, GUI-1).
    std::vector<float> own;
};

// A level to 0.1 dB, as LevelToSend rounds it, but not kept within the slider.
inline float LevelRound(float db) { return std::round(db * 10.0f) / 10.0f; }

// A linked cable's own level as kept with its link; `otherwise` when it is not.
inline float KeptOwnLevel(const Link& l, const std::string& key, float otherwise) {
    for (size_t i = 0; i < l.members.size() && i < l.own.size(); ++i)
        if (l.members[i] == key && std::isfinite(l.own[i])) return l.own[i];
    return otherwise;
}

// ...or, not kept, as it was worked out before: what its route plays at less
// the link's level. What the cable's own slider shows.
inline float OwnLevel(const Link& l, const std::string& key, float routeDb) { return KeptOwnLevel(l, key, routeDb - l.gainDb); }

// A cable's own level set (its own slider, or as it is linked): kept as given,
// also where its sum with the link's level meets the slider's end.
inline void SetOwnLevel(Link& l, const std::string& key, float db) {
    l.own.resize(l.members.size(), std::numeric_limits<float>::quiet_NaN());
    for (size_t i = 0; i < l.members.size(); ++i)
        if (l.members[i] == key) l.own[i] = db;
}

// A cable as the router tells it apart: its two sides and channels
// ("virtualdj/out:1>dev/out:1"), the same for every copy of a program.
template <class B>
std::string CableKey(const std::vector<B>& boxes, const Cable& c) {
    const B* sb = FindBox(boxes, c.from.box);
    const B* db = FindBox(boxes, c.to.box);
    if (!sb || !db) return std::string();
    return SideKey(*sb, true) + ":" + std::to_string(c.from.ch + 1) + ">" + SideKey(*db, false) + ":" + std::to_string(c.to.ch + 1);
}

inline int LinkOf(const std::vector<Link>& links, const std::string& key) {
    for (size_t i = 0; i < links.size(); ++i)
        if (std::find(links[i].members.begin(), links[i].members.end(), key) != links[i].members.end()) return static_cast<int>(i);
    return -1;
}

// The links as comment lines (the router skips them): kept with the routes in
// undo steps and presets, so taking back a change takes back its link too.
// After a link's line, one with its cables' own levels in the same order
// ("# linkown", "?" for one not known; audit of 1.2.0, GUI-1). A window of
// 1.2.0 or older skips that line and works the own levels out as it always did.
inline std::string LinksText(const std::vector<Link>& links) {
    std::string out;
    for (const Link& l : links) {
        char g[32];
        std::snprintf(g, sizeof g, "%g", l.gainDb);
        out += "# link\t";
        out += g;
        for (const std::string& m : l.members) out += "\t" + m;
        out += "\n";
        if (l.own.empty() || l.own.size() != l.members.size()) continue;
        out += "# linkown";
        for (float o : l.own) {
            std::snprintf(g, sizeof g, "%g", o);
            out += std::string("\t") + (std::isfinite(o) ? g : "?");
        }
        out += "\n";
    }
    return out;
}

// A file without own levels (a preset or ini of 1.2.0 or older) loads as
// before: its links' own levels are not known, and SyncOwnLevels works them out.
inline std::vector<Link> ParseLinks(const std::string& text) {
    std::vector<Link> out;
    std::istringstream in(text);
    std::string line;
    bool linkBefore = false;  // the line before this one was a link's: its own levels may follow
    while (std::getline(in, line)) {
        if (!line.empty() && line.back() == '\r') line.pop_back();
        const bool ownLine = linkBefore && line.rfind("# linkown\t", 0) == 0;
        linkBefore = false;
        if (!ownLine && line.rfind("# link\t", 0) != 0) continue;
        std::vector<std::string> v;
        std::istringstream parts(line.substr(ownLine ? 10 : 7));
        std::string part;
        while (std::getline(parts, part, '\t'))
            if (!part.empty()) v.push_back(part);
        if (ownLine) {
            Link& l = out.back();
            if (v.size() != l.members.size()) continue;  // (not this link's: as if there were none)
            for (const std::string& o : v) {
                char* end = nullptr;
                const float db = std::strtof(o.c_str(), &end);
                l.own.push_back(end != o.c_str() && !*end && std::isfinite(db) ? db : std::numeric_limits<float>::quiet_NaN());
            }
            continue;
        }
        if (v.size() < 3) continue;  // a level and two cables at least
        Link l;
        l.gainDb = std::clamp(std::strtof(v[0].c_str(), nullptr), kLevelMin, kLevelMax);
        l.members.assign(v.begin() + 1, v.end());
        out.push_back(l);
        linkBefore = true;
    }
    return out;
}

// The chosen cables, one for each cable the router tells apart: the cables of
// two copies of one program are drawn twice and are one route (CableKey).
// Linked as drawn, the same route was written twice, and played twice as loud
// (audit of 1.2.0, GUI-7).
template <class B>
std::vector<Cable> DistinctCables(const std::vector<B>& boxes, const std::vector<Cable>& cables) {
    std::vector<Cable> out;
    std::set<std::string> seen;
    for (const Cable& c : cables) {
        const std::string key = CableKey(boxes, c);
        if (!key.empty() && seen.insert(key).second) out.push_back(c);
    }
    return out;
}

// The routes with each given cable on a route of its own at the given level
// (the other channels of a route it shared keep theirs). A cable given twice
// (the same one of two copies of a program) gets one route, at the first level.
template <class B>
std::vector<ar::Route> WithOwnLevels(const std::vector<B>& boxes, const std::vector<ar::Route>& routes, const std::vector<Cable>& cables,
                                     const std::vector<float>& gains) {
    std::vector<ar::Route> out = WithoutCables(boxes, routes, cables).routes;
    std::set<std::string> made;
    for (size_t i = 0; i < cables.size() && i < gains.size(); ++i) {
        if (!made.insert(CableKey(boxes, cables[i])).second) continue;
        for (const ar::Route& r : RoutesFor(boxes, std::vector<PortPair>{{cables[i].from, cables[i].to}}, LevelToSend(gains[i])))
            out.push_back(r);
    }
    return out;
}

// Takes cables out of the links (disconnected), their own levels with them: a
// link left with fewer than two cables ends.
inline std::vector<Link> WithoutMembers(std::vector<Link> links, const std::vector<std::string>& keys) {
    for (Link& l : links) {
        if (l.own.size() != l.members.size()) l.own.clear();
        for (size_t i = l.members.size(); i-- > 0;) {
            if (std::find(keys.begin(), keys.end(), l.members[i]) == keys.end()) continue;
            l.members.erase(l.members.begin() + static_cast<std::ptrdiff_t>(i));
            if (!l.own.empty()) l.own.erase(l.own.begin() + static_cast<std::ptrdiff_t>(i));
        }
    }
    links.erase(std::remove_if(links.begin(), links.end(), [](const Link& l) { return l.members.size() < 2; }), links.end());
    return links;
}

// A one-channel route's cable name (as CableKey): linked cables have routes of
// their own, also while their app is closed and no cable is drawn.
inline std::string RouteKey(const ar::Route& r) {
    if (r.src.count() != 1 || r.dst.count() != 1) return std::string();
    return PortKey(r.src) + ":" + std::to_string(r.src.first) + ">" + PortKey(r.dst) + ":" + std::to_string(r.dst.first);
}

// A link's level moved from `oldDb` to `newDb`: every route of it (open apps or
// not) plays at its own level plus the new link level, kept within the
// slider. The own level is the one kept with the link (audit of 1.2.0, GUI-1:
// taken from the route, it was gone once the sum had met -60 or +12 dB, and
// the link moved back played the cable louder); only where none is kept is it
// the route's level less the old link level, as before.
inline std::vector<ar::Route> WithLinkLevel(std::vector<ar::Route> routes, const Link& l, float oldDb, float newDb) {
    for (ar::Route& r : routes) {
        const std::string k = RouteKey(r);
        if (!k.empty() && std::find(l.members.begin(), l.members.end(), k) != l.members.end())
            r.gainDb = LevelToSend(KeptOwnLevel(l, k, r.gainDb - oldDb) + newDb);
    }
    return routes;
}

// The links' own levels made to agree with the routes the router has: a cable
// whose own level is not known (a file of 1.2.0 or older), or whose route no
// longer plays at its own level plus its link's (the routes were changed from
// outside the window, with hovercraft_audio_ctl), gets the route's level less
// the link's, as it was always worked out: the router is the one to believe.
// A cable whose route is not there (its routes were taken out from outside)
// keeps what it has. True when something changed (the window then saves it).
inline bool SyncOwnLevels(std::vector<Link>& links, const std::vector<ar::Route>& routes) {
    std::vector<std::string> keys;
    for (const ar::Route& r : routes) keys.push_back(RouteKey(r));
    bool changed = false;
    for (Link& l : links) {
        if (l.own.size() != l.members.size()) l.own.assign(l.members.size(), std::numeric_limits<float>::quiet_NaN());
        for (size_t i = 0; i < l.members.size(); ++i) {
            const auto it = std::find(keys.begin(), keys.end(), l.members[i]);
            if (it == keys.end()) continue;
            const float plays = routes[static_cast<size_t>(it - keys.begin())].gainDb;
            float& own = l.own[i];
            if (std::isfinite(own) && std::fabs(LevelToSend(own + l.gainDb) - plays) < 0.05f) continue;
            const float worked = LevelRound(plays - l.gainDb);
            if (std::isfinite(own) && std::fabs(own - worked) < 0.05f) continue;  // (a route outside the slider: nothing more to learn)
            own = worked;
            changed = true;
        }
    }
    return changed;
}

// ---------------------------------------------------------------------------
// A box's own name (owner, 2026-12-23): any box (an app, Device in, Device out,
// an app's sound) may be given a name of the user's own: "Mixer" for Ableton
// Live's box, "Mic" for the device's inputs. Only the window shows it. The
// router, the routes, presets, hovercraft_audio_ctl and the Log keep the real
// name, so cables and the way apps are told apart stay exactly as they are.
// Kept in the window's ini by the box's key, as its place is: it stays when
// the app is closed and comes back, and is no part of a preset.

constexpr size_t kBoxNameMax = 40;

// A name is in English letters, digits and the usual signs (owner, 2026-12-23:
// "only english name"): the window draws no joined writing, so a name in
// Bengali, say, came out with its vowel signs in the wrong places.
inline bool BoxNameChar(unsigned int c) { return c >= 0x20 && c <= 0x7E; }

// How many bytes of `s` hold its first `maxChars` letters (UTF-8): never the
// first part of a letter alone.
inline size_t Utf8Prefix(const std::string& s, size_t maxChars) {
    size_t at = 0, n = 0;
    while (at < s.size() && n < maxChars) {
        ++at;
        while (at < s.size() && (static_cast<unsigned char>(s[at]) & 0xC0) == 0x80) ++at;
        ++n;
    }
    return at;
}

// A typed name made fit to keep: a tab or line break is a space (the ini has
// one line for it, with tabs between its parts), letters of other writings
// are left out (BoxNameChar), no spaces at its ends, at most kBoxNameMax
// letters. Empty: no name of its own.
inline std::string CleanBoxName(std::string name) {
    std::string kept;
    for (const char ch : name) {
        const unsigned char c = static_cast<unsigned char>(ch);
        if (c < 0x20 || c == 0x7f) kept += ' ';
        else if (BoxNameChar(c)) kept += ch;
    }
    name = kept;
    const auto trim = [](std::string& t) {
        while (!t.empty() && t.back() == ' ') t.pop_back();
        size_t lead = 0;
        while (lead < t.size() && t[lead] == ' ') ++lead;
        t.erase(0, lead);
    };
    trim(name);
    name.resize(Utf8Prefix(name, kBoxNameMax));
    trim(name);
    return name;
}

// The name a box shows: the user's own for it, or else its real one.
inline std::string ShownBoxName(const std::map<std::string, std::string>& names, const std::string& key, const std::string& real) {
    const auto it = names.find(key);
    return it == names.end() || it->second.empty() ? real : it->second;
}

// What a name typed for a box becomes: empty when the box goes back to its real
// name (nothing typed, or the real name itself), else the name to keep.
inline std::string BoxNameToKeep(const std::string& typed, const std::string& real) {
    // (The real name as the field held it, also one with letters a name of the
    // user's own may not have: left as it is, it is no new name.)
    if (typed == real || typed == real.substr(0, Utf8Prefix(real, kBoxNameMax))) return std::string();
    const std::string name = CleanBoxName(typed);
    return name == CleanBoxName(real) ? std::string() : name;
}

// The ini's line for it: "name", the box's key, the name, with tabs between.
inline std::string BoxNameLine(const std::string& key, const std::string& name) { return "name\t" + key + "\t" + name; }

// False for any other line, and for one with no key or no name left.
inline bool ParseBoxNameLine(const std::string& line, std::string& key, std::string& name) {
    if (line.rfind("name\t", 0) != 0) return false;
    const size_t tab = line.find('\t', 5);
    if (tab == std::string::npos || tab == 5) return false;
    const std::string kept = CleanBoxName(line.substr(tab + 1));
    if (kept.empty()) return false;
    key = line.substr(5, tab - 5);
    name = kept;
    return true;
}

// A renamed box's tooltip and menu say both names: the real one is the one to
// look for in the routes, the presets and the Log.
inline std::string RenamedLine(const std::string& shown, const std::string& real) {
    return "Shown as \"" + shown + "\". Its real name: " + real + ".";
}

// What is said when a name was typed for a box (`name` empty: taken away
// again; `real` empty: the box is not there now).
inline std::string RenameMessage(const std::string& name, const std::string& real) {
    if (name.empty()) return "The box shows its real name again" + (real.empty() ? std::string(".") : ": " + real + ".");
    return "The box is shown as \"" + name + "\" now" + (real.empty() ? std::string(".") : "; its real name is " + real + ".") +
           " Only the window shows the new name: cables, presets and the Log are as before.";
}

// ---------------------------------------------------------------------------
// Small things of the window that can be checked without a screen

// Where a font of Windows is: in the Fonts folder as Windows itself names it,
// or, that not known, "Fonts" in Windows' own folder; empty when neither is
// known. "C:\Windows\Fonts" was written into the window: with Windows on
// another drive no font was found, and the bold one, missing, was used all the
// same (audit of 1.2.0, GUI-3).
inline std::wstring FontFile(const std::wstring& fontsDir, const std::wstring& windowsDir, const std::wstring& name) {
    if (!fontsDir.empty()) return fontsDir + L"\\" + name;
    if (!windowsDir.empty()) return windowsDir + L"\\Fonts\\" + name;
    return {};
}

// What the Update panel says about Windows' own question before the setup
// starts. Windows asks only when Hovercraft Audio runs as the user: run as
// administrator (User Account Control off, or started so) the setup starts
// without a question, and the window cannot tell which it is. It promised
// the question (audit of 1.2.0, UPD-5).
inline constexpr const char* kUpdateMayAsk = "Windows may ask you to allow it: say \"Yes\".";
inline constexpr const char* kUpdateIfAsked = "If Windows asks you to allow it, say \"Yes\".";

}  // namespace ar::gui
