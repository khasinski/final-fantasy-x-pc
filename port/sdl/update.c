/* Asynchronous GitHub release update checker. */
#include "update.h"
#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#define RELEASE_API_URL "https://api.github.com/repos/khasinski/final-fantasy-x-pc/releases/latest"
#define RELEASE_TAG_URL_PREFIX "https://github.com/khasinski/final-fantasy-x-pc/releases/tag/"
#define RELEASE_USER_AGENT "ffx-pc"

typedef struct ParsedVersion {
    int valid;
    int nums[4];
    int numCount;
    int hasPre;
    char pre[48];
} ParsedVersion;

static int isGitDescribeTail(const char *s)
{
    /* Matches "-<digits>-g<hex>" (with optional "-dirty") appended by git describe */
    const char *p = s;

    if (*p != '-') {
        return 0;
    }
    p++;
    if (!isdigit((unsigned char)*p)) {
        return 0;
    }
    while (isdigit((unsigned char)*p)) {
        p++;
    }
    if (p[0] != '-' || p[1] != 'g') {
        return 0;
    }
    p += 2;
    if (!isxdigit((unsigned char)*p)) {
        return 0;
    }
    while (isxdigit((unsigned char)*p)) {
        p++;
    }
    if (*p == '\0' || strcmp(p, "-dirty") == 0) {
        return 1;
    }
    return 0;
}

static void parseVersion(const char *ver, ParsedVersion *out)
{
    const char *p = ver;
    int idx = 0;

    memset(out, 0, sizeof(*out));
    if (!p || !*p) {
        return;
    }
    if (*p == 'v' || *p == 'V') {
        p++;
    }
    if (!isdigit((unsigned char)*p)) {
        return;
    }
    while (idx < 4 && isdigit((unsigned char)*p)) {
        long v = 0;
        while (isdigit((unsigned char)*p)) {
            if (v < 100000000L) {
                v = v * 10 + (*p - '0');
            }
            p++;
        }
        out->nums[idx++] = (int)v;
        if (*p == '.') {
            p++;
            if (!isdigit((unsigned char)*p)) {
                return;
            }
        } else {
            break;
        }
    }
    if (*p != '\0' && *p != '-') {
        return;
    }
    out->numCount = idx;
    out->valid = 1;
    if (*p == '-') {
        if (isGitDescribeTail(p) || strcmp(p, "-dirty") == 0) {
            return;
        }
        p++;
        /* Copy pre-release identifier, stripping any trailing git-describe "-N-gXXXX[-dirty]" */
        {
            size_t n = 0;
            while (*p && n + 1 < sizeof(out->pre)) {
                if (isGitDescribeTail(p) || strcmp(p, "-dirty") == 0) {
                    break;
                }
                out->pre[n++] = (char)tolower((unsigned char)*p++);
            }
            out->pre[n] = '\0';
            if (n > 0) {
                out->hasPre = 1;
            }
        }
    }
}

int updateVersionHasNumber(const char *ver)
{
    ParsedVersion pv;

    parseVersion(ver, &pv);
    return pv.valid;
}

int updateVersionIsRelease(const char *ver)
{
    const char *p;

    if (!updateVersionHasNumber(ver)) {
        return 0;
    }
    for (p = ver; *p; p++) {
        if (isGitDescribeTail(p) || strcmp(p, "-dirty") == 0) {
            return 0;
        }
    }
    return 1;
}

int updateTagValid(const char *tag)
{
    size_t len, i;

    if (!tag || !*tag) {
        return 0;
    }
    len = strlen(tag);
    if (len >= UPDATE_TAG_MAX) {
        return 0;
    }
    if (tag[0] == '.' || tag[0] == '-') {
        return 0;
    }
    for (i = 0; i < len; i++) {
        unsigned char c = (unsigned char)tag[i];
        int ok = isalnum(c) || c == '.' || c == '-';
        if (!ok) {
            return 0;
        }
        if (c == '.' && i + 1 < len && tag[i + 1] == '.') {
            return 0;
        }
    }
    return updateVersionHasNumber(tag);
}

static int comparePre(const char *a, const char *b)
{
    while (*a && *b) {
        if (isdigit((unsigned char)*a) && isdigit((unsigned char)*b)) {
            long va = 0, vb = 0;
            while (isdigit((unsigned char)*a)) {
                if (va < 100000000L) va = va * 10 + (*a - '0');
                a++;
            }
            while (isdigit((unsigned char)*b)) {
                if (vb < 100000000L) vb = vb * 10 + (*b - '0');
                b++;
            }
            if (va != vb) {
                return va < vb ? -1 : 1;
            }
        } else {
            if (*a != *b) {
                return (unsigned char)*a < (unsigned char)*b ? -1 : 1;
            }
            a++;
            b++;
        }
    }
    if (*a == *b) {
        return 0;
    }
    return *a ? 1 : -1;
}

