/* Fills the variables of the game from the original executable. See docs/DATA.md. */
#include "ee_tables.h"
#include "region.h"
#include "file_source.h"
#include "ee_hw.h"
#include "vu0_math.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

enum { FILE_BASE = 0xFF000, DATA_START = 0x300500, DATA_END = 0x57CB0C, BSS_END = 0x7953E8 }; /* PAL layout */

/* Storage of the scratchpad and of the hardware registers and VU memories that the program can address */
#ifdef _WIN32
unsigned char ffxDevkitStorage[FFX_DEVKIT_SIZE + 0x3FFF];
unsigned char ffxScratchStorage[2 * FFX_SCRATCHPAD_SIZE - 1];
#else
_Alignas(0x4000) unsigned char ffxDevkit[FFX_DEVKIT_SIZE];
_Alignas(0x4000) unsigned char ffxScratchpad[FFX_SCRATCHPAD_SIZE];
#endif
_Alignas(64) unsigned char ffxRegisters[FFX_REGISTERS_SIZE];
Vu0Vec vu0_data_mem[256];      /* shared by VIF0, VU0 helpers and direct EE access */
unsigned char *ffxShadowMem;

unsigned char *ffxShadowEnsure(void)
{
    if (!ffxShadowMem) {
        ffxShadowMem = (unsigned char *)calloc(1, FFX_SHADOW_SIZE);
    }
    return ffxShadowMem;
}

/* Offset in an array of `count` elements of a type, from one layout to the other; -1 if there is no member. */
static long long convertOffset(u32 type, u32 count, u32 offset, int toHost)
{
    const FfxType *t = &ffxTypes[type];
    u32 from = toHost ? t->ee : t->host, to = toHost ? t->host : t->ee;
    u32 index = offset / from, inside = offset % from, i;

    if (index >= count) {
        return -1;
    }
    if (type <= FFX_ADDRESS || inside == 0) {
        return (long long)index * to + inside;
    }
    for (i = t->field; i < t->field + t->fields; i++) {
        const FfxField *f = &ffxFields[i];
        u32 start = toHost ? f->ee : f->host;
        u32 size = f->count * (toHost ? ffxTypes[f->type].ee : ffxTypes[f->type].host);

        if (inside >= start && inside < start + size) {
            long long r = convertOffset(f->type, f->count, inside - start, toHost);

            return r < 0 ? r : (long long)index * to + (toHost ? f->host : f->ee) + r;
        }
    }
    return -1;
}

static const FfxObject *findObject(u32 key, int byHost)
{
    u32 low = 0, high = ffxObjectCount;

    while (low < high) {      /* both columns ascend */
        u32 middle = (low + high) / 2;

        if ((byHost ? ffxObjectTable[middle].host : ffxObjectTable[middle].ee) <= key) {
            low = middle + 1;
        } else {
            high = middle;
        }
    }
    return low ? &ffxObjectTable[low - 1] : 0;
}

/* Functions by both addresses. Each table is small enough to be built again when an effect overlay comes into memory. */
enum { FUNCTIONS = 1 << 15, CODE = 0x100000, CODE_END = 0x300000 };
static const FfxFunction *s_ByHost[FUNCTIONS];                  /* open hash table */
static const FfxFunction *s_ByAddress[(CODE_END - CODE) / 4];
static int s_FunctionsReady;

static const FfxFunction **functionSlot(const void *host)
{
    u32 i = (u32)(((unsigned long long)(uptr)host >> 2) * 0x9E3779B97F4A7C15ull >> 49);

    while (s_ByHost[i] && (const void *)(uptr)s_ByHost[i]->host != host) {
        i = (i + 1) % FUNCTIONS;
    }
    return &s_ByHost[i];
}

void ffxAddFunctions(const FfxFunction *functions, u32 count)
{
    u32 i;

    for (i = 0; i < count; i++) {
        const FfxFunction **slot = functionSlot((const void *)(uptr)functions[i].host);
        u32 at = functions[i].ee - CODE;

        if (!*slot) {
            *slot = &functions[i];
        }
        if (at < CODE_END - CODE && !(at & 3) && !s_ByAddress[at / 4]) {
            s_ByAddress[at / 4] = &functions[i];
        }
    }
}

