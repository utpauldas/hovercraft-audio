// Hovercraft Audio - a small ASIO host for tests: it opens the driver the way a
// music app does, sends and checks a counting signal, and prints what it saw.
// Copyright (C) 2026 Samz Paul. Licensed under the GNU GPL version 3.
//
//   ar_test_host --dll <driver.dll> | --registered "<driver name>"
//                [--name <app name>] [--seconds 5] [--info]
//                [--send 1-32] [--recv 1-32] [--sine <ch>:<hz>:<db>]
//                [--slow-ms 0] [--crash-after <s>] [--open-close <n>]
//                [--no-timeinfo] [--ins <n>] [--outs <n>]
//                [--restart-on-reset none|buffers|full] [--set-rate <hz>]
//                [--send-nan 1-32] [--dispose-in-callback <n>]
//                [--pause-at <s>:<ms>] [--only-ask <hz>]
//                [--after-refusal release|dispose|tidy]
//
// The counting signal: output sample n carries ((position + n) & 0xFFFF) / 65536,
// where position is the router's sample position. The receiver decodes it, so
// it knows the exact delay in frames and every sample that went missing.
//
// --restart-on-reset: what the host does when the driver asks it to start its
// audio again (kAsioResetRequest). none (the default): it only notes it
// (reset_asked=1). buffers: stop, new buffers at the driver's buffer size now,
// start. full: as a music app does: stop, close the driver, open it again from
// the start (init, buffers, start). The restart is done on the main thread,
// never inside the driver's call.
// --set-rate: asks the driver for that sample rate right after init and prints
// what it answered (set_rate_result) and the rate after (rate_after).
// --send-nan: those outputs carry NaN (not a number), as a broken app would.
// --dispose-in-callback: in the n-th callback the host calls stop() and
// disposeBuffers() right there, inside the driver's call (on the device's audio
// thread), as some apps do; the main thread then makes new buffers and starts
// again, and plays on. Prints disposed_in_callback=1, dispose_call_ms (how long
// stop + disposeBuffers took inside the callback), dispose_restarted=1 and
// callbacks_after_dispose (callbacks since the new start).
// --pause-at: at s seconds into the run the main thread calls stop(), waits ms
// (handling window messages), then start() again, as an app's Pause does.
// Prints paused=1, clock_before_pause and pause_callbacks (callbacks while
// paused: none expected).
// In a restart mode, a first start (createBuffers) that fails is not the end:
// it prints first_start_error and tries again as after a restart.
// --after-refusal: asks for buffers of another size than the driver's, which
// createBuffers refuses (refusal_result), and the driver then sends a restart
// request a moment later. What the host does right after the refusal:
//   release  lets go of the driver, as an app whose device failed to open;
//   dispose  makes buffers of the right size (second_result) and lets go of
//            them again;
//   tidy     calls disposeBuffers with no buffers made, and keeps the driver.
// Then it waits a second and prints late_reset=1 if the request came after
// that. It must not after release or dispose (the app need not keep its
// callbacks any longer); it must after tidy (it is what brings such an app back).
// silent_at_end_ms (every run that plays): how long ago the last callback came
// when the run ended. max_gap_ms only knows a silence that ended.
#include <windows.h>
#include <objbase.h>

#include <atomic>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <limits>
#include <string>
#include <vector>

#include "asiosys.h"
#include "asio.h"
#include "iasiodrv.h"

