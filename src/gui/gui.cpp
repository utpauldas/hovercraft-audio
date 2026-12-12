// Hovercraft Audio - the window: a cable patchbay in the manner of QjackCtl's Graph.
// Copyright (C) 2026 Samz Paul. Licensed under the GNU GPL version 3.
// Drawn with Dear ImGui (MIT, (c) Omar Cornut). It talks to the router only
// through its control pipe, the same text commands as hovercraft_audio_ctl.
//
// Every app on the driver is a box: its inputs on the left, its outputs on the
// right, one port per channel. The device's inputs and outputs are a box each,
// and so is an app's own sound from Windows brought in by App sound (Chrome,
// Spotify...: two outputs, "sound:<program>" in routes). A cable goes from an
// output to an input. Connect by dragging from one port to
// another, or by choosing ports (Ctrl adds more) and pressing Connect. A cable
// pressed turns blue; its level is set at the bottom. Boxes are dragged by
// their title and stay where they were put.
//
// The window is how Hovercraft Audio starts (its icon on the desktop and in the
// Start menu opens it): when no router answers, it starts one (hovercraft_audio.exe
// --tray, its icon by the clock). While none runs (before that, or after Quit
// by the clock), apps on the driver play straight to the device chosen in
// device.txt; the window then says so and lists who plays there now
// (protocol.h's DirectTable). The sample rate and buffer are chosen in the
// Settings tab (owner, 2026-12-13).
#include <windows.h>
#include <d3d11.h>
#include <shellapi.h>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <map>
#include <set>
#include <sstream>
#include <string>
#include <tuple>
#include <vector>

#include "gui_logic.h"
#include "imgui.h"
#include "imgui_impl_dx11.h"
#include "imgui_impl_win32.h"
#include "pipe.h"
#include "routes.h"
#include "state.h"
#include "version.h"

extern IMGUI_IMPL_API LRESULT ImGui_ImplWin32_WndProcHandler(HWND, UINT, WPARAM, LPARAM);

namespace {

using ar::gui::Cable;
using ar::gui::PortPair;
using ar::gui::PortRef;
using ar::gui::Utf8;
using ar::gui::Wide;

// ---------------------------------------------------------------------------
// Talking to the router

std::string Call(const std::string& req) {
    std::string reply;
    return ar::PipeCall(req, reply, 600) ? reply : std::string();
}

bool RouterProcessThere();  // (below)

// The window asks for "status" every frame or two. With no router pipe at all
// that call waited 300 ms, and the window ran at 3 frames a second while the
// router was off or starting (review, 2026-12-12): a quick call answers at once.
std::string QuickCall(const std::string& req) {
    std::string reply;
    return ar::PipeCall(req, reply, 600, true) ? reply : std::string();
}

// (In gui_logic.h: the sound lines are read with them there, and tested.)
using ar::gui::Field;
using ar::gui::Num;
using ar::gui::Refusal;

std::wstring ExeDir();  // (with the settings file, below)

struct AppInfo {
    int slot = 0;
    std::string name, state;
    long long late = 0;
    unsigned inMask = 0, outMask = 0;  // the channels the app has turned on
};

struct DeviceChoice {
    std::string kind, name;  // wasapi "Windows sound", or asio and the driver's name
};

// The router's "update" line: the Update button's state.
struct UpdateInfo {
    bool available = false, on = false, checking = false, failed = false, seen = false, canInstall = false;
    std::string version, latest, job, error;
    int behind = 0, percent = 0;
    long long size = 0, last = 0;
    bool Busy() const { return job == "downloading" || job == "checking" || job == "starting" || job == "started"; }
};

struct RouterState {
    bool up = false;
    unsigned long routerPid = 0;
    UpdateInfo update;
    std::string stateDir, device, kind;
    std::string running, asio, error;  // what plays now; the chosen ASIO driver; why it could not open
    int fmin = 0, fmax = 0;            // buffer sizes the device allows (0: any)
    std::vector<DeviceChoice> devices;
    ULONGLONG devicesRead = 0;
    int rate = 0, frames = 0, devIn = 0, devOut = 0;
    bool streaming = false;
    float cpu = 0.0f;             // the router's share of the computer's CPU, %
    int load = 0;                 // the slowest cycle of the last second, % of a period
    long long glitches = 0;       // since the router started
    long long glitchesRecent = 0; // in about the last 10 s
    std::vector<std::pair<ULONGLONG, long long>> glitchHistory;
    std::vector<AppInfo> apps;
    std::vector<ar::gui::SoundBoxInfo> sounds;  // apps' own sound from Windows, as boxes ("sound slot=" lines)
    std::vector<ar::Route> routes;
    std::vector<float> peakDevIn, peakDevOut;
    std::map<int, std::vector<float>> peakAppIn, peakAppOut;
    std::map<int, std::vector<float>> peakSound;  // by the sound box's number
    ar::gui::ChosenSettings chosen;  // the Settings tab's values, as the router has them
    int autostart = -1;           // Start with Windows: 1 on, 0 off, -1 not known (the checkbox is hidden)
    ULONGLONG autostartRead = 0;
    // While no router runs: the device apps on the driver play straight to
    // (device.txt), and the apps playing there now.
    std::string directDevice;
    std::vector<std::string> direct;
    ULONGLONG directRead = 0;
};

// While no router runs, every app on the driver plays straight to the device
// chosen in device.txt (in the same state folder the driver reads, next to the
// window's own program). Who does is in protocol.h's DirectTable.
void ReadDirect(RouterState& s) {
    const ULONGLONG now = GetTickCount64();
    if (s.directRead && now - s.directRead < 1000) return;  // (once a second is enough)
    s.directRead = now;
    ar::DeviceChoice c;
    if (ar::ReadDeviceFile(ar::StateDirFor(ExeDir()), c, 1))
        s.directDevice = c.kind == "asio" ? c.name : c.kind == "null" ? std::string("Test clock") : std::string("Windows sound");
    s.direct.clear();
    HANDLE h = OpenFileMappingW(FILE_MAP_READ, FALSE, ar::kDirectName);
    if (!h) return;  // no app has opened the driver since the computer started
    const auto* table = static_cast<const ar::DirectTable*>(MapViewOfFile(h, FILE_MAP_READ, 0, 0, sizeof(ar::DirectTable)));
    if (table) {
        for (const ar::DirectHolder& d : table->holders) {
            const DWORD pid = d.pid.load();
            if (!pid || d.holding.load() != 1) continue;
            // An app that ended without letting go is not playing.
            if (HANDLE p = OpenProcess(SYNCHRONIZE, FALSE, pid)) {
                const bool ended = WaitForSingleObject(p, 0) == WAIT_OBJECT_0;
                CloseHandle(p);
                if (ended) continue;
            } else if (GetLastError() == ERROR_INVALID_PARAMETER) {
                continue;  // no such process
            }
            std::string name = Utf8(std::wstring(d.app, wcsnlen(d.app, ar::kAppNameLen)));
            if (name.empty()) name = "an app (process " + std::to_string(pid) + ")";
            // An interface that takes one program at a time: the next plays on Windows sound.
            if (c.kind == "asio" && !d.asio.load()) name += " (on Windows sound)";
            s.direct.push_back(name);
        }
        UnmapViewOfFile(table);
    }
    CloseHandle(h);
}

std::vector<float> Floats(std::istringstream& in) {
    std::vector<float> v;
    float f;
    while (in >> f) v.push_back(f);
    return v;
}

void Refresh(RouterState& s) {
    const std::string st = QuickCall("status");
    s.up = !st.empty();
    s.apps.clear();
    s.sounds.clear();
    if (!s.up) {
        // Nothing plays through it now: no meter stays lit from its last
        // reading (review, 2026-12-12).
        s.peakDevIn.clear();
        s.peakDevOut.clear();
        s.peakAppIn.clear();
        s.peakAppOut.clear();
        s.peakSound.clear();
        ReadDirect(s);
        return;
    }
    ar::gui::SoundBoxInfo sound;
    std::istringstream lines(st);
    std::string line;
    s.chosen = ar::gui::ChosenSettings();
    while (std::getline(lines, line)) {
        if (ar::gui::SettingsLine(line, s.chosen)) continue;
        if (line.rfind("router ", 0) == 0) {
            s.stateDir = Field(line, "state");
            s.routerPid = static_cast<unsigned long>(Num(line, "pid"));
        } else if (line.rfind("device ", 0) == 0) {
            s.device = Field(line, "name");
            s.kind = Field(line, "kind");
            s.running = Field(line, "running");
            s.asio = Field(line, "asio");
            s.error = Field(line, "error");
            s.fmin = static_cast<int>(Num(line, "fmin"));
            s.fmax = static_cast<int>(Num(line, "fmax"));
            s.rate = static_cast<int>(Num(line, "rate"));
            s.frames = static_cast<int>(Num(line, "frames"));
            s.devIn = static_cast<int>(Num(line, "in"));
            s.devOut = static_cast<int>(Num(line, "out"));
            s.streaming = Num(line, "streaming") == 1;
            s.glitches = Num(line, "glitches");
            s.cpu = static_cast<float>(std::atof(Field(line, "cpu").c_str()));
            s.load = static_cast<int>(Num(line, "load"));
            // Keep 10 s of readings: the count since start alone looks alarming
            // long after a click that has passed (device changes count too).
            const ULONGLONG nowMs = GetTickCount64();
            s.glitchHistory.emplace_back(nowMs, s.glitches);
            while (s.glitchHistory.size() > 1 && nowMs - s.glitchHistory.front().first > 10000)
                s.glitchHistory.erase(s.glitchHistory.begin());
            s.glitchesRecent = s.glitches - s.glitchHistory.front().second;
            if (s.glitchesRecent < 0) s.glitchesRecent = 0;  // the router started again
        } else if (line.rfind("app ", 0) == 0) {
            AppInfo a;
            a.slot = static_cast<int>(Num(line, "slot"));
            a.name = Field(line, "name");
            a.state = Field(line, "state");
            a.late = Num(line, "late");
            a.inMask = static_cast<unsigned>(std::strtoul(Field(line, "inmask").c_str(), nullptr, 10));
            a.outMask = static_cast<unsigned>(std::strtoul(Field(line, "outmask").c_str(), nullptr, 10));
            s.apps.push_back(a);
        } else if (ar::gui::SoundLine(line, sound)) {
            s.sounds.push_back(sound);
        }
    }
    // The device list changes only when a driver is installed: read it now and then.
    if (s.devices.empty() || GetTickCount64() - s.devicesRead > 5000) {
        s.devicesRead = GetTickCount64();
        std::istringstream dl(Call("devices"));
        std::vector<DeviceChoice> list;
        while (std::getline(dl, line))
            if (line.rfind("device ", 0) == 0) list.push_back({Field(line, "kind"), Field(line, "name")});
        if (!list.empty()) s.devices = list;
    }
    std::istringstream pl(Call("peaks"));
    s.peakAppIn.clear();
    s.peakAppOut.clear();
    s.peakSound.clear();
    while (std::getline(pl, line)) {
        std::istringstream in(line);
        std::string a, b, c;
        in >> a >> b;
        int k = -1;
        std::vector<float> two;
        if (a == "dev") {
            (b == "in" ? s.peakDevIn : s.peakDevOut) = Floats(in);
        } else if (a == "app") {
            in >> c;
            (c == "in" ? s.peakAppIn : s.peakAppOut)[std::atoi(b.c_str())] = Floats(in);
        } else if (ar::gui::SoundPeaksLine(line, k, two)) {
            s.peakSound[k] = two;
        }
    }
    // (No answer: the routes it has stay, review 2026-12-12.)
    ar::gui::RoutesFromReply(Call("routes"), s.routes);

    const std::string ul = Call("update");
    UpdateInfo& u = s.update;
    u = UpdateInfo();
    if (ul.rfind("update ", 0) == 0) {
        u.available = Num(ul, "available") == 1;
        u.on = Num(ul, "on") == 1;
        u.checking = Num(ul, "checking") == 1;
        u.failed = Num(ul, "failed") == 1;
        u.seen = Num(ul, "seen") == 1;
        u.canInstall = Num(ul, "install") == 1;
        u.version = Field(ul, "version");
        u.latest = Field(ul, "latest");
        u.behind = static_cast<int>(Num(ul, "behind"));
        u.percent = static_cast<int>(Num(ul, "percent"));
        u.size = std::atoll(Field(ul, "size").c_str());
        u.last = std::atoll(Field(ul, "last").c_str());
        u.job = Field(ul, "job");
        if (u.job == "none") u.job.clear();
        u.error = Field(ul, "error");
    }

    // Start with Windows, now and then (the menu by the clock changes it too).
    if (GetTickCount64() - s.autostartRead > 2000) {
        s.autostartRead = GetTickCount64();
        const std::string a = Call("autostart");
        s.autostart = a.rfind("autostart on", 0) == 0 ? 1 : a.rfind("autostart off", 0) == 0 ? 0 : -1;
    }
}

// ---------------------------------------------------------------------------
// Themes: Harmony+'s five, Slate · Pink first.

struct Theme {
    const char* name;
    unsigned bg, accent, onAccent, lit, big, text, label, hint, well, block, muted;
};

const Theme kThemes[] = {
    {"Slate \xC2\xB7 Pink", 0x232323, 0xf8b6d3, 0x2e1a26, 0x48e4f6, 0xbad8e4, 0xe8eef2, 0xc4ccd4, 0xa4a8b4, 0x16161c, 0x2c2c34, 0x4a4a56},
    {"Grey \xC2\xB7 Amber", 0x232323, 0xffb400, 0x2a1f00, 0xffd04a, 0xffb400, 0xe6e6e6, 0xbcbcbc, 0xa6a6a6, 0x161616, 0x2e2e2e, 0x4c4c4c},
    {"Black \xC2\xB7 Amber", 0x0a0a0a, 0xffb400, 0x2a1f00, 0xffd04a, 0xffb400, 0xe6e6e6, 0xbcbcbc, 0x9a9a9a, 0x161616, 0x1e1e1e, 0x3a3a3a},
    {"Grey \xC2\xB7 White", 0x232323, 0xf2f2f2, 0x1a1a1a, 0x48e4f6, 0xf2f2f2, 0xe6e6e6, 0xbcbcbc, 0xa6a6a6, 0x161616, 0x2e2e2e, 0x4c4c4c},
    {"Black \xC2\xB7 White", 0x0a0a0a, 0xf2f2f2, 0x1a1a1a, 0x48e4f6, 0xf2f2f2, 0xe6e6e6, 0xbcbcbc, 0x9a9a9a, 0x161616, 0x1e1e1e, 0x3a3a3a},
};
int g_theme = 0;
const Theme& T() { return kThemes[g_theme]; }

ImVec4 Col(unsigned rgb, float a = 1.0f) {
    return ImVec4(((rgb >> 16) & 0xff) / 255.0f, ((rgb >> 8) & 0xff) / 255.0f, (rgb & 0xff) / 255.0f, a);
}
ImU32 U32(unsigned rgb, float a = 1.0f) { return ImGui::GetColorU32(Col(rgb, a)); }

// Problems in red, warnings in amber (the Log, its tab, the device warning).
const unsigned kRed = 0xff5c5c, kAmber = 0xffb400;

// --layout-check <file>: the window drawn a few times, hidden, from a made-up
// state (the chosen ASIO interface cannot start), and where things landed
// written to <file> for tests/run-tests.ps1.
struct LayoutSeen {
    bool on = false;
    float winR = 0, rowY = 0, rowB = 0, rateR = 0, warnY = -1;  // rateR: the right end of the row's "Hz, frames" text
    std::string warn;
} g_seen;

void ApplyTheme() {
    const Theme& t = T();
    ImGuiStyle& s = ImGui::GetStyle();
    ImVec4* c = s.Colors;
    c[ImGuiCol_WindowBg] = Col(t.bg);
    c[ImGuiCol_ChildBg] = Col(t.bg);
    c[ImGuiCol_PopupBg] = Col(t.block);
    c[ImGuiCol_Border] = Col(t.muted);
    c[ImGuiCol_Text] = Col(t.text);
    c[ImGuiCol_TextDisabled] = Col(t.hint);
    c[ImGuiCol_FrameBg] = Col(t.well);
    c[ImGuiCol_FrameBgHovered] = Col(t.block);
    c[ImGuiCol_FrameBgActive] = Col(t.block);
    c[ImGuiCol_Button] = Col(t.bg);
    c[ImGuiCol_ButtonHovered] = Col(t.block);
    c[ImGuiCol_ButtonActive] = Col(t.accent, 0.35f);
    c[ImGuiCol_Header] = Col(t.accent, 0.25f);
    c[ImGuiCol_HeaderHovered] = Col(t.accent, 0.35f);
    c[ImGuiCol_HeaderActive] = Col(t.accent, 0.45f);
    c[ImGuiCol_SliderGrab] = Col(t.lit);
    c[ImGuiCol_SliderGrabActive] = Col(t.accent);
    c[ImGuiCol_Separator] = Col(t.muted);
    s.WindowRounding = 0.0f;
    s.ChildRounding = 7.0f;
    s.FrameRounding = 5.0f;
    s.PopupRounding = 5.0f;
    s.GrabRounding = 5.0f;
    s.FrameBorderSize = 1.0f;
    s.ChildBorderSize = 1.0f;
}

// A Harmony+ pill: outlined when off, filled with the accent when on.
bool Pill(const char* label, bool on, const char* tip, bool enabled = true) {
    const Theme& t = T();
    ImGui::BeginDisabled(!enabled);
    ImGui::PushStyleColor(ImGuiCol_Button, on ? Col(t.accent) : Col(t.bg));
    ImGui::PushStyleColor(ImGuiCol_ButtonHovered, on ? Col(t.accent, 0.85f) : Col(t.block));
    ImGui::PushStyleColor(ImGuiCol_Text, on ? Col(t.onAccent) : Col(t.text));
    ImGui::PushStyleColor(ImGuiCol_Border, on ? Col(t.accent) : Col(t.muted));
    const bool pressed = ImGui::Button(label);
    ImGui::PopStyleColor(4);
    ImGui::EndDisabled();
    if (tip) ImGui::SetItemTooltip("%s", tip);
    return pressed;
}

// The next item (w wide) on this line if it still fits, else on the next. In
// a narrow window the device row and the toolbar ran off the right edge, and
// Buffer, Rate and Device settings could not be reached (review, 2026-12-12).
void SameLineIfRoom(float w, float spacing = -1.0f) {
    ImGui::SameLine(0.0f, spacing);
    if (ImGui::GetContentRegionAvail().x < w) ImGui::NewLine();
}

void SameLineIfFits(const char* label, float spacing = -1.0f) {
    const ImGuiStyle& st = ImGui::GetStyle();
    SameLineIfRoom(ImGui::CalcTextSize(label).x + st.FramePadding.x * 2.0f + st.ItemSpacing.x, spacing);
}

float TextW(const char* s) { return ImGui::CalcTextSize(s).x; }

// ---------------------------------------------------------------------------
// The graph: boxes, ports and cables.

// A box: the device's inputs ("dev:in": it sends), its outputs ("dev:out": it
// receives), an app ("app:<name>", "app:<name>#2" for a second copy: sends
// from its outputs, receives into its inputs) or an app's own sound from
// Windows ("sound:<program>": sends from two outputs). What the logic needs is
// in gui_logic.h's Node; here its title and where it stands.
struct Box : ar::gui::Node {
    std::string title;
    std::string state;  // a sound box: the router's word for it ("plays", "the app is not running", ...)
    ImVec2 pos;         // world units
};

// Sizes in world units (times zoom times the screen's scale on screen).
constexpr float kBoxW = 150.0f, kHeadH = 24.0f, kRowH = 17.0f, kPillW = 56.0f, kPillH = 14.0f;

using ar::gui::Chans;
using ar::gui::RowOf;

float BoxHeight(const Box& b) {
    const size_t rows = std::max<size_t>(1, std::max(b.inCh.size(), b.outCh.size()));
    return kHeadH + rows * kRowH + 6.0f;
}

std::vector<int> FromMask(unsigned mask) {
    std::vector<int> v;
    for (int c = 0; c < 32; ++c)
        if (mask & (1u << c)) v.push_back(c);
    return v;
}

std::vector<int> FirstN(int n) {
    std::vector<int> v;
    for (int c = 0; c < n; ++c) v.push_back(c);
    return v;
}

std::string PortName(const Box& b, bool send, int ch) {
    if (b.devIn) return "capture " + std::to_string(ch + 1);
    if (b.devOut) return "playback " + std::to_string(ch + 1);
    if (b.sound) return ch == 0 ? "L" : ch == 1 ? "R" : "out" + std::to_string(ch + 1);  // (out/1 and out/2 in routes)
    return (send ? "out" : "in") + std::to_string(ch + 1);
}

struct Graph {
    std::vector<Box> boxes;
    std::vector<Cable> cables;
    const Box* Find(const std::string& key) const { return ar::gui::FindBox(boxes, key); }
};

using ar::RoutesText;

// ---------------------------------------------------------------------------
// Settings file: theme, where every box is, the view.

std::wstring ExeDir() {
    wchar_t path[MAX_PATH];
    GetModuleFileNameW(nullptr, path, MAX_PATH);
    std::wstring p = path;
    return p.substr(0, p.find_last_of(L"\\/"));
}

std::map<std::string, ImVec2> g_saved;  // box key -> position
// What Windows calls the programs whose sound is a box ("chrome" -> "Google
// Chrome"), as "sounds" said last: the hint names the app as the Volume mixer
// lists it, also after the app has gone quiet or the window was closed.
std::map<std::string, std::string> g_soundTitles;
// The Log tab as last looked at: that router run (its pid) and its newest line
// then. Kept in the ini, so an opening shows as new only what came since.
unsigned long g_logSeenPid = 0;
unsigned long long g_logSeenSeq = 0;
ImVec2 g_pan(20.0f, 10.0f);
float g_zoom = 1.0f;

// The window's own settings (box places, view). The release lives in Program
// Files, which a user cannot write: there they go to %LOCALAPPDATA%\Hovercraft Audio.
std::filesystem::path IniPath() {
#if defined(AR_RELEASE) && AR_RELEASE
    wchar_t buf[MAX_PATH];
    const DWORD n = GetEnvironmentVariableW(L"LOCALAPPDATA", buf, MAX_PATH);
    if (n && n < MAX_PATH) {
        std::error_code ec;
        const std::filesystem::path dir = std::filesystem::path(buf) / AR_STATE_FOLDER;
        std::filesystem::create_directories(dir, ec);
        return dir / L"hovercraft_audio_gui.ini";
    }
#endif
    return std::filesystem::path(ExeDir()) / L"hovercraft_audio_gui.ini";
}

void SaveIni() {
    std::ofstream f{IniPath()};
    f << "theme\t" << g_theme << "\n";
    f << "view\t" << g_pan.x << "\t" << g_pan.y << "\t" << g_zoom << "\n";
    for (const auto& [k, p] : g_saved) f << "box\t" << k << "\t" << p.x << "\t" << p.y << "\n";
    if (g_logSeenPid) f << "logseen\t" << g_logSeenPid << "\t" << g_logSeenSeq << "\n";
    for (const auto& [exe, title] : g_soundTitles) f << "soundtitle\t" << exe << "\t" << title << "\n";
}

void LoadIni() {
    std::ifstream f{IniPath()};
    std::string line;
    while (std::getline(f, line)) {
        std::vector<std::string> v;
        std::istringstream in(line);
        std::string part;
        while (std::getline(in, part, '\t')) v.push_back(part);

        if (v.size() == 4 && v[0] == "view") {
            g_pan = ImVec2(std::strtof(v[1].c_str(), nullptr), std::strtof(v[2].c_str(), nullptr));
            g_zoom = std::clamp(std::strtof(v[3].c_str(), nullptr), ar::gui::kZoomMin, ar::gui::kZoomMax);
        }
        if (v.size() == 4 && v[0] == "box")
            g_saved[v[1]] = ImVec2(std::strtof(v[2].c_str(), nullptr), std::strtof(v[3].c_str(), nullptr));
        if (v.size() == 3 && v[0] == "logseen") {
            g_logSeenPid = std::strtoul(v[1].c_str(), nullptr, 10);
            g_logSeenSeq = std::strtoull(v[2].c_str(), nullptr, 10);
        }
        if (v.size() == 3 && v[0] == "soundtitle" && !v[1].empty() && !v[2].empty()) g_soundTitles[v[1]] = v[2];
    }
}

// Keeps the titles "sounds" gave (one line each in the ini: no tab or line
// break inside).
void RememberSoundTitles(const std::vector<ar::gui::SoundApp>& apps) {
    bool changed = false;
    for (const ar::gui::SoundApp& a : apps) {
        std::string title = a.title;
        for (char& c : title)
            if (c == '\t' || c == '\r' || c == '\n') c = ' ';
        if (a.app.empty() || title.empty() || g_soundTitles[a.app] == title) continue;
        g_soundTitles[a.app] = title;
        changed = true;
    }
    if (changed) SaveIni();
}

// The app as the user knows it ("Google Chrome"), for a sound box's program.
std::string SoundName(const std::string& program) {
    const auto it = g_soundTitles.find(program);
    return ar::gui::SoundDisplayName(program, it == g_soundTitles.end() ? std::string() : it->second);
}

// ---------------------------------------------------------------------------
// Presets: built in, and the user's own files in <state>\presets.

struct Preset {
    const char* name;
    const char* tip;
    const char* text;
};

const Preset kPresets[] = {
    {"Default", "Every app's first pair to the speakers, the computer's input to every app.",
     "*/out/1-2 -> dev/out/1-2\ndev/in/1-2 -> */in/1-2\n"},
    {"VirtualDJ \xE2\x86\x92 Live", "VirtualDJ's 16 outputs into Live's inputs 3-18; Live plays to the speakers.",
     "Ableton Live*/out/1-2 -> dev/out/1-2\ndev/in/1-2 -> */in/1-2\nvirtualdj/out/1-16 -> Ableton Live*/in/3-18\n"},
    {"VirtualDJ \xE2\x86\x94 Live", "VirtualDJ into Live (inputs 3-18), Live's outputs 3-4 back into VirtualDJ's inputs 1-2.",
     "Ableton Live*/out/1-2 -> dev/out/1-2\ndev/in/1-2 -> Ableton Live*/in/1-2\nvirtualdj/out/1-16 -> Ableton Live*/in/3-18\n"
     "Ableton Live*/out/3-4 -> virtualdj/in/1-2\n"},
};

// <state>\presets; before the router has said where its state is, the state
// folder next to this program (review, 2026-12-12).
std::filesystem::path PresetDir(const RouterState& s) { return ar::gui::PresetDir(s.stateDir, ar::StateDirFor(ExeDir())); }

// ---------------------------------------------------------------------------
// The window's state

enum class Drag { None, Pan, Box, Cable, Lasso, Band };

struct Ui {
    RouterState s;
    Graph g;
    ar::gui::MessageLine message;  // (numbered: shown in a chosen thing's row when said after the choice)
    std::string problem;  // what the router refused last: shown in the chosen cable's row too
    unsigned long messageSeen = 0;  // the message's number when the choice was last made or changed
    std::string pickSig;            // ...that choice, to see it change
    bool popupAtStart = false;      // a menu or question was open as the frame began (Escape was its own)
    char presetName[64] = "";
    std::string askReplace, askDelete;  // a preset to ask about before it is replaced or deleted
    bool openAsk = false;
    ImFont* bold = nullptr;
    float dpi = 1.0f;
    ImVec2 canvasSize;  // the cables' area as last drawn (Center fits the boxes into it)
    bool wasUp = false;

