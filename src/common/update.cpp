#include "update.h"

#include "logger.h"
#include "pathutil.h"
#include "selfarch.h"
#include "version.h"

#include <windows.h>
#include <winhttp.h>
#include <bcrypt.h>

#include <algorithm>
#include <cctype>
#include <cstdlib>
#include <cstring>
#include <cwchar>
#include <map>
#include <sstream>
#include <vector>

#ifndef SEEDRECOVER_UPDATE_REPO
#define SEEDRECOVER_UPDATE_REPO L"zzjj-33/-SeedRe-"
#endif

#ifndef WINHTTP_FLAG_SECURE_PROTOCOL_TLS1_2
#define WINHTTP_FLAG_SECURE_PROTOCOL_TLS1_2 0x00000800
#endif

namespace seedrecover {
namespace {

constexpr unsigned long long kDay100ns = 24ull * 60 * 60 * 10000000ull;

std::wstring Lower(std::wstring s) {
    for (auto& c : s) c = static_cast<wchar_t>(towlower(c));
    return s;
}

bool StartsWith(const std::wstring& s, const wchar_t* p) {
    return s.rfind(p, 0) == 0;
}

bool EndsWith(const std::wstring& s, const wchar_t* p) {
    const size_t n = wcslen(p);
    return s.size() >= n && _wcsicmp(s.c_str() + s.size() - n, p) == 0;
}

bool IsHex64(const std::string& s) {
    if (s.size() != 64) return false;
    for (unsigned char c : s)
        if (!((c >= '0' && c <= '9') || (c >= 'a' && c <= 'f') ||
              (c >= 'A' && c <= 'F')))
            return false;
    return true;
}

bool AllowedHost(const std::wstring& host) {
    const std::wstring h = Lower(host);
    return h == L"github.com" || h == L"api.github.com" ||
           h == L"raw.githubusercontent.com" ||
           EndsWith(h, L".githubusercontent.com");
}

bool AllowedUrl(const std::wstring& url) {
    URL_COMPONENTS uc = {};
    uc.dwStructSize = sizeof(uc);
    uc.dwHostNameLength = (DWORD)-1;
    uc.dwUrlPathLength = (DWORD)-1;
    uc.dwExtraInfoLength = (DWORD)-1;
    if (!WinHttpCrackUrl(url.c_str(), 0, 0, &uc)) return false;
    if (uc.nScheme != INTERNET_SCHEME_HTTPS) return false;
    const std::wstring host(uc.lpszHostName, uc.dwHostNameLength);
    return AllowedHost(host);
}

std::wstring QueryHeader(HINTERNET req, DWORD query) {
    DWORD len = 0;
    WinHttpQueryHeaders(req, query, WINHTTP_HEADER_NAME_BY_INDEX, nullptr,
                        &len, WINHTTP_NO_HEADER_INDEX);
    if (len == 0) return std::wstring();
    std::wstring out(len / sizeof(wchar_t) + 1, L'\0');
    if (!WinHttpQueryHeaders(req, query, WINHTTP_HEADER_NAME_BY_INDEX,
                             &out[0], &len, WINHTTP_NO_HEADER_INDEX))
        return std::wstring();
    out.resize(len / sizeof(wchar_t));
    while (!out.empty() && out.back() == L'\0') out.pop_back();
    return out;
}

bool QueryStatus(HINTERNET req, DWORD& status) {
    DWORD len = sizeof(status);
    return WinHttpQueryHeaders(req, WINHTTP_QUERY_STATUS_CODE |
                                        WINHTTP_QUERY_FLAG_NUMBER,
                               WINHTTP_HEADER_NAME_BY_INDEX, &status, &len,
                               WINHTTP_NO_HEADER_INDEX) != FALSE;
}

struct HttpSession {
    HINTERNET session = nullptr;
    HttpSession() {
        session = WinHttpOpen(L"SeedRecover/" SEEDRECOVER_VERSION_W,
                              WINHTTP_ACCESS_TYPE_DEFAULT_PROXY,
                              WINHTTP_NO_PROXY_NAME, WINHTTP_NO_PROXY_BYPASS, 0);
        if (!session) return;
        WinHttpSetTimeouts(session, 5000, 5000, 10000, 30000);
        DWORD protocols = WINHTTP_FLAG_SECURE_PROTOCOL_TLS1_2;
        WinHttpSetOption(session, WINHTTP_OPTION_SECURE_PROTOCOLS, &protocols,
                         sizeof(protocols));
    }
    ~HttpSession() {
        if (session) WinHttpCloseHandle(session);
    }
    HttpSession(const HttpSession&) = delete;
    HttpSession& operator=(const HttpSession&) = delete;
};

struct HttpRequest {
    HINTERNET connect = nullptr;
    HINTERNET request = nullptr;
    DWORD status = 0;
    ~HttpRequest() {
        if (request) WinHttpCloseHandle(request);
        if (connect) WinHttpCloseHandle(connect);
    }
};

bool OpenRequest(HINTERNET session, const std::wstring& url,
                 const std::wstring& extra_headers, HttpRequest& out,
                 std::wstring& error) {
    if (!AllowedUrl(url)) {
        error = L"update URL is not an allowed GitHub host";
        return false;
    }
    URL_COMPONENTS uc = {};
    uc.dwStructSize = sizeof(uc);
    uc.dwHostNameLength = (DWORD)-1;
    uc.dwUrlPathLength = (DWORD)-1;
    uc.dwExtraInfoLength = (DWORD)-1;
    if (!WinHttpCrackUrl(url.c_str(), 0, 0, &uc)) {
        error = L"cannot parse update URL";
        return false;
    }
    const std::wstring host(uc.lpszHostName, uc.dwHostNameLength);
    std::wstring path(uc.lpszUrlPath, uc.dwUrlPathLength);
    if (uc.dwExtraInfoLength)
        path.append(uc.lpszExtraInfo, uc.dwExtraInfoLength);
    const INTERNET_PORT port = uc.nPort;
    out.connect = WinHttpConnect(session, host.c_str(), port, 0);
    if (!out.connect) {
        error = L"cannot connect to update server (" + std::to_wstring(GetLastError()) + L")";
        return false;
    }
    DWORD flags = uc.nScheme == INTERNET_SCHEME_HTTPS ? WINHTTP_FLAG_SECURE : 0;
    out.request = WinHttpOpenRequest(out.connect, L"GET", path.c_str(), nullptr,
                                     WINHTTP_NO_REFERER,
                                     WINHTTP_DEFAULT_ACCEPT_TYPES, flags);
    if (!out.request) {
        error = L"cannot create update request (" + std::to_wstring(GetLastError()) + L")";
        return false;
    }
    DWORD policy = WINHTTP_OPTION_REDIRECT_POLICY_NEVER;
    WinHttpSetOption(out.request, WINHTTP_OPTION_REDIRECT_POLICY, &policy,
                     sizeof(policy));
    const std::wstring headers =
        L"Accept: application/vnd.github+json\r\n"
        L"Accept-Encoding: identity\r\n" +
        extra_headers;
    if (!WinHttpSendRequest(out.request, headers.c_str(), (DWORD)-1L,
                            WINHTTP_NO_REQUEST_DATA, 0, 0, 0)) {
        error = L"cannot send update request (" + std::to_wstring(GetLastError()) + L")";
        return false;
    }
    if (!WinHttpReceiveResponse(out.request, nullptr)) {
        error = L"cannot receive update response (" + std::to_wstring(GetLastError()) + L")";
        return false;
    }
    if (!QueryStatus(out.request, out.status)) {
        error = L"cannot read update response status";
        return false;
    }
    return true;
}

// Follows GitHub's asset redirects manually so the Range header and the host
// allowlist remain under our control. Location is absolute in GitHub releases.
bool FollowRedirect(const std::wstring& current, const std::wstring& location,
                    std::wstring& next) {
    if (location.empty()) return false;
    if (StartsWith(location, L"https://")) {
        next = location;
        return true;
    }
    // Relative redirects are uncommon for GitHub assets; resolve the simple
    // absolute-path form against the current host.
    URL_COMPONENTS uc = {};
    uc.dwStructSize = sizeof(uc);
    uc.dwHostNameLength = (DWORD)-1;
    uc.dwUrlPathLength = (DWORD)-1;
    uc.dwExtraInfoLength = (DWORD)-1;
    if (!WinHttpCrackUrl(current.c_str(), 0, 0, &uc)) return false;
    const std::wstring host(uc.lpszHostName, uc.dwHostNameLength);
    if (!location.empty() && location[0] == L'/')
        next = L"https://" + host + location;
    return !next.empty();
}

bool HttpGetBody(const std::wstring& url, std::string& body,
                 std::wstring& error, const std::atomic<bool>* cancel) {
    HttpSession session;
    if (!session.session) {
        error = L"cannot initialize WinHTTP";
        return false;
    }
    std::wstring current = url;
    for (int redirects = 0; redirects < 6; ++redirects) {
        if (cancel && cancel->load()) {
            error = L"cancelled";
            return false;
        }
        HttpRequest req;
        if (!OpenRequest(session.session, current, L"", req, error)) return false;
        if (req.status == 301 || req.status == 302 || req.status == 303 ||
            req.status == 307 || req.status == 308) {
            std::wstring next;
            if (!FollowRedirect(current, QueryHeader(req.request,
                                                      WINHTTP_QUERY_LOCATION),
                                next)) {
                error = L"update server returned an unrecognized redirect";
                return false;
            }
            current.swap(next);
            continue;
        }
        if (req.status != 200) {
            error = L"update server returned HTTP " + std::to_wstring(req.status);
            return false;
        }
        body.clear();
        char buf[8192];
        for (;;) {
            if (cancel && cancel->load()) {
                error = L"cancelled";
                return false;
            }
            DWORD got = 0;
            if (!WinHttpReadData(req.request, buf, sizeof(buf), &got)) {
                error = L"cannot read update response (" + std::to_wstring(GetLastError()) +
                        L")";
                return false;
            }
            if (!got) break;
            if (body.size() + got > 2 * 1024 * 1024) {
                error = L"update manifest is too large";
                return false;
            }
            body.append(buf, got);
        }
        return true;
    }
    error = L"too many update redirects";
    return false;
}

bool Sha256File(const std::wstring& path, std::string& hex,
                std::wstring& error) {
    HANDLE h = CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr,
                           OPEN_EXISTING, 0, nullptr);
    if (h == INVALID_HANDLE_VALUE) {
        error = L"cannot open update file (" + std::to_wstring(GetLastError()) + L")";
        return false;
    }
    BCRYPT_ALG_HANDLE alg = nullptr;
    BCRYPT_HASH_HANDLE hash = nullptr;
    bool ok = BCryptOpenAlgorithmProvider(&alg, BCRYPT_SHA256_ALGORITHM, nullptr,
                                          0) == 0;
    if (ok) ok = BCryptCreateHash(alg, &hash, nullptr, 0, nullptr, 0, 0) == 0;
    std::vector<unsigned char> buf(65536);
    DWORD got = 0;
    while (ok) {
        if (!ReadFile(h, buf.data(), (DWORD)buf.size(), &got, nullptr)) {
            error = L"cannot read update file (" + std::to_wstring(GetLastError()) + L")";
            ok = false;
            break;
        }
        if (!got) break;
        ok = BCryptHashData(hash, buf.data(), got, 0) == 0;
    }
    unsigned char digest[32] = {};
    if (ok) ok = BCryptFinishHash(hash, digest, sizeof(digest), 0) == 0;
    if (hash) BCryptDestroyHash(hash);
    if (alg) BCryptCloseAlgorithmProvider(alg, 0);
    CloseHandle(h);
    hex.clear();
    if (!ok) {
        if (error.empty()) error = L"cannot hash update file";
        return false;
    }
    for (unsigned char b : digest) {
        static const char* k = "0123456789abcdef";
        hex.push_back(k[b >> 4]);
        hex.push_back(k[b & 15]);
    }
    return true;
}

bool ReadFileSize(HANDLE h, unsigned long long& size) {
    LARGE_INTEGER li = {};
    if (!GetFileSizeEx(h, &li) || li.QuadPart < 0) return false;
    size = (unsigned long long)li.QuadPart;
    return true;
}

bool WriteTextUtf16(const std::wstring& path, const std::wstring& text,
                    std::wstring& error) {
    HANDLE h = CreateFileW(path.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS,
                           FILE_ATTRIBUTE_NORMAL, nullptr);
    if (h == INVALID_HANDLE_VALUE) {
        error = L"cannot write update state file (" + std::to_wstring(GetLastError()) + L")";
        return false;
    }
    const unsigned short bom = 0xFEFF;
    DWORD wr = 0;
    bool ok = WriteFile(h, &bom, sizeof(bom), &wr, nullptr) && wr == sizeof(bom);
    if (ok && !text.empty()) {
        const DWORD bytes = (DWORD)(text.size() * sizeof(wchar_t));
        ok = WriteFile(h, text.data(), bytes, &wr, nullptr) && wr == bytes;
    }
    if (ok) ok = FlushFileBuffers(h) != FALSE;
    CloseHandle(h);
    if (!ok) error = L"cannot write update state file";
    return ok;
}

}  // namespace

