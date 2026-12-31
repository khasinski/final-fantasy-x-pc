/* Puts a new release in the place of the running program. See update_install.h. */
#include "update_install.h"
#include "update.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#else
#include <dirent.h>
#include <errno.h>
#include <signal.h>
#include <spawn.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>
extern char **environ;
#endif

#define MARK ".made-by-ffx-update"      /* only a folder with this file in it is ever deleted */

#if defined(_WIN32)
#define PACKAGE_SYSTEM "windows-x86_64"
#define PACKAGE_END ".zip"
#elif defined(__APPLE__)
#if defined(__aarch64__)
#define PACKAGE_SYSTEM "macos-arm64"
#else
#define PACKAGE_SYSTEM "macos-x86_64"
#endif
#define PACKAGE_END ".zip"
#else
#if defined(__aarch64__)
#define PACKAGE_SYSTEM "linux-arm64"
#else
#define PACKAGE_SYSTEM "linux-x86_64"
#endif
#define PACKAGE_END ".tar.gz"
#endif

/* ---- SHA-256 (FIPS 180-4) ---- */

static uint32_t rotate(uint32_t x, int n)
{
    return x >> n | x << (32 - n);
}

static void shaBlock(uint32_t h[8], const uint8_t *p)
{
    static const uint32_t k[64] = {
        0x428a2f98, 0x71374491, 0xb5c0fbcf, 0xe9b5dba5, 0x3956c25b, 0x59f111f1, 0x923f82a4, 0xab1c5ed5, 0xd807aa98, 0x12835b01, 0x243185be,
        0x550c7dc3, 0x72be5d74, 0x80deb1fe, 0x9bdc06a7, 0xc19bf174, 0xe49b69c1, 0xefbe4786, 0x0fc19dc6, 0x240ca1cc, 0x2de92c6f, 0x4a7484aa,
        0x5cb0a9dc, 0x76f988da, 0x983e5152, 0xa831c66d, 0xb00327c8, 0xbf597fc7, 0xc6e00bf3, 0xd5a79147, 0x06ca6351, 0x14292967, 0x27b70a85,
        0x2e1b2138, 0x4d2c6dfc, 0x53380d13, 0x650a7354, 0x766a0abb, 0x81c2c92e, 0x92722c85, 0xa2bfe8a1, 0xa81a664b, 0xc24b8b70, 0xc76c51a3,
        0xd192e819, 0xd6990624, 0xf40e3585, 0x106aa070, 0x19a4c116, 0x1e376c08, 0x2748774c, 0x34b0bcb5, 0x391c0cb3, 0x4ed8aa4a, 0x5b9cca4f,
        0x682e6ff3, 0x748f82ee, 0x78a5636f, 0x84c87814, 0x8cc70208, 0x90befffa, 0xa4506ceb, 0xbef9a3f7, 0xc67178f2,
    };
    uint32_t w[64], v[8];
    int i;

    for (i = 0; i < 16; i++) {
        w[i] = (uint32_t)p[i * 4] << 24 | (uint32_t)p[i * 4 + 1] << 16 | (uint32_t)p[i * 4 + 2] << 8 | p[i * 4 + 3];
    }
    for (; i < 64; i++) {
        uint32_t a = w[i - 15], b = w[i - 2];

        w[i] = w[i - 16] + (rotate(a, 7) ^ rotate(a, 18) ^ a >> 3) + w[i - 7] + (rotate(b, 17) ^ rotate(b, 19) ^ b >> 10);
    }
    memcpy(v, h, sizeof(v));
    for (i = 0; i < 64; i++) {
        uint32_t a = v[0], e = v[4];
        uint32_t t = v[7] + (rotate(e, 6) ^ rotate(e, 11) ^ rotate(e, 25)) + ((e & v[5]) ^ (~e & v[6])) + k[i] + w[i];
        uint32_t u = (rotate(a, 2) ^ rotate(a, 13) ^ rotate(a, 22)) + ((a & v[1]) ^ (a & v[2]) ^ (v[1] & v[2]));

        memmove(v + 1, v, 7 * sizeof(*v));
        v[4] += t;
        v[0] = t + u;
    }
    for (i = 0; i < 8; i++) {
        h[i] += v[i];
    }
}