void ffxResetFunctions(void)
{
    s_FunctionsReady = 1;
    memset(s_ByHost, 0, sizeof(s_ByHost));
    ffxAddFunctions(ffxFunctions, ffxFunctionCount);
}

static const FfxFunction *findFunction(u32 address)
{
    if (!s_FunctionsReady) {
        ffxResetFunctions();
    }
    return address - CODE < CODE_END - CODE && !(address & 3) ? s_ByAddress[(address - CODE) / 4] : 0;
}

void *ffxHostAddress(u32 address)
{
    static u32 s_ObjStart, s_ObjEnd;
    const FfxObject *o;
    const FfxFunction *f;

    if (address < CODE_END) {
        f = findFunction(address);
        return f ? (void *)(uptr)f->host : address ? ffxImage + address : 0;
    }
    if (!s_ObjEnd && ffxObjectCount) {
        const FfxObject *last = &ffxObjectTable[ffxObjectCount - 1];
        s_ObjStart = ffxObjectTable[0].ee;
        s_ObjEnd = last->ee + last->count * ffxTypes[last->type].ee;
    }
    if (address >= s_ObjEnd && address < FFX_IMAGE_SIZE) {
        return ffxImage + address;
    }
    if (address >= s_ObjStart && address < s_ObjEnd) {
        o = findObject(address, 0);
        if (o && address - o->ee < o->count * ffxTypes[o->type].ee) {
            long long offset = convertOffset(o->type, o->count, address - o->ee, 1);

            if (offset < 0) {
                fprintf(stderr, "ffx: address 0x%X is in no member of the object at 0x%X\n", address, o->ee);
                abort();
            }
            return ffxObjects + o->host + offset;
        }
    }
    if (address - FFX_IMAGE_SIZE < FFX_DEVKIT_SIZE) {
        return ffxDevkit + (address - FFX_IMAGE_SIZE);
    }
    if (ffxShadowMem && address - FFX_SHADOW_BASE < FFX_SHADOW_SIZE) {
        return ffxShadowMem + (address - FFX_SHADOW_BASE);
    }
    if (address - FFX_SCRATCHPAD < FFX_SCRATCHPAD_SIZE) {
        return ffxScratchpad + (address - FFX_SCRATCHPAD);
    }
    if (ffxRegister(address)) {
        return ffxRegister(address);
    }
    return address < FFX_IMAGE_SIZE ? ffxImage + address : (void *)(uptr)address;
}

/* 0x1000xxxx: timers, IPU, GIF, VIF, DMA; 0x1100xxxx: VU memories; 0x1200xxxx: GS */
void *ffxRegister(u32 address)
{
    u32 block = (address >> 16) - 0x1000;

    if (address - 0x11004000u < sizeof(vu0_data_mem)) {
        return (u8 *)vu0_data_mem + (address - 0x11004000u);
    }
    return block <= 0x200 && !(block & 0xFF) ? ffxRegisters + ((block >> 8) << 16) + (address & 0xFFFF) : 0;
}