namespace {

const CLSID kClsid = {0x5b3855b1, 0xda6a, 0x417c, {0x85, 0x79, 0x7b, 0x3e, 0xaf, 0xa9, 0xa1, 0x5e}};

struct Sine {
    int ch;
    double hz, gain, phase;
};

struct Rx {
    bool locked = false;
    uint32_t delay = 0;
    uint64_t errors = 0;
    uint64_t samples = 0;
    uint64_t bad = 0;  // not a number, infinite, or louder than +-4
};

enum class Restart { kNone, kBuffers, kFull };

IASIO* g_drv = nullptr;
std::wstring g_dll, g_registered;  // how the driver was first opened (a full restart does the same)
long g_frames = 0;
double g_rate = 48000;
long g_sampleType = ASIOSTFloat32LSB;  // as the driver gives it (whole numbers: ASIOSTInt32LSB)
float g_tmp[16384];                    // one channel as floats, for whole-number buffers
ASIOBufferInfo g_bufs[64];
int g_numBufs = 0;
int g_useIn = -1, g_useOut = -1;  // channels to turn on (default: all)
std::vector<int> g_send, g_recv, g_nan;
std::vector<Sine> g_sines;
Rx g_rx[32];
int g_slowMs = 0;
double g_crashAfter = 0;
bool g_timeInfo = true;
std::atomic<uint64_t> g_callbacks{0};
std::atomic<bool> g_resetAsked{false};    // the driver asked at least once (printed)
std::atomic<bool> g_resetPending{false};  // asked, and not yet done by the main thread
Restart g_restartMode = Restart::kNone;
int g_restarts = 0;
bool g_streaming = false;  // buffers made and started
std::string g_initError;   // the driver's own words when init failed
int64_t g_lastQpc = 0, g_firstQpc = 0;
double g_maxGapMs = 0;
LARGE_INTEGER g_qf;
uint64_t g_ownPos = 0;
// --dispose-in-callback
uint64_t g_disposeAt = 0;                   // the callback (1-based) that stops and disposes
std::atomic<bool> g_disposedInCb{false};    // done, inside the callback (set last)
double g_disposeCallMs = 0;                 // how long stop + disposeBuffers took in there

void ParseChannels(const char* s, std::vector<int>& out) {
    int a = std::atoi(s), b = a;
    const char* dash = std::strchr(s, '-');
    if (dash) b = std::atoi(dash + 1);
    for (int c = a; c <= b; ++c) out.push_back(c - 1);
}

bool Has(const std::vector<int>& list, int ch) {
    for (int c : list) {
        if (c == ch) return true;
    }
    return false;
}

void Process(long index, uint64_t pos) {
    LARGE_INTEGER now;
    QueryPerformanceCounter(&now);
    if (!g_firstQpc) g_firstQpc = now.QuadPart;
    if (g_lastQpc) {
        // Across a restart too: the gap then is how long the app was silent.
        const double gap = (now.QuadPart - g_lastQpc) * 1000.0 / g_qf.QuadPart;
        if (g_callbacks.load() > 2 && gap > g_maxGapMs) g_maxGapMs = gap;
    }
    g_lastQpc = now.QuadPart;
    ++g_callbacks;

    const bool whole = g_sampleType == ASIOSTInt32LSB;
    for (int i = 0; i < g_numBufs; ++i) {
        ASIOBufferInfo& bi = g_bufs[i];
        // Whole numbers (full scale 2^31): read into floats, written back from them.
        int32_t* ints = static_cast<int32_t*>(bi.buffers[index]);
        float* buf = whole ? g_tmp : static_cast<float*>(bi.buffers[index]);
        if (whole && bi.isInput)
            for (long n = 0; n < g_frames; ++n) buf[n] = static_cast<float>(ints[n] / 2147483648.0);
        const int ch = static_cast<int>(bi.channelNum);
        if (bi.isInput) {
            if (!Has(g_recv, ch)) continue;
            Rx& rx = g_rx[ch];
            for (long n = 0; n < g_frames; ++n) {
                const float x = buf[n];
                if (!std::isfinite(x) || std::fabs(x) > 4.0f) {
                    ++rx.bad;
                    continue;
                }
                const uint32_t code = static_cast<uint32_t>(std::lrint(x * 65536.0f)) & 0xFFFF;
                const uint32_t here = static_cast<uint32_t>(pos + static_cast<uint64_t>(n)) & 0xFFFF;
                if (!rx.locked) {
                    if (x != 0.0f) {
                        rx.delay = (here - code) & 0xFFFF;
                        rx.locked = true;
                    }
                    continue;
                }
                ++rx.samples;
                if (((here - rx.delay) & 0xFFFF) != code) {
                    ++rx.errors;
                    rx.delay = (here - code) & 0xFFFF;
                }
            }
        } else {
            std::memset(buf, 0, sizeof(float) * static_cast<size_t>(g_frames));
            if (Has(g_send, ch)) {
                for (long n = 0; n < g_frames; ++n)
                    buf[n] = static_cast<float>((pos + static_cast<uint64_t>(n)) & 0xFFFF) / 65536.0f;
            }
            for (Sine& s : g_sines) {
                if (s.ch != ch) continue;
                for (long n = 0; n < g_frames; ++n) {
                    buf[n] += static_cast<float>(s.gain * std::sin(s.phase));
                    s.phase += 2.0 * 3.14159265358979 * s.hz / g_rate;
                }
                s.phase = std::fmod(s.phase, 2.0 * 3.14159265358979);
            }
            if (Has(g_nan, ch)) {
                for (long n = 0; n < g_frames; ++n) buf[n] = std::numeric_limits<float>::quiet_NaN();
            }
            if (whole)
                for (long n = 0; n < g_frames; ++n) {
                    const double d = std::isfinite(buf[n]) ? buf[n] * 2147483648.0 : 0.0;
                    ints[n] = d >= 2147483647.0 ? INT32_MAX : d <= -2147483648.0 ? INT32_MIN : static_cast<int32_t>(std::lrint(d));
                }
        }
    }
    if (g_slowMs) Sleep(static_cast<DWORD>(g_slowMs));
    if (g_crashAfter > 0 && (now.QuadPart - g_firstQpc) > g_crashAfter * g_qf.QuadPart) {
        std::printf("crashing_now=1\n");
        std::fflush(stdout);
        TerminateProcess(GetCurrentProcess(), 3);
    }
}

ASIOTime* OnSwitchTimeInfo(ASIOTime* t, long index, ASIOBool) {
    uint64_t pos = g_ownPos;
    if (t && (t->timeInfo.flags & kSamplePositionValid)) {
        pos = (static_cast<uint64_t>(t->timeInfo.samplePosition.hi) << 32) | t->timeInfo.samplePosition.lo;
    }
    Process(index, pos);
    g_ownPos = pos + static_cast<uint64_t>(g_frames);
    if (g_disposeAt && !g_disposedInCb.load() && g_callbacks.load() == g_disposeAt) {
        // This cycle's work is done: stop and close the buffers from right here,
        // inside the driver's call, as some apps do.
        LARGE_INTEGER a, b;
        QueryPerformanceCounter(&a);
        g_drv->stop();
        g_drv->disposeBuffers();
        QueryPerformanceCounter(&b);
        g_disposeCallMs = (b.QuadPart - a.QuadPart) * 1000.0 / g_qf.QuadPart;
        g_disposedInCb.store(true);  // last: the main thread now starts again
    }
    return nullptr;
}

void OnSwitch(long index, ASIOBool direct) {
    ASIOSamples sp;
    ASIOTimeStamp ts;
    ASIOTime t;
    std::memset(&t, 0, sizeof t);
    if (g_drv->getSamplePosition(&sp, &ts) == ASE_OK) {
        t.timeInfo.samplePosition = sp;
        t.timeInfo.flags = kSamplePositionValid;
    }
    OnSwitchTimeInfo(&t, index, direct);
}

void OnRateChange(ASIOSampleRate) {}

long OnMessage(long selector, long value, void*, double*) {
    switch (selector) {
        case kAsioSelectorSupported:
            return (value == kAsioResetRequest || value == kAsioEngineVersion || value == kAsioResyncRequest ||
                    value == kAsioLatenciesChanged || value == kAsioSupportsTimeInfo)
                       ? 1
                       : 0;
        case kAsioEngineVersion: return 2;
        case kAsioResetRequest:
            // Only noted here: the main thread restarts (never inside the driver's call).
            g_resetAsked = true;
            g_resetPending = true;
            return 1;
        case kAsioResyncRequest: return 1;
        case kAsioLatenciesChanged: return 1;
        case kAsioSupportsTimeInfo: return g_timeInfo ? 1 : 0;
        default: return 0;
    }
}

ASIOCallbacks g_cb = {OnSwitch, OnRateChange, OnMessage, OnSwitchTimeInfo};

IASIO* OpenDriver(const std::wstring& dll, const std::wstring& registered) {
    IASIO* p = nullptr;
    if (!dll.empty()) {
        static HMODULE mod = nullptr;
        if (!mod) mod = LoadLibraryW(dll.c_str());
        if (!mod) {
            std::printf("error=cannot load the driver dll (%lu)\n", GetLastError());
            return nullptr;
        }
        using GetClassObject = HRESULT(WINAPI*)(REFCLSID, REFIID, void**);
        auto get = reinterpret_cast<GetClassObject>(GetProcAddress(mod, "DllGetClassObject"));
        IClassFactory* f = nullptr;
        if (!get || FAILED(get(kClsid, IID_IClassFactory, reinterpret_cast<void**>(&f)))) {
            std::printf("error=no class factory\n");
            return nullptr;
        }
        f->CreateInstance(nullptr, kClsid, reinterpret_cast<void**>(&p));
        f->Release();
    } else {
        HKEY k;
        const std::wstring key = L"SOFTWARE\\ASIO\\" + registered;
        wchar_t clsidText[64];
        DWORD size = sizeof clsidText;
        if (RegOpenKeyExW(HKEY_LOCAL_MACHINE, key.c_str(), 0, KEY_READ, &k) != ERROR_SUCCESS ||
            RegQueryValueExW(k, L"CLSID", nullptr, nullptr, reinterpret_cast<BYTE*>(clsidText), &size) != ERROR_SUCCESS) {
            std::printf("error=driver not in the ASIO list\n");
            return nullptr;
        }
        RegCloseKey(k);
        CLSID clsid;
        CLSIDFromString(clsidText, &clsid);
        CoCreateInstance(clsid, nullptr, CLSCTX_INPROC_SERVER, clsid, reinterpret_cast<void**>(&p));
    }
    if (!p) std::printf("error=could not create the driver\n");
    return p;
}

// init on the driver just made. False: it said no; g_initError has its words
// and the driver is let go (g_drv is null then).
bool InitDriver() {
    if (g_drv->init(GetConsoleWindow())) return true;
    char msg[128] = "";
    g_drv->getErrorMessage(msg);
    msg[sizeof msg - 1] = '\0';
    g_initError = msg;
    g_drv->Release();
    g_drv = nullptr;
    return false;
}

// The name of the driver's clock source now. Hovercraft Audio's driver tells there
// which way the app plays: "Hovercraft Audio cables" or "Direct: <device>".
std::string ClockSource(IASIO* d) {
    if (!d) return "";
    ASIOClockSource cs[8];
    std::memset(cs, 0, sizeof cs);
    long n = 8;
    if (d->getClockSources(cs, &n) != ASE_OK || n < 1) return "";
    if (n > 8) n = 8;
    int pick = 0;
    for (int i = 0; i < n; ++i) {
        if (cs[i].isCurrentSource) {
            pick = i;
            break;
        }
    }
    cs[pick].name[sizeof cs[pick].name - 1] = '\0';
    return cs[pick].name;
}

// The driver's buffer size, rate and channels now, and the buffers to ask for.
void ReadFormat() {
    long mn = 0, mx = 0, pref = 0, gran = 0, in = 0, out = 0;
    g_drv->getBufferSize(&mn, &mx, &pref, &gran);
    g_drv->getChannels(&in, &out);
    g_drv->getSampleRate(&g_rate);
    g_frames = pref;
    ASIOChannelInfo ci;
    std::memset(&ci, 0, sizeof ci);
    ci.channel = 0;
    ci.isInput = ASIOFalse;
    if (g_drv->getChannelInfo(&ci) == ASE_OK) g_sampleType = ci.type;
    if (g_useIn >= 0 && g_useIn < in) in = g_useIn;
    if (g_useOut >= 0 && g_useOut < out) out = g_useOut;
    g_numBufs = 0;
    for (long c = 0; c < in && g_numBufs < 64; ++c) g_bufs[g_numBufs++] = {ASIOTrue, c, {}};
    for (long c = 0; c < out && g_numBufs < 64; ++c) g_bufs[g_numBufs++] = {ASIOFalse, c, {}};
}

ASIOError StartStream() {
    const ASIOError e = g_drv->createBuffers(g_bufs, g_numBufs, g_frames, &g_cb);
    if (e != ASE_OK) return e;
    g_drv->start();
    g_streaming = true;
    return ASE_OK;
}

void StopStream() {
    if (!g_streaming || !g_drv) return;
    g_drv->stop();
    g_drv->disposeBuffers();
    g_streaming = false;
}

// After a restart (or a start that failed): open the driver if it is closed,
// then buffers and start. False: try again later.
bool TryStart() {
    if (!g_drv) {
        g_drv = OpenDriver(g_dll, g_registered);
        if (!g_drv) {
            g_initError = "could not create the driver";
            return false;
        }
        if (!InitDriver()) return false;
    }
    ReadFormat();
    return StartStream() == ASE_OK;
}

// The driver asked to be restarted: do it the way a music app does.
void DoRestart() {
    ++g_restarts;
    StopStream();
    if (g_restartMode == Restart::kFull && g_drv) {
        g_drv->Release();
        g_drv = nullptr;
    }
    // A request the old start sent while it was being stopped is answered by
    // this restart.
    g_resetPending = false;
    // The way back may be another one now (straight to the device, or through
    // the router): lock on the signal again; samples lost in the gap are not errors.
    for (Rx& rx : g_rx) rx.locked = false;
    TryStart();
}

// Waits up to ms, handling window messages meanwhile (as an app's main thread
// does: a driver may have made a window on it).
void PumpFor(DWORD ms) {
    MsgWaitForMultipleObjects(0, nullptr, FALSE, ms, QS_ALLINPUT);
    MSG m;
    while (PeekMessageW(&m, nullptr, 0, 0, PM_REMOVE)) {
        TranslateMessage(&m);
        DispatchMessageW(&m);
    }
}

int64_t NowQpc() {
    LARGE_INTEGER t;
    QueryPerformanceCounter(&t);
    return t.QuadPart;
}

void PrintInfo(IASIO* d) {
    char name[64] = "";
    d->getDriverName(name);
    long in = 0, out = 0, mn = 0, mx = 0, pref = 0, gran = 0, il = 0, ol = 0;
    ASIOSampleRate rate = 0;
    d->getChannels(&in, &out);
    d->getBufferSize(&mn, &mx, &pref, &gran);
    d->getSampleRate(&rate);
    d->getLatencies(&il, &ol);
    std::printf("driver_name=%s\ndriver_version=%ld\ninputs=%ld\noutputs=%ld\n", name, d->getDriverVersion(), in, out);
    std::printf("buffer_min=%ld\nbuffer_max=%ld\nbuffer_pref=%ld\nbuffer_gran=%ld\n", mn, mx, pref, gran);
    std::printf("rate=%.0f\ninput_latency=%ld\noutput_latency=%ld\n", rate, il, ol);
    std::printf("can_44100=%d\ncan_48000=%d\n", d->canSampleRate(44100.0) == ASE_OK, d->canSampleRate(48000.0) == ASE_OK);
    ASIOChannelInfo ci;
    std::memset(&ci, 0, sizeof ci);
    ci.channel = 0;
    ci.isInput = ASIOTrue;
    d->getChannelInfo(&ci);
    std::printf("in1_name=%s\nsample_type=%ld\n", ci.name, ci.type);
    ci.channel = out - 1;
    ci.isInput = ASIOFalse;
    d->getChannelInfo(&ci);
    std::printf("out_last_name=%s\n", ci.name);
}

}  // namespace

