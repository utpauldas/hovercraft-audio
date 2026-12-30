// Hovercraft Audio - the computer's own sound device through WASAPI.
// Copyright (C) 2026 Samz Paul. Licensed under the GNU GPL version 3.
//
// Two ways in. "shared" is the default: other programs must keep their sound
// on that device (owner, 2026-12-10). "auto" tries exclusive first, then shared;
// "exclusive" only when asked for by name.
//   exclusive  Windows' mixer and its effects (Nahimic and the like) are
//              bypassed; the device's own period is our clock. Needs "Allow
//              applications to take exclusive control" on in Windows' sound
//              settings, and blocks other programs' sound on that device.
//   shared     Windows' low-latency shared engine (IAudioClient3): other
//              programs keep playing; the rate is Windows' mix rate and the
//              period the smallest the driver offers.
// The output stream drives the cycle; the input stream, when opened, is read
// on the same tick through a small FIFO.
#include <windows.h>
#include <initguid.h>
#include <audioclient.h>
#include <functiondiscoverykeys_devpkey.h>
#include <ks.h>
#include <ksmedia.h>
#include <mmdeviceapi.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <condition_variable>
#include <cstring>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#include "device.h"
#include "drift_buffer.h"

namespace ar {
namespace {

enum class Kind { F32, I32, I32in24, I24, I16 };

// The two sample-format GUIDs (KSDATAFORMAT_SUBTYPE_IEEE_FLOAT / _PCM).
const GUID kSubFloat = {0x00000003, 0x0000, 0x0010, {0x80, 0x00, 0x00, 0xaa, 0x00, 0x38, 0x9b, 0x71}};
const GUID kSubPcm = {0x00000001, 0x0000, 0x0010, {0x80, 0x00, 0x00, 0xaa, 0x00, 0x38, 0x9b, 0x71}};

const char* KindName(Kind k) {
    switch (k) {
        case Kind::F32: return "float32";
        case Kind::I32: return "int32";
        case Kind::I32in24: return "int24-in-32";
        case Kind::I24: return "int24";
        case Kind::I16: return "int16";
    }
    return "?";
}

template <class T>
void SafeRelease(T*& p) {
    if (p) {
        p->Release();
        p = nullptr;
    }
}

std::string Utf8(const std::wstring& w) {
    int n = WideCharToMultiByte(CP_UTF8, 0, w.c_str(), -1, nullptr, 0, nullptr, nullptr);
    if (n <= 1) return {};
    std::string s(static_cast<size_t>(n - 1), '\0');
    WideCharToMultiByte(CP_UTF8, 0, w.c_str(), -1, s.data(), n, nullptr, nullptr);
    return s;
}

std::string Hex(HRESULT hr) {
    char buf[16];
    wsprintfA(buf, "0x%08lX", static_cast<unsigned long>(hr));
    return buf;
}

WAVEFORMATEXTENSIBLE MakeFormat(Kind k, uint32_t rate, uint16_t channels, DWORD mask) {
    WAVEFORMATEXTENSIBLE f{};
    f.Format.wFormatTag = WAVE_FORMAT_EXTENSIBLE;
    f.Format.nChannels = channels;
    f.Format.nSamplesPerSec = rate;
    uint16_t bits = 32, valid = 32;
    switch (k) {
        case Kind::F32: bits = 32; valid = 32; break;
        case Kind::I32: bits = 32; valid = 32; break;
        case Kind::I32in24: bits = 32; valid = 24; break;
        case Kind::I24: bits = 24; valid = 24; break;
        case Kind::I16: bits = 16; valid = 16; break;
    }
    f.Format.wBitsPerSample = bits;
    f.Format.nBlockAlign = static_cast<WORD>(channels * bits / 8);
    f.Format.nAvgBytesPerSec = rate * f.Format.nBlockAlign;
    f.Format.cbSize = sizeof(WAVEFORMATEXTENSIBLE) - sizeof(WAVEFORMATEX);
    f.Samples.wValidBitsPerSample = valid;
    f.dwChannelMask = mask;
    f.SubFormat = k == Kind::F32 ? kSubFloat : kSubPcm;
    return f;
}

// The sample kind of a format Windows hands us (the shared mix format).
bool KindOf(const WAVEFORMATEX* f, Kind& k) {
    bool isFloat = f->wFormatTag == WAVE_FORMAT_IEEE_FLOAT;
    bool isPcm = f->wFormatTag == WAVE_FORMAT_PCM;
    if (f->wFormatTag == WAVE_FORMAT_EXTENSIBLE) {
        const auto* x = reinterpret_cast<const WAVEFORMATEXTENSIBLE*>(f);
        isFloat = IsEqualGUID(x->SubFormat, kSubFloat);
        isPcm = IsEqualGUID(x->SubFormat, kSubPcm);
    }
    if (isFloat && f->wBitsPerSample == 32) k = Kind::F32;
    else if (isPcm && f->wBitsPerSample == 16) k = Kind::I16;
    else if (isPcm && f->wBitsPerSample == 24) k = Kind::I24;
    else if (isPcm && f->wBitsPerSample == 32) k = Kind::I32;
    else return false;
    return true;
}

inline float Clamp1(float x) { return x > 1.0f ? 1.0f : (x < -1.0f ? -1.0f : x); }

void Encode(Kind k, const float* const* src, uint32_t channels, uint32_t frames, BYTE* dst) {
    for (uint32_t i = 0; i < frames; ++i) {
        for (uint32_t c = 0; c < channels; ++c) {
            const float x = Clamp1(src[c][i]);
            switch (k) {
                case Kind::F32:
                    std::memcpy(dst, &x, 4);
                    dst += 4;
                    break;
                case Kind::I32:
                case Kind::I32in24: {
                    const int32_t v = static_cast<int32_t>(std::lrint(static_cast<double>(x) * 2147483647.0));
                    std::memcpy(dst, &v, 4);
                    dst += 4;
                    break;
                }
                case Kind::I24: {
                    const int32_t v = static_cast<int32_t>(std::lrint(x * 8388607.0f));
                    dst[0] = static_cast<BYTE>(v);
                    dst[1] = static_cast<BYTE>(v >> 8);
                    dst[2] = static_cast<BYTE>(v >> 16);
                    dst += 3;
                    break;
                }
                case Kind::I16: {
                    const int16_t v = static_cast<int16_t>(std::lrint(x * 32767.0f));
                    std::memcpy(dst, &v, 2);
                    dst += 2;
                    break;
                }
            }
        }
    }
}

void Decode(Kind k, const BYTE* src, uint32_t channels, uint32_t frames, float* interleaved) {
    const uint32_t n = frames * channels;
    for (uint32_t i = 0; i < n; ++i) {
        switch (k) {
            case Kind::F32: {
                float v;
                std::memcpy(&v, src, 4);
                interleaved[i] = v;
                src += 4;
                break;
            }
            case Kind::I32:
            case Kind::I32in24: {
                int32_t v;
                std::memcpy(&v, src, 4);
                interleaved[i] = static_cast<float>(v / 2147483648.0);
                src += 4;
                break;
            }
            case Kind::I24: {
                int32_t v = src[0] | (src[1] << 8) | (static_cast<int8_t>(src[2]) << 16);
                interleaved[i] = v / 8388608.0f;
                src += 3;
                break;
            }
            case Kind::I16: {
                int16_t v;
                std::memcpy(&v, src, 2);
                interleaved[i] = v / 32768.0f;
                src += 2;
                break;
            }
        }
    }
}

std::wstring FriendlyName(IMMDevice* dev) {
    std::wstring name;
    IPropertyStore* props = nullptr;
    if (SUCCEEDED(dev->OpenPropertyStore(STGM_READ, &props))) {
        PROPVARIANT v;
        PropVariantInit(&v);
        if (SUCCEEDED(props->GetValue(PKEY_Device_FriendlyName, &v)) && v.vt == VT_LPWSTR) {
            name = v.pwszVal;
        }
        PropVariantClear(&v);
        props->Release();
    }
    return name;
}

std::wstring DeviceId(IMMDevice* dev) {
    std::wstring id;
    LPWSTR text = nullptr;
    if (dev && SUCCEEDED(dev->GetId(&text)) && text) {
        id = text;
        CoTaskMemFree(text);
    }
    return id;
}

// Errors that mean the device went away or changed under the stream
// (unplugged, a new format in Windows' settings, Windows' audio restarted): a
// routine reopen, not a problem to report.
bool DeviceGone(HRESULT hr) {
    return hr == AUDCLNT_E_DEVICE_INVALIDATED || hr == AUDCLNT_E_SERVICE_NOT_RUNNING ||
           hr == static_cast<HRESULT>(0x88890026L) /* AUDCLNT_E_RESOURCES_INVALIDATED */;
}

// Hears Windows' default device change (1.0.0 bug round, 2026-12-13). Windows
// calls it on a thread of its own: it only sets a flag and wakes the cycle (a
// copy of the output's event handle, its own, so it stays valid however late a
// call comes). Close() unregisters it first; Windows returns from that only when
// no call is under way.
class DefaultWatch final : public IMMNotificationClient {
public:
    DefaultWatch(DefaultFollow follow, HANDLE wake) : follow_(std::move(follow)), wake_(wake) {}
    ~DefaultWatch() {
        if (wake_) CloseHandle(wake_);
    }
    uint32_t Changed() const { return changed_.load(); }  // DefaultFollow bits
    void Clear() { changed_.store(0); }

    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID riid, void** out) override {
        if (riid == __uuidof(IUnknown) || riid == __uuidof(IMMNotificationClient)) {
            *out = static_cast<IMMNotificationClient*>(this);
            AddRef();
            return S_OK;
        }
        *out = nullptr;
        return E_NOINTERFACE;
    }
    ULONG STDMETHODCALLTYPE AddRef() override { return ++refs_; }
    ULONG STDMETHODCALLTYPE Release() override {
        const ULONG r = --refs_;
        if (!r) delete this;
        return r;
    }
    HRESULT STDMETHODCALLTYPE OnDefaultDeviceChanged(EDataFlow flow, ERole role, LPCWSTR id) override {
        if (role != eConsole || (flow != eRender && flow != eCapture)) return S_OK;
        if (const uint32_t bit = follow_.Change(flow == eRender, id)) {
            changed_.fetch_or(bit);
            if (wake_) SetEvent(wake_);
        }
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE OnDeviceStateChanged(LPCWSTR, DWORD) override { return S_OK; }
    HRESULT STDMETHODCALLTYPE OnDeviceAdded(LPCWSTR) override { return S_OK; }
    HRESULT STDMETHODCALLTYPE OnDeviceRemoved(LPCWSTR) override { return S_OK; }
    HRESULT STDMETHODCALLTYPE OnPropertyValueChanged(LPCWSTR, const PROPERTYKEY) override { return S_OK; }

private:
    const DefaultFollow follow_;  // never changed after it is made
    HANDLE wake_;
    std::atomic<uint32_t> changed_{0};
    std::atomic<ULONG> refs_{1};
};

// One stream, input or output, exclusive or shared.
struct Stream {
    IMMDevice* dev = nullptr;
    IAudioClient* client = nullptr;
    HANDLE event = nullptr;
    Kind kind = Kind::F32;
    bool shared = false;
    uint32_t rate = 0;
    uint32_t channels = 0;
    uint32_t frames = 0;        // one period
    // The periods it could have run at (the Settings tab offers only these:
    // a built-in chip in shared mode often has 480 alone, and 64 or 1024 were
    // offered and quietly became 480: laptop, 2026-12-13). 0: not known.
    uint32_t minFrames = 0, maxFrames = 0;
    uint32_t bufferFrames = 0;  // the whole endpoint buffer
    uint32_t latency = 0;
    std::wstring name;

