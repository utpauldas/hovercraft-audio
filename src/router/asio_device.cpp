// Hovercraft Audio - another ASIO driver (a USB interface's own, or ASIO4ALL) as
// the sound device under the router.
// Copyright (C) 2026 Samz Paul. Licensed under the GNU GPL version 3.
// Uses the Steinberg ASIO SDK under its GPLv3 option.
// ASIO is a registered trademark of Steinberg Media Technologies GmbH.
//
// The router opens the driver as any ASIO host does and takes the driver's own
// sample rate and buffer size (set in its own control panel), so every app on
// Hovercraft Audio runs at what the interface runs at. When a rate or a buffer
// was chosen in Hovercraft Audio's Settings, Open sets the interface to that
// rate, if it takes it, and asks for the nearest buffer it offers (owner,
// 2026-12-13). (This said its rate is never changed from here: audit of 1.2.0,
// DEV-11.)
//
// The same code opens the device inside an app when no router runs ("straight
// to the device", src/driver/driver.cpp): then the app's thread is the one that
// loads and calls it, and the app's own window is handed to the driver.
//
// The driver calls bufferSwitch on its own audio thread, and the router's
// cycle runs right there (SetCycle): the input is turned into float, the apps
// run, the output goes into the driver's buffer, then bufferSwitch returns.
// (Handing each period to another thread and back cost two thread switches,
// too many at 16-frame buffers.) A period that takes longer than a period is
// counted as lost.
//
// All other calls into the driver come from the clock thread, which loaded it
// (an ASIO driver is an apartment-threaded COM object); Idle pumps window
// messages for it.
#include <windows.h>
#include <avrt.h>
#include <objbase.h>

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <vector>

#include "../common/full_speed.h"
#include "asiosys.h"
#include "asio.h"
#include "iasiodrv.h"

#include "../common/names.h"
#include "../common/state.h"
#include "asio_util.h"
#include "device.h"