    std::set<PortRef> picked;           // chosen ports
    std::vector<std::string> pickedBoxes;  // chosen boxes, in the order chosen
    int cable = -1;                     // chosen cable (index into g.cables)
    PortRef cableFrom, cableTo;         // ...remembered by its ports across refreshes
    bool haveCable = false;

    Drag drag = Drag::None;
    bool rightDown = false;   // a right-press: a menu (no move) or a line that chooses cables (moved)
    std::vector<PortPair> multi;                     // cables chosen by a right-drag line
    std::vector<ImVec2> lasso;                       // that line, on screen
    bool multiDrag = false;   // a drag from one of several chosen ports: they all connect
    int menuCable = -1;       // the cable the right-click menu is about
    PortRef menuPort;         // ...or the port
    bool menuOnPort = false;
    std::string menuBox;      // ...or a sound box (its key), pressed off its ports
    std::vector<ar::gui::SoundApp> soundApps;  // what "sounds" listed when App sound was pressed
    std::string dragBox;
    PortRef dragPort;
    ImVec2 dragStart;
    bool moved = false;

    std::vector<std::string> undo, redo;  // routes as text
    float level = 0.0f;
    bool levelEditing = false;  // the level slider held as last drawn (worked out each frame: BottomBar)

    // The Log tab: the router's lines, problems marked.
    struct LogEntry {
        int level;  // 0 info, 1 warning, 2 problem
        std::string text;
    };
    std::vector<LogEntry> log;
    unsigned long long logSeq = 0;
    unsigned long logPid = 0;  // the router those numbers are from
    int newProblems = 0;   // warnings and problems since the Log tab was last looked at
    int newErrors = 0;     // ...of them problems (the tab is red then, amber for warnings only)
    bool logOpen = false;
    // The Settings tab's values being changed (not saved yet); while nothing
    // is changed they follow the router's.
    struct Draft {
        bool editing = false;
        int rate = 0, frames = 0;
        bool capture = false, autostart = false;
    } draft;
    bool problemsOnly = false;

    // Starting the router (as the window opens, or by "Start Hovercraft Audio"):
    // waited for until this tick; 0: not starting.
    ULONGLONG startUntil = 0;
    ULONGLONG lastLaunch = 0;  // when hovercraft_audio.exe was last started from here
    ULONGLONG stopUntil = 0;   // the On/Off switch was put to Off: until the router is gone (at most 10 s)
    bool askOff = false;       // ask before turning it off while apps play through it
};

// Rebuilds the boxes from the router's state; positions from the saved ones,
// else a column of their own (the apps: a grid, six to a row).
void BuildGraph(Ui& ui) {
    std::vector<Box> boxes;
    auto place = [&](Box& b, int column) {
        auto it = g_saved.find(b.key);
        b.pos = it != g_saved.end() ? it->second : ImVec2(column * 230.0f, 10.0f);
    };
    int col = 0;
    if (ui.s.devIn > 0) {
        Box b;
        b.key = "dev:in";
        b.title = "Device in";
        b.devIn = true;
        b.outCh = FirstN(ui.s.devIn);
        place(b, col++);
        boxes.push_back(b);
    }
    std::vector<std::string> names;
    for (const AppInfo& a : ui.s.apps) names.push_back(a.name);
    const std::vector<ar::gui::AppKey> keys = ar::gui::AppKeys(names);
    std::vector<Box> apps;
    std::vector<float> heights;
    for (size_t i = 0; i < ui.s.apps.size(); ++i) {
        const AppInfo& a = ui.s.apps[i];
        Box b;
        b.key = keys[i].key;  // a second copy of one program: a box of its own (review, 2026-12-12)
        b.title = keys[i].copy > 1 ? a.name + " (" + std::to_string(keys[i].copy) + ")" : a.name;
        b.app = a.name;
        b.slot = a.slot;
        b.inCh = FromMask(a.inMask);
        b.outCh = FromMask(a.outMask);
        apps.push_back(b);
        heights.push_back(BoxHeight(b));
    }
    // Never moved by hand: in rows of 6, not all in one row (1.0.0 bug round, 2026-12-13).
    constexpr int kGridColumns = 6;
    const std::vector<ar::gui::GridSpot> grid = ar::gui::AppGrid(heights, col, kGridColumns, 230.0f, 10.0f, 24.0f);
    for (size_t i = 0; i < apps.size(); ++i) {
        Box& b = apps[i];
        auto it = g_saved.find(b.key);
        b.pos = it != g_saved.end() ? it->second : ImVec2(grid[i].x, grid[i].y);
        boxes.push_back(b);
    }
    col += ar::gui::GridColumnsUsed(apps.size(), kGridColumns);
    // Apps' own sound from Windows: sources, so first under the first column's
    // box (the device's inputs), one under the other. A column of their own
    // would have moved every app box and the device's outputs not yet put
    // anywhere by hand each time one was added. (No device inputs: under the
    // apps of the first column, every row of them.)
    float soundY = boxes.empty() ? 10.0f : 10.0f + BoxHeight(boxes.front()) + 24.0f;
    if (ui.s.devIn <= 0)
        for (size_t i = 0; i < apps.size(); i += kGridColumns) soundY = std::max(soundY, grid[i].y + heights[i] + 24.0f);
    for (const ar::gui::SoundBoxInfo& si : ui.s.sounds) {
        Box b;
        b.key = ar::gui::SoundKey(si.name);
        b.title = "Sound: " + si.name;  // the program's name: the one that stays (Windows' title only while it plays)
        b.app = si.name;
        b.sound = true;
        b.slot = si.slot;
        b.state = si.state;
        b.outCh = {0, 1};
        auto it = g_saved.find(b.key);
        b.pos = it != g_saved.end() ? it->second : ImVec2(0.0f, soundY);
        soundY += BoxHeight(b) + 16.0f;
        boxes.push_back(b);
    }
    if (!ui.s.sounds.empty() && col == 0) col = 1;  // (no device inputs and no apps: not on top of them)
    if (ui.s.devOut > 0) {
        Box b;
        b.key = "dev:out";
        b.title = "Device out";
        b.devOut = true;
        b.inCh = FirstN(ui.s.devOut);
        place(b, col++);
        boxes.push_back(b);
    }
    ui.g.boxes = boxes;
    ui.g.cables = ar::gui::Resolve(ui.s.routes, ui.g.boxes);
    ar::gui::PrunePicks(ui.g.boxes, ui.picked, ui.pickedBoxes);
    // Keep chosen cables chosen while they exist.
    ui.multi.erase(std::remove_if(ui.multi.begin(), ui.multi.end(),
                                  [&](const auto& m) {
                                      for (const Cable& c : ui.g.cables)
                                          if (c.from == m.first && c.to == m.second) return false;
                                      return true;
                                  }),
                   ui.multi.end());
    // Keep the chosen cable chosen if it still exists.
    ui.cable = -1;
    if (ui.haveCable) {
        for (size_t i = 0; i < ui.g.cables.size(); ++i)
            if (ui.g.cables[i].from == ui.cableFrom && ui.g.cables[i].to == ui.cableTo) ui.cable = static_cast<int>(i);
        if (ui.cable < 0) ui.haveCable = false;
    }
}

// New lines of the router's log: "<seq> <level> <text>" each.
void ReadLog(Ui& ui) {
    // Another router (off and on, an update, a crash) numbers its lines from 1
    // again: read them from the start (review, 2026-12-12).
    if (ar::gui::NewRouterRun(ui.logPid, ui.s.routerPid)) ui.logSeq = 0;
    if (ui.s.routerPid) ui.logPid = ui.s.routerPid;
    const std::string reply = Call("log " + std::to_string(ui.logSeq));
    if (ar::gui::LogNumbersBelow(reply, ui.logSeq)) {
        ui.logSeq = 0;  // (asked again on the next read)
        return;
    }
    std::istringstream in(reply);
    std::string line;
    while (std::getline(in, line)) {
        if (line.empty() || !std::isdigit(static_cast<unsigned char>(line[0]))) continue;
        const size_t a = line.find(' '), b = a == std::string::npos ? a : line.find(' ', a + 1);
        if (b == std::string::npos) continue;
        const unsigned long long seq = std::strtoull(line.c_str(), nullptr, 10);
        if (seq <= ui.logSeq) continue;
        ui.logSeq = seq;
        const int level = std::atoi(line.c_str() + a + 1);
        ui.log.push_back({level, line.substr(b + 1)});
        if (ar::gui::LogLineIsNew(level, ui.logOpen, ui.logPid, seq, g_logSeenPid, g_logSeenSeq)) {
            ++ui.newProblems;
            if (level >= 2) ++ui.newErrors;
        }
    }
    if (ui.log.size() > 2000) ui.log.erase(ui.log.begin(), ui.log.begin() + static_cast<ptrdiff_t>(ui.log.size() - 2000));
}

// ---------------------------------------------------------------------------
// Starting the router: the window is what starts it (owner, 2026-12-10).

// 0 when it started, else Windows' error (1.0.0 bug round, 2026-12-13: a
// failure always said "missing"; an antivirus, or access denied, are others).
DWORD StartRouter() {
    const std::wstring exe = ExeDir() + L"\\" AR_ROUTER_EXE;
    std::wstring cmd = L"\"" + exe + L"\" --tray";
    STARTUPINFOW si{sizeof si};
    PROCESS_INFORMATION pi{};
    if (!CreateProcessW(exe.c_str(), cmd.data(), nullptr, nullptr, FALSE, CREATE_NO_WINDOW | DETACHED_PROCESS, nullptr,
                        ExeDir().c_str(), &si, &pi)) {
        const DWORD err = GetLastError();
        return err ? err : ERROR_GEN_FAILURE;
    }
    CloseHandle(pi.hThread);
    CloseHandle(pi.hProcess);
    return 0;
}

// Windows' words for an error, in the user's language.
std::string WindowsErrorText(DWORD err) {
    wchar_t* buf = nullptr;
    const DWORD n = FormatMessageW(FORMAT_MESSAGE_ALLOCATE_BUFFER | FORMAT_MESSAGE_FROM_SYSTEM | FORMAT_MESSAGE_IGNORE_INSERTS, nullptr,
                                   err, 0, reinterpret_cast<wchar_t*>(&buf), 0, nullptr);
    std::string text = n && buf ? Utf8(std::wstring(buf, n)) : std::string();
    if (buf) LocalFree(buf);
    return text;
}

// Whether a router process is there, answering yet or not (its single-instance
// mutex: held from its first moment until it has ended).
bool RouterProcessThere() {
    HANDLE m = OpenMutexW(SYNCHRONIZE, FALSE, ar::kRouterMutexName);
    if (m) {
        CloseHandle(m);
        return true;
    }
    return GetLastError() == ERROR_ACCESS_DENIED;  // (one running as administrator: there all the same)
}

// While a router is asked for and none answers: starts one when no router
// process is there, at most every 3 s. Never two at once: one that is still
// starting (or still quitting) holds its mutex, and is waited for.
void KeepStarting(Ui& ui) {
    if (!ui.startUntil) return;
    if (ui.s.up) {
        ui.startUntil = 0;
        return;
    }
    const ULONGLONG now = GetTickCount64();
    if (now >= ui.startUntil) {
        ui.startUntil = 0;
        ui.message = "Hovercraft Audio did not start. Press Start Hovercraft Audio to try again; router.log in its folder "
                     "(Log tab, Open the log file) says why.";
        return;
    }
    if ((!ui.lastLaunch || now - ui.lastLaunch >= 3000) && !RouterProcessThere()) {
        ui.lastLaunch = now;
        if (const DWORD err = StartRouter()) {
            ui.startUntil = 0;
            ui.message = ar::gui::StartFailedMessage(err, WindowsErrorText(err));  // (1.0.0 bug round, 2026-12-13)
        }
    }
}

// Asks for a router: started at once when none is there, then waited for (up
// to 20 s: it first waits for the apps playing straight to the device to let go).
void AskForRouter(Ui& ui) {
    ui.startUntil = GetTickCount64() + 20000;
    ui.lastLaunch = 0;
    KeepStarting(ui);
}

// Turns Hovercraft Audio off from the window: the apps on it are asked (by their
// driver) to restart and play straight to the device; cables stop until it is
// on again.
void TurnOff(Ui& ui) {
    ui.startUntil = 0;
    const std::string reply = Call("quit");
    if (reply.rfind("ok", 0) == 0) {
        ui.stopUntil = GetTickCount64() + 10000;
        ui.message = "Hovercraft Audio is turning off: apps on it go on straight to the device.";
    } else {
        ui.message = ar::gui::TurnOffProblem(reply);  // (1.0.0 bug round, 2026-12-13)
    }
}

void ClearPicks(Ui& ui);  // (below)

void Refresh(Ui& ui) {
    Refresh(ui.s);
    // Off: nothing chosen stays chosen (cables cannot change until it is on).
    if (ui.wasUp && !ui.s.up) ClearPicks(ui);
    ui.wasUp = ui.s.up;
    BuildGraph(ui);
    if (ui.s.up) ReadLog(ui);
    KeepStarting(ui);
    if (ui.stopUntil && (!ui.s.up || GetTickCount64() >= ui.stopUntil)) ui.stopUntil = 0;
}

// The On/Off switch beside the cables, at the top right under Update (owner,
// 2026-12-11; first along the left, full height): the top
// half is On, the bottom half Off, and the half that holds is lit (On in the
// "running" colour, Off in the accent). Each half is its own button, drawn
// exactly where it is pressed (CLAUDE.md, rule 4). While it starts or stops,
// the half it goes to pulses.
void PowerSwitch(Ui& ui, float height) {
    const Theme& t = T();
    const float w = 46.0f * ui.dpi;
    const float gap = 4.0f * ui.dpi;
    const float topH = std::floor((height - gap) * 0.5f), botH = height - gap - topH;
    const bool on = ui.s.up && !ui.stopUntil;
    const bool starting = !ui.s.up && ui.startUntil != 0;
    const bool stopping = ui.s.up && ui.stopUntil != 0;
    bool appsOn = false;
    for (const AppInfo& a : ui.s.apps) appsOn = appsOn || !a.name.empty();

    // No item spacing inside: the two halves and the gap fill exactly the height
    // given (with spacing the cables area grew a scrollbar).
    ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, ImVec2(ImGui::GetStyle().ItemSpacing.x, 0.0f));
    ImGui::BeginGroup();
    const ImVec2 a0 = ImGui::GetCursorScreenPos();
    ImGui::InvisibleButton("##switchOn", ImVec2(w, topH));
    const bool hoverOn = ImGui::IsItemHovered();
    if (ImGui::IsItemClicked() && !ui.s.up && !starting) {
        ui.message = "Hovercraft Audio is turning on: apps playing straight to the device come through it.";
        AskForRouter(ui);
    }
    ImGui::SetItemTooltip(ui.s.up ? "Hovercraft Audio is on: cables between apps run."
                                  : "Turn Hovercraft Audio on: apps playing straight to the device\n"
                                    "restart and come through it (1-3 s without sound).");
    ImGui::Dummy(ImVec2(w, gap));
    const ImVec2 b0 = ImGui::GetCursorScreenPos();
    ImGui::InvisibleButton("##switchOff", ImVec2(w, botH));
    const bool hoverOff = ImGui::IsItemHovered();
    if (ImGui::IsItemClicked() && ui.s.up && !stopping) {
        if (appsOn) ui.askOff = true;
        else TurnOff(ui);
    }
    ImGui::SetItemTooltip(ui.s.up ? "Turn Hovercraft Audio off: apps on it play straight to the device\n"
                                    "(cables between apps stop until it is on again)."
                                  : "Hovercraft Audio is off: apps on it play straight to the device.");
    ImGui::EndGroup();
    ImGui::PopStyleVar();