    void Close() {
        minFrames = maxFrames = 0;
        if (client) client->Stop();
        SafeRelease(client);
        SafeRelease(dev);
        if (event) {
            CloseHandle(event);
            event = nullptr;
        }
    }

    bool Find(IMMDeviceEnumerator* en, EDataFlow flow, const std::wstring& id, std::string& error) {
        HRESULT hr = id.empty() ? en->GetDefaultAudioEndpoint(flow, eConsole, &dev) : en->GetDevice(id.c_str(), &dev);
        if (FAILED(hr)) {
            error = flow == eRender ? "no output device" : "no input device";
            return false;
        }
        name = FriendlyName(dev);
        return true;
    }

    // What Windows' shared engine offers on that device, without opening a
    // stream: its smallest and largest period (frames at its own rate) and that
    // rate. These are the buffers at which other programs keep their sound; the
    // window marks them with a tick also while the device is held alone (1.2.2).
    // False: not known.
    // aloneMin: the device's own smallest period (frames at that rate), the
    // smallest buffer it can run at when held alone (a laptop's Realtek chip:
    // 3 ms, 144 frames at 48 kHz; smaller sizes asked for became that one).
    static bool SharedPeriods(IMMDeviceEnumerator* en, EDataFlow flow, const std::wstring& id, uint32_t& mn, uint32_t& mx,
                              uint32_t& mixRate, uint32_t& aloneMin) {
        mn = mx = mixRate = aloneMin = 0;
        Stream probe;
        std::string unused;
        if (!probe.Find(en, flow, id, unused)) return false;
        IAudioClient3* c3 = nullptr;
        if (SUCCEEDED(probe.dev->Activate(__uuidof(IAudioClient3), CLSCTX_ALL, nullptr, reinterpret_cast<void**>(&c3))) && c3) {
            WAVEFORMATEX* mix = nullptr;
            if (SUCCEEDED(c3->GetMixFormat(&mix)) && mix) {
                mixRate = mix->nSamplesPerSec;
                UINT32 def = 0, fund = 0, lo = 0, hi = 0;
                if (SUCCEEDED(c3->GetSharedModeEnginePeriod(mix, &def, &fund, &lo, &hi)) && lo && hi >= lo) {
                    mn = lo;
                    mx = hi;
                } else {
                    mn = mx = def ? def : mixRate / 100;  // as OpenShared falls back: Windows' normal 10 ms
                }
                REFERENCE_TIME devDef = 0, devMin = 0;
                if (SUCCEEDED(c3->GetDevicePeriod(&devDef, &devMin)) && devMin > 0)
                    aloneMin = static_cast<uint32_t>((devMin * mixRate + 9999999) / 10000000);
                CoTaskMemFree(mix);
            }
            c3->Release();
        }
        probe.Close();
        return mn != 0;
    }

