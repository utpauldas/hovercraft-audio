// Hovercraft Audio - a dev tool: one app's sound through Windows' per-app
// capture (process loopback, Windows 10 2004 and later), and what muting that
// app's session in Windows does to it. Not shipped.
// Copyright (C) 2026 Samz Paul. Licensed under the GNU GPL version 3.
//
//   loopback_probe tone <seconds> <amplitude>      plays a 440 Hz sine to Windows sound
//   loopback_probe capture <pid> <seconds> [mute]  captures that process tree, prints levels;
//                                                  with mute, mutes its session after 2 s
#include <windows.h>
#include <audioclient.h>
#include <audiopolicy.h>
#include <mmdeviceapi.h>

#include <atomic>
#include <cmath>
#include <cstdio>
#include <string>
#include <vector>

namespace {

enum ActivationType { kActivationDefault = 0, kActivationProcessLoopback = 1 };
enum LoopbackMode { kIncludeTree = 0, kExcludeTree = 1 };
struct ProcessLoopbackParams {
    DWORD targetProcessId;
    LoopbackMode mode;
};
struct ActivationParams {
    ActivationType type;
    ProcessLoopbackParams loopback;
};

using ActivateFn = HRESULT(WINAPI*)(LPCWSTR, REFIID, PROPVARIANT*, IActivateAudioInterfaceCompletionHandler*,
                                    IActivateAudioInterfaceAsyncOperation**);

class Done final : public IActivateAudioInterfaceCompletionHandler, public IAgileObject {
public:
    HANDLE event = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID riid, void** out) override {
        if (riid == __uuidof(IUnknown) || riid == __uuidof(IActivateAudioInterfaceCompletionHandler)) {
            *out = static_cast<IActivateAudioInterfaceCompletionHandler*>(this);
        } else if (riid == __uuidof(IAgileObject)) {
            *out = static_cast<IAgileObject*>(this);
        } else {
            *out = nullptr;
            return E_NOINTERFACE;
        }
        AddRef();
        return S_OK;
    }
    ULONG STDMETHODCALLTYPE AddRef() override { return ++refs_; }
    ULONG STDMETHODCALLTYPE Release() override {
        const ULONG r = --refs_;
        if (!r) delete this;
        return r;
    }
    HRESULT STDMETHODCALLTYPE ActivateCompleted(IActivateAudioInterfaceAsyncOperation*) override {
        SetEvent(event);
        return S_OK;
    }

private:
    std::atomic<ULONG> refs_{1};
};

int Tone(double seconds, double amp) {
    IMMDeviceEnumerator* en = nullptr;
    IMMDevice* dev = nullptr;
    IAudioClient* ac = nullptr;
    IAudioRenderClient* rc = nullptr;
    if (FAILED(CoCreateInstance(__uuidof(MMDeviceEnumerator), nullptr, CLSCTX_ALL, __uuidof(IMMDeviceEnumerator),
                                reinterpret_cast<void**>(&en))) ||
        FAILED(en->GetDefaultAudioEndpoint(eRender, eConsole, &dev)) ||
        FAILED(dev->Activate(__uuidof(IAudioClient), CLSCTX_ALL, nullptr, reinterpret_cast<void**>(&ac)))) {
        std::puts("tone: no device");
        return 1;
    }
    WAVEFORMATEX* mix = nullptr;
    ac->GetMixFormat(&mix);
    if (FAILED(ac->Initialize(AUDCLNT_SHAREMODE_SHARED, 0, 1000000, 0, mix, nullptr)) ||
        FAILED(ac->GetService(__uuidof(IAudioRenderClient), reinterpret_cast<void**>(&rc)))) {
        std::puts("tone: cannot initialize");
        return 1;
    }
    UINT32 size = 0;
    ac->GetBufferSize(&size);
    const bool isFloat = mix->wBitsPerSample == 32;
    const int ch = mix->nChannels;
    const double rate = mix->nSamplesPerSec;
    std::printf("tone pid %lu: %u Hz, %d ch, %s\n", GetCurrentProcessId(), static_cast<unsigned>(mix->nSamplesPerSec), ch, isFloat ? "float" : "int");
    std::fflush(stdout);
    ac->Start();
    double phase = 0;
    const ULONGLONG until = GetTickCount64() + static_cast<ULONGLONG>(seconds * 1000);
    while (GetTickCount64() < until) {
        UINT32 pad = 0;
        ac->GetCurrentPadding(&pad);
        const UINT32 n = size - pad;
        BYTE* data = nullptr;
        if (n && SUCCEEDED(rc->GetBuffer(n, &data))) {
            for (UINT32 i = 0; i < n; ++i) {
                const double v = amp * std::sin(phase);
                phase += 2 * 3.14159265358979 * 440.0 / rate;
                for (int c = 0; c < ch; ++c) {
                    if (isFloat) reinterpret_cast<float*>(data)[i * ch + c] = static_cast<float>(v);
                    else reinterpret_cast<short*>(data)[i * ch + c] = static_cast<short>(v * 32767);
                }
            }
            rc->ReleaseBuffer(n, 0);
        }
        Sleep(10);
    }
    ac->Stop();
    return 0;
}