int updateVersionCompare(const char *a, const char *b)
{
    ParsedVersion pa, pb;
    int i;

    parseVersion(a, &pa);
    parseVersion(b, &pb);
    if (!pa.valid || !pb.valid) {
        return 0;
    }
    for (i = 0; i < 4; i++) {
        if (pa.nums[i] != pb.nums[i]) {
            return pa.nums[i] < pb.nums[i] ? -1 : 1;
        }
    }
    /* Release without pre-release suffix is newer than pre-release of same number (0.3.2 > 0.3.2-alpha) */
    if (pa.hasPre != pb.hasPre) {
        return pa.hasPre ? -1 : 1;
    }
    if (!pa.hasPre) {
        return 0;
    }
    return comparePre(pa.pre, pb.pre);
}

static size_t skipWs(const char *s, size_t len, size_t i)
{
    while (i < len && (s[i] == ' ' || s[i] == '\t' || s[i] == '\r' || s[i] == '\n')) {
        i++;
    }
    return i;
}

/* Read a JSON string literal starting at s[i] == '"'. Returns next index after closing '"', or 0 on error. */
static size_t readJsonString(const char *s, size_t len, size_t i, char *out, size_t outCap)
{
    size_t n = 0;

    if (i >= len || s[i] != '"') {
        return 0;
    }
    i++;
    while (i < len) {
        unsigned char c = (unsigned char)s[i++];
        if (c == '"') {
            if (out && outCap > 0) {
                out[n] = '\0';
            }
            return i;
        }
        if (c < 0x20) {
            return 0;
        }
        if (c == '\\') {
            if (i >= len) {
                return 0;
            }
            c = (unsigned char)s[i++];
            if (c == 'u') {
                /* Skip 4 hex digits; not valid in release tags anyway */
                if (i + 4 > len) {
                    return 0;
                }
                i += 4;
                c = '?';
            } else if (c != '"' && c != '\\' && c != '/' && c != 'b' && c != 'f' && c != 'n' && c != 'r' && c != 't') {
                return 0;
            }
        }
        if (out && n + 1 < outCap) {
            out[n++] = (char)c;
        }
    }
    return 0;
}

int updateParseReleaseJson(const char *body, size_t len, char *tagOut, size_t tagOutSize)
{
    size_t i = 0;
    int depth = 0;

    if (!body || len == 0 || len > UPDATE_MAX_BODY || !tagOut || tagOutSize < UPDATE_TAG_MAX) {
        return -1;
    }
    i = skipWs(body, len, 0);
    if (i >= len || body[i] != '{') {
        return -1;
    }
    while (i < len) {
        char c = body[i];
        if (c == '{' || c == '[') {
            depth++;
            i++;
        } else if (c == '}' || c == ']') {
            depth--;
            i++;
            if (depth <= 0) {
                break;
            }
        } else if (c == '"') {
            char key[32];
            size_t next = readJsonString(body, len, i, key, sizeof(key));
            if (next == 0) {
                return -1;
            }
            i = skipWs(body, len, next);
            if (depth == 1 && i < len && body[i] == ':') {
                i = skipWs(body, len, i + 1);
                if (strcmp(key, "tag_name") == 0 && i < len && body[i] == '"') {
                    char tag[UPDATE_TAG_MAX];
                    size_t endStr = readJsonString(body, len, i, tag, sizeof(tag));
                    if (endStr == 0 || !updateTagValid(tag)) {
                        return -1;
                    }
                    snprintf(tagOut, tagOutSize, "%s", tag);
                    return 0;
                }
            }
        } else {
            i++;
        }
    }
    return -1;
}

int updateBuildReleaseUrl(const char *tag, char *urlOut, size_t urlOutSize)
{
    int n;

    if (!updateTagValid(tag) || !urlOut || urlOutSize == 0) {
        return -1;
    }
    n = snprintf(urlOut, urlOutSize, "%s%s", RELEASE_TAG_URL_PREFIX, tag);
    if (n < 0 || (size_t)n >= urlOutSize) {
        urlOut[0] = '\0';
        return -1;
    }
    return 0;
}