std::wstring UpdateRepo() { return SEEDRECOVER_UPDATE_REPO; }

std::wstring UpdateDir() {
    wchar_t buf[MAX_PATH] = {};
    std::wstring root;
    if (GetEnvironmentVariableW(L"LOCALAPPDATA", buf, MAX_PATH) > 0 && buf[0])
        root = buf;
    else {
        if (GetTempPathW(MAX_PATH, buf) > 0) root = buf;
    }
    if (root.empty()) root = L".";
    std::wstring dir = root;
    if (!dir.empty() && dir.back() != L'\\' && dir.back() != L'/') dir += L'\\';
    dir += L"SeedRecover\\update";
    MakeDirTree(dir);
    return dir;
}

std::wstring LatestJsonUrl() {
    return L"https://github.com/" + UpdateRepo() +
           L"/releases/latest/download/latest.json";
}

bool ParseVersion(const std::wstring& text, int out[4]) {
    std::wstring s = text;
    while (!s.empty() && (s[0] == L'v' || s[0] == L'V')) s.erase(s.begin());
    if (s.empty()) return false;
    int part = 0;
    size_t start = 0;
    while (part < 4) {
        const size_t dot = s.find(L'.', start);
        const std::wstring piece =
            dot == std::wstring::npos ? s.substr(start) : s.substr(start, dot - start);
        if (piece.empty() || piece.size() > 9) return false;
        for (wchar_t c : piece)
            if (c < L'0' || c > L'9') return false;
        out[part++] = (int)wcstoul(piece.c_str(), nullptr, 10);
        if (dot == std::wstring::npos) break;
        start = dot + 1;
    }
    while (part < 4) out[part++] = 0;
    return true;
}

