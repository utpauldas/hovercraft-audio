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
// pressed is drawn thick; its level is set at the bottom. Boxes are dragged
// (anywhere off their ports) and stay where they were put; a double-click on
// one gives it a name of the user's own, which only the window shows.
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
#include <shlobj.h>  // (SHGetFolderPathW: Windows' Fonts folder)

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <cwchar>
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
#include "imgui_internal.h"  // (ImTextCharFromUtf8: the capitals)
#include "imgui_impl_dx11.h"
#include "imgui_impl_win32.h"
#include "pipe.h"
#include "rates.h"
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
    unsigned asked = 0;                // a sample rate it asked for and did not get (0: none)
};

// An app that asked for another rate and closed the driver (the router's "ask" line).
struct AskInfo {
    std::string app;
    unsigned rate = 0;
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
    std::vector<AskInfo> asks;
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
    s.asks.clear();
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
            a.asked = static_cast<unsigned>(Num(line, "asked"));
            s.apps.push_back(a);
        } else if (line.rfind("ask ", 0) == 0) {
            s.asks.push_back({Field(line, "app"), static_cast<unsigned>(Num(line, "rate"))});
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
// The look: the website's two (owner, 2026-12-22: "the website's dark mode,
// and its other one"). Dark and light, as on hovercraftaudio.com: ink on paper,
// thin lines, capitals with room between the letters on the buttons. It follows
// Windows' own dark or light setting until the round button at the top picks one.

struct Theme {
    const char* name;
    bool dark;
    unsigned bg, accent, onAccent, lit, big, text, label, hint, well, block, muted, line, hover, warn, bad;
};

const Theme kThemes[] = {
    // name     dark   bg        accent    onAccent  lit       big       text      label     hint      well      block     muted     line      hover     warn      bad
    {"Dark",  true,  0x1d1d22, 0xf1f1f3, 0x1d1d22, 0xf1f1f3, 0xf1f1f3, 0xf1f1f3, 0xc4c4cc, 0x9b9ba4, 0x1d1d22, 0x2a2a31, 0x4a4a50, 0xbcbcbf, 0x2a2a31, 0xffb400, 0xff6b6b},
    {"Light", false, 0xe8e8e4, 0x141414, 0xe8e8e4, 0x141414, 0x141414, 0x141414, 0x3f3f3c, 0x5f5f5b, 0xe8e8e4, 0xf3f3ef, 0xb9b9b5, 0x343433, 0xdcdcd6, 0x8a5a00, 0xb42318},
};
int g_theme = 0;
int g_look = 0;              // 0: as Windows is set, 1: dark, 2: light (the round button; kept in the ini)
bool g_lookChanged = false;  // applied before the next frame (the main loop)
HWND g_hwnd = nullptr;
float g_dpi = 1.0f;          // the screen's scale, for what is drawn by hand
ImFont* g_bold = nullptr;
const Theme& T() { return kThemes[g_theme]; }

// Windows' "app mode" (Settings > Personalization > Colors): light or dark.
bool WindowsIsLight() {
    DWORD v = 0, size = sizeof v;
    return RegGetValueW(HKEY_CURRENT_USER, L"Software\\Microsoft\\Windows\\CurrentVersion\\Themes\\Personalize",
                        L"AppsUseLightTheme", RRF_RT_REG_DWORD, nullptr, &v, &size) == ERROR_SUCCESS &&
           v != 0;
}

void ResolveTheme() { g_theme = g_look == 1 ? 0 : g_look == 2 ? 1 : (WindowsIsLight() ? 1 : 0); }

// The window's own title bar in the same colours (Windows 11; Windows 10 takes
// only dark or light).
void TitleBarLook() {
    if (!g_hwnd) return;
    using SetAttr = HRESULT(WINAPI*)(HWND, DWORD, LPCVOID, DWORD);
    static const auto set = reinterpret_cast<SetAttr>(
        reinterpret_cast<void*>(GetProcAddress(LoadLibraryW(L"dwmapi.dll"), "DwmSetWindowAttribute")));
    if (!set) return;
    const Theme& t = T();
    const BOOL dark = t.dark;
    set(g_hwnd, 20, &dark, sizeof dark);  // DWMWA_USE_IMMERSIVE_DARK_MODE
    auto ref = [](unsigned rgb) { return static_cast<COLORREF>(((rgb & 0xff) << 16) | (rgb & 0xff00) | ((rgb >> 16) & 0xff)); };
    const COLORREF caption = ref(t.bg), text = ref(t.text), border = ref(t.muted);
    set(g_hwnd, 35, &caption, sizeof caption);  // DWMWA_CAPTION_COLOR
    set(g_hwnd, 36, &text, sizeof text);        // DWMWA_TEXT_COLOR
    set(g_hwnd, 34, &border, sizeof border);    // DWMWA_BORDER_COLOR
}

ImVec4 Col(unsigned rgb, float a = 1.0f) {
    return ImVec4(((rgb >> 16) & 0xff) / 255.0f, ((rgb >> 8) & 0xff) / 255.0f, (rgb & 0xff) / 255.0f, a);
}
ImU32 U32(unsigned rgb, float a = 1.0f) { return ImGui::GetColorU32(Col(rgb, a)); }

// Problems in red, warnings in amber (the Log, its tab, the device warning):
// darker in the light look, to be read on its paper.
unsigned Red() { return T().bad; }
unsigned Amber() { return T().warn; }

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
    c[ImGuiCol_Border] = Col(t.line);  // (fields and menus; the cables' and the Log's frames take t.muted)
    c[ImGuiCol_BorderShadow] = Col(t.bg, 0.0f);
    c[ImGuiCol_Text] = Col(t.text);
    c[ImGuiCol_TextDisabled] = Col(t.hint);
    c[ImGuiCol_FrameBg] = Col(t.well);
    c[ImGuiCol_FrameBgHovered] = Col(t.hover);
    c[ImGuiCol_FrameBgActive] = Col(t.hover);
    c[ImGuiCol_Button] = Col(t.well);
    c[ImGuiCol_ButtonHovered] = Col(t.hover);
    c[ImGuiCol_ButtonActive] = Col(t.muted);
    c[ImGuiCol_Header] = Col(t.hover);
    c[ImGuiCol_HeaderHovered] = Col(t.hover);
    c[ImGuiCol_HeaderActive] = Col(t.muted);
    c[ImGuiCol_CheckMark] = Col(t.text);
    c[ImGuiCol_SliderGrab] = Col(t.text);
    c[ImGuiCol_SliderGrabActive] = Col(t.text);
    c[ImGuiCol_Separator] = Col(t.muted);
    c[ImGuiCol_SeparatorHovered] = Col(t.line);
    c[ImGuiCol_SeparatorActive] = Col(t.line);
    c[ImGuiCol_ScrollbarBg] = Col(t.bg, 0.0f);
    c[ImGuiCol_ScrollbarGrab] = Col(t.muted);
    c[ImGuiCol_ScrollbarGrabHovered] = Col(t.line);
    c[ImGuiCol_ScrollbarGrabActive] = Col(t.line);
    c[ImGuiCol_TextSelectedBg] = Col(t.lit, 0.22f);
    c[ImGuiCol_PlotHistogram] = Col(t.text);
    c[ImGuiCol_ModalWindowDimBg] = Col(0x000000, t.dark ? 0.55f : 0.35f);
    // (Dear ImGui's own blue nowhere: a question's title bar was blue.)
    c[ImGuiCol_TitleBg] = Col(t.block);
    c[ImGuiCol_TitleBgActive] = Col(t.block);
    c[ImGuiCol_TitleBgCollapsed] = Col(t.block);
    c[ImGuiCol_ResizeGrip] = Col(t.muted);
    c[ImGuiCol_ResizeGripHovered] = Col(t.line);
    c[ImGuiCol_ResizeGripActive] = Col(t.line);
    c[ImGuiCol_InputTextCursor] = Col(t.text);
    c[ImGuiCol_TextLink] = Col(t.text);
    c[ImGuiCol_NavCursor] = Col(t.text);
    c[ImGuiCol_DragDropTarget] = Col(t.text);
    c[ImGuiCol_PlotHistogramHovered] = Col(t.text);
    c[ImGuiCol_PlotLines] = Col(t.label);
    c[ImGuiCol_PlotLinesHovered] = Col(t.text);
    s.WindowRounding = 0.0f;
    s.ChildRounding = 4.0f;
    s.FrameRounding = 4.0f;
    s.PopupRounding = 4.0f;
    s.GrabRounding = 4.0f;
    s.FrameBorderSize = 1.0f;
    s.ChildBorderSize = 1.0f;
    s.PopupBorderSize = 1.0f;
    s.WindowPadding = ImVec2(20.0f, 14.0f);
    s.FramePadding = ImVec2(10.0f, 7.0f);
    s.ItemSpacing = ImVec2(10.0f, 8.0f);
    s.ItemInnerSpacing = ImVec2(6.0f, 6.0f);
    s.ScrollbarSize = 12.0f;
}

// What a label shows (Dear ImGui's "##id" part left out), and in capitals.
std::string Shown(const char* label) {
    const char* h = std::strstr(label, "##");
    return h ? std::string(label, h) : std::string(label);
}
std::string Upper(std::string s) {
    for (char& c : s)
        if (c >= 'a' && c <= 'z') c = static_cast<char>(c - 'a' + 'A');
    return s;
}

// Capitals with room between the letters, as on the website's buttons and menu:
// drawn letter by letter (Dear ImGui has no letter spacing). px: on screen.
float CapsW(const std::string& s, float px, float spacing) {
    ImFont* f = g_bold ? g_bold : ImGui::GetFont();
    float w = 0.0f;
    int n = 0;
    for (const char* p = s.c_str(); *p;) {
        unsigned ch = 0;
        const int len = ImTextCharFromUtf8(&ch, p, nullptr);
        const char* e = p + std::max(1, len);
        w += f->CalcTextSizeA(px, FLT_MAX, 0.0f, p, e).x;
        ++n;
        p = e;
    }
    return n ? w + spacing * static_cast<float>(n - 1) : 0.0f;
}

void DrawCaps(ImDrawList* dl, ImVec2 at, ImU32 col, const std::string& s, float px, float spacing) {
    ImFont* f = g_bold ? g_bold : ImGui::GetFont();
    for (const char* p = s.c_str(); *p;) {
        unsigned ch = 0;
        const int len = ImTextCharFromUtf8(&ch, p, nullptr);
        const char* e = p + std::max(1, len);
        dl->AddText(f, px, at, col, p, e);
        at.x += f->CalcTextSizeA(px, FLT_MAX, 0.0f, p, e).x + spacing;
        p = e;
    }
}

// Button lettering: 12.5 px, 0.12 em apart, as on the website.
constexpr float kPillPx = 12.5f, kPillPad = 15.0f;

float PillW(const char* label) {
    const float px = kPillPx * g_dpi;
    return CapsW(Upper(Shown(label)), px, px * 0.12f) + 2.0f * kPillPad * g_dpi;
}

// A button as on the website: outlined capitals; filled with ink when on.
bool Pill(const char* label, bool on, const char* tip, bool enabled = true) {
    const Theme& t = T();
    const std::string shown = Upper(Shown(label));
    const float px = kPillPx * g_dpi, sp = px * 0.12f;
    const ImVec2 size(PillW(label), ImGui::GetFrameHeight());
    ImGui::BeginDisabled(!enabled);
    const bool pressed = ImGui::InvisibleButton(label, size);
    const bool hover = ImGui::IsItemHovered(), held = ImGui::IsItemActive();
    const ImVec2 a = ImGui::GetItemRectMin(), z = ImGui::GetItemRectMax();
    ImDrawList* dl = ImGui::GetWindowDrawList();
    const float r = 4.0f * g_dpi;
    if (on) dl->AddRectFilled(a, z, U32(t.accent, held ? 0.72f : hover ? 0.86f : 1.0f), r);
    else if (hover || held) dl->AddRectFilled(a, z, U32(held ? t.muted : t.hover), r);
    dl->AddRect(a, z, U32(on ? t.accent : enabled ? t.line : t.muted), r, 0, 1.5f * g_dpi);
    const float tw = CapsW(shown, px, sp);
    DrawCaps(dl, ImVec2(std::floor(a.x + (size.x - tw) * 0.5f), std::floor(a.y + (size.y - px) * 0.5f) - 1.0f),
             U32(on ? t.onAccent : enabled ? t.text : t.hint), shown, px, sp);
    ImGui::EndDisabled();
    if (tip) ImGui::SetItemTooltip("%s", tip);
    return pressed;
}

// A small label in capitals (DEVICE, PRESET, LINK 1...), as tall as a field so
// it lines up with the field beside it.
void CapsLabel(const char* text, unsigned colour, float px = 11.5f, float em = 0.14f) {
    const std::string s = Upper(text);
    const float p = px * g_dpi, sp = p * em;
    const ImVec2 size(CapsW(s, p, sp), ImGui::GetFrameHeight());
    ImGui::Dummy(size);
    const ImVec2 a = ImGui::GetItemRectMin();
    DrawCaps(ImGui::GetWindowDrawList(), ImVec2(a.x, std::floor(a.y + (size.y - p) * 0.5f) - 1.0f), U32(colour), s, p, sp);
}

// A thin upright line between groups of buttons.
void Divider() {
    ImGui::SameLine(0.0f, 14.0f * g_dpi);
    const ImVec2 a = ImGui::GetCursorScreenPos();
    const float h = ImGui::GetFrameHeight();
    ImGui::Dummy(ImVec2(1.0f, h));
    ImGui::GetWindowDrawList()->AddLine(ImVec2(a.x, a.y + h * 0.2f), ImVec2(a.x, a.y + h * 0.8f), U32(T().muted), 1.0f);
}

// The next item (w wide) on this line if it still fits, else on the next. In
// a narrow window the device row and the toolbar ran off the right edge, and
// Buffer, Rate and Device settings could not be reached (review, 2026-12-12).
void SameLineIfRoom(float w, float spacing = -1.0f) {
    ImGui::SameLine(0.0f, spacing);
    if (ImGui::GetContentRegionAvail().x < w) ImGui::NewLine();
}

// ...for a button.
void SameLineIfFits(const char* label, float spacing = -1.0f) {
    SameLineIfRoom(PillW(label) + ImGui::GetStyle().ItemSpacing.x, spacing);
}

float TextW(const char* s) { return ImGui::CalcTextSize(s).x; }

