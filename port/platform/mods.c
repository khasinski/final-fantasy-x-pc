/* Unified Mod Loader: resolves replacement textures (mods/textures/), audio (mods/audio/), and disc files (mods/disc/). */
#define _POSIX_C_SOURCE 200112L
#include "mods.h"
#include "../graphics/gs.h"
#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>

#ifdef _WIN32
#include <direct.h>
#define STAT_STRUCT struct _stat
#define STAT_FN _stat
#define S_ISDIR_FN(m) (((m) & _S_IFMT) == _S_IFDIR)
#define S_ISREG_FN(m) (((m) & _S_IFMT) == _S_IFREG)
#else
#define STAT_STRUCT struct stat
#define STAT_FN stat
#define S_ISDIR_FN(m) S_ISDIR(m)
#define S_ISREG_FN(m) S_ISREG(m)
#endif

enum {
    MOD_PATH_MAX = 1024,
    TEX_CACHE_CAP = 512,
    DUMP_CACHE_CAP = 4096,
    VIRTUAL_SECTOR_BASE = 0x10000000u,
    VIRTUAL_SLOT_STRIDE = 0x00100000u, /* 2 GiB per virtual modded file */
    VIRTUAL_MAX_FILES = 64,
    MOD_SECTOR_SIZE = 2048,
    OUT_SAMPLE_RATE = 48000
};

typedef struct TexEntry {
    int used;
    int found;
    FfxFileSource source;
    FfxModTexture tex;
} TexEntry;

typedef struct VirtualFile {
    char path[MOD_PATH_MAX];
    u32 startSector;
    u32 size;
} VirtualFile;

static char s_ModsDir[MOD_PATH_MAX];
static int s_Enabled;
static TexEntry s_TexCache[TEX_CACHE_CAP];
static VirtualFile s_Virtual[VIRTUAL_MAX_FILES];
static u32 s_VirtualCount;

typedef struct DumpEntry {
    int used;
    FfxFileSource source;
} DumpEntry;

static char s_DumpDir[MOD_PATH_MAX];
static int s_DumpEnabled;
static DumpEntry s_DumpCache[DUMP_CACHE_CAP];
static u32 s_DumpWritten;
static u32 s_DumpSkipped;

static int isDir(const char *path)
{
    STAT_STRUCT st;

    return path && *path && STAT_FN(path, &st) == 0 && S_ISDIR_FN(st.st_mode);
}

static int fileSize(const char *path, u32 *outSize)
{
    STAT_STRUCT st;

    if (!path || !*path || STAT_FN(path, &st) != 0 || !S_ISREG_FN(st.st_mode)) {
        return -1;
    }
    if (outSize) {
        *outSize = (u32)st.st_size;
    }
    return 0;
}

static void clearState(void)
{
    for (u32 i = 0; i < TEX_CACHE_CAP; i++) {
        free(s_TexCache[i].tex.rgba);
    }
    memset(s_TexCache, 0, sizeof(s_TexCache));
    memset(s_Virtual, 0, sizeof(s_Virtual));
    s_VirtualCount = 0;
    s_ModsDir[0] = '\0';
    s_Enabled = 0;
}