    // Drawn where it is pressed: two rounded halves, the one that holds lit.
    ImDrawList* dl = ImGui::GetWindowDrawList();
    const float r = 7.0f * ui.dpi;
    const float pulse = 0.45f + 0.35f * std::sin(static_cast<float>(ImGui::GetTime()) * 6.0f);
    auto half = [&](ImVec2 p, float h, bool lit, bool pulsing, bool hover, unsigned litCol, const char* label,
                    ImDrawFlags corners) {
        const ImVec2 q(p.x + w, p.y + h);
        unsigned fill = t.well;
        float alpha = 1.0f;
        if (lit) fill = litCol;
        else if (pulsing) fill = litCol, alpha = pulse;
        else if (hover) fill = t.block;
        dl->AddRectFilled(p, q, U32(fill, alpha), r, corners);
        dl->AddRect(p, q, U32(lit || pulsing ? litCol : t.muted), r, corners, 1.0f);
        ImGui::PushFont(ui.bold, 15.0f);
        const ImVec2 ts = ImGui::CalcTextSize(label);
        dl->AddText(ImVec2(p.x + (w - ts.x) * 0.5f, p.y + (h - ts.y) * 0.5f), U32(lit ? t.onAccent : t.label), label);
        ImGui::PopFont();
    };
    half(a0, topH, on, starting, hoverOn && !ui.s.up, t.lit, "ON", ImDrawFlags_RoundCornersTop);
    half(b0, botH, !ui.s.up && !starting, stopping, hoverOff && ui.s.up, t.accent, "OFF", ImDrawFlags_RoundCornersBottom);

    // Asked first while apps play through it (a mis-click in a set would cut
    // the cables between them).
    if (ui.askOff) {
        ImGui::OpenPopup("Turn off Hovercraft Audio?");
        ui.askOff = false;
    }
    if (ImGui::BeginPopupModal("Turn off Hovercraft Audio?", nullptr, ImGuiWindowFlags_AlwaysAutoResize)) {
        ImGui::TextUnformatted("Apps on Hovercraft Audio keep playing, straight to the device.\n"
                               "Cables between apps stop until it is on again.");
        ImGui::Spacing();
        if (Pill("Turn off", true, nullptr)) {
            TurnOff(ui);
            ImGui::CloseCurrentPopup();
        }
        ImGui::SameLine();
        if (Pill("Keep it on", false, nullptr) || ImGui::IsKeyPressed(ImGuiKey_Escape)) ImGui::CloseCurrentPopup();
        ImGui::EndPopup();
    }
}

// The Log tab: what the router did, problems in red, warnings in amber, each
// with what to do about it; copy it all to send it to whoever helps.
void LogPanel(Ui& ui) {
    const Theme& t = T();
    int problems = 0, warnings = 0;
    for (const auto& e : ui.log) {
        if (e.level >= 2) ++problems;
        else if (e.level == 1) ++warnings;
    }
    ImGui::Checkbox("Problems only", &ui.problemsOnly);
    ImGui::SameLine(0, 18.0f * ui.dpi);
    if (Pill("Copy all", false, "Copy the whole log, to paste it into a message for whoever helps.")) {
        std::string all;
        for (const auto& e : ui.log) all += e.text + "\n";
        ImGui::SetClipboardText(all.c_str());
        ui.message = "The log is copied.";
    }
    ImGui::SameLine();
    if (Pill("Open the log file", false, "router.log in the router's folder: the last 1 MB or so (the older part is in router.log.old).")) {
        // (While Hovercraft Audio is off: the folder it uses next to this program.)
        const std::wstring dir = ui.s.stateDir.empty() ? ar::StateDirFor(ExeDir()) : Wide(ui.s.stateDir);
        const std::wstring path = dir + L"\\router.log";
        ShellExecuteW(nullptr, L"open", path.c_str(), nullptr, nullptr, SW_SHOWNORMAL);
    }
    ImGui::SameLine(0, 18.0f * ui.dpi);
    if (problems) ImGui::TextColored(Col(kRed), "%d problem%s", problems, problems == 1 ? "" : "s");
    else ImGui::TextColored(Col(t.lit), "no problems");
    ImGui::SameLine();
    ImGui::TextColored(warnings ? Col(kAmber) : Col(t.hint), " %d warning%s", warnings, warnings == 1 ? "" : "s");
    if (!ui.s.up) {
        ImGui::SameLine();
        ImGui::TextColored(Col(kRed), "  Hovercraft Audio is off: the newest lines are in the log file.");
    }
    ImGui::BeginChild("loglines", ImVec2(0, 0), ImGuiChildFlags_Borders);
    for (const auto& e : ui.log) {
        if (ui.problemsOnly && e.level == 0) continue;
        if (e.level >= 2) ImGui::PushStyleColor(ImGuiCol_Text, Col(kRed));
        else if (e.level == 1) ImGui::PushStyleColor(ImGuiCol_Text, Col(kAmber));
        else ImGui::PushStyleColor(ImGuiCol_Text, Col(t.text));
        ImGui::TextWrapped("%s %s", e.level >= 2 ? "\xE2\x97\x8F" : e.level == 1 ? "\xE2\x96\xB2" : " ", e.text.c_str());
        ImGui::PopStyleColor();
    }
    // Follow new lines while at the bottom.
    if (ImGui::GetScrollY() >= ImGui::GetScrollMaxY() - 4.0f) ImGui::SetScrollHereY(1.0f);
    ImGui::EndChild();
}

// While Hovercraft Audio is off the cables cannot change: said instead of
// letting them be dragged and dropped for nothing (review, 2026-12-12).
const char* const kOffNoEdit = "Hovercraft Audio is off: turn it on to change cables.";

// Changes the routes, with an undo step. What the router refuses is said,
// also in the chosen cable's row (a refused level was hidden there).
bool Apply(Ui& ui, const std::vector<ar::Route>& routes, const std::string& ok) {
    if (!ui.s.up) {
        ui.message = ui.problem = kOffNoEdit;
        return false;
    }
    const std::string before = RoutesText(ui.s.routes);
    const std::string reply = Call("routes set\n" + RoutesText(routes));
    if (reply.empty() || reply.rfind("error", 0) == 0) {
        ui.message = ui.problem = reply.empty() ? std::string("The router did not answer.") : "The router refused: " + Refusal(reply);
        return false;
    }
    ui.undo.push_back(before);
    if (ui.undo.size() > 100) ui.undo.erase(ui.undo.begin());
    ui.redo.clear();
    ui.message = ok;
    ui.problem.clear();
    Refresh(ui);
    return true;
}

bool Connected(const Ui& ui, const PortRef& from, const PortRef& to) {
    for (const Cable& c : ui.g.cables)
        if (c.from == from && c.to == to) return true;
    return false;
}

void ConnectPairs(Ui& ui, std::vector<PortPair> pairs) {
    pairs.erase(std::remove_if(pairs.begin(), pairs.end(), [&](const auto& p) { return Connected(ui, p.first, p.second); }),
                pairs.end());
    if (pairs.empty()) {
        ui.message = "Already connected.";
        return;
    }
    std::vector<ar::Route> routes = ui.s.routes;
    for (const ar::Route& r : ar::gui::RoutesFor(ui.g.boxes, pairs, 0.0f)) routes.push_back(r);
    // A program open twice: both copies get it, as Disconnect says (1.0.0 bug round, 2026-12-13).
    const bool shared = ar::gui::PairsShared(ui.g.boxes, pairs);
    if (!Apply(ui, routes, "")) return;
    // What was made, not what was asked (review, 2026-12-12).
    ui.message = ar::gui::ConnectMessage(ar::gui::CountMade(pairs, ui.g.cables), pairs.size(), shared);
}

void DisconnectCables(Ui& ui, const std::vector<Cable>& chosen) {
    if (chosen.empty()) return;
    std::set<std::pair<PortRef, PortRef>> seen;
    for (const Cable& c : chosen) seen.insert({c.from, c.to});
    const ar::gui::Cut cut = ar::gui::WithoutCables(ui.g.boxes, ui.s.routes, ar::gui::SameCables(ui.g.cables, chosen));
    // Apps that open later lose a channel taken out of a '*' route: said (1.0.0 bug round, 2026-12-13).
    const std::string msg = ar::gui::DisconnectMessage(seen.size(), cut);
    ui.haveCable = false;
    Apply(ui, cut.routes, msg);
}

// What Connect would do with the chosen ports or boxes; `refused` says why
// two chosen boxes are not connected channel by channel.
std::vector<PortPair> PlannedConnections(const Ui& ui, std::string* refused = nullptr) {
    std::vector<PortPair> pairs;
    std::vector<PortRef> sends, recvs;
    for (const PortRef& p : ui.picked) (p.send ? sends : recvs).push_back(p);
    if (!sends.empty() && !recvs.empty()) {
        if (sends.size() == 1) {
            for (const PortRef& r : recvs) pairs.push_back({sends[0], r});
        } else if (recvs.size() == 1) {
            for (const PortRef& s : sends) pairs.push_back({s, recvs[0]});
        } else {
            for (size_t i = 0; i < std::min(sends.size(), recvs.size()); ++i) pairs.push_back({sends[i], recvs[i]});
        }
        return pairs;
    }
    // Two boxes: the first one's outputs into the second one's inputs, channel
    // by channel; never on top of cables between them that run another way.
    if (ui.pickedBoxes.size() == 2) {
        const Box* a = ui.g.Find(ui.pickedBoxes[0]);
        const Box* b = ui.g.Find(ui.pickedBoxes[1]);
        if (a && b) {
            const ar::gui::BoxPlan plan = ar::gui::PlanBoxes(*a, *b, ui.g.cables, pairs);
            if (refused && plan == ar::gui::BoxPlan::Already) *refused = "Already connected.";
            if (refused && plan == ar::gui::BoxPlan::OtherWay)
                *refused = "These two boxes are connected another way already: disconnect them first, or connect port by port.";
        }
    }
    return pairs;
}

bool InMulti(const Ui& ui, const Cable& c) {
    for (const auto& m : ui.multi)
        if (m.first == c.from && m.second == c.to) return true;
    return false;
}

std::vector<Cable> PlannedDisconnections(const Ui& ui) {
    std::vector<Cable> out;
    if (!ui.multi.empty()) {
        for (const Cable& c : ui.g.cables)
            if (InMulti(ui, c)) out.push_back(c);
        return out;
    }
    if (ui.cable >= 0) {
        out.push_back(ui.g.cables[ui.cable]);
        return out;
    }
    if (!ui.picked.empty()) {
        // Chosen ports: with outputs and inputs chosen, the cables between them;
        // with one side only, every cable of those ports.
        bool sends = false, recvs = false;
        for (const PortRef& p : ui.picked) (p.send ? sends : recvs) = true;
        for (const Cable& c : ui.g.cables) {
            const bool f = ui.picked.count(c.from) > 0, t = ui.picked.count(c.to) > 0;
            if (sends && recvs ? (f && t) : (f || t)) out.push_back(c);
        }
        return out;
    }
    // Two boxes: every cable between them (it was only 1-1, 2-2...: review, 2026-12-12).
    if (ui.pickedBoxes.size() == 2) return ar::gui::CablesBetween(ui.g.cables, ui.pickedBoxes[0], ui.pickedBoxes[1]);
    return out;
}

// A drag from one of several chosen ports dropped on `drop`: the chosen ports
// of that side, in order, go to `drop` and the ports after it in its box.
std::vector<PortPair> MultiDropPairs(const Ui& ui, bool fromSend, const PortRef& drop) {
    std::vector<PortPair> pairs;
    std::vector<PortRef> chosen;
    for (const PortRef& p : ui.picked)
        if (p.send == fromSend) chosen.push_back(p);
    const Box* b = ui.g.Find(drop.box);
    if (!b) return pairs;
    const std::vector<int>& targets = drop.send ? b->outCh : b->inCh;
    size_t at = 0;
    while (at < targets.size() && targets[at] != drop.ch) ++at;
    for (size_t i = 0; i < chosen.size() && at + i < targets.size(); ++i) {
        const PortRef t{b->key, drop.send, targets[at + i]};
        pairs.push_back(fromSend ? std::make_pair(chosen[i], t) : std::make_pair(t, chosen[i]));
    }
    return pairs;
}

void ClearPicks(Ui& ui) {
    ui.picked.clear();
    ui.pickedBoxes.clear();
    ui.multi.clear();
    ui.cable = -1;
    ui.haveCable = false;
    ui.problem.clear();
    // No slider is drawn now: held, it stopped every read of the router for
    // good (Escape, Delete or Ctrl+Z while dragging it: 1.0.0 bug round, 2026-12-13).
    ui.levelEditing = false;
}

// Undo and Redo: the routes as they were (or as Undo found them).
void Step(Ui& ui, std::vector<std::string>& from, std::vector<std::string>& to, const char* done) {
    if (from.empty()) return;
    if (!ui.s.up) {
        ui.message = kOffNoEdit;
        return;
    }
    const std::string now = RoutesText(ui.s.routes);
    const std::string reply = Call("routes set\n" + from.back());
    if (reply.rfind("ok", 0) != 0) {
        ui.message = reply.empty() ? std::string("The router did not answer.") : "The router refused: " + Refusal(reply);
        return;
    }
    to.push_back(now);
    from.pop_back();
    ui.message = done;
    ClearPicks(ui);
    Refresh(ui);
}

void Undo(Ui& ui) { Step(ui, ui.undo, ui.redo, "Undone."); }
void Redo(Ui& ui) { Step(ui, ui.redo, ui.undo, "Redone."); }

// ---------------------------------------------------------------------------
// Apps' own sound from Windows (the router's "sounds" and "capture")

// Windows' Volume mixer, where an app gets another output: the app still
// plays on its own Windows output, and muting it there silences the copy too
// (measured 2026-12-12), so this is the way to hear it only through
// Hovercraft Audio.
void OpenVolumeMixer(Ui& ui) {
    const HINSTANCE r = ShellExecuteW(nullptr, L"open", L"ms-settings:apps-volume", nullptr, nullptr, SW_SHOWNORMAL);
    if (reinterpret_cast<INT_PTR>(r) <= 32) {
        ClearPicks(ui);  // (the hint row would hide the message)
        ui.message = "Windows' Volume mixer did not open: it is in Settings, System, Sound, Volume mixer.";
    }
}

bool HasSoundBox(const Ui& ui, const std::string& program) {
    for (const ar::gui::SoundBoxInfo& si : ui.s.sounds)
        if (si.name == program) return true;
    return false;
}

void AddSound(Ui& ui, const std::string& program) {
    if (!ui.s.up) {
        ui.message = kOffNoEdit;
        return;
    }
    ClearPicks(ui);  // (a sound box chosen alone shows its hint in the message's place)
    const std::string reply = Call(ar::gui::CaptureCommand(true, program));  // (a name with spaces, unquoted)
    ui.message = ar::gui::CaptureAddMessage(reply, program, SoundName(program));
    if (reply.rfind("ok", 0) == 0) Refresh(ui);  // (its box at once)
}

// Its cables stay in the routes, like those of an app that is not running:
// added again, it is cabled as before.
void RemoveSound(Ui& ui, const std::string& program) {
    if (!ui.s.up) {
        ui.message = kOffNoEdit;
        return;
    }
    ClearPicks(ui);
    const std::string reply = Call(ar::gui::CaptureCommand(false, program));
    ui.message = ar::gui::CaptureDelMessage(reply, program);
    if (reply.rfind("ok", 0) == 0) Refresh(ui);
}

// The sound box the user has chosen alone (pressed, or one or more of its
// ports): the hint and the Volume mixer button show at the bottom then.
const Box* ChosenSound(const Ui& ui) {
    const Box* b = nullptr;
    if (ui.pickedBoxes.size() == 1 && ui.picked.empty()) b = ui.g.Find(ui.pickedBoxes[0]);
    else if (ui.pickedBoxes.empty() && !ui.picked.empty()) {
        for (const PortRef& p : ui.picked)
            if (p.box != ui.picked.begin()->box) return nullptr;
        b = ui.g.Find(ui.picked.begin()->box);
    }
    return b && b->sound ? b : nullptr;
}

// The sound box's own items in its right-click menu (on the box or on one of
// its ports).
void SoundMenuItems(Ui& ui, const Box& b) {
    const Theme& t = T();
    const std::string name = SoundName(b.app);
    if (ImGui::MenuItem("Volume mixer..."))
        OpenVolumeMixer(ui);
    ImGui::SetItemTooltip("Windows' Volume mixer: give %s another output there to hear it only here.\n"
                          "(Muting it there silences it here too.)",
                          name.c_str());
    if (ImGui::MenuItem("Remove this app's sound")) RemoveSound(ui, b.app);
    ImGui::SetItemTooltip("Take this box away. Its cables stay in the routes: added again, it is cabled as before.");
    ImGui::PushTextWrapPos(ImGui::GetCursorPosX() + 340.0f * ui.dpi);
    ImGui::TextColored(Col(t.hint), "%s", ar::gui::SoundHint(name).c_str());
    ImGui::PopTextWrapPos();
}

// ---------------------------------------------------------------------------
// Drawing the graph

struct View {
    ImVec2 origin;  // canvas top-left on screen
    float scale;    // zoom times the screen's scale
    ImVec2 ToScreen(ImVec2 w) const { return ImVec2(origin.x + (w.x + g_pan.x) * scale, origin.y + (w.y + g_pan.y) * scale); }
    ImVec2 ToWorld(ImVec2 s) const { return ImVec2((s.x - origin.x) / scale - g_pan.x, (s.y - origin.y) / scale - g_pan.y); }
};

ImVec2 PortAnchor(const Box& b, bool send, int ch) {
    const float y = b.pos.y + kHeadH + std::max(0, RowOf(b, send, ch)) * kRowH + kPillH * 0.5f;
    return ImVec2(send ? b.pos.x + kBoxW : b.pos.x, y);
}

bool PortRect(const Box& b, bool send, int ch, ImVec2& a, ImVec2& z) {
    const int row = RowOf(b, send, ch);
    if (row < 0) return false;
    const float y = b.pos.y + kHeadH + row * kRowH;
    a = ImVec2(send ? b.pos.x + kBoxW - kPillW - 3.0f : b.pos.x + 3.0f, y);
    z = ImVec2(a.x + kPillW, y + kPillH);
    return true;
}