    bool Finish(bool withEvent = true) {
        UINT32 n = 0;
        client->GetBufferSize(&n);
        bufferFrames = n;
        if (!shared) frames = n;
        REFERENCE_TIME lat = 0;
        client->GetStreamLatency(&lat);
        latency = static_cast<uint32_t>(lat * rate / 10000000);
        if (withEvent) {
            event = CreateEventW(nullptr, FALSE, FALSE, nullptr);
            client->SetEventHandle(event);
        }
        return true;
    }

    // Shared, Windows' normal engine, at `wantRate` whatever the device's own
    // rate: Windows converts it, as it does for an app's sound (app_capture).
    // A microphone at 44.1 kHz beside speakers at 48 kHz was refused outright
    // (1.0.0 bug round, 2026-12-13). Read without an event, in 10 ms packets,
    // from a 100 ms buffer.
    bool OpenConverted(IMMDeviceEnumerator* en, EDataFlow flow, const std::wstring& id, uint32_t wantRate,
                       std::string& error) {
        if (!Find(en, flow, id, error)) return false;
        HRESULT hr = dev->Activate(__uuidof(IAudioClient), CLSCTX_ALL, nullptr, reinterpret_cast<void**>(&client));
        if (FAILED(hr)) {
            error = "cannot open the device in shared mode";
            return false;
        }
        WAVEFORMATEX* mix = nullptr;
        if (FAILED(client->GetMixFormat(&mix)) || !mix) {
            error = "no shared mix format";
            return false;
        }
        channels = mix->nChannels;
        DWORD mask = channels == 1 ? KSAUDIO_SPEAKER_MONO : KSAUDIO_SPEAKER_STEREO;
        if (mix->wFormatTag == WAVE_FORMAT_EXTENSIBLE) mask = reinterpret_cast<WAVEFORMATEXTENSIBLE*>(mix)->dwChannelMask;
        CoTaskMemFree(mix);
        WAVEFORMATEXTENSIBLE fmt = MakeFormat(Kind::F32, wantRate, static_cast<uint16_t>(channels), mask);
        hr = client->Initialize(AUDCLNT_SHAREMODE_SHARED,
                                AUDCLNT_STREAMFLAGS_AUTOCONVERTPCM | AUDCLNT_STREAMFLAGS_SRC_DEFAULT_QUALITY, 1000000, 0,
                                &fmt.Format, nullptr);
        if (FAILED(hr)) {
            error = "'" + Utf8(name) + "' would not convert to " + std::to_string(wantRate) + " Hz (" + Hex(hr) + ")";
            return false;
        }
        kind = Kind::F32;
        rate = wantRate;
        shared = true;
        REFERENCE_TIME def = 0, mn = 0;
        client->GetDevicePeriod(&def, &mn);
        frames = def > 0 ? static_cast<uint32_t>((def * wantRate + 9999999) / 10000000) : wantRate / 100;  // one packet
        return Finish(false);
    }

