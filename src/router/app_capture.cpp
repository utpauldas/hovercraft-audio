// Hovercraft Audio - an app's own sound from Windows (see app_capture.h).
// Copyright (C) 2026 Samz Paul. Licensed under the GNU GPL version 3.
#include "app_capture.h"

#include "router_logic.h"

#include <audioclient.h>
#include <audiopolicy.h>
#include <avrt.h>
#include <mmdeviceapi.h>
#include <tlhelp32.h>

#include <algorithm>
#include <cstring>
#include <map>
#include <set>

namespace ar {
namespace {

// Process loopback (audioclientactivationparams.h, Windows 10 2004 and later;
// not in this compiler's headers). Laid out as Windows expects them.
enum ActivationType { kActivationProcessLoopback = 1 };
enum LoopbackMode { kIncludeTargetProcessTree = 0 };
struct ProcessLoopbackParams {
    DWORD targetProcessId;
    LoopbackMode mode;
};
struct ActivationParams {
    ActivationType type;
    ProcessLoopbackParams loopback;
};
constexpr const wchar_t* kProcessLoopbackDevice = L"VAD\\Process_Loopback";

using ActivateFn = HRESULT(WINAPI*)(LPCWSTR, REFIID, PROPVARIANT*, IActivateAudioInterfaceCompletionHandler*,
                                    IActivateAudioInterfaceAsyncOperation**);

// Says when Windows has made the capture client (it may call from any thread).
class Activated final : public IActivateAudioInterfaceCompletionHandler, public IAgileObject {
public:
    Activated() : event_(CreateEventW(nullptr, TRUE, FALSE, nullptr)) {}
    ~Activated() {
        if (event_) CloseHandle(event_);
    }
    HANDLE Event() const { return event_; }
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
        SetEvent(event_);
        return S_OK;
    }

private:
    HANDLE event_;
    std::atomic<ULONG> refs_{1};
};

template <class T>
void Drop(T*& p) {
    if (p) p->Release();
    p = nullptr;
}

std::string Narrow(const std::wstring& w) {
    const int n = WideCharToMultiByte(CP_UTF8, 0, w.c_str(), -1, nullptr, 0, nullptr, nullptr);
    std::string s(static_cast<size_t>(n > 0 ? n - 1 : 0), '\0');
    if (n > 1) WideCharToMultiByte(CP_UTF8, 0, w.c_str(), -1, s.data(), n, nullptr, nullptr);
    return s;
}

struct ProcInfo {
    uint32_t parent = 0;
    std::string exe;  // SoundAppName of its file
};

std::map<uint32_t, ProcInfo> Processes() {
    std::map<uint32_t, ProcInfo> all;
    HANDLE snap = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
    if (snap == INVALID_HANDLE_VALUE) return all;
    PROCESSENTRY32W e{};
    e.dwSize = sizeof e;
    for (BOOL ok = Process32FirstW(snap, &e); ok; ok = Process32NextW(snap, &e))
        all[e.th32ProcessID] = {e.th32ParentProcessID, SoundAppName(Narrow(e.szExeFile))};
    CloseHandle(snap);
    return all;
}

uint64_t StartedAt(uint32_t pid) {
    HANDLE h = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid);
    if (!h) return 0;
    FILETIME c{}, e{}, k{}, u{};
    const bool ok = GetProcessTimes(h, &c, &e, &k, &u) != 0;
    CloseHandle(h);
    return ok ? (static_cast<uint64_t>(c.dwHighDateTime) << 32) | c.dwLowDateTime : 0;
}

// Up the chain of parents while they are the same program: a browser's sound
// comes from a helper process that the browser itself started.
uint32_t TopOf(uint32_t pid, const std::map<uint32_t, ProcInfo>& all) {
    for (int i = 0; i < 16; ++i) {
        const auto me = all.find(pid);
        if (me == all.end()) break;
        const auto up = all.find(me->second.parent);
        if (up == all.end() || up->second.exe != me->second.exe) break;
        // A parent's pid may belong to a newer process by now: it must be older.
        const uint64_t mine = StartedAt(pid), theirs = StartedAt(up->first);
        if (mine && theirs && theirs > mine) break;
        pid = up->first;
    }
    return pid;
}