float PortPeak(const Ui& ui, const Box& b, bool send, int ch) {
    const std::vector<float>* v = nullptr;
    if (b.devIn) v = &ui.s.peakDevIn;
    else if (b.devOut) v = &ui.s.peakDevOut;
    else if (b.sound) {
        auto it = ui.s.peakSound.find(b.slot);
        if (it != ui.s.peakSound.end()) v = &it->second;
    } else {
        const auto& m = send ? ui.s.peakAppOut : ui.s.peakAppIn;
        auto it = m.find(b.slot);
        if (it != m.end()) v = &it->second;
    }
    return v && ch < static_cast<int>(v->size()) ? (*v)[ch] : 0.0f;
}

// The two control points of a cable from an output (p0) to an input (p3), on
// screen. A cable that runs backwards (its input left of its output) loops
// under, so it does not cut through the boxes.
void ControlPoints(ImVec2 p0, ImVec2 p3, float scale, ImVec2& p1, ImVec2& p2) {
    const float dx = p3.x - p0.x;
    if (dx >= 30.0f * scale) {
        const float d = std::max(40.0f * scale, dx * 0.5f);
        p1 = ImVec2(p0.x + d, p0.y);
        p2 = ImVec2(p3.x - d, p3.y);
    } else {
        const float d = 70.0f * scale + std::fabs(dx) * 0.12f;
        const float drop = 90.0f * scale + std::fabs(dx) * 0.25f + std::fabs(p3.y - p0.y) * 0.2f;
        const float low = std::max(p0.y, p3.y) + drop;
        p1 = ImVec2(p0.x + d, low);
        p2 = ImVec2(p3.x - d, low);
    }
}

void BezierPoints(ImVec2 p0, ImVec2 p3, float scale, ImVec2 out[25]) {
    ImVec2 p1, p2;
    ControlPoints(p0, p3, scale, p1, p2);
    for (int i = 0; i <= 24; ++i) {
        const float t = i / 24.0f, u = 1.0f - t;
        out[i] = ImVec2(u * u * u * p0.x + 3 * u * u * t * p1.x + 3 * u * t * t * p2.x + t * t * t * p3.x,
                        u * u * u * p0.y + 3 * u * u * t * p1.y + 3 * u * t * t * p2.y + t * t * t * p3.y);
    }
}

float DistToSegment(ImVec2 p, ImVec2 a, ImVec2 b) {
    const ImVec2 ab(b.x - a.x, b.y - a.y), ap(p.x - a.x, p.y - a.y);
    const float len = ab.x * ab.x + ab.y * ab.y;
    float t = len > 0 ? (ap.x * ab.x + ap.y * ab.y) / len : 0.0f;
    t = std::clamp(t, 0.0f, 1.0f);
    const float dx = a.x + ab.x * t - p.x, dy = a.y + ab.y * t - p.y;
    return std::sqrt(dx * dx + dy * dy);
}

// Whether segment a-b crosses segment c-d.
bool SegmentsCross(ImVec2 a, ImVec2 b, ImVec2 c, ImVec2 d) {
    auto side = [](ImVec2 p, ImVec2 q, ImVec2 r) { return (q.x - p.x) * (r.y - p.y) - (q.y - p.y) * (r.x - p.x); };
    const float d1 = side(c, d, a), d2 = side(c, d, b), d3 = side(a, b, c), d4 = side(a, b, d);
    return ((d1 > 0) != (d2 > 0)) && ((d3 > 0) != (d4 > 0));
}

void DrawCurve(ImDrawList* dl, const View& v, ImVec2 from, ImVec2 to, ImU32 col, float width) {
    const ImVec2 a = v.ToScreen(from), z = v.ToScreen(to);
    ImVec2 p1, p2;
    ControlPoints(a, z, v.scale, p1, p2);
    dl->AddBezierCubic(a, p1, p2, z, col, width);
}

void Canvas(Ui& ui) {
    const Theme& t = T();
    ImGuiIO& io = ImGui::GetIO();
    const ImVec2 size = ImGui::GetContentRegionAvail();
    ImGui::BeginChild("canvas", size, ImGuiChildFlags_Borders, ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoScrollWithMouse);
    // Center fits the boxes into this, measured here: measured before the
    // toolbar, tabs and On/Off switch were placed, it was too tall and too
    // wide (review, 2026-12-12).
    ui.canvasSize = ImGui::GetContentRegionAvail();
    // Off: the boxes and cables are only what comes back when it is on; drawn
    // faint (every colour here goes through U32, which takes this alpha).
    const bool off = !ui.s.up;
    ImGui::PushStyleVar(ImGuiStyleVar_Alpha, off ? 0.4f : 1.0f);
    ImDrawList* dl = ImGui::GetWindowDrawList();
    View v{ImGui::GetCursorScreenPos(), g_zoom * ui.dpi};
    ImGui::InvisibleButton("canvas", ImGui::GetContentRegionAvail(),
                           ImGuiButtonFlags_MouseButtonLeft | ImGuiButtonFlags_MouseButtonRight | ImGuiButtonFlags_MouseButtonMiddle);
    const bool hovered = ImGui::IsItemHovered();
    const ImVec2 mouse = io.MousePos;
    const ImVec2 wm = v.ToWorld(mouse);
    ImFont* font = ImGui::GetFont();
    const float fontPx = 12.5f * v.scale;
    const float hitR = 6.0f * ui.dpi;  // screen pixels (with the screen's scale: review, 2026-12-12)

    // --- What is under the mouse: a port, a box title, a box, a cable.
    PortRef hoverPort;
    bool onPort = false;
    std::string hoverBox;
    bool onTitle = false;
    for (const Box& b : ui.g.boxes) {
        if (wm.x < b.pos.x || wm.x > b.pos.x + kBoxW || wm.y < b.pos.y || wm.y > b.pos.y + BoxHeight(b)) continue;
        hoverBox = b.key;
        onTitle = wm.y < b.pos.y + kHeadH;
        for (int side = 0; side < 2 && !onPort; ++side) {
            const bool send = side == 1;
            for (int c : Chans(b, send)) {
                ImVec2 a, z;
                PortRect(b, send, c, a, z);
                if (wm.x >= a.x && wm.x <= z.x && wm.y >= a.y && wm.y <= z.y) {
                    hoverPort = {b.key, send, c};
                    onPort = true;
                    break;
                }
            }
        }
    }
    // A sound box off its ports: its own tooltip and right-click menu. (Only
    // the key is kept: a change below reads the router again and makes the
    // boxes anew.)
    bool onSoundBox = false;
    if (!onPort && !hoverBox.empty())
        if (const Box* hb = ui.g.Find(hoverBox)) onSoundBox = hb->sound;
    int hoverCable = -1;
    if (!onPort && hoverBox.empty()) {
        float best = hitR;
        for (size_t i = 0; i < ui.g.cables.size(); ++i) {
            const Cable& c = ui.g.cables[i];
            const Box* sb = ui.g.Find(c.from.box);
            const Box* db = ui.g.Find(c.to.box);
            if (!sb || !db) continue;
            ImVec2 pts[25];
            BezierPoints(v.ToScreen(PortAnchor(*sb, true, c.from.ch)), v.ToScreen(PortAnchor(*db, false, c.to.ch)), v.scale, pts);
            for (int k = 0; k < 24; ++k) {
                const float d = DistToSegment(mouse, pts[k], pts[k + 1]);
                if (d < best) {
                    best = d;
                    hoverCable = static_cast<int>(i);
                }
            }
        }
    }

    // --- Mouse
    if (hovered && io.MouseWheel != 0.0f) {
        const ImVec2 before = v.ToWorld(mouse);
        g_zoom = std::clamp(g_zoom * (io.MouseWheel > 0 ? 1.12f : 1.0f / 1.12f), ar::gui::kZoomMin, ar::gui::kZoomMax);
        v.scale = g_zoom * ui.dpi;
        const ImVec2 after = v.ToWorld(mouse);
        g_pan.x += after.x - before.x;
        g_pan.y += after.y - before.y;
    }
    if (hovered && ImGui::IsMouseClicked(ImGuiMouseButton_Middle)) {
        ui.drag = Drag::Pan;
        ui.dragStart = mouse;
        ui.moved = false;
    }
    if (hovered && off && (ImGui::IsMouseClicked(ImGuiMouseButton_Right) ||
                           (ImGui::IsMouseClicked(ImGuiMouseButton_Left) && (onPort || hoverCable >= 0)))) {
        ui.message = kOffNoEdit;  // (boxes still move, the view still pans and zooms)
    } else if (hovered && ImGui::IsMouseClicked(ImGuiMouseButton_Right)) {
        ui.drag = Drag::Lasso;
        ui.dragStart = mouse;
        ui.moved = false;
        ui.rightDown = true;
        ui.lasso = {mouse};
    }
    if (ui.drag == Drag::Lasso && ImGui::IsMouseDown(ImGuiMouseButton_Right)) {
        const ImVec2 last = ui.lasso.back();
        if (std::fabs(mouse.x - last.x) + std::fabs(mouse.y - last.y) > 2.0f) ui.lasso.push_back(mouse);
    }
    const bool spaceHeld = ImGui::IsKeyDown(ImGuiKey_Space) && !io.WantTextInput;
    if (hovered && ImGui::IsMouseClicked(ImGuiMouseButton_Left) && !(off && (onPort || hoverCable >= 0))) {
        const bool ctrl = io.KeyCtrl;
        ui.dragStart = mouse;
        ui.moved = false;
        ui.multiDrag = false;
        if (spaceHeld) {
            ui.drag = Drag::Pan;  // Space + drag moves around, like in many editors
        } else if (onPort) {
            ui.drag = Drag::Cable;
            ui.dragPort = hoverPort;
            ui.cable = -1;
            ui.haveCable = false;
            ui.pickedBoxes.clear();
            int sameSide = 0;
            for (const PortRef& p : ui.picked) sameSide += p.send == hoverPort.send ? 1 : 0;
            if (ctrl) {
                if (ui.picked.count(hoverPort)) ui.picked.erase(hoverPort);
                else ui.picked.insert(hoverPort);
            } else if (ui.picked.count(hoverPort) && sameSide > 1) {
                ui.multiDrag = true;  // keep the choice: dragging connects them all
            } else {
                ui.picked = {hoverPort};
            }
        } else if (!hoverBox.empty()) {
            ui.drag = Drag::Box;
            ui.dragBox = hoverBox;
            ui.cable = -1;
            ui.haveCable = false;
            ui.picked.clear();
            auto it = std::find(ui.pickedBoxes.begin(), ui.pickedBoxes.end(), hoverBox);
            if (!ctrl) ui.pickedBoxes = {hoverBox};
            else if (it == ui.pickedBoxes.end()) ui.pickedBoxes.push_back(hoverBox);
            else ui.pickedBoxes.erase(it);
            if (ui.pickedBoxes.size() > 2) ui.pickedBoxes.erase(ui.pickedBoxes.begin());
        } else if (hoverCable >= 0) {
            ClearPicks(ui);
            ui.cable = hoverCable;
            ui.haveCable = true;
            ui.cableFrom = ui.g.cables[hoverCable].from;
            ui.cableTo = ui.g.cables[hoverCable].to;
            ui.level = ui.s.routes[ui.g.cables[hoverCable].route].gainDb;
            ui.drag = Drag::None;
        } else {
            // Empty space: draw a box; the ports in it are chosen (Ctrl adds them).
            if (!ctrl) ClearPicks(ui);
            if (!off) ui.drag = Drag::Band;
        }
        // A choice made now (the same thing pressed again too): what was said
        // before it gives its row back to its hint (1.0.0 bug round, 2026-12-13).
        ui.messageSeen = ui.message.seq;
    }
    if (ui.drag == Drag::Band && !ImGui::IsMouseDown(ImGuiMouseButton_Left) && !ImGui::IsMouseReleased(ImGuiMouseButton_Left))
        ui.drag = Drag::None;
    if (ui.drag != Drag::None && (ImGui::IsMouseDragging(ImGuiMouseButton_Left, 3.0f) ||
                                  ImGui::IsMouseDragging(ImGuiMouseButton_Right, 3.0f) ||
                                  ImGui::IsMouseDragging(ImGuiMouseButton_Middle, 3.0f)))
        ui.moved = true;
    if (ui.drag == Drag::Pan && (ImGui::IsMouseDown(ImGuiMouseButton_Left) || ImGui::IsMouseDown(ImGuiMouseButton_Middle))) {
        g_pan.x += io.MouseDelta.x / v.scale;
        g_pan.y += io.MouseDelta.y / v.scale;
    }
    if (ui.drag == Drag::Box && ImGui::IsMouseDown(ImGuiMouseButton_Left)) {
        for (Box& b : ui.g.boxes)
            if (b.key == ui.dragBox) {
                b.pos.x += io.MouseDelta.x / v.scale;
                b.pos.y += io.MouseDelta.y / v.scale;
                g_saved[b.key] = b.pos;
            }
    }
    const bool released = ImGui::IsMouseReleased(ImGuiMouseButton_Left) || ImGui::IsMouseReleased(ImGuiMouseButton_Right) ||
                          ImGui::IsMouseReleased(ImGuiMouseButton_Middle);
    if (ui.drag == Drag::Lasso && ImGui::IsMouseReleased(ImGuiMouseButton_Right) && ui.moved && ui.lasso.size() > 1) {
        if (!io.KeyCtrl) ClearPicks(ui);
        for (const Cable& c : ui.g.cables) {
            const Box* sb = ui.g.Find(c.from.box);
            const Box* db = ui.g.Find(c.to.box);
            if (!sb || !db || InMulti(ui, c)) continue;
            ImVec2 pts[25];
            BezierPoints(v.ToScreen(PortAnchor(*sb, true, c.from.ch)), v.ToScreen(PortAnchor(*db, false, c.to.ch)), v.scale, pts);
            bool hit = false;
            for (size_t k = 1; k < ui.lasso.size() && !hit; ++k)
                for (int j = 0; j < 24 && !hit; ++j)
                    hit = SegmentsCross(ui.lasso[k - 1], ui.lasso[k], pts[j], pts[j + 1]) ||
                          DistToSegment(ui.lasso[k], pts[j], pts[j + 1]) < hitR;
            if (hit) ui.multi.push_back({c.from, c.to});
        }
        ui.message = ui.multi.empty() ? "The line crossed no cable."
                                      : std::to_string(ui.multi.size()) + " cables chosen. Disconnect, Delete or right-click one of them.";
    }
    // A right-click that did not move: the menu of the cable, port or sound box under it.
    if (ui.rightDown && ImGui::IsMouseReleased(ImGuiMouseButton_Right) && !ui.moved && (hoverCable >= 0 || onPort || onSoundBox)) {
        ui.menuCable = hoverCable;
        ui.menuOnPort = onPort;
        ui.menuPort = hoverPort;
        ui.menuBox = onSoundBox ? hoverBox : std::string();
        if (hoverCable >= 0 && !InMulti(ui, ui.g.cables[hoverCable])) {
            ClearPicks(ui);
            ui.cable = hoverCable;
            ui.haveCable = true;
            ui.cableFrom = ui.g.cables[hoverCable].from;
            ui.cableTo = ui.g.cables[hoverCable].to;
        }
        ImGui::OpenPopup("canvas menu");
    }
    if (ImGui::IsMouseReleased(ImGuiMouseButton_Right)) {
        ui.rightDown = false;
        if (ui.drag == Drag::Lasso) ui.drag = Drag::None;
        ui.lasso.clear();
    }
    if (released && ui.drag != Drag::None) {
        if (ui.drag == Drag::Cable && ui.moved && onPort && hoverPort.send != ui.dragPort.send) {
            if (ui.multiDrag) {
                const auto pairs = MultiDropPairs(ui, ui.dragPort.send, hoverPort);
                ui.picked.clear();
                ConnectPairs(ui, pairs);
            } else {
                const PortRef from = ui.dragPort.send ? ui.dragPort : hoverPort;
                const PortRef to = ui.dragPort.send ? hoverPort : ui.dragPort;
                ui.picked.clear();
                ConnectPairs(ui, {{from, to}});
            }
        } else if (ui.drag == Drag::Cable && ui.moved) {
            ui.message = "Drop the cable on a port on the other side (an output on an input).";
        } else if (ui.drag == Drag::Cable && ui.multiDrag) {
            ui.picked = {ui.dragPort};  // a plain press on one of the chosen ports: just that one
        }
        if (ui.drag == Drag::Band && ui.moved) {
            const ImVec2 a(std::min(ui.dragStart.x, mouse.x), std::min(ui.dragStart.y, mouse.y));
            const ImVec2 z(std::max(ui.dragStart.x, mouse.x), std::max(ui.dragStart.y, mouse.y));
            for (const Box& b : ui.g.boxes)
                for (int side = 0; side < 2; ++side)
                    for (int ch : Chans(b, side == 1)) {
                        ImVec2 pa, pz;
                        PortRect(b, side == 1, ch, pa, pz);
                        const ImVec2 sa = v.ToScreen(pa), sz = v.ToScreen(pz);
                        if (sz.x >= a.x && sa.x <= z.x && sz.y >= a.y && sa.y <= z.y) ui.picked.insert({b.key, side == 1, ch});
                    }
            ui.message = ui.picked.empty()
                             ? "The box held no port."
                             : std::to_string(ui.picked.size()) +
                                   " ports chosen. Drag one of them onto a port on the other side to connect them all in order, "
                                   "or press Connect cables / Disconnect cables (Delete).";
        }
        ui.multiDrag = false;
        if (ui.drag == Drag::Box || ui.drag == Drag::Pan) SaveIni();
        ui.drag = Drag::None;
    }

    // --- Cables, under the boxes. The chosen one is drawn last, in blue.
    const float lineW = std::max(1.5f, 2.2f * v.scale);
    std::set<PortRef> pickedSet = ui.picked;
    for (size_t i = 0; i < ui.g.cables.size(); ++i) {
        if (static_cast<int>(i) == ui.cable) continue;
        const Cable& c = ui.g.cables[i];
        if (InMulti(ui, c)) continue;
        const Box* sb = ui.g.Find(c.from.box);
        const Box* db = ui.g.Find(c.to.box);
        if (!sb || !db) continue;
        const bool hot = static_cast<int>(i) == hoverCable || pickedSet.count(c.from) || pickedSet.count(c.to);
        const bool sound = PortPeak(ui, *sb, true, c.from.ch) > 0.01f;
        DrawCurve(dl, v, PortAnchor(*sb, true, c.from.ch), PortAnchor(*db, false, c.to.ch),
                  U32(t.accent, hot ? 1.0f : (sound ? 0.85f : 0.55f)), hot ? lineW * 1.6f : lineW);
    }
    for (const Cable& c : ui.g.cables) {
        if (!InMulti(ui, c)) continue;
        const Box* sb = ui.g.Find(c.from.box);
        const Box* db = ui.g.Find(c.to.box);
        if (sb && db) DrawCurve(dl, v, PortAnchor(*sb, true, c.from.ch), PortAnchor(*db, false, c.to.ch), U32(t.lit), lineW * 2.0f);
    }
    if (ui.cable >= 0) {
        const Cable& c = ui.g.cables[ui.cable];
        const Box* sb = ui.g.Find(c.from.box);
        const Box* db = ui.g.Find(c.to.box);
        if (sb && db) DrawCurve(dl, v, PortAnchor(*sb, true, c.from.ch), PortAnchor(*db, false, c.to.ch), U32(t.lit), lineW * 2.0f);
    }

    // --- Boxes
    for (const Box& b : ui.g.boxes) {
        const ImVec2 a = v.ToScreen(b.pos), z = v.ToScreen(ImVec2(b.pos.x + kBoxW, b.pos.y + BoxHeight(b)));
        const bool picked = std::find(ui.pickedBoxes.begin(), ui.pickedBoxes.end(), b.key) != ui.pickedBoxes.end();
        // An app's sound that does not come in now (the app is not running,
        // Windows refused it...): faint, what it waits for on its free left
        // side, the whole of it in its tooltip and menu.
        const std::string waits = b.sound ? ar::gui::SoundStateShort(b.state) : std::string();
        if (!waits.empty()) ImGui::PushStyleVar(ImGuiStyleVar_Alpha, ImGui::GetStyle().Alpha * 0.55f);
        dl->AddRectFilled(a, z, U32(t.block), 7.0f * v.scale);
        dl->AddRect(a, z, U32(picked ? t.accent : t.muted), 7.0f * v.scale, 0, picked ? 2.0f : 1.0f);
        std::string title = b.title;
        if (picked && ui.pickedBoxes.size() == 2) title = (ui.pickedBoxes[0] == b.key ? "1: " : "2: ") + title;
        dl->PushClipRect(a, ImVec2(z.x - 4.0f * v.scale, z.y), true);
        dl->AddText(ui.bold ? ui.bold : font, 13.5f * v.scale, ImVec2(a.x + 8.0f * v.scale, a.y + 4.0f * v.scale), U32(t.big),
                    title.c_str());
        dl->PopClipRect();
        if (b.inCh.empty() && b.outCh.empty())
            dl->AddText(font, fontPx, ImVec2(a.x + 8.0f * v.scale, a.y + (kHeadH + 1.0f) * v.scale), U32(t.hint),
                        "no channels on yet");
        if (!waits.empty()) {
            dl->PushClipRect(a, ImVec2(z.x - (kPillW + 6.0f) * v.scale, z.y), true);
            dl->AddText(font, fontPx, ImVec2(a.x + 8.0f * v.scale, a.y + (kHeadH + 1.0f) * v.scale), U32(t.hint), waits.c_str());
            dl->PopClipRect();
        }
        for (int side = 0; side < 2; ++side) {
            const bool send = side == 1;
            for (int c : Chans(b, send)) {
                ImVec2 pa, pz;
                PortRect(b, send, c, pa, pz);
                const ImVec2 sa = v.ToScreen(pa), sz = v.ToScreen(pz);
                const PortRef ref{b.key, send, c};
                const bool on = pickedSet.count(ref) > 0;
                const bool hot = onPort && hoverPort == ref;
                const bool sound = PortPeak(ui, b, send, c) > 0.01f;
                dl->AddRectFilled(sa, sz, on ? U32(t.accent) : U32(hot ? t.muted : t.well), 4.0f * v.scale);
                dl->AddRect(sa, sz, U32(sound ? t.lit : t.muted), 4.0f * v.scale);
                const std::string name = PortName(b, send, c);
                const ImVec2 ts = font->CalcTextSizeA(fontPx, FLT_MAX, 0.0f, name.c_str());
                const float tx = send ? sz.x - ts.x - 5.0f * v.scale : sa.x + 5.0f * v.scale;
                dl->AddText(font, fontPx, ImVec2(tx, sa.y + (sz.y - sa.y - ts.y) * 0.5f),
                            on ? U32(t.onAccent) : U32(sound ? t.lit : t.text), name.c_str());
            }
        }
        if (!waits.empty()) ImGui::PopStyleVar();
    }

    // --- The right-drag line that chooses cables
    if (ui.drag == Drag::Lasso && ui.moved && ui.lasso.size() > 1)
        dl->AddPolyline(ui.lasso.data(), static_cast<int>(ui.lasso.size()), U32(t.lit, 0.8f), 0, 1.5f);

    // --- The box that chooses ports
    if (ui.drag == Drag::Band && ui.moved) {
        const ImVec2 a(std::min(ui.dragStart.x, mouse.x), std::min(ui.dragStart.y, mouse.y));
        const ImVec2 z(std::max(ui.dragStart.x, mouse.x), std::max(ui.dragStart.y, mouse.y));
        dl->AddRectFilled(a, z, U32(t.accent, 0.08f), 3.0f);
        dl->AddRect(a, z, U32(t.accent, 0.9f), 3.0f, 0, 1.5f);
    }

    // --- A cable being dragged (from every chosen port of that side, if several)
    if (ui.drag == Drag::Cable && ui.moved) {
        std::vector<PortRef> from;
        if (ui.multiDrag) {
            for (const PortRef& p : ui.picked)
                if (p.send == ui.dragPort.send) from.push_back(p);
        } else {
            from.push_back(ui.dragPort);
        }
        // Over a port on the other side: show where each one would go.
        std::vector<std::pair<PortRef, PortRef>> preview;
        if (ui.multiDrag && onPort && hoverPort.send != ui.dragPort.send) preview = MultiDropPairs(ui, ui.dragPort.send, hoverPort);
        if (!preview.empty()) {
            for (const auto& [s, r] : preview) {
                const Box* sb = ui.g.Find(s.box);
                const Box* rb = ui.g.Find(r.box);
                if (sb && rb) DrawCurve(dl, v, PortAnchor(*sb, true, s.ch), PortAnchor(*rb, false, r.ch), U32(t.lit), lineW * 1.6f);
            }
        } else {
            for (const PortRef& p0 : from) {
                const Box* b = ui.g.Find(p0.box);
                if (!b) continue;
                const ImVec2 p = PortAnchor(*b, p0.send, p0.ch);
                if (p0.send) DrawCurve(dl, v, p, wm, U32(t.lit), lineW * 1.6f);
                else DrawCurve(dl, v, wm, p, U32(t.lit), lineW * 1.6f);
            }
        }
    }

    // --- Tooltips (none while off: they tell how to connect)
    if (hovered && ui.drag == Drag::None && !off) {
        if (onPort) {
            const Box* b = ui.g.Find(hoverPort.box);
            int n = 0;
            for (const Cable& c : ui.g.cables) n += (hoverPort.send ? c.from == hoverPort : c.to == hoverPort) ? 1 : 0;
            ImGui::SetTooltip("%s  %s\n%d cable%s. Drag from here to a port on the other side to connect,\n"
                              "or press it (Ctrl adds more; or draw a box around several) and then Connect.",
                              b ? b->title.c_str() : "", b ? PortName(*b, hoverPort.send, hoverPort.ch).c_str() : "", n,
                              n == 1 ? "" : "s");
        } else if (const Box* sb = onSoundBox ? ui.g.Find(hoverBox) : nullptr) {
            // The one thing to know is said where the box is (owner, 2026-12-12).
            const std::string name = SoundName(sb->app);
            ImGui::SetTooltip("%s's own sound from Windows. %s\n%s\n%s\n"
                              "Drag to move the box; right-click for the Volume mixer, or to remove it.",
                              name.c_str(), ar::gui::SoundStateLong(sb->state).c_str(), ar::gui::SoundAlsoPlays(name).c_str(),
                              ar::gui::SoundOnlyHere(name).c_str());
        } else if (onTitle) {
            ImGui::SetTooltip("Drag to move the box. Press it, then Ctrl+press another box and Connect:\n"
                              "the first one's outputs go into the second one's inputs, channel by channel.");
        } else if (hoverCable >= 0 && hoverCable < static_cast<int>(ui.g.cables.size()) &&
                   ui.g.cables[hoverCable].route < static_cast<int>(ui.s.routes.size())) {
            // (Checked: a change earlier in this frame read the router again.)
            const Cable& c = ui.g.cables[hoverCable];
            ImGui::SetTooltip("%s\nPress to choose it: it turns blue, and its level is at the bottom.",
                              ui.s.routes[c.route].text().c_str());
        }
    }
    if (ui.g.boxes.empty())
        dl->AddText(ImVec2(v.origin.x + 20, v.origin.y + 20), U32(t.hint), "No device and no apps yet.");

    // --- The right-click menu
    if (ImGui::BeginPopup("canvas menu")) {
        if (ImGui::IsKeyPressed(ImGuiKey_Escape, false)) ImGui::CloseCurrentPopup();  // (Escape closes a menu too: laptop, 2026-12-12)
        const Box* menuSound = ui.menuBox.empty() ? nullptr : ui.g.Find(ui.menuBox);
        if (!ui.menuBox.empty()) {
            // A sound box (gone meanwhile: nothing to do but close).
            if (menuSound) {
                const Box b = *menuSound;  // (a copy: Remove reads the router again and makes the boxes anew)
                ImGui::TextColored(Col(t.lit), "%s", b.title.c_str());
                ImGui::TextColored(Col(t.hint), "%s", ar::gui::SoundStateLong(b.state).c_str());
                ImGui::Separator();
                SoundMenuItems(ui, b);
            } else {
                ImGui::CloseCurrentPopup();
            }
        } else if (!ui.menuOnPort && !ui.multi.empty() && ui.menuCable >= 0 && ui.menuCable < static_cast<int>(ui.g.cables.size()) &&
                   InMulti(ui, ui.g.cables[ui.menuCable])) {
            ImGui::TextColored(Col(t.lit), "%zu chosen cables", ui.multi.size());
            ImGui::Separator();
            const std::string label = "Disconnect all " + std::to_string(ui.multi.size());
            if (ImGui::MenuItem(label.c_str(), "Delete")) DisconnectCables(ui, PlannedDisconnections(ui));
        } else if (!ui.menuOnPort && ui.cable >= 0 && ui.cable < static_cast<int>(ui.g.cables.size())) {
            const Cable c = ui.g.cables[ui.cable];
            const Box* sb = ui.g.Find(c.from.box);
            const Box* db = ui.g.Find(c.to.box);
            ImGui::TextColored(Col(t.lit), "%s %s  \xE2\x86\x92  %s %s", sb ? sb->title.c_str() : "",
                               sb ? PortName(*sb, true, c.from.ch).c_str() : "", db ? db->title.c_str() : "",
                               db ? PortName(*db, false, c.to.ch).c_str() : "");
            ImGui::Separator();
            if (ImGui::MenuItem("Disconnect", "Delete")) DisconnectCables(ui, {c});
        } else if (ui.menuOnPort && ui.picked.count(ui.menuPort) && ui.picked.size() > 1) {
            const std::vector<Cable> theirs = PlannedDisconnections(ui);
            ImGui::TextColored(Col(t.lit), "%zu chosen ports", ui.picked.size());
            ImGui::Separator();
            const std::string label = "Disconnect their cables (" + std::to_string(theirs.size()) + ")";
            if (ImGui::MenuItem(label.c_str(), "Delete", false, !theirs.empty())) DisconnectCables(ui, theirs);
            const auto conn = PlannedConnections(ui);
            const std::string clabel = "Connect them (" + std::to_string(conn.size()) + ")";
            if (ImGui::MenuItem(clabel.c_str(), nullptr, false, !conn.empty())) ConnectPairs(ui, conn);
        } else if (ui.menuOnPort) {
            std::vector<Cable> mine;
            for (const Cable& c : ui.g.cables)
                if (ui.menuPort.send ? c.from == ui.menuPort : c.to == ui.menuPort) mine.push_back(c);
            const Box* b = ui.g.Find(ui.menuPort.box);
            const Box soundBox = b && b->sound ? *b : Box();  // (a copy: a disconnect makes the boxes anew)
            ImGui::TextColored(Col(t.lit), "%s %s", b ? b->title.c_str() : "",
                               b ? PortName(*b, ui.menuPort.send, ui.menuPort.ch).c_str() : "");
            ImGui::Separator();
            const std::string label = "Disconnect all its cables (" + std::to_string(mine.size()) + ")";
            if (ImGui::MenuItem(label.c_str(), nullptr, false, !mine.empty())) DisconnectCables(ui, mine);
            if (soundBox.sound) {
                ImGui::Separator();
                SoundMenuItems(ui, soundBox);
            }
        }
        ImGui::EndPopup();
    }
    ImGui::PopStyleVar();
    ImGui::EndChild();
}