int CompareVersion(const std::wstring& a, const std::wstring& b) {
    int va[4] = {}, vb[4] = {};
    if (!ParseVersion(a, va) || !ParseVersion(b, vb)) return 0;
    for (int i = 0; i < 4; ++i) {
        if (va[i] < vb[i]) return -1;
        if (va[i] > vb[i]) return 1;
    }
    return 0;
}

namespace {

struct Json {
    enum Type { Null, Bool, Number, String, Array, Object } type = Null;
    bool boolean = false;
    double number = 0;
    std::string string;
    std::vector<Json> array;
    std::map<std::string, Json> object;

    const Json* get(const char* key) const {
        if (type != Object) return nullptr;
        auto it = object.find(key);
        return it == object.end() ? nullptr : &it->second;
    }
};

void AppendUtf8(std::string& out, unsigned cp) {
    if (cp <= 0x7F) out.push_back((char)cp);
    else if (cp <= 0x7FF) {
        out.push_back((char)(0xC0 | (cp >> 6)));
        out.push_back((char)(0x80 | (cp & 0x3F)));
    } else if (cp <= 0xFFFF) {
        out.push_back((char)(0xE0 | (cp >> 12)));
        out.push_back((char)(0x80 | ((cp >> 6) & 0x3F)));
        out.push_back((char)(0x80 | (cp & 0x3F)));
    } else {
        out.push_back((char)(0xF0 | (cp >> 18)));
        out.push_back((char)(0x80 | ((cp >> 12) & 0x3F)));
        out.push_back((char)(0x80 | ((cp >> 6) & 0x3F)));
        out.push_back((char)(0x80 | (cp & 0x3F)));
    }
}

struct JsonParser {
    const std::string& s;
    size_t i = 0;
    bool ok = true;