void updateSha256(const void *data, size_t size, char hex[65])
{
    uint32_t h[8] = { 0x6a09e667, 0xbb67ae85, 0x3c6ef372, 0xa54ff53a, 0x510e527f, 0x9b05688c, 0x1f83d9ab, 0x5be0cd19 };
    const uint8_t *p = data;
    uint8_t end[128] = { 0 };
    size_t left = size, last;
    int i;

    for (; left >= 64; left -= 64, p += 64) {
        shaBlock(h, p);
    }
    if (left) {
        memcpy(end, p, left);
    }
    end[left] = 0x80;
    last = left < 56 ? 64 : 128;
    for (i = 0; i < 8; i++) {
        end[last - 1 - i] = (uint8_t)((uint64_t)size * 8 >> i * 8);
    }
    shaBlock(h, end);
    if (last == 128) {
        shaBlock(h, end + 64);
    }
    for (i = 0; i < 8; i++) {
        snprintf(hex + i * 8, 9, "%08x", (unsigned)h[i]);
    }
}

int updateFindSum(const char *sums, size_t size, const char *name, char hex[65])
{
    size_t nameLen = strlen(name), at = 0;

    while (at < size) {
        const char *line = sums + at, *end = memchr(line, '\n', size - at);
        size_t len = end ? (size_t)(end - line) : size - at, i;

        at += len + 1;
        if (len && line[len - 1] == '\r') {
            len--;
        }
        /* 64 digits, a space, a space or a star, the name */
        if (len != 66 + nameLen || line[64] != ' ' || (line[65] != ' ' && line[65] != '*') || memcmp(line + 66, name, nameLen)) {
            continue;
        }
        for (i = 0; i < 64; i++) {
            char c = line[i];

            if (c >= 'A' && c <= 'F') {
                c += 'a' - 'A';
            }
            if (!((c >= '0' && c <= '9') || (c >= 'a' && c <= 'f'))) {
                return -1;
            }
            hex[i] = c;
        }
        hex[64] = 0;
        return 0;
    }
    return -1;
}

int updatePackageName(const char *tag, char *out, size_t size)
{
    int n;

    if (!updateTagValid(tag)) {
        return -1;
    }
    n = snprintf(out, size, "ffx-" PACKAGE_SYSTEM "-%s" PACKAGE_END, tag + (*tag == 'v' || *tag == 'V'));
    return n > 0 && (size_t)n < size ? 0 : -1;
}

/* ---- where the program lies ---- */

static int isSlash(char c)
{
#ifdef _WIN32
    return c == '/' || c == '\\';
#else
    return c == '/';
#endif
}

#ifndef _WIN32
/* Cuts the last name off and returns it; 0 if there is none */
static char *cutName(char *path)
{
    size_t n = strlen(path);

    while (n && isSlash(path[n - 1])) {
        path[--n] = 0;
    }
    while (n && !isSlash(path[n - 1])) {
        n--;
    }
    if (n < 2 || !path[n]) {
        return 0;
    }
    path[n - 1] = 0;
    return path + n;
}
#endif

static void addItem(UpdateLayout *l, const char *from, const char *to, int needed)
{
    UpdateItem *item = &l->items[l->count++];

    snprintf(item->from, sizeof(item->from), "%s", from);
    snprintf(item->to, sizeof(item->to), "%s", to);
    item->needed = needed;
}

