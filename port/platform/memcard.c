/* libmc: a folder of the host is the memory card in slot 1. Without the option --card there is no card. Every request is
 * done at once; its result is fetched with sceMcSync. Dates and attributes are not kept. */
#include "platform.h"
#include "host.h"
#include "ffx/types_save.h"
#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

enum { GET_INFO = 1, OPEN, CLOSE, SEEK, READ, WRITE, FLUSH = 0xA, MKDIR, CHDIR, GET_DIR, SET_INFO, DELETE, FORMAT, ENT_SPACE = 0x12, RENAME };
enum { NO_CARD = -10, NO_ENTRY = -4, DENIED = -5, CARD_PS2 = 2, FREE_KB = 8000, MAX_FILES = 8 };
enum { ATTR_FILE = 0x8497, ATTR_DIR = 0x8427, CREATE = 0x200 };

static FILE *s_Files[MAX_FILES];
static char s_Directory[256] = "/";
static int s_Command, s_Result, s_Known;

static int done(int command, int result)
{
    s_Command = command;
    s_Result = result;
    return 0;
}

static int present(int port)
{
    return port == 0 && ffxOptions.card;
}

/* The host's name of a path on the card. Names that lead out of the folder are refused. */
static int hostPath(char *out, size_t size, const char *path)
{
    if (strstr(path, "..") || strchr(path, '\\') || strchr(path, ':')) {
        return -1;
    }
    return (size_t)snprintf(out, size, "%s%s/%s", ffxOptions.card, *path == '/' ? "" : s_Directory, path) < size ? 0 : -1;
}

static int matches(const char *pattern, const char *name)
{
    if (*pattern == '*') {
        return matches(pattern + 1, name) || (*name && matches(pattern, name + 1));
    }
    if (!*pattern || !*name) {
        return *pattern == *name;
    }
    return (*pattern == '?' || *pattern == *name) && matches(pattern + 1, name + 1);
}

int sceMcInit(void)
{
    return 0;
}

/* 1: a request has finished, 0: it has not (never happens), -1: there is none */
int sceMcSync(int mode, int *command, int *result)
{
    (void)mode;
    ffxPoll();
    if (!s_Command) {
        return -1;
    }
    if (command) {
        *command = s_Command;
    }
    if (result) {
        *result = s_Result;
    }
    s_Command = 0;
    return 1;
}

int sceMcGetInfo(int port, int slot, u32 *type, u32 *free, u32 *format)
{
    int card = present(port), first = card && !s_Known;

    (void)slot;
    if (type) {
        *type = card ? CARD_PS2 : 0;
    }
    if (free) {
        *free = card ? FREE_KB : 0;
    }
    if (format) {
        *format = card;
    }
    s_Known |= card;
    return done(GET_INFO, !card ? NO_CARD : first ? -1 : 0);      /* -1: another card than last time */
}

int sceMcOpen(int port, int slot, const char *path, int flags)
{
    char name[1024];
    int i;

    (void)slot;
    if (!present(port)) {
        return done(OPEN, NO_CARD);
    }
    for (i = 0; i < MAX_FILES && s_Files[i]; i++) {
    }
    if (i == MAX_FILES) {
        return done(OPEN, -7);
    }
    if (hostPath(name, sizeof(name), path) != 0 || hostIsDirectory(name)) {
        return done(OPEN, NO_ENTRY);
    }
    s_Files[i] = fopen(name, (flags & 2) ? "r+b" : "rb");
    if (!s_Files[i] && (flags & CREATE)) {
        s_Files[i] = fopen(name, "w+b");
    }
    return done(OPEN, s_Files[i] ? i : NO_ENTRY);
}

static FILE *file(int fd)
{
    return fd >= 0 && fd < MAX_FILES ? s_Files[fd] : 0;
}

int sceMcClose(int fd)
{
    if (!file(fd)) {
        return done(CLOSE, NO_ENTRY);
    }
    fclose(s_Files[fd]);
    s_Files[fd] = 0;
    return done(CLOSE, 0);
}

int sceMcSeek(int fd, int offset, int whence)
{
    return done(SEEK, file(fd) && fseek(file(fd), offset, whence) == 0 ? (int)ftell(file(fd)) : NO_ENTRY);
}

int sceMcRead(int fd, void *buffer, int size)
{
    if (size <= 0) {
        return done(READ, file(fd) ? 0 : NO_ENTRY);
    }
    return done(READ, file(fd) ? (int)fread(buffer, 1, (size_t)size, file(fd)) : NO_ENTRY);
}

int sceMcWrite(int fd, void *buffer, int size)
{
    if (size <= 0) {
        return done(WRITE, file(fd) ? 0 : NO_ENTRY);
    }
    return done(WRITE, file(fd) ? (int)fwrite(buffer, 1, (size_t)size, file(fd)) : NO_ENTRY);
}

int sceMcFlush(int fd)
{
    return done(FLUSH, file(fd) ? fflush(file(fd)) : NO_ENTRY);
}

int sceMcMkdir(int port, int slot, const char *path)
{
    char name[1024];

    (void)slot;
    if (!present(port)) {
        return done(MKDIR, NO_CARD);
    }
    if (hostPath(name, sizeof(name), path) != 0 || hostIsDirectory(name)) {
        return done(MKDIR, NO_ENTRY);
    }
    return done(MKDIR, hostMakeDirectory(name) == 0 ? 0 : DENIED);
}