    // Shared output at `wantRate` (the rate chosen in Settings) when Windows'
    // own rate is another: Windows converts it, event-driven, one engine period
    // a time (owner, 2026-12-13: the user sets the rate; Windows' own setting
    // stays as it is).
    bool OpenSharedAt(IMMDeviceEnumerator* en, EDataFlow flow, const std::wstring& id, uint32_t wantRate,
                      std::string& error) {
        if (!Find(en, flow, id, error)) return false;
        HRESULT hr = dev->Activate(__uuidof(IAudioClient), CLSCTX_ALL, nullptr, reinterpret_cast<void**>(&client));
        if (FAILED(hr)) {
            error = "cannot open the device in shared mode";
            return false;
        }
        WAVEFORMATEX* mix = nullptr;
        if (FAILED(client->GetMixFormat(&mix)) || !mix) {
            error = "no shared mix format";
            return false;
        }
        channels = mix->nChannels;
        DWORD mask = channels == 1 ? KSAUDIO_SPEAKER_MONO : KSAUDIO_SPEAKER_STEREO;
        if (mix->wFormatTag == WAVE_FORMAT_EXTENSIBLE) mask = reinterpret_cast<WAVEFORMATEXTENSIBLE*>(mix)->dwChannelMask;
        CoTaskMemFree(mix);
        WAVEFORMATEXTENSIBLE fmt = MakeFormat(Kind::F32, wantRate, static_cast<uint16_t>(channels), mask);
        hr = client->Initialize(AUDCLNT_SHAREMODE_SHARED,
                                AUDCLNT_STREAMFLAGS_EVENTCALLBACK | AUDCLNT_STREAMFLAGS_AUTOCONVERTPCM |
                                    AUDCLNT_STREAMFLAGS_SRC_DEFAULT_QUALITY,
                                0, 0, &fmt.Format, nullptr);
        if (FAILED(hr)) {
            error = "Windows would not convert '" + Utf8(name) + "' to " + std::to_string(wantRate) + " Hz (" + Hex(hr) + ")";
            return false;
        }
        kind = Kind::F32;
        rate = wantRate;
        shared = true;
        REFERENCE_TIME def = 0, mn = 0;
        client->GetDevicePeriod(&def, &mn);
        frames = def > 0 ? static_cast<uint32_t>((def * wantRate + 9999999) / 10000000) : wantRate / 100;
        minFrames = maxFrames = frames;  // Windows' own period, converted: no other
        return Finish();
    }

    // Exclusive at `wantRate`, period close to `wantFrames`.
    bool OpenExclusive(IMMDeviceEnumerator* en, EDataFlow flow, const std::wstring& id, uint32_t wantRate,
                       uint32_t wantFrames, std::string& error) {
        if (!Find(en, flow, id, error)) return false;
        HRESULT hr = dev->Activate(__uuidof(IAudioClient), CLSCTX_ALL, nullptr, reinterpret_cast<void**>(&client));
        if (FAILED(hr)) {
            error = "cannot open the device";
            return false;
        }
        WAVEFORMATEX* mix = nullptr;
        client->GetMixFormat(&mix);
        channels = mix ? mix->nChannels : 2;
        DWORD mask = channels == 1 ? KSAUDIO_SPEAKER_MONO : KSAUDIO_SPEAKER_STEREO;
        if (mix && mix->wFormatTag == WAVE_FORMAT_EXTENSIBLE)
            mask = reinterpret_cast<WAVEFORMATEXTENSIBLE*>(mix)->dwChannelMask;
        CoTaskMemFree(mix);

        const Kind kinds[] = {Kind::F32, Kind::I32in24, Kind::I32, Kind::I24, Kind::I16};
        WAVEFORMATEXTENSIBLE fmt{};
        bool found = false;
        HRESULT lastHr = S_OK;
        for (Kind k : kinds) {
            fmt = MakeFormat(k, wantRate, static_cast<uint16_t>(channels), mask);
            lastHr = client->IsFormatSupported(AUDCLNT_SHAREMODE_EXCLUSIVE, &fmt.Format, nullptr);
            if (lastHr == S_OK) {
                kind = k;
                found = true;
                break;
            }
        }
        const std::string who = "'" + Utf8(name) + "'";
        if (!found) {
            if (lastHr == AUDCLNT_E_DEVICE_IN_USE)
                error = who + " is held by another program in exclusive mode";
            else if (lastHr == AUDCLNT_E_EXCLUSIVE_MODE_NOT_ALLOWED)
                error = who + ": exclusive mode is turned off in Windows' sound settings";
            else
                error = who + " does not take " + std::to_string(wantRate) + " Hz in exclusive mode (" + Hex(lastHr) + ")";
            return false;
        }
        rate = wantRate;
        REFERENCE_TIME defPeriod = 0, minPeriod = 0;
        client->GetDevicePeriod(&defPeriod, &minPeriod);
        REFERENCE_TIME period = static_cast<REFERENCE_TIME>(10000000.0 * wantFrames / rate + 0.5);
        if (period < minPeriod) period = minPeriod;
        hr = client->Initialize(AUDCLNT_SHAREMODE_EXCLUSIVE, AUDCLNT_STREAMFLAGS_EVENTCALLBACK, period, period,
                                &fmt.Format, nullptr);
        if (hr == AUDCLNT_E_BUFFER_SIZE_NOT_ALIGNED) {
            UINT32 aligned = 0;
            client->GetBufferSize(&aligned);
            SafeRelease(client);
            period = static_cast<REFERENCE_TIME>(10000000.0 * aligned / rate + 0.5);
            hr = dev->Activate(__uuidof(IAudioClient), CLSCTX_ALL, nullptr, reinterpret_cast<void**>(&client));
            if (SUCCEEDED(hr))
                hr = client->Initialize(AUDCLNT_SHAREMODE_EXCLUSIVE, AUDCLNT_STREAMFLAGS_EVENTCALLBACK, period, period,
                                        &fmt.Format, nullptr);
        }
        if (FAILED(hr)) {
            error = who + (hr == AUDCLNT_E_DEVICE_IN_USE ? " is held by another program" : " refused exclusive mode (" + Hex(hr) + ")");
            return false;
        }
        shared = false;
        return Finish();
    }