// The hovercraft of the website's logo, drawn: the dome, the hull, its eyes and
// smile, the wave under it. h: its height on screen.
void DrawCraft(ImDrawList* dl, ImVec2 at, float h, ImU32 col) {
    const float k = h / 100.0f;  // (the website's drawing is 132 x 100)
    auto P = [&](float x, float y) { return ImVec2(at.x + (x - 10.0f) * k, at.y + (y - 4.0f) * k); };
    const float th = std::max(1.2f, 6.5f * k);
    dl->PathLineTo(P(48, 46));
    dl->PathBezierQuadraticCurveTo(P(52, 22), P(76, 22));
    dl->PathBezierQuadraticCurveTo(P(100, 22), P(104, 46));
    dl->PathStroke(col, 0, th);
    dl->AddRect(P(20, 46), P(132, 76), col, 15.0f * k, 0, th);
    dl->AddCircleFilled(P(66, 35), 4.6f * k, col);
    dl->AddCircleFilled(P(86, 35), 4.6f * k, col);
    dl->PathLineTo(P(64, 58));
    dl->PathBezierQuadraticCurveTo(P(76, 66), P(88, 58));
    dl->PathStroke(col, 0, th);
    for (float x = 16.0f; x <= 134.0f; x += 2.0f) dl->PathLineTo(P(x, 92.0f + 4.2f * std::cos(6.2831853f * (x - 30.0f) / 40.0f)));
    dl->PathStroke(col, 0, th);
}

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
    ImVec2 home;        // where the grid (or a hand) put it, before LayOut
};

// Sizes in world units (times zoom times the screen's scale on screen).
constexpr float kBoxW = 150.0f, kHeadH = 33.0f, kRowH = 17.0f, kPillW = 56.0f, kPillH = 14.0f;  // (kHeadH: the title and, under it, what the box is)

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
// Settings file: the look, where every box is and what it is called, the view.

std::wstring ExeDir() {
    wchar_t path[MAX_PATH];
    GetModuleFileNameW(nullptr, path, MAX_PATH);
    std::wstring p = path;
    return p.substr(0, p.find_last_of(L"\\/"));
}

std::map<std::string, ImVec2> g_saved;  // box key -> position
// box key -> the name the user gave it (owner, 2026-12-23): shown in the place
// of its real name, by the window only. Routes, presets, the router and the
// Log never see it (gui_logic.h: a box's own name).
std::map<std::string, std::string> g_names;
// The name a box goes by in the window: wherever the window itself names a box
// (its title, the chosen cable's row, tooltips, menus), so the user meets one name.
std::string BoxName(const Box& b) { return ar::gui::ShownBoxName(g_names, b.key, b.title); }
std::vector<ar::gui::Link> g_links;      // cable links (owner, 2026-12-20): also in undo steps and presets
// What Windows calls the programs whose sound is a box ("chrome" -> "Google
// Chrome"), as "sounds" said last: the hint names the app as the Volume mixer
// lists it, also after the app has gone quiet or the window was closed.
std::map<std::string, std::string> g_soundTitles;
// The Log tab as last looked at: that router run (its pid) and its newest line
// then. Kept in the ini, so an opening shows as new only what came since.
unsigned long g_logSeenPid = 0;
unsigned long long g_logSeenSeq = 0;
ImVec2 g_pan(20.0f, 10.0f);
float g_zoom = ar::gui::kStartZoom;

// The hand on the cables' area (owner, 2026-12-22): 1 open (over the empty
// space, where a drag moves the view), 2 closed (while it moves), 0 as ImGui says.
int g_hand = 0;
HCURSOR g_handCursor[3] = {};

// After each frame: our hand, or the cursor ImGui chose. ImGui's own cursor
// change is held back while the hand shows, and given back after it.
void ShowHand() {
    ImGuiIO& io = ImGui::GetIO();
    static int shown = 0;
    if (g_hand && g_handCursor[g_hand]) {
        io.ConfigFlags |= ImGuiConfigFlags_NoMouseCursorChange;
        if (shown != g_hand) SetCursor(g_handCursor[g_hand]);
        shown = g_hand;
    } else if (shown) {
        io.ConfigFlags &= ~ImGuiConfigFlags_NoMouseCursorChange;
        SetCursor(LoadCursorW(nullptr, IDC_ARROW));
        shown = 0;
    }
}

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
    f << "look\t" << g_look << "\n";  // (0 as Windows is set, 1 dark, 2 light; the old "theme" line is no longer read)
    f << "view\t" << g_pan.x << "\t" << g_pan.y << "\t" << g_zoom << "\n";
    f << "layout\t3\n";  // (boxes placed by hand from 1.1.0 on: LoadIni)
    for (const auto& [k, p] : g_saved) f << "box\t" << k << "\t" << p.x << "\t" << p.y << "\n";
    for (const auto& [k, n] : g_names) f << ar::gui::BoxNameLine(k, n) << "\n";  // ("name\t<key>\t<the user's name for the box>")
    if (g_logSeenPid) f << "logseen\t" << g_logSeenPid << "\t" << g_logSeenSeq << "\n";
    for (const auto& [exe, title] : g_soundTitles) f << "soundtitle\t" << exe << "\t" << title << "\n";
    std::istringstream links(ar::gui::LinksText(g_links));
    for (std::string l; std::getline(links, l);) f << l.substr(2) << "\n";  // ("link\t...", "linkown\t...": the "# " left out)
}

void LoadIni() {
    std::ifstream f{IniPath()};
    std::string line, links, key, name;
    int layout = 1;
    while (std::getline(f, line)) {
        std::vector<std::string> v;
        std::istringstream in(line);
        std::string part;
        while (std::getline(in, part, '\t')) v.push_back(part);

        if (v.size() == 4 && v[0] == "view") {
            g_pan = ImVec2(std::strtof(v[1].c_str(), nullptr), std::strtof(v[2].c_str(), nullptr));
            g_zoom = std::clamp(std::strtof(v[3].c_str(), nullptr), ar::gui::kZoomMin, ar::gui::kZoomMax);
        }
        // A link, and after it its cables' own levels (audit of 1.2.0, GUI-1): read
        // together below. An ini of 1.2.0 or older has no "linkown" lines.
        if (!v.empty() && (v[0] == "link" || v[0] == "linkown")) links += "# " + line + "\n";
        if (ar::gui::ParseBoxNameLine(line, key, name)) g_names[key] = name;
        if (v.size() == 4 && v[0] == "box")
            g_saved[v[1]] = ImVec2(std::strtof(v[2].c_str(), nullptr), std::strtof(v[3].c_str(), nullptr));
        if (v.size() == 2 && v[0] == "layout") layout = std::atoi(v[1].c_str());
        if (v.size() == 2 && v[0] == "look") g_look = std::clamp(std::atoi(v[1].c_str()), 0, 2);
        if (v.size() == 3 && v[0] == "logseen") {
            g_logSeenPid = std::strtoul(v[1].c_str(), nullptr, 10);
            g_logSeenSeq = std::strtoull(v[2].c_str(), nullptr, 10);
        }
        if (v.size() == 3 && v[0] == "soundtitle" && !v[1].empty() && !v[2].empty()) g_soundTitles[v[1]] = v[2];
    }
    const std::vector<ar::gui::Link> read = ar::gui::ParseLinks(links);
    g_links.insert(g_links.end(), read.begin(), read.end());
    g_zoom = ar::gui::StartZoom(g_zoom);  // (opens readable: kStartZoom)
    // Boxes placed by hand before 1.1.0 belonged to the old order (the device
    // boxes now keep to the window's corners, the apps go between): forgotten
    // once, so every box starts in the new order (laptop test of 1.1.0, 2026-12-22).
    // (3: a click on a box's title had pinned it where it stood, off its corner,
    // in the 1.1.0 test builds: such places are forgotten once too, 2026-12-22.)
    if (layout < 3) g_saved.clear();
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
    ImVec2 canvasSize;  // the cables' area as last drawn (Fit to window fits the boxes into it)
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
    bool emptyPress = false;  // a left press on the empty space: a click (no move) clears the choice
    int menuCable = -1;       // the cable the right-click menu is about
    PortRef menuPort;         // ...or the port
    bool menuOnPort = false;
    std::string menuBox;      // ...or a box (its key), pressed off its ports
    // A box's name being typed (owner, 2026-12-23): the box (its key; empty: none),
    // what is typed, whether the field is to open now, and where it was last drawn
    // (its app may close meanwhile: the field stays, the name is kept for its return).
    std::string renameBox;
    char renameText[ar::gui::kBoxNameMax * 4 + 1] = "";
    bool renameOpen = false;
    ImVec2 renameAt;
    std::vector<ar::gui::SoundApp> soundApps;  // what "sounds" listed when App sound was pressed
    std::string dragBox;
    ImVec2 dragBoxFrom;  // where that box stood when pressed
    PortRef dragPort;
    ImVec2 dragStart;
    bool moved = false;

    std::vector<std::string> undo, redo;  // routes as text
    float level = 0.0f;
    bool levelEditing = false;  // the level slider held as last drawn (worked out each frame: BottomBar)
    int linkEditing = -1;       // the link whose level slider was held last
    std::vector<float> linkLevel;  // the links' sliders as shown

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
        bool alone = false;  // Windows sound: the buffer chosen needs the device for Hovercraft Audio alone (1.2.2)
    } draft;
    // A buffer smaller than Windows shares was picked in Settings: asked about
    // first (askAlone: this frame's pick; pendingAlone: the one the question is about).
    int askAlone = 0, pendingAlone = 0;
    bool problemsOnly = false;

    // Starting the router (as the window opens, or by "Start Hovercraft Audio"):
    // waited for until this tick; 0: not starting.
    ULONGLONG startUntil = 0;
    ULONGLONG lastLaunch = 0;  // when hovercraft_audio.exe was last started from here
    ULONGLONG stopUntil = 0;   // the On/Off switch was put to Off: until the router is gone (at most 10 s)
    bool askOff = false;       // ask before turning it off while apps play through it
    int tab = 0;               // 0 Cables, 1 Settings, 2 Log (the tabs at the top)
    float bottomH = 0.0f;      // the bottom rows' height as last drawn (0: not yet)
};

// Rebuilds the boxes from the router's state; positions from the saved ones,
// else a column of their own (the apps: a grid, six to a row).
// No box lands on another (GitHub issue #1, 2026-12-21: an app's box hid under
// a moved "Device out"); Device in half way down the left side of what the window
// shows, Device out the right side, the apps between them (owner, 2026-12-21/22):
// gui_logic.h PlaceBoxes. Every frame, so the two stay at the sides while the
// view moves or the window changes size.
// The boxes as PlaceBoxes takes them (LayOut, and Fit to window).
std::vector<ar::gui::LayoutBox> LayBoxes(const Ui& ui) {
    using LB = ar::gui::LayoutBox;
    std::vector<LB> lay;
    for (const Box& b : ui.g.boxes) {
        LB l;
        // Every box moved by hand stays where it was put, the device boxes too
        // (owner, 2026-12-22): only the ones never moved keep to the sides.
        const auto saved = g_saved.find(b.key);
        l.moved = saved != g_saved.end();
        const ImVec2 at = l.moved ? saved->second : b.home;
        l.a = {at.x, at.y, kBoxW, BoxHeight(b)};
        l.kind = b.devIn ? LB::DevIn : b.devOut ? LB::DevOut : b.sound ? LB::Sound : LB::App;
        lay.push_back(l);
    }
    return lay;
}

void LayOut(Ui& ui) {
    std::vector<ar::gui::LayoutBox> lay = LayBoxes(ui);
    ar::gui::Area view;
    const float scale = g_zoom * ui.dpi;
    if (ui.canvasSize.x > 0.0f && scale > 0.0f) view = {-g_pan.x, -g_pan.y, ui.canvasSize.x / scale, ui.canvasSize.y / scale};
    ar::gui::PlaceBoxes(lay, 80.0f, 24.0f, view, 12.0f / std::max(scale, 0.01f));
    for (size_t i = 0; i < ui.g.boxes.size(); ++i) ui.g.boxes[i].pos = ImVec2(lay[i].a.x, lay[i].a.y);
}

// A cable's or a link's level (owner, 2026-12-22, the new look): a slider to
// drag, and beside it its own box for the number. The slider follows how far
// the mouse moves, never jumps to it; a double-click on it is 0 dB. The box
// takes a typed number on Enter (or when left); Escape keeps the old one.
struct LevelResult {
    bool apply = false;   // `v` is to be applied
    bool active = false;  // held or being typed in (the router is not read meanwhile)
};

struct LevelDrag {
    ImGuiID id = 0;
    float from = 0.0f;
    bool moved = false;
} g_levelDrag;

ImGuiID g_levelTyping = 0;  // the box being typed in, and what it holds
char g_levelText[32] = "";