    explicit JsonParser(const std::string& text) : s(text) {}
    void ws() {
        while (i < s.size() &&
               (s[i] == ' ' || s[i] == '\t' || s[i] == '\r' || s[i] == '\n'))
            ++i;
    }
    bool eat(char c) {
        ws();
        if (i >= s.size() || s[i] != c) return ok = false;
        ++i;
        return true;
    }
    bool hex4(unsigned& v) {
        v = 0;
        for (int n = 0; n < 4; ++n) {
            if (i >= s.size()) return false;
            const char c = s[i++];
            v <<= 4;
            if (c >= '0' && c <= '9') v |= (unsigned)(c - '0');
            else if (c >= 'a' && c <= 'f') v |= (unsigned)(c - 'a' + 10);
            else if (c >= 'A' && c <= 'F') v |= (unsigned)(c - 'A' + 10);
            else return false;
        }
        return true;
    }
    bool string(std::string& out) {
        out.clear();
        if (!eat('"')) return false;
        while (i < s.size()) {
            const unsigned char c = (unsigned char)s[i++];
            if (c == '"') return true;
            if (c == '\\') {
                if (i >= s.size()) return ok = false;
                const char e = s[i++];
                switch (e) {
                    case '"': out.push_back('"'); break;
                    case '\\': out.push_back('\\'); break;
                    case '/': out.push_back('/'); break;
                    case 'b': out.push_back('\b'); break;
                    case 'f': out.push_back('\f'); break;
                    case 'n': out.push_back('\n'); break;
                    case 'r': out.push_back('\r'); break;
                    case 't': out.push_back('\t'); break;
                    case 'u': {
                        unsigned cp = 0;
                        if (!hex4(cp)) return ok = false;
                        if (cp >= 0xD800 && cp <= 0xDBFF && i + 6 <= s.size() &&
                            s[i] == '\\' && s[i + 1] == 'u') {
                            i += 2;
                            unsigned lo = 0;
                            if (!hex4(lo)) return ok = false;
                            cp = 0x10000 + ((cp - 0xD800) << 10) +
                                 (lo - 0xDC00);
                        }
                        AppendUtf8(out, cp);
                        break;
                    }
                    default: return ok = false;
                }
            } else {
                out.push_back((char)c);
            }
        }
        return ok = false;
    }
    bool value(Json& v) {
        ws();
        if (i >= s.size()) return ok = false;
        if (s[i] == '{') {
            v.type = Json::Object;
            ++i;
            ws();
            if (i < s.size() && s[i] == '}') { ++i; return true; }
            for (;;) {
                std::string key;
                if (!string(key) || !eat(':')) return false;
                Json child;
                if (!value(child)) return false;
                v.object.emplace(std::move(key), std::move(child));
                ws();
                if (i < s.size() && s[i] == ',') { ++i; continue; }
                if (i < s.size() && s[i] == '}') { ++i; return true; }
                return ok = false;
            }
        }
        if (s[i] == '[') {
            v.type = Json::Array;
            ++i;
            ws();
            if (i < s.size() && s[i] == ']') { ++i; return true; }
            for (;;) {
                Json child;
                if (!value(child)) return false;
                v.array.push_back(std::move(child));
                ws();
                if (i < s.size() && s[i] == ',') { ++i; continue; }
                if (i < s.size() && s[i] == ']') { ++i; return true; }
                return ok = false;
            }
        }
        if (s[i] == '"') {
            v.type = Json::String;
            return string(v.string);
        }
        if (s.compare(i, 4, "true") == 0) {
            i += 4; v.type = Json::Bool; v.boolean = true; return true;
        }
        if (s.compare(i, 5, "false") == 0) {
            i += 5; v.type = Json::Bool; v.boolean = false; return true;
        }
        if (s.compare(i, 4, "null") == 0) {
            i += 4; v.type = Json::Null; return true;
        }
        char* end = nullptr;
        const char* begin = s.c_str() + i;
        const double n = std::strtod(begin, &end);
        if (end == begin) return ok = false;
        i += (size_t)(end - begin);
        v.type = Json::Number;
        v.number = n;
        return true;
    }
    bool parse(Json& root) {
        if (!value(root)) return false;
        ws();
        return i == s.size();
    }
};

std::wstring U8ToW(const std::string& s) {
    if (s.empty()) return std::wstring();
    const int n = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, s.data(),
                                      (int)s.size(), nullptr, 0);
    if (n <= 0) return std::wstring();
    std::wstring out((size_t)n, L'\0');
    MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, s.data(), (int)s.size(),
                        &out[0], n);
    return out;
}