    // Shared, Windows' low-latency engine: its rate, its smallest period >= wantFrames.
    bool OpenShared(IMMDeviceEnumerator* en, EDataFlow flow, const std::wstring& id, uint32_t wantFrames,
                    std::string& error) {
        if (!Find(en, flow, id, error)) return false;
        IAudioClient3* c3 = nullptr;
        HRESULT hr = dev->Activate(__uuidof(IAudioClient3), CLSCTX_ALL, nullptr, reinterpret_cast<void**>(&c3));
        if (FAILED(hr)) {
            error = "cannot open the device in shared mode";
            return false;
        }
        client = c3;
        WAVEFORMATEX* mix = nullptr;
        if (FAILED(c3->GetMixFormat(&mix)) || !mix) {
            error = "no shared mix format";
            return false;
        }
        if (!KindOf(mix, kind)) {
            CoTaskMemFree(mix);
            error = "unknown shared mix format";
            return false;
        }
        channels = mix->nChannels;
        rate = mix->nSamplesPerSec;
        UINT32 def = 0, fund = 0, mn = 0, mx = 0;
        hr = c3->GetSharedModeEnginePeriod(mix, &def, &fund, &mn, &mx);
        UINT32 period = def;
        if (SUCCEEDED(hr) && fund) {
            period = mn;
            while (period < wantFrames && period + fund <= mx) period += fund;
            minFrames = mn;
            maxFrames = mx;
            hr = c3->InitializeSharedAudioStream(AUDCLNT_STREAMFLAGS_EVENTCALLBACK, period, mix, nullptr);
        }
        if (FAILED(hr)) {
            // The driver has no small periods: Windows' normal shared stream.
            period = def ? def : rate / 100;
            minFrames = maxFrames = period;
            hr = c3->Initialize(AUDCLNT_SHAREMODE_SHARED, AUDCLNT_STREAMFLAGS_EVENTCALLBACK, 0, 0, mix, nullptr);
        }
        CoTaskMemFree(mix);
        if (FAILED(hr)) {
            error = "'" + Utf8(name) + "' refused shared mode (" + Hex(hr) + ")";
            return false;
        }
        shared = true;
        frames = period;
        return Finish();
    }
};

class WasapiDevice final : public Device {
public:
    ~WasapiDevice() override { Close(); }