// Fits every box in the canvas.
void Center(Ui& ui, ImVec2 canvas) {
    if (ui.g.boxes.empty() || canvas.x <= 0.0f || canvas.y <= 0.0f) return;
    float x0 = 1e9f, y0 = 1e9f, x1 = -1e9f, y1 = -1e9f;
    for (const Box& b : ui.g.boxes) {
        x0 = std::min(x0, b.pos.x);
        y0 = std::min(y0, b.pos.y);
        x1 = std::max(x1, b.pos.x + kBoxW);
        y1 = std::max(y1, b.pos.y + BoxHeight(b));
    }
    const float w = x1 - x0 + 40.0f, h = y1 - y0 + 40.0f;
    g_zoom = ar::gui::FitZoom(canvas.x, canvas.y, w, h, ui.dpi);  // (below 0.3 when that is what fits: 1.0.0 bug round, 2026-12-13)
    const float s = g_zoom * ui.dpi;
    g_pan.x = (canvas.x / s - (x1 - x0)) * 0.5f - x0;
    g_pan.y = (canvas.y / s - (y1 - y0)) * 0.5f - y0;
    SaveIni();
}

// ---------------------------------------------------------------------------
// Top and bottom bars

// "10 Dec 2026, 18:40" from milliseconds since 1970, in local time.
std::string LocalTime(long long ms) {
    ULARGE_INTEGER u;
    u.QuadPart = static_cast<ULONGLONG>(ms) * 10000ULL + 116444736000000000ULL;
    FILETIME ft{u.LowPart, u.HighPart};
    SYSTEMTIME utc, local;
    if (!FileTimeToSystemTime(&ft, &utc) || !SystemTimeToTzSpecificLocalTime(nullptr, &utc, &local)) return "?";
    static const char* months[] = {"Jan", "Feb", "Mar", "Apr", "May", "Jun", "Jul", "Aug", "Sep", "Oct", "Nov", "Dec"};
    char b[48];
    std::snprintf(b, sizeof b, "%d %s %d, %02d:%02d", local.wDay, months[(local.wMonth + 11) % 12], local.wYear, local.wHour,
                  local.wMinute);
    return b;
}

// The Update panel (for a program that updates itself).
void UpdatePanel(Ui& ui) {
    if (!ImGui::BeginPopup("updatepanel")) return;
    if (ImGui::IsKeyPressed(ImGuiKey_Escape, false)) ImGui::CloseCurrentPopup();  // (Escape closes a menu too: laptop, 2026-12-12)
    const Theme& t = T();
    const UpdateInfo& u = ui.s.update;
    ImGui::PushTextWrapPos(ImGui::GetCursorPosX() + 440.0f * ui.dpi);
    ImGui::PushFont(ui.bold, 17.0f);
    ImGui::TextColored(Col(t.big), "Updates");
    ImGui::PopFont();
    ImGui::TextColored(Col(t.hint), "This is Hovercraft Audio %s.", u.version.c_str());
    ImGui::Spacing();
    if (!u.available) {
        ImGui::TextWrapped("This build has no Update server (a test build): a new version comes with its setup.");
    } else if (!u.on) {
        ImGui::TextWrapped("Looking for updates is off: nothing is sent.");
    } else {
        if (u.job == "downloading") {
            ImGui::TextWrapped("Downloading Hovercraft Audio %s...", u.latest.c_str());
            ImGui::ProgressBar(u.percent / 100.0f, ImVec2(440.0f * ui.dpi, 0));
        } else if (u.job == "checking") {
            ImGui::TextWrapped("Checking the file's fingerprint...");
        } else if (u.job == "starting" || u.job == "started") {
            ImGui::TextColored(Col(t.lit), "The setup is starting.");
            ImGui::TextWrapped("Say \"Yes\" when Windows asks. It installs Hovercraft Audio %s keeping every cable, preset and "
                               "setting, and starts it again; this window closes meanwhile.",
                               u.latest.c_str());
        } else if (u.job == "error") {
            ImGui::PushStyleColor(ImGuiCol_Text, Col(0xff5c5c));
            ImGui::TextWrapped("The update did not go through: %s", u.error.c_str());
            ImGui::PopStyleColor();
            ImGui::Spacing();
        }
        if (!u.Busy()) {
            if (u.behind > 0) {
                ImGui::TextColored(Col(t.lit), "Hovercraft Audio %s is out.", u.latest.c_str());
                if (u.canInstall) {
                    ImGui::TextWrapped("Update downloads its setup (%.1f MB), checks its fingerprint, and installs it "
                                       "keeping every cable, preset and setting. Windows asks \"Yes\" once. Apps on "
                                       "Hovercraft Audio are silent for a few seconds while it restarts, then play on; "
                                       "they get the new driver when they are started again.",
                                       u.size / 1048576.0);
                    if (Pill(u.job == "error" ? "Try again" : "Update now", true, "Download the new version and install it.")) {
                        // The router starts the setup: its window and Windows' "Yes" may come to the front.
                        if (ui.s.routerPid) AllowSetForegroundWindow(ui.s.routerPid);
                        const std::string r = Call("update install");
                        ui.message = r.rfind("ok", 0) == 0 ? "Downloading the update..."
                                                           : ar::gui::ReplyProblem("Update", r);  // (1.0.0 bug round, 2026-12-13)
                    }
                } else {
                    ImGui::TextWrapped("Its download is not ready yet; it is offered here as soon as it is.");
                }
            } else if (u.checking) {
                ImGui::TextWrapped("Looking...");
            } else if (u.failed) {
                ImGui::TextColored(Col(t.accent), "The Update server could not be reached; it looks again within an hour.");
            } else if (u.last) {
                ImGui::TextWrapped("It is the newest (looked %s).", LocalTime(u.last).c_str());
            } else {
                ImGui::TextWrapped("It has not looked yet.");
            }
        }
        ImGui::Spacing();
        if (Pill("Look now", false, "Ask the Update server now whether a newer version is out.", !u.checking && !u.Busy()))
            Call("update check");
    }
    if (u.available) {
        bool on = u.on;
        ImGui::BeginDisabled(u.Busy());  // (not while an update is under way)
        if (ImGui::Checkbox("Look for updates once a week", &on)) {
            const std::string r = Call(on ? "update on" : "update off");
            if (r.empty() || r.rfind("error", 0) == 0) ui.message = ar::gui::ReplyProblem("Update", r);  // (1.0.0 bug round, 2026-12-13)
        }
        ImGui::EndDisabled();
        ImGui::PushStyleColor(ImGuiCol_Text, Col(t.hint));
        ImGui::TextWrapped("A look sends only: a random number made for this install, the app's name, \"program\", its "
                           "version and \"Windows\". Nothing else; no address is kept. Off: nothing is sent and the "
                           "number is forgotten.");
        ImGui::PopStyleColor();
    }
    ImGui::PopTextWrapPos();
    ImGui::EndPopup();
}

// The Update button at the toolbar's right end: it blinks while a new version
// is out that has not been looked at yet.
void UpdateButton(Ui& ui) {
    const UpdateInfo& u = ui.s.update;
    if (!ui.s.up) return;
    std::string label = "Update";
    if (u.job == "downloading") label = "Updating " + std::to_string(u.percent) + "%";
    else if (u.Busy()) label = "Updating...";
    else if (u.behind > 0) label = u.seen ? "Update*" : "Update to " + u.latest;
    const ImGuiStyle& st = ImGui::GetStyle();
    const float w = ImGui::CalcTextSize(label.c_str()).x + st.FramePadding.x * 2.0f;
    const float right = ImGui::GetWindowContentRegionMax().x;
    ImGui::SameLine();
    if (ImGui::GetContentRegionAvail().x < w) ImGui::NewLine();  // (a narrow window: on the next line)
    else if (ImGui::GetCursorPosX() < right - w) ImGui::SetCursorPosX(right - w);
    const bool blink = u.behind > 0 && !u.seen && !u.Busy() && std::fmod(ImGui::GetTime(), 1.2) < 0.6;
    label += "###update";
    if (Pill(label.c_str(), blink || u.Busy(),
             u.behind > 0 ? "A newer version is out: press to see it and update."
                          : "Updates: whether a newer version of Hovercraft Audio is out.")) {
        ImGui::OpenPopup("updatepanel");
        if (u.behind > 0 && !u.seen) Call("update seen");
    }
    UpdatePanel(ui);
}