namespace ar {
namespace {

std::string Utf8(const std::wstring& w) {
    if (w.empty()) return {};
    const int n = WideCharToMultiByte(CP_UTF8, 0, w.c_str(), -1, nullptr, 0, nullptr, nullptr);
    std::string s(static_cast<size_t>(n > 0 ? n - 1 : 0), '\0');
    if (n > 1) WideCharToMultiByte(CP_UTF8, 0, w.c_str(), -1, s.data(), n, nullptr, nullptr);
    return s;
}


// ---------------------------------------------------------------------------
// Samples: the driver's format <-> float.

uint32_t BytesOf(ASIOSampleType t) {
    switch (t) {
        case ASIOSTInt16LSB: return 2;
        case ASIOSTInt24LSB: return 3;
        case ASIOSTInt32LSB: case ASIOSTFloat32LSB:
        case ASIOSTInt32LSB16: case ASIOSTInt32LSB18: case ASIOSTInt32LSB20: case ASIOSTInt32LSB24: return 4;
        case ASIOSTFloat64LSB: return 8;
        default: return 0;  // big-endian and DSD formats: not on Windows interfaces we know
    }
}

// Full scale of the Int32LSBxx formats: the samples sit in the low bits.
double ScaleOf(ASIOSampleType t) {
    switch (t) {
        case ASIOSTInt16LSB: return 32768.0;
        case ASIOSTInt24LSB: return 8388608.0;
        case ASIOSTInt32LSB: return 2147483648.0;
        case ASIOSTInt32LSB16: return 32768.0;
        case ASIOSTInt32LSB18: return 131072.0;
        case ASIOSTInt32LSB20: return 524288.0;
        case ASIOSTInt32LSB24: return 8388608.0;
        default: return 1.0;
    }
}

void ToFloat(ASIOSampleType t, const void* src, float* dst, uint32_t n) {
    const double inv = 1.0 / ScaleOf(t);
    switch (t) {
        case ASIOSTFloat32LSB: std::memcpy(dst, src, n * sizeof(float)); return;
        case ASIOSTFloat64LSB: {
            const double* s = static_cast<const double*>(src);
            for (uint32_t i = 0; i < n; ++i) dst[i] = static_cast<float>(s[i]);
            return;
        }
        case ASIOSTInt16LSB: {
            const int16_t* s = static_cast<const int16_t*>(src);
            for (uint32_t i = 0; i < n; ++i) dst[i] = static_cast<float>(s[i] * inv);
            return;
        }
        case ASIOSTInt24LSB: {
            const uint8_t* s = static_cast<const uint8_t*>(src);
            for (uint32_t i = 0; i < n; ++i, s += 3) {
                const int32_t v = static_cast<int32_t>((static_cast<uint32_t>(s[0]) << 8) | (static_cast<uint32_t>(s[1]) << 16) |
                                                       (static_cast<uint32_t>(s[2]) << 24)) >> 8;
                dst[i] = static_cast<float>(v * inv);
            }
            return;
        }
        default: {  // the 32-bit integer formats
            const int32_t* s = static_cast<const int32_t*>(src);
            for (uint32_t i = 0; i < n; ++i) dst[i] = static_cast<float>(s[i] * inv);
            return;
        }
    }
}

template <typename I>
I Clip(double v, double scale) {
    if (!(v == v)) v = 0.0;  // NaN would become the most negative value: a full-scale DC
    const double x = std::nearbyint(v * scale);
    const double lo = -scale, hi = scale - 1.0;
    return static_cast<I>(x < lo ? lo : (x > hi ? hi : x));
}

void FromFloat(ASIOSampleType t, const float* src, void* dst, uint32_t n) {
    const double scale = ScaleOf(t);
    switch (t) {
        case ASIOSTFloat32LSB: std::memcpy(dst, src, n * sizeof(float)); return;
        case ASIOSTFloat64LSB: {
            double* d = static_cast<double*>(dst);
            for (uint32_t i = 0; i < n; ++i) d[i] = src[i];
            return;
        }
        case ASIOSTInt16LSB: {
            int16_t* d = static_cast<int16_t*>(dst);
            for (uint32_t i = 0; i < n; ++i) d[i] = Clip<int16_t>(src[i], scale);
            return;
        }
        case ASIOSTInt24LSB: {
            uint8_t* d = static_cast<uint8_t*>(dst);
            for (uint32_t i = 0; i < n; ++i, d += 3) {
                const int32_t v = Clip<int32_t>(src[i], scale);
                d[0] = static_cast<uint8_t>(v);
                d[1] = static_cast<uint8_t>(v >> 8);
                d[2] = static_cast<uint8_t>(v >> 16);
            }
            return;
        }
        default: {
            int32_t* d = static_cast<int32_t*>(dst);
            for (uint32_t i = 0; i < n; ++i) d[i] = Clip<int32_t>(src[i], scale);
            return;
        }
    }
}

// The driver's class id, from its entry under HKLM\SOFTWARE\ASIO.
bool FindDriver(const std::wstring& name, CLSID& clsid, std::string& error) {
    const std::wstring key = L"SOFTWARE\\ASIO\\" + name;
    wchar_t text[64] = {};
    DWORD size = sizeof text;
    if (RegGetValueW(HKEY_LOCAL_MACHINE, key.c_str(), L"CLSID", RRF_RT_REG_SZ, nullptr, text, &size) != ERROR_SUCCESS) {
        error = "no ASIO driver called '" + Utf8(name) + "'";
        return false;
    }
    for (const wchar_t* own : kOwnClsids) {
        if (_wcsicmp(text, own) == 0) {
            error = "Hovercraft Audio cannot run on top of itself";
            return false;
        }
    }
    if (FAILED(CLSIDFromString(text, &clsid))) {
        error = "'" + Utf8(name) + "' has a broken class id in the registry";
        return false;
    }
    return true;
}

// ---------------------------------------------------------------------------
// The device. ASIO callbacks carry no pointer of ours, and only one ASIO
// driver can be loaded in a process anyway: one device at a time.

class AsioDevice;
std::atomic<AsioDevice*> g_device{nullptr};

class AsioDevice final : public Device {
public:
    AsioDevice() = default;
    ~AsioDevice() override { Close(); }

