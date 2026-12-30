// Hovercraft Audio - tests for the router's fixes of the 1.0.0 bug round
// (2026-12-13) and, at the end, of the studio audit of 1.2.0 (2026-12-23), read
// into unit_tests.cpp's main(). Each part names the finding.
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

    // -----------------------------------------------------------------------
    // The studio audit of 1.2.0 (2026-12-23). Each part names the finding.

    // RTR-7 / DOC-3: every line of router.log carries the date, as driver.log's
    // do; the window's Log tab and "log" on the pipe keep the time only (the
    // tests and the window read those: "<seq> <level> <time> <text>"). A run's
    // first line names the version and the day.
    {
        SYSTEMTIME t{};
        t.wYear = 2026;
        t.wMonth = 12;
        t.wDay = 3;
        t.wHour = 7;
        t.wMinute = 5;
        t.wSecond = 9;
        t.wMilliseconds = 81;
        const ar::LogText plain = ar::LogLineText(t, 0, "streaming: ASIO 'Focusrite USB ASIO' 48000 Hz");
        CHECK(plain.shown == "07:05:09.081 streaming: ASIO 'Focusrite USB ASIO' 48000 Hz");  // as it always was
        CHECK(plain.filed == "2026-12-03 07:05:09.081 streaming: ASIO 'Focusrite USB ASIO' 48000 Hz");
        CHECK(ar::LogLineText(t, 1, "late").shown == "07:05:09.081 WARNING: late");
        CHECK(ar::LogLineText(t, 2, "no device").filed == "2026-12-03 07:05:09.081 PROBLEM: no device");
        CHECK(ar::StartLine("Hovercraft Audio", "1.2.1", t, 6324, false, false) ==
              "---- Hovercraft Audio 1.2.1 starting on 2026-12-03 (pid 6324)");
        CHECK(ar::StartLine("Hovercraft Audio", "1.2.1", t, 6324, true, true) ==
              "---- Hovercraft Audio 1.2.1 starting on 2026-12-03 (pid 6324, as administrator) at sign-in");
    }

    // DOC-4: a device, rate or buffer chosen by the user leaves a line that says
    // it was chosen (it read like the router leaving the interface by itself).
    {
        CHECK(ar::DeviceChosenLine("in the window or by a command", "wasapi", "", "asio", "Focusrite USB ASIO") ==
              "device chosen in the window or by a command: Windows sound (it was Focusrite USB ASIO)");
        CHECK(ar::DeviceChosenLine("in the menu of the icon by the clock", "asio", "Focusrite USB ASIO", "wasapi", "") ==
              "device chosen in the menu of the icon by the clock: Focusrite USB ASIO (it was Windows sound)");
        CHECK(ar::DeviceChosenLine("in the window or by a command", "asio", "Focusrite USB ASIO", "asio", "Focusrite USB ASIO") ==
              "device chosen in the window or by a command: Focusrite USB ASIO (the same as before: it is opened again)");
        CHECK(ar::SettingsChosenLine(44100, 128, true) ==
              "settings chosen in the window or by a command: rate 44100 Hz, buffer 128 frames, microphone on");
        CHECK(ar::SettingsChosenLine(0, 0, false) ==
              "settings chosen in the window or by a command: the device's own rate, the device's own buffer, microphone off");
        // 1.2.2: a buffer for Hovercraft Audio alone is said too (and only then).
        CHECK(ar::SettingsChosenLine(0, 128, true, true) ==
              "settings chosen in the window or by a command: the device's own rate, buffer 128 frames, microphone on, "
              "the device for Hovercraft Audio alone (other programs are silent on it)");
        CHECK(ar::SettingsChosenLine(44100, 128, true, false) == ar::SettingsChosenLine(44100, 128, true));
    }

    // 1.2.2 (owner, 2026-12-28, after a review: "the lowest buffer was 480"):
    // Windows sound for Hovercraft Audio alone. The way was there only as a
    // hidden "config mode=", was lost at the next start, and the window knew
    // nothing of it. Now: the ways "config mode=" takes, what the status says of
    // it, and device.txt keeping it (exclusive=1 beside kind=wasapi).
    {
        CHECK(ar::ModeKnown("shared") && ar::ModeKnown("auto") && ar::ModeKnown("exclusive"));
        CHECK(!ar::ModeKnown("") && !ar::ModeKnown("Shared") && !ar::ModeKnown("alone"));
        CHECK(ar::AloneFields(false, 480, 480, 144, false, "") == " alone=0 smin=480 smax=480 amin=144 alonenow=0 alonenote=\"\" alonelost=0");
        CHECK(ar::AloneFields(true, 128, 480, 0, true, "") == " alone=1 smin=128 smax=480 amin=0 alonenow=1 alonenote=\"\" alonelost=0");
        // The periods lost while it has the device alone: last, after the older fields.
        CHECK(ar::AloneFields(true, 480, 480, 144, true, "", 1684) == " alone=1 smin=480 smax=480 amin=144 alonenow=1 alonenote=\"\" alonelost=1684");
        {
            // Counted second by second, the last 10 seconds (the studio's interface
            // through its Windows driver, 2026-12-29: 168 a second at 144 frames).
            ar::AloneLost lost;
            CHECK(lost.Add(0) == 0);
            CHECK(lost.Add(168) == 168);
            for (int i = 0; i < 8; ++i) lost.Add(168);
            CHECK(lost.Add(168) == 1680);  // ten seconds full
            CHECK(lost.Add(0) == 1512);    // the oldest second goes out
            for (int i = 0; i < 9; ++i) lost.Add(0);
            CHECK(lost.Add(0) == 0);       // ten clean seconds: nothing left
            lost.Add(5);
            lost.Clear();                  // the sound started again: the old buffer's losses are gone
            CHECK(lost.Add(1) == 1);
            CHECK(lost.Add(5000000) == 1000001);  // a wild number does not run over
        }
        // A quote in the reason would end the field early: it becomes '.
        CHECK(ar::AloneFields(true, 480, 480, 144, false, "\"Speakers\": exclusive mode is turned off") ==
              " alone=1 smin=480 smax=480 amin=144 alonenow=0 alonenote=\"'Speakers': exclusive mode is turned off\" alonelost=0");
        // device.txt: only Windows sound, only when the file says so.
        CHECK(ar::WasapiAlone(ar::ParseDeviceFile("kind=wasapi\nname=\ncapture=1\nrate=0\nframes=128\nexclusive=1\n")));
        CHECK(!ar::WasapiAlone(ar::ParseDeviceFile("kind=wasapi\nname=\ncapture=1\nrate=0\nframes=128\n")));
        CHECK(!ar::WasapiAlone(ar::ParseDeviceFile("kind=wasapi\nframes=128\nexclusive=0\n")));
        CHECK(!ar::WasapiAlone(ar::ParseDeviceFile("kind=asio\nname=Focusrite USB ASIO\nframes=128\nexclusive=1\n")));
        CHECK(!ar::WasapiAlone(ar::ParseDeviceFile("exclusive=1\n")));  // no device named
    }

    // DOC-5: an app's leaving is said as plainly as its arrival, once each.
    {
        ar::SlotNews n = ar::SlotChange(0, 0, 0, 0);
        CHECK(!n.closed && !n.opened);  // a free place stays free
        n = ar::SlotChange(0, 0, 13640, 0);
        CHECK(n.opened && !n.closed);
        n = ar::SlotChange(13640, 500, 13640, 900);
        CHECK(!n.opened && !n.closed);  // it plays on
        n = ar::SlotChange(13640, 900, 0, 0);
        CHECK(n.closed && !n.opened);   // (never said before)
        // VirtualDJ closed and came back as another process between two looks.
        n = ar::SlotChange(8992, 900, 7840, 0);
        CHECK(n.closed && n.opened);
        // Live closed the driver and had it open again 4 ms later (the same
        // process, the same place): its periods start at 0 again.
        n = ar::SlotChange(4321, 100000, 4321, 3);
        CHECK(n.closed && n.opened);
        n = ar::SlotChange(4321, 0, 4321, 0);
        CHECK(!n.closed && !n.opened);  // open, not playing yet
        // One line an event, however often the place is looked at.
        const uint32_t pids[] = {0, 0, 77, 77, 77, 77, 0, 0, 0, 88, 88, 0};
        const uint64_t cycles[] = {0, 0, 0, 40, 80, 2, 0, 0, 0, 0, 10, 0};
        uint32_t told = 0;
        uint64_t toldCycles = 0;
        int opened = 0, closed = 0;
        for (int i = 0; i < 12; ++i) {
            const ar::SlotNews e = ar::SlotChange(told, toldCycles, pids[i], cycles[i]);
            opened += e.opened ? 1 : 0;
            closed += e.closed ? 1 : 0;
            told = pids[i];
            toldCycles = cycles[i];
        }
        CHECK(opened == 3 && closed == 3);  // 77 came, closed and came back, left; 88 came and left
        CHECK(ar::SlotLine(1, "virtualdj", 13640, true) == "slot 1: virtualdj (pid 13640) opened the driver");  // (as it was)
        CHECK(ar::SlotLine(1, "virtualdj", 13640, false) == "slot 1: virtualdj (pid 13640) closed the driver");
    }

    // GAP-10: the place of an app that went away is freed with the rate it had
    // asked for (a 1.0.0 driver taking the place next does not clear it).
    {
        auto slot = std::make_unique<ar::ClientSlot>();
        slot->state.store(ar::kSlotRunning);
        slot->pid.store(4242);
        slot->activeIn.store(3);
        slot->activeOut.store(3);
        slot->askedRate.store(44100);
        wcscpy(slot->app, L"FL64");
        ar::FreeLeftSlot(*slot);
        CHECK(slot->askedRate.load() == 0);
        CHECK(slot->state.load() == ar::kSlotFree && slot->pid.load() == 0 && slot->app[0] == 0 &&
              slot->activeIn.load() == 0 && slot->activeOut.load() == 0);
    }

    // RTR-6 / DEV-3: the silent test clock is for dev builds only: "device null"
    // and --device null are refused in the release, as kind=null in device.txt was.
    {
        CHECK(ar::DeviceKindUsable("wasapi", true) && ar::DeviceKindUsable("asio", true));
        CHECK(!ar::DeviceKindUsable("null", true));   // the release
        CHECK(ar::DeviceKindUsable("null", false));   // dev builds: the tests run on it
        CHECK(!ar::DeviceKindUsable("", true) && !ar::DeviceKindUsable("NULL", false) && !ar::DeviceKindUsable("speakers", false));
        CHECK(ar::DeviceKindUsable("null") == !ar::kReleaseBuild);
        CHECK(ar::ParseDeviceFile("kind=null\n").found == ar::DeviceKindUsable("null"));  // the file and the pipe agree
    }

    // RTR-11: the icon by the clock, refused by Windows, is tried again: at
    // every 500 ms tick for 5 s, then every 5 s for two minutes, then once a minute.
    {
        CHECK(ar::TrayRetryDue(1, 1) && !ar::TrayRetryDue(1, 0));
        CHECK(ar::TrayRetryDue(9, 1) && !ar::TrayRetryDue(10, 1) && !ar::TrayRetryDue(10, 9) && ar::TrayRetryDue(10, 10));
        CHECK(!ar::TrayRetryDue(34, 119) && ar::TrayRetryDue(34, 120));
        int tries = 1, ticks = 0, made = 0;  // refused at the start, then for ten minutes
        for (int tick = 0; tick < 1200; ++tick) {
            if (!ar::TrayRetryDue(tries, ++ticks)) continue;
            ticks = 0;
            ++tries;
            ++made;
        }
        CHECK(made == 40);  // (never before: 0)
    }

    // RTR-8: a state file is written whole and checked (device.txt was not: a
    // failed write went unnoticed and nothing was said).
    {
        const std::wstring file = (dir / L"device.txt").wstring();
        std::string text;
        CHECK(ar::WriteStateFile(file, "kind=asio\nname=Focusrite USB ASIO\ncapture=1\n"));
        CHECK(ar::ReadTextFile(file, text, 1) == ar::TextFile::Read && text == "kind=asio\nname=Focusrite USB ASIO\ncapture=1\n");
        CHECK(ar::WriteStateFile(file, "kind=wasapi\n"));
        CHECK(ar::ReadTextFile(file, text, 1) == ar::TextFile::Read && text == "kind=wasapi\n");
        CHECK(!fs::exists(fs::path(file + L".new"), ec));
        // Held by a program that lets nobody replace it: not written, and it says so.
        HANDLE held = CreateFileW(file.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING, 0, nullptr);
        CHECK(held != INVALID_HANDLE_VALUE);
        SetLastError(ERROR_SUCCESS);
        CHECK(!ar::WriteStateFile(file, "kind=asio\nname=Other\n"));
        CHECK(GetLastError() != ERROR_SUCCESS);
        if (held != INVALID_HANDLE_VALUE) CloseHandle(held);
        CHECK(ar::ReadTextFile(file, text, 1) == ar::TextFile::Read && text == "kind=wasapi\n");  // the old one, as it was
        CHECK(!fs::exists(fs::path(file + L".new"), ec));                                       // and nothing left beside it
        CHECK(!ar::WriteStateFile((dir / L"no folder" / L"device.txt").wstring(), "kind=wasapi\n"));
    }

    // UPD-2: a stale answer (the server no longer has the setup it named, or
    // another file came) gets one fresh look and one more try, never a loop.
    // Every press of Update used the same dead answer again before.
    {
        CHECK(ar::upd::SetupGone("the download server answered 404") && ar::upd::SetupGone("the download server answered 410"));
        CHECK(!ar::upd::SetupGone("the download server answered 403") && !ar::upd::SetupGone("the download server answered 503") &&
              !ar::upd::SetupGone("no answer in time"));
        CHECK(ar::upd::LookAgainOnce(0, false, "the download server answered 404"));
        CHECK(!ar::upd::LookAgainOnce(1, false, "the download server answered 404"));  // once only
        CHECK(ar::upd::LookAgainOnce(0, true, "") && !ar::upd::LookAgainOnce(1, true, ""));  // its fingerprint or size
        CHECK(ar::upd::LookAgainOnce(0, false, "the file is bigger than it should be"));
        // The network's faults are not a stale answer (those are tried again as they are: RetryDownload).
        CHECK(!ar::upd::LookAgainOnce(0, false, "no answer in time") &&
              !ar::upd::LookAgainOnce(0, false, "the download server answered 503"));
        CHECK(!ar::upd::LookAgainOnce(0, false, "the router is stopping") &&
              !ar::upd::LookAgainOnce(0, false, "could not write the download (disk full?)") &&
              !ar::upd::LookAgainOnce(0, false, "the download was sent on to an address that is not trusted (evil.example)"));
        CHECK(!ar::upd::RetryDownload("the download server answered 404"));  // (the same address again would not help)
    }

    // UPD-13: a size no setup can have never becomes a whole number (1e30 and
    // infinity turned into one are not defined in C++). On this processor the
    // old code happened to refuse them too: these hold what must stay so.
    {
        const std::string sha(64, 'a');
        auto answer = [&](const std::string& size) {
            return "{\"versions\":[\"9.0.0\"],\"download\":{\"version\":\"9.0.0\",\"url\":\"https://"
                   "harmony-plus.samzpaul.workers.dev/files/hovercraft-audio/HovercraftAudio-Setup-9.0.0.exe\",\"sha256\":\"" +
                   sha + "\",\"size\":" + size + "}}";
        };
        ar::upd::Answer a;
        CHECK(ar::upd::ParseAnswer(answer("12302336"), false, a) && a.hasDownload && a.download.size == 12302336);
        CHECK(ar::upd::ParseAnswer(answer("1.2302336e7"), false, a) && a.hasDownload && a.download.size == 12302336);
        CHECK(ar::upd::ParseAnswer(answer("67108864"), false, a) && a.hasDownload);  // the most a setup can be
        for (const char* bad : {"1e30", "1e400", "-1e30", "9223372036854775808", "1e19", "67108865", "0", "-1", "0.5"})
            CHECK(ar::upd::ParseAnswer(answer(bad), false, a) && !a.hasDownload);
    }

    fs::remove_all(dir, ec);
}