bool ReadAsset(const Json& assets, const char* key, UpdateAsset& out,
               std::wstring& error) {
    const Json* a = assets.get(key);
    if (!a || a->type != Json::Object) {
        error = L"update manifest missing " + U8ToW(key);
        return false;
    }
    const Json* name = a->get("name");
    const Json* url = a->get("url");
    const Json* size = a->get("size");
    const Json* sha = a->get("sha256");
    if (!name || name->type != Json::String || !url || url->type != Json::String ||
        !size || size->type != Json::Number || size->number < 0 ||
        !sha || sha->type != Json::String) {
        error = L"update manifest asset fields are incomplete";
        return false;
    }
    out.name = U8ToW(name->string);
    out.url = U8ToW(url->string);
    out.size = (unsigned long long)size->number;
    out.sha256 = sha->string;
    if (out.name.empty() || out.name.find(L'\\') != std::wstring::npos ||
        out.name.find(L'/') != std::wstring::npos || out.size == 0 ||
        !IsHex64(out.sha256) || !AllowedUrl(out.url)) {
        error = L"update manifest asset is invalid";
        return false;
    }
    return true;
}

}  // namespace

bool ParseLatestJson(const std::string& utf8, UpdateInfo& out,
                     std::wstring& error) {
    out = UpdateInfo();
    std::string text = utf8;
    if (text.size() >= 3 && (unsigned char)text[0] == 0xEF &&
        (unsigned char)text[1] == 0xBB && (unsigned char)text[2] == 0xBF)
        text.erase(0, 3);
    Json root;
    JsonParser parser(text);
    if (!parser.parse(root) || root.type != Json::Object) {
        error = L"update manifest is not valid JSON";
        return false;
    }
    const Json* schema = root.get("schema");
    const Json* version = root.get("version");
    const Json* assets = root.get("assets");
    if (!schema || schema->type != Json::Number || (int)schema->number != 1 ||
        !version || version->type != Json::String || !assets ||
        assets->type != Json::Object) {
        error = L"update manifest version/structure unsupported";
        return false;
    }
    out.version = U8ToW(version->string);
    int v[4] = {};
    if (!ParseVersion(out.version, v)) {
        error = L"update manifest version is invalid";
        return false;
    }
    const Json* notes = root.get("notes_url");
    if (notes && notes->type == Json::String)
        out.notes_url = U8ToW(notes->string);
    if (!ReadAsset(*assets, "portable_gui", out.gui, error) ||
        !ReadAsset(*assets, "portable_cli", out.cli, error))
        return false;
    out.available = false;
    return true;
}

