// Hovercraft Audio - the router's small decisions, apart from main.cpp so the
// unit tests can check them (1.0.0 bug round, 2026-12-13).
// Copyright (C) 2026 Samz Paul. Licensed under the GNU GPL version 3.
#pragma once

#include <windows.h>

#include <cstdint>
#include <cstdio>
#include <map>
#include <string>

#include "../common/protocol.h"
#include "app_capture.h"

namespace ar {

// ---------------------------------------------------------------------------
// A state file (device.txt, routes.txt, sounds.txt) written whole: into
// <path>.new, put on the disk, then moved over the old one. Before, the new
// file took the old one's place while its text could still be in Windows'
// memory only: a power cut a moment after a cable change could leave the name
// with nothing in it, and every cable gone at the next start. And device.txt
// was never checked: on a full disk the empty new file went over the old one
// and nothing was said (audit of 1.2.0, RTR-8). False: not written, the old
// file is as it was, and GetLastError says why.
inline bool WriteStateFile(const std::wstring& path, const std::string& text) {
    const std::wstring tmp = path + L".new";
    HANDLE f = CreateFileW(tmp.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (f == INVALID_HANDLE_VALUE) return false;
    DWORD wrote = 0;
    bool ok = WriteFile(f, text.data(), static_cast<DWORD>(text.size()), &wrote, nullptr) && wrote == text.size();
    ok = ok && FlushFileBuffers(f);
    DWORD e = ok ? ERROR_SUCCESS : GetLastError();
    CloseHandle(f);
    if (ok && !MoveFileExW(tmp.c_str(), path.c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)) {
        ok = false;
        e = GetLastError();
    }
    if (!ok) {
        DeleteFileW(tmp.c_str());
        SetLastError(e);
    }
    return ok;
}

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

// One line of the log two ways: `shown` with the time only, as the window's Log
// tab and "log" on the pipe have always had it; `filed` with the date before
// it, as router.log has it now and driver.log always did ("2026-12-21
// 16:37:07.081 ..."). A router.log sent in for help could not be dated: one
// day's last line was followed by another day's first with nothing between
// them (audit of 1.2.0, RTR-7 / DOC-3). level: 0 plain, 1 warning, 2 problem.
struct LogText {
    std::string shown, filed;
};

inline LogText LogLineText(const SYSTEMTIME& t, int level, const char* msg) {
    char date[24], time[32];
    std::snprintf(date, sizeof date, "%04d-%02d-%02d", t.wYear, t.wMonth, t.wDay);
    std::snprintf(time, sizeof time, "%02d:%02d:%02d.%03d", t.wHour, t.wMinute, t.wSecond, t.wMilliseconds);
    LogText l;
    l.shown = std::string(time) + " " + (level >= 2 ? "PROBLEM: " : level == 1 ? "WARNING: " : "") + msg;
    l.filed = std::string(date) + " " + l.shown;
    return l;
}

// The first line of a run. With the version and the day (the window's Log tab
// shows the time only, and "Copy all" from it is what people send), and
// whether it runs as administrator (Update then asks Windows nothing): nobody
// could tell which version had written a log (audit of 1.2.0, DOC-3).
inline std::string StartLine(const char* name, const char* version, const SYSTEMTIME& t, unsigned long pid, bool admin,
                             bool atSignIn) {
    char date[24];
    std::snprintf(date, sizeof date, "%04d-%02d-%02d", t.wYear, t.wMonth, t.wDay);
    return std::string("---- ") + name + " " + version + " starting on " + date + " (pid " + std::to_string(pid) +
           (admin ? ", as administrator" : "") + ")" + (atSignIn ? " at sign-in" : "");
}

// A device as the log names it.
inline std::string DeviceSaid(const std::string& kind, const std::string& asioName) {
    if (kind == "asio") return asioName.empty() ? std::string("an ASIO interface") : asioName;
    return kind == "null" ? "the test clock" : "Windows sound";
}

// A device chosen by the user (`where`: "in the window or by a command", "in
// the icon's menu"). It left no line at all, so a change to Windows sound read
// like the router leaving the interface by itself (audit of 1.2.0, DOC-4).
inline std::string DeviceChosenLine(const std::string& where, const std::string& kind, const std::string& asioName,
                                    const std::string& wasKind, const std::string& wasAsioName) {
    const std::string now = DeviceSaid(kind, asioName), was = DeviceSaid(wasKind, wasAsioName);
    return "device chosen " + where + ": " + now +
           (now == was ? " (the same as before: it is opened again)" : " (it was " + was + ")");
}

// The same for the rate, buffer and microphone of the window's Settings
// ("config"), as they stand after the change. 0: the device's own.
// alone: Windows sound for Hovercraft Audio alone was chosen with that buffer
// (1.2.2); said only then, so the line reads as before otherwise.
inline std::string SettingsChosenLine(uint32_t rate, uint32_t frames, bool microphone, bool alone = false) {
    return "settings chosen in the window or by a command: " +
           (rate ? "rate " + std::to_string(rate) + " Hz" : std::string("the device's own rate")) + ", " +
           (frames ? "buffer " + std::to_string(frames) + " frames" : std::string("the device's own buffer")) +
           ", microphone " + (microphone ? "on" : "off") +
           (alone ? ", the device for Hovercraft Audio alone (other programs are silent on it)" : "");
}

// ---------------------------------------------------------------------------
// Windows sound for Hovercraft Audio alone (1.2.2; owner, 2026-12-28, after a
// review: "the lowest buffer was 480"). Shared with other programs, Windows
// gives a built-in chip one buffer, most often 480 frames; smaller ones need
// the device alone (Windows' exclusive mode), and then no other program plays
// on it. The window's Settings offer them with a warning; "config mode=auto"
// asks for it (shared when Windows does not give the device), and it is kept.

// The ways "config mode=" takes.
inline bool ModeKnown(const std::string& mode) { return mode == "shared" || mode == "auto" || mode == "exclusive"; }

// What the status' "settings" line says of it, after the older fields:
//   alone=1       a buffer for Hovercraft Audio alone is chosen
//   smin, smax    the buffers Windows shares on this device (0: not known)
//   amin          the smallest buffer the device runs at when held alone (0: not known)
//   alonenow=1    it has the device alone now
//   alonenote     why Windows did not give it alone (empty: it did, or not asked)
//   alonelost     periods lost in the last 10 seconds while it has the device alone
//                 (last, after the older fields)
inline std::string AloneFields(bool chosen, uint32_t sharedMin, uint32_t sharedMax, uint32_t aloneMin, bool now,
                               std::string note, uint32_t lost = 0) {
    for (char& ch : note)
        if (ch == '"') ch = '\'';
    return std::string(" alone=") + (chosen ? "1" : "0") + " smin=" + std::to_string(sharedMin) + " smax=" +
           std::to_string(sharedMax) + " amin=" + std::to_string(aloneMin) + " alonenow=" + (now ? "1" : "0") +
           " alonenote=\"" + note + "\" alonelost=" + std::to_string(lost);
}

// Periods lost while the device is held alone, the last 10 seconds, second by
// second. Not every device keeps time at the small buffers it offers when it
// is held alone (the studio's interface through its Windows driver,
// 2026-12-29: at 144, 256 and 384 frames hundreds of periods lost every 10
// seconds, where a laptop's own chip lost none): the window's Settings say so
// from this count. Cleared when the sound starts again: what was lost before
// was at the other buffer.
struct AloneLost {
    uint32_t second[10] = {};
    int at = 0;
    void Clear() {
        for (uint32_t& s : second) s = 0;
        at = 0;
    }
    // One more second, with the periods lost in it: the 10 seconds' sum.
    uint32_t Add(uint64_t lost) {
        second[at] = lost > 1000000 ? 1000000u : static_cast<uint32_t>(lost);
        at = (at + 1) % 10;
        uint32_t sum = 0;
        for (uint32_t s : second) sum += s;
        return sum;
    }
};

// ---------------------------------------------------------------------------
// Who is in a place, for the log. The places are looked at every 50 ms
// (housekeeping, never the audio cycle). An app's arrival was told, its
// leaving never, and one that closed the driver and opened it again between
// two looks left no line at all (audit of 1.2.0, DOC-5).
//   toldPid: the app the log last said is in the place (0: nobody);
//   pidNow: who is in it now (0: free, or a driver is still writing its name);
//   cycles: the periods the app has played since it took the place (the driver
//   starts them at 0 each time it takes one, so fewer than before means it
//   closed the driver and came back).
struct SlotNews {
    bool closed = false, opened = false;
};

inline SlotNews SlotChange(uint32_t toldPid, uint64_t toldCycles, uint32_t pidNow, uint64_t cyclesNow) {
    SlotNews n;
    if (toldPid != pidNow) {
        n.closed = toldPid != 0;
        n.opened = pidNow != 0;
    } else if (pidNow && cyclesNow < toldCycles) {
        n.closed = n.opened = true;
    }
    return n;
}

inline std::string SlotLine(int slot, const std::string& app, uint32_t pid, bool opened) {
    return "slot " + std::to_string(slot) + ": " + app + " (pid " + std::to_string(pid) + ") " +
           (opened ? "opened the driver" : "closed the driver");
}

// The place of an app that went away without closing the driver (closed or
// crashed) is freed. Also the rate it asked for and did not get: a driver of
// 1.0.0 taking the place next does not know that field, and the window then
// said "asks for 44100 Hz" of the wrong app (audit of 1.2.0, GAP-10).
inline void FreeLeftSlot(ClientSlot& sl) {
    sl.activeIn.store(0);
    sl.activeOut.store(0);
    sl.askedRate.store(0);
    sl.app[0] = 0;
    sl.pid.store(0);
    sl.state.store(kSlotFree);
}

// ---------------------------------------------------------------------------
// The icon by the clock. Windows may refuse it at sign-in, when it is at its
// busiest, and send no "taskbar created" afterwards: it was added once and
// never again, so the router ran a whole session with no icon, no menu and no
// Quit (audit of 1.2.0, RTR-11). While Windows has not taken it, it is tried
// again from the tray's 500 ms timer: at every tick for the first 5 s, then
// every 5 s for two minutes, then once a minute (no taskbar at all: a kiosk).
//   tries: how often it has failed; ticks: timer ticks since the last try.
inline bool TrayRetryDue(int tries, int ticks) {
    const int wait = tries < 10 ? 1 : tries < 34 ? 10 : 120;
    return ticks >= wait;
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
