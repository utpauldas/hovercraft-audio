// Hovercraft Audio - the router's small decisions, apart from main.cpp so the
// unit tests can check them (1.0.0 bug round, 2026-12-13).
// Copyright (C) 2026 Samz Paul. Licensed under the GNU GPL version 3.
#pragma once

#include <windows.h>

#include <cstdint>
#include <map>
#include <string>

#include "app_capture.h"

namespace ar {

// ---------------------------------------------------------------------------
// A file in the state folder (routes.txt, sounds.txt), read whole. Missing only
// when Windows says there is no such file; one that is there but held by
// something else (a scanner right after sign-in) is tried again for up to
// tries x 250 ms. An unreadable routes.txt was taken for a missing one: the
// default cables came in, and the next change saved them over the user's own
// file.
enum class TextFile { Missing, Read, Unreadable };

inline TextFile ReadTextFile(const std::wstring& path, std::string& text, int tries = 12) {
    text.clear();
    for (int i = 0; i < tries; ++i) {
        if (i) Sleep(250);
        HANDLE h = CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr,
                               OPEN_EXISTING, 0, nullptr);
        if (h == INVALID_HANDLE_VALUE) {
            const DWORD e = GetLastError();
            if (e == ERROR_FILE_NOT_FOUND || e == ERROR_PATH_NOT_FOUND) return TextFile::Missing;
            continue;
        }
        std::string got;
        char buf[4096];
        DWORD n = 0;
        bool ok = true;
        for (;;) {
            if (!ReadFile(h, buf, sizeof buf, &n, nullptr)) {
                ok = false;
                break;
            }
            if (!n) break;
            got.append(buf, n);
            if (got.size() > (16u << 20)) {  // no state file is that big
                ok = false;
                break;
            }
        }
        const DWORD e = GetLastError();
        CloseHandle(h);
        if (ok) {
            text = std::move(got);
            return TextFile::Read;
        }
        SetLastError(e);
    }
    return TextFile::Unreadable;
}

// ---------------------------------------------------------------------------
// router.log: kept to about 1 MB, the one before as router.log.old (as the
// driver does with driver.log). A repeating "cannot open the device ...
// (trying again in 2 s)" made it grow about 10 MB a day.
constexpr uint64_t kLogMostBytes = 1024 * 1024;

inline uint64_t FileBytes(const std::wstring& path) {
    WIN32_FILE_ATTRIBUTE_DATA fa;
    if (!GetFileAttributesExW(path.c_str(), GetFileExInfoStandard, &fa)) return 0;
    return (static_cast<uint64_t>(fa.nFileSizeHigh) << 32) | fa.nFileSizeLow;
}

// Moves the file to <path>.old when it is bigger than `most`. True: moved.
inline bool RotateLogIfBig(const std::wstring& path, uint64_t most = kLogMostBytes) {
    if (FileBytes(path) <= most) return false;
    return MoveFileExW(path.c_str(), (path + L".old").c_str(), MOVEFILE_REPLACE_EXISTING) != 0;
}

// A message that may come again every few seconds (a device that cannot be
// opened, tried every 2 s): said the first time, then at most once every
// `everyMs` while it stays the same. Several messages that take turns are each
// kept apart. Reset when things work again.
class RepeatGate {
public:
    explicit RepeatGate(uint64_t everyMs = 5 * 60 * 1000) : every_(everyMs) {}

    // True: say it now. Skipped() then tells how often it came since it was last said.
    bool Say(const std::string& text, uint64_t nowMs) {
        skipped_ = 0;
        auto it = seen_.find(text);
        if (it == seen_.end()) {
            if (seen_.size() >= 32) seen_.clear();
            seen_[text] = {nowMs, 0};
            return true;
        }
        if (nowMs - it->second.at >= every_) {
            skipped_ = it->second.skipped;
            it->second = {nowMs, 0};
            return true;
        }
        ++it->second.skipped;
        return false;
    }
    uint64_t Skipped() const { return skipped_; }
    // Whether anything was said since the last Reset.
    bool Any() const { return !seen_.empty(); }
    void Reset() {
        seen_.clear();
        skipped_ = 0;
    }

private:
    struct Seen {
        uint64_t at, skipped;
    };
    std::map<std::string, Seen> seen_;
    uint64_t every_;
    uint64_t skipped_ = 0;
};