int ffxFindEeAddress(const void *pointer, u32 *address)
{
    uptr p = (uptr)pointer;

    if (p - (uptr)ffxImage < FFX_IMAGE_SIZE) {
        *address = (u32)(p - (uptr)ffxImage);
        return 1;
    }
    if (p - (uptr)ffxDevkit < FFX_DEVKIT_SIZE) {
        *address = (u32)(p - (uptr)ffxDevkit) + FFX_IMAGE_SIZE;
        return 1;
    }
    if (ffxShadowMem && p - (uptr)ffxShadowMem < FFX_SHADOW_SIZE) {
        *address = FFX_SHADOW_BASE + (u32)(p - (uptr)ffxShadowMem);
        return 1;
    }
    if (p - (uptr)ffxScratchpad < FFX_SCRATCHPAD_SIZE) {
        *address = (u32)(p - (uptr)ffxScratchpad) + FFX_SCRATCHPAD;
        return 1;
    }
    if (p - (uptr)vu0_data_mem < sizeof(vu0_data_mem)) {
        *address = 0x11004000u + (u32)(p - (uptr)vu0_data_mem);
        return 1;
    }
    if (p - (uptr)ffxRegisters < FFX_REGISTERS_SIZE) {
        u32 at = (u32)(p - (uptr)ffxRegisters);

        *address = 0x10000000 + ((at >> 16) << 24) + (at & 0xFFFF);
        return 1;
    }
    if (p - (uptr)ffxObjects < ffxObjectBytes) {
        u32 at = (u32)(p - (uptr)ffxObjects);
        const FfxObject *o = findObject(at, 1);
        long long offset = convertOffset(o->type, o->count, at - o->host, 0);

        if (offset >= 0) {
            *address = o->ee + (u32)offset;
            return 1;
        }
    }
    if (!s_FunctionsReady) {
        ffxResetFunctions();
    }
    if (*functionSlot(pointer)) {
        *address = (*functionSlot(pointer))->ee;
        return 1;
    }
    if (p - (uptr)ffxScratchpad == FFX_SCRATCHPAD_SIZE) {      /* its end. Another object may begin there, so this comes last */
        *address = FFX_SCRATCHPAD + FFX_SCRATCHPAD_SIZE;
        return 1;
    }
    *address = (u32)p;
    return p >> 32 == 0;
}

u32 ffxEeAddress(const void *pointer)
{
    u32 address;

    if (!ffxFindEeAddress(pointer, &address)) {
        fprintf(stderr, "ffx: %p has no 32-bit address\n", pointer);
        abort();
    }
    return address;
}

static void convert(u8 *host, const u8 *ee, u32 type, u32 count)
{
    const FfxType *t = &ffxTypes[type];
    u32 i, j;

    if (type == FFX_BYTES) {
        memcpy(host, ee, count);
        return;
    }
    for (i = 0; i < count; i++, host += t->host, ee += t->ee) {
        if (type == FFX_ADDRESS) {
            u32 word;
            void *p;

            memcpy(&word, ee, 4);
            /* a small value is a number that the code keeps in a pointer or in a union with one */
            p = word < 0x100000 ? (void *)(uptr)word : ffxHostAddress(word);
            memcpy(host, &p, sizeof(p));
        } else {
            for (j = t->field; j < t->field + t->fields; j++) {
                convert(host + ffxFields[j].host, ee + ffxFields[j].ee, ffxFields[j].type, ffxFields[j].count);
            }
        }
    }
}

/* Like ffxHostAddress, but returns 0 instead of aborting when a non-PAL pointer lands in PAL padding. */
static void *hostAddressSafe(u32 address)
{
    const FfxObject *o = findObject(address, 0);
    const FfxFunction *f;

    if (address < CODE_END) {
        f = findFunction(address);
        return f ? (void *)(uptr)f->host : address ? ffxImage + address : 0;
    }
    if (o && address - o->ee < o->count * ffxTypes[o->type].ee) {
        long long offset = convertOffset(o->type, o->count, address - o->ee, 1);

        return offset >= 0 ? ffxObjects + o->host + offset : 0;
    }
    if (address - FFX_IMAGE_SIZE < FFX_DEVKIT_SIZE) {
        return ffxDevkit + (address - FFX_IMAGE_SIZE);
    }
    if (ffxShadowMem && address - FFX_SHADOW_BASE < FFX_SHADOW_SIZE) {
        return ffxShadowMem + (address - FFX_SHADOW_BASE);
    }
    if (address - FFX_SCRATCHPAD < FFX_SCRATCHPAD_SIZE) {
        return ffxScratchpad + (address - FFX_SCRATCHPAD);
    }
    if (ffxRegister(address)) {
        return ffxRegister(address);
    }
    return address < FFX_IMAGE_SIZE ? ffxImage + address : (void *)(uptr)address;
}