// "App sound...": the apps that have sound in Windows now, to bring one in as
// a box (the router's "sounds", then "capture add <program>").
void AppSoundButton(Ui& ui) {
    const Theme& t = T();
    SameLineIfFits("App sound...");
    if (Pill("App sound...", false,
             "Bring an app's own sound from Windows (Chrome, Spotify, any app that plays through\n"
             "Windows sound) in as a box with two outputs, to cable like any other.",
             ui.s.up)) {
        const std::string reply = Call("sounds");
        if (ar::gui::SoundAppsFromReply(reply, ui.soundApps)) {
            RememberSoundTitles(ui.soundApps);
            ImGui::OpenPopup("appsounds");
        } else {
            ClearPicks(ui);  // (as in AddSound)
            ui.message = reply.empty() ? std::string("Hovercraft Audio did not answer.") : "App sound: " + Refusal(reply);
        }
    }
    if (!ImGui::BeginPopup("appsounds")) return;
    if (ImGui::IsKeyPressed(ImGuiKey_Escape, false)) ImGui::CloseCurrentPopup();  // (Escape closes a menu too: laptop, 2026-12-12)
    ImGui::PushTextWrapPos(ImGui::GetCursorPosX() + 380.0f * ui.dpi);
    if (ui.soundApps.empty()) {
        ImGui::TextUnformatted("No app plays sound in Windows now: start it playing, then try again.");
    } else {
        ImGui::TextColored(Col(t.hint), "Apps with sound in Windows now: pick one to bring its sound in.");
        for (size_t i = 0; i < ui.soundApps.size(); ++i) {
            const ar::gui::SoundApp a = ui.soundApps[i];  // (a copy: adding one reads the router again)
            const bool added = HasSoundBox(ui, a.app);
            const std::string label = ar::gui::SoundMenuLabel(a) + (added ? "  (added)" : "");
            ImGui::PushID(static_cast<int>(i));
            if (ImGui::Selectable(label.c_str(), false, added ? ImGuiSelectableFlags_Disabled : 0)) AddSound(ui, a.app);
            if (added) ImGui::SetItemTooltip("Its box is there already.");
            ImGui::PopID();
        }
        ImGui::Separator();
        ImGui::TextColored(Col(t.hint), "The app also still plays on its own Windows output: to hear it only through "
                                        "Hovercraft Audio, give it another output in Windows' Volume mixer.");
        if (ImGui::Selectable("Volume mixer...")) OpenVolumeMixer(ui);
    }
    ImGui::PopTextWrapPos();
    ImGui::EndPopup();
}

// ---------------------------------------------------------------------------
// About: who made it, its licence and source, and the parts it is made with
// with their notices (Dear ImGui's MIT licence asks for its notice in every
// copy; owner, 2026-12-13: "about us, plus theirs").

const char kSourceUrl[] = "https://github.com/utpauldas/hovercraft-audio";

const char kMitNotice[] =
    "Permission is hereby granted, free of charge, to any person obtaining a copy of this software and associated "
    "documentation files (the \"Software\"), to deal in the Software without restriction, including without "
    "limitation the rights to use, copy, modify, merge, publish, distribute, sublicense, and/or sell copies of the "
    "Software, and to permit persons to whom the Software is furnished to do so, subject to the following "
    "conditions:\n\n"
    "The above copyright notice and this permission notice shall be included in all copies or substantial portions "
    "of the Software.\n\n"
    "THE SOFTWARE IS PROVIDED \"AS IS\", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR IMPLIED, INCLUDING BUT NOT LIMITED "
    "TO THE WARRANTIES OF MERCHANTABILITY, FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT. IN NO EVENT SHALL "
    "THE AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER LIABILITY, WHETHER IN AN ACTION OF "
    "CONTRACT, TORT OR OTHERWISE, ARISING FROM, OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER "
    "DEALINGS IN THE SOFTWARE.";

// A file that comes with the program (the licence, the guide), in its own app.
void OpenOwnFile(Ui& ui, const wchar_t* name, const char* what) {
    const std::wstring path = ExeDir() + L"\\" + name;
    const bool there = GetFileAttributesW(path.c_str()) != INVALID_FILE_ATTRIBUTES;
    if (!there || reinterpret_cast<INT_PTR>(ShellExecuteW(nullptr, L"open", path.c_str(), nullptr, nullptr, SW_SHOWNORMAL)) <= 32)
        ui.message = std::string(what) + (there ? " did not open: it is " : " is not there: it belongs at ") + Utf8(path) + ".";
}

void OpenSourcePage(Ui& ui) {
    if (reinterpret_cast<INT_PTR>(ShellExecuteW(nullptr, L"open", Wide(kSourceUrl).c_str(), nullptr, nullptr, SW_SHOWNORMAL)) <= 32)
        ui.message = std::string("The browser did not open: the source code is at ") + kSourceUrl + ".";
}

void AboutPopup(Ui& ui) {
    const Theme& t = T();
    const ImGuiViewport* vp = ImGui::GetMainViewport();
    ImGui::SetNextWindowPos(ImVec2(vp->WorkPos.x + vp->WorkSize.x * 0.5f, vp->WorkPos.y + vp->WorkSize.y * 0.5f),
                            ImGuiCond_Appearing, ImVec2(0.5f, 0.5f));
    if (!ImGui::BeginPopup("about")) return;
    if (ImGui::IsKeyPressed(ImGuiKey_Escape, false)) ImGui::CloseCurrentPopup();
    const float w = std::min(560.0f * ui.dpi, vp->WorkSize.x - 40.0f * ui.dpi);
    ImGui::PushTextWrapPos(ImGui::GetCursorPosX() + w);
    ImGui::PushFont(ui.bold, 20.0f);
    ImGui::TextColored(Col(t.big), "Hovercraft Audio %s", AR_VERSION_TEXT);
    ImGui::PopFont();
    ImGui::TextWrapped("A free ASIO driver and audio router for Windows: several apps on one sound device at once, "
                       "and cables to send any channel anywhere.");
    ImGui::TextWrapped("Made by Samz Paul.");
    ImGui::Spacing();
    ImGui::TextWrapped("Free software under the GNU General Public License version 3: you may use, share and change "
                       "it, and it comes with no warranty. Its source code is public.");
    if (Pill("Licence", false, "The GNU General Public License version 3 (LICENSE.txt, with the program).")) OpenOwnFile(ui, L"LICENSE.txt", "The licence");
    ImGui::SameLine();
    if (Pill("Guide", false, "How to use Hovercraft Audio (Guide.txt, with the program).")) OpenOwnFile(ui, L"Guide.txt", "The guide");
    ImGui::SameLine();
    if (Pill("Source code", false, kSourceUrl)) OpenSourcePage(ui);
    ImGui::Spacing();
    ImGui::Separator();
    ImGui::TextColored(Col(t.label), "Made with");
    ImGui::TextWrapped("Dear ImGui (draws the windows): MIT licence, Copyright (c) 2014-2026 Omar Cornut. With its "
                       "fonts ProggyClean (MIT licence, Copyright (c) 2004, 2005 Tristan Grimmer) and ProggyForever (MIT "
                       "licence, Copyright (c) 2026 Disco Hello, Copyright (c) 2019, 2023 Tristan Grimmer), and Sean "
                       "Barrett's stb_truetype, stb_rect_pack and stb_textedit (public domain).");
    ImGui::TextWrapped("Steinberg ASIO SDK 2.3.4 (the driver), under its GPL version 3 option.");
    ImGui::TextColored(Col(t.hint), "ASIO is a registered trademark of Steinberg Media Technologies GmbH.");
    ImGui::Spacing();
    ImGui::TextColored(Col(t.label), "The MIT licence of Dear ImGui and the fonts above");
    ImGui::BeginChild("##mit", ImVec2(w, 150.0f * ui.dpi), ImGuiChildFlags_Borders);
    ImGui::PushTextWrapPos(0.0f);
    ImGui::TextColored(Col(t.hint), "%s", kMitNotice);
    ImGui::PopTextWrapPos();
    ImGui::EndChild();
    ImGui::PopTextWrapPos();
    ImGui::EndPopup();
}

void Toolbar(Ui& ui) {
    const Theme& t = T();
    ImGui::PushFont(ui.bold, 20.0f);
    ImGui::TextColored(Col(t.big), "Hovercraft Audio");
    ImGui::PopFont();
    // Its version, small (owner, 2026-12-12): which one a user has, at a look.
    {
        const std::string running = ui.s.up ? ui.s.update.version : std::string();
        ImGui::SameLine();
        ImGui::TextColored(Col(t.hint), "%s", ar::gui::VersionLabel(AR_VERSION_TEXT, running).c_str());
        ImGui::SetItemTooltip("%s", ar::gui::VersionTip(AR_VERSION_TEXT, running).c_str());
        // About, beside it: who made it, the licences, the source code.
        ImGui::SameLine();
        ImGui::PushStyleColor(ImGuiCol_Button, IM_COL32(0, 0, 0, 0));
        ImGui::PushStyleColor(ImGuiCol_Text, Col(t.hint));
        if (ImGui::SmallButton("About")) ImGui::OpenPopup("about");
        ImGui::PopStyleColor(2);
        ImGui::SetItemTooltip("Who made Hovercraft Audio, its licence, its source code, and the parts it is made with.");
        AboutPopup(ui);
    }
#if !(defined(AR_RELEASE) && AR_RELEASE)
    ImGui::SameLine();
    ImGui::TextColored(Col(t.hint), "(dev)");
#endif
    SameLineIfFits("Connect cables", 24.0f * ui.dpi);

    std::string refused;
    const auto connections = PlannedConnections(ui, &refused);
    const auto disconnections = PlannedDisconnections(ui);
    // Cables only (Hovercraft Audio itself goes on and off with the ON/OFF switch).
    // Two chosen boxes that cannot be connected channel by channel: pressing says why.
    if (Pill("Connect cables", !connections.empty(),
             "Connect the chosen ports (an output and an input; Ctrl+press for more),\n"
             "or the first chosen box's outputs to the second one's inputs.",
             ui.s.up && (!connections.empty() || !refused.empty()))) {
        if (connections.empty()) ui.message = refused;
        else ConnectPairs(ui, connections);
    }
    SameLineIfFits("Disconnect cables");
    if (Pill("Disconnect cables", false, "Take out the chosen cable, or the cables between the chosen ports or boxes.",
             ui.s.up && !disconnections.empty()))
        DisconnectCables(ui, disconnections);
    SameLineIfFits("Undo");
    if (Pill("Undo", false, "Take back the last change (Ctrl+Z).", ui.s.up && !ui.undo.empty())) Undo(ui);
    SameLineIfFits("Redo");
    if (Pill("Redo", false, "Do again what Undo took back (Ctrl+Y).", ui.s.up && !ui.redo.empty())) Redo(ui);
    AppSoundButton(ui);
    SameLineIfFits("Center");
    if (Pill("Center", false, "Fit every box in the window.")) Center(ui, ui.canvasSize);
    SameLineIfFits("Zoom In");
    if (Pill("Zoom In", false, "Bigger (or the mouse wheel).")) g_zoom = std::min(ar::gui::kZoomMax, g_zoom * 1.2f);
    SameLineIfFits("Zoom Out");
    if (Pill("Zoom Out", false, "Smaller (or the mouse wheel).")) g_zoom = std::max(ar::gui::kZoomMin, g_zoom / 1.2f);
    UpdateButton(ui);

    RouterState& s = ui.s;
    if (!s.up) {
        const char* back = "Apps playing straight to the device are asked to restart and come back through\n"
                           "Hovercraft Audio (1-3 s without sound).";
        if (ui.startUntil) {
            ImGui::TextColored(Col(t.lit), "Starting Hovercraft Audio...");
            const char* hint = "  Apps playing straight to the device come back through it (1-3 s without sound).";
            SameLineIfRoom(TextW(hint));
            ImGui::TextColored(Col(t.hint), "%s", hint);
        } else {
            // Off (not started yet, or quit by the icon by the clock): apps keep
            // "Hovercraft Audio" chosen and play straight to the device meanwhile.
            ImGui::PushTextWrapPos(0.0f);
            ImGui::TextColored(Col(t.accent), "Hovercraft Audio is off: apps on it play straight to %s.",
                               s.directDevice.empty() ? "the device" : s.directDevice.c_str());
            ImGui::PopTextWrapPos();
            SameLineIfFits("Start Hovercraft Audio");
            const std::string tip = std::string("Starts Hovercraft Audio in the background (its icon by the clock), on the device chosen last.\n") + back;
            if (Pill("Start Hovercraft Audio", true, tip.c_str())) AskForRouter(ui);
        }
        if (!s.direct.empty()) {
            std::string list;
            for (const std::string& n : s.direct) list += (list.empty() ? "" : ", ") + n;
            ImGui::PushTextWrapPos(0.0f);
            ImGui::TextColored(Col(t.hint), "Playing straight to the device now: %s", list.c_str());
            ImGui::PopTextWrapPos();
        } else if (!ui.startUntil) {
            ImGui::TextColored(Col(t.hint), "No app is playing straight to the device now.");
        }
        return;
    }
    const double ms = s.rate ? 1000.0 * s.frames / s.rate : 0.0;
    ImGui::TextColored(Col(t.label), "Device");
    ImGui::SameLine();
    // The device under the router: Windows' sound, or any ASIO driver on this PC.
    const std::string chosen = s.kind == "asio" ? s.asio : s.kind == "null" ? "Test clock" : "Windows sound";
    ImGui::SetNextItemWidth(230.0f * ui.dpi);
    if (ImGui::BeginCombo("##device", chosen.c_str())) {
        for (const DeviceChoice& d : s.devices) {
            const bool on = d.kind == s.kind && (d.kind != "asio" || d.name == s.asio);
            const std::string label = d.kind == "asio" ? d.name + "  (ASIO)" : d.name;
            if (ImGui::Selectable(label.c_str(), on) && !on) {
                const std::string reply = Call(d.kind == "asio" ? "device asio " + d.name : "device " + d.kind);
                ui.message = reply.rfind("ok", 0) == 0 ? "Device: " + d.name + ". Apps are asked to restart."
                             : reply.empty()            ? std::string("Device: Hovercraft Audio did not answer.")
                                                        : "Device: " + Refusal(reply);
            }
        }
        ImGui::EndCombo();
    }
    if (g_seen.on) {
        g_seen.rowY = ImGui::GetItemRectMin().y;
        g_seen.rowB = ImGui::GetItemRectMax().y;
        g_seen.winR = ImGui::GetWindowPos().x + ImGui::GetWindowWidth();
    }
    ImGui::SetItemTooltip("What Hovercraft Audio plays through. Windows sound: the computer's own sound, shared,\n"
                          "so other programs keep playing. An ASIO driver (a USB interface's own, or ASIO4ALL):\n"
                          "every app on Hovercraft Audio runs at its sample rate and buffer size.\n"
                          "Settings (the tab) chooses another rate or buffer.");
    // Each part of the row goes on the next line when it no longer fits (review,
    // 2026-12-12: in a narrow window Buffer, Rate and Device settings were out of reach).
    if (s.running == "asio") {
        SameLineIfFits("Device settings");
        if (Pill("Device settings", false, "The ASIO driver's own settings window (buffer size, rate).\n"
                                           "What is set there, Hovercraft Audio and the apps take on.")) {
            // The router opens it: let it come to the front, not behind this
            // window (review, 2026-12-12; as the Update button does).
            if (s.routerPid) AllowSetForegroundWindow(s.routerPid);
            const std::string r = Call("panel");
            if (r.rfind("ok", 0) != 0)
                ui.message = "Device settings: " + (r.empty() ? std::string("Hovercraft Audio did not answer.") : Refusal(r));
        }
    }
    char info[400];
    std::snprintf(info, sizeof info, " %s \xC2\xB7 %d Hz \xC2\xB7 %d frames (%.1f ms)", s.device.empty() ? "(none)" : s.device.c_str(),
                  s.rate, s.frames, ms);
    SameLineIfRoom(TextW(info));
    ImGui::TextColored(Col(t.hint), "%s", info);
    if (g_seen.on) g_seen.rateR = ImGui::GetItemRectMax().x;
    const char* clock = s.streaming ? " running" : " stopped";
    SameLineIfRoom(TextW(clock));
    ImGui::TextColored(s.streaming ? Col(t.lit) : Col(t.accent), "%s", clock);
    ImGui::SetItemTooltip("Whether the router's clock is running on the device.");
    char cpu[32], load[32], glitches[48];
    std::snprintf(cpu, sizeof cpu, " CPU %.1f%%", s.cpu);
    std::snprintf(load, sizeof load, " load %d%%", s.load);
    std::snprintf(glitches, sizeof glitches, " glitches %lld", s.glitchesRecent);
    SameLineIfRoom(TextW(cpu));
    ImGui::TextColored(Col(t.hint), "%s", cpu);
    ImGui::SetItemTooltip("How much of the computer's CPU the router itself uses (all cores together).");
    SameLineIfRoom(TextW(load));
    ImGui::TextColored(s.load >= 85 ? Col(t.accent) : Col(t.hint), "%s", load);
    ImGui::SetItemTooltip("How much of one period the slowest cycle of the last second took, waiting for\n"
                          "the apps included. Near 100%% a click is close: pick a bigger buffer.");
    SameLineIfRoom(TextW(glitches));
    ImGui::TextColored(s.glitchesRecent ? Col(t.accent) : Col(t.hint), "%s", glitches);
    ImGui::SetItemTooltip(s.running == "asio"
                              ? "Periods the router could not finish in time in the last 10 s (a click). 0 is right.\n%lld since the router started (device changes count too)."
                              : "Times the device woke the router late in the last 10 s (a possible click). 0 is right.\n%lld since the router started (device changes count too).",
                          s.glitches);

    // Buffer, sample rate, microphone and Start with Windows are in the
    // Settings tab now (owner, 2026-12-13); this row only says what plays.

    // The chosen ASIO interface cannot start (unplugged, or in use): a short
    // warning on its own line under the row. It stays chosen and comes back by
    // itself; the driver's own words are in the Log. (Owner, 2026-12-11: a
    // passing warning, not an error, and short. In the row it pushed Buffer and
    // Rate out of the window.)
    if (!s.error.empty() && s.kind == "asio") {
        const std::string warn = s.asio + " is not available: playing on Windows sound until it is.";
        ImGui::TextColored(Col(kAmber), "%s", warn.c_str());
        if (g_seen.on) {
            g_seen.warnY = ImGui::GetItemRectMin().y;
            g_seen.warn = warn;
        }
        ImGui::SetItemTooltip("Unplugged, or in use by another program. It stays chosen: Hovercraft Audio goes\n"
                              "back to it by itself as soon as it can start. The details are in the Log.");
    }
}

// Saves the cables as they are now under `name`, and says how it went.
void SavePreset(Ui& ui, const std::string& name) {
    std::string why;
    if (ar::gui::WritePreset(ar::gui::PresetFile(PresetDir(ui.s), name), RoutesText(ui.s.routes), why))
        ui.message = "Saved preset " + name + ".";
    else
        ui.message = "Preset " + name + " was not saved: " + why + ".";
}

// Loads one of the user's presets. A file that cannot be read, or holds a
// line the router would refuse, changes nothing: it took out every cable
// (review, 2026-12-12).
void LoadPreset(Ui& ui, const std::string& name) {
    std::string text, why;
    std::vector<ar::Route> routes;
    if (!ar::gui::ReadPreset(ar::gui::PresetFile(PresetDir(ui.s), name), text))
        ui.message = "Preset " + name + " could not be read: nothing was changed.";
    else if (!ar::gui::PresetRoutes(text, routes, why))
        ui.message = "Preset " + name + " has a line that does not work (" + why + "): nothing was changed.";
    else if (Apply(ui, routes, "Preset: " + name))
        std::snprintf(ui.presetName, sizeof ui.presetName, "%s", name.c_str());
}

// What is chosen, in a few words: to see the choice change.
std::string PickSignature(const Ui& ui) {
    std::ostringstream o;
    if (ui.cable >= 0) o << "c" << ui.cableFrom.box << '/' << ui.cableFrom.ch << '>' << ui.cableTo.box << '/' << ui.cableTo.ch;
    o << "|m";
    for (const PortPair& m : ui.multi) o << m.first.box << '/' << m.first.ch << '>' << m.second.box << '/' << m.second.ch << ';';
    o << "|p";
    for (const PortRef& p : ui.picked) o << p.box << '/' << p.send << '/' << p.ch << ';';
    o << "|b";
    for (const std::string& b : ui.pickedBoxes) o << b << ';';
    return o.str();
}