// The program's own description from its file ("Google Chrome"); empty if none.
std::string Description(uint32_t pid) {
    HANDLE h = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid);
    if (!h) return {};
    wchar_t path[MAX_PATH];
    DWORD n = MAX_PATH;
    const bool ok = QueryFullProcessImageNameW(h, 0, path, &n) != 0;
    CloseHandle(h);
    if (!ok) return {};
    DWORD unused = 0;
    const DWORD size = GetFileVersionInfoSizeW(path, &unused);
    if (!size) return {};
    std::vector<unsigned char> info(size);
    if (!GetFileVersionInfoW(path, 0, size, info.data())) return {};
    struct Lang {
        WORD lang, page;
    };
    Lang* langs = nullptr;
    UINT len = 0;
    if (!VerQueryValueW(info.data(), L"\\VarFileInfo\\Translation", reinterpret_cast<void**>(&langs), &len) || len < sizeof(Lang))
        return {};
    wchar_t key[64];
    wsprintfW(key, L"\\StringFileInfo\\%04x%04x\\FileDescription", langs[0].lang, langs[0].page);
    wchar_t* text = nullptr;
    if (!VerQueryValueW(info.data(), key, reinterpret_cast<void**>(&text), &len) || !text || !*text) return {};
    return Narrow(text);
}

// The processes with a sound session on an output now, and whether it plays
// (active) at the moment.
std::map<uint32_t, bool> SoundSessions() {
    std::map<uint32_t, bool> found;
    const bool com = SUCCEEDED(CoInitializeEx(nullptr, COINIT_MULTITHREADED));
    IMMDeviceEnumerator* en = nullptr;
    IMMDeviceCollection* devices = nullptr;
    if (SUCCEEDED(CoCreateInstance(__uuidof(MMDeviceEnumerator), nullptr, CLSCTX_ALL, __uuidof(IMMDeviceEnumerator),
                                   reinterpret_cast<void**>(&en))) &&
        SUCCEEDED(en->EnumAudioEndpoints(eRender, DEVICE_STATE_ACTIVE, &devices))) {
        UINT count = 0;
        devices->GetCount(&count);
        for (UINT d = 0; d < count; ++d) {
            IMMDevice* dev = nullptr;
            IAudioSessionManager2* mgr = nullptr;
            IAudioSessionEnumerator* list = nullptr;
            if (SUCCEEDED(devices->Item(d, &dev)) &&
                SUCCEEDED(dev->Activate(__uuidof(IAudioSessionManager2), CLSCTX_ALL, nullptr, reinterpret_cast<void**>(&mgr))) &&
                SUCCEEDED(mgr->GetSessionEnumerator(&list))) {
                int n = 0;
                list->GetCount(&n);
                for (int i = 0; i < n; ++i) {
                    IAudioSessionControl* c = nullptr;
                    IAudioSessionControl2* c2 = nullptr;
                    if (SUCCEEDED(list->GetSession(i, &c)) &&
                        SUCCEEDED(c->QueryInterface(__uuidof(IAudioSessionControl2), reinterpret_cast<void**>(&c2)))) {
                        DWORD pid = 0;
                        AudioSessionState st = AudioSessionStateInactive;
                        // (0 and the system's sounds are no app.)
                        if (SUCCEEDED(c2->GetProcessId(&pid)) && pid && c2->IsSystemSoundsSession() != S_OK) {
                            c2->GetState(&st);
                            found[pid] = found[pid] || st == AudioSessionStateActive;
                        }
                    }
                    Drop(c2);
                    Drop(c);
                }
            }
            Drop(list);
            Drop(mgr);
            Drop(dev);
        }
    }
    Drop(devices);
    Drop(en);
    if (com) CoUninitialize();
    return found;
}

}  // namespace

std::vector<SoundApp> AppsWithSound() {
    std::vector<SoundApp> found;
    std::set<uint32_t> pids;
    for (const auto& [pid, active] : SoundSessions()) pids.insert(pid);
    const auto all = Processes();
    std::set<std::string> seen;
    for (uint32_t pid : pids) {
        if (pid == GetCurrentProcessId()) continue;
        const uint32_t top = TopOf(pid, all);
        const auto it = all.find(top);
        if (it == all.end() || it->second.exe.empty() || IsHovercraftItself(it->second.exe) || !seen.insert(it->second.exe).second)
            continue;
        SoundApp a;
        a.exe = it->second.exe;
        a.pid = top;
        a.title = Description(top);
        if (a.title.empty()) a.title = a.exe;
        found.push_back(a);
    }
    std::sort(found.begin(), found.end(), [](const SoundApp& a, const SoundApp& b) { return a.exe < b.exe; });
    return found;
}