static void convertRegion(const FfxRegion *r, u8 *host, const u8 *ee, u32 type, u32 count)
{
    const FfxType *t = &ffxTypes[type];
    u32 i, j;

    if (type == FFX_BYTES) {
        memcpy(host, ee, count);
        return;
    }
    for (i = 0; i < count; i++, host += t->host, ee += t->ee) {
        if (type == FFX_ADDRESS) {
            u32 word;
            void *p;

            memcpy(&word, ee, 4);
            if (word < 0x100000) {
                p = (void *)(uptr)word;
            } else if (word < r->textEnd) {
                u32 palFn = ffxRegionTargetFuncToPal(r, word);

                p = palFn ? hostAddressSafe(palFn) : 0;
            } else if (word >= r->dataStart && word < r->bssEnd) {
                p = hostAddressSafe(ffxRegionTargetToPal(r, word));
            } else {
                p = hostAddressSafe(word);
            }
            memcpy(host, &p, sizeof(p));
        } else {
            for (j = t->field; j < t->field + t->fields; j++) {
                convertRegion(r, host + ffxFields[j].host, ee + ffxFields[j].ee, ffxFields[j].type, ffxFields[j].count);
            }
        }
    }
}

static void copyRegionBytes(const FfxRegion *r, const u8 *data, unsigned long long size, u32 palFrom, u32 palTo)
{
    const FfxRegionLayout *layout = r->layout;
    u32 i;

    for (i = 0; i < layout->dataRunCount && palFrom < palTo; i++) {
        const FfxRegionDelta *run = &layout->dataRuns[i];
        u32 segStart, segEnd, targetStart, len;

        if (run->palEnd <= palFrom) {
            continue;
        }
        if (run->palStart >= palTo) {
            break;
        }
        segStart = palFrom > run->palStart ? palFrom : run->palStart;
        segEnd = palTo < run->palEnd ? palTo : run->palEnd;
        targetStart = (u32)((s32)segStart + run->delta);
        len = segEnd - segStart;
        if (targetStart >= r->dataStart && targetStart < r->dataEnd) {
            u32 avail = r->dataEnd - targetStart;
            u32 fileOff = targetStart - r->fileBase;

            if (len > avail) {
                len = avail;
            }
            if ((unsigned long long)fileOff + len <= size) {
                memcpy(ffxImage + segStart, data + fileOff, len);
                ffxExecutableData(ffxImage + segStart, len, fileOff);
            }
        }
        palFrom = segEnd;
    }
}