int updateLayout(const char *basePath, UpdateLayout *out)
{
    memset(out, 0, sizeof(*out));
    if (!basePath || strlen(basePath) >= sizeof(out->root)) {
        return -1;
    }
    strcpy(out->root, basePath);
#if defined(__APPLE__)
    {   /* .../Final Fantasy X.app/Contents/Resources/ */
        char *name = cutName(out->root);

        if (!name || strcmp(name, "Resources") || !(name = cutName(out->root)) || strcmp(name, "Contents") || !(name = cutName(out->root)) ||
            strlen(name) < 5 || strlen(name) >= sizeof(out->items[0].to) || strcmp(name + strlen(name) - 4, ".app") ||
            strstr(out->root, "/AppTranslocation/")) {      /* started from the download folder, the system runs a copy */
            return -1;
        }
        addItem(out, "Final Fantasy X.app", name, 1);
        if (strcmp(name, "FFX Save Editor.app")) {
            addItem(out, "FFX Save Editor.app", "FFX Save Editor.app", 0);
        }
    }
#elif defined(_WIN32)
    {
        size_t n = strlen(out->root);

        while (n > 3 && isSlash(out->root[n - 1])) {
            out->root[--n] = 0;
        }
        addItem(out, "ffx.exe", "ffx.exe", 1);
        addItem(out, "ffx-save-editor.exe", "ffx-save-editor.exe", 0);
        addItem(out, "README.md", "README.md", 0);
        addItem(out, "LICENSE", "LICENSE", 0);
    }
#else
    {   /* .../bin/ */
        char *name = cutName(out->root);

        if (!name || strcmp(name, "bin")) {
            return -1;
        }
        addItem(out, "bin/ffx", "bin/ffx", 1);
        addItem(out, "bin/ffx-save-editor", "bin/ffx-save-editor", 0);
        addItem(out, "README.md", "README.md", 0);
        addItem(out, "LICENSE", "LICENSE", 0);
    }
#endif
    return 0;
}

/* ---- files ---- */

#ifdef _WIN32
static wchar_t *wide(const char *s, wchar_t out[UPDATE_PATH_MAX])
{
    if (MultiByteToWideChar(CP_UTF8, 0, s, -1, out, UPDATE_PATH_MAX) <= 0) {
        out[0] = 0;
    }
    return out;
}

static int exists(const char *path)
{
    wchar_t w[UPDATE_PATH_MAX];

    return GetFileAttributesW(wide(path, w)) != INVALID_FILE_ATTRIBUTES;
}

static int makeDir(const char *path)
{
    wchar_t w[UPDATE_PATH_MAX];

    return CreateDirectoryW(wide(path, w), 0) ? 0 : -1;
}

static int moveTo(const char *from, const char *to)
{
    wchar_t a[UPDATE_PATH_MAX], b[UPDATE_PATH_MAX];

    return MoveFileExW(wide(from, a), wide(to, b), 0) ? 0 : -1;     /* also the .exe that runs, but it cannot be deleted */
}

static int writeFile(const char *path, const void *data, size_t size)
{
    wchar_t w[UPDATE_PATH_MAX];
    HANDLE f = CreateFileW(wide(path, w), GENERIC_WRITE, 0, 0, CREATE_NEW, FILE_ATTRIBUTE_NORMAL, 0);
    DWORD done = 0;
    int ok;

    if (f == INVALID_HANDLE_VALUE) {
        return -1;
    }
    ok = (!size || WriteFile(f, data, (DWORD)size, &done, 0)) && done == size;
    return CloseHandle(f) && ok ? 0 : -1;
}

static int removeTree(const char *path)
{
    char child[UPDATE_PATH_MAX], name[MAX_PATH * 3];
    wchar_t w[UPDATE_PATH_MAX];
    WIN32_FIND_DATAW d;
    HANDLE find;
    DWORD kind = GetFileAttributesW(wide(path, w));
    int ok = 1;

    if (kind == INVALID_FILE_ATTRIBUTES) {
        return -1;
    }
    if (!(kind & FILE_ATTRIBUTE_DIRECTORY)) {
        return DeleteFileW(w) ? 0 : -1;
    }
    if (!(kind & FILE_ATTRIBUTE_REPARSE_POINT) && snprintf(child, sizeof(child), "%s\\*", path) < (int)sizeof(child) &&
        (find = FindFirstFileW(wide(child, w), &d)) != INVALID_HANDLE_VALUE) {
        do {
            if (wcscmp(d.cFileName, L".") && wcscmp(d.cFileName, L"..")) {
                ok &= WideCharToMultiByte(CP_UTF8, 0, d.cFileName, -1, name, sizeof(name), 0, 0) > 0 &&
                      snprintf(child, sizeof(child), "%s\\%s", path, name) < (int)sizeof(child) && removeTree(child) == 0;
            }
        } while (FindNextFileW(find, &d));
        FindClose(find);
    }
    return RemoveDirectoryW(wide(path, w)) && ok ? 0 : -1;
}

