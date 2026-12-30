// Hovercraft Audio - unit tests for the setup fixes of the 1.0.0 bug round (2026-12-13)
// and of the audit of 1.2.0 (2026-12-23, at the end), read into unit_tests.cpp's
// main(). Each part names the bug it guards against.
// Copyright (C) 2026 Samz Paul. Licensed under the GNU GPL version 3.
{
    namespace fs = std::filesystem;
    std::error_code ec;

    // C1: update.txt is written by any program the user runs; a router run as
    // administrator installed whatever download it named (a GitHub release of
    // anyone's). Now update.txt keeps only the version and size, and only a setup
    // a look of this run got from the server, on the Update server's own files,
    // can be installed.
    {
        using namespace ar::upd;
        const std::string sha(64, 'd');
        const State planted = ParseState("on=1\nid=00000000-0000-4000-8000-000000000000\nversions=0.1.0 9.0.0\n"
                                         "dl_version=9.0.0\n"
                                         "dl_url=https://github.com/evil/x/releases/download/v9/HovercraftAudio-Setup-9.0.0.exe\n"
                                         "dl_sha256=" + sha + "\ndl_size=1000\n",
                                         true);
        CHECK(planted.dlVersion == "9.0.0" && planted.dlSize == 1000);  // shown in the panel...
        const std::string written = StateText(planted);
        CHECK(written.find("dl_url") == std::string::npos && written.find("dl_sha256") == std::string::npos &&
              written.find("github") == std::string::npos);                // ...but never where or what it is
        CHECK(written.find("dl_version=9.0.0\ndl_size=1000\n") != std::string::npos);
        // Nothing read from update.txt makes a download that can be installed.
        CHECK(!UsableDownload(Download{}, "0.1.0", false));
        CHECK(!UsableDownload(Download{planted.dlVersion, "https://github.com/evil/x/releases/download/v9/a.exe", sha, planted.dlSize},
                              "0.1.0", false));
        const Download fresh{"9.0.0", "https://harmony-plus.samzpaul.workers.dev/files/hovercraft-audio/HovercraftAudio-Setup-9.0.0.exe",
                             sha, 1000};
        CHECK(UsableDownload(fresh, "0.1.0", false));
        CHECK(!UsableDownload(fresh, "9.0.0", false) && !UsableDownload(fresh, "9.1.0", false));  // not newer
        Download local = fresh;
        local.url = "http://127.0.0.1:5123/redirect/setup.exe";  // the suite's server, tests only
        CHECK(UsableDownload(local, "0.1.0", true) && !UsableDownload(local, "0.1.0", false));
        // Values that are no version or no size are not kept.
        CHECK(ParseState("dl_version=x\n", true).dlVersion.empty());
        CHECK(ParseState("dl_size=99999999999\n", true).dlSize == 0 && ParseState("dl_size=-5\n", true).dlSize == 0);
        // The setup's own exit codes, said by the router.
        CHECK(SetupFailedText(4, false).find("another Hovercraft Audio setup") != std::string::npos);
        CHECK(SetupFailedText(5, true).find("1803") != std::string::npos);
        // (1.2.1: an older setup refuses to go over a newer install, and says so.)
        CHECK(SetupFailedText(6, false).find("a newer version is installed already") != std::string::npos);
        CHECK(SetupFailedText(6, false).find("press Update") == std::string::npos);
    }

    // C5: a setup run from any folder named HovercraftAudioSetup-* deleted that
    // folder (rmdir /s /q). Only a private copy made in TEMP itself, in a folder
    // holding nothing but the setup and result.txt, counts.
    {
        const std::wstring tmp = L"C:\\Users\\me\\AppData\\Local\\Temp\\", setup = L"hovercraft_audio_setup.exe";
        const std::wstring copy = tmp + L"HovercraftAudioSetup-123-456\\" + setup;
        CHECK(ar::IsPrivateSetupCopy(copy, tmp, setup, {setup}));
        CHECK(ar::IsPrivateSetupCopy(copy, tmp, setup, {setup, L"result.txt"}));
        CHECK(ar::IsPrivateSetupCopy(L"c:/users/ME/appdata/local/temp/hovercraftaudiosetup-1-2/HOVERCRAFT_AUDIO_SETUP.EXE",
                                     L"C:\\Users\\me\\AppData\\Local\\Temp", setup, {L"HOVERCRAFT_AUDIO_SETUP.EXE"}));
        CHECK(!ar::IsPrivateSetupCopy(L"C:\\Users\\me\\Downloads\\HovercraftAudioSetup-1-2\\" + setup, tmp, setup, {setup}));
        CHECK(!ar::IsPrivateSetupCopy(tmp + L"x\\HovercraftAudioSetup-1-2\\" + setup, tmp, setup, {setup}));  // one deeper
        CHECK(!ar::IsPrivateSetupCopy(copy, tmp, setup, {setup, L"photos.jpg"}));                           // something else in it
        CHECK(!ar::IsPrivateSetupCopy(copy, tmp, setup, {setup, L"\\sub"}));                                // a folder in it
        CHECK(!ar::IsPrivateSetupCopy(copy, tmp, setup, {L"result.txt"}));                                  // not this setup
        CHECK(!ar::IsPrivateSetupCopy(tmp + L"HovercraftAudioSetup-1-2\\other.exe", tmp, setup, {L"other.exe"}));
        CHECK(!ar::IsPrivateSetupCopy(tmp + L"Something-1-2\\" + setup, tmp, setup, {setup}));
        CHECK(!ar::IsPrivateSetupCopy(tmp + L"HovercraftAudioSetup-\\" + setup, tmp, setup, {setup}));       // the prefix alone
        CHECK(!ar::IsPrivateSetupCopy(copy, L"", setup, {setup}));
        CHECK(!ar::IsPrivateSetupCopy(L"C:\\Users\\me\\AppData\\Local\\Temp\\..\\HovercraftAudioSetup-1\\" + setup,
                                      L"C:\\Users\\me\\AppData\\Local", setup, {setup}));
    }

    // C4: the setup ended whatever pid answered on the pipe. Only our own router
    // (installed, or Audio Router's in its old folder) is ever ended.
    {
        const std::vector<std::wstring> ours = {L"C:\\Program Files\\Hovercraft Audio\\hovercraft_audio.exe",
                                                L"C:\\Program Files\\Audio Router\\audio_router.exe"};
        CHECK(ar::SameProgram(L"c:\\program files\\hovercraft audio\\HOVERCRAFT_AUDIO.EXE", ours));
        CHECK(ar::SameProgram(L"C:/Program Files/Audio Router/audio_router.exe", ours));
        CHECK(!ar::SameProgram(L"C:\\Windows\\System32\\svchost.exe", ours));
        CHECK(!ar::SameProgram(L"C:\\Users\\me\\Downloads\\hovercraft_audio.exe", ours));
        CHECK(!ar::SameProgram(L"", ours) && !ar::SameProgram(L"C:\\x.exe", {}));
    }

    // C7: one setup at a time. A mutex another thread holds is not taken (after a
    // short wait); once let go, it is.
    {
        const std::wstring name = L"Local\\HovercraftAudioUnitTest.Setup." + std::to_wstring(GetCurrentProcessId());
        HANDLE taken = nullptr, go = CreateEventW(nullptr, TRUE, FALSE, nullptr), held = CreateEventW(nullptr, TRUE, FALSE, nullptr);
        std::thread other([&] {
            taken = ar::TakeMutex(name.c_str(), 1000);
            SetEvent(held);
            WaitForSingleObject(go, 5000);
            ar::ReleaseTakenMutex(taken);
        });
        WaitForSingleObject(held, 5000);
        CHECK(taken != nullptr);
        const ULONGLONG t0 = GetTickCount64();
        HANDLE second = ar::TakeMutex(name.c_str(), 300);
        const ULONGLONG waited = GetTickCount64() - t0;
        CHECK(second == nullptr && waited >= 250);  // waited a little, then gave up
        SetEvent(go);
        other.join();
        HANDLE third = ar::TakeMutex(name.c_str(), 1000);
        CHECK(third != nullptr);
        ar::ReleaseTakenMutex(third);
        CloseHandle(go);
        CloseHandle(held);
    }

    // C10: a file still in use (a program image, like the setup or the driver in
    // an app) is only renamed, to go at the restart, and the uninstall must say so.
    {
        const fs::path dir = fs::temp_directory_path(ec) / (L"ar-unit-setupfix-" + std::to_wstring(GetCurrentProcessId()));
        fs::create_directories(dir, ec);
        const fs::path free = dir / L"free.txt";
        { std::ofstream(free) << "x"; }
        bool later = true;
        CHECK(ar::DeleteOrLater(free, &later) && !later && !fs::exists(free, ec));
        wchar_t self[MAX_PATH];
        GetModuleFileNameW(nullptr, self, MAX_PATH);
        const fs::path image = dir / L"held.exe";
        fs::copy_file(self, image, ec);
        HANDLE f = CreateFileW(image.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING, 0, nullptr);
        HANDLE map = f != INVALID_HANDLE_VALUE ? CreateFileMappingW(f, nullptr, PAGE_READONLY | SEC_IMAGE, 0, 0, nullptr) : nullptr;
        void* view = map ? MapViewOfFile(map, FILE_MAP_READ, 0, 0, 0) : nullptr;
        if (map) CloseHandle(map);
        if (f != INVALID_HANDLE_VALUE) CloseHandle(f);
        CHECK(view != nullptr);
        later = false;
        CHECK(ar::DeleteOrLater(image, &later) && later && !fs::exists(image, ec));  // renamed aside, said so
        if (view) UnmapViewOfFile(view);
        fs::remove_all(dir, ec);
    }

    // E2: the microphone into the apps' inputs is off on a new install; on only
    // when the device.txt there was said capture=1.
    {
        CHECK(!ar::CaptureFromDeviceText(""));                                   // a new install
        CHECK(!ar::CaptureFromDeviceText("kind=wasapi\nname=\n"));               // said nothing
        CHECK(!ar::CaptureFromDeviceText("kind=wasapi\r\nname=\r\ncapture=0\r\n"));
        CHECK(ar::CaptureFromDeviceText("kind=wasapi\r\nname=\r\ncapture=1\r\n"));
        CHECK(ar::CaptureFromDeviceText("kind=asio\nname=Focusrite USB ASIO\ncapture=1"));
        CHECK(!ar::CaptureFromDeviceText("kind=wasapi\ncapture=10\n"));
    }

    // E9: the setup refuses Windows older than Windows 10 version 1803 (build 17134).
    {
        CHECK(!ar::WindowsSupported(6, 1, 7601));   // Windows 7
        CHECK(!ar::WindowsSupported(6, 3, 9600));   // Windows 8.1
        CHECK(!ar::WindowsSupported(10, 0, 16299)); // Windows 10 1709
        CHECK(!ar::WindowsSupported(10, 0, 17133));
        CHECK(ar::WindowsSupported(10, 0, 17134));  // 1803
        CHECK(ar::WindowsSupported(10, 0, 19045));  // 22H2
        CHECK(ar::WindowsSupported(10, 0, 26100));  // Windows 11 says 10.0 too
    }

    // ---- The audit of 1.2.0 (2026-12-23) ----

    // RTR-9 (= DOC-2): the setup run again over an install wrote device.txt with
    // its own three lines alone, and the sample rate and buffer chosen in the
    // window's Settings (the router keeps them there as rate= and frames=) were
    // gone. Now every line the setup does not ask about stays.
    {
        // A new install: the three lines, as before.
        CHECK(ar::MergeDeviceText("", "asio", "Focusrite USB ASIO", false) == "kind=asio\nname=Focusrite USB ASIO\ncapture=0\n");
        CHECK(ar::MergeDeviceText("", "wasapi", "", true) == "kind=wasapi\nname=\ncapture=1\n");
        // Over the router's own file, the same device: the rate and buffer stay.
        const std::string routers = "kind=asio\nname=Focusrite USB ASIO\ncapture=1\nrate=44100\nframes=128\n";
        const std::string kept = ar::MergeDeviceText(routers, "asio", "Focusrite USB ASIO", false);
        CHECK(kept == "kind=asio\nname=Focusrite USB ASIO\ncapture=0\nrate=44100\nframes=128\n");
        const ar::DeviceChoice c = ar::ParseDeviceFile(kept);  // as the router and the driver read it
        CHECK(c.found && c.kind == "asio" && c.name == "Focusrite USB ASIO" && c.capture == 0 && c.rate == 44100 && c.frames == 128);
        // Windows' line ends and a byte-order mark (Notepad): the same.
        CHECK(ar::MergeDeviceText("\xEF\xBB\xBFkind=wasapi\r\nname=\r\ncapture=0\r\nrate=48000\r\nframes=256\r\n", "wasapi", "", true) ==
              "kind=wasapi\nname=\ncapture=1\nrate=48000\nframes=256\n");
        // Anything else in the file stays too; the setup's own three lines are there once.
        CHECK(ar::MergeDeviceText("rate=96000\nlater=thing\nkind=wasapi\n\nname=\ncapture=1\ncapture=0\nno equals sign\n", "wasapi", "",
                                  false) == "kind=wasapi\nname=\ncapture=0\nrate=96000\nlater=thing\nno equals sign\n");
        // Windows sound keeps the name of the ASIO driver used before (the router writes it): still the same device.
        CHECK(ar::MergeDeviceText("kind=wasapi\nname=Focusrite USB ASIO\ncapture=0\nrate=0\nframes=480\n", "wasapi", "", false) ==
              "kind=wasapi\nname=\ncapture=0\nrate=0\nframes=480\n");
        // Another device chosen in the setup: that device's own buffer, as when
        // it is changed in the window; the rate stays, as there.
        const std::string other = ar::MergeDeviceText(routers, "wasapi", "", true);
        CHECK(other == "kind=wasapi\nname=\ncapture=1\nrate=44100\n");
        CHECK(ar::ParseDeviceFile(other).rate == 44100 && ar::ParseDeviceFile(other).frames == 0);
        CHECK(ar::MergeDeviceText(routers, "asio", "ASIO4ALL v2", true) == "kind=asio\nname=ASIO4ALL v2\ncapture=1\nrate=44100\n");
        // 1.2.2: "the device for Hovercraft Audio alone" (exclusive=1) belongs to
        // the buffer: it stays with the same device, and goes with the buffer when
        // another device is chosen in the setup.
        const std::string alone = "kind=wasapi\nname=\ncapture=1\nrate=0\nframes=128\nexclusive=1\n";
        CHECK(ar::MergeDeviceText(alone, "wasapi", "", true) == alone);
        CHECK(ar::MergeDeviceText(alone, "asio", "Focusrite USB ASIO", true) == "kind=asio\nname=Focusrite USB ASIO\ncapture=1\nrate=0\n");
    }

    // GAP-2: the setup never looked at the version installed: an older setup run
    // over a newer install put the old programs back and called it "Update".
    {
        using ar::OverInstall;
        CHECK(ar::OverInstalled(false, "", "1.2.1") == OverInstall::New);
        CHECK(ar::OverInstalled(true, "1.2.0", "1.2.1") == OverInstall::Update);
        CHECK(ar::OverInstalled(true, "0.2.8", "1.2.1") == OverInstall::Update);  // (Audio Router)
        CHECK(ar::OverInstalled(true, "1.2.1", "1.2.1") == OverInstall::Again);   // not an update either
        CHECK(ar::OverInstalled(true, "1.3.0", "1.2.1") == OverInstall::Older);
        CHECK(ar::OverInstalled(true, "1.10.0", "1.9.0") == OverInstall::Older);  // by the numbers, not the letters
        CHECK(ar::OverInstalled(true, "1.2.10", "1.2.9") == OverInstall::Older);
        // A version that is not known (an install that wrote none): as before.
        CHECK(ar::OverInstalled(true, "", "1.2.1") == OverInstall::Update);
        CHECK(ar::OverInstalled(true, "1.2", "1.2.1") == OverInstall::Update);
        CHECK(ar::upd::ValidVersion(AR_VERSION_TEXT));  // this build's own version is one it can compare
        // The older one goes back only when chosen in the window: /S and /update never do it.
        CHECK(ar::RefusesOlder(OverInstall::Older, true, false));   // /S
        CHECK(ar::RefusesOlder(OverInstall::Older, false, true));   // /update (the router's Update button)
        CHECK(ar::RefusesOlder(OverInstall::Older, true, true));    // /S /update
        CHECK(!ar::RefusesOlder(OverInstall::Older, false, false)); // the window asks
        for (const OverInstall o : {OverInstall::New, OverInstall::Update, OverInstall::Again})
            CHECK(!ar::RefusesOlder(o, true, true) && !ar::RefusesOlder(o, true, false) && !ar::RefusesOlder(o, false, true));
        CHECK(ar::kExitNewerInstalled == 6);  // an exit code of its own (0-5 are taken; the README names it)
    }

    // SET-3: a file an app holds is renamed aside before the new one is written.
    // When the new one could not be written either, the old one stayed renamed
    // aside (marked to be deleted at the restart): no driver under its name any
    // more. Now it goes back. (On the code up to 1.2.0: driver.dll is left
    // empty, what was written of the new one, and the old one stays beside it as
    // driver.dll.old<n>.)
    {
        const fs::path dir = fs::temp_directory_path(ec) / (L"ar-unit-setupfix-replace-" + std::to_wstring(GetCurrentProcessId()));
        fs::create_directories(dir, ec);
        auto text = [](const fs::path& p) {
            std::ifstream f(p, std::ios::binary);
            return std::string((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
        };
        auto files = [&] {
            int n = 0;
            for (const auto& e : fs::directory_iterator(dir, ec)) n += e.exists(ec) ? 1 : 0;
            return n;
        };
        // "The new file cannot be written": memory Windows may not read, so the
        // file is opened and the write into it fails.
        void* unreadable = VirtualAlloc(nullptr, 65536, MEM_RESERVE, PAGE_NOACCESS);
        CHECK(unreadable != nullptr);
        const fs::path driver = dir / L"driver.dll";
        std::string e;
        CHECK(ar::WriteReplacing(driver, "old driver", 10, e) && text(driver) == "old driver");
        // Held as an app holds the driver: not to be written over, but it can be renamed.
        HANDLE held = CreateFileW(driver.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING, 0, nullptr);
        CHECK(held != INVALID_HANDLE_VALUE);
        if (unreadable && held != INVALID_HANDLE_VALUE) {
            e.clear();
            CHECK(!ar::WriteReplacing(driver, unreadable, 65536, e));
            CHECK(text(driver) == "old driver");  // back under its own name, whole
            CHECK(files() == 1);                  // and nothing left beside it
            // SET-8: the reason is said, with Windows' own error number.
            CHECK(e.rfind("could not write ", 0) == 0 && e.find("driver.dll: Windows error ") != std::string::npos &&
                  e.find("Windows error 0") == std::string::npos);
        }
        if (held != INVALID_HANDLE_VALUE) CloseHandle(held);
        if (unreadable) {
            // A file that was not there before is not left cut off under its name.
            CHECK(!ar::WriteReplacing(dir / L"new.dll", unreadable, 65536, e) && !fs::exists(dir / L"new.dll", ec) && files() == 1);
            VirtualFree(unreadable, 0, MEM_RELEASE);
        }
        // A folder that is not there: "the path was not found" (3).
        CHECK(!ar::WriteReplacing(dir / L"none" / L"a.bin", "x", 1, e) && e.find(": Windows error 3") != std::string::npos);
        // Nothing of this is in the way of a later install.
        CHECK(ar::WriteReplacing(driver, "new driver!", 11, e) && text(driver) == "new driver!" && files() == 1);
        fs::remove_all(dir, ec);
    }

    // UPD-8: the setup deleted itself (and its folder, if left empty) after
    // every run from ANY folder called "updates". Only the router's own
    // updates folders count, by the whole path.
    {
        const std::wstring local = L"C:\\Users\\me\\AppData\\Local\\Hovercraft Audio\\updates",
                           program = L"C:\\Program Files\\Hovercraft Audio\\updates";
        const std::vector<std::wstring> own = {local, program};
        CHECK(ar::IsDownloadedSetup(local + L"\\HovercraftAudio-Setup-1.2.1.exe", own));
        CHECK(ar::IsDownloadedSetup(program + L"\\HovercraftAudio-Setup-1.2.1.exe", own));
        CHECK(ar::IsDownloadedSetup(L"c:/users/ME/appdata/local/hovercraft audio/UPDATES/hovercraftaudio-setup-1.2.1.EXE", own));
        CHECK(ar::IsDownloadedSetup(program + L"\\HovercraftAudio-Setup-1.2.1.exe", {program + L"\\"}));
        // Someone's own folder called Updates: the setup kept there stays.
        CHECK(!ar::IsDownloadedSetup(L"D:\\Software\\Updates\\HovercraftAudio-Setup-1.2.0.exe", own));
        CHECK(!ar::IsDownloadedSetup(L"C:\\Users\\me\\Desktop\\updates\\HovercraftAudio-Setup-1.2.0.exe", own));
        CHECK(!ar::IsDownloadedSetup(L"C:\\Users\\me\\AppData\\Local\\Other App\\updates\\HovercraftAudio-Setup-1.2.0.exe", own));
        CHECK(!ar::IsDownloadedSetup(local + L"\\more\\HovercraftAudio-Setup-1.2.1.exe", own));           // one deeper
        CHECK(!ar::IsDownloadedSetup(local + L"\\..\\updates\\HovercraftAudio-Setup-1.2.1.exe", own));    // not as written
        CHECK(!ar::IsDownloadedSetup(local + L"\\HovercraftAudio-Setup-1.2.1.exe.part", own));
        CHECK(!ar::IsDownloadedSetup(local + L"\\notes.exe", own));
        CHECK(!ar::IsDownloadedSetup(local + L"\\HovercraftAudio-Setup-1.2.1.exe", {}));
        CHECK(!ar::IsDownloadedSetup(L"\\HovercraftAudio-Setup-1.2.1.exe", {L""}));
    }

    // SET-8: the setup's log had no date, time, user or switches: three runs in
    // a row ("install Hovercraft Audio 1.2.0: ok") could not be told apart.
    {
        SYSTEMTIME t{};
        t.wYear = 2026;
        t.wMonth = 12;
        t.wDay = 3;
        t.wHour = 7;
        t.wMinute = 5;
        t.wSecond = 9;
        CHECK(ar::SetupLogLine(t, "install Hovercraft Audio 1.2.1: ok") == "2026-12-03 07:05:09  install Hovercraft Audio 1.2.1: ok\n");
        const std::vector<std::string> first =
            ar::SetupLogStart("Hovercraft Audio", "1.2.1", {L"/S", L"/device=Focusrite USB ASIO", L"/autostart"}, "me", false);
        CHECK(first.size() == 2);
        CHECK(first[0] == "---- Hovercraft Audio setup 1.2.1 started; switches: /S \"/device=Focusrite USB ASIO\" /autostart");
        CHECK(first[1] == "user: me; runs as administrator: no");
        const std::vector<std::string> plain = ar::SetupLogStart("Hovercraft Audio", "1.2.1", {}, "", true);
        CHECK(plain.size() == 2 && plain[0].find("switches: none") != std::string::npos &&
              plain[1] == "user: ?; runs as administrator: yes");
    }
}