    bool Open(const DeviceConfig& cfg, std::string& error) override {
        // An ASIO driver is an apartment-threaded COM object: this thread must be
        // a single-threaded apartment (the router makes the clock thread one; an
        // app's thread that calls our driver already is one). Paired with
        // CoUninitialize on this same thread in Close, so opening it inside an
        // app again and again leaves the app's COM as it was.
        const HRESULT ci = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
        comInit_ = SUCCEEDED(ci);
        comThread_ = GetCurrentThreadId();
        boost_ = cfg.boost;
        name_ = cfg.asioName;
        CLSID clsid;
        if (!FindDriver(name_, clsid, error)) return false;
        HRESULT hr = CoCreateInstance(clsid, nullptr, CLSCTX_INPROC_SERVER, clsid, reinterpret_cast<void**>(&drv_));
        if (FAILED(hr) || !drv_) {
            char hex[16];
            std::snprintf(hex, sizeof hex, "%08lx", static_cast<unsigned long>(hr));
            error = "'" + Utf8(name_) + "' could not be loaded (" + hex + ")";
            drv_ = nullptr;
            return false;
        }
        // The app's own window when we run inside an app; else a hidden one of ours.
        if (cfg.parent) {
            window_ = cfg.parent;
            ownWindow_ = false;
        } else {
            window_ = CreateWindowExW(0, L"STATIC", L"Hovercraft Audio ASIO host", 0, 0, 0, 0, 0, HWND_MESSAGE, nullptr, nullptr, nullptr);
            ownWindow_ = true;
        }
        if (!drv_->init(window_)) {
            char msg[128] = {};
            drv_->getErrorMessage(msg);
            error = "'" + Utf8(name_) + "' did not start: " + (msg[0] ? OneLine(msg) : "no reason given") +
                    " (is the interface plugged in, and not used by another program?)";
            Close();
            return false;
        }
        long nIn = 0, nOut = 0;
        if (drv_->getChannels(&nIn, &nOut) != ASE_OK || nOut <= 0) {
            error = "'" + Utf8(name_) + "' has no outputs";
            Close();
            return false;
        }
        in_ = static_cast<uint32_t>(std::min<long>(nIn, kMaxChannels));
        out_ = static_cast<uint32_t>(std::min<long>(nOut, kMaxChannels));

        // The interface's own rate, as set in its panel, unless one was chosen in
        // Hovercraft Audio's Settings (owner, 2026-12-13: the user sets the rate
        // there): then the interface is set to it, if it takes it. Every app runs
        // at the rate it plays at.
        ASIOSampleRate sr = 0;
        drv_->getSampleRate(&sr);
        rate_ = static_cast<uint32_t>(sr + 0.5);
        rateNote_.clear();
        settable_.clear();
        for (uint32_t r : kCommonRates)
            if (drv_->canSampleRate(static_cast<ASIOSampleRate>(r)) == ASE_OK) settable_.push_back(r);
        if (cfg.chosenRate && cfg.chosenRate != rate_) {
            if (drv_->canSampleRate(static_cast<ASIOSampleRate>(cfg.chosenRate)) == ASE_OK &&
                drv_->setSampleRate(static_cast<ASIOSampleRate>(cfg.chosenRate)) == ASE_OK) {
                sr = 0;
                drv_->getSampleRate(&sr);
                rate_ = static_cast<uint32_t>(sr + 0.5);
            }
            if (rate_ != cfg.chosenRate)
                rateNote_ = "'" + Utf8(name_) + "' does not take " + std::to_string(cfg.chosenRate) +
                            " Hz: it plays at its own " + std::to_string(rate_) + " Hz";
        }
        rates_.assign(1, rate_);
        if (rate_ < 8000) {
            error = "'" + Utf8(name_) + "' reports no sample rate";
            Close();
            return false;
        }

        long minSize = 0, maxSize = 0, pref = 0, gran = 0;
        drv_->getBufferSize(&minSize, &maxSize, &pref, &gran);
        // Sizes of 0 or less reported by a driver count from 1 (1.0.0 bug round,
        // 2026-12-13: the raw ones went to NearestBuffer).
        minSize = std::max<long>(minSize, 1);
        maxSize = std::max<long>(maxSize, minSize);
        minFrames_ = static_cast<uint32_t>(minSize);
        maxFrames_ = static_cast<uint32_t>(maxSize);
        granularity_ = gran;
        long frames = pref > 0 ? pref : minSize;
        if (cfg.forceFrames && cfg.frames) frames = NearestBuffer(static_cast<long>(cfg.frames), minSize, maxSize, gran);
        if (frames > 4096) frames = NearestBuffer(4096, minSize, std::min<long>(maxSize, 4096), gran);
        if (frames <= 0 || frames > 4096) {
            error = "'" + Utf8(name_) + "' wants buffers of " + std::to_string(frames) + " frames; 4096 is the most";
            Close();
            return false;
        }
        frames_ = static_cast<uint32_t>(frames);

        // One buffer pair for every channel (up to 32 each way).
        infos_.assign(in_ + out_, ASIOBufferInfo{});
        for (uint32_t c = 0; c < in_; ++c) infos_[c] = {ASIOTrue, static_cast<long>(c), {nullptr, nullptr}};
        for (uint32_t c = 0; c < out_; ++c) infos_[in_ + c] = {ASIOFalse, static_cast<long>(c), {nullptr, nullptr}};
        types_.assign(in_ + out_, ASIOSTFloat32LSB);
        for (uint32_t i = 0; i < in_ + out_; ++i) {
            ASIOChannelInfo ci{};
            ci.channel = infos_[i].channelNum;
            ci.isInput = infos_[i].isInput;
            // A channel it does not answer for is never taken as 32-bit float (it
            // was: audit of 1.2.0, DEV-9): the interface is not opened then.
            const bool answered = drv_->getChannelInfo(&ci) == ASE_OK;
            if (answered) types_[i] = ci.type;
            const std::string why = ChannelFormatError(Utf8(name_), infos_[i].isInput == ASIOTrue, infos_[i].channelNum, answered,
                                                       types_[i], answered ? BytesOf(types_[i]) : 0);
            if (!why.empty()) {
                error = why;
                Close();
                return false;
            }
        }
        callbacks_.bufferSwitch = &OnBufferSwitch;
        callbacks_.sampleRateDidChange = &OnRateChanged;
        callbacks_.asioMessage = &OnMessage;
        callbacks_.bufferSwitchTimeInfo = &OnBufferSwitchTimeInfo;
        // One ASIO device per process: its callbacks carry nothing that says whose
        // they are (a second one in one app took the first one's place, whose
        // buffers then went unfilled: review, 2026-12-12).
        AsioDevice* none = nullptr;
        if (!g_device.compare_exchange_strong(none, this)) {
            error = "another ASIO device is open in this app already";
            Close();
            return false;
        }
        if (drv_->createBuffers(infos_.data(), static_cast<long>(infos_.size()), frames, &callbacks_) != ASE_OK) {
            char msg[128] = {};
            drv_->getErrorMessage(msg);
            error = "'" + Utf8(name_) + "' refused buffers of " + std::to_string(frames) + " frames" + (msg[0] ? ": " + OneLine(msg) : "");
            g_device.store(nullptr);
            Close();
            return false;
        }
        buffers_ = true;
        inF_.assign(in_, std::vector<float>(frames_));
        outF_.assign(out_, std::vector<float>(frames_));
        inP_.resize(in_);
        outP_.resize(out_);
        for (uint32_t c = 0; c < in_; ++c) inP_[c] = inF_[c].data();
        for (uint32_t c = 0; c < out_; ++c) outP_[c] = outF_[c].data();
        LARGE_INTEGER qf;
        QueryPerformanceFrequency(&qf);
        periodTicks_ = static_cast<int64_t>(static_cast<double>(frames_) / rate_ * qf.QuadPart);
        long li = 0, lo = 0;
        if (drv_->getLatencies(&li, &lo) == ASE_OK) {
            inLat_ = li > static_cast<long>(frames_) ? static_cast<uint32_t>(li) - frames_ : 0;
            outLat_ = lo > static_cast<long>(frames_) ? static_cast<uint32_t>(lo) - frames_ : 0;
        }
        postOutput_ = drv_->outputReady() == ASE_OK;
        char drvName[64] = {};
        drv_->getDriverName(drvName);
        driverName_ = drvName;
        return true;
    }