int updateShouldCheck(int64_t now, int64_t lastCheck)
{
    if (now <= 0) {
        return 1;
    }
    /* Treat missing or future timestamps as never checked. */
    if (lastCheck <= 0 || lastCheck > now) {
        return 1;
    }
    return (now - lastCheck) >= UPDATE_CHECK_INTERVAL_SEC;
}

int64_t updateNextCheckTimestamp(int64_t now, int succeeded)
{
    int64_t backoff;

    if (now <= 0) {
        return 0;
    }
    if (succeeded) {
        return now;
    }
    /* Retry failed checks after UPDATE_RETRY_INTERVAL_SEC instead of waiting a full day. */
    backoff = UPDATE_CHECK_INTERVAL_SEC - UPDATE_RETRY_INTERVAL_SEC;
    return now > backoff ? (now - backoff) : 0;
}

int updateApplyCachedTag(const char *localVersion, char *cachedTag, size_t cachedTagCap)
{
    if (!cachedTag || cachedTagCap == 0) {
        return 0;
    }
    cachedTag[cachedTagCap - 1] = '\0';
    if (!cachedTag[0]) {
        return 0;
    }
    if (localVersion && updateVersionHasNumber(localVersion) &&
        updateTagValid(cachedTag) && updateVersionCompare(cachedTag, localVersion) > 0) {
        return 1;
    }
    cachedTag[0] = '\0';
    return -1;
}

#ifndef FFX_UPDATE_NO_NET

#include <SDL3/SDL.h>

#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <winhttp.h>

int updateHttpsGet(const char *url, const char *userAgent, char *buf, size_t cap, size_t *outLen)
{
    HINTERNET session = NULL, connect = NULL, request = NULL;
    URL_COMPONENTS uc;
    wchar_t wUrl[256], wHost[128], wPath[256], wUa[64];
    DWORD status = 0, statusSize = sizeof(status);
    size_t total = 0;
    int ok = -1;

    if (!url || !userAgent || !buf || cap == 0 || !outLen) {
        return -1;
    }
    *outLen = 0;
    if (MultiByteToWideChar(CP_UTF8, 0, url, -1, wUrl, 256) <= 0 ||
        MultiByteToWideChar(CP_UTF8, 0, userAgent, -1, wUa, 64) <= 0) {
        return -1;
    }
    memset(&uc, 0, sizeof(uc));
    uc.dwStructSize = sizeof(uc);
    uc.lpszHostName = wHost;
    uc.dwHostNameLength = 128;
    uc.lpszUrlPath = wPath;
    uc.dwUrlPathLength = 256;
    if (!WinHttpCrackUrl(wUrl, 0, 0, &uc) || uc.nScheme != INTERNET_SCHEME_HTTPS) {
        return -1;
    }
    session = WinHttpOpen(wUa, WINHTTP_ACCESS_TYPE_DEFAULT_PROXY, WINHTTP_NO_PROXY_NAME, WINHTTP_NO_PROXY_BYPASS, 0);
    if (!session) {
        goto done;
    }
    WinHttpSetTimeouts(session, 5000, 5000, 5000, 5000);
    connect = WinHttpConnect(session, wHost, uc.nPort ? uc.nPort : INTERNET_DEFAULT_HTTPS_PORT, 0);
    if (!connect) {
        goto done;
    }
    request = WinHttpOpenRequest(connect, L"GET", wPath, NULL, WINHTTP_NO_REFERER,
                                 WINHTTP_DEFAULT_ACCEPT_TYPES, WINHTTP_FLAG_SECURE);
    if (!request) {
        goto done;
    }
    if (!WinHttpSendRequest(request, WINHTTP_NO_ADDITIONAL_HEADERS, 0, WINHTTP_NO_REQUEST_DATA, 0, 0, 0) ||
        !WinHttpReceiveResponse(request, NULL)) {
        goto done;
    }
    if (!WinHttpQueryHeaders(request, WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER,
                             WINHTTP_HEADER_NAME_BY_INDEX, &status, &statusSize, WINHTTP_NO_HEADER_INDEX) ||
        status != 200) {
        goto done;
    }
    for (;;) {
        DWORD avail = 0, got = 0;
        if (!WinHttpQueryDataAvailable(request, &avail) || avail == 0) {
            break;
        }
        if (total + avail > cap) {
            goto done;
        }
        if (!WinHttpReadData(request, buf + total, avail, &got) || got == 0) {
            break;
        }
        total += got;
    }
    *outLen = total;
    ok = 0;
done:
    if (request) WinHttpCloseHandle(request);
    if (connect) WinHttpCloseHandle(connect);
    if (session) WinHttpCloseHandle(session);
    return ok;
}