uint32_t TopProcessOf(const std::string& exe, uint32_t keep) {
    const std::string want = SoundAppName(exe);
    if (want.empty()) return 0;
    const auto all = Processes();
    std::vector<std::pair<uint64_t, uint32_t>> tops;  // (started, pid), the oldest first
    for (const auto& [pid, info] : all) {
        if (info.exe != want) continue;
        if (TopOf(pid, all) != pid) continue;  // a helper: its top process counts
        const uint64_t at = StartedAt(pid);
        tops.push_back({at ? at : UINT64_MAX, pid});
    }
    if (tops.empty()) return 0;
    std::sort(tops.begin(), tops.end());
    if (tops.size() == 1) return tops[0].second;
    // Several copies (laptop test of 1.2.0, 2026-12-22: with several PowerShell
    // windows the box listened to the oldest, not the one playing): the one with
    // sound playing in Windows now, else one with sound at all, else the oldest.
    // The one listened to already is kept while it is as good as any.
    std::map<uint32_t, int> rank;
    for (const auto& [pid, active] : SoundSessions()) {
        int& r = rank[TopOf(pid, all)];
        r = std::max(r, active ? 2 : 1);
    }
    int best = 0;
    for (const auto& t : tops) best = std::max(best, rank[t.second]);
    if (keep && rank[keep] == best)
        for (const auto& t : tops)
            if (t.second == keep) return keep;
    for (const auto& t : tops)
        if (rank[t.second] == best) return t.second;
    return tops[0].second;
}

bool StartedThisProcess(uint32_t pid) {
    const auto all = Processes();
    return IsAncestorOf(
        pid, GetCurrentProcessId(),
        [&](uint32_t p) -> uint32_t {
            const auto it = all.find(p);
            return it == all.end() ? 0 : it->second.parent;
        },
        [](uint32_t p) { return StartedAt(p); });
}

std::string AppCapture::BrokenText() const {
    const long hr = broken_.load();
    if (!hr) return {};
    char b[96];
    std::snprintf(b, sizeof b, "Windows stopped giving its sound (0x%08lx)", static_cast<unsigned long>(hr));
    return b;
}

bool AppCapture::Start(uint32_t pid, uint32_t rate, uint32_t period, std::string& error) {
    Stop();
    pid_ = pid;
    rate_ = rate;
    period_ = period;
    {
        std::lock_guard<std::mutex> lock(mu_);
        drift_.Reset(2, period, rate / 100);  // Windows hands it out in 10 ms packets
    }
    ok_.store(false);
    broken_.store(0);
    error_.clear();
    stop_ = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    ready_ = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    thread_ = CreateThread(nullptr, 0, &AppCapture::Entry, this, 0, nullptr);
    if (!thread_ || WaitForSingleObject(ready_, 6000) != WAIT_OBJECT_0 || !ok_.load()) {
        error = error_.empty() ? "Windows did not answer in 6 s" : error_;
        Stop();
        return false;
    }
    return true;
}

void AppCapture::Stop() {
    if (thread_) {
        SetEvent(stop_);
        if (WaitForSingleObject(thread_, 4000) != WAIT_OBJECT_0) TerminateThread(thread_, 1);
        CloseHandle(thread_);
        thread_ = nullptr;
    }
    if (stop_) CloseHandle(stop_);
    if (ready_) CloseHandle(ready_);
    stop_ = ready_ = nullptr;
    ok_.store(false);
}

bool AppCapture::Pull(float* l, float* r) {
    std::unique_lock<std::mutex> lock(mu_, std::defer_lock);
    if (!ok_.load() || !LockBriefly(lock)) {
        std::memset(l, 0, period_ * sizeof(float));
        std::memset(r, 0, period_ * sizeof(float));
        return false;
    }
    float* outs[2] = {l, r};
    return drift_.Pull(outs);
}

DWORD WINAPI AppCapture::Entry(void* self) {
    static_cast<AppCapture*>(self)->Run();
    return 0;
}