    bool Start(std::string& error) override {
        stopping_.store(false);
        reopen_.store(false);
        settingsChanged_.store(false);
        // Silence in both halves first: the driver may play them before our first cycle.
        for (uint32_t c = 0; c < out_; ++c)
            for (int h = 0; h < 2; ++h)
                if (infos_[in_ + c].buffers[h]) std::memset(infos_[in_ + c].buffers[h], 0, frames_ * BytesOf(types_[in_ + c]));
        if (drv_->start() != ASE_OK) {
            error = "'" + Utf8(name_) + "' would not start";
            return false;
        }
        started_ = true;
        return true;
    }

    void Stop() override {
        // No new cycle starts; one under way finishes first (the cycle refers to
        // the router's state, which goes away after Stop).
        stopping_.store(true);
        for (int i = 0; i < 1000 && inCycle_.load(); ++i) Sleep(1);
        if (drv_ && started_) drv_->stop();
        started_ = false;
    }

    // Not used: the cycles run in bufferSwitch (RunsCycles).
    bool WaitPeriod(uint32_t) override { return false; }
    void ReadInput(float* const*) override {}
    bool WriteOutput(const float* const*) override { return true; }

    bool RunsCycles() const override { return true; }
    void SetCycle(Cycle f) override { cycle_ = std::move(f); }