void ffxModsInit(const char *explicitPath, const char *argv0)
{
    char candidate[MOD_PATH_MAX];

    clearState();
    if (explicitPath && *explicitPath) {
        if (isDir(explicitPath)) {
            snprintf(s_ModsDir, sizeof(s_ModsDir), "%s", explicitPath);
            s_Enabled = 1;
            return;
        }
        return;
    }
    /* 1. Next to the binary: <bin_dir>/mods */
    if (argv0 && *argv0) {
        const char *slash = strrchr(argv0, '/');
        const char *bslash = strrchr(argv0, '\\');
        const char *sep = slash > bslash ? slash : bslash;

        if (sep && (size_t)(sep - argv0) + 6 < sizeof(candidate)) {
            size_t len = (size_t)(sep - argv0);
            memcpy(candidate, argv0, len);
            snprintf(candidate + len, sizeof(candidate) - len, "/mods");
            if (isDir(candidate)) {
                snprintf(s_ModsDir, sizeof(s_ModsDir), "%s", candidate);
                s_Enabled = 1;
                return;
            }
        }
    }
    /* 2. Current working directory: ./mods */
    if (isDir("mods")) {
        snprintf(s_ModsDir, sizeof(s_ModsDir), "mods");
        s_Enabled = 1;
        return;
    }
    /* 3. User preferences directory */
    {
#ifdef _WIN32
        const char *appdata = getenv("APPDATA");
        if (appdata && *appdata) {
            snprintf(candidate, sizeof(candidate), "%s/ffx/mods", appdata);
            if (isDir(candidate)) {
                snprintf(s_ModsDir, sizeof(s_ModsDir), "%s", candidate);
                s_Enabled = 1;
                return;
            }
        }
#elif defined(__APPLE__)
        const char *home = getenv("HOME");
        if (home && *home) {
            static const char *const appDirs[] = { "ffx-pc", "ffx" };
            for (size_t di = 0; di < sizeof(appDirs) / sizeof(appDirs[0]); di++) {
                snprintf(candidate, sizeof(candidate), "%s/Library/Application Support/%s/mods", home, appDirs[di]);
                if (isDir(candidate)) {
                    snprintf(s_ModsDir, sizeof(s_ModsDir), "%s", candidate);
                    s_Enabled = 1;
                    return;
                }
            }
        }
#else
        const char *home = getenv("HOME");
        if (home && *home) {
            snprintf(candidate, sizeof(candidate), "%s/.local/share/ffx/mods", home);
            if (isDir(candidate)) {
                snprintf(s_ModsDir, sizeof(s_ModsDir), "%s", candidate);
                s_Enabled = 1;
                return;
            }
        }
#endif
    }
}

void ffxModsShutdown(void)
{
    clearState();
}

const char *ffxModsDir(void)
{
    return s_Enabled ? s_ModsDir : NULL;
}

int ffxModsEnabled(void)
{
    return s_Enabled;
}

/* ---- Texture replacement ---- */

static u32 hashSource(const FfxFileSource *s)
{
    u32 h = (u32)s->group * 2654435761u ^ (u32)s->file * 2246822519u ^ s->offset * 3266489917u;

    h ^= h >> 16;
    return h % TEX_CACHE_CAP;
}

static void makeDir(const char *path)
{
#ifdef _WIN32
    _mkdir(path);
#else
    mkdir(path, 0755);
#endif
}

void ffxModTextureDumpInit(const char *dir)
{
    char texDir[MOD_PATH_MAX];

    memset(s_DumpCache, 0, sizeof(s_DumpCache));
    s_DumpDir[0] = '\0';
    s_DumpEnabled = 0;
    s_DumpWritten = 0;
    s_DumpSkipped = 0;
    if (!dir || !*dir) {
        return;
    }
    makeDir(dir);
    snprintf(texDir, sizeof(texDir), "%s/textures", dir);
    makeDir(texDir);
    if (!isDir(texDir)) {
        return;
    }
    snprintf(s_DumpDir, sizeof(s_DumpDir), "%s", dir);
    s_DumpEnabled = 1;
}

int ffxModTextureDumpEnabled(void)
{
    return s_DumpEnabled;
}

void ffxModTextureDump(const FfxFileSource *source, const u32 *rgba, u32 width, u32 height)
{
    char path[MOD_PATH_MAX];
    u32 h, slot, probe;

    if (!s_DumpEnabled || !source || !rgba || !width || !height) {
        return;
    }
    if (source->group < 0 && source->group != FFX_FILE_EXECUTABLE) {
        return;
    }
    h = (u32)source->group * 2654435761u ^ (u32)source->file * 2246822519u ^ source->offset * 3266489917u;
    h ^= h >> 16;
    slot = h % DUMP_CACHE_CAP;
    for (probe = 0; probe < 16; probe++) {
        DumpEntry *e = &s_DumpCache[(slot + probe) % DUMP_CACHE_CAP];
        if (!e->used) {
            slot = (slot + probe) % DUMP_CACHE_CAP;
            break;
        }
        if (e->source.group == source->group && e->source.file == source->file && e->source.offset == source->offset) {
            return;
        }
    }
    s_DumpCache[slot].used = 1;
    s_DumpCache[slot].source = *source;

    if (source->group == FFX_FILE_EXECUTABLE) {
        snprintf(path, sizeof(path), "%s/textures/exe_%u.png", s_DumpDir, source->offset);
    } else {
        snprintf(path, sizeof(path), "%s/textures/%d_%d_%u.png", s_DumpDir, source->group, source->file, source->offset);
    }
    if (fileSize(path, NULL) == 0) {
        s_DumpSkipped++;
        return;
    }
    if (pngWriteRgba(path, rgba, (int)width, (int)height, (int)width) == 0) {
        s_DumpWritten++;
    }
}