#elif defined(__linux__)
#include <dlfcn.h>

/* Minimal libcurl ABI constants (stable across libcurl.so.4) */
enum {
    FFX_CURLOPT_WRITEDATA = 10001,
    FFX_CURLOPT_URL = 10002,
    FFX_CURLOPT_TIMEOUT = 13,
    FFX_CURLOPT_USERAGENT = 10018,
    FFX_CURLOPT_WRITEFUNCTION = 20011,
    FFX_CURLOPT_FOLLOWLOCATION = 52,
    FFX_CURLOPT_SSL_VERIFYPEER = 64,
    FFX_CURLOPT_CONNECTTIMEOUT = 78,
    FFX_CURLOPT_SSL_VERIFYHOST = 81,
    FFX_CURLOPT_NOSIGNAL = 99,
    FFX_CURLINFO_RESPONSE_CODE = 0x200002
};

typedef struct CurlBuf {
    char *data;
    size_t len;
    size_t cap;
    int overflow;
} CurlBuf;

static size_t curlWriteCb(char *ptr, size_t size, size_t nmemb, void *userdata)
{
    CurlBuf *b = (CurlBuf *)userdata;
    size_t bytes = size * nmemb;

    if (size != 0 && bytes / size != nmemb) {
        b->overflow = 1;
        return 0;
    }
    if (b->len + bytes > b->cap) {
        b->overflow = 1;
        return 0;
    }
    memcpy(b->data + b->len, ptr, bytes);
    b->len += bytes;
    return bytes;
}

int updateHttpsGet(const char *url, const char *userAgent, char *buf, size_t cap, size_t *outLen)
{
    static const char *const libs[] = { "libcurl.so.4", "libcurl-gnutls.so.4", "libcurl.so" };
    void *h = NULL;
    void *(*pInit)(void);
    int (*pSetopt)(void *, int, ...);
    int (*pPerform)(void *);
    int (*pGetinfo)(void *, int, ...);
    void (*pCleanup)(void *);
    void *curl = NULL;
    CurlBuf cb = { buf, 0, cap, 0 };
    long code = 0;
    int ok = -1;

    if (!url || !userAgent || !buf || cap == 0 || !outLen) {
        return -1;
    }
    *outLen = 0;
    for (size_t i = 0; i < sizeof(libs) / sizeof(libs[0]) && !h; i++) {
        h = dlopen(libs[i], RTLD_LAZY);
    }
    if (!h) {
        return -1;
    }
    *(void **)&pInit = dlsym(h, "curl_easy_init");
    *(void **)&pSetopt = dlsym(h, "curl_easy_setopt");
    *(void **)&pPerform = dlsym(h, "curl_easy_perform");
    *(void **)&pGetinfo = dlsym(h, "curl_easy_getinfo");
    *(void **)&pCleanup = dlsym(h, "curl_easy_cleanup");
    if (!pInit || !pSetopt || !pPerform || !pGetinfo || !pCleanup) {
        dlclose(h);
        return -1;
    }
    curl = pInit();
    if (!curl) {
        dlclose(h);
        return -1;
    }
    pSetopt(curl, FFX_CURLOPT_URL, url);
    pSetopt(curl, FFX_CURLOPT_USERAGENT, userAgent);
    pSetopt(curl, FFX_CURLOPT_TIMEOUT, 5L);
    pSetopt(curl, FFX_CURLOPT_CONNECTTIMEOUT, 5L);
    pSetopt(curl, FFX_CURLOPT_SSL_VERIFYPEER, 1L);
    pSetopt(curl, FFX_CURLOPT_SSL_VERIFYHOST, 2L);
    pSetopt(curl, FFX_CURLOPT_NOSIGNAL, 1L);
    pSetopt(curl, FFX_CURLOPT_FOLLOWLOCATION, 0L);
    pSetopt(curl, FFX_CURLOPT_WRITEFUNCTION, curlWriteCb);
    pSetopt(curl, FFX_CURLOPT_WRITEDATA, &cb);
    if (pPerform(curl) == 0 && !cb.overflow && pGetinfo(curl, FFX_CURLINFO_RESPONSE_CODE, &code) == 0 && code == 200) {
        *outLen = cb.len;
        ok = 0;
    }
    pCleanup(curl);
    dlclose(h);
    return ok;
}
#elif !defined(__APPLE__)
int updateHttpsGet(const char *url, const char *userAgent, char *buf, size_t cap, size_t *outLen)
{
    (void)url; (void)userAgent; (void)buf; (void)cap;
    if (outLen) *outLen = 0;
    return -1;
}
#endif