// The session of pid (or of a process in its tree) on the default render device.
ISimpleAudioVolume* SessionVolume(DWORD pid) {
    IMMDeviceEnumerator* en = nullptr;
    IMMDevice* dev = nullptr;
    IAudioSessionManager2* mgr = nullptr;
    IAudioSessionEnumerator* list = nullptr;
    if (FAILED(CoCreateInstance(__uuidof(MMDeviceEnumerator), nullptr, CLSCTX_ALL, __uuidof(IMMDeviceEnumerator),
                                reinterpret_cast<void**>(&en))) ||
        FAILED(en->GetDefaultAudioEndpoint(eRender, eConsole, &dev)) ||
        FAILED(dev->Activate(__uuidof(IAudioSessionManager2), CLSCTX_ALL, nullptr, reinterpret_cast<void**>(&mgr))) ||
        FAILED(mgr->GetSessionEnumerator(&list)))
        return nullptr;
    int count = 0;
    list->GetCount(&count);
    for (int i = 0; i < count; ++i) {
        IAudioSessionControl* c = nullptr;
        IAudioSessionControl2* c2 = nullptr;
        if (FAILED(list->GetSession(i, &c)) ||
            FAILED(c->QueryInterface(__uuidof(IAudioSessionControl2), reinterpret_cast<void**>(&c2))))
            continue;
        DWORD p = 0;
        c2->GetProcessId(&p);
        if (p == pid) {
            ISimpleAudioVolume* v = nullptr;
            c->QueryInterface(__uuidof(ISimpleAudioVolume), reinterpret_cast<void**>(&v));
            return v;
        }
    }
    return nullptr;
}

int Capture(DWORD pid, double seconds, bool mute) {
    HMODULE mm = LoadLibraryW(L"Mmdevapi.dll");
    auto activate = mm ? reinterpret_cast<ActivateFn>(reinterpret_cast<void*>(GetProcAddress(mm, "ActivateAudioInterfaceAsync"))) : nullptr;
    if (!activate) {
        std::puts("capture: no ActivateAudioInterfaceAsync");
        return 1;
    }
    ActivationParams params{kActivationProcessLoopback, {pid, kIncludeTree}};
    PROPVARIANT pv{};
    pv.vt = VT_BLOB;
    pv.blob.cbSize = sizeof params;
    pv.blob.pBlobData = reinterpret_cast<BYTE*>(&params);
    Done* done = new Done;
    IActivateAudioInterfaceAsyncOperation* op = nullptr;
    HRESULT hr = activate(L"VAD\\Process_Loopback", __uuidof(IAudioClient), &pv, done, &op);
    if (FAILED(hr)) {
        std::printf("capture: activate failed 0x%08lx\n", hr);
        return 1;
    }
    WaitForSingleObject(done->event, 5000);
    HRESULT result = E_FAIL;
    IUnknown* unk = nullptr;
    op->GetActivateResult(&result, &unk);
    IAudioClient* ac = nullptr;
    if (FAILED(result) || !unk || FAILED(unk->QueryInterface(__uuidof(IAudioClient), reinterpret_cast<void**>(&ac)))) {
        std::printf("capture: activation result 0x%08lx\n", result);
        return 1;
    }
    WAVEFORMATEX fmt{};
    fmt.wFormatTag = WAVE_FORMAT_IEEE_FLOAT;
    fmt.nChannels = 2;
    fmt.nSamplesPerSec = 48000;
    fmt.wBitsPerSample = 32;
    fmt.nBlockAlign = 8;
    fmt.nAvgBytesPerSec = 48000 * 8;
    hr = ac->Initialize(AUDCLNT_SHAREMODE_SHARED,
                        AUDCLNT_STREAMFLAGS_LOOPBACK | AUDCLNT_STREAMFLAGS_AUTOCONVERTPCM | AUDCLNT_STREAMFLAGS_SRC_DEFAULT_QUALITY,
                        200000, 0, &fmt, nullptr);
    IAudioCaptureClient* cc = nullptr;
    if (FAILED(hr) || FAILED(ac->GetService(__uuidof(IAudioCaptureClient), reinterpret_cast<void**>(&cc)))) {
        std::printf("capture: initialize failed 0x%08lx\n", hr);
        return 1;
    }
    ac->Start();
    std::printf("capture of pid %lu started (48000 Hz float stereo)\n", pid);
    std::fflush(stdout);
    const ULONGLONG start = GetTickCount64(), until = start + static_cast<ULONGLONG>(seconds * 1000);
    ULONGLONG lastPrint = start;
    float peak = 0;
    UINT64 frames = 0, silentPackets = 0, packets = 0;
    bool muted = false;
    ISimpleAudioVolume* vol = nullptr;
    while (GetTickCount64() < until) {
        UINT32 next = 0;
        while (SUCCEEDED(cc->GetNextPacketSize(&next)) && next) {
            BYTE* data = nullptr;
            UINT32 n = 0;
            DWORD flags = 0;
            if (FAILED(cc->GetBuffer(&data, &n, &flags, nullptr, nullptr))) break;
            ++packets;
            if (flags & AUDCLNT_BUFFERFLAGS_SILENT) ++silentPackets;
            else
                for (UINT32 i = 0; i < n * 2; ++i) peak = std::max(peak, std::fabs(reinterpret_cast<float*>(data)[i]));
            frames += n;
            cc->ReleaseBuffer(n);
        }
        const ULONGLONG now = GetTickCount64();
        if (mute && !muted && now - start > 2000) {
            vol = SessionVolume(pid);
            if (vol) {
                vol->SetMute(TRUE, nullptr);
                std::puts("-- session muted in Windows");
            } else {
                std::puts("-- no session found for that pid");
            }
            muted = true;
        }
        if (now - lastPrint >= 500) {
            std::printf("t=%4.1f s  peak %.5f  frames %llu  packets %llu (silent %llu)\n", (now - start) / 1000.0, peak,
                        static_cast<unsigned long long>(frames), static_cast<unsigned long long>(packets),
                        static_cast<unsigned long long>(silentPackets));
            std::fflush(stdout);
            peak = 0;
            lastPrint = now;
        }
        Sleep(5);
    }
    if (vol) vol->SetMute(FALSE, nullptr);
    ac->Stop();
    return 0;
}

}  // namespace

