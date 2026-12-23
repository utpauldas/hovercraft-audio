// Hovercraft Audio - the Update button's rules that need no network: versions, the
// kept state, when to look, the server's answer, which addresses are trusted.
// The talking and downloading is in src/router/updater.cpp.
// Copyright (C) 2026 Samz Paul. Licensed under the GNU GPL version 3.
//
// As in the owner's other apps: on by default, the
// user can turn it off; once a week (and at once after the version changed) it
// sends five things and no others: a random number made for this install, the
// app, "program", the version, "windows". Off forgets the number.
#pragma once

#include <cstdint>
#include <cstdlib>
#include <cwctype>
#include <string>
#include <utility>
#include <vector>

namespace ar::upd {

constexpr int64_t kWeekMs = 7LL * 24 * 60 * 60 * 1000;
constexpr int64_t kRetryMs = 60LL * 60 * 1000;            // after a look that did not get through
constexpr size_t kMostAnswer = 20000;
constexpr size_t kMostVersions = 300;
constexpr int64_t kMostSetupBytes = 64LL * 1024 * 1024;

// "1.2.3": three numbers of one to four digits.
inline bool ValidVersion(const std::string& v) {
    int dots = 0, digits = 0;
    for (char c : v) {
        if (c >= '0' && c <= '9') {
            if (++digits > 4) return false;
        } else if (c == '.') {
            if (digits == 0 || ++dots > 2) return false;
            digits = 0;
        } else {
            return false;
        }
    }
    return dots == 2 && digits > 0;
}

// Below 0 when a is the older, above 0 when it is the newer (by the numbers: 0.10.0 > 0.9.0).
inline int CompareVersions(const std::string& a, const std::string& b) {
    auto parts = [](const std::string& v, long out[3]) {
        out[0] = out[1] = out[2] = 0;
        size_t p = 0;
        for (int i = 0; i < 3 && p <= v.size(); ++i) {
            out[i] = std::strtol(v.c_str() + p, nullptr, 10);
            const size_t d = v.find('.', p);
            if (d == std::string::npos) break;
            p = d + 1;
        }
    };
    long x[3], y[3];
    parts(a, x);
    parts(b, y);
    for (int i = 0; i < 3; ++i)
        if (x[i] != y[i]) return x[i] < y[i] ? -1 : 1;
    return 0;
}

inline bool ValidSha256(const std::string& s) {
    if (s.size() != 64) return false;
    for (char c : s)
        if (!((c >= '0' && c <= '9') || (c >= 'a' && c <= 'f'))) return false;
    return true;
}

// The install's number, as the server takes it: 8-4-4-4-12 lowercase hex.
inline bool ValidId(const std::string& s) {
    if (s.size() != 36) return false;
    for (size_t i = 0; i < s.size(); ++i) {
        const char c = s[i];
        if (i == 8 || i == 13 || i == 18 || i == 23) {
            if (c != '-') return false;
        } else if (!((c >= '0' && c <= '9') || (c >= 'a' && c <= 'f'))) {
            return false;
        }
    }
    return true;
}

// A random (version 4) id from 16 random bytes.
inline std::string IdFromBytes(const unsigned char b[16]) {
    unsigned char r[16];
    for (int i = 0; i < 16; ++i) r[i] = b[i];
    r[6] = static_cast<unsigned char>((r[6] & 0x0f) | 0x40);
    r[8] = static_cast<unsigned char>((r[8] & 0x3f) | 0x80);
    static const char* hex = "0123456789abcdef";
    std::string s;
    for (int i = 0; i < 16; ++i) {
        if (i == 4 || i == 6 || i == 8 || i == 10) s += '-';
        s += hex[r[i] >> 4];
        s += hex[r[i] & 15];
    }
    return s;
}

// ---------------------------------------------------------------------------
// Addresses: only https, only hosts we trust (and, for the tests alone, plain
// http on this computer).

struct Url {
    bool https = false;
    std::string host;
    int port = 0;
    std::string path;  // with the query, starting with '/'
};

inline bool ParseUrl(const std::string& s, Url& u) {
    if (s.size() > 2000) return false;
    for (char c : s)
        if (static_cast<unsigned char>(c) <= 0x20 || c == '\\' || c == '"' || static_cast<unsigned char>(c) >= 0x7f) return false;
    size_t p;
    if (s.rfind("https://", 0) == 0) {
        u.https = true;
        p = 8;
    } else if (s.rfind("http://", 0) == 0) {
        u.https = false;
        p = 7;
    } else {
        return false;
    }
    const size_t slash = s.find('/', p);
    const std::string authority = s.substr(p, slash == std::string::npos ? std::string::npos : slash - p);
    u.path = slash == std::string::npos ? "/" : s.substr(slash);
    if (authority.empty() || authority.find('@') != std::string::npos) return false;  // no user:password@
    const size_t colon = authority.find(':');
    u.host = authority.substr(0, colon);
    u.port = u.https ? 443 : 80;
    if (colon != std::string::npos) {
        const std::string port = authority.substr(colon + 1);
        if (port.empty() || port.size() > 5) return false;
        for (char c : port)
            if (c < '0' || c > '9') return false;
        u.port = std::atoi(port.c_str());
        if (u.port < 1 || u.port > 65535) return false;
    }
    if (u.host.empty()) return false;
    for (char& c : u.host) {
        if (c >= 'A' && c <= 'Z') c = static_cast<char>(c - 'A' + 'a');
        if (!((c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '.' || c == '-')) return false;
    }
    return true;
}

// Where the setup may come from: only the Update server's own files of this
// app, https://harmony-plus.samzpaul.workers.dev/files/hovercraft-audio/<file>,
// a plain file name and nothing after it (1.0.0 bug round, 2026-12-13: GitHub
// was trusted too, so a setup anyone put in a GitHub release of their own
// passed; the setups have been kept on the Update server since 2026-12-10).
constexpr const char* kTrustedHost = "harmony-plus.samzpaul.workers.dev";
constexpr const char* kTrustedPath = "/files/hovercraft-audio/";

inline bool IsLocalHost(const std::string& host) { return host == "127.0.0.1" || host == "localhost"; }

inline bool TrustedUrl(const std::string& s, bool allowLocalHttp) {
    Url u;
    if (!ParseUrl(s, u)) return false;
    if (allowLocalHttp && IsLocalHost(u.host)) return true;
    if (!u.https || u.host != kTrustedHost || u.port != 443) return false;
    const std::string prefix = kTrustedPath;
    if (u.path.size() <= prefix.size() || u.path.compare(0, prefix.size(), prefix) != 0) return false;
    // The file's name: letters, digits, '.', '_', '+', '-'; no "..", no folder, query or '%'.
    const std::string name = u.path.substr(prefix.size());
    if (name.size() > 100 || name.find("..") != std::string::npos || name[0] == '.') return false;
    for (char c : name)
        if (!((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '.' || c == '_' ||
              c == '+' || c == '-'))
            return false;
    return true;
}

// ---------------------------------------------------------------------------
// A small JSON reader for the server's answer (strict, no more than it needs).

struct Json {
    enum Kind { Null, Bool, Number, String, Array, Object } kind = Null;
    bool b = false;
    double n = 0.0;
    std::string s;
    std::vector<Json> items;
    std::vector<std::pair<std::string, Json>> fields;
    const Json* Get(const std::string& key) const {
        for (const auto& f : fields)
            if (f.first == key) return &f.second;
        return nullptr;
    }
};

class JsonReader {
public:
    explicit JsonReader(const std::string& t) : t_(t) {}
    bool Read(Json& out) {
        if (!Value(out, 0)) return false;
        Space();
        return p_ == t_.size();
    }

private:
    const std::string& t_;
    size_t p_ = 0;

    void Space() {
        while (p_ < t_.size() && (t_[p_] == ' ' || t_[p_] == '\t' || t_[p_] == '\n' || t_[p_] == '\r')) ++p_;
    }
    bool Word(const char* w) {
        size_t i = 0;
        while (w[i]) {
            if (p_ + i >= t_.size() || t_[p_ + i] != w[i]) return false;
            ++i;
        }
        p_ += i;
        return true;
    }
    static void Utf8(std::string& s, unsigned cp) {
        if (cp < 0x80) s += static_cast<char>(cp);
        else if (cp < 0x800) {
            s += static_cast<char>(0xC0 | (cp >> 6));
            s += static_cast<char>(0x80 | (cp & 0x3F));
        } else if (cp < 0x10000) {
            s += static_cast<char>(0xE0 | (cp >> 12));
            s += static_cast<char>(0x80 | ((cp >> 6) & 0x3F));
            s += static_cast<char>(0x80 | (cp & 0x3F));
        } else {
            s += static_cast<char>(0xF0 | (cp >> 18));
            s += static_cast<char>(0x80 | ((cp >> 12) & 0x3F));
            s += static_cast<char>(0x80 | ((cp >> 6) & 0x3F));
            s += static_cast<char>(0x80 | (cp & 0x3F));
        }
    }
    bool Hex4(unsigned& v) {
        if (p_ + 4 > t_.size()) return false;
        v = 0;
        for (int i = 0; i < 4; ++i) {
            const char c = t_[p_++];
            v <<= 4;
            if (c >= '0' && c <= '9') v |= static_cast<unsigned>(c - '0');
            else if (c >= 'a' && c <= 'f') v |= static_cast<unsigned>(c - 'a' + 10);
            else if (c >= 'A' && c <= 'F') v |= static_cast<unsigned>(c - 'A' + 10);
            else return false;
        }
        return true;
    }
    bool Str(std::string& s) {
        if (p_ >= t_.size() || t_[p_] != '"') return false;
        ++p_;
        while (p_ < t_.size()) {
            const char c = t_[p_++];
            if (c == '"') return true;
            if (static_cast<unsigned char>(c) < 0x20) return false;
            if (c != '\\') {
                s += c;
                continue;
            }
            if (p_ >= t_.size()) return false;
            const char e = t_[p_++];
            switch (e) {
                case '"': s += '"'; break;
                case '\\': s += '\\'; break;
                case '/': s += '/'; break;
                case 'b': s += '\b'; break;
                case 'f': s += '\f'; break;
                case 'n': s += '\n'; break;
                case 'r': s += '\r'; break;
                case 't': s += '\t'; break;
                case 'u': {
                    unsigned cp;
                    if (!Hex4(cp)) return false;
                    if (cp >= 0xD800 && cp <= 0xDBFF) {  // a surrogate pair
                        unsigned lo;
                        if (!Word("\\u") || !Hex4(lo) || lo < 0xDC00 || lo > 0xDFFF) return false;
                        cp = 0x10000 + ((cp - 0xD800) << 10) + (lo - 0xDC00);
                    } else if (cp >= 0xDC00 && cp <= 0xDFFF) {
                        return false;
                    }
                    Utf8(s, cp);
                    break;
                }
                default: return false;
            }
        }
        return false;
    }
    bool Num(double& n) {
        const size_t start = p_;
        if (p_ < t_.size() && t_[p_] == '-') ++p_;
        if (p_ >= t_.size() || t_[p_] < '0' || t_[p_] > '9') return false;
        if (t_[p_] == '0') ++p_;
        else
            while (p_ < t_.size() && t_[p_] >= '0' && t_[p_] <= '9') ++p_;
        if (p_ < t_.size() && t_[p_] == '.') {
            ++p_;
            if (p_ >= t_.size() || t_[p_] < '0' || t_[p_] > '9') return false;
            while (p_ < t_.size() && t_[p_] >= '0' && t_[p_] <= '9') ++p_;
        }
        if (p_ < t_.size() && (t_[p_] == 'e' || t_[p_] == 'E')) {
            ++p_;
            if (p_ < t_.size() && (t_[p_] == '+' || t_[p_] == '-')) ++p_;
            if (p_ >= t_.size() || t_[p_] < '0' || t_[p_] > '9') return false;
            while (p_ < t_.size() && t_[p_] >= '0' && t_[p_] <= '9') ++p_;
        }
        n = std::strtod(t_.substr(start, p_ - start).c_str(), nullptr);
        return true;
    }
    bool Value(Json& v, int depth) {
        if (depth > 16) return false;
        Space();
        if (p_ >= t_.size()) return false;
        const char c = t_[p_];
        if (c == '{') {
            ++p_;
            v.kind = Json::Object;
            Space();
            if (p_ < t_.size() && t_[p_] == '}') {
                ++p_;
                return true;
            }
            for (;;) {
                Space();
                std::string key;
                if (!Str(key)) return false;
                Space();
                if (p_ >= t_.size() || t_[p_] != ':') return false;
                ++p_;
                Json item;
                if (!Value(item, depth + 1)) return false;
                v.fields.emplace_back(key, std::move(item));
                Space();
                if (p_ < t_.size() && t_[p_] == ',') {
                    ++p_;
                    continue;
                }
                if (p_ < t_.size() && t_[p_] == '}') {
                    ++p_;
                    return true;
                }
                return false;
            }
        }
        if (c == '[') {
            ++p_;
            v.kind = Json::Array;
            Space();
            if (p_ < t_.size() && t_[p_] == ']') {
                ++p_;
                return true;
            }
            for (;;) {
                Json item;
                if (!Value(item, depth + 1)) return false;
                v.items.push_back(std::move(item));
                Space();
                if (p_ < t_.size() && t_[p_] == ',') {
                    ++p_;
                    continue;
                }
                if (p_ < t_.size() && t_[p_] == ']') {
                    ++p_;
                    return true;
                }
                return false;
            }
        }
        if (c == '"') {
            v.kind = Json::String;
            return Str(v.s);
        }
        if (Word("true")) {
            v.kind = Json::Bool;
            v.b = true;
            return true;
        }
        if (Word("false")) {
            v.kind = Json::Bool;
            return true;
        }
        if (Word("null")) {
            v.kind = Json::Null;
            return true;
        }
        v.kind = Json::Number;
        return Num(v.n);
    }
};

inline bool ParseJson(const std::string& text, Json& out) {
    JsonReader r(text);
    return r.Read(out);
}

// ---------------------------------------------------------------------------
// The server's answer: {"versions":[...], "download":{"version","url","sha256","size"}}

struct Download {
    std::string version, url, sha256;
    int64_t size = 0;
    bool Valid(bool allowLocalHttp) const {
        return ValidVersion(version) && ValidSha256(sha256) && size > 0 && size <= kMostSetupBytes &&
               TrustedUrl(url, allowLocalHttp);
    }
};

struct Answer {
    std::vector<std::string> versions;
    bool hasDownload = false;
    Download download;
};

// False when it is not an answer of ours. A download that is not right in every
// way (an address not trusted, no fingerprint, a version not in the list) is
// left out, never half-used.
inline bool ParseAnswer(const std::string& text, bool allowLocalHttp, Answer& a) {
    a = Answer();
    if (text.size() > kMostAnswer) return false;
    Json root;
    if (!ParseJson(text, root) || root.kind != Json::Object) return false;
    const Json* versions = root.Get("versions");
    if (!versions || versions->kind != Json::Array || versions->items.size() > kMostVersions) return false;
    for (const Json& v : versions->items)
        if (v.kind == Json::String && ValidVersion(v.s)) a.versions.push_back(v.s);
    const Json* d = root.Get("download");
    if (d && d->kind == Json::Object) {
        const Json *ver = d->Get("version"), *url = d->Get("url"), *sha = d->Get("sha256"), *size = d->Get("size");
        // The size is held to what a setup can be while still a double, before
        // it becomes a whole number: 1e30 or 1e400 (infinity) turned into one
        // is not defined in C++ (audit of 1.2.0, UPD-13). Not-a-number fails
        // both comparisons.
        if (ver && url && sha && size && ver->kind == Json::String && url->kind == Json::String && sha->kind == Json::String &&
            size->kind == Json::Number && size->n >= 1.0 && size->n <= static_cast<double>(kMostSetupBytes) &&
            size->n == static_cast<double>(static_cast<int64_t>(size->n))) {
            Download dl{ver->s, url->s, sha->s, static_cast<int64_t>(size->n)};
            bool listed = false;
            for (const std::string& v : a.versions) listed = listed || v == dl.version;
            if (listed && dl.Valid(allowLocalHttp)) {
                a.hasDownload = true;
                a.download = dl;
            }
        }
    }
    return true;
}

// What a look sends: these five and nothing else.
inline std::string CheckBody(const std::string& id, const std::string& version) {
    return "{\"id\":\"" + id + "\",\"app\":\"hovercraft-audio\",\"product\":\"program\",\"version\":\"" + version +
           "\",\"os\":\"windows\"}";
}

// ---------------------------------------------------------------------------
// What is kept between runs (update.txt in the router's folder), one key=value a line.

struct State {
    bool on = true;
    bool chosen = false;  // the user said On or Off (else the default holds)
    std::string id;
    int64_t last = 0;     // when a look last got an answer (ms since 1970), 0: never
    int64_t tried = 0;    // when a look was last started
    bool failed = false;
    std::vector<std::string> versions;
    std::string told;     // the version the last answered look sent
    std::string seen;     // the newest version the user has opened the Update panel for
    std::string noticed;  // the newest version the tray has said is out
    // The newest setup the server named: only its version and size are kept,
    // so the Update panel can offer it after a restart. Never where it is or its
    // fingerprint (1.0.0 bug round, 2026-12-13): update.txt can be written by
    // any program the user runs, and a router run as administrator would have
    // downloaded and started, without Windows asking, whatever it named. What
    // is installed is always a setup the server named in a look made by this
    // run of the router (kept in memory only: UsableDownload), or a fresh look
    // is made first.
    std::string dlVersion;
    int64_t dlSize = 0;
};

// The setup Update may install: one a look made in this run of the router got
// from the server (never one read back from update.txt), right in every way and
// newer than this version. Otherwise a fresh look comes first.
inline bool UsableDownload(const Download& fromThisRun, const std::string& version, bool allowLocalHttp) {
    return fromThisRun.Valid(allowLocalHttp) && CompareVersions(fromThisRun.version, version) > 0;
}

inline State ParseState(const std::string& text, bool startOn) {
    State s;
    s.on = startOn;
    size_t p = 0;
    while (p < text.size()) {
        size_t e = text.find('\n', p);
        if (e == std::string::npos) e = text.size();
        std::string line = text.substr(p, e - p);
        p = e + 1;
        while (!line.empty() && (line.back() == '\r' || line.back() == ' ')) line.pop_back();
        const size_t eq = line.find('=');
        if (eq == std::string::npos) continue;
        const std::string k = line.substr(0, eq), v = line.substr(eq + 1);
        if (k == "on") {
            s.on = v == "1";
            s.chosen = true;
        } else if (k == "id" && ValidId(v)) s.id = v;
        else if (k == "last") s.last = std::strtoll(v.c_str(), nullptr, 10);
        else if (k == "tried") s.tried = std::strtoll(v.c_str(), nullptr, 10);
        else if (k == "failed") s.failed = v == "1";
        else if (k == "versions") {
            size_t q = 0;
            while (q < v.size()) {
                size_t sp = v.find(' ', q);
                if (sp == std::string::npos) sp = v.size();
                const std::string one = v.substr(q, sp - q);
                if (ValidVersion(one) && s.versions.size() < kMostVersions) s.versions.push_back(one);
                q = sp + 1;
            }
        } else if (k == "told" && ValidVersion(v)) s.told = v;
        else if (k == "seen" && ValidVersion(v)) s.seen = v;
        else if (k == "noticed" && ValidVersion(v)) s.noticed = v;
        else if (k == "dl_version" && ValidVersion(v)) s.dlVersion = v;
        else if (k == "dl_size") {
            const int64_t n = std::strtoll(v.c_str(), nullptr, 10);
            if (n > 0 && n <= kMostSetupBytes) s.dlSize = n;
        }
        // (dl_url and dl_sha256, kept up to 0.3.8, are not read: see State.)
    }
    if (!s.on) s = State{false, true};  // off keeps nothing
    return s;
}

inline std::string StateText(const State& s) {
    if (!s.on) return "on=0\n";
    std::string t = "on=1\n";
    if (!s.id.empty()) t += "id=" + s.id + "\n";
    if (s.last) t += "last=" + std::to_string(s.last) + "\n";
    if (s.tried) t += "tried=" + std::to_string(s.tried) + "\n";
    if (s.failed) t += "failed=1\n";
    if (!s.versions.empty()) {
        t += "versions=";
        for (size_t i = 0; i < s.versions.size(); ++i) t += (i ? " " : "") + s.versions[i];
        t += "\n";
    }
    if (!s.told.empty()) t += "told=" + s.told + "\n";
    if (!s.seen.empty()) t += "seen=" + s.seen + "\n";
    if (!s.noticed.empty()) t += "noticed=" + s.noticed + "\n";
    if (!s.dlVersion.empty()) t += "dl_version=" + s.dlVersion + "\ndl_size=" + std::to_string(s.dlSize) + "\n";
    return t;
}

// Whether a look is due now: a week after the last answer, at once when this
// version has not been told yet, never within an hour of the last try.
inline bool CheckDue(const State& s, int64_t now, const std::string& version) {
    if (!s.on || s.id.empty()) return false;
    if (s.tried && now >= s.tried && now - s.tried < kRetryMs) return false;
    if (s.told != version) return true;
    // (A clock put back would otherwise hold the next look off for as long.)
    return s.last == 0 || now < s.last || now - s.last >= kWeekMs;
}

// Where the Update button keeps the downloaded setup before it starts it.
// Run as the user: the router's own folder (stateDir\updates). Run as
// administrator (the owner runs the apps so, and with Windows' UAC off every
// program is: 2026-12-11), the setup then starts as administrator without
// Windows asking, so it must lie where only administrators can write, or
// another program could put a DLL next to it that it would load with those
// rights: the program's own folder under Program Files (exeDir\updates).
// Empty when there is no such folder (a dev build run as administrator):
// Update then refuses.
inline std::wstring UpdatesDir(bool elevated, const std::wstring& exeDir, const std::wstring& programFiles,
                               const std::wstring& stateDir) {
    if (!elevated) return stateDir + L"\\updates";
    auto norm = [](std::wstring s) {
        for (wchar_t& c : s) c = c == L'/' ? L'\\' : static_cast<wchar_t>(std::towlower(c));
        while (!s.empty() && s.back() == L'\\') s.pop_back();
        return s;
    };
    const std::wstring e = norm(exeDir), p = norm(programFiles);
    if (p.size() < 3 || e.find(L"..") != std::wstring::npos || e.find(L"\\\\") != std::wstring::npos) return {};
    if (e.size() <= p.size() + 1 || e.compare(0, p.size() + 1, p + L"\\") != 0) return {};
    std::wstring dir = exeDir;
    while (!dir.empty() && (dir.back() == L'\\' || dir.back() == L'/')) dir.pop_back();
    return dir + L"\\updates";
}

// Whether a download that did not finish is tried once more by itself: when
// the network or the server let it down (no answer in time, cut short, could
// not connect, the server answered 5xx). Not when the file was wrong or too
// big, an address was not trusted, the folder could not be written, or the
// router is stopping: trying again would only fail the same way.
inline bool RetryDownload(const std::string& err) {
    for (const char* w : {"no answer in time", "cut short", "could not connect", "the connection broke"})
        if (err.find(w) != std::string::npos) return true;
    const std::string s = "the download server answered 5";
    return err.rfind(s, 0) == 0 && err.size() == s.size() + 2;
}

// Update is pressed with the answer of an earlier look, up to a week old. When
// the server no longer has the setup that answer named (a newer version came
// out since: it answers 404 or 410), or the file that came is not the one
// named (its size or fingerprint), the answer is stale: it is dropped, the
// server is asked once more, and the download is tried once with what it says
// now. Before, every press of Update used the same dead answer again and said
// "press Update to try again", until the next weekly look or a restart (audit
// of 1.2.0, UPD-2).
inline bool SetupGone(const std::string& err) {
    return err == "the download server answered 404" || err == "the download server answered 410";
}

//   tries: fresh looks made for this press of Update so far (once only, never a loop);
//   wrongFile: the download came whole but is not the setup named;
//   err: why the download did not finish (DownloadTo's words).
inline bool LookAgainOnce(int tries, bool wrongFile, const std::string& err) {
    return tries == 0 && (wrongFile || SetupGone(err) || err == "the file is bigger than it should be");
}

// The newest version out, and how many are newer than this one.
inline std::pair<std::string, int> Ahead(const std::string& version, const std::vector<std::string>& versions) {
    std::string latest;
    int behind = 0;
    std::vector<std::string> seen;
    for (const std::string& v : versions) {
        if (!ValidVersion(v)) continue;
        bool dup = false;
        for (const std::string& x : seen) dup = dup || x == v;
        if (dup) continue;
        seen.push_back(v);
        if (latest.empty() || CompareVersions(v, latest) > 0) latest = v;
        if (CompareVersions(v, version) > 0) ++behind;
    }
    return {latest, behind};
}

// What the log and the tray say when the setup of an update starts. Windows
// asks "Yes" only when the router runs as the user; one running as
// administrator (the studio PC: UAC off) starts it without a question
// (2026-12-11: it said "Windows asks" there all the same).
inline std::string SetupStartedText(const std::string& version, bool elevated) {
    return "the setup of " + std::string("Hovercraft Audio ") + version +
           (elevated ? " started as administrator (no question from Windows): it installs, keeping every setting, and "
                       "starts Hovercraft Audio again"
                     : " started: Windows asks \"Yes\" once, then it installs, keeping every setting, and starts "
                       "Hovercraft Audio again");
}

// The same for the question before an update and the note while it downloads.
// When the setup an update started did not finish (exit code 3: cancelled).
// No "Yes" was asked when the router runs as administrator (review, 2026-12-12).
inline std::string SetupFailedText(unsigned long code, bool elevated) {
    if (code == 3) return "the update was cancelled. Nothing was changed.";
    // (The setup's own codes, 1.0.0 bug round, 2026-12-13.)
    if (code == 4) return "another Hovercraft Audio setup was running, so this one did not start. Nothing was changed: "
                          "close the other setup, then press Update to try again.";
    if (code == 5) return "this version needs Windows 10 version 1803 or newer. Nothing was changed.";
    // (The setup's own code from 1.2.1 on: it does not put an older version over a newer one.)
    if (code == 6) return "a newer version is installed already, so this one was not installed. Nothing was changed.";
    return std::string("the setup did not finish (") + (elevated ? "" : "Windows' \"Yes\" was not given, or ") +
           "see HovercraftAudioSetup.log in the TEMP folder). Press Update to try again.";
}

inline const char* AskYesText(bool elevated) {
    return elevated ? "It installs as administrator, without a question from Windows." : "Windows asks \"Yes\" once.";
}

}  // namespace ar::upd