void ffxModTextureDumpReport(void)
{
    if (s_DumpEnabled) {
        fprintf(stderr, "ffx: dumped %u textures to %s/textures (%u already existed)\n",
                s_DumpWritten, s_DumpDir, s_DumpSkipped);
    }
}

const FfxModTexture *ffxModTextureFind(const FfxFileSource *source)
{
    char path[MOD_PATH_MAX];
    u32 slot, w = 0, h = 0;
    u8 *rgba = NULL;

    if (!s_Enabled || !source || (source->group < 0 && source->group != FFX_FILE_EXECUTABLE)) {
        return NULL;
    }
    slot = hashSource(source);
    for (u32 probe = 0; probe < 8; probe++) {
        TexEntry *e = &s_TexCache[(slot + probe) % TEX_CACHE_CAP];

        if (!e->used) {
            slot = (slot + probe) % TEX_CACHE_CAP;
            break;
        }
        if (e->source.group == source->group && e->source.file == source->file && e->source.offset == source->offset) {
            return e->found ? &e->tex : NULL;
        }
    }
    /* Probe candidate filenames */
    if (source->group == FFX_FILE_EXECUTABLE) {
        snprintf(path, sizeof(path), "%s/textures/exe_%u.png", s_ModsDir, source->offset);
        if (fileSize(path, NULL) != 0) {
            snprintf(path, sizeof(path), "%s/textures/exe/%u.png", s_ModsDir, source->offset);
        }
    } else {
        snprintf(path, sizeof(path), "%s/textures/%d_%d_%u.png", s_ModsDir, source->group, source->file, source->offset);
        if (fileSize(path, NULL) != 0) {
            snprintf(path, sizeof(path), "%s/textures/%d/%d@%u.png", s_ModsDir, source->group, source->file, source->offset);
        }
    }
    if (fileSize(path, NULL) == 0) {
        rgba = pngReadPixels(path, &w, &h);
    }
    free(s_TexCache[slot].tex.rgba);
    s_TexCache[slot].used = 1;
    s_TexCache[slot].found = rgba != NULL;
    s_TexCache[slot].source = *source;
    s_TexCache[slot].tex = (FfxModTexture){ w, h, rgba };
    return rgba ? &s_TexCache[slot].tex : NULL;
}

/* ---- Audio replacement (WAV PCM16 + raw PCM, with smpl loop points & linear resampling) ---- */

struct FfxModAudioStream {
    s16 *samples;      /* interleaved stereo at source sampleRate */
    u32 totalFrames;
    u32 sampleRate;
    u32 loopStart;
    u32 loopEnd;
    int loop;
    int ended;
    u64 posFixed;      /* 32.32 fixed-point source frame position */
    u64 stepFixed;     /* 32.32 fixed-point step per 48kHz output frame */
};

static u16 le16(const u8 *p)
{
    return (u16)(p[0] | ((u16)p[1] << 8));
}

static u32 le32(const u8 *p)
{
    return (u32)p[0] | ((u32)p[1] << 8) | ((u32)p[2] << 16) | ((u32)p[3] << 24);
}

