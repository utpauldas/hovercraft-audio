// Hovercraft Audio - unit tests for the route parser and matcher.
// Copyright (C) 2026 Samz Paul. Licensed under the GNU GPL version 3.
#include <windows.h>
#include <aclapi.h>

#include <cmath>
#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <limits>
#include <string>
#include <vector>

#include "../setup/file_ops.h"
#include "routes.h"
#include "pipe.h"
#include "protocol.h"
#include "../router/asio_util.h"
#include "rates.h"
#include "../router/drift_buffer.h"
#include "../router/app_capture.h"
#include "state.h"
#include "update_logic.h"
#include "../gui/gui_logic.h"
#include "driver_fix_includes.h"
#include "router_fix_includes.h"
#include "setup_fix_includes.h"
#include "version.h"

static int g_failed = 0, g_passed = 0;

#define CHECK(cond)                                                     \
    do {                                                                \
        if (cond) {                                                     \
            ++g_passed;                                                 \
        } else {                                                        \
            ++g_failed;                                                 \
            std::printf("FAIL %s:%d  %s\n", __FILE__, __LINE__, #cond); \
        }                                                               \
    } while (0)

int main() {
    using namespace ar;
    Route r;
    std::string err;

    CHECK(ParseRoute("VirtualDJ/out/1-16 -> Ableton Live*/in/1-16  -6", r, err));
    CHECK(r.src.app == "VirtualDJ" && r.src.output && r.src.first == 1 && r.src.last == 16);
    CHECK(r.dst.app == "Ableton Live*" && !r.dst.output && r.dst.count() == 16);
    CHECK(r.gainDb == -6.0f);
    CHECK(r.text() == "VirtualDJ/out/1-16 -> Ableton Live*/in/1-16  -6");

    CHECK(ParseRoute("Ableton Live 12 Beta/out/3 -> dev/out/1", r, err));
    CHECK(r.src.app == "Ableton Live 12 Beta" && r.dst.device && r.dst.output && r.gainDb == 0.0f);

    CHECK(ParseRoute("dev/in/1-2 -> */in/1-2", r, err));
    CHECK(r.src.device && !r.src.output);

    // Wrong directions and counts are refused.
    CHECK(!ParseRoute("dev/out/1 -> VirtualDJ/in/1", r, err));
    CHECK(!ParseRoute("VirtualDJ/in/1 -> dev/out/1", r, err));
    CHECK(!ParseRoute("VirtualDJ/out/1-4 -> dev/out/1-2", r, err));
    CHECK(!ParseRoute("VirtualDJ/out/1-40 -> Live/in/1-40", r, err));
    CHECK(!ParseRoute("VirtualDJ/out/1 -> Live/in/1 +20", r, err));
    // An app's own sound from Windows: sound:<program>, a source with two channels
    // (owner, 2026-12-12).
    CHECK(ParseRoute("sound:Chrome/out/1-2 -> Ableton Live*/in/3-4  -3", r, err));
    CHECK(r.src.sound && !r.src.device && r.src.app == "chrome" && r.src.output && r.dst.app == "Ableton Live*");
    CHECK(r.text() == "sound:chrome/out/1-2 -> Ableton Live*/in/3-4  -3");
    CHECK(ParseRoute("sound:msedge/out/1 -> dev/out/1-2", r, err) && r.src.sound);
    CHECK(!ParseRoute("sound:chrome/out/1-3 -> dev/out/1-3", r, err));    // two channels only
    CHECK(!ParseRoute("dev/in/1 -> sound:chrome/in/1", r, err));          // a source only
    CHECK(!ParseRoute("sound:/out/1 -> dev/out/1", r, err));              // a program's name is needed
    CHECK(!ParseRoute("sound:chr*/out/1 -> dev/out/1", r, err));          // no patterns
    CHECK(ParseRoute("Ableton Live 12 Suite/out/1 -> dev/out/1", r, err) && !r.src.sound);
    // The program's name for an app's own sound: its file's name, lower case,
    // without ".exe"; nothing a route line or a path could break on.
    CHECK(SoundAppName("Chrome.EXE ") == "chrome" && SoundAppName("  msedge") == "msedge");
    CHECK(SoundAppName("Spotify.exe") == "spotify" && SoundAppName("obs64") == "obs64");
    CHECK(SoundAppName("").empty() && SoundAppName("C:\\x\\chrome.exe").empty() && SoundAppName("chr*").empty());
    CHECK(SoundAppName("a:b").empty() && SoundAppName("x#y").empty() && SoundAppName(std::string(70, 'a')).empty());
    // Hovercraft Audio's own programs are never taken in (feedback), old name too.
    CHECK(IsHovercraftItself("hovercraft_audio") && IsHovercraftItself("audio_router") && !IsHovercraftItself("chrome"));
    // Not a number is no level (it passed as NaN, and NaN reached apps' inputs:
    // review, 2026-12-12).
    CHECK(!ParseRoute("VirtualDJ/out/1 -> Live/in/1 nan", r, err));
    CHECK(!ParseRoute("VirtualDJ/out/1 -> Live/in/1 -nan", r, err));
    CHECK(!ParseRoute("VirtualDJ/out/1 -> Live/in/1 inf", r, err));
    CHECK(ParseRoute("VirtualDJ/out/1 -> Live/in/1 -96", r, err) && r.gainDb == -96.0f);
    {
        // '#' inside an app's name is part of it; at the start or after a space it
        // begins a comment (review, 2026-12-12).
        std::vector<std::string> errs;
        auto rs = ParseRoutes("C#Player/out/1-2 -> dev/out/1-2  # to the speakers\n# all of this a comment\n", errs);
        CHECK(errs.empty() && rs.size() == 1 && rs[0].src.app == "C#Player");
        rs = ParseRoutes("VirtualDJ/out/1 -> dev/out/1 -6#not a level\n", errs);
        CHECK(!errs.empty());
    }
    CHECK(!ParseRoute("nonsense", r, err));

    // Fan out and sum.
    std::vector<std::pair<int, int>> pairs;
    CHECK(ParseRoute("VirtualDJ/out/1 -> Live/in/1-4", r, err));
    CHECK(RoutePairs(r, pairs) && pairs.size() == 4 && pairs[3] == std::make_pair(0, 3));
    CHECK(ParseRoute("VirtualDJ/out/1-4 -> dev/out/2", r, err));
    CHECK(RoutePairs(r, pairs) && pairs.size() == 4 && pairs[2] == std::make_pair(2, 1));

    CHECK(MatchApp("Ableton Live*", "Ableton Live 12 Beta"));
    CHECK(MatchApp("ableton live*", "Ableton Live 12 Suite"));
    CHECK(MatchApp("*", "virtualdj"));
    CHECK(MatchApp("Virtual*DJ", "VirtualDJ"));
    CHECK(!MatchApp("VirtualDJ", "VirtualDJ2"));
    CHECK(!MatchApp("Ableton Live*", "Live"));

    std::vector<std::string> errors;
    auto routes = ParseRoutes("# comment\n\nVirtualDJ/out/1-2 -> dev/out/1-2\nbad line\n", errors);
    CHECK(routes.size() == 1 && errors.size() == 1);
    CHECK(DefaultRoutes().size() == 2);

    // A byte-order mark in front (Notepad, PowerShell pipes) is not part of the app name.
    errors.clear();
    routes = ParseRoutes("\xEF\xBB\xBFTestA/out/1 -> TestB/in/1\n", errors);
    CHECK(routes.size() == 1 && routes[0].src.app == "TestA");

    // The setup's file helpers (file_ops.h): a file is written over, also one
    // that is held open (renamed aside), and deleted.
    {
        namespace fs = std::filesystem;
        std::error_code ec;
        wchar_t tmp[MAX_PATH];
        GetTempPathW(MAX_PATH, tmp);
        const fs::path dir = fs::path(tmp) / (L"ar-unit-fileops-" + std::to_wstring(GetCurrentProcessId()));
        fs::create_directories(dir, ec);
        const fs::path f = dir / L"a.bin";
        std::string e;
        CHECK(ar::WriteReplacing(f, "one", 3, e) && fs::file_size(f, ec) == 3);
        HANDLE held = CreateFileW(f.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING, 0, nullptr);
        CHECK(held != INVALID_HANDLE_VALUE);
        CHECK(ar::WriteReplacing(f, "three", 5, e) && fs::file_size(f, ec) == 5);  // the held one moved aside
        if (held != INVALID_HANDLE_VALUE) CloseHandle(held);
        CHECK(ar::DeleteOrLater(f) && !fs::exists(f, ec));
        CHECK(ar::DeleteOrLater(dir / L"not there"));
        // A setup an Update downloaded deletes itself when it ends; one started
        // from anywhere else stays (laptop, 2026-12-12). Only in our own updates
        // folders, by the whole path (audit of 1.2.0, UPD-8: setup_fix_tests.inc).
        const std::vector<std::wstring> own = {L"C:\\Users\\x\\AppData\\Local\\Hovercraft Audio\\updates",
                                               L"C:\\Program Files\\Hovercraft Audio\\updates",
                                               L"C:\\Users\\x\\AppData\\Local\\Audio Router\\updates"};
        CHECK(ar::IsDownloadedSetup(L"C:\\Users\\x\\AppData\\Local\\Hovercraft Audio\\updates\\HovercraftAudio-Setup-0.3.4.exe", own));
        CHECK(ar::IsDownloadedSetup(L"C:\\Program Files\\Hovercraft Audio\\updates\\HovercraftAudio-Setup-0.3.4.exe", own));
        CHECK(ar::IsDownloadedSetup(L"C:\\Users\\x\\AppData\\Local\\Audio Router\\updates\\AudioRouter-Setup-0.3.4.exe", own));
        CHECK(!ar::IsDownloadedSetup(L"C:\\Users\\x\\Downloads\\HovercraftAudio-Setup-0.3.4.exe", own));
        CHECK(!ar::IsDownloadedSetup(L"C:\\Program Files\\Hovercraft Audio\\hovercraft_audio_setup.exe", own));
        CHECK(!ar::IsDownloadedSetup(L"C:\\Program Files\\Hovercraft Audio\\updates\\something-else.exe", own));
        fs::remove_all(dir, ec);
    }

    // ASIO device: buffer sizes a driver allows, and its error text on one line.
    CHECK(ar::NearestBuffer(100, 64, 2048, 8) == 104);   // ASIO4ALL: steps of 8
    CHECK(ar::NearestBuffer(300, 32, 2048, -1) == 256);  // powers of two
    CHECK(ar::NearestBuffer(5000, 64, 2048, 8) == 2048);
    CHECK(ar::NearestBuffer(16, 64, 2048, 8) == 64);
    CHECK(ar::NearestBuffer(256, 256, 256, 0) == 256);   // Focusrite: one size only
    CHECK(ar::OneLine("Cannot open. (Error code: 0x54f)\n") == "Cannot open. (Error code: 0x54f)");
    CHECK(ar::OneLine("a\r\nb \"c\"") == "a  b  c");

    // Rates an app alone on the router may ask for (review, 2026-12-10).
    CHECK(ar::RateListed("rates 44100 48000 96000\n", 48000));
    CHECK(!ar::RateListed("rates 44100 48000 96000\n", 4410));   // not part of 44100
    CHECK(!ar::RateListed("rates 44100 48000\n", 88200));
    CHECK(ar::RateListed("rates any\n", 22050));
    CHECK(!ar::RateListed("error no router\n", 48000));
    CHECK(ar::RateListed("rates 48000", 48000));                 // at the very end

    // The Update button (2026-12-10): versions, addresses, the answer, the kept state.
    {
        using namespace ar::upd;
        CHECK(ValidVersion("0.1.0") && ValidVersion("12.345.6789"));
        CHECK(!ValidVersion("1.2") && !ValidVersion("1.2.3.4") && !ValidVersion("") && !ValidVersion("1..2"));
        CHECK(!ValidVersion("12345.0.0") && !ValidVersion("a.b.c") && !ValidVersion("1.2.3 ") && !ValidVersion(".1.2"));
        CHECK(CompareVersions("0.10.0", "0.9.0") > 0);   // by the numbers, not the letters
        CHECK(CompareVersions("1.0.0", "0.99.99") > 0);
        CHECK(CompareVersions("0.2.0", "0.2.0") == 0 && CompareVersions("0.1.9", "0.2.0") < 0);
        CHECK(ValidSha256(std::string(64, 'a')) && !ValidSha256(std::string(64, 'A')) && !ValidSha256(std::string(63, 'a')));
        const unsigned char zero[16] = {};
        CHECK(IdFromBytes(zero) == "00000000-0000-4000-8000-000000000000");
        CHECK(ValidId(IdFromBytes(zero)) && !ValidId("me@example.com") && !ValidId("00000000-0000-4000-8000-00000000000G"));

        // Only https, only the Update server's own files of this app (1.0.0 bug round,
        // 2026-12-13: GitHub, trusted up to 0.3.8, is not); plain http only on this
        // computer, only in tests.
        const std::string files = "https://harmony-plus.samzpaul.workers.dev/files/hovercraft-audio/";
        CHECK(TrustedUrl(files + "HovercraftAudio-Setup-1.0.0.exe", false));
        CHECK(TrustedUrl("https://Harmony-Plus.samzpaul.workers.dev:443/files/hovercraft-audio/HovercraftAudio-Setup-1.0.0.exe", false));
        CHECK(!TrustedUrl("https://github.com/x/y/releases/download/v1/a.exe", false));
        CHECK(!TrustedUrl("https://release-assets.githubusercontent.com/a?b=c", false));
        CHECK(!TrustedUrl("https://objects.githubusercontent.com/a", false));
        CHECK(!TrustedUrl("https://harmony-plus.samzpaul.workers.dev/files/harmony-plus/a.exe", false));  // another app's
        CHECK(!TrustedUrl("https://harmony-plus.samzpaul.workers.dev/check", false));
        CHECK(!TrustedUrl(files, false));                                        // no file named
        CHECK(!TrustedUrl(files + "../harmony-plus/a.exe", false));
        CHECK(!TrustedUrl(files + "sub/a.exe", false));
        CHECK(!TrustedUrl(files + "a.exe?x=1", false));
        CHECK(!TrustedUrl(files + "%2e%2e%2fa.exe", false));
        CHECK(!TrustedUrl(files + ".hidden", false));
        CHECK(!TrustedUrl("http://harmony-plus.samzpaul.workers.dev/files/hovercraft-audio/a.exe", false));
        CHECK(!TrustedUrl("https://harmony-plus.samzpaul.workers.dev:8443/files/hovercraft-audio/a.exe", false));
        CHECK(!TrustedUrl("https://harmony-plus.samzpaul.workers.dev.evil.example/files/hovercraft-audio/a.exe", false));
        CHECK(!TrustedUrl("https://evil.example/files/hovercraft-audio/a.exe", false));
        CHECK(!TrustedUrl("https://user@harmony-plus.samzpaul.workers.dev/files/hovercraft-audio/a.exe", false));
        CHECK(!TrustedUrl("https://harmony-plus.samzpaul.workers.dev\\@evil.example/files/hovercraft-audio/a.exe", false));
        CHECK(!TrustedUrl(files + "a b.exe", false));
        CHECK(!TrustedUrl("ftp://harmony-plus.samzpaul.workers.dev/files/hovercraft-audio/a.exe", false));
        CHECK(TrustedUrl("http://127.0.0.1:5123/setup.exe", true) && !TrustedUrl("http://127.0.0.1:5123/setup.exe", false));
        CHECK(!TrustedUrl("http://192.168.1.2/setup.exe", true));
        Url u;
        CHECK(ParseUrl("https://example.com:8443/a?b", u) && u.https && u.host == "example.com" && u.port == 8443 && u.path == "/a?b");
        CHECK(ParseUrl("http://example.com", u) && !u.https && u.port == 80 && u.path == "/");
        CHECK(!ParseUrl("https://example.com:99999/", u) && !ParseUrl("https:///x", u));

        // The JSON reader: strict.
        Json j;
        CHECK(ParseJson(" {\"a\":[1,2.5,-3e2,true,null],\"b\":{\"c\":\"\\u00e9\\ud83c\\udfb5\\n\"}} ", j));
        CHECK(j.Get("a") && j.Get("a")->items.size() == 5 && j.Get("a")->items[2].n == -300.0);
        CHECK(j.Get("b")->Get("c")->s == "\xC3\xA9\xF0\x9F\x8E\xB5\n");
        CHECK(!ParseJson("{\"a\":1} x", j) && !ParseJson("{\"a\":}", j) && !ParseJson("[1,]", j) && !ParseJson("01", j));
        CHECK(!ParseJson("\"\\ud83c\"", j));   // half a surrogate pair
        CHECK(!ParseJson(std::string(40, '[') + std::string(40, ']'), j));  // too deep

        // The server's answer.
        const std::string sha(64, 'c');
        const std::string good = "{\"versions\":[\"0.1.0\",\"0.2.0\",\"bad\"],\"download\":{\"version\":\"0.2.0\","
                                 "\"url\":\"https://harmony-plus.samzpaul.workers.dev/files/hovercraft-audio/HovercraftAudio-Setup-0.2.0.exe\","
                                 "\"sha256\":\"" + sha + "\",\"size\":11111}}";
        Answer a;
        CHECK(ParseAnswer(good, false, a) && a.versions.size() == 2 && a.hasDownload && a.download.size == 11111 &&
              a.download.sha256 == sha);
        auto without = [&](const std::string& from, const std::string& to) {
            std::string t = good;
            t.replace(t.find(from), from.size(), to);
            Answer b;
            return ParseAnswer(t, false, b) && !b.hasDownload;  // still an answer, but no download from it
        };
        CHECK(without("https://harmony-plus.samzpaul.workers.dev/files", "https://evil.example/files"));
        CHECK(without("https://harmony-plus", "http://harmony-plus"));
        CHECK(without("https://harmony-plus.samzpaul.workers.dev/files/hovercraft-audio/HovercraftAudio-Setup-0.2.0.exe",
                      "https://github.com/o/r/releases/download/v0.2.0/HovercraftAudio-Setup-0.2.0.exe"));  // (1.0.0 bug round)
        CHECK(without("\"version\":\"0.2.0\"", "\"version\":\"0.3.0\""));  // not among the versions
        CHECK(without("\"size\":11111", "\"size\":11111.5"));
        CHECK(without("\"size\":11111", "\"size\":99999999999"));             // bigger than any setup
        CHECK(without(sha, std::string(64, 'C')));
        CHECK(ParseAnswer("{\"versions\":[]}", false, a) && a.versions.empty() && !a.hasDownload);
        CHECK(!ParseAnswer("{\"error\":\"not understood\"}", false, a) && !ParseAnswer("[]", false, a));
        CHECK(!ParseAnswer("{\"versions\":[\"" + std::string(25000, '1') + "\"]}", false, a));
        CHECK(CheckBody("00000000-0000-4000-8000-000000000000", "0.1.0") ==
              "{\"id\":\"00000000-0000-4000-8000-000000000000\",\"app\":\"hovercraft-audio\",\"product\":\"program\","
              "\"version\":\"0.1.0\",\"os\":\"windows\"}");

        // The kept state, and when to look.
        State s = ParseState("", true);
        CHECK(s.on && !s.chosen && s.id.empty());
        CHECK(!ParseState("", false).on);
        s.id = "00000000-0000-4000-8000-000000000000";
        s.last = 1000;
        s.tried = 1000;
        s.versions = {"0.1.0", "0.2.0"};
        s.told = "0.1.0";
        s.seen = "0.2.0";
        // (1.0.0 bug round, 2026-12-13: of the setup only its version and size are kept.)
        s.dlVersion = "0.2.0";
        s.dlSize = 5;
        const State back = ParseState(StateText(s), false);
        CHECK(back.on && back.chosen && back.id == s.id && back.last == 1000 && back.versions.size() == 2 && back.told == "0.1.0" &&
              back.seen == "0.2.0" && back.dlVersion == "0.2.0" && back.dlSize == 5);
        const State off = ParseState("on=0\nid=" + s.id + "\nversions=0.2.0\n", true);
        CHECK(!off.on && off.id.empty() && off.versions.empty());   // off keeps nothing
        CHECK(StateText(off) == "on=0\n");
        const int64_t t0 = 1'800'000'000'000LL;
        State d;
        d.id = s.id;
        d.told = "0.1.0";
        d.last = t0;
        CHECK(!CheckDue(d, t0 + kWeekMs - 1, "0.1.0"));
        CHECK(CheckDue(d, t0 + kWeekMs, "0.1.0"));
        CHECK(CheckDue(d, t0 + 1, "0.2.0"));            // a new version is told at once
        CHECK(CheckDue(d, t0 - 5, "0.1.0"));            // the clock was put back
        d.tried = t0 + kWeekMs;
        CHECK(!CheckDue(d, t0 + kWeekMs + 10, "0.2.0")); // not within an hour of the last try
        CHECK(CheckDue(d, t0 + kWeekMs + kRetryMs, "0.2.0"));
        d.on = false;
        CHECK(!CheckDue(d, t0 + 10 * kWeekMs, "0.1.0"));
        d.on = true;
        d.id.clear();
        CHECK(!CheckDue(d, t0 + 10 * kWeekMs, "0.1.0"));
        const auto ahead = Ahead("0.2.0", {"0.1.0", "0.2.0", "0.10.0", "0.10.0", "bad"});
        CHECK(ahead.first == "0.10.0" && ahead.second == 1);
        CHECK(Ahead("0.2.0", {}).first.empty() && Ahead("0.2.0", {"0.2.0"}).second == 0);

        // Update as administrator (2026-12-11: it refused; the owner runs the apps
        // as administrator, the studio PC has UAC off): the setup is kept where
        // only administrators can write, under Program Files; as the user, in the
        // router's own folder, as before.
        const std::wstring pf = L"C:\\Program Files", state = L"C:\\Users\\me\\AppData\\Local\\Hovercraft Audio";
        CHECK(UpdatesDir(false, L"C:\\Program Files\\Hovercraft Audio", pf, state) == state + L"\\updates");
        CHECK(UpdatesDir(true, L"C:\\Program Files\\Hovercraft Audio", pf, state) == L"C:\\Program Files\\Hovercraft Audio\\updates");
        CHECK(UpdatesDir(true, L"c:\\program files\\Hovercraft Audio\\", L"C:\\PROGRAM FILES\\", state) ==
              L"c:\\program files\\Hovercraft Audio\\updates");                                  // case, trailing slashes
        CHECK(UpdatesDir(true, L"D:\\dev\\build\\bin", pf, state).empty());                 // a dev build: refused
        CHECK(UpdatesDir(true, L"C:\\Program Files Evil\\Hovercraft Audio", pf, state).empty());  // only inside it
        CHECK(UpdatesDir(true, L"C:\\Program Files", pf, state).empty());                   // not Program Files itself
        CHECK(UpdatesDir(true, L"C:\\Program Files\\..\\Users\\me", pf, state).empty());
        CHECK(UpdatesDir(true, L"C:\\Program Files\\Hovercraft Audio", L"", state).empty());     // Program Files unknown

        // A download that did not finish is tried once more by itself only when
        // the network or the server let it down (2026-12-11).
        // The log and the tray say Windows asks "Yes" only when it does (2026-12-11:
        // the studio PC runs as administrator, UAC off, and it said so there too).
        CHECK(SetupStartedText("0.3.1", false).find("Windows asks \"Yes\" once") != std::string::npos);
        CHECK(SetupStartedText("0.3.1", true).find("asks \"Yes\"") == std::string::npos);
        CHECK(SetupStartedText("0.3.1", true).find("as administrator") != std::string::npos);
        CHECK(SetupStartedText("0.3.1", true).find("0.3.1") != std::string::npos);
        CHECK(std::string(AskYesText(true)).find("Yes") == std::string::npos);
        // ...nor when the setup did not finish (review, 2026-12-12).
        CHECK(SetupFailedText(1, false).find("\"Yes\" was not given") != std::string::npos);
        CHECK(SetupFailedText(1, true).find("Yes") == std::string::npos);
        CHECK(SetupFailedText(1, true).find("HovercraftAudioSetup.log") != std::string::npos);
        CHECK(SetupFailedText(3, true).find("cancelled") != std::string::npos);
        CHECK(std::string(AskYesText(false)).find("Yes") != std::string::npos);
        CHECK(RetryDownload("no answer in time"));
        CHECK(RetryDownload("the download was cut short (1024 of 9000 bytes)"));
        CHECK(RetryDownload("could not connect (no internet?)"));
        CHECK(RetryDownload("the connection broke off"));
        CHECK(RetryDownload("the download server answered 503"));
        CHECK(!RetryDownload("the download server answered 404"));
        CHECK(!RetryDownload("the file is bigger than it should be"));
        CHECK(!RetryDownload("the download was sent on to an address that is not trusted (evil.example)"));
        CHECK(!RetryDownload("could not write into the router's folder (error 5)"));
        CHECK(!RetryDownload("the router is stopping"));
    }

    // Windows sound with the microphone on another device than the speakers
    // (2026-12-12): two clocks drift apart. A plain queue went dry or overflowed
    // every few minutes (a silent period, a click); the drift buffer follows the
    // drift. Five minutes at 48 kHz / 480 frames, packets coming in at uneven
    // times, a 1 kHz sine: no silence, no jump.
    {
        const uint32_t period = 480;
        auto run = [&](double drift, bool plain, uint64_t& starved, uint64_t& dropped, float& worstStep) {
            DriftBuffer db;
            db.Reset(1, period);
            std::vector<float> queue;  // the old way: at least one period, at most three kept
            std::vector<float> out(period), packet(period);
            float* outs[1] = {out.data()};
            double made = 0.0, phase = 0.0;
            const double step = 2.0 * 3.141592653589793 * 997.0 / 48000.0;  // (not a whole number of cycles a period: a skip shows)
            float last = 0.0f;
            bool playing = false;
            starved = dropped = 0;
            worstStep = 0.0f;
            for (int n = 0; n < 30000; ++n) {
                // The input device makes period * (1 + drift) frames each period, in
                // packets of 480; every seventh period one comes in just too late.
                made += period * (1.0 + drift);
                const bool late = n % 7 == 3;
                while (made >= period && !(late && made < 2.0 * period)) {
                    for (uint32_t i = 0; i < period; ++i) {
                        packet[i] = static_cast<float>(0.5 * std::sin(phase));
                        phase += step;
                    }
                    made -= period;
                    if (plain) queue.insert(queue.end(), packet.begin(), packet.end());
                    else db.Push(packet.data(), period);
                }
                bool ok;
                if (plain) {
                    if (queue.size() > 3 * period) {
                        queue.erase(queue.begin(), queue.end() - 2 * period);
                        ++dropped;
                    }
                    ok = queue.size() >= period;
                    if (ok) {
                        std::copy(queue.begin(), queue.begin() + period, out.begin());
                        queue.erase(queue.begin(), queue.begin() + period);
                    } else {
                        std::fill(out.begin(), out.end(), 0.0f);
                    }
                    if (!ok && playing) ++starved;
                } else {
                    ok = db.Pull(outs);
                    starved = db.Starved();
                    dropped = db.Dropped();
                }
                if (ok) {
                    for (uint32_t i = 0; i < period; ++i) {
                        if (playing || i > 0) worstStep = std::max(worstStep, std::fabs(out[i] - last));
                        last = out[i];
                    }
                    playing = true;
                } else if (playing) {
                    worstStep = std::max(worstStep, std::fabs(last));
                    last = 0.0f;
                }
            }
        };
        uint64_t starved = 0, dropped = 0;
        float worst = 0.0f;
        // A sine at 997 Hz moves by at most 0.066 a sample; a dropout or a skip jumps more.
        for (const double drift : {0.0003, -0.0003, 0.0, 0.001, -0.001}) {  // (cheap USB parts: up to 0.1 %)
            run(drift, false, starved, dropped, worst);
            std::printf("drift %+.4f: starved %llu dropped %llu worst step %.4f\n", drift, static_cast<unsigned long long>(starved),
                        static_cast<unsigned long long>(dropped), worst);
            CHECK(starved == 0 && dropped == 0);
            CHECK(worst < 0.08f);
        }
        // The plain queue of before, same five minutes with the input 0.03 % slow: silent periods.
        run(-0.0003, true, starved, dropped, worst);
        CHECK(starved > 0);
        CHECK(worst > 0.2f);
        // The input stops (the microphone went away): silence, said; it plays on when it comes back.
        DriftBuffer db;
        db.Reset(2, period);
        std::vector<float> two(2 * period, 0.25f), l(period), r(period);
        float* lr[2] = {l.data(), r.data()};
        for (int n = 0; n < 5; ++n) db.Push(two.data(), period);
        CHECK(db.Pull(lr) && l[0] == 0.25f && r[period - 1] == 0.25f);
        int played = 1;
        while (played < 10 && db.Pull(lr)) ++played;
        CHECK(played >= 3 && played <= 4 && db.Starved() == 1 && l[0] == 0.0f);
        for (int n = 0; n < 5; ++n) db.Push(two.data(), period);
        CHECK(db.Pull(lr) && l[10] == 0.25f);
    }

    // Renamed Audio Router -> Hovercraft Audio (owner, 2026-12-12): the user's
    // choices come along from the old state folder once, never over new ones.
    {
        namespace fs = std::filesystem;
        wchar_t tmp[MAX_PATH];
        GetTempPathW(MAX_PATH, tmp);
        const fs::path parent = fs::path(tmp) / (L"ar-unit-state-" + std::to_wstring(GetCurrentProcessId()));
        std::error_code ec;
        fs::remove_all(parent, ec);
        const fs::path old = parent / L"Audio Router", now = parent / L"Hovercraft Audio";
        fs::create_directories(old / L"presets", ec);
        auto put = [](const fs::path& p, const char* text) { std::ofstream(p, std::ios::binary) << text; };
        auto read = [](const fs::path& p) {
            std::ifstream f(p, std::ios::binary);
            return std::string((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
        };
        put(old / L"device.txt", "kind=asio\nname=Focusrite USB ASIO\ncapture=1\n");
        put(old / L"routes.txt", "virtualdj/out/1-2 -> Live*/in/1-2\n");
        put(old / L"update.txt", "on=1\nid=abc\n");
        put(old / L"autostart.txt", "0\n");
        put(old / L"audio_router_gui.ini", "box=1\n");
        put(old / L"presets" / L"Studio.txt", "preset\n");
        CHECK(TakeOldState(now.wstring()));
        CHECK(read(now / L"device.txt") == "kind=asio\nname=Focusrite USB ASIO\ncapture=1\n");
        CHECK(read(now / L"routes.txt") == "virtualdj/out/1-2 -> Live*/in/1-2\n");
        CHECK(read(now / L"update.txt") == "on=1\nid=abc\n");          // the install's number stays the same
        CHECK(read(now / L"hovercraft_audio_gui.ini") == "box=1\n");    // the window's file, by its new name
        CHECK(read(now / L"presets" / L"Studio.txt") == "preset\n");
        CHECK(fs::exists(old / L"device.txt", ec));                     // the old folder stays
        // Once only: a choice made since is never overwritten.
        put(now / L"device.txt", "kind=wasapi\n");
        CHECK(!TakeOldState(now.wstring()));
        CHECK(read(now / L"device.txt") == "kind=wasapi\n");
        // ...and not again after the new folder is gone (a purge, then a new install:
        // the old folder is marked as moved).
        CHECK(fs::exists(old / kMovedMarker, ec));
        fs::remove_all(now, ec);
        CHECK(!TakeOldState(now.wstring()));
        CHECK(!fs::exists(now / L"device.txt", ec));
        // A whole file is read, also an exe that runs (the setup copies itself:
        // every 0.3.1 setup failed there, laptop 2026-12-12).
        {
            const fs::path f = now.parent_path() / L"whole.bin";
            std::string text(70000, 'x');
            text[69999] = 'z';
            put(f, text.c_str());
            std::vector<char> got;
            CHECK(ReadWholeFile(f.wstring(), got) && got.size() == 70000 && got.back() == 'z');
            CHECK(!ReadWholeFile((now.parent_path() / L"no such file.bin").wstring(), got) && got.empty());
            wchar_t me[MAX_PATH];
            GetModuleFileNameW(nullptr, me, MAX_PATH);
            CHECK(ReadWholeFile(me, got) && got.size() == fs::file_size(me, ec) && got.size() > 1000);
            fs::remove(f, ec);
        }
        // The copies older setups left in TEMP go: only folders of that name
        // holding only a setup copy and its result (owner, 2026-12-12).
        {
            const fs::path tmp = now.parent_path() / L"tmp";
            fs::create_directories(tmp / L"HovercraftAudioSetup-1-2", ec);
            put(tmp / L"HovercraftAudioSetup-1-2" / L"hovercraft_audio_setup.exe", "setup");
            put(tmp / L"HovercraftAudioSetup-1-2" / L"result.txt", "ok");
            fs::create_directories(tmp / L"AudioRouterSetup-3-4", ec);
            put(tmp / L"AudioRouterSetup-3-4" / L"audio_router_setup.exe", "setup");
            fs::create_directories(tmp / L"AudioRouterSetup-5-6", ec);
            put(tmp / L"AudioRouterSetup-5-6" / L"audio_router_setup.exe", "setup");
            put(tmp / L"AudioRouterSetup-5-6" / L"notes.txt", "not ours");
            fs::create_directories(tmp / L"SomethingSetup-7", ec);
            put(tmp / L"SomethingSetup-7" / L"x_setup.exe", "other program");
            CHECK(DropOldSetupCopies(tmp.wstring(), std::chrono::hours(1)) == 0);  // too new: a setup may run now
            CHECK(DropOldSetupCopies(tmp.wstring(), std::chrono::milliseconds(0)) == 2);
            CHECK(!fs::exists(tmp / L"HovercraftAudioSetup-1-2", ec) && !fs::exists(tmp / L"AudioRouterSetup-3-4", ec));
            CHECK(fs::exists(tmp / L"AudioRouterSetup-5-6" / L"notes.txt", ec));  // something else in it: stays
            CHECK(fs::exists(tmp / L"SomethingSetup-7", ec));                     // not ours by name: stays
            fs::remove_all(tmp, ec);
        }
        // The setups Audio Router's Update kept (12 MB each) go; nothing else there.
        fs::create_directories(old / L"updates", ec);
        put(old / L"updates" / L"AudioRouter-Setup-0.3.0.exe", "setup");
        put(old / L"updates" / L"other.txt", "keep");
        DropOldDownloads(now.wstring());
        CHECK(!fs::exists(old / L"updates" / L"AudioRouter-Setup-0.3.0.exe", ec));
        CHECK(fs::exists(old / L"updates" / L"other.txt", ec));
        // Not a folder of that name (the dev build's own state, the tests'): nothing.
        CHECK(!TakeOldState((parent / L"router").wstring()));
        CHECK(!fs::exists(parent / L"router", ec));
        fs::remove_all(parent, ec);
    }

    // device.txt (2026-12-10): read by the router, and by the driver itself to
    // play straight to the device while no router runs.
    {
        DeviceChoice c = ParseDeviceFile("kind=asio\nname=Focusrite USB ASIO\ncapture=1\n");
        CHECK(c.found && c.kind == "asio" && c.name == "Focusrite USB ASIO" && c.capture == 1);
        c = ParseDeviceFile("kind=asio\ncapture=0\n");
        CHECK(!c.found && c.capture == 0);                       // ASIO without a driver's name: none chosen
        c = ParseDeviceFile("kind=wasapi\nname=left over\n");
        CHECK(c.found && c.kind == "wasapi" && c.name.empty() && c.capture == -1);
        c = ParseDeviceFile("kind=asio\r\nname=ASIO4ALL v2 \r\ncapture=1\r\n");   // Notepad's line ends
        CHECK(c.found && c.kind == "asio" && c.name == "ASIO4ALL v2" && c.capture == 1);
        c = ParseDeviceFile("kind=wasapi");                       // no line end at all
        CHECK(c.found && c.kind == "wasapi");
        CHECK(!ParseDeviceFile("").found && !ParseDeviceFile("kind=speakers\n").found && !ParseDeviceFile("nonsense").found);
        c = ParseDeviceFile("kind=wasapi\nframes=100000\n");
        CHECK(c.found && c.frames == 4096);                       // never more than the router's buffers hold
        // Straight inside an app: the microphone when inputs are asked for, on the
        // stand-in too (laptop without its Focusrite, 2026-12-11: Live and butt got
        // no inputs while the router was off; the stand-in had left it out).
        c = ParseDeviceFile("kind=asio\nname=Focusrite USB ASIO\ncapture=1\n");
        CHECK(DirectMicrophone(c, true) && DirectMicrophone(c, false));
        CHECK(!DirectMicrophone(ParseDeviceFile("kind=asio\nname=X\ncapture=0\n"), true));
        CHECK(!DirectMicrophone(ParseDeviceFile("kind=wasapi\n"), false));   // not said: none, as before
#if !(defined(AR_RELEASE) && AR_RELEASE)
        // The silent test clock, for the tests (dev builds only).
        c = ParseDeviceFile("kind=null\nrate=44100\nframes=256\nloopback=1\nexclusive=1\n");
        CHECK(c.found && c.kind == "null" && c.name.empty() && c.rate == 44100 && c.frames == 256 && c.loopback &&
              c.exclusive);
        c = ParseDeviceFile("kind=null\r\nframes=9000\r\nloopback=0\r\n");
        CHECK(c.found && c.kind == "null" && c.frames == 4096 && c.rate == 0 && !c.loopback && !c.exclusive);
#else
        CHECK(!ParseDeviceFile("kind=null\nrate=48000\n").found);   // the release has no test clock
#endif
    }

    // A sample from an app or a device: never NaN or infinity, never beyond +-4.
    {
        const float nan = std::numeric_limits<float>::quiet_NaN();
        const float inf = std::numeric_limits<float>::infinity();
        CHECK(SafeSample(nan) == 0.0f && SafeSample(-nan) == 0.0f);
        CHECK(SafeSample(inf) == 4.0f);
        CHECK(SafeSample(-inf) == -4.0f);
        CHECK(SafeSample(5.0f) == 4.0f && SafeSample(-5.0f) == -4.0f);
        CHECK(SafeSample(0.5f) == 0.5f && SafeSample(-0.5f) == -0.5f && SafeSample(0.0f) == 0.0f);
        CHECK(SafeSample(4.0f) == 4.0f && SafeSample(-4.0f) == -4.0f);
    }

    // The state folder: the tests' own (AUDIO_ROUTER_STATE) only in dev builds.
    {
        wchar_t keep[MAX_PATH] = L"";
        const DWORD had = GetEnvironmentVariableW(L"AUDIO_ROUTER_STATE", keep, MAX_PATH);
        wchar_t local[MAX_PATH] = L"";
        const DWORD ln = GetEnvironmentVariableW(L"LOCALAPPDATA", local, MAX_PATH);
        // A folder with no dev\switch.ps1 two levels up, as an installed copy's.
        const std::wstring nowhere = L"C:\\no-such-folder-ar-unit-test\\build\\bin";
        const std::wstring installed = (ln > 0 && ln < MAX_PATH ? std::wstring(local) : nowhere) + L"\\Hovercraft Audio";

        SetEnvironmentVariableW(L"AUDIO_ROUTER_STATE", nullptr);
        CHECK(StateDirFor(nowhere) == installed);
        SetEnvironmentVariableW(L"AUDIO_ROUTER_STATE", L"D:\\tests\\router");
#if !(defined(AR_RELEASE) && AR_RELEASE)
        CHECK(StateDirFor(nowhere) == L"D:\\tests\\router");
#else
        CHECK(StateDirFor(nowhere) == installed);   // an installed driver never follows a stray variable
#endif
        SetEnvironmentVariableW(L"AUDIO_ROUTER_STATE", nullptr);

        // A dev build in <project>\build\bin: <project>\.dev-state\router.
        wchar_t tmp[MAX_PATH] = L"";
        const DWORD tn = GetTempPathW(MAX_PATH, tmp);
        if (tn > 0 && tn < MAX_PATH) {
            const std::wstring project = std::wstring(tmp) + L"ar-unit-state-" + std::to_wstring(GetCurrentProcessId());
            const std::wstring script = project + L"\\dev\\switch.ps1";
            CreateDirectoryW(project.c_str(), nullptr);
            CreateDirectoryW((project + L"\\dev").c_str(), nullptr);
            HANDLE h = CreateFileW(script.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, 0, nullptr);
            CHECK(h != INVALID_HANDLE_VALUE);
            if (h != INVALID_HANDLE_VALUE) CloseHandle(h);
            const std::wstring bin = project + L"\\build\\bin";
#if !(defined(AR_RELEASE) && AR_RELEASE)
            CHECK(StateDirFor(bin) == bin + L"\\..\\..\\.dev-state\\router");
#else
            CHECK(StateDirFor(bin) == installed);   // never the dev rule in the release
#endif
            DeleteFileW(script.c_str());
            RemoveDirectoryW((project + L"\\dev").c_str());
            RemoveDirectoryW(project.c_str());
        }

        if (had > 0 && had < MAX_PATH) SetEnvironmentVariableW(L"AUDIO_ROUTER_STATE", keep);
    }

    // The objects the router and the drivers share are made with
    // SharedObjectSecurity(): whoever makes one first (an app run as administrator
    // or not), the others can open it (review, 2026-12-11). Windows' default would
    // let only the maker's own account (or only Administrators) in, with no label.
    {
        SECURITY_ATTRIBUTES* sa = SharedObjectSecurity();
        CHECK(sa != nullptr);
        CHECK(sa == SharedObjectSecurity());  // built once, kept
        // This account, not every signed-in user (review, 2026-12-12).
        const std::wstring sddl = SharedObjectSddl(), me = UserSidText();
        CHECK(!me.empty() && me.rfind(L"S-1-", 0) == 0);
        CHECK(sddl.find(L"(A;;GA;;;" + me + L")") != std::wstring::npos && sddl.find(L";;;IU)") == std::wstring::npos);
        CHECK(sddl.find(L"(A;;GA;;;SY)") != std::wstring::npos && sddl.find(L"(A;;GA;;;BA)") != std::wstring::npos);
        const std::wstring name =
            L"Local\\ar-unit-test-shared-" + std::to_wstring(GetCurrentProcessId()) + L"-" + std::to_wstring(GetTickCount64());
        HANDLE made = CreateFileMappingW(INVALID_HANDLE_VALUE, sa, PAGE_READWRITE, 0, 4096, name.c_str());
        const DWORD madeErr = GetLastError();
        CHECK(made != nullptr && madeErr != ERROR_ALREADY_EXISTS);
        if (made) {
            HANDLE again = OpenFileMappingW(FILE_MAP_ALL_ACCESS, FALSE, name.c_str());
            CHECK(again != nullptr);
            if (again) {
                auto* a = static_cast<volatile uint32_t*>(MapViewOfFile(made, FILE_MAP_ALL_ACCESS, 0, 0, 4096));
                auto* b = static_cast<volatile uint32_t*>(MapViewOfFile(again, FILE_MAP_ALL_ACCESS, 0, 0, 4096));
                CHECK(a != nullptr && b != nullptr);
                if (a && b) {
                    a[0] = 0x31545241u;
                    CHECK(b[0] == 0x31545241u);  // one section, seen through both
                    b[1] = 7;
                    CHECK(a[1] == 7);
                }
                if (a) UnmapViewOfFile(const_cast<uint32_t*>(a));
                if (b) UnmapViewOfFile(const_cast<uint32_t*>(b));
                CloseHandle(again);
            }
            // What it carries: full access for this account (not every signed-in
            // user: review, 2026-12-12), SYSTEM and Administrators, and the medium
            // integrity label.
            PACL dacl = nullptr, sacl = nullptr;
            PSECURITY_DESCRIPTOR sd = nullptr;
            const DWORD e = GetSecurityInfo(made, SE_KERNEL_OBJECT, DACL_SECURITY_INFORMATION | LABEL_SECURITY_INFORMATION,
                                            nullptr, nullptr, &dacl, &sacl, &sd);
            CHECK(e == ERROR_SUCCESS);
            bool user = false, iu = false, sy = false, ba = false, medium = false;
            PSID meSid = nullptr;
            ConvertStringSidToSidW(UserSidText().c_str(), &meSid);
            ACL_SIZE_INFORMATION info{};
            if (e == ERROR_SUCCESS && dacl && GetAclInformation(dacl, &info, sizeof info, AclSizeInformation)) {
                for (DWORD i = 0; i < info.AceCount; ++i) {
                    void* ace = nullptr;
                    if (!GetAce(dacl, i, &ace) || static_cast<ACE_HEADER*>(ace)->AceType != ACCESS_ALLOWED_ACE_TYPE) continue;
                    const auto* allowed = static_cast<ACCESS_ALLOWED_ACE*>(ace);
                    const bool full = allowed->Mask == GENERIC_ALL || (allowed->Mask & SECTION_ALL_ACCESS) == SECTION_ALL_ACCESS;
                    PSID sid = const_cast<DWORD*>(&allowed->SidStart);
                    if (full && meSid && EqualSid(sid, meSid)) user = true;
                    if (IsWellKnownSid(sid, WinInteractiveSid)) iu = true;
                    if (full && IsWellKnownSid(sid, WinLocalSystemSid)) sy = true;
                    if (full && IsWellKnownSid(sid, WinBuiltinAdministratorsSid)) ba = true;
                }
            }
            if (e == ERROR_SUCCESS && sacl && GetAclInformation(sacl, &info, sizeof info, AclSizeInformation)) {
                for (DWORD i = 0; i < info.AceCount; ++i) {
                    void* ace = nullptr;
                    if (!GetAce(sacl, i, &ace) || static_cast<ACE_HEADER*>(ace)->AceType != SYSTEM_MANDATORY_LABEL_ACE_TYPE)
                        continue;
                    const auto* label = static_cast<SYSTEM_MANDATORY_LABEL_ACE*>(ace);
                    if (IsWellKnownSid(const_cast<DWORD*>(&label->SidStart), WinMediumLabelSid)) medium = true;
                }
            }
            CHECK(user && !iu);  // this account (as administrator or not), not every signed-in user
            if (meSid) LocalFree(meSid);
            CHECK(sy && ba);
            CHECK(medium);  // a normal process may write to one an elevated process made
            if (sd) LocalFree(sd);
            CloseHandle(made);
        }
    }

    // An app's sound from Windows comes in 10 ms packets (480 frames) while the
    // router may run at 128: with the packet size the drift buffer keeps room for
    // a whole packet; sized by the period alone it let go of one again and again
    // (a click every few packets). One minute, the app's clock 0.02 % off either
    // way, some packets a period late.
    {
        for (const bool sized : {true, false}) {
            for (const double drift : {0.0002, -0.0002}) {
                DriftBuffer db;
                db.Reset(2, 128, sized ? 480 : 0);
                std::vector<float> packet(480 * 2), l(128), r(128);
                float* outs[2] = {l.data(), r.data()};
                double made = 0.0, phase = 0.0;
                for (int n = 0; n < 22500; ++n) {
                    made += 128.0 * (1.0 + drift);
                    const bool late = n % 13 == 6;
                    while (made >= 480.0 && !(late && made < 480.0 + 128.0)) {
                        for (int i = 0; i < 480; ++i) {
                            packet[2 * i] = packet[2 * i + 1] = static_cast<float>(0.5 * std::sin(phase));
                            phase += 2.0 * 3.141592653589793 * 997.0 / 48000.0;
                        }
                        db.Push(packet.data(), 480);
                        made -= 480.0;
                    }
                    db.Pull(outs);
                }
                if (sized) CHECK(db.Starved() == 0 && db.Dropped() == 0);
                else CHECK(db.Starved() + db.Dropped() > 0);  // (what it did without)
            }
        }
    }

    // A holder entry carries its app's start time: an entry whose pid Windows has
    // given to another program since is told apart (review, 2026-12-12).
    {
        DirectHolder h{};
        const uint32_t me = GetCurrentProcessId();
        const uint64_t started = ProcessStartTime(me);
        CHECK(started != 0);
        WriteHolderApp(h, L"Ableton Live 12 Suite", started);
        CHECK(std::wstring(h.app) == L"Ableton Live 12 Suite");  // the name, as older routers read it
        uint64_t t = 0;
        CHECK(HolderStarted(h, t) && t == started);
        CHECK(!HolderPidReused(h, me));       // still the app that wrote it
        WriteHolderApp(h, L"Ableton Live 12 Suite", started + 10000000);
        CHECK(HolderPidReused(h, me));        // the pid belongs to another process now
        CHECK(!HolderPidReused(h, 0));
        // The same for an app's slot on the router.
        wchar_t slotApp[kAppNameLen] = {};
        WriteAppStamp(slotApp, L"butt", started);
        CHECK(std::wstring(slotApp) == L"butt" && !AppPidReused(slotApp, me));
        WriteAppStamp(slotApp, L"butt", started - 10000000);
        CHECK(AppPidReused(slotApp, me));
        // An entry of a driver up to 0.3.0: no start time, the pid alone counts.
        DirectHolder old{};
        wcsncpy(old.app, L"VirtualDJ", kAppNameLen - 1);
        CHECK(!HolderStarted(old, t) && !HolderPidReused(old, me));
        // A long name is cut before the stamp, with a 0 after it.
        const std::wstring longName(100, L'x');
        WriteHolderApp(h, longName, started);
        CHECK(std::wstring(h.app).size() == static_cast<size_t>(kStampAt - 1));
        CHECK(HolderStarted(h, t) && t == started);
    }

    // The control pipe is this session's own, and a call finds no router at once
    // when asked to be quick (the window polls every frame: review, 2026-12-12).
    {
        DWORD session = 0;
        ProcessIdToSessionId(GetCurrentProcessId(), &session);
        CHECK(PipeName() == std::wstring(kOldPipeName) + L"." + std::to_wstring(session));
        std::string reply;
        const ULONGLONG t0 = GetTickCount64();
        const bool there = PipeCall("status", reply, 1000, true);
        CHECK(there || GetTickCount64() - t0 < 150);
    }

#include "gui_logic_tests.inc"
#include "driver_fix_tests.inc"
#include "router_fix_tests.inc"
#include "setup_fix_tests.inc"
    std::printf("%d passed, %d failed\n", g_passed, g_failed);
    return g_failed ? 1 : 0;
}