LevelResult LevelControl(const char* id, float* v, float width, const char* tip) {
    const Theme& t = T();
    LevelResult res;
    ImGui::PushID(id);
    // The slider.
    const ImGuiID sid = ImGui::GetID("slider");
    const float h = ImGui::GetFrameHeight();
    ImGui::InvisibleButton("slider", ImVec2(width, h));
    const ImVec2 a = ImGui::GetItemRectMin(), z = ImGui::GetItemRectMax();
    const float knobR = 7.5f * g_dpi;
    const float x0 = a.x + knobR, x1 = z.x - knobR;  // where the knob's middle can go
    LevelDrag& d = g_levelDrag;
    if (ImGui::IsItemActivated()) {
        d = {sid, *v, false};
        if (ImGui::IsMouseDoubleClicked(ImGuiMouseButton_Left)) {
            *v = 0.0f;
            res.apply = true;
            d.id = 0;  // (the rest of this press does nothing)
        }
    }
    if (ImGui::IsItemActive() && d.id == sid) {
        const float dx = ImGui::GetMouseDragDelta(ImGuiMouseButton_Left, 0.0f).x;
        if (std::fabs(dx) >= 3.0f * g_dpi) d.moved = true;
        if (d.moved) *v = ar::gui::LevelFromDrag(d.from, dx, x1 - x0);
    }
    if (ImGui::IsItemDeactivated() && d.id == sid) {
        res.apply = d.moved && *v != d.from;
        d.id = 0;
    }
    res.active = ImGui::IsItemActive();
    if (tip) ImGui::SetItemTooltip("%s", tip);
    ImDrawList* dl = ImGui::GetWindowDrawList();
    const float cy = std::floor((a.y + z.y) * 0.5f);
    const float kx = x0 + (x1 - x0) * ar::gui::LevelShare(*v);
    const float zx = x0 + (x1 - x0) * ar::gui::LevelShare(0.0f);
    const float th = 2.0f * g_dpi;
    dl->AddRectFilled(ImVec2(x0, cy - th * 0.5f), ImVec2(x1, cy + th * 0.5f), U32(t.muted));
    dl->AddRectFilled(ImVec2(x0, cy - th * 0.5f), ImVec2(kx, cy + th * 0.5f), U32(t.text));
    dl->AddLine(ImVec2(zx, cy - 5.0f * g_dpi), ImVec2(zx, cy + 5.0f * g_dpi), U32(t.hint), 1.0f);  // 0 dB
    const bool hot = ImGui::IsItemHovered() || res.active;
    dl->AddCircleFilled(ImVec2(kx, cy), knobR + (hot ? 5.0f : 4.0f) * g_dpi, U32(t.text, hot ? 0.16f : 0.10f));
    dl->AddCircleFilled(ImVec2(kx, cy), knobR, U32(t.text));
    // The number.
    ImGui::SameLine(0.0f, 8.0f * g_dpi);
    const ImGuiID bid = ImGui::GetID("##number");
    char shown[32];
    std::snprintf(shown, sizeof shown, "%.1f dB", *v);
    char* buf = g_levelTyping == bid ? g_levelText : shown;
    ImGui::SetNextItemWidth(84.0f * g_dpi);
    const bool enter = ImGui::InputText("##number", buf, sizeof g_levelText,
                                        ImGuiInputTextFlags_EnterReturnsTrue | ImGuiInputTextFlags_AutoSelectAll);
    if (ImGui::IsItemActivated()) {
        g_levelTyping = bid;
        std::snprintf(g_levelText, sizeof g_levelText, "%s", shown);
    }
    if (tip) ImGui::SetItemTooltip("%s", tip);
    if ((enter || ImGui::IsItemDeactivated()) && g_levelTyping == bid) {
        float typed = 0.0f;
        if ((enter || ImGui::IsItemDeactivatedAfterEdit()) && ar::gui::ParseLevel(g_levelText, typed) &&
            std::fabs(typed - *v) >= 0.05f) {
            *v = typed;
            res.apply = true;
        }
        if (!ImGui::IsItemActive()) g_levelTyping = 0;
    }
    res.active = res.active || ImGui::IsItemActive();
    ImGui::PopID();
    return res;
}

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
        const std::string shown = ar::gui::ShownAppName(a.name);
        b.title = keys[i].copy > 1 ? shown + " (" + std::to_string(keys[i].copy) + ")" : shown;
        b.app = a.name;
        b.slot = a.slot;
        b.inCh = FromMask(a.inMask);
        b.outCh = FromMask(a.outMask);
        apps.push_back(b);
        heights.push_back(BoxHeight(b));
    }
    // Never moved by hand: in rows of 6, not all in one row (1.0.0 bug round, 2026-12-13).
    // The first column stays Device in's, also while it has no box (the microphone
    // off): the apps start in the second, so Device out is never at the left (laptop
    // test of 1.1.0, 2026-12-22: alone it stood at the left corner).
    constexpr int kGridColumns = 6;
    col = std::max(col, 1);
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
    float soundY = ui.s.devIn > 0 && !boxes.empty() ? 10.0f + BoxHeight(boxes.front()) + 24.0f : 10.0f;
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
    for (Box& b : boxes) b.home = b.pos;
    ui.g.boxes = boxes;
    LayOut(ui);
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
    if (ui.multi.empty() && ar::gui::ChosenCablesSaid(ui.message)) ui.message = "";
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
    // The linked cables' own levels, kept with the links, agree with the routes
    // the router has (audit of 1.2.0, GUI-1): worked out for links of 1.2.0 or
    // older, and again where the routes were changed from outside the window.
    if (ui.s.up && ar::gui::SyncOwnLevels(g_links, ui.s.routes)) SaveIni();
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
    const float w = 62.0f * ui.dpi;
    const float gap = 10.0f * ui.dpi;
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

    // Drawn where it is pressed: two blocks, the one that holds filled with ink,
    // the other outlined (as the website's buttons).
    ImDrawList* dl = ImGui::GetWindowDrawList();
    const float r = 4.0f * ui.dpi;
    const float pulse = 0.45f + 0.35f * std::sin(static_cast<float>(ImGui::GetTime()) * 6.0f);
    auto half = [&](ImVec2 p, float h, bool lit, bool pulsing, bool hover, const char* label) {
        const ImVec2 q(p.x + w, p.y + h);
        if (lit) dl->AddRectFilled(p, q, U32(t.lit), r);
        else if (pulsing) dl->AddRectFilled(p, q, U32(t.lit, pulse), r);
        else if (hover) dl->AddRectFilled(p, q, U32(t.hover), r);
        dl->AddRect(p, q, U32(lit || pulsing ? t.lit : t.muted), r, 0, 1.5f * ui.dpi);
        const std::string s = label;
        const float px = 14.0f * ui.dpi, sp = px * 0.16f;
        const float tw = CapsW(s, px, sp);
        DrawCaps(dl, ImVec2(std::floor(p.x + (w - tw) * 0.5f), std::floor(p.y + (h - px) * 0.5f) - 1.0f),
                 U32(lit ? t.onAccent : t.label), s, px, sp);
    };
    half(a0, topH, on, starting, hoverOn && !ui.s.up, "ON");
    half(b0, botH, !ui.s.up && !starting, stopping, hoverOff && ui.s.up, "OFF");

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
    if (problems) ImGui::TextColored(Col(Red()), "%d problem%s", problems, problems == 1 ? "" : "s");
    else ImGui::TextColored(Col(t.lit), "no problems");
    ImGui::SameLine();
    ImGui::TextColored(warnings ? Col(Amber()) : Col(t.hint), " %d warning%s", warnings, warnings == 1 ? "" : "s");
    if (!ui.s.up) {
        ImGui::SameLine();
        ImGui::TextColored(Col(Red()), "  Hovercraft Audio is off: the newest lines are in the log file.");
    }
    ImGui::PushStyleColor(ImGuiCol_Border, Col(t.muted));
    ImGui::BeginChild("loglines", ImVec2(0, 0), ImGuiChildFlags_Borders);
    ImGui::PopStyleColor();
    for (const auto& e : ui.log) {
        if (ui.problemsOnly && e.level == 0) continue;
        if (e.level >= 2) ImGui::PushStyleColor(ImGuiCol_Text, Col(Red()));
        else if (e.level == 1) ImGui::PushStyleColor(ImGuiCol_Text, Col(Amber()));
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
// `links`: the cable links after this change (left as they are when not given).
bool Apply(Ui& ui, const std::vector<ar::Route>& routes, const std::string& ok, const std::vector<ar::gui::Link>* links = nullptr) {
    if (!ui.s.up) {
        ui.message = ui.problem = kOffNoEdit;
        return false;
    }
    const std::string before = RoutesText(ui.s.routes) + ar::gui::LinksText(g_links);
    const std::string reply = Call("routes set\n" + RoutesText(routes));
    if (reply.empty() || reply.rfind("error", 0) == 0) {
        ui.message = ui.problem = reply.empty() ? std::string("The router did not answer.") : "The router refused: " + Refusal(reply);
        return false;
    }
    ui.undo.push_back(before);
    if (ui.undo.size() > 100) ui.undo.erase(ui.undo.begin());
    ui.redo.clear();
    if (links) {
        g_links = *links;
        SaveIni();
    }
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
    std::vector<std::string> keys;
    for (const Cable& c : chosen) keys.push_back(ar::gui::CableKey(ui.g.boxes, c));
    const std::vector<ar::gui::Link> links = ar::gui::WithoutMembers(g_links, keys);
    ui.haveCable = false;
    Apply(ui, cut.routes, msg, &links);
}

// The chosen cables (a right-drag line), as cables.
std::vector<Cable> MultiCables(const Ui& ui) {
    std::vector<Cable> out;
    for (const auto& m : ui.multi)
        for (const Cable& c : ui.g.cables)
            if (c.from == m.first && c.to == m.second) {
                out.push_back(c);
                break;
            }
    return out;
}

// A cable's level as it plays (its route's).
float CableGain(const Ui& ui, const Cable& c) {
    return c.route >= 0 && c.route < static_cast<int>(ui.s.routes.size()) ? ui.s.routes[c.route].gainDb : 0.0f;
}

// Links the chosen cables (owner, 2026-12-20): each keeps its level as its own
// level, on a route of its own, and the new link starts at 0 dB. A cable
// already in a link leaves that one.
void LinkCables(Ui& ui, const std::vector<Cable>& drawn) {
    // One for each cable the router tells apart: the cables of two copies of one
    // program are one route, and linked as drawn that route was written twice
    // and played twice as loud (audit of 1.2.0, GUI-7).
    const std::vector<Cable> chosen = ar::gui::DistinctCables(ui.g.boxes, drawn);
    if (chosen.size() < 2) {
        if (drawn.size() >= 2)
            ui.message = "These are one cable to Hovercraft Audio (two copies of one program share their cables): "
                         "choose two or more to link.";
        return;
    }
    std::vector<std::string> keys;
    std::vector<float> gains;
    for (const Cable& c : chosen) {
        keys.push_back(ar::gui::CableKey(ui.g.boxes, c));
        gains.push_back(CableGain(ui, c));
    }
    std::vector<ar::gui::Link> links = ar::gui::WithoutMembers(g_links, keys);
    ar::gui::Link l;
    l.members = keys;
    l.own = gains;  // (kept with the link from now on: audit of 1.2.0, GUI-1)
    links.push_back(l);
    std::string msg = "Linked " + std::to_string(chosen.size()) + " cables: Link " + std::to_string(links.size()) +
                      " is at the bottom, beside Save preset. Each cable keeps its own level too.";
    // Cables from a route with a '*' become routes of their own: as Disconnect
    // says, apps that open later no longer get those channels from it.
    const std::string cut = ar::gui::DisconnectMessage(chosen.size(), ar::gui::WithoutCables(ui.g.boxes, ui.s.routes, chosen));
    msg += cut.substr(cut.find('.') + 1);
    Apply(ui, ar::gui::WithOwnLevels(ui.g.boxes, ui.s.routes, chosen, gains), msg, &links);
}

// A link's level moved: every cable of it plays at its own level plus the link's
// (within the slider: -60 to +12 dB). Its own level stays as it is, kept with
// the link, so the link moved back gives every cable the level it had.
void SetLinkLevel(Ui& ui, size_t i, float db) {
    if (i >= g_links.size()) return;
    std::vector<ar::gui::Link> links = g_links;
    const float old = links[i].gainDb;
    links[i].gainDb = ar::gui::LevelToSend(db);
    // (By the routes, not the drawn cables: a closed app's cables move too.)
    Apply(ui, ar::gui::WithLinkLevel(ui.s.routes, links[i], old, links[i].gainDb), "Link " + std::to_string(i + 1) + " level set.", &links);
}

// Unlink: the sound stays as it is, each cable keeps the link's level in its own.
void Unlink(Ui& ui, size_t i) {
    if (i >= g_links.size()) return;
    std::vector<ar::gui::Link> links = g_links;
    links.erase(links.begin() + static_cast<long>(i));
    Apply(ui, ui.s.routes, "Unlinked: each cable keeps the level it plays at, as its own.", &links);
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
    const std::string now = RoutesText(ui.s.routes) + ar::gui::LinksText(g_links);
    const std::string reply = Call("routes set\n" + from.back());
    if (reply.rfind("ok", 0) != 0) {
        ui.message = reply.empty() ? std::string("The router did not answer.") : "The router refused: " + Refusal(reply);
        return;
    }
    to.push_back(now);
    g_links = ar::gui::ParseLinks(from.back());  // (the step's links come back with its cables)
    SaveIni();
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
// A box's own name (owner, 2026-12-23; the rules are in gui_logic.h)

// The box's name becomes a field holding the name it shows (Canvas draws it).
void StartRename(Ui& ui, const std::string& key) {
    const Box* b = ui.g.Find(key);
    if (!b) return;
    const std::string shown = BoxName(*b);
    ui.renameBox = key;
    std::snprintf(ui.renameText, sizeof ui.renameText, "%s", shown.substr(0, ar::gui::Utf8Prefix(shown, ar::gui::kBoxNameMax)).c_str());
    ui.renameOpen = true;
}

// What was typed is the box's name from now on; nothing typed, or its real
// name, and it shows its real name again.
void KeepRename(Ui& ui) {
    if (ui.renameBox.empty()) return;
    const std::string key = ui.renameBox;
    ui.renameBox.clear();
    const Box* b = ui.g.Find(key);  // (its app may have closed meanwhile: the name waits for it)
    const std::string real = b ? b->title : std::string();
    const std::string name = ar::gui::BoxNameToKeep(ui.renameText, real);
    const auto had = g_names.find(key);
    if (name.empty() ? had == g_names.end() : (had != g_names.end() && had->second == name)) return;  // as it was
    if (name.empty()) g_names.erase(key);
    else g_names[key] = name;
    SaveIni();
    ui.message = ar::gui::RenameMessage(name, real);
}

// The field takes English letters, digits and signs only (typed or pasted:
// ar::gui::BoxNameChar), and at most kBoxNameMax of them.
int LimitBoxName(ImGuiInputTextCallbackData* d) {
    if (d->EventFlag == ImGuiInputTextFlags_CallbackCharFilter) return ar::gui::BoxNameChar(d->EventChar) ? 0 : 1;
    const int keep = static_cast<int>(ar::gui::Utf8Prefix(std::string(d->Buf, static_cast<size_t>(d->BufTextLen)), ar::gui::kBoxNameMax));
    if (keep < d->BufTextLen) d->DeleteChars(keep, d->BufTextLen - keep);
    return 0;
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
    ImGui::PushStyleColor(ImGuiCol_Border, Col(t.muted));  // (a thin frame, as the website's lines)
    ImGui::BeginChild("canvas", size, ImGuiChildFlags_Borders, ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoScrollWithMouse);
    ImGui::PopStyleColor();
    // Fit to window fits the boxes into this, measured here: measured before the
    // toolbar, tabs and On/Off switch were placed, it was too tall and too
    // wide (review, 2026-12-12).
    ui.canvasSize = ImGui::GetContentRegionAvail();
    if (ui.drag != Drag::Box) LayOut(ui);  // (a box under the hand moves with it alone)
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
    // A box off its ports: its own right-click menu (its name, its place), and
    // for a sound box its own tooltip too. (Only the key is kept: a change below
    // reads the router again and makes the boxes anew.)
    const bool onBox = !onPort && !hoverBox.empty();
    bool onSoundBox = false;
    if (onBox)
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
    if (hovered && off && ((ImGui::IsMouseClicked(ImGuiMouseButton_Right) && !onBox) ||
                           (ImGui::IsMouseClicked(ImGuiMouseButton_Left) && (onPort || hoverCable >= 0)))) {
        ui.message = kOffNoEdit;  // (boxes still move and take a name, the view still pans and zooms)
    } else if (hovered && !off && ImGui::IsMouseClicked(ImGuiMouseButton_Right)) {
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
        } else if (!hoverBox.empty() && !ctrl && ImGui::IsMouseDoubleClicked(ImGuiMouseButton_Left)) {
            // A double-click on a box, off its ports: its name becomes a field to
            // type its own name in (owner, 2026-12-23). "Back to its own place",
            // which a double-click on the title was (owner, 2026-12-22), is in the
            // box's right-click menu now.
            StartRename(ui, hoverBox);
        } else if (!hoverBox.empty()) {
            ui.drag = Drag::Box;
            ui.dragBox = hoverBox;
            if (const Box* pb = ui.g.Find(hoverBox)) ui.dragBoxFrom = pb->pos;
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
            // Empty space: the hand, or with Ctrl a box (gui_logic.h OnEmptyPress).
            const ar::gui::EmptyPress what = ar::gui::OnEmptyPress(ctrl, io.KeyShift, off);
            if (what == ar::gui::EmptyPress::Hand) {
                ui.drag = Drag::Pan;
                ui.emptyPress = true;  // a click alone clears the choice (when let go, not moved)
            } else {
                if (what == ar::gui::EmptyPress::Box) ClearPicks(ui);
                ui.drag = Drag::Band;
            }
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
    // Only a real drag places a box by hand: a click on its title (to choose it)
    // had kept it where it stood, off its corner for good (laptop test, 2026-12-22).
    if (ui.drag == Drag::Box && ImGui::IsMouseDown(ImGuiMouseButton_Left) && ImGui::IsMouseDragging(ImGuiMouseButton_Left, 3.0f)) {
        for (Box& b : ui.g.boxes)
            if (b.key == ui.dragBox) {
                const ImVec2 d = ImGui::GetMouseDragDelta(ImGuiMouseButton_Left, 0.0f);
                b.pos = ImVec2(ui.dragBoxFrom.x + d.x / v.scale, ui.dragBoxFrom.y + d.y / v.scale);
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
    // A right-click that did not move: the menu of the cable, port or box under it.
    // Off, a box still has its own (its name, its place): cables and ports have
    // none, and no line was begun.
    const bool boxMenuOff = hovered && off && onBox && ImGui::IsMouseReleased(ImGuiMouseButton_Right);
    if (boxMenuOff ||
        (ui.rightDown && ImGui::IsMouseReleased(ImGuiMouseButton_Right) && !ui.moved && (hoverCable >= 0 || onPort || onBox))) {
        ui.menuCable = hoverCable;
        ui.menuOnPort = onPort;
        ui.menuPort = hoverPort;
        ui.menuBox = onBox ? hoverBox : std::string();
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
        if (ui.drag == Drag::Pan && ui.emptyPress && !ui.moved) ClearPicks(ui);
        ui.emptyPress = false;
        ui.multiDrag = false;
        if (ui.drag == Drag::Box || ui.drag == Drag::Pan) SaveIni();
        ui.drag = Drag::None;
    }
    // The hand: open over the empty space, closed while the view moves.
    g_hand = ar::gui::HandCursor(ui.drag == Drag::Pan,
                                 hovered && ui.drag == Drag::None && !onPort && hoverBox.empty() && hoverCable < 0, io.KeyCtrl);

    // --- Cables, under the boxes, in ink: faint when quiet, stronger with sound;
    // the chosen one drawn last, thick.
    const float lineW = std::max(1.2f, 1.7f * v.scale);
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
                  U32(t.lit, hot ? 0.95f : (sound ? 0.7f : 0.42f)), hot ? lineW * 1.6f : lineW);
    }
    for (const Cable& c : ui.g.cables) {
        if (!InMulti(ui, c)) continue;
        const Box* sb = ui.g.Find(c.from.box);
        const Box* db = ui.g.Find(c.to.box);
        if (sb && db) DrawCurve(dl, v, PortAnchor(*sb, true, c.from.ch), PortAnchor(*db, false, c.to.ch), U32(t.lit), lineW * 2.2f);
    }
    if (ui.cable >= 0) {
        const Cable& c = ui.g.cables[ui.cable];
        const Box* sb = ui.g.Find(c.from.box);
        const Box* db = ui.g.Find(c.to.box);
        if (sb && db) DrawCurve(dl, v, PortAnchor(*sb, true, c.from.ch), PortAnchor(*db, false, c.to.ch), U32(t.lit), lineW * 2.2f);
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
        dl->AddRectFilled(a, z, U32(t.block), 5.0f * v.scale);
        dl->AddRect(a, z, U32(picked ? t.line : t.muted), 5.0f * v.scale, 0, picked ? 2.0f : 1.0f);
        std::string title = BoxName(b);  // (the user's own name for it, when it has one)
        if (picked && ui.pickedBoxes.size() == 2) title = (ui.pickedBoxes[0] == b.key ? "1: " : "2: ") + title;
        dl->PushClipRect(a, ImVec2(z.x - 4.0f * v.scale, z.y), true);
        dl->AddText(ui.bold ? ui.bold : font, 13.5f * v.scale, ImVec2(a.x + 8.0f * v.scale, a.y + 4.0f * v.scale), U32(t.big),
                    title.c_str());
        // Under the title, in small capitals, what it is (as the picture of 2026-12-22).
        {
            char kind[64];
            if (b.devIn) std::snprintf(kind, sizeof kind, "%zu channel%s in", b.outCh.size(), b.outCh.size() == 1 ? "" : "s");
            else if (b.devOut) std::snprintf(kind, sizeof kind, "%zu channel%s out", b.inCh.size(), b.inCh.size() == 1 ? "" : "s");
            else if (b.sound) std::snprintf(kind, sizeof kind, "Sound from Windows");
            else std::snprintf(kind, sizeof kind, "%zu in \xC2\xB7 %zu out", b.inCh.size(), b.outCh.size());
            const float kpx = 7.5f * v.scale;
            DrawCaps(dl, ImVec2(a.x + 8.0f * v.scale, a.y + 20.0f * v.scale), U32(t.hint), Upper(kind), kpx, kpx * 0.14f);
        }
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
                if (on || hot) dl->AddRectFilled(sa, sz, on ? U32(t.accent) : U32(t.hover), 3.0f * v.scale);
                dl->AddRect(sa, sz, U32(on ? t.accent : sound ? t.lit : t.muted), 3.0f * v.scale);
                const std::string name = PortName(b, send, c);
                const ImVec2 ts = font->CalcTextSizeA(fontPx, FLT_MAX, 0.0f, name.c_str());
                const float tx = send ? sz.x - ts.x - 5.0f * v.scale : sa.x + 5.0f * v.scale;
                dl->AddText(font, fontPx, ImVec2(tx, sa.y + (sz.y - sa.y - ts.y) * 0.5f),
                            on ? U32(t.onAccent) : U32(sound ? t.lit : t.label), name.c_str());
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
        dl->AddRectFilled(a, z, U32(t.lit, 0.06f), 3.0f);
        dl->AddRect(a, z, U32(t.lit, 0.8f), 3.0f, 0, 1.0f);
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
        // A box with a name of the user's own says its real name first (owner,
        // 2026-12-23): Shown as "Mixer". Its real name: Ableton Live 12 Suite.
        const auto renamed = [](const Box& b) {
            return g_names.count(b.key) ? ar::gui::RenamedLine(BoxName(b), b.title) + "\n" : std::string();
        };
        if (onPort) {
            const Box* b = ui.g.Find(hoverPort.box);
            int n = 0;
            for (const Cable& c : ui.g.cables) n += (hoverPort.send ? c.from == hoverPort : c.to == hoverPort) ? 1 : 0;
            ImGui::SetTooltip("%s  %s\n%d cable%s. Drag from here to a port on the other side to connect,\n"
                              "or press it (Ctrl adds more; or draw a box around several) and then Connect.",
                              b ? BoxName(*b).c_str() : "", b ? PortName(*b, hoverPort.send, hoverPort.ch).c_str() : "", n,
                              n == 1 ? "" : "s");
        } else if (const Box* sb = onSoundBox ? ui.g.Find(hoverBox) : nullptr) {
            // The one thing to know is said where the box is (owner, 2026-12-12).
            // (By the app's own name: Windows' Volume mixer lists it so.)
            const std::string name = SoundName(sb->app);
            ImGui::SetTooltip("%s%s's own sound from Windows. %s\n%s\n%s\n"
                              "Drag to move the box; double-click it to give it a name of your own.\n"
                              "Right-click it for the Volume mixer, to remove it, to take that name away again,\n"
                              "or to put the box back in its own place.",
                              renamed(*sb).c_str(), name.c_str(), ar::gui::SoundStateLong(sb->state).c_str(),
                              ar::gui::SoundAlsoPlays(name).c_str(), ar::gui::SoundOnlyHere(name).c_str());
        } else if (const Box* tb = onTitle ? ui.g.Find(hoverBox) : nullptr; tb && (tb->devIn || tb->devOut)) {
            ImGui::SetTooltip("%s%s keeps to the middle of the window's %s side until you drag it: then it stays where you put it.\n"
                              "Double-click the box to give it a name of your own. Right-click it to take that name away\n"
                              "again, or to put the box back in its own place.\n"
                              "Press it, then Ctrl+press another box and Connect: the first one's outputs go into\n"
                              "the second one's inputs, channel by channel.",
                              renamed(*tb).c_str(), BoxName(*tb).c_str(), tb->devIn ? "left" : "right");
        } else if (tb) {
            ImGui::SetTooltip("%sDrag to move the box; double-click it to give it a name of your own.\n"
                              "Right-click it to take that name away again, or to put the box back in its own place.\n"
                              "Press it, then Ctrl+press another box and Connect: the first one's outputs go into\n"
                              "the second one's inputs, channel by channel.",
                              renamed(*tb).c_str());
        } else if (hoverCable >= 0 && hoverCable < static_cast<int>(ui.g.cables.size()) &&
                   ui.g.cables[hoverCable].route < static_cast<int>(ui.s.routes.size())) {
            // (Checked: a change earlier in this frame read the router again.)
            const Cable& c = ui.g.cables[hoverCable];
            ImGui::SetTooltip("%s\nPress to choose it: it is drawn thick, and its level is at the bottom.",
                              ui.s.routes[c.route].text().c_str());
        }
    }
    if (ui.g.boxes.empty())
        dl->AddText(ImVec2(v.origin.x + 20, v.origin.y + 20), U32(t.hint), "No device and no apps yet.");

    // (The faint look of "off" ends here: a box's menu and its name's field,
    // which work while off too, are drawn as any other.)
    ImGui::PopStyleVar();

    // --- The right-click menu
    if (ImGui::BeginPopup("canvas menu")) {
        if (ImGui::IsKeyPressed(ImGuiKey_Escape, false)) ImGui::CloseCurrentPopup();  // (Escape closes a menu too: laptop, 2026-12-12)
        const Box* menuBox = ui.menuBox.empty() ? nullptr : ui.g.Find(ui.menuBox);
        if (!ui.menuBox.empty()) {
            // A box, pressed off its ports (gone meanwhile: nothing to do but close):
            // its name and its place (owner, 2026-12-23), and a sound box's own items.
            if (menuBox) {
                const Box b = *menuBox;  // (a copy: Remove reads the router again and makes the boxes anew)
                const bool named = g_names.count(b.key) > 0;
                ImGui::TextColored(Col(t.lit), "%s", BoxName(b).c_str());
                if (named) ImGui::TextColored(Col(t.hint), "Its real name: %s", b.title.c_str());
                if (b.sound) ImGui::TextColored(Col(t.hint), "%s", ar::gui::SoundStateLong(b.state).c_str());
                ImGui::Separator();
                if (ImGui::MenuItem("Rename...")) StartRename(ui, b.key);
                ImGui::SetItemTooltip("Give this box a name of your own (a double-click on the box does the same).\n"
                                      "Only the window shows it: cables, presets and the Log are as before.");
                if (named) {
                    if (ImGui::MenuItem("Use its real name")) {
                        g_names.erase(b.key);
                        SaveIni();
                        ui.message = ar::gui::RenameMessage(std::string(), b.title);
                    }
                    ImGui::SetItemTooltip("Show \"%s\" on this box again.", b.title.c_str());
                }
                // (A double-click on the title before: owner, 2026-12-22, a box dragged far
                // away had no way back.)
                if (g_saved.count(b.key)) {
                    if (ImGui::MenuItem("Back to its own place")) {
                        g_saved.erase(b.key);
                        SaveIni();
                        ui.message = "The box is back in its own place.";
                    }
                    ImGui::SetItemTooltip("Where the window puts it by itself: you placed this box by hand.");
                }
                if (b.sound) {
                    ImGui::Separator();
                    SoundMenuItems(ui, b);
                }
            } else {
                ImGui::CloseCurrentPopup();
            }
        } else if (!ui.menuOnPort && !ui.multi.empty() && ui.menuCable >= 0 && ui.menuCable < static_cast<int>(ui.g.cables.size()) &&
                   InMulti(ui, ui.g.cables[ui.menuCable])) {
            ImGui::TextColored(Col(t.lit), "%zu chosen cables", ui.multi.size());
            ImGui::Separator();
            const std::string label = "Disconnect all " + std::to_string(ui.multi.size());
            if (ImGui::MenuItem(label.c_str(), "Delete")) DisconnectCables(ui, PlannedDisconnections(ui));
            const std::string link = "Link these " + std::to_string(ui.multi.size()) + " cables";
            if (ImGui::MenuItem(link.c_str(), nullptr, false, ui.multi.size() >= 2)) LinkCables(ui, MultiCables(ui));
            ImGui::SetItemTooltip("One more level for all of them, at the bottom beside Save preset: it moves them together.\n"
                                  "Each cable keeps its own level as well.");
        } else if (!ui.menuOnPort && ui.cable >= 0 && ui.cable < static_cast<int>(ui.g.cables.size())) {
            const Cable c = ui.g.cables[ui.cable];
            const Box* sb = ui.g.Find(c.from.box);
            const Box* db = ui.g.Find(c.to.box);
            ImGui::TextColored(Col(t.lit), "%s %s  \xE2\x86\x92  %s %s", sb ? BoxName(*sb).c_str() : "",
                               sb ? PortName(*sb, true, c.from.ch).c_str() : "", db ? BoxName(*db).c_str() : "",
                               db ? PortName(*db, false, c.to.ch).c_str() : "");
            ImGui::Separator();
            if (ImGui::MenuItem("Disconnect", "Delete")) DisconnectCables(ui, {c});
            const int li = ar::gui::LinkOf(g_links, ar::gui::CableKey(ui.g.boxes, c));
            if (li >= 0) {
                const std::string un = "Unlink Link " + std::to_string(li + 1);
                if (ImGui::MenuItem(un.c_str())) Unlink(ui, static_cast<size_t>(li));
                ImGui::SetItemTooltip("End the link: each of its cables keeps the level it plays at.");
            }
        } else if (ui.menuOnPort && ui.picked.count(ui.menuPort) && ui.picked.size() > 1) {
            const std::vector<Cable> theirs = PlannedDisconnections(ui);
            ImGui::TextColored(Col(t.lit), "%zu chosen ports", ui.picked.size());
            ImGui::Separator();
            const std::string label = "Disconnect their cables (" + std::to_string(theirs.size()) + ")";
            if (ImGui::MenuItem(label.c_str(), "Delete", false, !theirs.empty())) DisconnectCables(ui, theirs);
            const auto conn = PlannedConnections(ui);
            const std::string clabel = "Connect them (" + std::to_string(conn.size()) + ")";
            if (ImGui::MenuItem(clabel.c_str(), nullptr, false, !conn.empty())) ConnectPairs(ui, conn);
            const std::string llabel = "Link their cables (" + std::to_string(theirs.size()) + ")";
            if (ImGui::MenuItem(llabel.c_str(), nullptr, false, theirs.size() >= 2)) LinkCables(ui, theirs);
            ImGui::SetItemTooltip("One more level for all of them, at the bottom beside Save preset: it moves them together.\n"
                                  "Each cable keeps its own level as well.");
        } else if (ui.menuOnPort) {
            std::vector<Cable> mine;
            for (const Cable& c : ui.g.cables)
                if (ui.menuPort.send ? c.from == ui.menuPort : c.to == ui.menuPort) mine.push_back(c);
            const Box* b = ui.g.Find(ui.menuPort.box);
            const Box soundBox = b && b->sound ? *b : Box();  // (a copy: a disconnect makes the boxes anew)
            ImGui::TextColored(Col(t.lit), "%s %s", b ? BoxName(*b).c_str() : "",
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

    // --- A box's name being typed (owner, 2026-12-23): a field in the place of
    // its title, holding the name it shows, all of it chosen. Enter keeps what
    // is typed, and so does a click anywhere else; Escape leaves the name as it
    // was. It is a menu of its own to Dear ImGui, so while it has the caret no
    // key reaches the cables (Keys) and no press begins a drag: the cables'
    // area is not under the mouse then. The router is read on as ever (the
    // level's box stops that: audit of 1.2.0, GUI-6).
    if (ui.renameOpen) ImGui::OpenPopup("box name");
    if (!ui.renameBox.empty()) {
        const float fontPxBase = std::max(13.5f * g_zoom, 13.0f);  // the title's size; never too small to read
        const ImVec2 pad(6.0f * ui.dpi, 3.0f * ui.dpi);
        // As wide as the title's room in the box; zoomed far out, still wide enough to type in.
        const float w = std::max((kBoxW - 16.0f) * v.scale + 2.0f * pad.x, 150.0f * ui.dpi);
        const float h = fontPxBase * ui.dpi + 2.0f * pad.y;
        if (const Box* rb = ui.g.Find(ui.renameBox)) {
            const ImVec2 a = v.ToScreen(rb->pos);
            ui.renameAt = ImVec2(a.x + 8.0f * v.scale - pad.x, a.y + 4.0f * v.scale - pad.y);
        }
        // Within the cables' area, also when the box's title is out of sight
        // (a tall box double-clicked near its bottom).
        const ImVec2 lo = v.origin, hi(v.origin.x + ui.canvasSize.x, v.origin.y + ui.canvasSize.y);
        ImGui::SetNextWindowPos(ImVec2(std::floor(std::clamp(ui.renameAt.x, lo.x, std::max(lo.x, hi.x - w))),
                                       std::floor(std::clamp(ui.renameAt.y, lo.y, std::max(lo.y, hi.y - h)))));
        ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(0.0f, 0.0f));
        ImGui::PushStyleVar(ImGuiStyleVar_WindowMinSize, ImVec2(1.0f, 1.0f));
        ImGui::PushStyleVar(ImGuiStyleVar_PopupBorderSize, 0.0f);
        const bool open = ImGui::BeginPopup("box name", ImGuiWindowFlags_NoMove);
        ImGui::PopStyleVar(3);
        if (open) {
            ImGui::PushFont(ui.bold, fontPxBase);
            ImGui::PushStyleVar(ImGuiStyleVar_FramePadding, pad);
            ImGui::SetNextItemWidth(w);
            if (ImGui::IsWindowAppearing()) ImGui::SetKeyboardFocusHere();
            const bool enter = ImGui::InputText("##boxname", ui.renameText, sizeof ui.renameText,
                                                ImGuiInputTextFlags_EnterReturnsTrue | ImGuiInputTextFlags_AutoSelectAll |
                                                    ImGuiInputTextFlags_CallbackEdit | ImGuiInputTextFlags_CallbackCharFilter,
                                                LimitBoxName);
            ImGui::PopStyleVar();
            ImGui::PopFont();
            if (ImGui::IsKeyPressed(ImGuiKey_Escape, false)) {
                ui.renameBox.clear();  // (the name as it was)
                ImGui::CloseCurrentPopup();
            } else if (enter) {
                KeepRename(ui);
                ImGui::CloseCurrentPopup();
            }
            ImGui::EndPopup();
        } else if (!ui.renameOpen) {
            KeepRename(ui);  // (closed by a click elsewhere: kept)
        }
    }
    ui.renameOpen = false;
    ImGui::EndChild();
}

// Fits every box in the canvas.
void FitToWindow(Ui& ui, ImVec2 canvas) {
    if (ui.g.boxes.empty() || canvas.x <= 0.0f || canvas.y <= 0.0f) return;
    // As the window lays them out (gui_logic.h FitView; laptop test of 1.2.0, 2026-12-22:
    // it fitted the device boxes at the window's sides too, and never zoomed in).
    const ar::gui::Fit f = ar::gui::FitView(LayBoxes(ui), canvas.x, canvas.y, ui.dpi, 80.0f, 24.0f, 12.0f);
    g_zoom = f.zoom;
    g_pan = ImVec2(-f.x, -f.y);
    SaveIni();
}

void CenterBoxes(Ui& ui, ImVec2 canvas) {
    if (ui.g.boxes.empty() || canvas.x <= 0.0f || canvas.y <= 0.0f) return;
    const ar::gui::ViewAt v = ar::gui::CenterView(LayBoxes(ui), canvas.x, canvas.y, g_zoom, ui.dpi, {-g_pan.x, -g_pan.y});
    g_pan = ImVec2(-v.x, -v.y);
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
            // (Windows asks only when Hovercraft Audio runs as the user, not as
            // administrator: audit of 1.2.0, UPD-5. It said "when Windows asks".)
            ImGui::TextWrapped("%s It installs Hovercraft Audio %s keeping every cable, preset and "
                               "setting, and starts it again; this window closes meanwhile.",
                               ar::gui::kUpdateIfAsked, u.latest.c_str());
        } else if (u.job == "error") {
            ImGui::PushStyleColor(ImGuiCol_Text, Col(Red()));
            ImGui::TextWrapped("The update did not go through: %s", u.error.c_str());
            ImGui::PopStyleColor();
            ImGui::Spacing();
        }
        if (!u.Busy()) {
            if (u.behind > 0) {
                ImGui::TextColored(Col(t.lit), "Hovercraft Audio %s is out.", u.latest.c_str());
                if (u.canInstall) {
                    ImGui::TextWrapped("Update downloads its setup (%.1f MB), checks its fingerprint, and installs it "
                                       "keeping every cable, preset and setting. %s Apps on "
                                       "Hovercraft Audio are silent for a few seconds while it restarts, then play on; "
                                       "they get the new driver when they are started again.",
                                       u.size / 1048576.0, ar::gui::kUpdateMayAsk);
                    if (Pill(u.job == "error" ? "Try again" : "Update now", true, "Download the new version and install it.")) {
                        // The router starts the setup: its window, and Windows' question if it asks, may come to the front.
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

// The Update button at the top right: it blinks while a new version is out
// that has not been looked at yet.
void UpdateButton(Ui& ui, const std::string& label) {
    const UpdateInfo& u = ui.s.update;
    const bool blink = u.behind > 0 && !u.seen && !u.Busy() && std::fmod(ImGui::GetTime(), 1.2) < 0.6;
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

// Our pages (owner, 2026-12-20): the video plays on our own site, not on YouTube.
const char kWebsiteUrl[] = "https://hovercraftaudio.com/";
const char kVideoUrl[] = "https://hovercraftaudio.com/devices/hovercraft-audio/#video";
const char kChannelUrl[] = "https://www.youtube.com/@Samzpaul121";
const char kPrivacyUrl[] = "https://hovercraftaudio.com/privacy/";
const char kContactMail[] = "contact@hovercraftaudio.com";

// Opens a page (or the mail program) in the browser; when it does not open, says where it is.
void OpenLink(Ui& ui, const std::string& url, const std::string& what) {
    if (reinterpret_cast<INT_PTR>(ShellExecuteW(nullptr, L"open", Wide(url).c_str(), nullptr, nullptr, SW_SHOWNORMAL)) <= 32)
        ui.message = "It did not open: " + what + " is at " + (url.rfind("mailto:", 0) == 0 ? url.substr(7) : url) + ".";
}

void OpenSourcePage(Ui& ui) { OpenLink(ui, kSourceUrl, "the source code"); }

// The program's icon, drawn in About (owner, 2026-12-20): made once from the
// icon in the program, again after a device loss (DestroyDevice lets it go).
extern ID3D11Device* g_dev;
ID3D11ShaderResourceView* g_logo = nullptr;
int g_logoPx = 0;

ID3D11ShaderResourceView* Logo(int px) {
    if (g_logo && g_logoPx == px) return g_logo;
    if (g_logo) g_logo->Release();
    g_logo = nullptr;
    g_logoPx = px;
    if (!g_dev) return nullptr;
    HICON icon = static_cast<HICON>(LoadImageW(GetModuleHandleW(nullptr), MAKEINTRESOURCEW(1), IMAGE_ICON, px, px, LR_DEFAULTCOLOR));
    if (!icon) return nullptr;
    ICONINFO ii{};
    std::vector<unsigned char> px4(static_cast<size_t>(px) * px * 4);
    bool ok = false;
    if (GetIconInfo(icon, &ii) && ii.hbmColor) {
        BITMAPINFO bi{};
        bi.bmiHeader.biSize = sizeof bi.bmiHeader;
        bi.bmiHeader.biWidth = px;
        bi.bmiHeader.biHeight = -px;  // top-down
        bi.bmiHeader.biPlanes = 1;
        bi.bmiHeader.biBitCount = 32;
        bi.bmiHeader.biCompression = BI_RGB;
        HDC dc = GetDC(nullptr);
        ok = GetDIBits(dc, ii.hbmColor, 0, static_cast<UINT>(px), px4.data(), &bi, DIB_RGB_COLORS) == px;
        ReleaseDC(nullptr, dc);
        for (size_t i = 0; i + 3 < px4.size(); i += 4) std::swap(px4[i], px4[i + 2]);  // BGRA -> RGBA
    }
    if (ii.hbmColor) DeleteObject(ii.hbmColor);
    if (ii.hbmMask) DeleteObject(ii.hbmMask);
    DestroyIcon(icon);
    if (!ok) return nullptr;
    D3D11_TEXTURE2D_DESC d{};
    d.Width = d.Height = static_cast<UINT>(px);
    d.MipLevels = d.ArraySize = 1;
    d.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
    d.SampleDesc.Count = 1;
    d.Usage = D3D11_USAGE_DEFAULT;
    d.BindFlags = D3D11_BIND_SHADER_RESOURCE;
    D3D11_SUBRESOURCE_DATA init{px4.data(), static_cast<UINT>(px) * 4, 0};
    ID3D11Texture2D* tex = nullptr;
    if (FAILED(g_dev->CreateTexture2D(&d, &init, &tex))) return nullptr;
    g_dev->CreateShaderResourceView(tex, nullptr, &g_logo);
    tex->Release();
    return g_logo;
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
    const float logo = std::round(64.0f * ui.dpi);
    if (ID3D11ShaderResourceView* l = Logo(static_cast<int>(logo))) {
        ImGui::Image(reinterpret_cast<ImTextureID>(l), ImVec2(logo, logo));
        ImGui::SameLine(0, 14.0f * ui.dpi);
    }
    ImGui::BeginGroup();
    ImGui::PushFont(ui.bold, 20.0f);
    ImGui::TextColored(Col(t.big), "Hovercraft Audio %s", AR_VERSION_TEXT);
    ImGui::PopFont();
    ImGui::TextColored(Col(t.lit), "Made by Samz Paul");
    ImGui::EndGroup();
    ImGui::TextWrapped("A free ASIO driver and audio router for Windows: several apps on one sound device at once, "
                       "and cables to send any channel anywhere.");
    if (Pill("Website", false, kWebsiteUrl)) OpenLink(ui, kWebsiteUrl, "the website");
    ImGui::SameLine();
    if (Pill("Video", false, "How it works, a short video on our website.")) OpenLink(ui, kVideoUrl, "the video");
    ImGui::SameLine();
    if (Pill("YouTube", false, "Samz Paul's YouTube channel: videos of Hovercraft Audio with other apps.")) OpenLink(ui, kChannelUrl, "the channel");
    ImGui::SameLine();
    if (Pill("Privacy", false, "The privacy policy, on our website: your sound stays on your PC, and the only thing sent is the update check."))
        OpenLink(ui, kPrivacyUrl, "the privacy page");
    ImGui::SameLine();
    if (Pill("Contact", false, "Write to contact@hovercraftaudio.com: questions, bugs, ideas.")) OpenLink(ui, std::string("mailto:") + kContactMail, "the address");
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
    // (Inside every program and the driver, which are linked statically: named
    // here too, their notices with the program, audit of 1.2.0, BLD-11.)
    ImGui::TextWrapped("The mingw-w64 runtime (the mingw-w64 project's own permissive licences) and LLVM's runtime libraries "
                       "libc++, libc++abi, libunwind and compiler-rt (Apache License 2.0 with LLVM Exceptions), which are "
                       "inside each program: their notices are in THIRD-PARTY.md, with the program.");
    ImGui::TextWrapped("Steinberg ASIO SDK 2.3.4 (the driver), under its GPL version 3 option.");
    ImGui::TextColored(Col(t.hint), "ASIO is a registered trademark of Steinberg Media Technologies GmbH.");
    ImGui::Spacing();
    ImGui::TextColored(Col(t.label), "The MIT licence of Dear ImGui and the fonts above");
    ImGui::PushStyleColor(ImGuiCol_Border, Col(t.muted));
    ImGui::BeginChild("##mit", ImVec2(w, 150.0f * ui.dpi), ImGuiChildFlags_Borders);
    ImGui::PopStyleColor();
    ImGui::PushTextWrapPos(0.0f);
    ImGui::TextColored(Col(t.hint), "%s", kMitNotice);
    ImGui::PopTextWrapPos();
    ImGui::EndChild();
    ImGui::PopTextWrapPos();
    ImGui::EndPopup();
}

// The round button at the top right, as on the website: a sun to the light look,
// a moon to the dark one.
bool LookButton() {
    const Theme& t = T();
    const float d = ImGui::GetFrameHeight();
    const bool pressed = ImGui::InvisibleButton("##look", ImVec2(d, d));
    const bool hover = ImGui::IsItemHovered();
    const ImVec2 a = ImGui::GetItemRectMin();
    const ImVec2 c(a.x + d * 0.5f, a.y + d * 0.5f);
    ImDrawList* dl = ImGui::GetWindowDrawList();
    if (hover) dl->AddCircleFilled(c, d * 0.5f, U32(t.hover));
    dl->AddCircle(c, d * 0.5f - 0.75f * g_dpi, U32(t.line), 0, 1.5f * g_dpi);
    const ImU32 ink = U32(t.text);
    if (t.dark) {
        const float r = d * 0.13f;
        dl->AddCircle(c, r, ink, 0, 1.5f * g_dpi);
        for (int i = 0; i < 8; ++i) {
            const float ang = static_cast<float>(i) * 0.7853982f;
            const ImVec2 u(std::cos(ang), std::sin(ang));
            dl->AddLine(ImVec2(c.x + u.x * r * 1.65f, c.y + u.y * r * 1.65f), ImVec2(c.x + u.x * r * 2.35f, c.y + u.y * r * 2.35f), ink,
                        1.5f * g_dpi);
        }
    } else {
        const float r = d * 0.23f;
        dl->AddCircleFilled(c, r, ink);
        dl->AddCircleFilled(ImVec2(c.x + r * 0.55f, c.y - r * 0.45f), r * 0.82f, U32(hover ? t.hover : t.bg));
    }
    ImGui::SetItemTooltip(t.dark ? "The light look (as the website's light mode)." : "The dark look (as the website's dark mode).");
    return pressed;
}

// A tab, as the website's menu: capitals, a line under the one open.
bool NavTab(const char* label, bool open, const unsigned* colour, const char* tip) {
    const Theme& t = T();
    const std::string s = Upper(Shown(label));
    const float px = 14.0f * g_dpi, sp = px * 0.1f;
    const ImVec2 size(CapsW(s, px, sp), ImGui::GetFrameHeight());
    const bool pressed = ImGui::InvisibleButton(label, size);
    const bool hover = ImGui::IsItemHovered();
    const ImVec2 a = ImGui::GetItemRectMin(), z = ImGui::GetItemRectMax();
    ImDrawList* dl = ImGui::GetWindowDrawList();
    const float ty = std::floor(a.y + (size.y - px) * 0.5f) - 1.0f;
    DrawCaps(dl, ImVec2(a.x, ty), U32(colour ? *colour : open || hover ? t.text : t.label), s, px, sp);
    if (open || hover) {
        const float ly = std::floor(ty + px + 6.0f * g_dpi);
        dl->AddLine(ImVec2(a.x, ly), ImVec2(z.x, ly), U32(open ? t.text : t.muted), 1.5f * g_dpi);
    }
    if (tip) ImGui::SetItemTooltip("%s", tip);
    return pressed;
}

// Items of one row, each in the middle of the row's height; what does not fit
// goes on a row of its own under it (a narrow window).
struct RowFlow {
    float x0, y, h, maxX;
    bool first = true;
    RowFlow(float rowH) : h(rowH) {
        x0 = ImGui::GetCursorPosX();
        y = ImGui::GetCursorPosY();
        maxX = x0 + ImGui::GetContentRegionAvail().x;
    }
    void Place(float w, float ih, float gap) {
        if (first) {
            first = false;
        } else {
            ImGui::SameLine(0.0f, gap);
            if (ImGui::GetCursorPosX() + w > maxX) {
                y += h;
                ImGui::SetCursorPosX(x0);
            }
        }
        ImGui::SetCursorPosY(y + std::floor((h - ih) * 0.5f));
    }
    // At the row's right end (or the next row's, when it does not fit).
    void PlaceRight(float w, float ih, float gap) {
        ImGui::SameLine(0.0f, gap);
        if (ImGui::GetCursorPosX() + w > maxX) y += h;
        ImGui::SetCursorPosX(std::max(x0, maxX - w));
        ImGui::SetCursorPosY(y + std::floor((h - ih) * 0.5f));
    }
    // The next item right after the last one, on the same row (Dear ImGui's
    // SameLine alone goes back to the row's first line when the row wrapped).
    void Next(float ih, float gap) {
        ImGui::SameLine(0.0f, gap);
        ImGui::SetCursorPosY(y + std::floor((h - ih) * 0.5f));
    }
    void End() {
        ImGui::SetCursorPos(ImVec2(x0, y + h));
        ImGui::Dummy(ImVec2(0.0f, 0.0f));
    }
};

std::string UpdateLabel(const Ui& ui) {
    const UpdateInfo& u = ui.s.update;
    std::string label = "Update";
    if (u.job == "downloading") label = "Updating " + std::to_string(u.percent) + "%";
    else if (u.Busy()) label = "Updating...";
    else if (u.behind > 0) label = u.seen ? "Update*" : "Update to " + u.latest;
    return label + "###update";
}

// The top row, as the website's (the picture of 2026-12-22): the craft and the
// name, the version, the tabs, and at the right the look, Update and About.
void Header(Ui& ui) {
    const Theme& t = T();
    ImDrawList* dl = ImGui::GetWindowDrawList();
    const float dpi = ui.dpi;
    RowFlow row(46.0f * dpi);
    const float craftH = 30.0f * dpi;
    row.Place(craftH * 1.32f, craftH, 0.0f);
    ImGui::Dummy(ImVec2(craftH * 1.32f, craftH));
    DrawCraft(dl, ImGui::GetItemRectMin(), craftH, U32(t.big));
    ImGui::PushFont(ui.bold, 21.0f);
    const float nameW = TextW("Hovercraft Audio");
    row.Place(nameW, ImGui::GetFontSize(), 12.0f * dpi);
    ImGui::TextColored(Col(t.big), "Hovercraft Audio");
    ImGui::PopFont();
    // Its version, small (owner, 2026-12-12): which one a user has, at a look.
    {
        const std::string running = ui.s.up ? ui.s.update.version : std::string();
        const std::string ver = Upper(ar::gui::VersionLabel(AR_VERSION_TEXT, running));
        const float px = 11.0f * dpi, sp = px * 0.12f, padX = 9.0f * dpi, h = 22.0f * dpi;
        const float w = CapsW(ver, px, sp) + 2.0f * padX;
        row.Place(w, h, 12.0f * dpi);
        ImGui::Dummy(ImVec2(w, h));
        const ImVec2 a = ImGui::GetItemRectMin(), z = ImGui::GetItemRectMax();
        dl->AddRect(a, z, U32(t.muted), h * 0.5f, 0, 1.0f);
        DrawCaps(dl, ImVec2(a.x + padX, std::floor(a.y + (h - px) * 0.5f) - 1.0f), U32(t.label), ver, px, sp);
        ImGui::SetItemTooltip("%s", ar::gui::VersionTip(AR_VERSION_TEXT, running).c_str());
    }
#if !(defined(AR_RELEASE) && AR_RELEASE)
    row.Place(TextW("(dev)"), ImGui::GetFontSize(), 8.0f * dpi);
    ImGui::TextColored(Col(t.hint), "(dev)");
#endif
    // The tabs. New warnings or problems show on the Log's own: red with a
    // problem among them, amber for warnings only (a device only unplugged).
    const float tabGap = 30.0f * dpi;
    const std::string logLabel =
        ui.newProblems ? "Log (" + std::to_string(ui.newProblems) + " new)###log" : std::string("Log###log");
    const unsigned logColour = ui.newErrors ? Red() : Amber();
    const float tabPx = 14.0f * dpi;
    float tabsW = 0.0f;
    for (const char* l : {"Cables", "Settings"}) tabsW += CapsW(Upper(l), tabPx, tabPx * 0.1f) + tabGap;
    tabsW += CapsW(Upper(Shown(logLabel.c_str())), tabPx, tabPx * 0.1f);
    row.Place(tabsW, ImGui::GetFrameHeight(), 44.0f * dpi);
    if (NavTab("Cables", ui.tab == 0, nullptr, "The cables between the apps and the device.")) ui.tab = 0;
    row.Next(ImGui::GetFrameHeight(), tabGap);
    if (NavTab("Settings", ui.tab == 1, nullptr, "Sample rate, buffer, microphone, Start with Windows.")) ui.tab = 1;
    row.Next(ImGui::GetFrameHeight(), tabGap);
    if (NavTab(logLabel.c_str(), ui.tab == 2, ui.newProblems ? &logColour : nullptr,
               "What the router did; problems in red, with what to do about them."))
        ui.tab = 2;
    // At the right: the look, Update (while on) and About.
    const float gap = 10.0f * dpi;
    const std::string update = UpdateLabel(ui);
    const float rightW = ImGui::GetFrameHeight() + gap + (ui.s.up ? PillW(update.c_str()) + gap : 0.0f) + PillW("About");
    row.PlaceRight(rightW, ImGui::GetFrameHeight(), 24.0f * dpi);
    if (LookButton()) {
        g_look = t.dark ? 2 : 1;
        g_lookChanged = true;
        SaveIni();
    }
    if (ui.s.up) {
        row.Next(ImGui::GetFrameHeight(), gap);
        UpdateButton(ui, update);
    }
    row.Next(ImGui::GetFrameHeight(), gap);
    if (Pill("About", false, "Who made Hovercraft Audio, the website, a video, contact, its licence, its source code\n"
                             "and the parts it is made with."))
        ImGui::OpenPopup("about");
    AboutPopup(ui);
    row.End();
}

// A line across the whole window, between the top and what is under it.
void RuleAcross() {
    const ImVec2 p = ImGui::GetCursorScreenPos();
    const float x0 = ImGui::GetWindowPos().x, x1 = x0 + ImGui::GetWindowWidth();
    ImGui::GetWindowDrawList()->AddLine(ImVec2(x0, p.y), ImVec2(x1, p.y), U32(T().muted), 1.0f);
    ImGui::Dummy(ImVec2(0.0f, 4.0f * g_dpi));
}

// Under the top row: the cables' buttons (the Cables tab), a line across, and
// the device row with how it runs.
void Toolbar(Ui& ui) {
    const Theme& t = T();
    if (ui.tab == 0) {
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
        ImGui::SameLine();
        if (ImGui::GetContentRegionAvail().x < PillW("Disconnect cables")) ImGui::NewLine();
        if (Pill("Disconnect cables", false, "Take out the chosen cable, or the cables between the chosen ports or boxes.",
                 ui.s.up && !disconnections.empty()))
            DisconnectCables(ui, disconnections);
        SameLineIfFits("Undo");
        if (Pill("Undo", false, "Take back the last change (Ctrl+Z).", ui.s.up && !ui.undo.empty())) Undo(ui);
        SameLineIfFits("Redo");
        if (Pill("Redo", false, "Do again what Undo took back (Ctrl+Y).", ui.s.up && !ui.redo.empty())) Redo(ui);
        Divider();
        AppSoundButton(ui);
        Divider();
        // "Fit to window" was "Center" (owner, 2026-12-22: it fits every box);
        // Center stays as well, for the middle at the same size.
        SameLineIfFits("Center");
        if (Pill("Center", false, "The boxes in the middle of the window, at the same size.")) CenterBoxes(ui, ui.canvasSize);
        SameLineIfFits("Fit to window");
        if (Pill("Fit to window", false, "Every box in the window, as big as it fits.")) FitToWindow(ui, ui.canvasSize);
        SameLineIfFits("Zoom In");
        if (Pill("Zoom In", false, "Bigger (or the mouse wheel).")) g_zoom = std::min(ar::gui::kZoomMax, g_zoom * 1.2f);
        SameLineIfFits("Zoom Out");
        if (Pill("Zoom Out", false, "Smaller (or the mouse wheel).")) g_zoom = std::max(ar::gui::kZoomMin, g_zoom / 1.2f);
        ImGui::Dummy(ImVec2(0.0f, 2.0f * ui.dpi));
    }
    RuleAcross();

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
            ImGui::TextColored(Col(Amber()), "Hovercraft Audio is off: apps on it play straight to %s.",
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
    CapsLabel("Device", t.label);
    ImGui::SameLine(0.0f, 12.0f * ui.dpi);
    // The device under the router: Windows' sound, or any ASIO driver on this PC.
    const std::string chosen = s.kind == "asio" ? s.asio : s.kind == "null" ? "Test clock" : "Windows sound";
    ImGui::SetNextItemWidth(260.0f * ui.dpi);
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
    // (1.2.2: said when Hovercraft Audio has Windows' sound device for itself alone.)
    std::snprintf(info, sizeof info, " %s \xC2\xB7 %d Hz \xC2\xB7 %d frames (%.1f ms)%s", s.device.empty() ? "(none)" : s.device.c_str(),
                  s.rate, s.frames, ms, s.chosen.aloneNow ? " \xC2\xB7 for Hovercraft Audio alone" : "");
    SameLineIfRoom(TextW(info));
    ImGui::AlignTextToFramePadding();
    ImGui::TextColored(Col(t.label), "%s", info);
    if (g_seen.on) g_seen.rateR = ImGui::GetItemRectMax().x;
    // How it runs, at the row's right end: small capitals over each value.
    {
        struct Stat {
            const char* label;
            std::string value;
            unsigned colour;
            std::string tip;
            bool dot;
        };
        char cpu[32], load[32], glitches[32], glitchTip[260];
        std::snprintf(cpu, sizeof cpu, "%.1f %%", s.cpu);
        std::snprintf(load, sizeof load, "%d %%", s.load);
        std::snprintf(glitches, sizeof glitches, "%lld", s.glitchesRecent);
        std::snprintf(glitchTip, sizeof glitchTip,
                      s.running == "asio" ? "Periods the router could not finish in time in the last 10 s (a click). 0 is right.\n"
                                            "%lld since the router started (device changes count too)."
                                          : "Times the device woke the router late in the last 10 s (a possible click). 0 is right.\n"
                                            "%lld since the router started (device changes count too).",
                      s.glitches);
        const Stat stats[] = {
            {"Status", s.streaming ? "Running" : "Stopped", s.streaming ? t.text : Amber(),
             "Whether the router's clock is running on the device.", s.streaming},
            {"CPU", cpu, t.text, "How much of the computer's CPU the router itself uses (all cores together).", false},
            {"Load", load, s.load >= 85 ? Amber() : t.text,
             "How much of one period the slowest cycle of the last second took, waiting for\n"
             "the apps included. Near 100% a click is close: pick a bigger buffer.",
             false},
            {"Glitches", glitches, s.glitchesRecent ? Amber() : t.text, glitchTip, false},
        };
        const float lpx = 10.5f * ui.dpi, lsp = lpx * 0.14f, vpx = 16.0f * ui.dpi, dotW = 14.0f * ui.dpi;
        const float gap = 26.0f * ui.dpi, h = ImGui::GetFrameHeight();
        // (The regular font when Windows has no Segoe UI Semibold: used without
        // looking, the window ended here as soon as the router answered: audit of
        // 1.2.0, GUI-3.)
        ImFont* const valueFont = ui.bold ? ui.bold : ImGui::GetFont();
        float widths[4], total = 0.0f;
        for (int i = 0; i < 4; ++i) {
            const Stat& st = stats[i];
            const float vw = valueFont->CalcTextSizeA(vpx, FLT_MAX, 0.0f, st.value.c_str()).x + (st.dot ? dotW : 0.0f);
            widths[i] = std::max(CapsW(Upper(st.label), lpx, lsp), vw);
            total += widths[i] + (i ? gap : 0.0f);
        }
        ImGui::SameLine(0.0f, 24.0f * ui.dpi);
        const float right = ImGui::GetCursorPosX() + ImGui::GetContentRegionAvail().x;
        if (ImGui::GetContentRegionAvail().x < total) ImGui::NewLine();
        else ImGui::SetCursorPosX(right - total);
        ImDrawList* dl = ImGui::GetWindowDrawList();
        for (int i = 0; i < 4; ++i) {
            const Stat& st = stats[i];
            if (i) ImGui::SameLine(0.0f, gap);
            ImGui::InvisibleButton(st.label, ImVec2(widths[i], h));
            ImGui::SetItemTooltip("%s", st.tip.c_str());
            const ImVec2 a = ImGui::GetItemRectMin();
            const float top = a.y + std::floor((h - (lpx + vpx + 2.0f * ui.dpi)) * 0.5f) - 1.0f;
            DrawCaps(dl, ImVec2(a.x, top), U32(t.label), Upper(st.label), lpx, lsp);
            float vx = a.x;
            const float vy = top + lpx + 2.0f * ui.dpi;
            if (st.dot) {
                const ImVec2 c(a.x + 4.0f * ui.dpi, vy + vpx * 0.55f);
                dl->AddCircleFilled(c, 7.0f * ui.dpi, U32(t.text, 0.14f));
                dl->AddCircleFilled(c, 3.5f * ui.dpi, U32(t.text));
                vx += dotW;
            }
            dl->AddText(valueFont, vpx, ImVec2(vx, vy), U32(st.colour), st.value.c_str());
        }
    }

    // Buffer, sample rate, microphone and Start with Windows are in the
    // Settings tab now (owner, 2026-12-13); this row only says what plays.

    // The chosen ASIO interface cannot start (unplugged, or in use): a short
    // warning on its own line under the row. It stays chosen and comes back by
    // itself; the driver's own words are in the Log. (Owner, 2026-12-11: a
    // passing warning, not an error, and short. In the row it pushed Buffer and
    // Rate out of the window.)
    if (!s.error.empty() && s.kind == "asio") {
        const std::string warn = s.asio + " is not available: playing on Windows sound until it is.";
        ImGui::TextColored(Col(Amber()), "%s", warn.c_str());
        if (g_seen.on) {
            g_seen.warnY = ImGui::GetItemRectMin().y;
            g_seen.warn = warn;
        }
        ImGui::SetItemTooltip("Unplugged, or in use by another program. It stays chosen: Hovercraft Audio goes\n"
                              "back to it by itself as soon as it can start. The details are in the Log.");
    }
    // An app asked for another sample rate (owner, 2026-12-20: FL Studio asked
    // 44100 on a 48000 device and only FL said so): said here, under the row.
    for (const AppInfo& a : s.apps) {
        if (!a.asked || static_cast<int>(a.asked) == s.rate || !s.rate) continue;
        const std::string shown = ar::gui::ShownAppName(a.name);
        ImGui::TextColored(Col(Amber()), "%s", ar::AskedRateLine(shown, a.asked, static_cast<uint32_t>(s.rate)).c_str());
        ImGui::SetItemTooltip("%s", ar::AskedRateHelp(shown, a.asked, static_cast<uint32_t>(s.rate)).c_str());
    }
    // One that asked, was told no and closed the driver (FL Studio): said until it
    // is on the cables (laptop test of 1.1.0, 2026-12-22: FL did not get as far).
    for (const AskInfo& k : s.asks) {
        bool on = false;
        for (const AppInfo& a : s.apps) on = on || a.name == k.app;
        if (on || !s.rate) continue;
        const std::string shown = ar::gui::ShownAppName(k.app);
        ImGui::TextColored(Col(Amber()), "%s", ar::AskedRateLine(shown, k.rate, static_cast<uint32_t>(s.rate)).c_str());
        ImGui::SetItemTooltip("%s\nIt closed Hovercraft Audio's driver, so it plays nothing until then.",
                              ar::AskedRateHelp(shown, k.rate, static_cast<uint32_t>(s.rate)).c_str());
    }
}

// Saves the cables as they are now under `name`, and says how it went.
void SavePreset(Ui& ui, const std::string& name) {
    std::string why;
    if (ar::gui::WritePreset(ar::gui::PresetFile(PresetDir(ui.s), name), RoutesText(ui.s.routes) + ar::gui::LinksText(g_links), why))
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
    else {
        const std::vector<ar::gui::Link> links = ar::gui::ParseLinks(text);
        if (Apply(ui, routes, "Preset: " + name, &links)) std::snprintf(ui.presetName, sizeof ui.presetName, "%s", name.c_str());
    }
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
    const float y0 = ImGui::GetCursorPosY();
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
        if (Pill("Link", false, "Link the chosen cables: one more level for all of them, at the bottom beside Save preset.\n"
                                "Each cable keeps its own level as well. Ctrl+Z takes it back.", ui.multi.size() >= 2))
            LinkCables(ui, MultiCables(ui));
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
        const std::string ends = (sb ? BoxName(*sb) + " " + PortName(*sb, true, c.from.ch) : std::string()) + "  \xE2\x86\x92  " +
                                 (db ? BoxName(*db) + " " + PortName(*db, false, c.to.ch) : std::string());
        int n = 0;
        for (const Cable& x : ui.g.cables) n += x.route == c.route ? 1 : 0;
        ImGui::TextColored(Col(t.lit), "%s", ends.c_str());
        ImGui::SameLine();
        // A linked cable: the slider is its own level, the link adds to it. The
        // own level is the one kept with the link (audit of 1.2.0, GUI-1: shown
        // as the route's level less the link's, it was wrong as soon as their
        // sum had met the slider's end).
        const std::string cableKey = ar::gui::CableKey(ui.g.boxes, c);
        const int li = ar::gui::LinkOf(g_links, cableKey);
        const float linkDb = li >= 0 ? g_links[static_cast<size_t>(li)].gainDb : 0.0f;
        if (!wasEditing) ui.level = li >= 0 ? ar::gui::OwnLevel(g_links[static_cast<size_t>(li)], cableKey, r.gainDb) : r.gainDb;
        // A route with a '*' is the level for every app it matches, not "this
        // cable" (1.0.0 bug round, 2026-12-13).
        std::string tip = ar::gui::LevelTip(r, n);
        if (li >= 0) {
            // (The sum is kept within the slider: said, so the three numbers add up.)
            const float sum = ui.level + linkDb;
            char lt[240];
            std::snprintf(lt, sizeof lt, "This cable's own level. Link %d adds %.1f dB to it: it plays at %.1f dB%s.\n", li + 1, linkDb,
                          r.gainDb,
                          sum < ar::gui::kLevelMin - 0.05f   ? ", the lowest a cable goes"
                          : sum > ar::gui::kLevelMax + 0.05f ? ", the highest a cable goes"
                                                             : "");
            tip = lt + std::string(ar::gui::kLevelHow);
        }
        const LevelResult lv = LevelControl("level", &ui.level, 220.0f * ui.dpi, tip.c_str());
        ui.levelEditing = lv.active;
        if (lv.apply && known) {
            std::vector<ar::Route> routes = ui.s.routes;
            routes[c.route].gainDb = ar::gui::LevelToSend(ui.level + linkDb);
            // A linked cable's own level is kept as it was set, also where the sum
            // sent is held at the slider's end (audit of 1.2.0, GUI-1).
            std::vector<ar::gui::Link> links = g_links;
            if (li >= 0) ar::gui::SetOwnLevel(links[static_cast<size_t>(li)], cableKey, ar::gui::LevelToSend(ui.level));
            // (The slider shows it: the route stays in this row.)
            if (Apply(ui, routes, "Level set.", li >= 0 ? &links : nullptr)) ui.messageSeen = ui.message.seq;
        }
        ImGui::SameLine();
        if (Pill("Disconnect", false, "Take out this cable (Delete).")) DisconnectCables(ui, {c});
        ImGui::SameLine();
        if (li >= 0) {
            ImGui::TextColored(Col(t.lit), "in Link %d", li + 1);
            ImGui::SameLine();
        }
        // What the router refused is said here: this row hid the message line.
        if (!ui.problem.empty())
            ImGui::TextColored(Col(Red()), "%s", ui.problem.c_str());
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
        else ImGui::TextColored(Col(Amber()), "%s", ar::gui::SoundHint(name).c_str());
    } else {
        ImGui::TextColored(Col(t.hint), "%s",
                           ui.message.empty() ? "Drag from a port to a port to connect. Drag the empty space to move around (or middle-drag); the wheel zooms. "
                                                "Ctrl+drag draws a box that chooses ports; right-drag across cables chooses cables."
                                              : ui.message.c_str());
    }

    // Presets: a name field and, beside it, a button that lists them all.
    CapsLabel("Preset", t.label);
    ImGui::SameLine(0.0f, 12.0f * ui.dpi);
    ImGui::SetNextItemWidth(220.0f * ui.dpi);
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
                const std::vector<ar::gui::Link> none;
                if (Apply(ui, ar::ParseRoutes(p.text, errors), std::string("Preset: ") + p.name, &none))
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
    // The links (owner, 2026-12-20): each its own level, here until Unlink.
    ui.linkLevel.resize(g_links.size());
    for (size_t i = 0; i < g_links.size(); ++i) {
        const std::string name = "Link " + std::to_string(i + 1) + " (" + std::to_string(g_links[i].members.size()) + ")";
        const float lpx = 11.5f * ui.dpi;
        const float rowW = CapsW(Upper(name), lpx, lpx * 0.14f) + (150.0f + 84.0f + 12.0f + 8.0f) * ui.dpi + PillW("Unlink") +
                           2.0f * ImGui::GetStyle().ItemSpacing.x;
        if (i == 0) Divider();
        SameLineIfRoom(rowW, 18.0f * ui.dpi);
        CapsLabel(name.c_str(), t.text);
        ImGui::SameLine(0.0f, 12.0f * ui.dpi);
        ImGui::PushID(static_cast<int>(i));
        if (!(wasEditing && ui.linkEditing == static_cast<int>(i))) ui.linkLevel[i] = g_links[i].gainDb;
        char tip[300];
        std::snprintf(tip, sizeof tip, "Link %zu: moves its %zu cables together, added to each cable's own level.\n%s Ctrl+Z takes it back.",
                      i + 1, g_links[i].members.size(), ar::gui::kLevelHow);
        const LevelResult lv = LevelControl("link", &ui.linkLevel[i], 150.0f * ui.dpi, tip);
        if (lv.active) {
            ui.levelEditing = true;
            ui.linkEditing = static_cast<int>(i);
        }
        if (lv.apply) SetLinkLevel(ui, i, ui.linkLevel[i]);
        ImGui::SameLine();
        const bool unlink = Pill("Unlink", false, "End this link: each of its cables keeps the level it plays at.");
        ImGui::PopID();
        if (unlink) {
            Unlink(ui, i);
            break;
        }
    }
    // (The ASIO trademark line is in About, the guide and the website, not here:
    // owner, 2026-12-22, the first page names no ASIO.)
    ui.bottomH = ImGui::GetCursorPosY() - y0;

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
        d.alone = s.chosen.alone;
        d.autostart = s.autostart == 1;
    }
    const float labelW = 170.0f * ui.dpi, fieldW = 300.0f * ui.dpi;
    auto label = [&](const char* text) {
        CapsLabel(text, t.label);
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
        ImGui::TextColored(Col(Amber()), "%s", s.chosen.note.c_str());
        ImGui::PopTextWrapPos();
        ImGui::Spacing();
    }

    // The buffer. On Windows sound (1.2.2; owner, 2026-12-28, after a review:
    // "the lowest buffer was 480"): the sizes Windows shares with other programs
    // carry a tick; smaller ones take the device for Hovercraft Audio alone and
    // are asked about first, with what that costs (gui_logic.h BufferKindOf).
    // Not while Windows sound only stands in for an interface that is away.
    label("Buffer");
    const int shownRate = d.rate ? d.rate : s.rate;
    const int smin = s.kind == "wasapi" ? s.chosen.smin : 0, smax = s.kind == "wasapi" ? s.chosen.smax : 0;
    const int amin = s.kind == "wasapi" ? s.chosen.amin : 0;
    auto kindOf = [&](int f) { return ar::gui::BufferKindOf(f, asio, s.fmin, s.fmax, smin, smax, amin); };
    const std::string ownFrames = asio ? "The interface's own" : "The smallest Windows gives";
    const std::string framesText =
        d.frames ? ar::gui::BufferText(d.frames, shownRate, d.alone && kindOf(d.frames) == ar::gui::BufferKind::Alone)
                 : ownFrames;
    // A tick at the row's right end: Windows shares the device at this size.
    auto tick = [&]() {
        const ImVec2 a = ImGui::GetItemRectMin(), z = ImGui::GetItemRectMax();
        const float h = z.y - a.y, u = h * 0.16f, x = z.x - h * 0.9f, y = a.y + h * 0.5f;
        const ImVec2 pts[3] = {ImVec2(x - 2.0f * u, y), ImVec2(x - 0.6f * u, y + 1.4f * u), ImVec2(x + 2.2f * u, y - 1.6f * u)};
        ImGui::GetWindowDrawList()->AddPolyline(pts, 3, U32(t.lit), 0, std::max(1.5f, 1.6f * ui.dpi));
    };
    ImGui::SetNextItemWidth(fieldW);
    if (ImGui::BeginCombo("##frames", framesText.c_str())) {
        if (ImGui::Selectable(ownFrames.c_str(), d.frames == 0)) {
            d.frames = 0;
            d.alone = false;
        }
        if (!asio) tick();
        for (int f : ar::gui::BufferSizes(smin, amin)) {
            const ar::gui::BufferKind kind = kindOf(f);
            if (kind == ar::gui::BufferKind::No) continue;  // not possible on this device
            const bool aloneSize = kind == ar::gui::BufferKind::Alone;
            const std::string l = ar::gui::BufferText(f, shownRate, aloneSize);
            if (ImGui::Selectable(l.c_str(), d.frames == f)) {
                if (!aloneSize) {
                    d.frames = f;
                    d.alone = false;
                } else if (!(d.alone && d.frames == f)) {
                    ui.askAlone = f;  // asked first (below, outside this list)
                }
            }
            if (kind == ar::gui::BufferKind::Shared) tick();
        }
        ImGui::EndCombo();
    }
    if (ui.askAlone) {
        ui.pendingAlone = ui.askAlone;
        ui.askAlone = 0;
        ImGui::OpenPopup("A smaller buffer");
    }
    if (ImGui::BeginPopupModal("A smaller buffer", nullptr, ImGuiWindowFlags_AlwaysAutoResize)) {
        ImGui::TextUnformatted(ar::gui::AloneWarning(ui.pendingAlone, shownRate, smin).c_str());
        ImGui::Spacing();
        if (Pill("Use this buffer", true, nullptr)) {
            d.frames = ui.pendingAlone;
            d.alone = true;
            ImGui::CloseCurrentPopup();
        }
        ImGui::SameLine();
        if (Pill("Cancel", false, nullptr) || ImGui::IsKeyPressed(ImGuiKey_Escape)) ImGui::CloseCurrentPopup();
        ImGui::EndPopup();
    }
    hint(ar::gui::BufferHint(asio, s.fmin, s.fmax, smin, smax, s.rate).c_str());
    if (!asio) {
        // What came of a buffer for Hovercraft Audio alone, once saved.
        const ar::gui::AloneSaid said = ar::gui::AloneLine(s.chosen, s.frames, s.rate);
        if (!said.text.empty()) {
            ImGui::SetCursorPosX(labelW);
            ImGui::PushTextWrapPos(labelW + 440.0f * ui.dpi);
            ImGui::TextColored(Col(said.warn ? Amber() : t.hint), "%s", said.text.c_str());
            ImGui::PopTextWrapPos();
            if (said.again) {
                ImGui::SetCursorPosX(labelW);
                if (Pill("Try again", false, "Ask Windows for the device again, with the buffer chosen.")) {
                    const std::string r = Call("config mode=auto");
                    ui.message = r.rfind("ok", 0) == 0 ? "Asked Windows again: the sound restarts for a moment."
                                                       : ar::gui::ReplyProblem("Settings", r);
                }
            }
            ImGui::Spacing();
        }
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
    const std::string cmd = ar::gui::SettingsCommand(s.chosen, d.rate, d.frames, d.capture, !asio, d.alone);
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
                if (!asio && s.chosen.alone != d.alone) {
                    s.chosen.alone = d.alone;
                    s.chosen.aloneNow = false;  // (not known until the router's next word)
                    s.chosen.aloneNote.clear();
                }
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
                            (s.device.empty() ? std::string() : ", on " + s.device) +
                            (s.chosen.aloneNow ? ", for Hovercraft Audio alone" : "");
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
    // The bottom rows as tall as they were last drawn (a narrow window puts a
    // link on a row of its own: the trademark went out of sight).
    const float bottomH = ui.bottomH > 0.0f ? ui.bottomH : ImGui::GetFrameHeightWithSpacing() * 2.7f;
    Header(ui);
    Toolbar(ui);
    const bool cables = ui.tab == 0;
    if (ui.tab == 0) {
        ImGui::BeginChild("graph", ImVec2(0, -bottomH), ImGuiChildFlags_None,
                          ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoScrollWithMouse);
        // The cables, and beside them at the right the On/Off switch (owner,
        // 2026-12-11: the tall switch along the left was too big, and the tabs and
        // cables there could be pressed into it).
        const float switchW = 62.0f * ui.dpi, gapW = 12.0f * ui.dpi;
        const ImVec2 area = ImGui::GetContentRegionAvail();
        ImGui::BeginChild("cablesArea", ImVec2(std::max(1.0f, area.x - switchW - gapW), area.y), ImGuiChildFlags_None,
                          ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoScrollWithMouse);
        Canvas(ui);
        ImGui::EndChild();
        ImGui::SameLine(0, gapW);
        PowerSwitch(ui, std::min(area.y, 300.0f * ui.dpi));
        ImGui::EndChild();
    }
    if (ui.tab == 1) SettingsPanel(ui);
    else ui.draft.editing = false;  // (left unsaved: the router's values next time)
    if (ui.tab == 2) {
        ui.logOpen = true;
        ui.newProblems = ui.newErrors = 0;
        // Looked at up to here: kept for the next opening (written when the
        // tab is left, and when the window closes).
        if (ui.logPid) {
            g_logSeenPid = ui.logPid;
            g_logSeenSeq = ui.logSeq;
        }
        LogPanel(ui);
    } else {
        if (ui.logOpen) SaveIni();
        ui.logOpen = false;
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
    g_dpi = dpi;
    ImGuiStyle& style = ImGui::GetStyle();
    style = ImGuiStyle();
    ApplyTheme();
    style.ScaleAllSizes(dpi);
    style.FontScaleDpi = dpi;
    style.FontSizeBase = 15.0f;
}

// Where a font of Windows is: its Fonts folder as Windows itself names it, or
// "Fonts" in Windows' own folder (gui_logic.h FontFile). Segoe UI's two files
// were looked for in "C:\Windows\Fonts" as written here: with Windows on
// another drive neither was found (audit of 1.2.0, GUI-3).
std::wstring WindowsFontFile(const wchar_t* name) {
    wchar_t fonts[MAX_PATH] = L"", windows[MAX_PATH] = L"";
    if (FAILED(SHGetFolderPathW(nullptr, CSIDL_FONTS, nullptr, SHGFP_TYPE_CURRENT, fonts))) fonts[0] = 0;
    const UINT n = GetWindowsDirectoryW(windows, MAX_PATH);
    if (!n || n >= MAX_PATH) windows[0] = 0;
    return ar::gui::FontFile(fonts, windows, name);
}

// One of Windows' own fonts for the window's writing; null when Windows does
// not have it (whoever uses the font then takes another: see ui.bold).
ImFont* AddWindowsFont(ImFontAtlas* atlas, const wchar_t* name) {
    const std::wstring path = WindowsFontFile(name);
    if (path.empty() || GetFileAttributesW(path.c_str()) == INVALID_FILE_ATTRIBUTES) return nullptr;
    return atlas->AddFontFromFileTTF(Utf8(path).c_str());
}

// A font of Windows' Fonts folder, mapped into memory (read as needed, copy on
// write); Dear ImGui reads it for as long as the window is open. Read into
// memory, the Chinese, Japanese and Korean fonts took about 47 MB, and twice:
// for the regular and the bold font (1.0.0 bug round, 2026-12-13).
void* MapFontFile(const wchar_t* name, int& size) {
    const std::wstring path = WindowsFontFile(name);
    if (path.empty()) return nullptr;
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

void DestroyDevice();  // (below)

// anyFailure: the software device (WARP) whenever the graphics card's cannot
// be made, not only when Direct3D says the card is not supported: as the
// window opens (audit of 1.2.0, GUI-10: a driver broken or in the middle of an
// update gave other errors, and the window ended without a word). Not after a
// device loss in a long session: there the card's own device is waited for.
bool CreateDevice(HWND hwnd, bool anyFailure = false) {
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
    if (hr == DXGI_ERROR_UNSUPPORTED || (anyFailure && FAILED(hr))) {
        DestroyDevice();  // (whatever part of the first try was made)
        hr = D3D11CreateDeviceAndSwapChain(nullptr, D3D_DRIVER_TYPE_WARP, nullptr, 0, levels, 2, D3D11_SDK_VERSION, &sd,
                                           &g_swap, &g_dev, &got, &g_ctx);
    }
    if (FAILED(hr)) return false;
    return CreateTarget();
}

void DestroyDevice() {
    ReleaseTarget();
    if (g_logo) g_logo->Release();
    g_logo = nullptr;
    g_logoPx = 0;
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
    // The hand stays when Windows asks for the cursor again (a mouse move).
    if (msg == WM_SETCURSOR && LOWORD(lp) == HTCLIENT && g_hand && g_handCursor[g_hand]) {
        SetCursor(g_handCursor[g_hand]);
        return TRUE;
    }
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
        case WM_SETTINGCHANGE:
            // Windows switched between dark and light: followed until the round
            // button picked a look.
            if (g_look == 0 && lp && std::wcscmp(reinterpret_cast<const wchar_t*>(lp), L"ImmersiveColorSet") == 0) g_lookChanged = true;
            break;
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
        // Made so that a window run as administrator and a normal one find each
        // other, as the router's own is (review, 2026-12-12): opened by the "ASIO
        // settings" button of an app run as administrator, the window's mutex
        // answered the desktop icon "access denied", and a second window opened on
        // the same router and the same settings file (audit of 1.2.0, GAP-5).
        single = CreateMutexW(ar::SharedObjectSecurity(), TRUE, L"Local\\" AR_ID_W L".Gui");
        const DWORD made = GetLastError();
        if (made == ERROR_ALREADY_EXISTS || (!single && made == ERROR_ACCESS_DENIED)) {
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
    // (The hands at the cursor size Windows uses: dev/make-cursors.py.)
    g_handCursor[1] = static_cast<HCURSOR>(LoadImageW(inst, MAKEINTRESOURCEW(2), IMAGE_CURSOR, 0, 0, LR_DEFAULTSIZE));
    g_handCursor[2] = static_cast<HCURSOR>(LoadImageW(inst, MAKEINTRESOURCEW(3), IMAGE_CURSOR, 0, 0, LR_DEFAULTSIZE));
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
    // The window's settings first: its look colours the title bar before it shows.
    if (!g_seen.on) LoadIni();
    ResolveTheme();
    HWND hwnd = CreateWindowW(kClass, AR_NAME_W, WS_OVERLAPPEDWINDOW, winX, winY, winW, winH, nullptr, nullptr, inst, nullptr);
    g_hwnd = hwnd;
    TitleBarLook();
    if (!hwnd || !CreateDevice(hwnd, true)) {
        // Windows gave no way to draw, not on the graphics card and not in
        // software: said, and Hovercraft Audio itself still started, as its icon
        // always does (audit of 1.2.0, GUI-10: the icon did nothing at all, with
        // no word, and no cables ran). Not for the layout check, which nobody watches.
        DestroyDevice();
        if (single) {  // (the icon pressed again says it again: no window is there to bring forward)
            ReleaseMutex(single);
            CloseHandle(single);
        }
        if (!g_seen.on) {
            std::string reply;
            const bool there = fromDriver || ar::PipeCall("status", reply, 600) || RouterProcessThere();
            const bool started = !there && StartRouter() == 0;
            const std::wstring said =
                std::wstring(L"The window of " AR_NAME_W L" could not open: Windows did not start Direct3D 11, which draws it "
                             L"(not on the graphics card, and not in software).\n\n"
                             L"Restarting the computer, or updating the graphics driver, usually puts this right.\n\n") +
                (started                ? L"Hovercraft Audio itself is started, with the cables it had: its icon is by the clock."
                 : there && !fromDriver ? L"Hovercraft Audio itself is running, with the cables it had: its icon is by the clock."
                                        : L"Apps on Hovercraft Audio play on as they did.");
            // (Before the window is destroyed: that posts the "quit" message, which
            // would close this box at once.)
            MessageBoxW(nullptr, said.c_str(), AR_NAME_W, MB_OK | MB_ICONWARNING | MB_SETFOREGROUND);
        }
        if (hwnd) DestroyWindow(hwnd);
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
    ApplyScale(dpi);
    Ui ui;
    ui.dpi = dpi;
    // Segoe UI and its Semibold, from wherever Windows keeps its fonts (audit of
    // 1.2.0, GUI-3). Without the bold one, whatever is written in bold takes the
    // regular font.
    ImFont* regular = AddWindowsFont(io.Fonts, L"segoeui.ttf");
    ui.bold = AddWindowsFont(io.Fonts, L"seguisb.ttf");
    // Bengali, Chinese, Japanese, Korean... (a preset's name, an app's) where
    // Segoe UI has no letter for them, in both fonts (1.0.0 bug round, 2026-12-13).
    MergeFallbackFonts(io.Fonts, regular, ui.bold);
    g_bold = ui.bold;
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
        if (g_lookChanged) {  // (the round button, or Windows' own setting)
            g_lookChanged = false;
            ResolveTheme();
            ApplyScale(ui.dpi);
            TitleBarLook();
        }
        if (g_newDpi > 0.0f) {
            ui.dpi = g_newDpi;
            ApplyScale(g_newDpi);
            g_newDpi = 0.0f;
        }
        ImGui_ImplDX11_NewFrame();
        ImGui_ImplWin32_NewFrame();
        ImGui::NewFrame();
        g_hand = 0;  // (Frame sets it while the cables' area is shown)
        Frame(ui);
        ShowHand();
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