void AppCapture::Run() {
    CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    IAudioClient* client = nullptr;
    IAudioCaptureClient* capture = nullptr;
    HANDLE packetEvent = CreateEventW(nullptr, FALSE, FALSE, nullptr);
    auto fail = [&](const std::string& why) {
        error_ = why;
        SetEvent(ready_);
    };
    HMODULE mm = LoadLibraryW(L"Mmdevapi.dll");
    auto activate = mm ? reinterpret_cast<ActivateFn>(reinterpret_cast<void*>(GetProcAddress(mm, "ActivateAudioInterfaceAsync"))) : nullptr;
    ActivationParams params{kActivationProcessLoopback, {pid_, kIncludeTargetProcessTree}};
    PROPVARIANT pv{};
    pv.vt = VT_BLOB;
    pv.blob.cbSize = sizeof params;
    pv.blob.pBlobData = reinterpret_cast<BYTE*>(&params);
    Activated* done = new Activated;
    IActivateAudioInterfaceAsyncOperation* op = nullptr;
    HRESULT hr = E_FAIL;
    if (!activate) {
        fail("this Windows cannot give one app's sound (Windows 10 2004 or later is needed)");
    } else if (FAILED(hr = activate(kProcessLoopbackDevice, __uuidof(IAudioClient), &pv, done, &op)) ||
               WaitForSingleObject(done->Event(), 5000) != WAIT_OBJECT_0) {
        char b[96];
        std::snprintf(b, sizeof b, "Windows would not give that app's sound (0x%08lx)", static_cast<unsigned long>(hr));
        fail(b);
    } else {
        HRESULT result = E_FAIL;
        IUnknown* unk = nullptr;
        op->GetActivateResult(&result, &unk);
        if (FAILED(result) || !unk || FAILED(unk->QueryInterface(__uuidof(IAudioClient), reinterpret_cast<void**>(&client)))) {
            char b[96];
            std::snprintf(b, sizeof b, "Windows would not give that app's sound (0x%08lx)", static_cast<unsigned long>(result));
            fail(b);
        }
        Drop(unk);
    }
    if (client) {
        // Float stereo at the router's rate: Windows converts to it.
        WAVEFORMATEX fmt{};
        fmt.wFormatTag = WAVE_FORMAT_IEEE_FLOAT;
        fmt.nChannels = 2;
        fmt.nSamplesPerSec = rate_;
        fmt.wBitsPerSample = 32;
        fmt.nBlockAlign = 8;
        fmt.nAvgBytesPerSec = rate_ * 8;
        hr = client->Initialize(AUDCLNT_SHAREMODE_SHARED,
                                AUDCLNT_STREAMFLAGS_LOOPBACK | AUDCLNT_STREAMFLAGS_EVENTCALLBACK |
                                    AUDCLNT_STREAMFLAGS_AUTOCONVERTPCM | AUDCLNT_STREAMFLAGS_SRC_DEFAULT_QUALITY,
                                200000, 0, &fmt, nullptr);
        if (FAILED(hr) || FAILED(client->SetEventHandle(packetEvent)) ||
            FAILED(client->GetService(__uuidof(IAudioCaptureClient), reinterpret_cast<void**>(&capture))) ||
            FAILED(client->Start())) {
            char b[96];
            std::snprintf(b, sizeof b, "Windows would not start that app's sound (0x%08lx)", static_cast<unsigned long>(hr));
            fail(b);
        } else {
            ok_.store(true);
            SetEvent(ready_);
            DWORD task = 0;
            HANDLE mmcss = AvSetMmThreadCharacteristicsW(L"Audio", &task);
            HANDLE waits[2] = {stop_, packetEvent};
            for (;;) {
                const DWORD w = WaitForMultipleObjects(2, waits, FALSE, 200);
                if (w == WAIT_OBJECT_0) break;
                if (w == WAIT_FAILED) {
                    broken_.store(HRESULT_FROM_WIN32(GetLastError()));
                    break;
                }
                UINT32 next = 0;
                HRESULT got;
                while (SUCCEEDED(got = capture->GetNextPacketSize(&next)) && next) {
                    BYTE* data = nullptr;
                    UINT32 n = 0;
                    DWORD flags = 0;
                    if (FAILED(got = capture->GetBuffer(&data, &n, &flags, nullptr, nullptr))) break;
                    {
                        std::lock_guard<std::mutex> lock(mu_);
                        drift_.Push((flags & AUDCLNT_BUFFERFLAGS_SILENT) ? nullptr : reinterpret_cast<const float*>(data), n);
                    }
                    if (FAILED(got = capture->ReleaseBuffer(n))) break;
                }
                // Windows stopped giving it (its audio service restarted, the
                // stream went away): before, this loop went on getting nothing
                // and the box said "plays" in silence. Now it ends, and the sound
                // thread starts a new copy (1.0.0 bug round, 2026-12-13).
                if (FAILED(got)) {
                    broken_.store(got);
                    break;
                }
            }
            if (mmcss) AvRevertMmThreadCharacteristics(mmcss);
            client->Stop();
        }
    }
    ok_.store(false);
    Drop(op);
    done->Release();
    Drop(capture);
    Drop(client);
    if (packetEvent) CloseHandle(packetEvent);
    CoUninitialize();
}

}  // namespace ar