    bool Idle(uint32_t ms) override {
        const ULONGLONG until = GetTickCount64() + ms;
        for (;;) {
            if (reopen_.load()) return false;
            const ULONGLONG now = GetTickCount64();
            if (now >= until) return true;
            if (MsgWaitForMultipleObjects(0, nullptr, FALSE, static_cast<DWORD>(until - now), QS_ALLINPUT) == WAIT_OBJECT_0) {
                MSG m;
                while (PeekMessageW(&m, nullptr, 0, 0, PM_REMOVE)) {
                    TranslateMessage(&m);
                    DispatchMessageW(&m);
                }
            }
        }
    }

    bool NeedsReopen() const override { return reopen_.load(); }
    bool SettingsChanged() const override { return settingsChanged_.load(); }
    void ClearReopen() override {
        reopen_.store(false);
        settingsChanged_.store(false);
    }
    uint32_t TakeNotes() override { return notes_.exchange(0); }
    bool CountsGlitches() const override { return true; }
    std::vector<uint32_t> Rates() const override { return rates_; }
    std::vector<uint32_t> SettableRates() const override { return settable_; }
    std::string RateNote() const override { return rateNote_; }
    uint64_t Glitches() const override { return missed_.load(); }

    bool OpenPanel() override { return drv_ && drv_->controlPanel() == ASE_OK; }