static SDL_AtomicInt s_Started;
static SDL_AtomicInt s_Ready;
static SDL_AtomicInt s_Completed;
static int s_ResultStatus; /* 1: newer tag found, 2: up to date, 3: request failed */
static int64_t s_ResultTimestamp;
static char s_ResultTag[UPDATE_TAG_MAX];
static char s_AvailableTag[UPDATE_TAG_MAX];
static char s_LocalVersion[UPDATE_TAG_MAX];

static int SDLCALL updateWorker(void *unused)
{
    char *body;
    size_t len = 0;
    char tag[UPDATE_TAG_MAX];
    int64_t now;

    (void)unused;
    body = (char *)malloc(UPDATE_MAX_BODY);
    if (!body) {
        now = (int64_t)time(NULL);
        s_ResultStatus = 3;
        s_ResultTag[0] = '\0';
        s_ResultTimestamp = updateNextCheckTimestamp(now, 0);
        SDL_SetAtomicInt(&s_Completed, 1);
        return 0;
    }
    if (updateHttpsGet(RELEASE_API_URL, RELEASE_USER_AGENT, body, UPDATE_MAX_BODY, &len) == 0 &&
        updateParseReleaseJson(body, len, tag, sizeof(tag)) == 0) {
        now = (int64_t)time(NULL);
        s_ResultTimestamp = updateNextCheckTimestamp(now, 1);
        if (updateVersionCompare(tag, s_LocalVersion) > 0) {
            SDL_strlcpy(s_ResultTag, tag, sizeof(s_ResultTag));
            s_ResultStatus = 1;
        } else {
            s_ResultTag[0] = '\0';
            s_ResultStatus = 2;
        }
    } else {
        now = (int64_t)time(NULL);
        s_ResultTag[0] = '\0';
        s_ResultTimestamp = updateNextCheckTimestamp(now, 0);
        s_ResultStatus = 3;
    }
    free(body);
    SDL_SetAtomicInt(&s_Completed, 1);
    return 0;
}

int updateStartCheck(const char *localVersion, int64_t lastCheck, const char *cachedTag)
{
    int64_t now;
    SDL_Thread *th;

    if (!localVersion || !updateVersionHasNumber(localVersion)) {
        return 0;
    }
    if (cachedTag && cachedTag[0] && updateTagValid(cachedTag) &&
        updateVersionCompare(cachedTag, localVersion) > 0) {
        SDL_strlcpy(s_AvailableTag, cachedTag, sizeof(s_AvailableTag));
        SDL_SetAtomicInt(&s_Ready, 1);
    }
    now = (int64_t)time(NULL);
    if (!updateShouldCheck(now, lastCheck)) {
        return 0;
    }
    if (!SDL_CompareAndSwapAtomicInt(&s_Started, 0, 1)) {
        return 0;
    }
    SDL_strlcpy(s_LocalVersion, localVersion, sizeof(s_LocalVersion));
    th = SDL_CreateThread(updateWorker, "ffx-update", NULL);
    if (th) {
        SDL_DetachThread(th);
        return 1;
    }
    return 0;
}

int updatePollResult(int64_t *lastCheckOut, char *tagOut, size_t tagOutSize)
{
    if (!SDL_CompareAndSwapAtomicInt(&s_Completed, 1, 0)) {
        return 0;
    }
    if (lastCheckOut) {
        *lastCheckOut = s_ResultTimestamp;
    }
    if (s_ResultStatus == 1) {
        SDL_strlcpy(s_AvailableTag, s_ResultTag, sizeof(s_AvailableTag));
        SDL_SetAtomicInt(&s_Ready, 1);
        if (tagOut && tagOutSize > 0) {
            SDL_strlcpy(tagOut, s_ResultTag, tagOutSize);
        }
    } else if (s_ResultStatus == 2) {
        s_AvailableTag[0] = '\0';
        SDL_SetAtomicInt(&s_Ready, 0);
        if (tagOut && tagOutSize > 0) {
            tagOut[0] = '\0';
        }
    }
    return 1;
}

int updateGetAvailable(char *tagOut, size_t tagOutSize)
{
    if (!tagOut || tagOutSize == 0 || !SDL_GetAtomicInt(&s_Ready)) {
        return 0;
    }
    SDL_strlcpy(tagOut, s_AvailableTag, tagOutSize);
    return 1;
}

#endif /* !FFX_UPDATE_NO_NET */
