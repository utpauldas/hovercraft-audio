// Hovercraft Audio - the Update button, in the router. See updater.h; the rules
// that need no network (and are unit tested) are in src/common/update_logic.h.
// Copyright (C) 2026 Samz Paul. Licensed under the GNU GPL version 3.
//
// A look: one POST to the Update server with the five things, answered with
// the versions out and where the newest setup is (address, SHA-256, size).
// Update pressed: the setup a look of this run named (else a fresh look first;
// never one named only in update.txt) is downloaded (https, from the Update
// server's own files only, every redirect checked too) into the router's folder, its size and SHA-256 must
// match exactly, and the very file checked (held open meanwhile) is started
// with /update. The setup asks Windows' "Yes" once, stops this router, puts
// the new programs in place keeping every setting, and starts the router again.
#include "updater.h"

#include <windows.h>
#include <bcrypt.h>
#include <shlobj.h>
#include <winhttp.h>

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <filesystem>
#include <fstream>
#include <mutex>
#include <sstream>
#include <thread>
#include <vector>

#include "update_logic.h"

namespace ar::updater {
namespace {

Config g_cfg;
std::mutex g_mu;  // g_state, g_fresh, update.txt and the job fields
upd::State g_state;
// The newest setup the server named in a look made by this run: the only one
// Update installs (memory only, never read back from update.txt, which any
// program of the user's can write: 1.0.0 bug round, 2026-12-13).
upd::Download g_fresh;
bool g_checking = false;
std::string g_job, g_error;
int g_percent = 0;
int g_fails = 0;  // updates that did not go through since the router started

std::mutex g_reqMu;  // the requests to the worker, and g_stop's setting
std::condition_variable g_cv;
bool g_wantCheck = false, g_wantInstall = false;
std::atomic<bool> g_stop{false};
std::thread g_thread;

// The web request under way: Stop() closes it, which ends a call that blocks
// in WinHTTP at once (review, 2026-12-10: quitting waited up to 30 s).
std::mutex g_netMu;
HINTERNET g_net = nullptr;

bool Busy(const std::string& job) { return job == "downloading" || job == "checking" || job == "starting" || job == "started"; }

// Whether this router runs as administrator (started "as administrator", or
// Windows' UAC is off). Then the setup starts as administrator without Windows
// asking: it is kept and started from a folder only administrators can write
// (upd::UpdatesDir), and is told to start the router again as administrator
// (/keep-admin). Until 2026-12-11 Update refused then; the owner runs the apps
// as administrator, and the studio PC has UAC off.
bool Elevated() {
    HANDLE tok = nullptr;
    TOKEN_ELEVATION e{};
    DWORD n = 0;
    const bool yes = OpenProcessToken(GetCurrentProcess(), TOKEN_QUERY, &tok) &&
                     GetTokenInformation(tok, TokenElevation, &e, sizeof e, &n) && e.TokenIsElevated;
    if (tok) CloseHandle(tok);
    return yes;
}

// This program's folder, and Program Files (from Windows, not from a variable
// another program could set).
std::wstring ExeDir() {
    wchar_t p[MAX_PATH];
    const DWORD n = GetModuleFileNameW(nullptr, p, MAX_PATH);
    if (n == 0 || n >= MAX_PATH) return {};
    std::wstring s(p, n);
    const size_t slash = s.find_last_of(L"\\/");
    return slash == std::wstring::npos ? std::wstring() : s.substr(0, slash);
}

std::wstring ProgramFilesDir() {
    PWSTR p = nullptr;
    std::wstring s;
    if (SUCCEEDED(SHGetKnownFolderPath(FOLDERID_ProgramFiles, 0, nullptr, &p)) && p) s = p;
    CoTaskMemFree(p);
    return s;
}

// Where the downloaded setup is kept; empty: nowhere safe (see upd::UpdatesDir).
std::wstring UpdatesFolder(bool admin) { return upd::UpdatesDir(admin, ExeDir(), ProgramFilesDir(), g_cfg.stateDir); }

const char* kNoSafeFolder =
    "Hovercraft Audio runs as administrator from a folder outside Program Files, where the setup could not be kept "
    "safely. Quit it by the icon by the clock, start Hovercraft Audio from the Start menu, then press Update.";

int64_t NowMs() {
    FILETIME ft;
    GetSystemTimeAsFileTime(&ft);
    ULARGE_INTEGER u;
    u.LowPart = ft.dwLowDateTime;
    u.HighPart = ft.dwHighDateTime;
    return static_cast<int64_t>((u.QuadPart - 116444736000000000ULL) / 10000ULL);
}

std::wstring Wide(const std::string& s) {
    if (s.empty()) return {};
    const int n = MultiByteToWideChar(CP_UTF8, 0, s.data(), static_cast<int>(s.size()), nullptr, 0);
    std::wstring w(static_cast<size_t>(n), L'\0');
    MultiByteToWideChar(CP_UTF8, 0, s.data(), static_cast<int>(s.size()), w.data(), n);
    return w;
}

std::string Narrow(const std::wstring& w) {
    if (w.empty()) return {};
    const int n = WideCharToMultiByte(CP_UTF8, 0, w.data(), static_cast<int>(w.size()), nullptr, 0, nullptr, nullptr);
    std::string s(static_cast<size_t>(n), '\0');
    WideCharToMultiByte(CP_UTF8, 0, w.data(), static_cast<int>(w.size()), s.data(), n, nullptr, nullptr);
    return s;
}

void Say(int level, const std::string& t) {
    if (g_cfg.log) g_cfg.log(level, "update: " + t);
}

std::wstring StatePath() { return g_cfg.stateDir + L"\\update.txt"; }

bool RealFolder(const std::wstring& dir);  // (below)

// Callers hold g_mu. The state in memory is s from now on; false when the file
// could not be written whole (the old file then stays as it was).
bool SaveLocked(const upd::State& s) {
    g_state = s;
    const std::wstring path = StatePath(), tmp = path + L".new";
    const std::string text = upd::StateText(s);
    // The user's own folder, which any program of theirs can change: a router
    // run as administrator writes there only into a real folder, never through
    // a link, and every time into a new file of its own, never into one already
    // there under that name (1.0.0 bug round, 2026-12-13).
    if (Elevated()) {
        const size_t slash = g_cfg.stateDir.find_last_of(L"\\/");
        if (!RealFolder(g_cfg.stateDir) || (slash != std::wstring::npos && !RealFolder(g_cfg.stateDir.substr(0, slash))))
            return false;
    }
    {
        DeleteFileW(tmp.c_str());  // (a link of that name goes itself; what it led to is not touched)
        HANDLE f = CreateFileW(tmp.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_NEW,
                               FILE_ATTRIBUTE_NORMAL | FILE_FLAG_OPEN_REPARSE_POINT, nullptr);
        if (f == INVALID_HANDLE_VALUE) return false;
        DWORD wrote = 0;
        // (On the disk before it takes the old file's place: audit of 1.2.0, RTR-8.)
        const bool ok = WriteFile(f, text.data(), static_cast<DWORD>(text.size()), &wrote, nullptr) && wrote == text.size() &&
                        FlushFileBuffers(f);
        CloseHandle(f);
        if (!ok) {
            DeleteFileW(tmp.c_str());
            return false;
        }
    }
    for (int i = 0; i < 10; ++i) {  // (another program may be reading it this moment)
        if (MoveFileExW(tmp.c_str(), path.c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)) return true;
        const DWORD e = GetLastError();
        if (e != ERROR_SHARING_VIOLATION && e != ERROR_ACCESS_DENIED) break;
        Sleep(50);
    }
    DeleteFileW(tmp.c_str());
    return false;
}

std::string NewId() {
    unsigned char b[16];
    if (BCryptGenRandom(nullptr, b, sizeof b, BCRYPT_USE_SYSTEM_PREFERRED_RNG) != 0) return {};
    return upd::IdFromBytes(b);
}

void Request(bool install) {
    {
        std::lock_guard<std::mutex> l(g_reqMu);
        (install ? g_wantInstall : g_wantCheck) = true;
    }
    g_cv.notify_all();
}

void SetJob(const std::string& job, int percent = 0, const std::string& error = {}) {
    std::lock_guard<std::mutex> l(g_mu);
    g_job = job;
    g_percent = percent;
    g_error = error;
}

// ---------------------------------------------------------------------------
// The web: one request at a time, redirects never followed by WinHTTP itself.

struct Handles {
    HINTERNET session = nullptr, connect = nullptr, request = nullptr;
    ~Handles() {
        if (request) WinHttpCloseHandle(request);
        if (connect) WinHttpCloseHandle(connect);
        if (session) WinHttpCloseHandle(session);
    }
};

struct Reply {
    DWORD status = 0;
    std::string location;
};

std::string ErrorText(DWORD e) {
    switch (e) {
        case ERROR_WINHTTP_TIMEOUT: return "no answer in time";
        case ERROR_WINHTTP_NAME_NOT_RESOLVED: return "the address was not found (no internet?)";
        case ERROR_WINHTTP_CANNOT_CONNECT: return "could not connect (no internet?)";
        case ERROR_WINHTTP_SECURE_FAILURE: return "the secure connection could not be checked";
        case ERROR_WINHTTP_CONNECTION_ERROR: return "the connection broke off";
        default: return "error " + std::to_string(e);
    }
}

// Sends one request. A 200's body goes to sink (which may stop it by
// returning false); a redirect's Location is handed back, not followed.
bool Send(const char* method, const std::string& url, const std::string& body, int timeoutMs, Reply& reply,
          const std::function<bool(const char*, size_t)>& sink, std::string& err) {
    upd::Url u;
    if (!upd::ParseUrl(url, u)) {
        err = "not a web address";
        return false;
    }
    Handles h;
    const std::wstring agent = L"HovercraftAudio/" + Wide(g_cfg.version);
    h.session = WinHttpOpen(agent.c_str(), WINHTTP_ACCESS_TYPE_AUTOMATIC_PROXY, WINHTTP_NO_PROXY_NAME, WINHTTP_NO_PROXY_BYPASS, 0);
    if (!h.session)
        h.session = WinHttpOpen(agent.c_str(), WINHTTP_ACCESS_TYPE_DEFAULT_PROXY, WINHTTP_NO_PROXY_NAME, WINHTTP_NO_PROXY_BYPASS, 0);
    if (!h.session) {
        err = ErrorText(GetLastError());
        return false;
    }
    WinHttpSetTimeouts(h.session, timeoutMs, timeoutMs, timeoutMs, timeoutMs);
    h.connect = WinHttpConnect(h.session, Wide(u.host).c_str(), static_cast<INTERNET_PORT>(u.port), 0);
    if (h.connect)
        h.request = WinHttpOpenRequest(h.connect, Wide(method).c_str(), Wide(u.path).c_str(), nullptr, WINHTTP_NO_REFERER,
                                       WINHTTP_DEFAULT_ACCEPT_TYPES, u.https ? WINHTTP_FLAG_SECURE : 0);
    if (!h.request) {
        err = ErrorText(GetLastError());
        return false;
    }
    {
        std::lock_guard<std::mutex> l(g_netMu);
        if (g_stop.load()) {
            err = "the router is stopping";
            return false;
        }
        g_net = h.request;
    }
    // When it is done: still ours, Handles closes it; closed by Stop(), it is not closed twice.
    struct NetGuard {
        HINTERNET& r;
        ~NetGuard() {
            std::lock_guard<std::mutex> l(g_netMu);
            if (g_net == r) g_net = nullptr;
            else r = nullptr;
        }
    } guard{h.request};
    DWORD policy = WINHTTP_OPTION_REDIRECT_POLICY_NEVER;
    WinHttpSetOption(h.request, WINHTTP_OPTION_REDIRECT_POLICY, &policy, sizeof policy);
    const wchar_t* headers = body.empty() ? WINHTTP_NO_ADDITIONAL_HEADERS : L"Content-Type: application/json";
    if (!WinHttpSendRequest(h.request, headers, body.empty() ? 0 : static_cast<DWORD>(-1L),
                            body.empty() ? WINHTTP_NO_REQUEST_DATA : const_cast<char*>(body.data()),
                            static_cast<DWORD>(body.size()), static_cast<DWORD>(body.size()), 0) ||
        !WinHttpReceiveResponse(h.request, nullptr)) {
        err = ErrorText(GetLastError());
        return false;
    }
    DWORD size = sizeof reply.status;
    WinHttpQueryHeaders(h.request, WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER, WINHTTP_HEADER_NAME_BY_INDEX,
                        &reply.status, &size, WINHTTP_NO_HEADER_INDEX);
    wchar_t loc[2048];
    DWORD locSize = sizeof loc;
    if (WinHttpQueryHeaders(h.request, WINHTTP_QUERY_LOCATION, WINHTTP_HEADER_NAME_BY_INDEX, loc, &locSize,
                            WINHTTP_NO_HEADER_INDEX))
        reply.location = Narrow(std::wstring(loc, locSize / sizeof(wchar_t)));
    if (reply.status != 200) return true;
    std::vector<char> buf(64 * 1024);
    for (;;) {
        if (g_stop.load()) {
            err = "the router is stopping";
            return false;
        }
        DWORD got = 0;
        if (!WinHttpReadData(h.request, buf.data(), static_cast<DWORD>(buf.size()), &got)) {
            err = ErrorText(GetLastError());
            return false;
        }
        if (got == 0) return true;
        if (sink && !sink(buf.data(), got)) {
            if (err.empty()) err = "stopped";
            return false;
        }
    }
}

// ---------------------------------------------------------------------------
// A look.

// Returns whether the server answered. quiet: the look Update makes itself
// right before it installs (no "is out" in the log again); errOut: why not.
bool DoCheck(bool forced, bool quiet = false, std::string* errOut = nullptr) {
    std::string id;
    {
        std::lock_guard<std::mutex> l(g_mu);
        upd::State st = g_state;
        if (!st.on || g_cfg.server.empty()) return false;
        if (st.id.empty()) {  // on by default and never looked: the install's number is made now
            st.id = NewId();
            if (st.id.empty()) return false;
            SaveLocked(st);
        }
        const int64_t now = NowMs();
        if (!forced && !upd::CheckDue(st, now, g_cfg.version)) return false;
        st.tried = now;
        SaveLocked(st);
        id = st.id;
        g_checking = true;
    }
    std::string text, err;
    Reply reply;
    const bool sent = Send("POST", g_cfg.server + "/check", upd::CheckBody(id, g_cfg.version), 8000, reply,
                           [&](const char* d, size_t n) {
                               if (text.size() + n > upd::kMostAnswer) {
                                   err = "the answer was too long";
                                   return false;
                               }
                               text.append(d, n);
                               return true;
                           },
                           err);
    upd::Answer a;
    const bool got = sent && reply.status == 200 && upd::ParseAnswer(text, g_cfg.allowLocalHttp, a);
    if (!got && err.empty())
        err = reply.status != 200 ? "the server answered " + std::to_string(reply.status) : "its answer was not understood";
    if (errOut) *errOut = err;
    std::string before, latest;
    int behind = 0;
    {
        std::lock_guard<std::mutex> l(g_mu);
        g_checking = false;
        upd::State st = g_state;
        if (!st.on || st.id != id) return false;  // turned off meanwhile: the answer is dropped
        before = upd::Ahead(g_cfg.version, st.versions).first;
        if (got) {
            st.versions = a.versions;
            st.last = NowMs();
            st.told = g_cfg.version;
            st.failed = false;
            // The setup to install, in memory; update.txt keeps only its version and size.
            g_fresh = a.hasDownload ? a.download : upd::Download{};
            st.dlVersion = a.hasDownload ? a.download.version : std::string();
            st.dlSize = a.hasDownload ? a.download.size : 0;
        } else {
            st.failed = true;
        }
        SaveLocked(st);
        const auto ahead = upd::Ahead(g_cfg.version, st.versions);
        latest = ahead.first;
        behind = ahead.second;
    }
    // A newer version than the one an update failed for: the old failure is no longer the news.
    if (got && latest != before) {
        std::lock_guard<std::mutex> l(g_mu);
        if (g_job == "error") {
            g_job.clear();
            g_error.clear();
        }
    }
    if (!got) Say(0, "could not reach the Update server (" + err + "); it looks again within an hour");
    else if (quiet) {
    } else if (behind > 0 && (latest != before || forced)) Say(0, "Hovercraft Audio " + latest + " is out (this is " + g_cfg.version + ")");
    else if (forced) Say(0, "Hovercraft Audio " + g_cfg.version + " is the newest");
    return got;
}

// ---------------------------------------------------------------------------
// Update pressed.

// SHA-256 of a whole file, from its start.
bool HashFile(HANDLE f, std::string& hex, long long& size) {
    LARGE_INTEGER zero{};
    if (!SetFilePointerEx(f, zero, nullptr, FILE_BEGIN)) return false;
    BCRYPT_ALG_HANDLE alg = nullptr;
    BCRYPT_HASH_HANDLE hash = nullptr;
    if (BCryptOpenAlgorithmProvider(&alg, BCRYPT_SHA256_ALGORITHM, nullptr, 0) != 0) return false;
    bool ok = BCryptCreateHash(alg, &hash, nullptr, 0, nullptr, 0, 0) == 0;
    std::vector<unsigned char> buf(256 * 1024);
    size = 0;
    while (ok) {
        DWORD got = 0;
        if (!ReadFile(f, buf.data(), static_cast<DWORD>(buf.size()), &got, nullptr)) ok = false;
        else if (got == 0) break;
        else {
            size += got;
            ok = BCryptHashData(hash, buf.data(), got, 0) == 0;
        }
    }
    unsigned char digest[32];
    if (ok) ok = BCryptFinishHash(hash, digest, sizeof digest, 0) == 0;
    if (hash) BCryptDestroyHash(hash);
    BCryptCloseAlgorithmProvider(alg, 0);
    if (!ok) return false;
    static const char* digits = "0123456789abcdef";
    hex.clear();
    for (unsigned char c : digest) {
        hex += digits[c >> 4];
        hex += digits[c & 15];
    }
    return true;
}

enum class Match { Yes, No, CannotOpen };

// Whether a file is the setup named: read alongside others (a virus scanner
// looks at a new file at once), with a few tries while one holds it.
Match FileMatches(const std::wstring& path, const upd::Download& dl) {
    HANDLE f = INVALID_HANDLE_VALUE;
    for (int i = 0; i < 20; ++i) {
        f = CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
        if (f != INVALID_HANDLE_VALUE) break;
        const DWORD e = GetLastError();
        if (e != ERROR_SHARING_VIOLATION && e != ERROR_ACCESS_DENIED) return Match::CannotOpen;
        Sleep(100);
    }
    if (f == INVALID_HANDLE_VALUE) return Match::CannotOpen;
    std::string hex;
    long long size = 0;
    const bool ok = HashFile(f, hex, size) && hex == dl.sha256 && size == dl.size;
    CloseHandle(f);
    return ok ? Match::Yes : Match::No;
}

bool MoveWithRetry(const std::wstring& from, const std::wstring& to) {
    for (int i = 0; i < 20; ++i) {
        if (MoveFileExW(from.c_str(), to.c_str(), MOVEFILE_REPLACE_EXISTING)) return true;
        const DWORD e = GetLastError();
        if (e != ERROR_SHARING_VIOLATION && e != ERROR_ACCESS_DENIED) return false;
        Sleep(100);
    }
    return false;
}

std::string HostOf(const std::string& url) {
    upd::Url u;
    return upd::ParseUrl(url, u) ? u.host : std::string("?");
}

// Downloads the setup into part, following redirects only to trusted hosts.
bool DownloadTo(const upd::Download& dl, const std::wstring& part, std::string& err) {
    HANDLE out = CreateFileW(part.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (out == INVALID_HANDLE_VALUE) {
        err = "could not write into the router's folder (error " + std::to_string(GetLastError()) + ")";
        return false;
    }
    std::string url = dl.url;
    bool done = false;
    for (int hop = 0; hop < 6 && !done; ++hop) {
        if (g_stop.load()) {
            err = "the router is stopping";
            break;
        }
        if (!upd::TrustedUrl(url, g_cfg.allowLocalHttp)) {
            err = "the download was sent on to an address that is not trusted (" + HostOf(url) + ")";
            break;
        }
        LARGE_INTEGER zero{};
        SetFilePointerEx(out, zero, nullptr, FILE_BEGIN);
        SetEndOfFile(out);
        long long got = 0;
        Reply reply;
        const bool sent = Send("GET", url, "", 30000, reply,
                               [&](const char* d, size_t n) {
                                   if (got + static_cast<long long>(n) > dl.size) {
                                       err = "the file is bigger than it should be";
                                       return false;
                                   }
                                   DWORD wrote = 0;
                                   if (!WriteFile(out, d, static_cast<DWORD>(n), &wrote, nullptr) || wrote != n) {
                                       err = "could not write the download (disk full?)";
                                       return false;
                                   }
                                   got += static_cast<long long>(n);
                                   std::lock_guard<std::mutex> l(g_mu);
                                   g_percent = static_cast<int>(got * 100 / dl.size);
                                   return true;
                               },
                               err);
        if (!sent) break;
        const DWORD s = reply.status;
        if (s == 301 || s == 302 || s == 303 || s == 307 || s == 308) {
            if (reply.location.empty()) {
                err = "the download server sent on to nowhere";
                break;
            }
            if (reply.location[0] == '/') {  // on the same host
                upd::Url u;
                upd::ParseUrl(url, u);
                url = std::string(u.https ? "https://" : "http://") + u.host +
                      ((u.https && u.port == 443) || (!u.https && u.port == 80) ? "" : ":" + std::to_string(u.port)) +
                      reply.location;
            } else {
                url = reply.location;
            }
            continue;
        }
        if (s != 200) {
            err = "the download server answered " + std::to_string(s);
            break;
        }
        if (got != dl.size) {
            err = "the download was cut short (" + std::to_string(got) + " of " + std::to_string(dl.size) + " bytes)";
            break;
        }
        done = true;
    }
    if (!done && err.empty()) err = "too many redirects";
    CloseHandle(out);
    return done;
}

void Fail(const std::string& why) {
    {
        std::lock_guard<std::mutex> l(g_mu);
        g_job = "error";
        g_percent = 0;
        g_error = why;
        ++g_fails;
    }
    Say(2, "the update did not go through: " + why);
}

void DoInstall() {
    upd::Download dl;
    bool look = false;
    {
        std::lock_guard<std::mutex> l(g_mu);
        if (!g_state.on) {
            g_job = "error";
            g_error = "Looking for updates is off.";
            return;
        }
        // Only a setup the server named in a look made by this run; else a
        // fresh look first (1.0.0 bug round, 2026-12-13: update.txt named it).
        if (upd::UsableDownload(g_fresh, g_cfg.version, g_cfg.allowLocalHttp)) dl = g_fresh;
        else look = true;
        g_job = "downloading";
        g_percent = 0;
        g_error.clear();
    }
    if (look) {
        std::string err;
        const bool answered = DoCheck(true, true, &err);
        if (g_stop.load()) return;
        if (!answered) {
            Fail("the Update server could not be asked where the setup is (" + (err.empty() ? std::string("no answer") : err) +
                 "). Nothing was changed: press Update to try again.");
            return;
        }
        std::lock_guard<std::mutex> l(g_mu);
        if (!upd::UsableDownload(g_fresh, g_cfg.version, g_cfg.allowLocalHttp)) {
            g_job = "error";
            g_percent = 0;
            g_error = "No newer version is known: press Look now first.";
            return;
        }
        dl = g_fresh;
    }
    const bool admin = Elevated();
    const std::wstring dir = UpdatesFolder(admin);
    if (dir.empty()) {
        Fail(kNoSafeFolder);
        return;
    }
    CreateDirectoryW(dir.c_str(), nullptr);
    std::wstring file;
    // (tries: 0 with the answer at hand, 1 after the one fresh look a stale answer gets: below.)
    for (int tries = 0;; ++tries) {
        file = dir + L"\\HovercraftAudio-Setup-" + Wide(dl.version) + L".exe";
        const std::wstring part = file + L".part";
        // A setup downloaded before and still whole is used again.
        if (FileMatches(file, dl) == Match::Yes) break;
        Say(0, "downloading Hovercraft Audio " + dl.version + " (" + std::to_string(dl.size / 1024) + " KB) from " + HostOf(dl.url));
        std::string err;
        bool got = DownloadTo(dl, part, err);
        // A download that stalled or was cut short is tried ONCE more by itself
        // (2026-12-11: the studio PC's first try waited 30 s for nothing, the next
        // took 1.6 s). Then it stops: the owner, "if not, press Update again".
        if (!got && !g_stop.load() && upd::RetryDownload(err)) {
            Say(1, "the download did not finish (" + err + "): trying once more");
            DeleteFileW(part.c_str());
            err.clear();
            {
                std::lock_guard<std::mutex> l(g_mu);
                g_percent = 0;
            }
            got = DownloadTo(dl, part, err);
        }
        bool wrongFile = false;
        if (got) {
            SetJob("checking", 100);
            const Match m = FileMatches(part, dl);
            if (m == Match::CannotOpen) {
                const DWORD e = GetLastError();
                DeleteFileW(part.c_str());
                Fail("the download could not be read back to check it (error " + std::to_string(e) +
                     "; a virus scanner holding it?). Nothing was changed: press Update to try again.");
                return;
            }
            wrongFile = m == Match::No;
            if (!wrongFile) {
                if (!MoveWithRetry(part, file)) {
                    DeleteFileW(part.c_str());
                    Fail("could not keep the download (error " + std::to_string(GetLastError()) + ").");
                    return;
                }
                break;
            }
        }
        DeleteFileW(part.c_str());
        if (g_stop.load()) return;
        // The answer was stale: the server no longer has the setup it named
        // (a newer version came out since that look), or another file came. It
        // is dropped, the server is asked once more, and the download is tried
        // once with what it says now. Before, every press used the same dead
        // answer again (audit of 1.2.0, UPD-2).
        if (upd::LookAgainOnce(tries, wrongFile, err)) {
            Say(1, std::string(wrongFile ? "the file that came is not the setup the Update server named"
                                         : "the setup the Update server named could not be had (" + err + ")") +
                       ": asking the server again");
            {
                std::lock_guard<std::mutex> l(g_mu);
                g_fresh = upd::Download{};  // never used again: without a new answer the next press looks first
                g_job = "downloading";
                g_percent = 0;
            }
            std::string lookErr;
            const bool answered = DoCheck(true, true, &lookErr);
            if (g_stop.load()) return;
            if (!answered) {
                Fail("the setup could not be downloaded, and the Update server could not be asked again where it is (" +
                     (lookErr.empty() ? std::string("no answer") : lookErr) + "). Nothing was changed: press Update to try again.");
                return;
            }
            bool usable;
            {
                std::lock_guard<std::mutex> l(g_mu);
                usable = upd::UsableDownload(g_fresh, g_cfg.version, g_cfg.allowLocalHttp);
                if (usable) dl = g_fresh;
            }
            if (!usable) {
                Fail("the Update server names no newer setup now. Nothing was changed: press Look now a little later.");
                return;
            }
            continue;
        }
        if (wrongFile)
            Fail("the downloaded file is not the right one (its fingerprint or size does not match), so it was not "
                 "started. Nothing was changed.");
        else if (upd::SetupGone(err))
            // (After the fresh look too: pressing Update again would not help.)
            Fail("the Update server does not have the setup it names (" + err + "). Nothing was changed: try again later.");
        else
            Fail("the download did not finish: " + err + ". Nothing was changed: press Update to try again.");
        return;
    }
    // The very file that was checked is started: it is held open (no one may
    // write it) from its check until the setup runs.
    SetJob("starting", 100);
    HANDLE hold = CreateFileW(file.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    std::string hex;
    long long size = 0;
    if (hold == INVALID_HANDLE_VALUE || !HashFile(hold, hex, size) || hex != dl.sha256 || size != dl.size) {
        if (hold != INVALID_HANDLE_VALUE) CloseHandle(hold);
        DeleteFileW(file.c_str());
        Fail("the downloaded file changed before it could be started, so it was not. Nothing was changed.");
        return;
    }
    STARTUPINFOW si{};
    si.cb = sizeof si;
    PROCESS_INFORMATION pi{};
    // (/keep-admin: this router runs as administrator, so the setup starts it again so.)
    std::wstring cmd = L"\"" + file + L"\" /update" + (admin ? L" /keep-admin" : L"");
    // (Out of an app's job, if the router runs in one: it must outlive the router it stops.)
    BOOL started = CreateProcessW(file.c_str(), cmd.data(), nullptr, nullptr, FALSE, CREATE_BREAKAWAY_FROM_JOB, nullptr,
                                  dir.c_str(), &si, &pi);
    if (!started) started = CreateProcessW(file.c_str(), cmd.data(), nullptr, nullptr, FALSE, 0, nullptr, dir.c_str(), &si, &pi);
    const DWORD startError = GetLastError();
    CloseHandle(hold);
    if (!started) {
        Fail("the setup could not be started (error " + std::to_string(startError) + ").");
        return;
    }
    CloseHandle(pi.hThread);
    AllowSetForegroundWindow(pi.dwProcessId);  // its window and Windows' "Yes" come to the front
    {
        std::lock_guard<std::mutex> l(g_mu);
        upd::State st = g_state;
        st.seen = st.noticed = dl.version;
        SaveLocked(st);
        g_job = "started";
    }
    Say(0, upd::SetupStartedText(dl.version, Elevated()));
    // The setup stops this router when it installs. If it ends and the router
    // is still here, the update did not happen.
    while (!g_stop.load() && WaitForSingleObject(pi.hProcess, 300) == WAIT_TIMEOUT) {
    }
    if (g_stop.load()) {
        CloseHandle(pi.hProcess);
        return;
    }
    DWORD code = 1;
    GetExitCodeProcess(pi.hProcess, &code);
    CloseHandle(pi.hProcess);
    if (code == 0) {
        SetJob("");
        Say(0, "the setup finished");
    } else {
        Fail(upd::SetupFailedText(code, Elevated()));
    }
}

void CleanDownloads();  // (below)

void Worker() {
    // The first look a little after the start (not while Windows is still signing in).
    auto next = std::chrono::steady_clock::now() + std::chrono::seconds(30);
    bool cleanedAgain = false;
    for (;;) {
        bool check = false, install = false;
        {
            std::unique_lock<std::mutex> l(g_reqMu);
            g_cv.wait_until(l, next, [] { return g_stop.load() || g_wantCheck || g_wantInstall; });
            if (g_stop.load()) return;
            install = g_wantInstall;
            check = g_wantCheck;
            g_wantInstall = g_wantCheck = false;
        }
        // Both asked for: the look first, so Update installs what the server
        // says now, not what an earlier look said (audit of 1.2.0, UPD-11).
        if (check) DoCheck(true);
        if (install) DoInstall();
        if (!install && !check) {
            // Once more a little after the start: right after an update the setup
            // that started this router still runs from that folder, and its file
            // stayed until the next start (laptop, 2026-12-12).
            if (!cleanedAgain) {
                CleanDownloads();
                cleanedAgain = true;
            }
            DoCheck(false);
            next = std::chrono::steady_clock::now() + std::chrono::seconds(60);
        }
    }
}

// Setups of this version or older, and broken-off downloads, are not needed.
// Both places a setup is downloaded to: the user's folder, and the programs'
// folder when this router runs as administrator (never cleaned before: review,
// 2026-12-12).
void CleanDownloadsIn(const std::wstring& dir);
void CleanDownloads() {
    const std::wstring mine = g_cfg.stateDir + L"\\updates";
    if (!Elevated()) {
        CleanDownloadsIn(mine);
        return;
    }
    // As administrator only the programs' own folder: nothing is deleted in the
    // user's folder, which any program of theirs can change (1.0.0 bug round,
    // 2026-12-13); the router's next start as the user cleans it.
    const std::wstring admin = UpdatesFolder(true);
    if (!admin.empty() && _wcsicmp(admin.c_str(), mine.c_str()) != 0) CleanDownloadsIn(admin);
}

// Never through a link: the folder and the one it is in must be real folders
// (the user's own folder is writable by any program of theirs, and a router
// run as administrator would delete wherever a junction there leads: review,
// 2026-12-12).
bool RealFolder(const std::wstring& dir) {
    const DWORD a = GetFileAttributesW(dir.c_str());
    return a != INVALID_FILE_ATTRIBUTES && (a & FILE_ATTRIBUTE_DIRECTORY) && !(a & FILE_ATTRIBUTE_REPARSE_POINT);
}

void CleanDownloadsIn(const std::wstring& dir) {
    const size_t slash = dir.find_last_of(L"\\/");
    if (!RealFolder(dir) || (slash != std::wstring::npos && !RealFolder(dir.substr(0, slash)))) return;
    WIN32_FIND_DATAW fd;
    HANDLE h = FindFirstFileW((dir + L"\\*").c_str(), &fd);
    if (h == INVALID_HANDLE_VALUE) return;
    do {
        const std::wstring name = fd.cFileName;
        if (fd.dwFileAttributes & (FILE_ATTRIBUTE_DIRECTORY | FILE_ATTRIBUTE_REPARSE_POINT)) continue;
        const std::wstring prefix = L"HovercraftAudio-Setup-";
        bool old = name.size() > 5 && name.substr(name.size() - 5) == L".part";
        if (!old && name.rfind(prefix, 0) == 0 && name.size() > prefix.size() + 4 && name.substr(name.size() - 4) == L".exe") {
            const std::string v = Narrow(name.substr(prefix.size(), name.size() - prefix.size() - 4));
            old = upd::ValidVersion(v) && upd::CompareVersions(v, g_cfg.version) <= 0;
        }
        if (old) DeleteFileW((dir + L"\\" + name).c_str());
    } while (FindNextFileW(h, &fd));
    FindClose(h);
}

std::string Quote(std::string s) {
    for (char& c : s)
        if (c == '"' || c == '\n' || c == '\r') c = '\'';
    return "\"" + s + "\"";
}

}  // namespace

void Start(const Config& c) {
    g_cfg = c;
    {
        std::lock_guard<std::mutex> l(g_mu);
        std::ifstream f(std::filesystem::path(StatePath()), std::ios::binary);
        std::stringstream ss;
        ss << f.rdbuf();
        g_state = upd::ParseState(ss.str(), g_cfg.startOn);
    }
    CleanDownloads();
    g_stop.store(false);
    if (!g_cfg.server.empty()) g_thread = std::thread(Worker);
}

void Stop() {
    {
        std::lock_guard<std::mutex> l(g_reqMu);  // (so the worker cannot miss it between its test and its wait)
        g_stop.store(true);
    }
    {
        std::lock_guard<std::mutex> l(g_netMu);  // a download or look under way ends at once
        if (g_net) {
            WinHttpCloseHandle(g_net);
            g_net = nullptr;
        }
    }
    g_cv.notify_all();
    if (g_thread.joinable()) g_thread.join();
}

View Get() {
    std::lock_guard<std::mutex> l(g_mu);
    const upd::State& st = g_state;
    View v;
    v.available = !g_cfg.server.empty();
    v.on = st.on && v.available;
    v.version = g_cfg.version;
    if (v.on) {
        v.checking = g_checking;
        v.failed = st.failed;
        const auto ahead = upd::Ahead(g_cfg.version, st.versions);
        v.latest = ahead.first;
        v.behind = ahead.second;
        v.seen = v.behind > 0 && st.seen == v.latest;
        v.noticed = v.behind > 0 && st.noticed == v.latest;
        // Offered from this run's look, or (version and size only) from update.txt: Update then looks again first.
        const bool fresh = upd::UsableDownload(g_fresh, g_cfg.version, g_cfg.allowLocalHttp);
        const std::string dlVersion = fresh ? g_fresh.version : st.dlVersion;
        const long long dlSize = fresh ? g_fresh.size : st.dlSize;
        v.canInstall = v.behind > 0 && dlVersion == v.latest && dlSize > 0;
        v.size = v.canInstall ? dlSize : 0;
        v.last = st.last;
    }
    v.job = g_job;
    v.percent = g_percent;
    v.error = g_error;
    v.fails = g_fails;
    return v;
}

bool RunsElevated() { return Elevated(); }

std::string StatusLine(const View& v) {
    std::ostringstream o;
    o << "update available=" << v.available << " on=" << v.on << " checking=" << v.checking << " failed=" << v.failed
      << " version=" << v.version << " latest=" << v.latest << " behind=" << v.behind << " seen=" << v.seen
      << " noticed=" << v.noticed << " install=" << v.canInstall << " size=" << v.size << " last=" << v.last
      << " job=" << (v.job.empty() ? "none" : v.job) << " percent=" << v.percent << " fails=" << v.fails
      << " error=" << Quote(v.error) << "\n";
    return o.str();
}

std::string Command(const std::string& arg) {
    if (arg.empty() || arg == "status") return StatusLine(Get());
    if (g_cfg.server.empty()) return "error this build has no Update server\n";
    if (arg == "check") {
        if (!Get().on) return "error looking for updates is off\n";
        Request(false);
        return "ok looking\n";
    }
    if (arg == "on" || arg == "off") {
        {
            std::lock_guard<std::mutex> l(g_mu);
            // (Off while an update is under way would hide it while it goes on: review, 2026-12-10.)
            if (arg == "off" && Busy(g_job)) return "error an update is under way: wait until it is done\n";
            const upd::State before = g_state;
            upd::State st = g_state;
            if (arg == "off") {
                st = upd::State{};
                st.on = false;  // off keeps nothing: no number, no answers
                g_fresh = upd::Download{};
                if (g_job == "error") {
                    g_job.clear();
                    g_error.clear();
                }
            } else if (!st.on || st.id.empty()) {
                st.on = true;
                if (st.id.empty()) st.id = NewId();
            }
            st.chosen = true;
            if (!SaveLocked(st)) {
                g_state = before;
                return "error the choice could not be saved in update.txt (disk full, or the folder not writable)\n";
            }
        }
        Say(0, arg == "on" ? "looking for updates once a week is on" : "looking for updates is off (this install's number is forgotten)");
        if (arg == "on") Request(false);
        return "ok\n";
    }
    if (arg == "seen" || arg == "noticed") {
        std::lock_guard<std::mutex> l(g_mu);
        upd::State st = g_state;
        const auto ahead = upd::Ahead(g_cfg.version, st.versions);
        if (st.on && ahead.second > 0) {
            (arg == "seen" ? st.seen : st.noticed) = ahead.first;
            SaveLocked(st);
        }
        return "ok\n";
    }
    if (arg == "install") {
        {
            std::lock_guard<std::mutex> l(g_mu);
            if (g_job == "downloading" || g_job == "checking" || g_job == "starting" || g_job == "started")
                return "error an update is under way\n";
            const upd::State& st = g_state;
            if (!st.on) return "error looking for updates is off\n";
            // A newer setup known from this run's look, or named in update.txt
            // (then Update looks again first and installs only what the server says).
            const bool known = upd::UsableDownload(g_fresh, g_cfg.version, g_cfg.allowLocalHttp) ||
                               (upd::ValidVersion(st.dlVersion) && upd::CompareVersions(st.dlVersion, g_cfg.version) > 0);
            if (!known) return "error no newer version is known: look first\n";
            if (UpdatesFolder(Elevated()).empty()) return std::string("error ") + kNoSafeFolder + "\n";
            g_job = "downloading";  // at once, so the window shows it
            g_percent = 0;
            g_error.clear();
        }
        Request(true);
        return "ok downloading\n";
    }
    return "error use: update [check|on|off|seen|noticed|install]\n";
}

}  // namespace ar::updater