void BottomBar(Ui& ui) {
    const Theme& t = T();
    // The slider held is worked out each frame: set only while it was drawn,
    // it stayed held when the cable was let go of by a key (1.0.0 bug round,
    // 2026-12-13), and the window stopped reading the router.
    const bool wasEditing = ui.levelEditing;
    ui.levelEditing = false;
    // What was said after the choice was made goes in its row, in the place of
    // its hint: the row hid the message line (1.0.0 bug round, 2026-12-13).
    const std::string sig = PickSignature(ui);
    if (sig != ui.pickSig) {
        ui.pickSig = sig;
        ui.messageSeen = ui.message.seq;
    }
    const bool said = ar::gui::MessageIsNew(ui.message, ui.messageSeen);
    if (!ui.multi.empty()) {
        ImGui::TextColored(Col(t.lit), "%zu cables chosen", ui.multi.size());
        ImGui::SameLine();
        if (Pill("Disconnect all", true, "Take out every chosen cable at once (Delete). Ctrl+Z brings them back."))
            DisconnectCables(ui, PlannedDisconnections(ui));
        ImGui::SameLine();
        if (Pill("Clear choice", false, "Choose nothing (Esc).")) ClearPicks(ui);
        ImGui::SameLine();
        if (said) ImGui::TextColored(Col(t.hint), "  %s", ui.message.c_str());
        else ImGui::TextColored(Col(t.hint), "  Ctrl + right-drag adds more.");
    } else if (ui.cable >= 0) {
        // Copies, not references: a level or Disconnect reads the router again,
        // which replaces the cables and routes these came from, and the row
        // then read freed memory (review, 2026-12-12).
        const Cable c = ui.g.cables[ui.cable];
        const bool known = c.route >= 0 && c.route < static_cast<int>(ui.s.routes.size());
        const ar::Route r = known ? ui.s.routes[c.route] : ar::Route();
        const Box* sb = ui.g.Find(c.from.box);
        const Box* db = ui.g.Find(c.to.box);
        const std::string ends = (sb ? sb->title + " " + PortName(*sb, true, c.from.ch) : std::string()) + "  \xE2\x86\x92  " +
                                 (db ? db->title + " " + PortName(*db, false, c.to.ch) : std::string());
        int n = 0;
        for (const Cable& x : ui.g.cables) n += x.route == c.route ? 1 : 0;
        ImGui::TextColored(Col(t.lit), "%s", ends.c_str());
        ImGui::SameLine();
        ImGui::SetNextItemWidth(220.0f * ui.dpi);
        if (!wasEditing) ui.level = r.gainDb;
        // A typed number stays within the slider (+20 went to the router, which refused it unseen).
        ImGui::SliderFloat("##level", &ui.level, ar::gui::kLevelMin, ar::gui::kLevelMax, "%.1f dB", ImGuiSliderFlags_AlwaysClamp);
        ui.levelEditing = ImGui::IsItemActive();
        // A route with a '*' is the level for every app it matches, not "this
        // cable" (1.0.0 bug round, 2026-12-13).
        ImGui::SetItemTooltip("%s", ar::gui::LevelTip(r, n).c_str());
        if (ImGui::IsItemDeactivatedAfterEdit() && known) {
            std::vector<ar::Route> routes = ui.s.routes;
            routes[c.route].gainDb = ar::gui::LevelToSend(ui.level);
            // (The slider shows it: the route stays in this row.)
            if (Apply(ui, routes, "Level set.")) ui.messageSeen = ui.message.seq;
        }
        ImGui::SameLine();
        if (Pill("Disconnect", false, "Take out this cable (Delete).")) DisconnectCables(ui, {c});
        ImGui::SameLine();
        // What the router refused is said here: this row hid the message line.
        if (!ui.problem.empty())
            ImGui::TextColored(Col(kRed), "%s", ui.problem.c_str());
        else if (said)
            ImGui::TextColored(Col(t.hint), "%s", ui.message.c_str());
        else
            ImGui::TextColored(Col(t.hint), "route: %s%s", r.text().c_str(),
                               n > 1 ? ("  (" + std::to_string(n) + " cables)").c_str() : "");
    } else if (const Box* sb = ChosenSound(ui)) {
        // An app's sound chosen: the one thing to know, and where to do it
        // (owner, 2026-12-12: muting the app in Windows silences the copy too,
        // so another output for it is the way).
        const std::string name = SoundName(sb->app);
        if (Pill("Volume mixer...", false, "Windows' Volume mixer: give the app another output there to hear it only here.\n"
                                           "(Muting it there silences it here too.)"))
            OpenVolumeMixer(ui);
        ImGui::SameLine();
        if (said) ImGui::TextColored(Col(t.hint), "%s", ui.message.c_str());  // (the hint again when it is chosen again)
        else ImGui::TextColored(Col(kAmber), "%s", ar::gui::SoundHint(name).c_str());
    } else {
        ImGui::TextColored(Col(t.hint), "%s",
                           ui.message.empty() ? "Drag from a port to a port to connect. Draw a box on the empty space to choose several ports. "
                                                "Right-drag across cables to choose several cables. Middle-drag or Space+drag moves around; the wheel zooms."
                                              : ui.message.c_str());
    }

    // Presets: a name field and, beside it, a button that lists them all.
    ImGui::TextColored(Col(t.label), "Preset");
    ImGui::SameLine();
    ImGui::SetNextItemWidth(200.0f * ui.dpi);
    const bool enter = ImGui::InputTextWithHint("##pname", "preset name", ui.presetName, sizeof ui.presetName,
                                                ImGuiInputTextFlags_EnterReturnsTrue);
    ImGui::SetItemTooltip("The preset's name. Pick one from the list beside it to load it;\n"
                          "type a name and press Save (or Enter) to keep the cables as they are now.");
    ImGui::SameLine(0, 2.0f * ui.dpi);
    if (ImGui::ArrowButton("##plist", ImGuiDir_Down)) ImGui::OpenPopup("presets");
    ImGui::SetItemTooltip("All presets: pick one to connect its cables.");
    if (ImGui::BeginPopup("presets")) {
        if (ImGui::IsKeyPressed(ImGuiKey_Escape, false)) ImGui::CloseCurrentPopup();  // (Escape closes a menu too: laptop, 2026-12-12)
        ImGui::TextColored(Col(t.hint), "Built in");
        for (const Preset& p : kPresets) {
            if (ImGui::Selectable(p.name)) {
                std::vector<std::string> errors;
                if (Apply(ui, ar::ParseRoutes(p.text, errors), std::string("Preset: ") + p.name))
                    std::snprintf(ui.presetName, sizeof ui.presetName, "%s", p.name);
            }
            ImGui::SetItemTooltip("%s", p.tip);
        }
        const std::vector<std::string> saved = ar::gui::ListPresets(PresetDir(ui.s));
        ImGui::Separator();
        ImGui::TextColored(Col(t.hint), saved.empty() ? "Yours: none saved yet" : "Yours");
        for (const std::string& n : saved) {
            ImGui::PushID(n.c_str());
            if (ImGui::Selectable(n.c_str(), false, ImGuiSelectableFlags_AllowOverlap, ImVec2(240.0f * ui.dpi, 0)))
                LoadPreset(ui, n);
            ImGui::SameLine(240.0f * ui.dpi - ImGui::CalcTextSize("delete").x);
            if (ImGui::SmallButton("delete")) {
                ui.askDelete = n;  // asked first (review, 2026-12-12)
                ui.openAsk = true;
                ImGui::CloseCurrentPopup();
            }
            ImGui::SetItemTooltip("Delete this preset.");
            ImGui::PopID();
        }
        ImGui::EndPopup();
    }
    ImGui::SameLine();
    if (Pill("Save preset", true,
             "Save every cable as it is now under that name. Pressing the preset later\n"
             "connects them all again; apps that open later are connected as they open.") ||
        enter) {
        // A name Windows can take, checked first; an existing preset is
        // replaced only when asked (review, 2026-12-12: no check, silent overwrite).
        const std::string name = ui.presetName;
        const std::string problem = ar::gui::PresetNameProblem(name);
        std::error_code ec;
        if (!problem.empty()) {
            ui.message = problem;
        } else if (!ui.s.up) {
            ui.message = "Hovercraft Audio is off: turn it on to save its cables as a preset.";
        } else if (std::filesystem::exists(ar::gui::PresetFile(PresetDir(ui.s), name), ec)) {
            ui.askReplace = name;
            ui.openAsk = true;
        } else {
            SavePreset(ui, name);
        }
    }
    ImGui::SameLine();
    ImGui::TextColored(Col(t.hint), "   ASIO is a registered trademark of Steinberg Media Technologies GmbH.");

    if (ui.openAsk) {
        ImGui::OpenPopup(!ui.askDelete.empty() ? "Delete preset?" : "Replace preset?");
        ui.openAsk = false;
    }
    if (ImGui::BeginPopupModal("Replace preset?", nullptr, ImGuiWindowFlags_AlwaysAutoResize)) {
        ImGui::Text("A preset called \"%s\" is there already.\nReplace it with the cables as they are now?", ui.askReplace.c_str());
        ImGui::Spacing();
        if (Pill("Replace", true, nullptr)) {
            SavePreset(ui, ui.askReplace);
            ui.askReplace.clear();
            ImGui::CloseCurrentPopup();
        }
        ImGui::SameLine();
        if (Pill("Keep it", false, nullptr) || ImGui::IsKeyPressed(ImGuiKey_Escape)) {
            ui.askReplace.clear();
            ImGui::CloseCurrentPopup();
        }
        ImGui::EndPopup();
    }
    if (ImGui::BeginPopupModal("Delete preset?", nullptr, ImGuiWindowFlags_AlwaysAutoResize)) {
        ImGui::Text("Delete the preset \"%s\"? It cannot be brought back.", ui.askDelete.c_str());
        ImGui::Spacing();
        if (Pill("Delete", true, nullptr)) {
            std::string why;
            ui.message = ar::gui::DeletePreset(ar::gui::PresetFile(PresetDir(ui.s), ui.askDelete), why)
                             ? "Deleted preset " + ui.askDelete + "."
                             : "Preset " + ui.askDelete + " was not deleted: " + why + ".";
            ui.askDelete.clear();
            ImGui::CloseCurrentPopup();
        }
        ImGui::SameLine();
        if (Pill("Keep it", false, nullptr) || ImGui::IsKeyPressed(ImGuiKey_Escape)) {
            ui.askDelete.clear();
            ImGui::CloseCurrentPopup();
        }
        ImGui::EndPopup();
    }
}

void Keys(Ui& ui) {
    ImGuiIO& io = ImGui::GetIO();
    if (io.WantTextInput) return;
    // (Not while a question or menu is open: Delete and Esc are its own then.
    // Also not when one was open as the frame began: Escape closes it at once,
    // and then cleared the choice as well: 1.0.0 bug round, 2026-12-13.)
    if (ui.popupAtStart || ImGui::IsPopupOpen("", ImGuiPopupFlags_AnyPopupId | ImGuiPopupFlags_AnyPopupLevel)) return;
    if (io.KeyCtrl && ImGui::IsKeyPressed(ImGuiKey_Z)) Undo(ui);
    if (io.KeyCtrl && ImGui::IsKeyPressed(ImGuiKey_Y)) Redo(ui);
    if (ImGui::IsKeyPressed(ImGuiKey_Delete)) DisconnectCables(ui, PlannedDisconnections(ui));
    if (ImGui::IsKeyPressed(ImGuiKey_Escape)) ClearPicks(ui);
}

// A drag whose mouse button is no longer down ended where the window could
// not see it (the focus went elsewhere in the middle: Dear ImGui then drops
// the buttons without a release). It stayed set for good, and the window
// stopped reading the router (review, 2026-12-12).
void EndLostDrag(Ui& ui) {
    if (ui.drag == Drag::None && !ui.rightDown) return;
    for (int b = 0; b < 3; ++b)
        if (ImGui::IsMouseDown(b) || ImGui::IsMouseReleased(b)) return;  // (a release is the canvas's own to handle)
    if (ui.drag == Drag::Box || ui.drag == Drag::Pan) SaveIni();
    ui.drag = Drag::None;
    ui.multiDrag = false;
    ui.rightDown = false;
    ui.lasso.clear();
}

// The Settings tab (owner, 2026-12-13): the sample rate, the buffer, the
// microphone and Start with Windows, changed here and kept (device.txt,
// autostart.txt) until changed here again. Save sends them all at once.
void SettingsPanel(Ui& ui) {
    const Theme& t = T();
    RouterState& s = ui.s;
    Ui::Draft& d = ui.draft;
    ImGui::BeginChild("settings", ImVec2(0, 0), ImGuiChildFlags_None);
    ImGui::Dummy(ImVec2(0, 6.0f * ui.dpi));
    ImGui::PushTextWrapPos(ImGui::GetCursorPosX() + 620.0f * ui.dpi);
    if (!s.up) {
        ImGui::TextColored(Col(t.hint), "Hovercraft Audio is off: turn it on (the ON switch on the Cables tab) to change its settings.");
        ImGui::PopTextWrapPos();
        ImGui::EndChild();
        return;
    }
    if (!s.chosen.known) {
        ImGui::TextColored(Col(t.hint), "The Hovercraft Audio running now is an older one: turn it off and on again (the "
                                        "switch on the Cables tab) to change its settings here.");
        ImGui::PopTextWrapPos();
        ImGui::EndChild();
        return;
    }
    const bool asio = s.running == "asio";
    // While nothing is changed, the router's own values are shown.
    if (!d.editing) {
        d.rate = s.chosen.rate;
        d.frames = s.chosen.frames;
        d.capture = s.chosen.capture;
        d.autostart = s.autostart == 1;
    }
    const float labelW = 170.0f * ui.dpi, fieldW = 300.0f * ui.dpi;
    auto label = [&](const char* text) {
        ImGui::AlignTextToFramePadding();
        ImGui::TextColored(Col(t.label), "%s", text);
        ImGui::SameLine(labelW);
    };
    auto hint = [&](const char* text) {
        ImGui::SetCursorPosX(labelW);
        ImGui::PushTextWrapPos(labelW + 440.0f * ui.dpi);
        ImGui::TextColored(Col(t.hint), "%s", text);
        ImGui::PopTextWrapPos();
        ImGui::Spacing();
    };

    // The sample rate.
    label("Sample rate");
    const std::string ownRate = asio ? "The interface's own" : "Windows' own";
    const std::string rateText = d.rate ? std::to_string(d.rate) + " Hz" : ownRate;
    ImGui::SetNextItemWidth(fieldW);
    if (ImGui::BeginCombo("##rate", rateText.c_str())) {
        if (ImGui::Selectable(ownRate.c_str(), d.rate == 0)) d.rate = 0;
        std::vector<int> offer = s.chosen.rates;
        if (offer.empty()) offer = {44100, 48000, 88200, 96000};
        for (int r : offer) {
            const std::string l = std::to_string(r) + " Hz";
            if (ImGui::Selectable(l.c_str(), d.rate == r)) d.rate = r;
        }
        ImGui::EndCombo();
    }
    hint(asio ? "Every app on Hovercraft Audio runs at it: the interface is set to it. Its own keeps the rate set in "
                "its own settings window (Device settings)."
              : "Every app on Hovercraft Audio runs at it; Windows converts it to its own rate. Windows' own rate "
                "gives the smallest delay.");
    if (!s.chosen.note.empty()) {
        ImGui::SetCursorPosX(labelW);
        ImGui::PushTextWrapPos(labelW + 440.0f * ui.dpi);
        ImGui::TextColored(Col(kAmber), "%s", s.chosen.note.c_str());
        ImGui::PopTextWrapPos();
        ImGui::Spacing();
    }

    // The buffer.
    static const int kFrames[] = {64, 96, 128, 144, 192, 256, 384, 480, 512, 1024, 2048};
    label("Buffer");
    const int shownRate = d.rate ? d.rate : s.rate;
    const std::string ownFrames = asio ? "The interface's own" : "The smallest Windows gives";
    const std::string framesText = d.frames ? ar::gui::FramesText(d.frames, shownRate) : ownFrames;
    ImGui::SetNextItemWidth(fieldW);
    if (ImGui::BeginCombo("##frames", framesText.c_str())) {
        if (ImGui::Selectable(ownFrames.c_str(), d.frames == 0)) d.frames = 0;
        for (int f : kFrames) {
            if (s.fmax && (f < s.fmin || f > s.fmax)) continue;  // not possible on this device
            const std::string l = ar::gui::FramesText(f, shownRate);
            if (ImGui::Selectable(l.c_str(), d.frames == f)) d.frames = f;
        }
        ImGui::EndCombo();
    }
    if (!asio && s.fmin > 0 && s.fmin == s.fmax) {
        // Windows gives one size alone here (most built-in chips: 480 frames).
        const std::string only = "On this device Windows gives " + ar::gui::FramesText(s.fmin, s.rate) +
                                 " only: a bigger or smaller buffer needs an interface's own ASIO driver.";
        hint(only.c_str());
    } else {
        hint(asio ? "Frames per buffer for every app; the interface may round it. Smaller: less delay; larger: safer "
                    "against clicks."
                  : "Frames per buffer for every app; Windows may round it. Smaller: less delay; larger: safer "
                    "against clicks.");
    }

    // The microphone (Windows sound only).
    label("Microphone");
    if (asio) {
        ImGui::AlignTextToFramePadding();
        ImGui::TextColored(Col(t.hint), "The interface's own inputs are always there.");
        ImGui::Spacing();
    } else {
        ImGui::Checkbox("Into the apps' inputs##mic", &d.capture);
        hint("The computer's microphone (Windows' default input) into every app's inputs 1-2. Off: Hovercraft Audio "
             "does not open it.");
    }

    // Start with Windows.
    label("Start with Windows");
    if (s.autostart < 0) {
        ImGui::AlignTextToFramePadding();
        ImGui::TextColored(Col(t.hint), "Not known: Hovercraft Audio did not say.");
        ImGui::Spacing();
    } else {
        ImGui::Checkbox("##autostart", &d.autostart);
        hint("Start Hovercraft Audio (its icon by the clock) when you sign in to Windows. Off: it starts only from its "
             "icon; until then, apps on it play straight to the device.");
    }

    const bool autostartChanged = s.autostart >= 0 && d.autostart != (s.autostart == 1);
    const std::string cmd = ar::gui::SettingsCommand(s.chosen, d.rate, d.frames, d.capture, !asio);
    const bool changed = !cmd.empty() || autostartChanged;
    d.editing = changed;
    ImGui::Spacing();
    ImGui::SetCursorPosX(labelW);
    if (Pill("Save", changed, "Keep these settings. A new rate or buffer restarts the sound for a moment: apps on "
                              "Hovercraft Audio are asked to restart.", changed)) {
        std::string msg;
        bool ok = true;
        if (!cmd.empty()) {
            const std::string r = Call(cmd);
            if (r.rfind("ok", 0) == 0) {
                msg = "Settings saved: the sound restarts for a moment, and apps on Hovercraft Audio are asked to restart.";
                s.chosen.rate = d.rate;  // (shown until the router's next word)
                s.chosen.frames = d.frames;
                if (!asio) s.chosen.capture = d.capture;
            } else {
                ok = false;
                msg = ar::gui::ReplyProblem("Settings", r);
            }
        }
        if (ok && autostartChanged) {
            std::string r = Call(d.autostart ? "autostart on" : "autostart off");
            if (r.rfind("ok", 0) == 0) {
                s.autostart = d.autostart ? 1 : 0;
                if (msg.empty()) msg = d.autostart ? "Hovercraft Audio starts with Windows now." : "Hovercraft Audio no longer starts with Windows.";
            } else {
                ok = false;
                msg = ar::gui::ReplyProblem("Start with Windows", r);
            }
        }
        ui.message = msg;
        if (ok) d.editing = false;
    }
    ImGui::SameLine();
    if (Pill("Undo changes", false, "Back to the settings Hovercraft Audio has now.", changed)) d.editing = false;

    ImGui::Spacing();
    ImGui::SetCursorPosX(labelW);
    const std::string now = "Playing now: " + std::to_string(s.rate) + " Hz, " + ar::gui::FramesText(s.frames, s.rate) +
                            (s.device.empty() ? std::string() : ", on " + s.device);
    ImGui::TextColored(Col(t.hint), "%s", now.c_str());
    if (!ui.message.empty()) {
        ImGui::SetCursorPosX(labelW);
        ImGui::PushTextWrapPos(labelW + 440.0f * ui.dpi);
        ImGui::TextColored(Col(t.text), "%s", ui.message.c_str());
        ImGui::PopTextWrapPos();
    }
    ImGui::PopTextWrapPos();
    ImGui::EndChild();
}