    uint32_t Rate() const override { return rate_; }
    uint32_t Frames() const override { return frames_; }
    uint32_t InChannels() const override { return in_; }
    uint32_t OutChannels() const override { return out_; }
    uint32_t InLatency() const override { return inLat_; }
    uint32_t OutLatency() const override { return outLat_; }
    uint32_t MinFrames() const override { return minFrames_; }
    uint32_t MaxFrames() const override { return std::min<uint32_t>(maxFrames_, 4096); }
    std::wstring Name() const override { return name_; }
    std::string Describe() const override {
        std::string d = "ASIO '" + Utf8(name_) + "' " + std::to_string(rate_) + " Hz, " + std::to_string(frames_) + " frames (" +
                        std::to_string(minFrames_) + ".." + std::to_string(maxFrames_) + "), " + std::to_string(in_) + " in, " +
                        std::to_string(out_) + " out, format " + std::to_string(out_ ? types_[in_] : 0);
        if (!note_.empty()) d += "; " + note_;
        return d;
    }

private:
    static constexpr uint32_t kMaxChannels = 32;

    void Close() {
        if (started_) Stop();
        if (drv_ && buffers_) drv_->disposeBuffers();
        buffers_ = false;
        if (g_device.load() == this) g_device.store(nullptr);
        if (drv_) drv_->Release();
        drv_ = nullptr;
        if (window_ && ownWindow_) DestroyWindow(window_);
        window_ = nullptr;
        if (comInit_ && GetCurrentThreadId() == comThread_) CoUninitialize();
        comInit_ = false;
    }

    // --- on the driver's audio thread
    void Switch(long half) {
        inCycle_.store(true);
        if (stopping_.load() || !cycle_) {
            inCycle_.store(false);
            return;
        }
        // The driver's thread runs the whole cycle now: give it the audio
        // priority the router's own clock thread has (once per thread).
        thread_local bool boosted = false;
        if (!boosted && boost_) {
            boosted = true;
            DWORD task = 0;
            if (HANDLE mm = AvSetMmThreadCharacteristicsW(L"Pro Audio", &task)) AvSetMmThreadPriority(mm, AVRT_PRIORITY_CRITICAL);
            ar::FullSpeedThread();  // (laptop test of 1.2.0, 2026-12-22)
        }
        LARGE_INTEGER t0, t1;
        QueryPerformanceCounter(&t0);
        for (uint32_t c = 0; c < in_; ++c) ToFloat(types_[c], infos_[c].buffers[half], inF_[c].data(), frames_);
        cycle_(inP_.data(), outP_.data());
        for (uint32_t c = 0; c < out_; ++c) {
            MakeSafe(outF_[c].data(), frames_);  // never a NaN or a huge value into the interface
            FromFloat(types_[in_ + c], outF_[c].data(), infos_[in_ + c].buffers[half], frames_);
        }
        if (postOutput_ && drv_) drv_->outputReady();
        QueryPerformanceCounter(&t1);
        if (t1.QuadPart - t0.QuadPart > periodTicks_) missed_.fetch_add(1);  // too late for this period
        inCycle_.store(false);
    }

    static void OnBufferSwitch(long index, ASIOBool) {
        if (AsioDevice* d = g_device.load()) d->Switch(index);
    }
    static ASIOTime* OnBufferSwitchTimeInfo(ASIOTime* t, long index, ASIOBool direct) {
        OnBufferSwitch(index, direct);
        return t;
    }
    static void OnRateChanged(ASIOSampleRate) {
        if (AsioDevice* d = g_device.load()) {
            d->settingsChanged_.store(true);
            d->reopen_.store(true);
        }
    }
    static long OnMessage(long selector, long value, void*, double*) {
        AsioDevice* d = g_device.load();
        switch (selector) {
            case kAsioSelectorSupported:
                return value == kAsioResetRequest || value == kAsioEngineVersion || value == kAsioResyncRequest ||
                       value == kAsioLatenciesChanged || value == kAsioBufferSizeChange || value == kAsioSupportsTimeInfo ||
                       value == kAsioOverload;
            case kAsioEngineVersion: return 2;
            case kAsioResetRequest:      // the buffer size or rate changed in the driver's panel
            case kAsioBufferSizeChange:
                if (d) {
                    d->settingsChanged_.store(true);
                    d->reopen_.store(true);
                }
                return 1;
            case kAsioResyncRequest:     // lost sync, or new latencies: open again, keep what was asked
            case kAsioLatenciesChanged:
                if (d) {
                    d->notes_.fetch_or(selector == kAsioResyncRequest ? kNoteResync : kNoteLatency);
                    d->reopen_.store(true);
                }
                return 1;
            case kAsioSupportsTimeInfo: return 0;  // plain bufferSwitch is enough
            case kAsioOverload:
                if (d) d->missed_.fetch_add(1);
                return 1;
            default: return 0;
        }
    }