/* tar.exe is a part of Windows since 2018 and reads .zip. It starts in the folder, so no path has to go through its command line. */
static int unpack(const char *folder, const char *archive)
{
    wchar_t program[MAX_PATH + 16], command[256], where[UPDATE_PATH_MAX], file[128];
    STARTUPINFOW si = { .cb = sizeof(si) };
    PROCESS_INFORMATION pi;
    DWORD code = 1;
    UINT n = GetSystemDirectoryW(program, MAX_PATH);

    if (!n || n >= MAX_PATH || MultiByteToWideChar(CP_UTF8, 0, archive, -1, file, 128) <= 0) {
        return -1;
    }
    wcscat(program, L"\\tar.exe");
    _snwprintf(command, 255, L"tar.exe -xf %ls", file);
    command[255] = 0;
    if (!CreateProcessW(program, command, 0, 0, FALSE, CREATE_NO_WINDOW, 0, wide(folder, where), &si, &pi)) {
        return -1;
    }
    if (WaitForSingleObject(pi.hProcess, 120000) != WAIT_OBJECT_0 || !GetExitCodeProcess(pi.hProcess, &code)) {
        TerminateProcess(pi.hProcess, 1);
        code = 1;
    }
    CloseHandle(pi.hThread);
    CloseHandle(pi.hProcess);
    return code ? -1 : 0;
}
#else
static int exists(const char *path)
{
    struct stat st;

    return lstat(path, &st) == 0;
}

static int makeDir(const char *path)
{
    return mkdir(path, 0755);
}

static int moveTo(const char *from, const char *to)
{
    return exists(to) ? -1 : rename(from, to);
}

static int writeFile(const char *path, const void *data, size_t size)
{
    FILE *f = fopen(path, "wbx");
    int ok;

    if (!f) {
        return -1;
    }
    ok = fwrite(data, 1, size, f) == size;
    return fclose(f) == 0 && ok ? 0 : -1;
}

static int removeTree(const char *path)
{
    char child[UPDATE_PATH_MAX];
    struct stat st;
    struct dirent *e;
    DIR *dir;
    int ok = 1;

    if (lstat(path, &st) != 0) {
        return -1;
    }
    if (!S_ISDIR(st.st_mode)) {     /* a link itself, not what it points to */
        return unlink(path);
    }
    dir = opendir(path);
    if (!dir) {
        return -1;
    }
    while ((e = readdir(dir))) {
        if (strcmp(e->d_name, ".") && strcmp(e->d_name, "..")) {
            ok &= snprintf(child, sizeof(child), "%s/%s", path, e->d_name) < (int)sizeof(child) && removeTree(child) == 0;
        }
    }
    closedir(dir);
    return rmdir(path) == 0 && ok ? 0 : -1;
}

static int unpack(const char *folder, const char *archive)
{
    char file[UPDATE_PATH_MAX];
    pid_t pid;
    int status = -1;
#ifdef __APPLE__
    char *args[] = { "/usr/bin/ditto", "-x", "-k", file, (char *)folder, 0 };
#else
    char *args[] = { "tar", "-xzf", file, "-C", (char *)folder, 0 };
#endif

    if (snprintf(file, sizeof(file), "%s/%s", folder, archive) >= (int)sizeof(file) || posix_spawnp(&pid, args[0], 0, 0, args, environ) != 0) {
        return -1;
    }
    while (waitpid(pid, &status, 0) < 0) {
        if (errno != EINTR) {
            return -1;
        }
    }
    return WIFEXITED(status) && WEXITSTATUS(status) == 0 ? 0 : -1;
}
#endif

static int join(char out[UPDATE_PATH_MAX], const char *a, const char *b)
{
    return snprintf(out, UPDATE_PATH_MAX, "%s/%s", a, b) < UPDATE_PATH_MAX ? 0 : -1;
}