static FfxModAudioStream *loadWav(const char *path, int loop)
{
    FILE *f = fopen(path, "rb");
    u8 *buf = NULL;
    size_t sz = 0, pos = 12;
    u16 channels = 0, bitsPerSample = 0, format = 0;
    u32 sampleRate = 0, dataOff = 0, dataSize = 0;
    u32 loopStart = 0, loopEnd = 0;
    int hasLoop = 0;
    FfxModAudioStream *s = NULL;
    u32 frames, i;

    if (!f) {
        return NULL;
    }
    if (fseek(f, 0, SEEK_END) != 0) {
        fclose(f);
        return NULL;
    }
    {
        long len = ftell(f);
        if (len < 44 || len > 128 * 1024 * 1024) {
            fclose(f);
            return NULL;
        }
        sz = (size_t)len;
    }
    rewind(f);
    buf = malloc(sz);
    if (!buf || fread(buf, 1, sz, f) != sz) {
        fclose(f);
        free(buf);
        return NULL;
    }
    fclose(f);
    if (memcmp(buf, "RIFF", 4) != 0 || memcmp(buf + 8, "WAVE", 4) != 0) {
        free(buf);
        return NULL;
    }
    while (pos + 8 <= sz) {
        const u8 *id = buf + pos;
        u32 chunkSize = le32(buf + pos + 4);
        size_t dataAt = pos + 8;

        if (dataAt + chunkSize > sz) {
            break;
        }
        if (memcmp(id, "fmt ", 4) == 0 && chunkSize >= 16) {
            format = le16(buf + dataAt);
            channels = le16(buf + dataAt + 2);
            sampleRate = le32(buf + dataAt + 4);
            bitsPerSample = le16(buf + dataAt + 14);
        } else if (memcmp(id, "data", 4) == 0) {
            dataOff = (u32)dataAt;
            dataSize = chunkSize;
        } else if (memcmp(id, "smpl", 4) == 0 && chunkSize >= 60) {
            u32 numLoops = le32(buf + dataAt + 28);
            if (numLoops > 0) {
                loopStart = le32(buf + dataAt + 36 + 8);
                loopEnd = le32(buf + dataAt + 36 + 12);
                hasLoop = 1;
            }
        }
        pos = dataAt + chunkSize + (chunkSize & 1u);
    }
    if (format != 1 || (channels != 1 && channels != 2) || bitsPerSample != 16 || sampleRate < 8000 || sampleRate > 192000 || !dataOff || !dataSize) {
        free(buf);
        return NULL;
    }
    frames = dataSize / (u32)(channels * 2);
    if (!frames) {
        free(buf);
        return NULL;
    }
    s = calloc(1, sizeof(*s));
    if (!s) {
        free(buf);
        return NULL;
    }
    s->samples = malloc((size_t)frames * 2 * sizeof(s16));
    if (!s->samples) {
        free(s);
        free(buf);
        return NULL;
    }
    if (channels == 2) {
        memcpy(s->samples, buf + dataOff, (size_t)frames * 4);
    } else {
        const u8 *p = buf + dataOff;
        for (i = 0; i < frames; i++, p += 2) {
            s16 v = (s16)le16(p);
            s->samples[i * 2 + 0] = v;
            s->samples[i * 2 + 1] = v;
        }
    }
    free(buf);
    s->totalFrames = frames;
    s->sampleRate = sampleRate;
    s->loop = loop ? 1 : 0;
    s->loopStart = (hasLoop && loopStart < frames) ? loopStart : 0;
    s->loopEnd = (hasLoop && loopEnd > s->loopStart && loopEnd <= frames) ? loopEnd : frames;
    s->stepFixed = ((u64)sampleRate << 32) / OUT_SAMPLE_RATE;
    return s;
}

static FfxModAudioStream *loadPcm(const char *path, int loop)
{
    FILE *f = fopen(path, "rb");
    FfxModAudioStream *s;
    u32 frames;
    long len;

    if (!f) {
        return NULL;
    }
    if (fseek(f, 0, SEEK_END) != 0 || (len = ftell(f)) < 4 || len > 128 * 1024 * 1024) {
        fclose(f);
        return NULL;
    }
    rewind(f);
    frames = (u32)(len / 4);
    s = calloc(1, sizeof(*s));
    if (!s) {
        fclose(f);
        return NULL;
    }
    s->samples = malloc((size_t)frames * 4);
    if (!s->samples || fread(s->samples, 4, frames, f) != frames) {
        fclose(f);
        free(s->samples);
        free(s);
        return NULL;
    }
    fclose(f);
    s->totalFrames = frames;
    s->sampleRate = OUT_SAMPLE_RATE;
    s->loop = loop ? 1 : 0;
    s->loopStart = 0;
    s->loopEnd = frames;
    s->stepFixed = 1ull << 32;
    return s;
}