    IASIO* drv_ = nullptr;
    HWND window_ = nullptr;
    bool ownWindow_ = false;
    bool boost_ = true;
    bool comInit_ = false;
    DWORD comThread_ = 0;
    std::wstring name_;
    std::string driverName_, note_;
    uint32_t in_ = 0, out_ = 0, rate_ = 0, frames_ = 0, inLat_ = 0, outLat_ = 0;
    uint32_t minFrames_ = 0, maxFrames_ = 0;
    long granularity_ = 0;
    std::vector<ASIOBufferInfo> infos_;
    std::vector<ASIOSampleType> types_;
    std::vector<uint32_t> rates_;
    std::vector<uint32_t> settable_;  // the usual rates it takes (for the Settings page)
    std::string rateNote_;            // the rate chosen in Settings could not be set (why)
    ASIOCallbacks callbacks_{};
    bool buffers_ = false, started_ = false, postOutput_ = false;
    Cycle cycle_;
    std::vector<std::vector<float>> inF_, outF_;  // the cycle's float buffers
    std::vector<float*> inP_, outP_;
    int64_t periodTicks_ = 0;
    std::atomic<bool> inCycle_{false}, stopping_{false}, reopen_{false}, settingsChanged_{false};
    std::atomic<uint64_t> missed_{0};
    std::atomic<uint32_t> notes_{0};
};

}  // namespace

std::unique_ptr<Device> MakeAsioDevice() { return std::make_unique<AsioDevice>(); }

void MakeSafe(float* x, uint32_t n) {
    for (uint32_t i = 0; i < n; ++i) x[i] = SafeSample(x[i]);
}

bool ProbeAsioDriver(const std::wstring& name, std::string& error) {
    CLSID clsid;
    if (!FindDriver(name, clsid, error)) return false;
    IASIO* d = nullptr;
    if (FAILED(CoCreateInstance(clsid, nullptr, CLSCTX_INPROC_SERVER, clsid, reinterpret_cast<void**>(&d))) || !d) {
        error = "could not be loaded";
        return false;
    }
    HWND w = CreateWindowExW(0, L"STATIC", L"Hovercraft Audio ASIO probe", 0, 0, 0, 0, 0, HWND_MESSAGE, nullptr, nullptr, nullptr);
    const bool ok = d->init(w) != ASIOFalse;
    if (!ok) {
        char msg[128] = {};
        d->getErrorMessage(msg);
        error = OneLine(msg);
    }
    d->Release();
    if (w) DestroyWindow(w);
    return ok;
}

std::vector<std::wstring> ListAsioDrivers() {
    std::vector<std::wstring> names;
    HKEY root;
    if (RegOpenKeyExW(HKEY_LOCAL_MACHINE, L"SOFTWARE\\ASIO", 0, KEY_READ, &root) != ERROR_SUCCESS) return names;
    for (DWORD i = 0;; ++i) {
        wchar_t name[256];
        DWORD len = 256;
        if (RegEnumKeyExW(root, i, name, &len, nullptr, nullptr, nullptr, nullptr) != ERROR_SUCCESS) break;
        wchar_t text[64] = {};
        DWORD size = sizeof text;
        if (RegGetValueW(root, name, L"CLSID", RRF_RT_REG_SZ, nullptr, text, &size) != ERROR_SUCCESS) continue;
        bool own = false;
        for (const wchar_t* c : kOwnClsids) own = own || _wcsicmp(text, c) == 0;
        if (!own) names.push_back(name);
    }
    RegCloseKey(root);
    return names;
}

}  // namespace ar