/* An empty folder of ours. One of the same name that is not ours stays, and there is no update. */
static int freshDir(const char *path)
{
    char mark[UPDATE_PATH_MAX];

    if (join(mark, path, MARK) != 0 || (exists(path) && (!exists(mark) || removeTree(path) != 0))) {
        return -1;
    }
    return makeDir(path) == 0 && writeFile(mark, "", 0) == 0 ? 0 : -1;
}

/* ---- install ---- */

static int fail(char why[UPDATE_ERROR_MAX], const char *text)
{
    snprintf(why, UPDATE_ERROR_MAX, "%s", text);
    return -1;
}

static const char *plainName(const char *path)
{
    const char *slash = strrchr(path, '/');

    return slash ? slash + 1 : path;
}

static int replaceAll(const UpdateLayout *l, const char *fresh, const char *backup, char why[UPDATE_ERROR_MAX])
{
    char now[UPDATE_PATH_MAX], old[UPDATE_PATH_MAX], new[UPDATE_PATH_MAX];
    int moved[UPDATE_ITEMS_MAX] = { 0 }, i, ok = 1;     /* 1: the old one is away, 2: the new one is there */

    for (i = 0; i < l->count && ok; i++) {
        const UpdateItem *item = &l->items[i];

        if (join(now, l->root, item->to) || join(old, backup, plainName(item->to)) || join(new, fresh, item->from)) {
            ok = 0;
        } else if (item->needed || (exists(now) && exists(new))) {
            if (moveTo(now, old) == 0) {
                moved[i] = 1;
                if (moveTo(new, now) == 0) {
                    moved[i] = 2;
                }
            }
            ok = moved[i] == 2;
        }
    }
    if (ok) {
        return 0;
    }
    ok = 1;
    while (i-- > 0) {
        const UpdateItem *item = &l->items[i];

        if (moved[i] && join(now, l->root, item->to) == 0 && join(old, backup, plainName(item->to)) == 0 && join(new, fresh, item->from) == 0) {
            ok &= moved[i] == 1 || moveTo(now, new) == 0;
            ok &= moveTo(old, now) == 0;
        }
    }
    return fail(why, ok ? "The files of the game cannot be replaced. Nothing was changed."
                        : "The update stopped halfway. The old version lies in the folder " UPDATE_BACKUP_DIR ".");
}

int updateInstallPackage(const UpdateLayout *l, const char *tag, const void *package, size_t size, char why[UPDATE_ERROR_MAX])
{
    char staging[UPDATE_PATH_MAX], backup[UPDATE_PATH_MAX], fresh[UPDATE_PATH_MAX], path[UPDATE_PATH_MAX], name[128], folder[128];
    int i, result = -1;

    if (updatePackageName(tag, name, sizeof(name)) || join(staging, l->root, UPDATE_STAGING_DIR) || join(backup, l->root, UPDATE_BACKUP_DIR)) {
        return fail(why, "The folder of the game has too long a name.");
    }
    if (freshDir(staging) != 0) {
        return fail(why, "The folder of the game cannot be written to.");
    }
    snprintf(folder, sizeof(folder), "%.*s", (int)(strlen(name) - strlen(PACKAGE_END)), name);
    if (join(path, staging, name) || writeFile(path, package, size) != 0) {
        fail(why, "The update cannot be saved. Is the disk full?");
    } else if (unpack(staging, name) != 0 || join(fresh, staging, folder)) {
        fail(why, "The update cannot be unpacked.");
    } else {
        result = 0;
        for (i = 0; i < l->count && result == 0; i++) {
            const UpdateItem *item = &l->items[i];

            if (join(path, fresh, item->from) || (item->needed && !exists(path))) {
                result = fail(why, "The package does not hold what was expected.");
            }
#ifdef __APPLE__
            else {
                char now[UPDATE_PATH_MAX];

                if (exists(path) && !join(now, l->root, item->to) && exists(now) && !updateSameSigner(now, path)) {
                    result = fail(why, "The signature of the update does not match.");
                }
            }
#endif
        }
        if (result == 0 && freshDir(backup) != 0) {
            result = fail(why, "The folder " UPDATE_BACKUP_DIR " cannot be made.");
        }
        if (result == 0) {
            result = replaceAll(l, fresh, backup, why);
        }
    }
    removeTree(staging);
    return result;
}