// ---------------------------------------------------------------------------
// Reopen requests that come right after each start. Some ASIO drivers ask once
// after every start: reopening only brought the next request (open, start,
// close, again and again). After two such in a row, the next early request is
// one too many: an ASIO device then keeps playing (the request is ignored),
// Windows sound waits a moment before it is opened again.
class EarlyAsks {
public:
    static constexpr uint64_t kEarlyMs = 2000;
    static constexpr int kInARow = 2;

    // Whether a request `ranMs` after the start is one too many.
    bool TooMany(uint64_t ranMs) const { return row_ >= kInARow && ranMs < kEarlyMs; }
    // A request was ignored in this run (the streak goes on).
    void Ignored() { ignored_ = true; }
    // How a run ended: `asked` = the device asked to be opened again, `ranMs` after its start.
    void Ended(bool asked, uint64_t ranMs) {
        if (asked && ranMs < kEarlyMs) {
            ++row_;
        } else if (!ignored_) {
            row_ = 0;
            told_ = false;
        }
        ignored_ = false;
    }
    // True once a streak: say it in the log then.
    bool Tell() {
        if (told_) return false;
        told_ = true;
        return true;
    }
    int InARow() const { return row_; }
    void Reset() {
        row_ = 0;
        ignored_ = told_ = false;
    }

private:
    int row_ = 0;
    bool ignored_ = false, told_ = false;
};

// ---------------------------------------------------------------------------
// Apps' own sound (sound:<program>).

// One line of "sounds". The program in quotes, as names are in every reply: the
// window read only "serato" of an unquoted "serato dj pro". (A program's name
// never has a quote: SoundAppName refuses one.)
inline std::string SoundsReplyLine(const std::string& exe, uint32_t pid, const std::string& title) {
    auto quoted = [](std::string s) {
        for (char& c : s)
            if (c == '"' || c == '\n' || c == '\r') c = '\'';
        return "\"" + s + "\"";
    };
    return "sound app=" + quoted(exe) + " pid=" + std::to_string(pid) + " title=" + quoted(title) + "\n";
}

// The program in "capture add|del <program>": as typed ("Serato DJ Pro"), or
// in quotes as the "sounds" reply gives it. Empty: no usable name.
inline std::string CaptureProgram(std::string text) {
    while (!text.empty() && (text.back() == ' ' || text.back() == '\t')) text.pop_back();
    size_t start = 0;
    while (start < text.size() && (text[start] == ' ' || text[start] == '\t')) ++start;
    text = text.substr(start);
    if (text.size() >= 2 && text.front() == '"' && text.back() == '"') text = text.substr(1, text.size() - 2);
    return SoundAppName(text);
}

// Whether `target` is `self`'s parent, grandparent, ... parentOf(pid) gives a
// process's parent (0: unknown, or it has ended), startedAt(pid) when it
// started (0: unknown). A parent's pid may belong to a newer process by now: a
// "parent" that started after its child ends the chain.
template <class ParentOf, class StartedAt>
bool IsAncestorOf(uint32_t target, uint32_t self, ParentOf parentOf, StartedAt startedAt) {
    if (!target || target == self) return false;
    uint32_t child = self;
    for (int i = 0; i < 64; ++i) {
        const uint32_t up = parentOf(child);
        if (!up || up == child) return false;
        const uint64_t c = startedAt(child), u = startedAt(up);
        if (c && u && u > c) return false;
        if (up == target) return true;
        child = up;
    }
    return false;
}

}  // namespace ar