    bool Open(const DeviceConfig& cfg, std::string& error) override {
        CoInitializeEx(nullptr, COINIT_MULTITHREADED);
        HRESULT hr = CoCreateInstance(__uuidof(MMDeviceEnumerator), nullptr, CLSCTX_ALL, __uuidof(IMMDeviceEnumerator),
                                      reinterpret_cast<void**>(&en_));
        if (FAILED(hr)) {
            error = "no Windows audio";
            return false;
        }
        // What Windows shares on this device (the window's ticks), and its own rate.
        uint32_t mixRate = 0;
        Stream::SharedPeriods(en_, eRender, cfg.renderId, sharedMin_, sharedMax_, mixRate, aloneMin_);
        // Alone (exclusive) at the rate chosen in Settings; none chosen: at
        // Windows' own rate for the device, the one it plays at when shared, so
        // that the apps do not have to change their rate with the buffer (1.2.2;
        // before, 48000 whatever the device's own).
        const uint32_t wantRate = cfg.chosenRate ? cfg.chosenRate : mixRate ? mixRate : cfg.rate ? cfg.rate : 48000;
        const uint32_t wantFrames = cfg.frames ? cfg.frames : 128;
        bool ok = false;
        std::string exErr;
        rateNote_.clear();
        note_.clear();
        aloneNote_.clear();
        alone_ = false;
        converted_ = 0;
        // "auto" (a buffer for Hovercraft Audio alone, from the window's Settings)
        // asks for the device alone only at a buffer Windows does not share: on a
        // device that shares that size too (another default device, a headset),
        // other programs keep their sound.
        const bool tryAlone = cfg.mode == "exclusive" || (cfg.mode == "auto" && (!sharedMin_ || wantFrames < sharedMin_));
        if (tryAlone) {
            ok = out_.OpenExclusive(en_, eRender, cfg.renderId, wantRate, wantFrames, exErr);
            if (!ok) out_.Close();
            alone_ = ok;
        }
        if (!ok && cfg.mode != "exclusive") {
            ok = out_.OpenShared(en_, eRender, cfg.renderId, wantFrames, error);
            if (ok && !exErr.empty()) {
                note_ = "exclusive not possible: " + exErr;
                aloneNote_ = exErr;  // said in the window's Settings: it plays shared, and why
            }
            // The rate chosen in Settings, when Windows runs another: Windows
            // converts it. One it would not take plays at Windows' own rate.
            if (ok && cfg.chosenRate && out_.rate != cfg.chosenRate) {
                const uint32_t own = out_.rate;
                out_.Close();
                std::string convErr;
                if (out_.OpenSharedAt(en_, eRender, cfg.renderId, cfg.chosenRate, convErr)) {
                    converted_ = own;
                } else {
                    out_.Close();
                    ok = out_.OpenShared(en_, eRender, cfg.renderId, wantFrames, error);
                    rateNote_ = convErr + ": it plays at Windows' own " + std::to_string(own) + " Hz";
                }
            }
        } else if (!ok) {
            error = exErr;
        }
        if (!ok) {
            Close();
            return false;
        }
        hr = out_.client->GetService(__uuidof(IAudioRenderClient), reinterpret_cast<void**>(&render_));
        if (FAILED(hr)) {
            error = "no render service";
            Close();
            return false;
        }
        frames_ = out_.frames;
        if (frames_ > 4096) {
            error = "the device's period is too long (" + std::to_string(frames_) + " frames)";
            Close();
            return false;
        }
        if (cfg.capture) {
            std::string capErr;
            bool capOk = out_.shared ? in_.OpenShared(en_, eCapture, cfg.captureId, frames_, capErr)
                                     : in_.OpenExclusive(en_, eCapture, cfg.captureId, out_.rate, frames_, capErr);
            if (!capOk || in_.rate != out_.rate) {
                // A microphone at another rate than the speakers (or, beside an
                // exclusive output, one that does not take its rate in exclusive
                // mode) was refused: Windows converts it now (1.0.0 bug round,
                // 2026-12-13). A missing microphone stays missing.
                const uint32_t ownRate = capOk ? in_.rate : 0;
                in_.Close();
                std::string convErr;
                if (in_.OpenConverted(en_, eCapture, cfg.captureId, out_.rate, convErr)) {
                    capOk = true;
                    inNote_ = ownRate ? "converted from " + std::to_string(ownRate) + " Hz" : "shared, converted";
                } else {
                    capOk = false;
                    if (ownRate)
                        capErr = "input runs at " + std::to_string(ownRate) + " Hz, output at " + std::to_string(out_.rate) +
                                 ", and " + convErr;
                }
            }
            if (capOk && SUCCEEDED(in_.client->GetService(__uuidof(IAudioCaptureClient),
                                                          reinterpret_cast<void**>(&capture_)))) {
                inChannels_ = in_.channels;
                // The target leaves room for a whole packet of the microphone: a
                // 480-frame packet beside a 128-frame output ran it dry (a click)
                // (1.0.0 bug round, 2026-12-13).
                drift_.Reset(in_.channels, frames_, in_.frames);
            } else {
                inError_ = capErr.empty() ? "no capture service" : capErr;
                SafeRelease(capture_);
                in_.Close();
                // Taken by another program for a moment (Mixxx looking at its
                // devices took it as the router opened again: laptop test of 1.1.0,
                // 2026-12-22), it stayed missing for good. Looked at again now and
                // then, off the clock thread; free again: opened again with it.
                StartMicWatch(cfg.captureId, out_.rate);
            }
        }
        // Following Windows' default device (the router always does; the driver
        // when device.txt names no device): unplugging the speakers, or headphones
        // that become the default, reopens on the new default.
        DefaultFollow follow;
        follow.output = cfg.renderId.empty();
        follow.input = cfg.capture && cfg.captureId.empty();
        if (follow.output || follow.input) {
            if (follow.output) follow.outId = DeviceId(out_.dev);
            if (follow.input && capture_) follow.inId = DeviceId(in_.dev);
            HANDLE wake = nullptr;
            if (out_.event)
                DuplicateHandle(GetCurrentProcess(), out_.event, GetCurrentProcess(), &wake, 0, FALSE, DUPLICATE_SAME_ACCESS);
            auto* w = new DefaultWatch(follow, wake);
            if (SUCCEEDED(en_->RegisterEndpointNotificationCallback(w))) watch_ = w;
            else w->Release();
        }
        return true;
    }

    bool Start(std::string& error) override {
        // One period of silence first, so the device never waits for us.
        BYTE* data = nullptr;
        if (SUCCEEDED(render_->GetBuffer(frames_, &data))) render_->ReleaseBuffer(frames_, AUDCLNT_BUFFERFLAGS_SILENT);
        if (FAILED(out_.client->Start())) {
            error = "the output would not start";
            return false;
        }
        if (capture_ && FAILED(in_.client->Start())) {
            SafeRelease(capture_);
            in_.Close();
            inError_ = "the input would not start";
        }
        if (capture_) drift_.Reset(in_.channels, frames_, in_.frames);
        inDead_ = false;
        inWatch_.Start(GetTickCount64());
        return true;
    }

    void Stop() override {
        // Reset after Stop: what was still queued (the output's last periods, the
        // microphone's old packets) came through again at the next Start, a
        // click (1.0.0 bug round, 2026-12-13).
        if (out_.client) {
            out_.client->Stop();
            out_.client->Reset();
        }
        if (in_.client) {
            in_.client->Stop();
            in_.client->Reset();
        }
    }