bool CheckForUpdates(UpdateInfo& out, std::wstring& error,
                     const std::atomic<bool>* cancel) {
    out = UpdateInfo();
    std::string body;
    if (!HttpGetBody(LatestJsonUrl(), body, error, cancel)) return false;
    if (!ParseLatestJson(body, out, error)) return false;
    int current[4] = {}, latest[4] = {};
    if (!ParseVersion(SEEDRECOVER_VERSION_W, current) ||
        !ParseVersion(out.version, latest)) {
        error = L"current or update version is invalid";
        return false;
    }
    int cmp = 0;
    for (int i = 0; i < 4; ++i) {
        if (current[i] < latest[i]) { cmp = -1; break; }
        if (current[i] > latest[i]) { cmp = 1; break; }
    }
    out.available = cmp < 0;
    return true;
}

bool VerifyFileSha256(const std::wstring& path, const std::string& expected,
                      std::wstring& error) {
    if (!IsHex64(expected)) {
        error = L"expected SHA-256 is invalid";
        return false;
    }
    std::string actual;
    if (!Sha256File(path, actual, error)) return false;
    if (_stricmp(actual.c_str(), expected.c_str()) != 0) {
        error = L"SHA-256 mismatch";
        return false;
    }
    return true;
}

namespace {

bool HttpDownloadToFile(const UpdateAsset& asset,
                        const std::wstring& part_path,
                        const UpdateProgressFn& progress,
                        const std::atomic<bool>* cancel,
                        std::wstring& error) {
    HttpSession session;
    if (!session.session) {
        error = L"cannot initialize WinHTTP";
        return false;
    }
    HANDLE file = CreateFileW(part_path.c_str(), GENERIC_READ | GENERIC_WRITE, 0,
                              nullptr, OPEN_ALWAYS,
                              FILE_ATTRIBUTE_HIDDEN | FILE_ATTRIBUTE_TEMPORARY,
                              nullptr);
    if (file == INVALID_HANDLE_VALUE) {
        error = L"cannot create download file (" + std::to_wstring(GetLastError()) + L")";
        return false;
    }
    unsigned long long offset = 0;
    if (!ReadFileSize(file, offset)) {
        CloseHandle(file);
        error = L"cannot read downloaded size";
        return false;
    }
    if (asset.size && offset > asset.size) {
        LARGE_INTEGER zero = {};
        SetFilePointerEx(file, zero, nullptr, FILE_BEGIN);
        SetEndOfFile(file);
        offset = 0;
    }
    if (asset.size && offset == asset.size) {
        CloseHandle(file);
        return true;  // caller verifies the hash
    }

    std::wstring current = asset.url;
    for (int redirects = 0; redirects < 6; ++redirects) {
        if (cancel && cancel->load()) {
            CloseHandle(file);
            error = L"cancelled";
            return false;
        }
        std::wstring range;
        if (offset > 0)
            range = L"Range: bytes=" + std::to_wstring(offset) + L"-\r\n";
        HttpRequest req;
        if (!OpenRequest(session.session, current, range, req, error)) {
            CloseHandle(file);
            return false;
        }
        if (req.status == 301 || req.status == 302 || req.status == 303 ||
            req.status == 307 || req.status == 308) {
            std::wstring next;
            if (!FollowRedirect(current, QueryHeader(req.request,
                                                      WINHTTP_QUERY_LOCATION),
                                next)) {
                CloseHandle(file);
                error = L"download redirect unrecognized";
                return false;
            }
            current.swap(next);
            continue;
        }
        if (req.status == 416) {
            CloseHandle(file);
            return true;  // caller verifies; usually the part is complete
        }
        if (req.status != 200 && req.status != 206) {
            CloseHandle(file);
            error = L"download server returned HTTP " + std::to_wstring(req.status);
            return false;
        }
        if (req.status == 200 && offset > 0) {
            LARGE_INTEGER zero = {};
            SetFilePointerEx(file, zero, nullptr, FILE_BEGIN);
            SetEndOfFile(file);
            offset = 0;
        }
        if (req.status == 206) {
            DWORD len = 0;
            WinHttpQueryHeaders(req.request, WINHTTP_QUERY_CUSTOM,
                                L"Content-Range", nullptr, &len,
                                WINHTTP_NO_HEADER_INDEX);
            std::wstring cr(len / sizeof(wchar_t) + 1, L'\0');
            if (len &&
                WinHttpQueryHeaders(req.request, WINHTTP_QUERY_CUSTOM,
                                    L"Content-Range", &cr[0], &len,
                                    WINHTTP_NO_HEADER_INDEX)) {
                cr.resize(len / sizeof(wchar_t));
                while (!cr.empty() && cr.back() == L'\0') cr.pop_back();
                unsigned long long start = 0, total = 0;
                if (swscanf(cr.c_str(), L"bytes %llu-%*llu/%llu", &start,
                            &total) == 2) {
                    if (start != offset || (asset.size && total != asset.size)) {
                        CloseHandle(file);
                        error = L"server returned an inconsistent range";
                        return false;
                    }
                }
            }
        }
        LARGE_INTEGER pos = {};
        pos.QuadPart = (LONGLONG)offset;
        SetFilePointerEx(file, pos, nullptr, FILE_BEGIN);
        unsigned long long total = asset.size;
        if (!total) {
            const std::wstring cl = QueryHeader(req.request, WINHTTP_QUERY_CONTENT_LENGTH);
            if (!cl.empty()) total = _wcstoui64(cl.c_str(), nullptr, 10);
        }
        char buf[65536];
        unsigned long long lastPost = 0;
        for (;;) {
            if (cancel && cancel->load()) {
                CloseHandle(file);
                error = L"cancelled";
                return false;
            }
            DWORD got = 0;
            if (!WinHttpReadData(req.request, buf, sizeof(buf), &got)) {
                CloseHandle(file);
                error = L"download read failed (" + std::to_wstring(GetLastError()) + L")";
                return false;
            }
            if (!got) break;
            DWORD written = 0;
            if (!WriteFile(file, buf, got, &written, nullptr) || written != got) {
                CloseHandle(file);
                error = L"cannot write download file (" + std::to_wstring(GetLastError()) + L")";
                return false;
            }
            offset += got;
            const unsigned long long now = GetTickCount64();
            if (progress && (now - lastPost > 200 || (total && offset == total))) {
                lastPost = now;
                if (progress(offset, total, L"downloading"))
                    {
                        CloseHandle(file);
                        error = L"cancelled";
                        return false;
                    }
            }
        }
        FlushFileBuffers(file);
        CloseHandle(file);
        if (asset.size && offset != asset.size) {
            error = L"download incomplete";
            return false;
        }
        return true;
    }
    CloseHandle(file);
    error = L"too many download redirects";
    return false;
}

}  // namespace