FfxModAudioStream *ffxModAudioOpen(int bgmId, u32 sector, int loop)
{
    char path[MOD_PATH_MAX];
    const char *wavFormats[7];
    int n = 0;

    if (!s_Enabled) {
        return NULL;
    }
    if (bgmId >= 0) {
        snprintf(path, sizeof(path), "%s/audio/bgm_%d.wav", s_ModsDir, bgmId);
        if (fileSize(path, NULL) == 0) return loadWav(path, loop);
        snprintf(path, sizeof(path), "%s/audio/bgm/%d.wav", s_ModsDir, bgmId);
        if (fileSize(path, NULL) == 0) return loadWav(path, loop);
        snprintf(path, sizeof(path), "%s/audio/track_%d.wav", s_ModsDir, bgmId);
        if (fileSize(path, NULL) == 0) return loadWav(path, loop);
        snprintf(path, sizeof(path), "%s/audio/bgm_%d.pcm", s_ModsDir, bgmId);
        if (fileSize(path, NULL) == 0) return loadPcm(path, loop);
    }
    if (sector != 0) {
        wavFormats[n++] = "%s/audio/sector_%X.wav";
        wavFormats[n++] = "%s/audio/sector_%x.wav";
        wavFormats[n++] = "%s/audio/voice_%X.wav";
        wavFormats[n++] = "%s/audio/voice_%x.wav";
        wavFormats[n++] = "%s/audio/stream_%X.wav";
        wavFormats[n++] = "%s/audio/%X.wav";
        wavFormats[n++] = "%s/audio/%u.wav";
        for (int i = 0; i < n; i++) {
            snprintf(path, sizeof(path), wavFormats[i], s_ModsDir, sector);
            if (fileSize(path, NULL) == 0) {
                return loadWav(path, loop);
            }
        }
        snprintf(path, sizeof(path), "%s/audio/sector_%X.pcm", s_ModsDir, sector);
        if (fileSize(path, NULL) == 0) {
            return loadPcm(path, loop);
        }
    }
    return NULL;
}

u32 ffxModAudioRead(FfxModAudioStream *stream, s16 *out, u32 frames)
{
    u32 i;

    if (!stream || stream->ended || !frames) {
        return 0;
    }
    for (i = 0; i < frames; i++) {
        u32 idx = (u32)(stream->posFixed >> 32);
        u32 frac = (u32)((stream->posFixed >> 16) & 0xFFFFu);
        u32 nextIdx;

        if (idx >= stream->loopEnd) {
            if (stream->loop) {
                u32 span = stream->loopEnd - stream->loopStart;
                idx = stream->loopStart + ((idx - stream->loopStart) % span);
                stream->posFixed = ((u64)idx << 32) | (stream->posFixed & 0xFFFFFFFFull);
            } else {
                stream->ended = 1;
                break;
            }
        }
        nextIdx = idx + 1;
        if (nextIdx >= stream->loopEnd) {
            nextIdx = stream->loop ? stream->loopStart : idx;
        }
        if (frac == 0) {
            out[i * 2 + 0] = stream->samples[idx * 2 + 0];
            out[i * 2 + 1] = stream->samples[idx * 2 + 1];
        } else {
            s32 l0 = stream->samples[idx * 2 + 0], l1 = stream->samples[nextIdx * 2 + 0];
            s32 r0 = stream->samples[idx * 2 + 1], r1 = stream->samples[nextIdx * 2 + 1];
            out[i * 2 + 0] = (s16)(l0 + (((l1 - l0) * (s32)frac) >> 16));
            out[i * 2 + 1] = (s16)(r0 + (((r1 - r0) * (s32)frac) >> 16));
        }
        stream->posFixed += stream->stepFixed;
        if ((u32)(stream->posFixed >> 32) >= stream->loopEnd) {
            if (stream->loop) {
                u32 span = stream->loopEnd - stream->loopStart;
                u32 cur = (u32)(stream->posFixed >> 32);
                cur = stream->loopStart + ((cur - stream->loopStart) % span);
                stream->posFixed = ((u64)cur << 32) | (stream->posFixed & 0xFFFFFFFFull);
            } else {
                stream->ended = 1;
                return i + 1;
            }
        }
    }
    return i;
}

int ffxModAudioEnded(const FfxModAudioStream *stream)
{
    return !stream || stream->ended;
}

void ffxModAudioClose(FfxModAudioStream *stream)
{
    if (stream) {
        free(stream->samples);
        free(stream);
    }
}

/* ---- Disc file replacement (mods/disc/) ---- */

