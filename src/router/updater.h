// Hovercraft Audio - the Update button, in the router (it runs all the time, with
// the icon by the clock): looks once a week whether a newer version is out;
// on Update it downloads the new setup, checks its fingerprint and size, and
// starts it, which installs it keeping every setting.
// Copyright (C) 2026 Samz Paul. Licensed under the GNU GPL version 3.
#pragma once

#include <functional>
#include <string>

namespace ar::updater {

struct Config {
    std::wstring stateDir;       // update.txt and the downloads go here
    std::string server;          // the Update server; "" = never sends anything
    std::string version;         // this build's version
    bool startOn = true;         // before the user has chosen
    bool allowLocalHttp = false; // tests only: a server on this computer, plain http
    std::function<void(int level, const std::string& text)> log;  // 0 info, 1 warning, 2 problem
};

struct View {
    bool available = false;  // this build has an Update server
    bool on = false, checking = false, failed = false;
    std::string version, latest;
    int behind = 0;          // versions out that are newer than this one
    bool seen = false;       // the newest has been seen in the window's Update panel
    bool noticed = false;    // ...or said by the tray
    bool canInstall = false; // its setup is known
    long long size = 0;      // its setup's size
    long long last = 0;      // when a look last got an answer (ms since 1970)
    std::string job;         // "", "downloading", "checking", "starting", "started", "error"
    int percent = 0;
    int fails = 0;           // updates that did not go through since the router started
    std::string error;
};

void Start(const Config& c);
void Stop();
View Get();
// The pipe's "update ..." command: "" (how it stands), check, on, off, seen,
// noticed, install.
std::string Command(const std::string& arg);
std::string StatusLine(const View& v);
// Whether this router runs as administrator (then an update asks Windows nothing).
bool RunsElevated();

}  // namespace ar::updater