#ifndef FFX_UPDATE_NO_NET
#include <SDL3/SDL.h>

#define DOWNLOAD_URL "https://github.com/khasinski/final-fantasy-x-pc/releases/download/"
#define USER_AGENT "ffx-pc"

typedef struct Download {
    char *data;
    size_t size, room, limit;
    int shown;      /* tell the menu how far it is */
} Download;

static SDL_AtomicInt s_State, s_Percent;
static char s_Tag[UPDATE_TAG_MAX], s_Why[UPDATE_ERROR_MAX];
static UpdateLayout s_Layout;

static int keep(void *context, const void *data, size_t size, uint64_t total)
{
    Download *d = context;

    if (size > d->limit - d->size || total > d->limit) {
        return -1;
    }
    if (d->size + size > d->room) {
        size_t room = d->room ? d->room * 2 : 65536;
        char *more;

        while (room < d->size + size) {
            room *= 2;
        }
        if (!(more = realloc(d->data, room))) {
            return -1;
        }
        d->data = more;
        d->room = room;
    }
    memcpy(d->data + d->size, data, size);
    d->size += size;
    if (d->shown && total) {
        SDL_SetAtomicInt(&s_Percent, (int)(d->size * 100 / total));
    }
    return 0;
}

static int install(void)
{
    Download sums = { .limit = 65536 }, package = { .limit = UPDATE_MAX_PACKAGE, .shown = 1 };
    char url[320], name[128], expected[65], got[65];
    int result = -1;

    if (updatePackageName(s_Tag, name, sizeof(name)) != 0) {
        return fail(s_Why, "There is no package for this system.");
    }
    snprintf(url, sizeof(url), DOWNLOAD_URL "%s/SHA256SUMS", s_Tag);
    if (updateHttpsFetch(url, USER_AGENT, keep, &sums) != 0) {
        fail(s_Why, "The download failed. Is there a connection to the internet?");
    } else if (updateFindSum(sums.data, sums.size, name, expected) != 0) {
        fail(s_Why, "There is no package for this system.");
    } else {
        snprintf(url, sizeof(url), DOWNLOAD_URL "%s/%s", s_Tag, name);
        if (updateHttpsFetch(url, USER_AGENT, keep, &package) != 0) {
            fail(s_Why, "The download failed. Is there a connection to the internet?");
        } else {
            updateSha256(package.data, package.size, got);
            if (strcmp(got, expected)) {
                fail(s_Why, "The download is damaged.");
            } else {
                SDL_SetAtomicInt(&s_State, UPDATE_INSTALLING);
                result = updateInstallPackage(&s_Layout, s_Tag, package.data, package.size, s_Why);
            }
        }
    }
    free(sums.data);
    free(package.data);
    return result;
}

static int SDLCALL worker(void *unused)
{
    (void)unused;
    SDL_SetAtomicInt(&s_State, install() == 0 ? UPDATE_INSTALLED : UPDATE_FAILED);
    return 0;
}

/* A player who quits now must not get half an update. A download just stops. */
static void waitAtExit(void)
{
    int i;

    for (i = 0; i < 1500 && SDL_GetAtomicInt(&s_State) == UPDATE_INSTALLING; i++) {
        SDL_Delay(20);
    }
}

int updateInstallPossible(const char *localVersion)
{
    UpdateLayout l;

    return updateVersionIsRelease(localVersion) && updateLayout(SDL_GetBasePath(), &l) == 0;
}

