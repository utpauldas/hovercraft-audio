// Hovercraft Audio - unit tests for the setup fixes of the 1.0.0 bug round (2026-12-13),
// read into unit_tests.cpp's main(). Each part names the bug it guards against.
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
}