const char *ffxLoadExecutable(const void *file, unsigned long long size)
{
    const u8 *data = file;
    const FfxRegion *region;
    u8 digest[32];
    u32 at = DATA_START, i;

    ffxSha256(data, size, digest);
    region = ffxRegionBySha256(digest);
    if (!region) {
        return "unrecognized executable: expected PAL (SCES_504.90), USA (SLUS_203.12), "
               "Japan (SLPS_250.50), Japan International (SLPS_250.88), or Korea International (SLPM_675.13)";
    }
    ffxRegionSet(region);
    memset(ffxImage + DATA_START, 0, BSS_END - DATA_START);
    memset(ffxObjects, 0, ffxObjectBytes);
    if (region->id == FFX_REGION_PAL) {
        for (i = 0; i <= ffxObjectCount; i++) {
            const FfxObject *o = &ffxObjectTable[i];
            u32 start = i < ffxObjectCount && o->ee < DATA_END ? o->ee : DATA_END;

            if (start > at) {      /* the space between converted objects */
                memcpy(ffxImage + at, data + at - FILE_BASE, start - at);
                ffxExecutableData(ffxImage + at, start - at, at - FILE_BASE);
            }
            if (start == DATA_END) {
                break;
            }
            convert(ffxObjects + o->host, data + o->ee - FILE_BASE, o->type, o->count);
            at = o->ee + o->count * ffxTypes[o->type].ee;
        }
    } else {
        for (i = 0; i <= ffxObjectCount; i++) {
            const FfxObject *o = &ffxObjectTable[i];
            u32 start = i < ffxObjectCount && o->ee < DATA_END ? o->ee : DATA_END;

            if (start > at) {
                copyRegionBytes(region, data, size, at, start);
            }
            if (start == DATA_END) {
                break;
            }
            {
                u32 objBytes = o->count * ffxTypes[o->type].ee;

                /* Assemble object bytes across delta-run boundaries (e.g. btl on USA/JP,
                 * D_00325F10 on JP) before converting to host layout. */
                copyRegionBytes(region, data, size, o->ee, o->ee + objBytes);
                convertRegion(region, ffxObjects + o->host, ffxImage + o->ee, o->type, o->count);
                memset(ffxImage + o->ee, 0, objBytes);
                at = o->ee + objBytes;
            }
        }
        /* Relocate raw 32-bit EE_GET function-pointer tables that live in ffxImage
         * (g_pppPropOps, g_pppPropOpsFull, g_OpusCallbacks) from target-region addresses
         * back to PAL addresses so ffxHostAddress() resolves them via s_ByAddress. */
        {
            static const u32 rawFuncTables[][2] = {
                { 0x36F210u, 0x3708B8u }, /* g_pppPropOps */
                { 0x370918u, 0x373010u }, /* g_pppPropOpsFull */
                { 0x3737A0u, 0x373820u }, /* g_OpusCallbacks */
            };
            u32 t, a;

            for (t = 0; t < sizeof(rawFuncTables) / sizeof(rawFuncTables[0]); t++) {
                for (a = rawFuncTables[t][0]; a < rawFuncTables[t][1]; a += 4) {
                    u32 word;

                    memcpy(&word, ffxImage + a, 4);
                    if (word >= CODE && word < region->textEnd) {
                        u32 palFn = ffxRegionTargetFuncToPal(region, word);

                        if (palFn) {
                            memcpy(ffxImage + a, &palFn, 4);
                        }
                    } else if (t == 2 && word >= region->dataStart && word < region->bssEnd) {
                        u32 palAddr = ffxRegionTargetToPal(region, word);

                        if (palAddr) {
                            memcpy(ffxImage + a, &palAddr, 4);
                        }
                    }
                }
            }
            /* Also relocate g_AbmapPppProps (stored as FFX_BYTES in ffxObjects at 0x17ae0, 1280 bytes). */
            {
                const FfxObject *abmap = findObject(0x3271C0u, 0);

                if (abmap && abmap->ee == 0x3271C0u && abmap->type == FFX_BYTES) {
                    for (a = 0; a < abmap->count; a += 4) {
                        u32 word;

                        memcpy(&word, ffxObjects + abmap->host + a, 4);
                        if (word >= CODE && word < region->textEnd) {
                            u32 palFn = ffxRegionTargetFuncToPal(region, word);

                            if (palFn) {
                                memcpy(ffxObjects + abmap->host + a, &palFn, 4);
                            }
                        }
                    }
                }
            }
            /* Relocate g_OpusPools (2 EE_PTR words stored as FFX_BYTES at 0x54d5e8). */
            {
                const FfxObject *pools = findObject(0x54d5e8u, 0);

                if (pools && pools->ee == 0x54d5e8u && pools->type == FFX_BYTES) {
                    for (a = 0; a + 4 <= pools->count; a += 4) {
                        u32 word;

                        memcpy(&word, ffxObjects + pools->host + a, 4);
                        if (word >= region->dataStart && word < region->bssEnd) {
                            u32 palAddr = ffxRegionTargetToPal(region, word);

                            if (palAddr) {
                                memcpy(ffxObjects + pools->host + a, &palAddr, 4);
                            }
                        }
                    }
                }
            }
        }
    }
    return 0;
}

const char *ffxLoadExecutableFile(const char *path)
{
    FILE *f = fopen(path, "rb");
    const char *error = "cannot read the executable";
    long size;
    void *data;

    if (!f) {
        return error;
    }
    if (fseek(f, 0, SEEK_END) == 0 && (size = ftell(f)) > 0 && (data = malloc(size)) != 0) {
        rewind(f);
        if (fread(data, 1, size, f) == (size_t)size) {
            error = ffxLoadExecutable(data, size);
        }
        free(data);
    }
    fclose(f);
    return error;
}