bool DownloadUpdate(const UpdateAsset& asset, const std::wstring& version,
                    const std::wstring& final_path,
                    const UpdateProgressFn& progress,
                    const std::atomic<bool>* cancel,
                    std::wstring& error) {
    (void)version;
    if (!AllowedUrl(asset.url)) {
        error = L"update URL is not an allowed GitHub host";
        return false;
    }
    if (GetFileAttributesW(final_path.c_str()) != INVALID_FILE_ATTRIBUTES) {
        if (VerifyFileSha256(final_path, asset.sha256, error)) return true;
        SetFileAttributesW(final_path.c_str(), FILE_ATTRIBUTE_NORMAL);
        DeleteFileW(final_path.c_str());
    }
    const std::wstring part = final_path + L".part";
    if (!HttpDownloadToFile(asset, part, progress, cancel, error)) return false;
    if (!VerifyFileSha256(part, asset.sha256, error)) {
        SetFileAttributesW(part.c_str(), FILE_ATTRIBUTE_NORMAL);
        DeleteFileW(part.c_str());
        return false;
    }
    SetFileAttributesW(part.c_str(), FILE_ATTRIBUTE_NORMAL);
    if (!MoveFileExW(part.c_str(), final_path.c_str(),
                     MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)) {
        error = L"cannot save completed update file (" +
                std::to_wstring(GetLastError()) + L")";
        return false;
    }
    return true;
}