int sceMcChdir(int port, int slot, const char *path, char *old)
{
    char name[1024], next[sizeof(s_Directory)];

    (void)slot;
    if (!present(port)) {
        return done(CHDIR, NO_CARD);
    }
    if (old) {
        strcpy(old, s_Directory);
    }
    if (hostPath(name, sizeof(name), path) != 0 || !hostIsDirectory(name) ||
        (size_t)snprintf(next, sizeof(next), "%s%s%s", *path == '/' ? "" : s_Directory, *path == '/' ? "" : "/", path) >= sizeof(next)) {
        return done(CHDIR, NO_ENTRY);
    }
    strcpy(s_Directory, next);
    return done(CHDIR, 0);
}

typedef struct Listing {
    const char *folder, *pattern;
    McTblGetDir *entries;
    int count, capacity;
} Listing;

static McTblGetDir *s_DirEntries;
static int s_DirCount, s_DirCapacity, s_DirCursor;

static int compareEntries(const void *a, const void *b)
{
    return strcmp(((const McTblGetDir *)a)->name, ((const McTblGetDir *)b)->name);
}

static void list(void *context, const char *name)
{
    Listing *l = context;
    McTblGetDir *e;
    char path[1400];
    FILE *f;

    if (strlen(name) >= sizeof(e->name) || !matches(l->pattern, name)) {
        return;
    }
    if (l->count >= l->capacity) {
        int next = l->capacity ? l->capacity * 2 : 32;
        McTblGetDir *grown = realloc(l->entries, (size_t)next * sizeof(*grown));
        if (!grown) {
            return;
        }
        l->entries = grown;
        l->capacity = next;
    }
    e = l->entries + l->count;
    memset(e, 0, sizeof(*e));
    strcpy(e->name, name);
    snprintf(path, sizeof(path), "%s/%s", l->folder, name);
    if (hostIsDirectory(path)) {
        e->attr = ATTR_DIR;
    } else {
        e->attr = ATTR_FILE;
        f = fopen(path, "rb");
        if (f) {
            fseek(f, 0, SEEK_END);
            e->size = (u32)ftell(f);
            fclose(f);
        }
    }
    l->count++;
}

/* flags == 0 starts a new directory listing; flags != 0 continues from where the previous call stopped.
 * The save menu and Al Bhed Compilation Sphere iterate saves with max == 1 and flags == 1. */
int sceMcGetDir(int port, int slot, const char *path, int flags, int max, McTblGetDir *table)
{
    char name[1024], *slash;
    int count;

    (void)slot;
    if (!present(port)) {
        return done(GET_DIR, NO_CARD);
    }
    if (!flags) {
        Listing l = { name, "", s_DirEntries, 0, s_DirCapacity };

        s_DirCount = 0;
        s_DirCursor = 0;
        if (hostPath(name, sizeof(name), path) != 0) {
            return done(GET_DIR, NO_ENTRY);
        }
        slash = strrchr(name, '/');
        *slash = 0;
        l.pattern = slash + 1;
        if (!hostIsDirectory(name)) {
            return done(GET_DIR, NO_ENTRY);
        }
        hostListDirectory(name, list, &l);
        s_DirEntries = l.entries;
        s_DirCapacity = l.capacity;
        s_DirCount = l.count;
        if (s_DirCount > 1) {
            qsort(s_DirEntries, (size_t)s_DirCount, sizeof(*s_DirEntries), compareEntries);
        }
    }
    if (max <= 0 || !table || s_DirCursor >= s_DirCount) {
        return done(GET_DIR, 0);
    }
    count = s_DirCount - s_DirCursor;
    if (count > max) {
        count = max;
    }
    memcpy(table, s_DirEntries + s_DirCursor, (size_t)count * sizeof(*table));
    s_DirCursor += count;
    return done(GET_DIR, count);
}

int sceMcSetFileInfo(int port, int slot, const char *name, McTblGetDir *info, u32 flags)
{
    (void)slot, (void)name, (void)info, (void)flags;
    if (present(port)) {
        FFX_STUB("sceMcSetFileInfo", "dates and attributes are not kept");
    }
    return done(SET_INFO, present(port) ? 0 : NO_CARD);
}

int sceMcDelete(int port, int slot, const char *path)
{
    char name[1024];

    (void)slot;
    if (!present(port)) {
        return done(DELETE, NO_CARD);
    }
    return done(DELETE, hostPath(name, sizeof(name), path) == 0 && hostRemove(name) == 0 ? 0 : NO_ENTRY);
}

/* Does not touch the folder: a formatted card would lose the user's files. */
int sceMcFormat(int port, int slot)
{
    (void)slot;
    FFX_STUB("sceMcFormat", "refused");
    return done(FORMAT, present(port) ? DENIED : NO_CARD);
}

int sceMcGetEntSpace(int port, int slot, const char *path)
{
    (void)slot, (void)path;
    return done(ENT_SPACE, present(port) ? 512 : NO_CARD);
}

int sceMcRename(int port, int slot, const char *path, const char *to)
{
    char from[1024], name[1024], *slash;

    (void)slot;
    if (!present(port)) {
        return done(RENAME, NO_CARD);
    }
    if (hostPath(from, sizeof(from), path) != 0 || strchr(to, '/') || strstr(to, "..")) {
        return done(RENAME, NO_ENTRY);
    }
    slash = strrchr(from, '/');
    if ((size_t)snprintf(name, sizeof(name), "%.*s/%s", (int)(slash - from), from, to) >= sizeof(name)) {
        return done(RENAME, NO_ENTRY);
    }
    return done(RENAME, rename(from, name) == 0 ? 0 : NO_ENTRY);
}