void Frame(Ui& ui) {
    EndLostDrag(ui);
    // Every menu and question handles its own Escape (see Keys).
    ui.popupAtStart = ImGui::IsPopupOpen("", ImGuiPopupFlags_AnyPopupId | ImGuiPopupFlags_AnyPopupLevel);
    const ImGuiViewport* vp = ImGui::GetMainViewport();
    ImGui::SetNextWindowPos(vp->WorkPos);
    ImGui::SetNextWindowSize(vp->WorkSize);
    ImGui::Begin("main", nullptr,
                 ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoSavedSettings |
                     ImGuiWindowFlags_NoBringToFrontOnFocus);
    const float bottomH = ImGui::GetFrameHeightWithSpacing() * 2.7f;
    Toolbar(ui);
    bool cables = true;
    if (ImGui::BeginTabBar("tabs")) {
        if (ImGui::BeginTabItem("Cables")) {
            ImGui::BeginChild("graph", ImVec2(0, -bottomH), ImGuiChildFlags_None,
                              ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoScrollWithMouse);
            // The cables, and beside them at the top right, right under Update, the
            // small On/Off switch (owner, 2026-12-11: the tall switch along the
            // left was too big, and the tabs and cables there could be pressed
            // into it).
            const float switchW = 46.0f * ui.dpi, gapW = 6.0f * ui.dpi;
            const ImVec2 area = ImGui::GetContentRegionAvail();
            ImGui::BeginChild("cablesArea", ImVec2(std::max(1.0f, area.x - switchW - gapW), area.y), ImGuiChildFlags_None,
                              ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoScrollWithMouse);
            Canvas(ui);
            ImGui::EndChild();
            ImGui::SameLine(0, gapW);
            PowerSwitch(ui, std::min(area.y, 200.0f * ui.dpi));
            ImGui::EndChild();
            ImGui::EndTabItem();
        }
        if (ImGui::BeginTabItem("Settings")) {
            cables = false;
            SettingsPanel(ui);
            ImGui::EndTabItem();
        } else {
            ui.draft.editing = false;  // (left unsaved: the router's values next time)
        }
        // New warnings or problems show on the tab itself: red with a problem
        // among them, amber for warnings only (a device that is only unplugged).
        const std::string label =
            ui.newProblems ? "Log (" + std::to_string(ui.newProblems) + " new)###log" : std::string("Log###log");
        if (ui.newProblems) ImGui::PushStyleColor(ImGuiCol_Text, Col(ui.newErrors ? kRed : kAmber));
        const bool open = ImGui::BeginTabItem(label.c_str());
        if (ui.newProblems) ImGui::PopStyleColor();
        ImGui::SetItemTooltip("What the router did; problems in red, with what to do about them.");
        if (open) {
            cables = false;
            ui.logOpen = true;
            ui.newProblems = ui.newErrors = 0;
            // Looked at up to here: kept for the next opening (written when the
            // tab is left, and when the window closes).
            if (ui.logPid) {
                g_logSeenPid = ui.logPid;
                g_logSeenSeq = ui.logSeq;
            }
            LogPanel(ui);
            ImGui::EndTabItem();
        } else {
            if (ui.logOpen) SaveIni();
            ui.logOpen = false;
        }
        ImGui::EndTabBar();
    }
    if (cables) {
        BottomBar(ui);
        Keys(ui);
    } else {
        ui.levelEditing = false;  // (no slider on the Log tab: 1.0.0 bug round, 2026-12-13)
    }
    ImGui::End();
}

// ---------------------------------------------------------------------------
// Window and Direct3D (after Dear ImGui's win32 + DirectX 11 example)

ID3D11Device* g_dev = nullptr;
ID3D11DeviceContext* g_ctx = nullptr;
IDXGISwapChain* g_swap = nullptr;
ID3D11RenderTargetView* g_rtv = nullptr;
UINT g_resizeW = 0, g_resizeH = 0;
float g_newDpi = 0.0f;  // the window went to a screen of another scale (0: no)

// Sizes for the screen's scale: Dear ImGui's style made again and scaled, and
// its fonts at that scale.
void ApplyScale(float dpi) {
    ImGuiStyle& style = ImGui::GetStyle();
    style = ImGuiStyle();
    ApplyTheme();
    style.ScaleAllSizes(dpi);
    style.FontScaleDpi = dpi;
    style.FontSizeBase = 15.0f;
}

// A font of Windows' Fonts folder, mapped into memory (read as needed, copy on
// write); Dear ImGui reads it for as long as the window is open. Read into
// memory, the Chinese, Japanese and Korean fonts took about 47 MB, and twice:
// for the regular and the bold font (1.0.0 bug round, 2026-12-13).
void* MapFontFile(const wchar_t* name, int& size) {
    wchar_t dir[MAX_PATH];
    const UINT n = GetWindowsDirectoryW(dir, MAX_PATH);
    if (!n || n >= MAX_PATH) return nullptr;
    const std::wstring path = std::wstring(dir) + L"\\Fonts\\" + name;
    HANDLE f = CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING,
                           FILE_ATTRIBUTE_NORMAL, nullptr);
    if (f == INVALID_HANDLE_VALUE) return nullptr;
    LARGE_INTEGER len{};
    void* view = nullptr;
    if (GetFileSizeEx(f, &len) && len.QuadPart > 100 && len.QuadPart < 0x7fffffff) {
        if (HANDLE m = CreateFileMappingW(f, nullptr, PAGE_WRITECOPY, 0, 0, nullptr)) {
            view = MapViewOfFile(m, FILE_MAP_COPY, 0, 0, 0);
            CloseHandle(m);  // (the view keeps the mapping, and the file, open)
        }
    }
    CloseHandle(f);
    if (view) size = static_cast<int>(len.QuadPart);
    return view;
}

// Letters Segoe UI does not have, merged into the regular and the bold font
// alike: Bengali and the other Indian scripts from Nirmala UI, and Chinese,
// Japanese and Korean from Windows' own fonts for them, where present. Box
// titles are bold, which had none of them, and there was no font for Chinese,
// Japanese or Korean at all: such names showed "?" (1.0.0 bug round,
// 2026-12-13). Dear ImGui 1.93 loads the letters as they are needed, from the
// first of a font's sources that has them: no glyph ranges are given.
void MergeFallbackFonts(ImFontAtlas* atlas, ImFont* regular, ImFont* bold) {
    static const wchar_t* const kFiles[][2] = {
        {L"Nirmala.ttc", nullptr},        // Bengali, Hindi, Tamil...
        {L"msyh.ttc", nullptr},           // Chinese (Microsoft YaHei)
        {L"YuGothM.ttc", L"YuGothR.ttc"}, // Japanese (Yu Gothic)
        {L"malgun.ttf", nullptr},         // Korean (Malgun Gothic)
    };
    for (const auto& names : kFiles) {
        int size = 0;
        void* data = nullptr;
        for (const wchar_t* name : names)
            if (name && !data) data = MapFontFile(name, size);
        if (!data) continue;
        for (ImFont* dst : {regular, bold}) {
            if (!dst) continue;
            ImFontConfig more;
            more.MergeMode = true;
            more.DstFont = dst;
            more.FontDataOwnedByAtlas = false;  // (the mapping stays until the program ends)
            atlas->AddFontFromMemoryTTF(data, size, 0.0f, &more);
        }
    }
}

// False when the device is gone (see RemakeDevice).
bool CreateTarget() {
    ID3D11Texture2D* back = nullptr;
    if (FAILED(g_swap->GetBuffer(0, IID_PPV_ARGS(&back))) || !back) return false;
    const HRESULT hr = g_dev->CreateRenderTargetView(back, nullptr, &g_rtv);
    back->Release();
    return SUCCEEDED(hr) && g_rtv;
}

void ReleaseTarget() {
    if (g_rtv) {
        g_rtv->Release();
        g_rtv = nullptr;
    }
}

bool CreateDevice(HWND hwnd) {
    DXGI_SWAP_CHAIN_DESC sd{};
    sd.BufferCount = 2;
    sd.BufferDesc.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
    sd.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT;
    sd.OutputWindow = hwnd;
    sd.SampleDesc.Count = 1;
    sd.Windowed = TRUE;
    sd.SwapEffect = DXGI_SWAP_EFFECT_DISCARD;
    const D3D_FEATURE_LEVEL levels[] = {D3D_FEATURE_LEVEL_11_0, D3D_FEATURE_LEVEL_10_0};
    D3D_FEATURE_LEVEL got;
    HRESULT hr = D3D11CreateDeviceAndSwapChain(nullptr, D3D_DRIVER_TYPE_HARDWARE, nullptr, 0, levels, 2, D3D11_SDK_VERSION,
                                               &sd, &g_swap, &g_dev, &got, &g_ctx);
    if (hr == DXGI_ERROR_UNSUPPORTED)
        hr = D3D11CreateDeviceAndSwapChain(nullptr, D3D_DRIVER_TYPE_WARP, nullptr, 0, levels, 2, D3D11_SDK_VERSION, &sd,
                                           &g_swap, &g_dev, &got, &g_ctx);
    if (FAILED(hr)) return false;
    return CreateTarget();
}

void DestroyDevice() {
    ReleaseTarget();
    if (g_swap) g_swap->Release();
    if (g_ctx) g_ctx->Release();
    if (g_dev) g_dev->Release();
    g_swap = nullptr;  // (made again after a device loss: RemakeDevice)
    g_ctx = nullptr;
    g_dev = nullptr;
}

// A graphics driver updated or reset in a long session takes the device away:
// all Direct3D made is dead, and the window stayed black. It is made again,
// Dear ImGui's DirectX part with it, which then makes its textures again
// (1.0.0 bug round, 2026-12-13).
bool DeviceGone(HRESULT hr) { return hr == DXGI_ERROR_DEVICE_REMOVED || hr == DXGI_ERROR_DEVICE_RESET; }

void DropDevice() {
    ImGui_ImplDX11_Shutdown();
    DestroyDevice();
}

bool RemakeDevice(HWND hwnd) {
    if (!CreateDevice(hwnd)) {
        DestroyDevice();  // (tried again a moment later: the driver may still be starting)
        return false;
    }
    ImGui_ImplDX11_Init(g_dev, g_ctx);
    return true;
}

LRESULT WINAPI WndProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    if (ImGui_ImplWin32_WndProcHandler(hwnd, msg, wp, lp)) return true;
    switch (msg) {
        case WM_SIZE:
            if (wp != SIZE_MINIMIZED) {
                g_resizeW = LOWORD(lp);
                g_resizeH = HIWORD(lp);
            }
            return 0;
        case WM_SYSCOMMAND:
            if ((wp & 0xfff0) == SC_KEYMENU) return 0;
            break;
        case WM_DPICHANGED: {
            // Moved to a screen of another scale: drawn at its scale, in the
            // size Windows suggests for it (review, 2026-12-12).
            g_newDpi = HIWORD(wp) / 96.0f;
            const RECT* r = reinterpret_cast<const RECT*>(lp);
            SetWindowPos(hwnd, nullptr, r->left, r->top, r->right - r->left, r->bottom - r->top, SWP_NOZORDER | SWP_NOACTIVATE);
            return 0;
        }
        case WM_DESTROY:
            PostQuitMessage(0);
            return 0;
    }
    return DefWindowProcW(hwnd, msg, wp, lp);
}

}  // namespace

int WINAPI wWinMain(HINSTANCE inst, HINSTANCE, PWSTR cmdLine, int) {
    const wchar_t* kClass = AR_ID_W L"Gui";
    // Opened by an app's "ASIO settings" button (the driver passes this): only
    // the window, never Hovercraft Audio itself, which starts only from its icon
    // (otherwise pressing that button in Live would start it: review, 2026-12-11).
    const bool fromDriver = cmdLine && wcsstr(cmdLine, L"--from-driver");
    // --layout-check "<file>" (tests only): see g_seen. Nothing of the user's is
    // read or written, no router is asked or started.
    std::wstring checkFile;
    if (const wchar_t* c = cmdLine ? wcsstr(cmdLine, L"--layout-check") : nullptr) {
        c += wcslen(L"--layout-check");
        while (*c == L' ') ++c;
        checkFile = c;
        if (!checkFile.empty() && checkFile.front() == L'"') checkFile.erase(0, 1);
        const size_t q = checkFile.find(L'"');
        if (q != std::wstring::npos) checkFile.erase(q);
        g_seen.on = !checkFile.empty();
    }
    HANDLE single = nullptr;
    if (!g_seen.on) {
        single = CreateMutexW(nullptr, TRUE, L"Local\\" AR_ID_W L".Gui");
        if (GetLastError() == ERROR_ALREADY_EXISTS) {
            // The icon pressed while the window is open: it still starts Audio
            // Router if it is off (the open window then shows it coming up).
            std::string reply;
            if (!fromDriver && !ar::PipeCall("status", reply, 600) && !RouterProcessThere()) StartRouter();
            if (HWND w = FindWindowW(kClass, nullptr)) {
                // Only a minimized window is restored: SW_RESTORE made a
                // maximized one small again (review, 2026-12-12).
                if (IsIconic(w)) ShowWindow(w, SW_RESTORE);
                SetForegroundWindow(w);
            }
            return 0;
        }
    }
    ImGui_ImplWin32_EnableDpiAwareness();
    const HMONITOR monitor = MonitorFromPoint(POINT{0, 0}, MONITOR_DEFAULTTOPRIMARY);
    const float dpi = ImGui_ImplWin32_GetDpiScaleForMonitor(monitor);

    WNDCLASSEXW wc{sizeof wc, CS_CLASSDC, WndProc, 0, 0, inst, nullptr, nullptr, nullptr, nullptr, kClass, nullptr};
    wc.hIcon = LoadIconW(inst, MAKEINTRESOURCEW(1));
    RegisterClassExW(&wc);
    // Within the screen's work area: on a small screen, or a big scale, the
    // window ran past its bottom and right edges (review, 2026-12-12).
    int winX = 100, winY = 60, winW = static_cast<int>(1240 * dpi), winH = static_cast<int>(840 * dpi);
    MONITORINFO mi{sizeof mi};
    if (GetMonitorInfoW(monitor, &mi)) {
        const RECT& wa = mi.rcWork;
        winW = std::min(winW, static_cast<int>(wa.right - wa.left));
        winH = std::min(winH, static_cast<int>(wa.bottom - wa.top));
        winX = std::clamp(static_cast<int>(wa.left) + 100, static_cast<int>(wa.left), static_cast<int>(wa.right) - winW);
        winY = std::clamp(static_cast<int>(wa.top) + 60, static_cast<int>(wa.top), static_cast<int>(wa.bottom) - winH);
    }
    HWND hwnd = CreateWindowW(kClass, AR_NAME_W, WS_OVERLAPPEDWINDOW, winX, winY, winW, winH, nullptr, nullptr, inst, nullptr);
    if (!CreateDevice(hwnd)) {
        DestroyDevice();
        UnregisterClassW(kClass, inst);
        return 1;
    }
    if (!g_seen.on) {
        ShowWindow(hwnd, SW_SHOWDEFAULT);
        UpdateWindow(hwnd);
    }

    IMGUI_CHECKVERSION();
    ImGui::CreateContext();
    ImGuiIO& io = ImGui::GetIO();
    io.IniFilename = nullptr;
    if (!g_seen.on) LoadIni();
    ApplyScale(dpi);
    Ui ui;
    ui.dpi = dpi;
    ImFont* regular = GetFileAttributesW(L"C:\\Windows\\Fonts\\segoeui.ttf") != INVALID_FILE_ATTRIBUTES
                          ? io.Fonts->AddFontFromFileTTF("C:\\Windows\\Fonts\\segoeui.ttf")
                          : nullptr;
    ui.bold = GetFileAttributesW(L"C:\\Windows\\Fonts\\seguisb.ttf") != INVALID_FILE_ATTRIBUTES
                  ? io.Fonts->AddFontFromFileTTF("C:\\Windows\\Fonts\\seguisb.ttf")
                  : nullptr;
    // Bengali, Chinese, Japanese, Korean... (a preset's name, an app's) where
    // Segoe UI has no letter for them, in both fonts (1.0.0 bug round, 2026-12-13).
    MergeFallbackFonts(io.Fonts, regular, ui.bold);
    ImGui_ImplWin32_Init(hwnd);
    ImGui_ImplDX11_Init(g_dev, g_ctx);

    if (g_seen.on) {
        // Made up: Focusrite chosen, not plugged in, Windows sound standing in
        // (the owner's laptop, 2026-12-11).
        RouterState& s = ui.s;
        s.up = true;
        s.kind = "asio";
        s.asio = "Focusrite USB ASIO";
        s.running = "wasapi";
        s.error = "Cannot open Focusrite USB ASIO. (Error code: 0x54f) (is the interface plugged in, and not used by "
                  "another program?)";
        s.device = "Speakers (Realtek(R) Audio)";
        s.rate = 48000;
        s.frames = 480;
        s.devIn = s.devOut = 2;
        s.streaming = true;
        s.autostart = 0;
    } else {
        Refresh(ui);
        // Opening the window starts Hovercraft Audio when none runs (its icon on the
        // desktop and in the Start menu opens the window: owner, 2026-12-10).
        if (!ui.s.up && !fromDriver) AskForRouter(ui);
    }
    ULONGLONG last = 0;
    int drawn = 0;
    bool done = false;
    bool occluded = false;  // minimized, or the screen locked
    bool lost = false;      // the graphics device went away; made again (RemakeDevice)
    ULONGLONG lostTry = 0;
    while (!done) {
        MSG msg;
        while (PeekMessageW(&msg, nullptr, 0, 0, PM_REMOVE)) {
            TranslateMessage(&msg);
            DispatchMessageW(&msg);
            if (msg.message == WM_QUIT) done = true;
        }
        if (done) break;
        // Read the router again (also while hidden: it goes on starting the
        // router and counting new problems), but not in the middle of a drag
        // on the cables or of the level slider (gui_logic.h's RefreshDue).
        const ULONGLONG now = GetTickCount64();
        if (!g_seen.on && ar::gui::RefreshDue(now, last, ui.s.up && !occluded, ui.drag != Drag::None, ui.levelEditing)) {
            last = now;
            Refresh(ui);
        }
        // The graphics device gone (a driver update or reset): made again, tried
        // twice a second until the driver is back (1.0.0 bug round, 2026-12-13).
        if (lost) {
            if (now - lostTry >= 500) {
                lostTry = now;
                if (RemakeDevice(hwnd)) {
                    lost = false;
                    g_resizeW = g_resizeH = 0;  // (the new swap chain takes the window's size)
                }
            }
            if (lost) {
                Sleep(20);
                continue;
            }
        }
        // Minimized or the screen locked: nothing to draw. It drew 60 frames a
        // second unseen and kept a core busy (review, 2026-12-12; as in Dear
        // ImGui's DirectX 11 example).
        if (occluded) {
            const HRESULT test = g_swap->Present(0, DXGI_PRESENT_TEST);
            if (DeviceGone(test)) {
                DropDevice();
                lost = true;
                lostTry = 0;
                continue;
            }
            if (test == DXGI_STATUS_OCCLUDED) {
                Sleep(10);
                continue;
            }
        }
        occluded = false;
        if (g_resizeW) {
            ReleaseTarget();
            const HRESULT resized = g_swap->ResizeBuffers(0, g_resizeW, g_resizeH, DXGI_FORMAT_UNKNOWN, 0);
            g_resizeW = g_resizeH = 0;
            if (DeviceGone(resized) || !CreateTarget()) {
                DropDevice();
                lost = true;
                lostTry = 0;
                continue;
            }
        }
        if (g_newDpi > 0.0f) {
            ui.dpi = g_newDpi;
            ApplyScale(g_newDpi);
            g_newDpi = 0.0f;
        }
        ImGui_ImplDX11_NewFrame();
        ImGui_ImplWin32_NewFrame();
        ImGui::NewFrame();
        Frame(ui);
        ImGui::Render();
        const ImVec4 bg = Col(T().bg);
        const float clear[4] = {bg.x, bg.y, bg.z, 1.0f};
        g_ctx->OMSetRenderTargets(1, &g_rtv, nullptr);
        g_ctx->ClearRenderTargetView(g_rtv, clear);
        ImGui_ImplDX11_RenderDrawData(ImGui::GetDrawData());
        const HRESULT shown = g_swap->Present(1, 0);
        if (DeviceGone(shown)) {  // (it stayed black: 1.0.0 bug round, 2026-12-13)
            DropDevice();
            lost = true;
            lostTry = 0;
            continue;
        }
        occluded = !g_seen.on && shown == DXGI_STATUS_OCCLUDED;  // (the layout check draws hidden on purpose)
        if (g_seen.on && ++drawn >= 4) break;
    }
    if (g_seen.on) {
        std::ofstream f{std::filesystem::path(checkFile)};
        f << "win_r=" << g_seen.winR << "\nrow_y=" << g_seen.rowY << "\nrow_b=" << g_seen.rowB
          << "\nrate_r=" << g_seen.rateR
          << "\nwarn_y=" << g_seen.warnY << "\nwarn=" << g_seen.warn << "\n";
    } else {
        SaveIni();
    }
    if (!lost) ImGui_ImplDX11_Shutdown();  // (shut down already when the device went away)
    ImGui_ImplWin32_Shutdown();
    ImGui::DestroyContext();
    DestroyDevice();
    DestroyWindow(hwnd);
    UnregisterClassW(kClass, inst);
    if (single) {
        ReleaseMutex(single);
        CloseHandle(single);
    }
    return 0;
}