int updateInstallStart(const char *tag)
{
    static int waits;
    int state = SDL_GetAtomicInt(&s_State);
    SDL_Thread *thread;

    if ((state != UPDATE_IDLE && state != UPDATE_FAILED) || !updateTagValid(tag) || updateLayout(SDL_GetBasePath(), &s_Layout) != 0) {
        return -1;
    }
    SDL_strlcpy(s_Tag, tag, sizeof(s_Tag));
    s_Why[0] = 0;
    SDL_SetAtomicInt(&s_Percent, 0);
    SDL_SetAtomicInt(&s_State, UPDATE_DOWNLOADING);
    if (!waits) {
        waits = 1;
        atexit(waitAtExit);
    }
    thread = SDL_CreateThread(worker, "ffx-install", 0);
    if (!thread) {
        SDL_SetAtomicInt(&s_State, UPDATE_IDLE);
        return -1;
    }
    SDL_DetachThread(thread);
    return 0;
}

int updateInstallState(int *percent, char *why, size_t size)
{
    int state = SDL_GetAtomicInt(&s_State);

    *percent = SDL_GetAtomicInt(&s_Percent);
    if (state == UPDATE_FAILED) {
        SDL_strlcpy(why, s_Why, size);
    } else if (size) {
        *why = 0;
    }
    return state;
}

/* ---- HTTPS; macOS: update_macos.m ---- */

#if defined(_WIN32)
#include <winhttp.h>

int updateHttpsFetch(const char *url, const char *userAgent, UpdateSink sink, void *context)
{
    static char data[65536];        /* one thread at a time */
    wchar_t wUrl[512], host[256], path[512], agent[64], length[32];
    URL_COMPONENTS uc = { .dwStructSize = sizeof(uc), .lpszHostName = host, .dwHostNameLength = 256, .lpszUrlPath = path, .dwUrlPathLength = 512 };
    HINTERNET session = 0, connection = 0, request = 0;
    DWORD status = 0, size = sizeof(status), got = 0, policy = WINHTTP_OPTION_REDIRECT_POLICY_DISALLOW_HTTPS_TO_HTTP;
    uint64_t total = 0;
    int result = -1;

    if (MultiByteToWideChar(CP_UTF8, 0, url, -1, wUrl, 512) <= 0 || MultiByteToWideChar(CP_UTF8, 0, userAgent, -1, agent, 64) <= 0 ||
        !WinHttpCrackUrl(wUrl, 0, 0, &uc) || uc.nScheme != INTERNET_SCHEME_HTTPS) {
        return -1;
    }
    session = WinHttpOpen(agent, WINHTTP_ACCESS_TYPE_DEFAULT_PROXY, WINHTTP_NO_PROXY_NAME, WINHTTP_NO_PROXY_BYPASS, 0);
    if (session) {
        WinHttpSetTimeouts(session, 10000, 10000, 10000, 20000);
        WinHttpSetOption(session, WINHTTP_OPTION_REDIRECT_POLICY, &policy, sizeof(policy));
        connection = WinHttpConnect(session, host, uc.nPort, 0);
    }
    if (connection) {
        request = WinHttpOpenRequest(connection, L"GET", path, 0, WINHTTP_NO_REFERER, WINHTTP_DEFAULT_ACCEPT_TYPES, WINHTTP_FLAG_SECURE);
    }
    if (request && WinHttpSendRequest(request, WINHTTP_NO_ADDITIONAL_HEADERS, 0, WINHTTP_NO_REQUEST_DATA, 0, 0, 0) &&
        WinHttpReceiveResponse(request, 0) &&
        WinHttpQueryHeaders(request, WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER, WINHTTP_HEADER_NAME_BY_INDEX, &status, &size,
                            WINHTTP_NO_HEADER_INDEX) && status == 200) {
        size = sizeof(length);
        if (WinHttpQueryHeaders(request, WINHTTP_QUERY_CONTENT_LENGTH, WINHTTP_HEADER_NAME_BY_INDEX, length, &size, WINHTTP_NO_HEADER_INDEX)) {
            total = _wcstoui64(length, 0, 10);
        }
        for (;;) {
            if (!WinHttpReadData(request, data, sizeof(data), &got)) {
                break;
            }
            if (!got) {
                result = 0;
                break;
            }
            if (sink(context, data, got, total)) {
                break;
            }
        }
    }
    WinHttpCloseHandle(request);
    WinHttpCloseHandle(connection);
    WinHttpCloseHandle(session);
    return result;
}
#elif defined(__linux__)
#include <dlfcn.h>