bool IsUpdateCheckDue() {
    const std::wstring path = UpdateDir() + L"\\last-check.txt";
    HANDLE h = CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr,
                           OPEN_EXISTING, 0, nullptr);
    if (h == INVALID_HANDLE_VALUE) return true;
    char buf[64] = {};
    DWORD got = 0;
    const bool ok = ReadFile(h, buf, sizeof(buf) - 1, &got, nullptr) != FALSE;
    CloseHandle(h);
    if (!ok || !got) return true;
    const unsigned long long last = _strtoui64(buf, nullptr, 10);
    FILETIME ft = {};
    GetSystemTimeAsFileTime(&ft);
    const unsigned long long now =
        ((unsigned long long)ft.dwHighDateTime << 32) | ft.dwLowDateTime;
    return now < last || now - last >= kDay100ns;
}

void MarkUpdateChecked() {
    FILETIME ft = {};
    GetSystemTimeAsFileTime(&ft);
    const unsigned long long now =
        ((unsigned long long)ft.dwHighDateTime << 32) | ft.dwLowDateTime;
    const std::wstring dir = UpdateDir();
    const std::wstring tmp = dir + L"\\last-check.tmp";
    const std::wstring dst = dir + L"\\last-check.txt";
    HANDLE h = CreateFileW(tmp.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS,
                           FILE_ATTRIBUTE_NORMAL, nullptr);
    if (h == INVALID_HANDLE_VALUE) return;
    const std::string text = std::to_string(now);
    DWORD wr = 0;
    WriteFile(h, text.data(), (DWORD)text.size(), &wr, nullptr);
    CloseHandle(h);
    MoveFileExW(tmp.c_str(), dst.c_str(), MOVEFILE_REPLACE_EXISTING);
}

bool ScheduleUpdateApply(const std::wstring& target,
                         const std::wstring& new_file,
                         const std::wstring& version,
                         const std::string& sha256,
                         const std::wstring& old_version,
                         std::wstring& error) {
    if (target.empty() || new_file.empty() ||
        GetFileAttributesW(target.c_str()) == INVALID_FILE_ATTRIBUTES ||
        GetFileAttributesW(new_file.c_str()) == INVALID_FILE_ATTRIBUTES) {
        error = L"update target or new file is missing";
        return false;
    }
    if (!VerifyFileSha256(new_file, sha256, error)) return false;
    const std::wstring dir = UpdateDir();
    const std::wstring helper_src = AppDir() + L"\\SeedRecoverUpdater.exe";
    const std::wstring helper_dst = dir + L"\\SeedRecoverUpdater.exe";
    if (GetFileAttributesW(helper_src.c_str()) == INVALID_FILE_ATTRIBUTES) {
        error = L"missing update component SeedRecoverUpdater.exe";
        return false;
    }
    if (_wcsicmp(helper_src.c_str(), helper_dst.c_str()) != 0 &&
        !CopyFileW(helper_src.c_str(), helper_dst.c_str(), FALSE)) {
        error = L"cannot copy update component (" + std::to_wstring(GetLastError()) + L")";
        return false;
    }
    const std::wstring pending = dir + L"\\pending.txt";
    std::wstring state;
    state += L"version\t" + version + L"\r\n";
    state += L"old_version\t" + old_version + L"\r\n";
    state += L"target\t" + target + L"\r\n";
    state += L"new_file\t" + new_file + L"\r\n";
    state += L"sha256\t" + std::wstring(sha256.begin(), sha256.end()) + L"\r\n";
    if (!WriteTextUtf16(pending, state, error)) return false;

    HKEY key = nullptr;
    if (RegCreateKeyExW(HKEY_CURRENT_USER,
                        L"Software\\Microsoft\\Windows\\CurrentVersion\\RunOnce",
                        0, nullptr, 0, KEY_SET_VALUE, nullptr, &key, nullptr) !=
        ERROR_SUCCESS) {
        error = L"cannot register post-restart update task";
        return false;
    }
    const std::wstring cmd = L"\"" + helper_dst + L"\" --apply \"" + pending +
                             L"\"";
    const LSTATUS st = RegSetValueExW(
        key, L"SeedRecoverUpdate", 0, REG_SZ, (const BYTE*)cmd.c_str(),
        (DWORD)((cmd.size() + 1) * sizeof(wchar_t)));
    RegCloseKey(key);
    if (st != ERROR_SUCCESS) {
        error = L"cannot write post-restart update task (" + std::to_wstring(st) + L")";
        return false;
    }
    LogInfo("update scheduled");
    return true;
}

}  // namespace seedrecover