/* Normalizes "cdrom0:\FOO\BAR.BIN;1" -> "FOO/BAR.BIN" (rejects ".." traversal). */
static int normalizeDiscPath(const char *discPath, char *rel, size_t relSize)
{
    const char *p = strchr(discPath, ':');
    size_t out = 0;

    p = p ? p + 1 : discPath;
    while (*p == '/' || *p == '\\') {
        p++;
    }
    for (; *p && *p != ';'; p++) {
        char c = (*p == '\\') ? '/' : *p;
        if (out + 1 >= relSize) {
            return -1;
        }
        if (c == '.' && p[1] == '.') {
            return -1;
        }
        rel[out++] = c;
    }
    rel[out] = '\0';
    return out > 0 ? 0 : -1;
}

int ffxModDiscFind(const char *discPath, char *outPath, size_t outPathSize, u32 *outSize)
{
    char rel[MOD_PATH_MAX], lower[MOD_PATH_MAX];
    char candidate[MOD_PATH_MAX];
    size_t i;

    if (!s_Enabled || !discPath || normalizeDiscPath(discPath, rel, sizeof(rel)) != 0) {
        return -1;
    }
    snprintf(candidate, sizeof(candidate), "%s/disc/%s", s_ModsDir, rel);
    if (fileSize(candidate, outSize) == 0) {
        if (outPath && outPathSize) {
            snprintf(outPath, outPathSize, "%s", candidate);
        }
        return 0;
    }
    for (i = 0; rel[i] && i + 1 < sizeof(lower); i++) {
        lower[i] = (char)tolower((u8)rel[i]);
    }
    lower[i] = '\0';
    snprintf(candidate, sizeof(candidate), "%s/disc/%s", s_ModsDir, lower);
    if (fileSize(candidate, outSize) == 0) {
        if (outPath && outPathSize) {
            snprintf(outPath, outPathSize, "%s", candidate);
        }
        return 0;
    }
    return -1;
}

u32 ffxModDiscVirtualSector(const char *discPath, u32 *outSize)
{
    char hostPath[MOD_PATH_MAX];
    u32 size = 0;

    if (ffxModDiscFind(discPath, hostPath, sizeof(hostPath), &size) != 0) {
        return 0;
    }
    for (u32 i = 0; i < s_VirtualCount; i++) {
        if (strcmp(s_Virtual[i].path, hostPath) == 0) {
            s_Virtual[i].size = size;
            if (outSize) *outSize = size;
            return s_Virtual[i].startSector;
        }
    }
    if (s_VirtualCount >= VIRTUAL_MAX_FILES) {
        return 0;
    }
    {
        VirtualFile *vf = &s_Virtual[s_VirtualCount];
        snprintf(vf->path, sizeof(vf->path), "%s", hostPath);
        vf->startSector = VIRTUAL_SECTOR_BASE + s_VirtualCount * VIRTUAL_SLOT_STRIDE;
        vf->size = size;
        s_VirtualCount++;
        if (outSize) *outSize = size;
        return vf->startSector;
    }
}

static int readHostFileSectors(const char *path, u32 sectorOffset, u32 count, void *buffer)
{
    FILE *f = fopen(path, "rb");
    size_t want = (size_t)count * MOD_SECTOR_SIZE;
    size_t got;

    if (!f) {
        return -1;
    }
    memset(buffer, 0, want);
    if (fseek(f, (long)((unsigned long long)sectorOffset * MOD_SECTOR_SIZE), SEEK_SET) != 0) {
        fclose(f);
        return -1;
    }
    got = fread(buffer, 1, want, f);
    fclose(f);
    return got > 0 || sectorOffset == 0 ? 1 : -1;
}

int ffxModDiscReadSectors(u32 sector, u32 count, void *buffer)
{
    char path[MOD_PATH_MAX];

    if (!s_Enabled || !count) {
        return 0;
    }
    if (sector >= VIRTUAL_SECTOR_BASE) {
        u32 idx = (sector - VIRTUAL_SECTOR_BASE) / VIRTUAL_SLOT_STRIDE;
        u32 off = (sector - VIRTUAL_SECTOR_BASE) % VIRTUAL_SLOT_STRIDE;

        if (idx < s_VirtualCount) {
            return readHostFileSectors(s_Virtual[idx].path, off, count, buffer);
        }
        return -1;
    }
    /* Optional raw sector patch: mods/disc/sector_<HEX>.bin */
    snprintf(path, sizeof(path), "%s/disc/sector_%X.bin", s_ModsDir, sector);
    if (fileSize(path, NULL) == 0) {
        return readHostFileSectors(path, 0, count, buffer);
    }
    return 0;
}