int wmain(int argc, wchar_t** argv) {
    QueryPerformanceFrequency(&g_qf);
    double seconds = 5;
    double setRate = 0;
    bool info = false;
    int openClose = 0;
    int looks = 0;  // --looks: only look, as PortAudio does (butt's settings)
    double pauseAt = 0;  // --pause-at
    double onlyAsk = 0;  // --only-ask
    std::string afterRefusal;  // --after-refusal
    int pauseMs = 0;
    for (int i = 1; i < argc; ++i) {
        const std::wstring a = argv[i];
        auto next = [&]() -> std::string {
            if (i + 1 >= argc) return {};
            char buf[512];
            WideCharToMultiByte(CP_UTF8, 0, argv[++i], -1, buf, sizeof buf, nullptr, nullptr);
            return buf;
        };
        if (a == L"--dll" && i + 1 < argc) g_dll = argv[++i];
        else if (a == L"--registered" && i + 1 < argc) g_registered = argv[++i];
        else if (a == L"--name" && i + 1 < argc) SetEnvironmentVariableW(L"AUDIO_ROUTER_APP_NAME", argv[++i]);
        else if (a == L"--seconds") seconds = std::atof(next().c_str());
        else if (a == L"--info") info = true;
        else if (a == L"--send") ParseChannels(next().c_str(), g_send);
        else if (a == L"--recv") ParseChannels(next().c_str(), g_recv);
        else if (a == L"--send-nan") ParseChannels(next().c_str(), g_nan);
        else if (a == L"--slow-ms") g_slowMs = std::atoi(next().c_str());
        else if (a == L"--crash-after") g_crashAfter = std::atof(next().c_str());
        else if (a == L"--open-close") openClose = std::atoi(next().c_str());
        else if (a == L"--looks") looks = std::atoi(next().c_str());
        else if (a == L"--no-timeinfo") g_timeInfo = false;
        else if (a == L"--ins") g_useIn = std::atoi(next().c_str());
        else if (a == L"--outs") g_useOut = std::atoi(next().c_str());
        else if (a == L"--set-rate") setRate = std::atof(next().c_str());
        else if (a == L"--only-ask") onlyAsk = std::atof(next().c_str());
        else if (a == L"--after-refusal") {
            afterRefusal = next();
            if (afterRefusal != "release" && afterRefusal != "dispose" && afterRefusal != "tidy") {
                std::printf("error=--after-refusal takes release, dispose or tidy\n");
                return 64;
            }
        }
        else if (a == L"--dispose-in-callback") g_disposeAt = std::strtoull(next().c_str(), nullptr, 10);
        else if (a == L"--pause-at") {
            const std::string p = next();
            if (std::sscanf(p.c_str(), "%lf:%d", &pauseAt, &pauseMs) != 2 || pauseAt <= 0 || pauseMs <= 0) {
                std::printf("error=--pause-at takes <seconds>:<ms>\n");
                return 64;
            }
        } else if (a == L"--restart-on-reset") {
            const std::string m = next();
            if (m == "none") g_restartMode = Restart::kNone;
            else if (m == "buffers") g_restartMode = Restart::kBuffers;
            else if (m == "full") g_restartMode = Restart::kFull;
            else {
                std::printf("error=--restart-on-reset takes none, buffers or full\n");
                return 64;
            }
        } else if (a == L"--sine") {
            const std::string s = next();
            Sine sn{};
            double db = -20;
            std::sscanf(s.c_str(), "%d:%lf:%lf", &sn.ch, &sn.hz, &db);
            sn.ch -= 1;
            sn.gain = std::pow(10.0, db / 20.0);
            g_sines.push_back(sn);
        } else {
            std::printf("error=unknown argument\n");
            return 64;
        }
    }
    for (std::vector<int>* list : {&g_send, &g_recv, &g_nan}) {
        for (int c : *list) {
            if (c < 0 || c >= 32) {
                std::printf("error=channels are 1 to 32\n");
                return 64;
            }
        }
    }
    CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);

    if (looks > 0) {
        // An app that only looks, many times in a row, as PortAudio does when its
        // list of devices or its settings open (butt: about 14 times in 2 s).
        int ok = 0;
        LARGE_INTEGER t0, t1;
        QueryPerformanceCounter(&t0);
        for (int n = 0; n < looks; ++n) {
            IASIO* d = OpenDriver(g_dll, g_registered);
            if (!d) break;
            long ins = 0, outs = 0, mn = 0, mx = 0, pref = 0, gran = 0;
            ASIOSampleRate sr = 0;
            if (d->init(nullptr) && d->getChannels(&ins, &outs) == ASE_OK &&
                d->getBufferSize(&mn, &mx, &pref, &gran) == ASE_OK && d->getSampleRate(&sr) == ASE_OK)
                ++ok;
            d->Release();
        }
        QueryPerformanceCounter(&t1);
        std::printf("looks_ok=%d\nlooks_tried=%d\nlooks_ms=%.0f\n", ok, looks,
                    (t1.QuadPart - t0.QuadPart) * 1000.0 / g_qf.QuadPart);
        return ok == looks ? 0 : 1;
    }

    if (openClose > 0) {
        int ok = 0;
        for (int n = 0; n < openClose; ++n) {
            IASIO* d = OpenDriver(g_dll, g_registered);
            if (!d) break;
            long mn, mx, pref, gran;
            if (d->init(nullptr) && d->getBufferSize(&mn, &mx, &pref, &gran) == ASE_OK) {
                ASIOBufferInfo b[2] = {{ASIOFalse, 0, {}}, {ASIOFalse, 1, {}}};
                if (d->createBuffers(b, 2, pref, &g_cb) == ASE_OK && d->start() == ASE_OK) {
                    Sleep(15);
                    if (d->stop() == ASE_OK && d->disposeBuffers() == ASE_OK) ++ok;
                }
            }
            d->Release();
        }
        std::printf("open_close_ok=%d\nopen_close_tried=%d\n", ok, openClose);
        return ok == openClose ? 0 : 1;
    }

    g_drv = OpenDriver(g_dll, g_registered);
    if (!g_drv) return 2;
    if (!InitDriver()) {
        std::printf("error=init failed: %s\ninit_error=%s\n", g_initError.c_str(), g_initError.c_str());
        return 3;
    }
    const std::string firstClock = ClockSource(g_drv);
    if (onlyAsk > 0) {
        // As FL Studio does with a rate the driver does not take: asks, is told no,
        // and closes the driver without making buffers.
        const ASIOError e = g_drv->canSampleRate(onlyAsk);
        std::printf("can_rate_result=%ld\n", static_cast<long>(e));
        g_drv->Release();
        g_drv = nullptr;
        return 0;
    }
    if (!afterRefusal.empty()) {
        // Buffers of twice the driver's size: refused, and the driver asks for a
        // restart 300 ms later, from a thread of its own.
        ReadFormat();
        ASIOBufferInfo b[2] = {{ASIOFalse, 0, {}}, {ASIOFalse, 1, {}}};
        const ASIOError refused = g_drv->createBuffers(b, 2, g_frames * 2, &g_cb);
        std::printf("refusal_result=%ld\n", static_cast<long>(refused));
        if (afterRefusal == "release") {
            g_drv->Release();
            g_drv = nullptr;
        } else if (afterRefusal == "dispose") {
            const ASIOError made = g_drv->createBuffers(b, 2, g_frames, &g_cb);
            std::printf("second_result=%ld\n", static_cast<long>(made));
            g_drv->disposeBuffers();
        } else {
            g_drv->disposeBuffers();  // none were made
        }
        g_resetAsked = false;  // only a request that comes from here on counts
        const int64_t until = NowQpc() + g_qf.QuadPart;
        for (int64_t t = NowQpc(); t < until; t = NowQpc()) PumpFor(10);
        std::printf("late_reset=%d\n", g_resetAsked.load() ? 1 : 0);
        if (g_drv) g_drv->Release();
        g_drv = nullptr;
        CoUninitialize();
        return 0;
    }
    if (info) PrintInfo(g_drv);
    if (setRate > 0) {
        // An app asking for another rate: an app never changes it through Hovercraft Audio.
        const ASIOError e = g_drv->setSampleRate(setRate);
        ASIOSampleRate after = 0;
        g_drv->getSampleRate(&after);
        std::printf("set_rate_result=%ld\nrate_after=%.0f\n", static_cast<long>(e), after);
    }

    ReadFormat();
    std::string clockNow;
    bool streamingAtEnd = false;
    // --dispose-in-callback and --pause-at, for the printout.
    bool disposeRestarted = false, paused = false;
    uint64_t callbacksAtDisposeRestart = 0, pauseCallbacks = 0;
    std::string clockBeforePause;
    long pauseStartResult = 0;
    double silentAtEndMs = 0;
    if (seconds > 0) {
        const int64_t begin = NowQpc();
        const ASIOError e = StartStream();
        if (e != ASE_OK) {
            if (g_restartMode == Restart::kNone) {
                std::printf("error=createBuffers %ld\n", static_cast<long>(e));
                g_drv->Release();
                return 4;
            }
            // As an app does: it tries again when the driver asks it to (or a moment later).
            std::printf("first_start_error=%ld\n", static_cast<long>(e));
        }
        const int64_t end = begin + static_cast<int64_t>(seconds * static_cast<double>(g_qf.QuadPart));
        const int64_t retryTicks = g_qf.QuadPart / 2;  // a start that failed is tried again every 0.5 s
        int64_t nextTry = g_streaming ? 0 : NowQpc() + retryTicks;
        for (;;) {
            const int64_t now = NowQpc();
            if (now >= end) break;
            const int64_t leftMs = (end - now) * 1000 / g_qf.QuadPart;
            PumpFor(static_cast<DWORD>(leftMs < 10 ? leftMs + 1 : 10));
            if (g_disposedInCb.load() && !disposeRestarted) {
                // The app stopped and closed its buffers inside the callback: its
                // main thread makes new ones and starts again.
                disposeRestarted = true;
                g_streaming = false;
                for (Rx& rx : g_rx) rx.locked = false;
                callbacksAtDisposeRestart = g_callbacks.load();  // none come until the new start
                TryStart();
                nextTry = NowQpc() + retryTicks;
                continue;
            }
            if (pauseAt > 0 && !paused && g_streaming &&
                NowQpc() - begin >= static_cast<int64_t>(pauseAt * static_cast<double>(g_qf.QuadPart))) {
                // Pause: stop, wait (handling window messages), start again.
                paused = true;
                clockBeforePause = ClockSource(g_drv);
                g_drv->stop();
                const uint64_t before = g_callbacks.load();
                const int64_t until = NowQpc() + static_cast<int64_t>(pauseMs) * g_qf.QuadPart / 1000;
                for (int64_t t = NowQpc(); t < until; t = NowQpc()) {
                    const int64_t ms = (until - t) * 1000 / g_qf.QuadPart;
                    PumpFor(static_cast<DWORD>(ms < 10 ? ms + 1 : 10));
                }
                pauseCallbacks = g_callbacks.load() - before;
                pauseStartResult = static_cast<long>(g_drv->start());
                continue;
            }
            if (g_restartMode == Restart::kNone) continue;
            if (g_resetPending.load()) {
                DoRestart();
                nextTry = NowQpc() + retryTicks;
            } else if (!g_streaming && NowQpc() >= nextTry) {
                TryStart();
                nextTry = NowQpc() + retryTicks;
            }
        }
        streamingAtEnd = g_streaming;
        clockNow = ClockSource(g_drv);
        // Since the last callback (none at all: since the run began).
        const int64_t last = g_lastQpc;
        silentAtEndMs = static_cast<double>(NowQpc() - (last ? last : begin)) * 1000.0 / static_cast<double>(g_qf.QuadPart);
        StopStream();
    } else {
        clockNow = ClockSource(g_drv);
    }
    const double expected = seconds * g_rate / static_cast<double>(g_frames ? g_frames : 1);
    std::printf("callbacks=%llu\nexpected_callbacks=%.0f\nmax_gap_ms=%.2f\nreset_asked=%d\n",
                static_cast<unsigned long long>(g_callbacks.load()), expected, g_maxGapMs, g_resetAsked.load() ? 1 : 0);
    std::printf("restarts=%d\nclock_source=%s\nfirst_clock_source=%s\n", g_restarts, clockNow.c_str(), firstClock.c_str());
    if (seconds > 0) std::printf("silent_at_end_ms=%.2f\n", silentAtEndMs);
    std::printf("sample_type=%ld\n", g_sampleType);
    if (g_disposeAt) {
        std::printf("disposed_in_callback=%d\ndispose_call_ms=%.2f\ndispose_restarted=%d\ncallbacks_after_dispose=%llu\n",
                    g_disposedInCb.load() ? 1 : 0, g_disposeCallMs, disposeRestarted ? 1 : 0,
                    static_cast<unsigned long long>(disposeRestarted ? g_callbacks.load() - callbacksAtDisposeRestart : 0));
    }
    if (pauseAt > 0) {
        std::printf("paused=%d\nclock_before_pause=%s\npause_callbacks=%llu\npause_start_result=%ld\n", paused ? 1 : 0,
                    clockBeforePause.c_str(), static_cast<unsigned long long>(pauseCallbacks), pauseStartResult);
    }
    if (!g_recv.empty()) {
        int locked = 0;
        uint64_t errors = 0, samples = 0, bad = 0;
        uint32_t dmin = 0xFFFF, dmax = 0;
        for (int c : g_recv) {
            const Rx& rx = g_rx[c];
            if (rx.locked) {
                ++locked;
                dmin = rx.delay < dmin ? rx.delay : dmin;
                dmax = rx.delay > dmax ? rx.delay : dmax;
            }
            errors += rx.errors;
            samples += rx.samples;
            bad += rx.bad;
        }
        std::printf("recv_channels=%zu\nrecv_locked=%d\nrecv_errors=%llu\nrecv_samples=%llu\nrecv_bad=%llu\n",
                    g_recv.size(), locked, static_cast<unsigned long long>(errors),
                    static_cast<unsigned long long>(samples), static_cast<unsigned long long>(bad));
        std::printf("delay_min=%u\ndelay_max=%u\n", locked ? dmin : 0, dmax);
    }
    int code = 0;
    if (!g_drv) {
        // A full restart could not open the driver again.
        std::printf("init_error=%s\n", g_initError.c_str());
        code = 3;
    } else if (seconds > 0 && !streamingAtEnd) {
        std::printf("error=not playing at the end (a restart could not start again)\n");
        code = 4;
    }
    if (g_drv) g_drv->Release();
    CoUninitialize();
    return code;
}
