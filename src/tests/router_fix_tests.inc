// Hovercraft Audio - tests for the router's fixes of the 1.0.0 bug round
// (2026-12-13), read into unit_tests.cpp's main(). Each part names the finding.
// Copyright (C) 2026 Samz Paul. Licensed under the GNU GPL version 3.
{
    namespace fs = std::filesystem;
    wchar_t tmpDir[MAX_PATH];
    GetTempPathW(MAX_PATH, tmpDir);
    const fs::path dir = fs::path(tmpDir) / (L"ar-router-fix-" + std::to_wstring(GetCurrentProcessId()));
    std::error_code ec;
    fs::remove_all(dir, ec);
    fs::create_directories(dir, ec);

    // R1: a Windows-sound microphone that stops while the speakers play on is
    // noticed (it stayed silent for good). Half a second without a packet after
    // packets came; one that never gave any is left alone (some start slowly).
    {
        ar::InputWatch w;
        w.Start(1000);
        CHECK(!w.Stopped(0, 6000));   // none yet, even after 5 s: not "stopped"
        CHECK(!w.Stopped(2, 7000));   // packets
        CHECK(!w.Stopped(0, 7400));   // a moment without
        CHECK(!w.Stopped(0, 7500));
        CHECK(w.Stopped(0, 7501));    // over half a second: it stopped
        w.Start(9000);                // opened and started again
        CHECK(!w.Stopped(0, 10000));
    }

    // R2: Windows sound on the default device follows Windows' default.
    {
        ar::DefaultFollow f;
        f.output = true;
        f.outId = L"{speakers}";
        CHECK(f.Change(true, L"{headphones}") == 1);  // headphones became the default: reopen there
        CHECK(f.Change(true, L"{speakers}") == 0);    // the one it has: nothing to do
        CHECK(f.Change(true, nullptr) == 1);          // no default output left (unplugged)
        CHECK(f.Change(false, L"{usb mic}") == 0);    // the input is not followed (no inputs asked for)
        f.input = true;                               // inputs asked for, no microphone opened
        CHECK(f.Change(false, L"{usb mic}") == 2);    // a microphone plugged in: reopen with it
        CHECK(f.Change(false, nullptr) == 0);
        f.inId = L"{usb mic}";
        CHECK(f.Change(false, L"{usb mic}") == 0 && f.Change(false, L"{webcam}") == 2);
        const ar::DefaultFollow chosen;  // a device chosen by its id follows nothing
        CHECK(chosen.Change(true, L"{x}") == 0 && chosen.Change(false, L"{x}") == 0);
    }

    // R3: the microphone's drift buffer leaves room for a whole packet of it. A
    // 480-frame microphone packet beside a 128-frame output ran it dry (a click);
    // a microphone converted to the speakers' rate (R7) comes in 10 ms packets too.
    // One minute, the microphone's clock 0.05 % off either way, some packets late.
    {
        for (const bool sized : {true, false}) {
            uint64_t trouble = 0;
            for (const double drift : {0.0005, -0.0005}) {
                ar::DriftBuffer db;
                db.Reset(1, 128, sized ? 480 : 0);  // (Open and Start: in_.frames, or nothing as before)
                std::vector<float> packet(480, 0.25f), out(128);
                float* outs[1] = {out.data()};
                double made = 0.0;
                for (int n = 0; n < 22500; ++n) {
                    made += 128.0 * (1.0 + drift);
                    const bool late = n % 11 == 5;
                    while (made >= 480.0 && !(late && made < 480.0 + 128.0)) {
                        db.Push(packet.data(), 480);
                        made -= 480.0;
                    }
                    db.Pull(outs);
                }
                if (sized) CHECK(db.Starved() == 0 && db.Dropped() == 0);
                trouble += db.Starved() + db.Dropped();
            }
            if (!sized) CHECK(trouble > 0);  // (what it did before)
        }
    }

    // R4: an unreadable routes.txt (sounds.txt) is not a missing one.
    {
        const std::wstring routes = (dir / L"routes.txt").wstring();
        std::string text = "left over";
        CHECK(ar::ReadTextFile(routes, text, 2) == ar::TextFile::Missing && text.empty());
        CHECK(ar::ReadTextFile((dir / L"no folder" / L"routes.txt").wstring(), text, 2) == ar::TextFile::Missing);
        {
            std::ofstream f(fs::path(routes), std::ios::binary);
            f << "virtualdj/out/1-2 -> dev/out/1-2\n";
        }
        CHECK(ar::ReadTextFile(routes, text, 2) == ar::TextFile::Read && text == "virtualdj/out/1-2 -> dev/out/1-2\n");
        // Held by another program that shares it with nobody (a scanner right
        // after sign-in): unreadable, after trying again. Before, the default
        // cables came in and the next change saved them over this file.
        HANDLE held = CreateFileW(routes.c_str(), GENERIC_READ, 0, nullptr, OPEN_EXISTING, 0, nullptr);
        CHECK(held != INVALID_HANDLE_VALUE);
        const ULONGLONG t0 = GetTickCount64();
        CHECK(ar::ReadTextFile(routes, text, 3) == ar::TextFile::Unreadable && text.empty());
        CHECK(GetTickCount64() - t0 >= 400);  // tried three times, 250 ms apart
        if (held != INVALID_HANDLE_VALUE) CloseHandle(held);
        CHECK(ar::ReadTextFile(routes, text, 1) == ar::TextFile::Read);  // let go: read
        {
            std::ofstream f(fs::path(routes), std::ios::binary | std::ios::trunc);
        }
        CHECK(ar::ReadTextFile(routes, text, 1) == ar::TextFile::Read && text.empty());  // empty: no cables, not missing
    }

    // R6: router.log is kept to about 1 MB (the one before as router.log.old),
    // and a message that repeats every 2 s is said at most every 5 minutes.
    {
        CHECK(ar::kLogMostBytes == 1024u * 1024u);
        const std::wstring log = (dir / L"router.log").wstring();
        {
            std::ofstream f(fs::path(log), std::ios::binary);
            f << std::string(2000, 'a');
        }
        CHECK(!ar::RotateLogIfBig(log, 4096) && ar::FileBytes(log) == 2000);  // small: stays
        {
            std::ofstream f(fs::path(log), std::ios::binary | std::ios::app);
            f << std::string(3000, 'b');
        }
        CHECK(ar::RotateLogIfBig(log, 4096));
        CHECK(!fs::exists(fs::path(log), ec) && ar::FileBytes(log + L".old") == 5000);
        {
            std::ofstream f(fs::path(log), std::ios::binary);
            f << std::string(6000, 'c');
        }
        CHECK(ar::RotateLogIfBig(log, 4096) && ar::FileBytes(log + L".old") == 6000);  // the older one goes
        CHECK(!ar::RotateLogIfBig(log, 4096));  // (nothing there now)

        const std::string fail = "cannot open the device: no output device (trying again every 2 s)";
        ar::RepeatGate day;
        int said = 0;
        for (uint64_t t = 0; t < 24ull * 3600 * 1000; t += 2000) said += day.Say(fail, t) ? 1 : 0;
        CHECK(said >= 24 * 12 - 1 && said <= 24 * 12 + 1);  // a day: every 5 minutes (43200 lines before)
        ar::RepeatGate g;
        CHECK(g.Say(fail, 0) && g.Skipped() == 0);
        for (int i = 1; i < 150; ++i) CHECK(!g.Say(fail, i * 2000ull));
        CHECK(g.Say(fail, 300000) && g.Skipped() == 149);  // said again with how often it came meanwhile
        // Another message is said at once; two that take turns are each held back.
        const std::string warn = "Focusrite USB ASIO is not available (no clock): playing on Windows sound until it is";
        CHECK(g.Say(warn, 300001));
        CHECK(!g.Say(fail, 302000) && !g.Say(warn, 302001));
        g.Reset();  // a device played a while: said again at once
        CHECK(!g.Any() && g.Say(fail, 304000) && g.Any());
    }

    // R8: a sound box's lock is waited for a moment, not given up at once (a
    // whole period was lost, a click).
    {
        std::mutex m;
        std::unique_lock<std::mutex> free(m, std::defer_lock);
        CHECK(ar::LockBriefly(free) && free.owns_lock());
        free.unlock();
        // Held the whole time: it gives up soon (the audio thread never waits long).
        std::atomic<bool> holding{false}, release{false};
        std::thread holder([&] {
            std::lock_guard<std::mutex> g(m);
            holding = true;
            while (!release.load()) std::this_thread::yield();
        });
        while (!holding.load()) std::this_thread::yield();
        LARGE_INTEGER qf, q0, q1;
        QueryPerformanceFrequency(&qf);
        QueryPerformanceCounter(&q0);
        std::unique_lock<std::mutex> busy(m, std::defer_lock);
        const bool got = ar::LockBriefly(busy, 50);
        QueryPerformanceCounter(&q1);
        CHECK(!got);
        CHECK((q1.QuadPart - q0.QuadPart) * 1000 / qf.QuadPart < 20);  // (50 us asked; room for a busy machine)
        release = true;
        holder.join();
        // Let go a few microseconds after the audio thread asked (the copy thread
        // putting a packet in): it gets it, where try_lock alone did not.
        int plainGot = 0, briefGot = 0;
        for (int attempt = 0; attempt < 20; ++attempt) {
            std::atomic<int> stage{0};
            std::thread copier([&] {
                std::lock_guard<std::mutex> g(m);
                stage = 1;
                while (stage.load() != 2) {
                }
                const auto until = std::chrono::steady_clock::now() + std::chrono::microseconds(5);
                while (std::chrono::steady_clock::now() < until) {
                }
            });
            while (stage.load() != 1) {
            }
            std::unique_lock<std::mutex> audio(m, std::defer_lock);
            stage = 2;
            const bool plain = audio.try_lock();  // the old way
            const bool brief = plain || ar::LockBriefly(audio, 5000);
            if (audio.owns_lock()) audio.unlock();
            copier.join();
            plainGot += plain ? 1 : 0;
            briefGot += brief ? 1 : 0;
        }
        CHECK(briefGot >= 18);
        CHECK(plainGot <= 2);
    }

    // R9: an ASIO driver that asks to be reopened right after every start.
    {
        ar::EarlyAsks e;
        CHECK(!e.TooMany(300));
        e.Ended(true, 300);   // reopened
        CHECK(!e.TooMany(300));
        e.Ended(true, 400);   // reopened again
        CHECK(e.TooMany(300));     // the third early request: not reopened (ASIO plays on; Windows sound waits 2 s)
        CHECK(!e.TooMany(2500));   // later in a run it is the device's own settings: reopened
        CHECK(e.Tell() && !e.Tell());  // said once
        e.Ignored();
        e.Ended(true, 60000);      // it played on, then really asked
        CHECK(e.TooMany(300));     // the driver's habit is kept
        e.Ended(false, 5000);      // a run that ended otherwise, nothing ignored: starts over
        CHECK(!e.TooMany(300) && e.InARow() == 0 && e.Tell());
        e.Ended(true, 100);
        e.Ended(true, 2500);       // the second came late: no habit
        CHECK(e.InARow() == 0);
        e.Ended(true, 100);
        e.Ended(true, 100);
        e.Reset();                 // another device chosen
        CHECK(!e.TooMany(100));
    }

    // R10: an app's sound is not taken when that app started the router (its
    // settings page): Windows gives an app's sound with that of every process
    // it started, the router's own mix too.
    {
        // VirtualDJ (100) started the window (200), the window the router (300).
        std::map<uint32_t, uint32_t> parent = {{300, 200}, {200, 100}, {100, 4}, {4, 0}};
        std::map<uint32_t, uint64_t> started = {{4, 1}, {100, 10}, {200, 20}, {300, 30}};
        auto P = [&](uint32_t p) -> uint32_t {
            const auto it = parent.find(p);
            return it == parent.end() ? 0 : it->second;
        };
        auto S = [&](uint32_t p) -> uint64_t {
            const auto it = started.find(p);
            return it == started.end() ? 0 : it->second;
        };
        CHECK(ar::IsAncestorOf(100, 300, P, S));   // VirtualDJ: refused
        CHECK(ar::IsAncestorOf(200, 300, P, S));
        CHECK(!ar::IsAncestorOf(555, 300, P, S));  // another app: taken
        CHECK(!ar::IsAncestorOf(300, 300, P, S) && !ar::IsAncestorOf(0, 300, P, S));
        started[100] = 0;                          // VirtualDJ runs as administrator (no start time): still refused
        CHECK(ar::IsAncestorOf(100, 300, P, S));
        started[100] = 10;
        started[200] = 40;                         // the window ended; its pid now belongs to a newer program
        CHECK(!ar::IsAncestorOf(200, 300, P, S) && !ar::IsAncestorOf(100, 300, P, S));
        parent = {{1, 2}, {2, 1}};                 // stale numbers in a loop: it ends
        started.clear();
        CHECK(!ar::IsAncestorOf(99, 1, P, S));
        // Hovercraft Audio's own names never come in from sounds.txt either (LoadSounds).
        CHECK(ar::IsHovercraftItself(ar::SoundAppName("hovercraft_audio.exe")));
    }

    // W1: a program with spaces ("Serato DJ Pro") can be brought in.
    {
        const std::string line = ar::SoundsReplyLine("serato dj pro", 4242, "Serato DJ \"Pro\"");
        CHECK(line == "sound app=\"serato dj pro\" pid=4242 title=\"Serato DJ 'Pro'\"\n");
        std::vector<ar::gui::SoundApp> apps;
        CHECK(ar::gui::SoundAppsFromReply(line + ar::SoundsReplyLine("chrome", 7, "Google Chrome"), apps));
        CHECK(apps.size() == 2);
        if (apps.size() == 2) {
            CHECK(apps[0].app == "serato dj pro" && apps[0].pid == 4242 && apps[0].title == "Serato DJ 'Pro'");
            CHECK(apps[1].app == "chrome" && apps[1].title == "Google Chrome");
        }
        // capture add <program>: as typed, spaces and all, or in quotes as "sounds" gives it.
        CHECK(ar::CaptureProgram("Serato DJ Pro") == "serato dj pro");
        CHECK(ar::CaptureProgram("\"serato dj pro\"") == "serato dj pro");
        CHECK(ar::CaptureProgram("  Serato DJ Pro.exe ") == "serato dj pro");
        CHECK(ar::CaptureProgram("chrome") == "chrome");
        CHECK(ar::CaptureProgram("\"\"").empty() && ar::CaptureProgram("\"chr\"ome\"").empty() && ar::CaptureProgram("").empty());
        // ...the same name a running "Serato DJ Pro.exe" has (TopProcessOf, AppsWithSound).
        CHECK(ar::SoundAppName("Serato DJ Pro.exe") == ar::CaptureProgram("Serato DJ Pro"));
        // A route from it reads back.
        ar::Route r;
        std::string err;
        CHECK(ar::ParseRoute("sound:serato dj pro/out/1-2 -> dev/out/1-2", r, err) && r.src.sound && r.src.app == "serato dj pro");
        // sounds.txt as SaveSounds writes it and LoadSounds reads it: one program a line, spaces kept.
        const std::wstring sounds = (dir / L"sounds.txt").wstring();
        {
            std::ofstream f(fs::path(sounds), std::ios::binary);
            f << "# Hovercraft Audio: apps whose own sound comes in as a box (sound:<program>)\nserato dj pro\nchrome\r\n";
        }
        std::string text;
        CHECK(ar::ReadTextFile(sounds, text, 1) == ar::TextFile::Read);
        std::istringstream in(text);
        std::string l;
        std::vector<std::string> names;
        while (std::getline(in, l))
            if (!l.empty() && l[0] != '#') names.push_back(ar::SoundAppName(l));
        CHECK(names.size() == 2 && names[0] == "serato dj pro" && names[1] == "chrome");
    }

    fs::remove_all(dir, ec);
}