/* From curl.h, they never change. The library is the one of the system. */
enum {
    OPT_WRITEDATA = 10001, OPT_URL = 10002, OPT_USERAGENT = 10018, OPT_WRITEFUNCTION = 20011, OPT_LOW_SPEED_LIMIT = 19, OPT_LOW_SPEED_TIME = 20,
    OPT_FAILONERROR = 45, OPT_FOLLOWLOCATION = 52, OPT_SSL_VERIFYPEER = 64, OPT_MAXREDIRS = 68, OPT_CONNECTTIMEOUT = 78, OPT_SSL_VERIFYHOST = 81,
    OPT_NOSIGNAL = 99, OPT_PROTOCOLS = 181, OPT_REDIR_PROTOCOLS = 182, PROTO_HTTPS = 2, INFO_RESPONSE_CODE = 0x200002, INFO_LENGTH = 0x60000F
};

typedef struct Fetch {
    UpdateSink sink;
    void *context, *curl;
    int (*info)(void *, int, ...);
} Fetch;

static size_t received(char *data, size_t size, size_t count, void *user)
{
    Fetch *f = user;
    int64_t total = 0;

    f->info(f->curl, INFO_LENGTH, &total);
    return f->sink(f->context, data, size * count, total > 0 ? (uint64_t)total : 0) ? 0 : size * count;
}

int updateHttpsFetch(const char *url, const char *userAgent, UpdateSink sink, void *context)
{
    static const char *const names[] = { "libcurl.so.4", "libcurl-gnutls.so.4", "libcurl.so" };
    void *library = 0, *curl = 0;
    void *(*init)(void);
    int (*set)(void *, int, ...), (*run)(void *);
    void (*cleanup)(void *);
    Fetch f = { sink, context, 0, 0 };
    long code = 0;
    size_t i;
    int result = -1;

    for (i = 0; i < sizeof(names) / sizeof(*names) && !library; i++) {
        library = dlopen(names[i], RTLD_LAZY);
    }
    if (!library) {
        return -1;
    }
    *(void **)&init = dlsym(library, "curl_easy_init");
    *(void **)&set = dlsym(library, "curl_easy_setopt");
    *(void **)&run = dlsym(library, "curl_easy_perform");
    *(void **)&f.info = dlsym(library, "curl_easy_getinfo");
    *(void **)&cleanup = dlsym(library, "curl_easy_cleanup");
    if (init && set && run && f.info && cleanup && (curl = init())) {
        f.curl = curl;
        /* The limits to HTTPS must hold, or nothing is fetched. */
        if (set(curl, OPT_PROTOCOLS, (long)PROTO_HTTPS) == 0 && set(curl, OPT_REDIR_PROTOCOLS, (long)PROTO_HTTPS) == 0 &&
            set(curl, OPT_SSL_VERIFYPEER, 1L) == 0 && set(curl, OPT_SSL_VERIFYHOST, 2L) == 0) {
            set(curl, OPT_URL, url);
            set(curl, OPT_USERAGENT, userAgent);
            set(curl, OPT_NOSIGNAL, 1L);
            set(curl, OPT_FAILONERROR, 1L);
            set(curl, OPT_FOLLOWLOCATION, 1L);
            set(curl, OPT_MAXREDIRS, 5L);
            set(curl, OPT_CONNECTTIMEOUT, 10L);
            set(curl, OPT_LOW_SPEED_LIMIT, 100L);
            set(curl, OPT_LOW_SPEED_TIME, 20L);
            set(curl, OPT_WRITEFUNCTION, received);
            set(curl, OPT_WRITEDATA, &f);
            result = run(curl) == 0 && f.info(curl, INFO_RESPONSE_CODE, &code) == 0 && code == 200 ? 0 : -1;
        }
        cleanup(curl);
    }
    dlclose(library);
    return result;
}
#elif !defined(__APPLE__)
int updateHttpsFetch(const char *url, const char *userAgent, UpdateSink sink, void *context)
{
    (void)url; (void)userAgent; (void)sink; (void)context;
    return -1;
}
#endif
#endif