// Holds the default microphone in exclusive mode for a while, as another
// program may (the router's look-again of a missing microphone is tried with it).
int HoldMic(double seconds) {
    IMMDeviceEnumerator* en = nullptr;
    IMMDevice* dev = nullptr;
    IAudioClient* client = nullptr;
    if (FAILED(CoCreateInstance(__uuidof(MMDeviceEnumerator), nullptr, CLSCTX_ALL, __uuidof(IMMDeviceEnumerator),
                                reinterpret_cast<void**>(&en))) ||
        FAILED(en->GetDefaultAudioEndpoint(eCapture, eConsole, &dev)) ||
        FAILED(dev->Activate(__uuidof(IAudioClient), CLSCTX_ALL, nullptr, reinterpret_cast<void**>(&client)))) {
        std::puts("held=0 error=no microphone");
        return 1;
    }
    const int rates[] = {48000, 44100};
    const int bits[] = {16, 24, 32};
    HRESULT hr = E_FAIL;
    for (int r : rates)
        for (int b : bits)
            for (int ch = 2; ch >= 1 && FAILED(hr); --ch) {
                WAVEFORMATEX f{};
                f.wFormatTag = WAVE_FORMAT_PCM;
                f.nChannels = static_cast<WORD>(ch);
                f.nSamplesPerSec = static_cast<DWORD>(r);
                f.wBitsPerSample = static_cast<WORD>(b);
                f.nBlockAlign = static_cast<WORD>(ch * b / 8);
                f.nAvgBytesPerSec = f.nSamplesPerSec * f.nBlockAlign;
                REFERENCE_TIME per = 0;
                client->GetDevicePeriod(nullptr, &per);
                hr = client->Initialize(AUDCLNT_SHAREMODE_EXCLUSIVE, 0, per ? per * 4 : 200000, per ? per * 4 : 200000, &f, nullptr);
                if (FAILED(hr)) {
                    client->Release();
                    client = nullptr;
                    dev->Activate(__uuidof(IAudioClient), CLSCTX_ALL, nullptr, reinterpret_cast<void**>(&client));
                }
            }
    if (FAILED(hr)) {
        std::printf("held=0 error=exclusive refused (0x%08lx)\n", static_cast<unsigned long>(hr));
        return 1;
    }
    client->Start();
    std::printf("held=1\n");
    std::fflush(stdout);
    Sleep(static_cast<DWORD>(seconds * 1000));
    client->Stop();
    client->Release();
    dev->Release();
    en->Release();
    std::puts("released=1");
    return 0;
}

int wmain(int argc, wchar_t** argv) {
    CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    if (argc >= 4 && std::wstring(argv[1]) == L"tone") return Tone(_wtof(argv[2]), _wtof(argv[3]));
    if (argc >= 3 && std::wstring(argv[1]) == L"hold-mic") return HoldMic(_wtof(argv[2]));
    // A copy that only runs, with no sound (tests: two copies of one program, 2026-12-22).
    if (argc >= 3 && std::wstring(argv[1]) == L"wait") {
        Sleep(static_cast<DWORD>(_wtof(argv[2]) * 1000.0));
        return 0;
    }
    if (argc >= 4 && std::wstring(argv[1]) == L"capture")
        return Capture(static_cast<DWORD>(_wtoi(argv[2])), _wtof(argv[3]), argc >= 5 && std::wstring(argv[4]) == L"mute");
    std::puts("loopback_probe tone <seconds> <amplitude> | capture <pid> <seconds> [mute] | hold-mic <seconds> | wait <seconds>");
    return 64;
}