    bool WaitPeriod(uint32_t timeoutMs) override {
        if (NeedsReopen()) {
            // A caller that only loops on false must not spin.
            Sleep(std::min<uint32_t>(timeoutMs, 10));
            return false;
        }
        const DWORD w = WaitForSingleObject(out_.event, timeoutMs);
        if (NeedsReopen()) return false;  // (woken by the default device's change)
        if (w == WAIT_OBJECT_0) return true;
        // No period: unplugged? Then that is the reason (a routine reopen).
        UINT32 padding = 0;
        const HRESULT hr = out_.client->GetCurrentPadding(&padding);
        if (FAILED(hr) && DeviceGone(hr)) reopen_.fetch_or(kOutputGone);
        return false;
    }

    void ReadInput(float* const* in) override {
        // The channels the caller was told at Open, every time: a microphone that
        // would not start again, or stopped, left the caller's input as it was,
        // and an app played the last period over and over (a buzz) (1.0.0 bug
        // round, 2026-12-13).
        const uint32_t ch = inChannels_;
        if (!ch) return;
        if (!capture_ || inDead_) {
            for (uint32_t c = 0; c < ch; ++c) std::memset(in[c], 0, frames_ * sizeof(float));
            return;
        }
        UINT32 packet = 0, packets = 0;
        HRESULT hr;
        while (SUCCEEDED(hr = capture_->GetNextPacketSize(&packet)) && packet) {
            BYTE* data = nullptr;
            UINT32 got = 0;
            DWORD flags = 0;
            if (FAILED(hr = capture_->GetBuffer(&data, &got, &flags, nullptr, nullptr))) break;
            if (flags & AUDCLNT_BUFFERFLAGS_SILENT) {
                drift_.Push(nullptr, got);
            } else {
                packet_.resize(static_cast<size_t>(got) * ch);
                Decode(in_.kind, data, ch, got, packet_.data());
                drift_.Push(packet_.data(), got);
            }
            ++packets;
            if (FAILED(hr = capture_->ReleaseBuffer(got))) break;
        }
        // The microphone failed (unplugged, a new format) or stopped giving sound
        // while the speakers play on: before, it stayed silent for good and
        // nothing said why. Now the device asks to be opened again (WaitPeriod
        // says so next) (1.0.0 bug round, 2026-12-13).
        if (FAILED(hr) || inWatch_.Stopped(packets, GetTickCount64())) {
            inDead_ = true;
            inHr_.store(FAILED(hr) ? hr : 0);
            reopen_.fetch_or(kInputGone);
        }
        // The microphone may run on another device's clock than the speakers: the
        // drift buffer follows it, without silent periods or skips (2026-12-12).
        drift_.Pull(in);
    }

    bool WriteOutput(const float* const* out) override {
        HRESULT hr;
        if (out_.shared) {
            UINT32 padding = 0;
            if (FAILED(hr = out_.client->GetCurrentPadding(&padding))) return OutputFailed(hr);
            if (out_.bufferFrames - padding < frames_) return true;  // full: skip this period
        }
        BYTE* data = nullptr;
        if (FAILED(hr = render_->GetBuffer(frames_, &data))) return OutputFailed(hr);
        Encode(out_.kind, out, out_.channels, frames_, data);
        if (FAILED(hr = render_->ReleaseBuffer(frames_, 0))) return OutputFailed(hr);
        return true;
    }

    bool NeedsReopen() const override { return reopen_.load() != 0 || (watch_ && watch_->Changed() != 0); }

    // The microphone could not be had: looked at again after 5, 10, 20, 40 s and
    // then every minute, on a thread of its own (opening a device takes a while).
    void StartMicWatch(const std::wstring& id, uint32_t rate) {
        StopMicWatch();
        micStop_ = false;
        micThread_ = std::thread([this, id, rate] {
            CoInitializeEx(nullptr, COINIT_MULTITHREADED);
            IMMDeviceEnumerator* en = nullptr;
            CoCreateInstance(__uuidof(MMDeviceEnumerator), nullptr, CLSCTX_ALL, __uuidof(IMMDeviceEnumerator),
                             reinterpret_cast<void**>(&en));
            int wait = 5;
            while (en) {
                {
                    std::unique_lock<std::mutex> l(micMu_);
                    if (micCv_.wait_for(l, std::chrono::seconds(wait), [this] { return micStop_; })) break;
                }
                Stream probe;
                std::string err;
                const bool free = probe.OpenSharedAt(en, eCapture, id, rate, err);
                probe.Close();
                if (free) {
                    reopen_.fetch_or(kInputBack);
                    SetEvent(out_.event);  // (wakes the clock thread's wait)
                    break;
                }
                wait = std::min(wait * 2, 60);
            }
            SafeRelease(en);
            CoUninitialize();
        });
    }

    void StopMicWatch() {
        if (!micThread_.joinable()) return;
        {
            std::lock_guard<std::mutex> l(micMu_);
            micStop_ = true;
        }
        micCv_.notify_all();
        micThread_.join();
    }
    std::string ReopenReason() const override {
        const uint32_t why = reopen_.load(), def = watch_ ? watch_->Changed() : 0;
        std::string s;
        auto add = [&](const std::string& t) { s += (s.empty() ? "" : "; ") + t; };
        if (def & 1) add("Windows' default output changed");
        if (def & 2) add("Windows' default input changed");
        if (why & kOutputGone) add("the output device went away or changed (unplugged, or a new format)");
        if (why & kInputBack) add("the microphone can be used again (another program had it)");
        if (why & kInputGone) {
            const long hr = inHr_.load();
            add(hr ? "the input device went away or changed (" + Hex(hr) + ")" : "the input stopped giving sound");
        }
        return s;
    }
    // Forget it (the caller keeps playing): a microphone that stopped stays
    // silent, the output plays on the device it has.
    void ClearReopen() override {
        reopen_.store(0);
        if (watch_) watch_->Clear();
    }

    uint32_t Rate() const override { return out_.rate; }
    // Shared mode runs at Windows' own rate only; exclusive takes the rate asked for.
    // Apps are offered only the rate it runs at: a rate the hardware cannot do in
    // exclusive mode would drop the router into shared mode (found in review).
    // The window's Rate list still tries others on purpose.
    std::vector<uint32_t> Rates() const override { return {out_.rate}; }
    // Any of the usual rates: Windows converts to its own.
    std::vector<uint32_t> SettableRates() const override {
        return std::vector<uint32_t>(std::begin(kCommonRates), std::end(kCommonRates));
    }
    std::string RateNote() const override { return rateNote_; }
    uint32_t Frames() const override { return frames_; }
    // The periods Windows could give in this mode (exclusive: not known, any is tried).
    uint32_t MinFrames() const override { return out_.shared ? out_.minFrames : 0; }
    uint32_t MaxFrames() const override { return out_.shared ? out_.maxFrames : 0; }
    uint32_t SharedMinFrames() const override { return sharedMin_; }
    uint32_t SharedMaxFrames() const override { return sharedMax_; }
    uint32_t AloneMinFrames() const override { return aloneMin_; }
    bool Alone() const override { return alone_; }
    std::string AloneNote() const override { return aloneNote_; }
    // As opened, even after the microphone went away (its channels are silent then).
    uint32_t InChannels() const override { return inChannels_; }
    uint32_t OutChannels() const override { return out_.channels; }
    // What apps are told, on top of one buffer: not Windows' own figure alone (0
    // on every device looked at), but also what is queued here: the drift
    // buffer's level for the microphone, and the period queued ahead of the
    // output in shared mode (audit of 1.2.0, DEV-1; drift_buffer.h).
    uint32_t InLatency() const override { return inChannels_ ? DriftInLatency(frames_, in_.frames, in_.latency) : 0; }
    uint32_t OutLatency() const override { return out_.shared ? SharedOutLatency(frames_, out_.latency) : out_.latency; }
    std::wstring Name() const override { return out_.name; }
    std::string Describe() const override {
        std::string s = std::string("WASAPI ") +
                        (!out_.shared ? "exclusive"
                         : converted_ ? "shared (Windows converts from its " + std::to_string(converted_) + " Hz)"
                                      : "shared (low latency)") + " '" +
                        Utf8(out_.name) + "' " + std::to_string(out_.rate) + " Hz, " + std::to_string(frames_) +
                        " frames (buffer " + std::to_string(out_.bufferFrames) + "), out " +
                        std::to_string(out_.channels) + " ch " + KindName(out_.kind) + ", stream latency " +
                        std::to_string(out_.latency);
        if (capture_) {
            s += "; in '" + Utf8(in_.name) + "' " + std::to_string(in_.channels) + " ch " + KindName(in_.kind);
            if (!inNote_.empty()) s += " (" + inNote_ + ")";
        } else if (!inError_.empty()) {
            s += "; no input: " + inError_;
        }
        if (!note_.empty()) s += "; " + note_;
        return s;
    }

private:
    static constexpr uint32_t kOutputGone = 1, kInputGone = 2, kInputBack = 4;  // reopen_ bits

    bool OutputFailed(HRESULT hr) {
        if (DeviceGone(hr)) reopen_.fetch_or(kOutputGone);
        return false;
    }

    void Close() {
        StopMicWatch();  // (before the output's event it may set goes)
        if (watch_) {
            // No call of it runs after this returns.
            if (en_) en_->UnregisterEndpointNotificationCallback(watch_);
            watch_->Release();
            watch_ = nullptr;
        }
        SafeRelease(render_);
        SafeRelease(capture_);
        out_.Close();
        in_.Close();
        SafeRelease(en_);
    }

    IMMDeviceEnumerator* en_ = nullptr;
    Stream out_, in_;
    IAudioRenderClient* render_ = nullptr;
    IAudioCaptureClient* capture_ = nullptr;
    uint32_t frames_ = 0;
    uint32_t inChannels_ = 0;    // the input's channels as opened (0: none)
    ar::DriftBuffer drift_;      // the input, on its own clock
    ar::InputWatch inWatch_;     // ...and whether it still comes
    bool inDead_ = false;        // it stopped: silent until opened again
    std::vector<float> packet_;  // one packet decoded
    std::string inError_, inNote_, note_;
    std::string rateNote_;               // the chosen rate could not be had (why)
    uint32_t sharedMin_ = 0, sharedMax_ = 0;  // the periods Windows shares on this device (0: not known)
    uint32_t aloneMin_ = 0;              // the device's own smallest period: the least it runs at when held alone
    bool alone_ = false;                 // opened in exclusive mode: no other program's sound on the device
    std::string aloneNote_;              // asked for alone and not given: why (it plays shared)
    uint32_t converted_ = 0;             // Windows' own rate, when it converts to the chosen one
    DefaultWatch* watch_ = nullptr;      // Windows' default device, when it is followed
    std::atomic<uint32_t> reopen_{0};    // kOutputGone / kInputGone
    std::atomic<long> inHr_{0};          // why the input failed (0: it stopped giving sound)
    std::thread micThread_;              // StartMicWatch
    std::mutex micMu_;
    std::condition_variable micCv_;
    bool micStop_ = false;
};

}  // namespace

std::unique_ptr<Device> MakeWasapiDevice() { return std::make_unique<WasapiDevice>(); }

}  // namespace ar
