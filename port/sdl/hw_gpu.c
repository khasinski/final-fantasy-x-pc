/* The renderer "hw": native cross-platform hardware GPU renderer via SDL3 GPU
 * (Metal on macOS Apple Silicon, Vulkan on Linux arm64/x86-64, D3D12/Vulkan on Windows x86-64).
 *
 * Uses true hardware triangle rasterization, hardware D32_FLOAT depth buffering, hardware
 * alpha blending, hardware bilinear + anisotropic texture samplers, and direct SDL_GPUTexture
 * render targets, feeding directly into the shared post-processing and presentation pipeline. */
#include "sdl.h"
#include "mods.h"
#include "ffx_features.h"
#include "../graphics/gs.h"
#include "../graphics/texture.h"
#include "../graphics/shaders/generated/hw_vert.hlsl.h"
#include "../graphics/shaders/generated/hw_vert.msl.h"
#include "../graphics/shaders/generated/hw_vert.spv.h"
#include "../graphics/shaders/generated/hw_vert_3d.hlsl.h"
#include "../graphics/shaders/generated/hw_vert_3d.msl.h"
#include "../graphics/shaders/generated/hw_vert_3d.spv.h"
#include "../graphics/shaders/generated/hw_frag.hlsl.h"
#include "../graphics/shaders/generated/hw_frag.msl.h"
#include "../graphics/shaders/generated/hw_frag.spv.h"
#include "../graphics/shaders/generated/hw_frag_opaque.hlsl.h"
#include "../graphics/shaders/generated/hw_frag_opaque.msl.h"
#include "../graphics/shaders/generated/hw_frag_opaque.spv.h"
#include "../graphics/shaders/generated/fullscreen.hlsl.h"
#include "../graphics/shaders/generated/fullscreen.msl.h"
#include "../graphics/shaders/generated/fullscreen.spv.h"
#include "../graphics/shaders/generated/depth_copy.hlsl.h"
#include "../graphics/shaders/generated/depth_copy.msl.h"
#include "../graphics/shaders/generated/depth_copy.spv.h"
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* ---- vertex and draw call structures ---- */

typedef struct HwVertex {
    float x, y, z, q;       /* screen-space pixels, z in [0,1], perspective Q (1.0 for fixed UV) */
    float u, v, fog, pad;   /* texel coords * q, fog in [0,1] */
    u32 rgba;               /* packed R8G8B8A8 (PS2 0..255) */
} HwVertex;

typedef struct HwDrawCall {
    u32 firstVert, vertCount;
    u32 fbp, fbw, fpsm, zbp, zpsm;
    int scX0, scY0, scX1, scY1;
    u32 pipeKey;
    u32 gsFlags;
    u32 fragFlagsY;         /* tfx | (ate<<2) | (atst<<3) | (afail<<6) | (aref<<8) | (alphaMode<<16) */
    u32 fragFlagsZ;         /* wms | (wmt<<2) | see rtTextureFlags */
    u32 fogcol;
    float fixAlpha;
    float texW, texH;
    float minu, maxu, minv, maxv;
    u8 samplerIdx;          /* bit 0: magLin, bit 1: minLin, bit 2: repeatU, bit 3: repeatV, bit 4: allowAniso */
    u8 isFeedback;
    u8 texIsRt;
    u8 is3d;
    u8 isDepthClear;        /* 1: mid-frame CPU/GIF write to depth buffer (e.g. op_zbuf_fill); fixAlpha holds clear depth.
                             * 2: the same for a frame buffer; fogcol holds its colour as RGBA8 */
    u8 isOver;              /* a texture drawn with alpha above 128, see hwRecord */
    u32 texRtFbp;
    u32 texCacheSlot;       /* index into s_TexCache, or ~0u for white/RT */
    u32 uniform3dIdx;       /* index into s_Uniforms3d when is3d != 0 */
} HwDrawCall;

typedef struct HwUniform3d {
    float mvp[16];
    float envMat[16];
    float ofxPx, ofyPx, invZMax, fog0;
    float fog1, envEnabled, colorAnimWeight, pad2;
    float tint[4];
    float bias[4];
} HwUniform3d;

/* ---- dynamic arrays ---- */

static HwVertex *s_Verts;
static u32 s_VertCount, s_VertRoom;
static HwDrawCall *s_Draws;
static u32 s_DrawCount, s_DrawRoom;
static u32 s_FbTiles[32]; /* 32x32 grid of 16x16px tiles written by current isFeedback draw */

static int fbTileMask(float lo, float hi, int maxT, u32 *maskOut, int *t0Out, int *t1Out)
{
    int a = (int)floorf(lo) >> 4;
    int b = (int)floorf(hi) >> 4;
    if (b < 0 || a > maxT) {
        return 0;
    }
    if (a < 0) a = 0;
    if (b > maxT) b = maxT;
    u32 m = (b - a >= 31) ? 0xFFFFFFFFu : (((1u << (b - a + 1)) - 1u) << a);
    *maskOut = m;
    *t0Out = a;
    *t1Out = b;
    return 1;
}
static HwUniform3d *s_Uniforms3d;
static u32 s_Uniform3dCount, s_Uniform3dRoom;

/* ---- static 3D map GPU vertex buffer & mesh cache ---- */
enum { STATIC_VB_CAP = 1048576, STATIC_MESH_CAP = 16384, STATIC_MESH_MASK = STATIC_MESH_CAP - 1 };

typedef struct HwStaticMesh {
    u64 key;
    u32 firstVert;
    u32 vertCount;
    u8 valid;
} HwStaticMesh;

typedef struct HwPendingStatic {
    u32 dstFirstVert;
    u32 srcFirstVert;
    u32 vertCount;
} HwPendingStatic;

static HwStaticMesh s_StaticMeshes[STATIC_MESH_CAP];
static u32 s_StaticVertCursor, s_StaticMeshCount;
static u8 s_StaticFull; /* no place for a mesh: empty the cache after this frame */
static HwMapVertex *s_StaticStaging;
static u32 s_StaticStagingCount, s_StaticStagingRoom;
static HwPendingStatic *s_PendingStatic;
static u32 s_PendingStaticCount, s_PendingStaticRoom;
static SDL_GPUBuffer *s_StaticVb;
static SDL_GPUTransferBuffer *s_StaticTransfer;
static u32 s_StaticTransferSize;

static void *growArray(void *ptr, u32 *room, u32 need, size_t elemSize);

static u32 findOrAllocStaticMesh(u64 key, const HwMapVertex *verts, u32 vertCount)
{
    u32 h = (u32)(key ^ (key >> 32)) & STATIC_MESH_MASK;
    HwStaticMesh *place = NULL;
    for (u32 probe = 0; probe < 32; probe++) {
        HwStaticMesh *e = &s_StaticMeshes[(h + probe) & STATIC_MESH_MASK];
        if (!e->valid) {
            place = e;
            break;
        }
        if (e->key == key && e->vertCount == vertCount) {
            return e->firstVert;
        }
    }
    if (s_StaticVertCursor + vertCount > STATIC_VB_CAP) {
        s_StaticFull = 1;
        return ~0u;
    }

    u32 dstFirst = s_StaticVertCursor;
    s_StaticVertCursor += vertCount;
    if (place) {
        *place = (HwStaticMesh){ .key = key, .firstVert = dstFirst, .vertCount = vertCount, .valid = 1 };
        s_StaticMeshCount++;
    } else {
        s_StaticFull = 1; /* draw it all the same, only without remembering it */
    }

    s_StaticStaging = growArray(s_StaticStaging, &s_StaticStagingRoom, s_StaticStagingCount + vertCount, sizeof(*s_StaticStaging));
    u32 srcFirst = s_StaticStagingCount;
    memcpy(s_StaticStaging + srcFirst, verts, (size_t)vertCount * sizeof(HwMapVertex));
    s_StaticStagingCount += vertCount;

    s_PendingStatic = growArray(s_PendingStatic, &s_PendingStaticRoom, s_PendingStaticCount + 1, sizeof(*s_PendingStatic));
    s_PendingStatic[s_PendingStaticCount++] = (HwPendingStatic){ dstFirst, srcFirst, vertCount };
    return dstFirst;
}

/* Staging buffer for newly decoded RGBA8 textures waiting for main-thread GPU upload */
typedef struct HwPendingTex {
    u32 slot;
    u32 width, height;
    u32 byteOffset;
} HwPendingTex;

static u8 *s_TexStaging;
static u32 s_TexStagingSize, s_TexStagingRoom;
static HwPendingTex *s_PendingTex;
static u32 s_PendingTexCount, s_PendingTexRoom;

static void *growArray(void *ptr, u32 *room, u32 need, size_t elemSize)
{
    if (need <= *room) {
        return ptr;
    }
    u32 next = *room ? *room * 2 : 1024;
    while (next < need) {
        next *= 2;
    }
    void *p = realloc(ptr, (size_t)next * elemSize);
    if (!p) {
        ffxFatal("hw: out of memory");
    }
    *room = next;
    return p;
}

/* ---- texture cache (CPU key lookup + GPU SDL_GPUTexture) ---- */

enum { TEX_CACHE_SIZE = 4096, TEX_HASH_SIZE = 16384, TEX_HASH_MASK = TEX_HASH_SIZE - 1 };
enum {
    RT_IDLE_FRAMES = 180,
    DEPTH_IDLE_FRAMES = 60,
    SCRATCH_IDLE_FRAMES = 120,
    TEX_VRAM_BUDGET = 128u * 1024u * 1024u
};

typedef struct HwTexEntry {
    u64 key;
    u32 width, height;
    u32 lastUsed;
    SDL_GPUTexture *gpuTex;
    u64 vramBytes;
    u32 gpuW, gpuH;
    u8 gpuMipLevels;
    u8 valid;
} HwTexEntry;

static HwTexEntry s_TexCache[TEX_CACHE_SIZE];
static s16 s_TexHash[TEX_HASH_SIZE]; /* -1 = empty, else index into s_TexCache */
static int s_TexHashInited;
static u32 s_TexUseCounter;
static u32 s_GsWriteGen = 1;
static u32 s_PageGen[GS_PAGES];
static u32 s_RtGen = 1;

static void resetTexHash(void)
{
    for (u32 i = 0; i < TEX_HASH_SIZE; i++) {
        s_TexHash[i] = -1;
    }
    for (u32 i = 0; i < TEX_CACHE_SIZE; i++) {
        if (s_TexCache[i].valid) {
            u32 h = (u32)(s_TexCache[i].key ^ (s_TexCache[i].key >> 32)) & TEX_HASH_MASK;
            while (s_TexHash[h] >= 0) {
                h = (h + 1) & TEX_HASH_MASK;
            }
            s_TexHash[h] = (s16)i;
        }
    }
    s_TexHashInited = 1;
}

static u64 fnv64(const void *data, size_t len, u64 h)
{
    const u8 *p = (const u8 *)data;
    for (size_t i = 0; i < len; i++) {
        h ^= p[i];
        h *= 1099511628211ull;
    }
    return h;
}

static u64 hashPalette(const u32 *pal, u32 tpsm)
{
    if (!pal) {
        return 0;
    }
    u32 words = (tpsm == PSMT8 || tpsm == PSMT8H) ? 128 : 8;
    const u64 *p = (const u64 *)pal;
    u64 h = 14695981039346656037ull;
    for (u32 i = 0; i < words; i++) {
        h ^= p[i];
        h *= 1099511628211ull;
    }
    return h;
}

static u32 findOrAllocTexSlot(u64 key, int *hit)
{
    if (!s_TexHashInited) {
        resetTexHash();
    }
    u32 h = (u32)(key ^ (key >> 32)) & TEX_HASH_MASK;
    while (s_TexHash[h] >= 0) {
        u32 idx = (u32)s_TexHash[h];
        if (s_TexCache[idx].valid && s_TexCache[idx].key == key) {
            s_TexCache[idx].lastUsed = ++s_TexUseCounter;
            *hit = 1;
            return idx;
        }
        h = (h + 1) & TEX_HASH_MASK;
    }
    /* Miss: O(1) free slot while cache is filling, otherwise LRU */
    static u32 s_TexNextFree;
    u32 oldest = 0, oldestUse = ~0u;
    if (s_TexNextFree < TEX_CACHE_SIZE && !s_TexCache[s_TexNextFree].valid) {
        oldest = s_TexNextFree++;
    } else {
        for (u32 i = 0; i < TEX_CACHE_SIZE; i++) {
            if (!s_TexCache[i].valid) {
                oldest = i;
                break;
            }
            if (s_TexCache[i].lastUsed < oldestUse) {
                oldestUse = s_TexCache[i].lastUsed;
                oldest = i;
            }
        }
    }
    int evicted = s_TexCache[oldest].valid;
    s_TexCache[oldest].valid = 1;
    s_TexCache[oldest].key = key;
    s_TexCache[oldest].lastUsed = ++s_TexUseCounter;
    if (evicted) {
        resetTexHash();
    } else {
        s_TexHash[h] = (s16)oldest;
    }
    *hit = 0;
    return oldest;
}

static u8 *allocTexStaging(u32 slot, u32 w, u32 h)
{
    u32 bytes = w * h * 4;
    u32 aligned = (s_TexStagingSize + 15u) & ~15u;

    s_TexStaging = growArray(s_TexStaging, &s_TexStagingRoom, aligned + bytes, 1);
    s_PendingTex = growArray(s_PendingTex, &s_PendingTexRoom, s_PendingTexCount + 1, sizeof(*s_PendingTex));
    s_PendingTex[s_PendingTexCount].slot = slot;
    s_PendingTex[s_PendingTexCount].width = w;
    s_PendingTex[s_PendingTexCount].height = h;
    s_PendingTex[s_PendingTexCount].byteOffset = aligned;
    s_PendingTexCount++;
    s_TexStagingSize = aligned + bytes;
    s_TexCache[slot].width = w;
    s_TexCache[slot].height = h;
    return s_TexStaging + aligned;
}

static u32 expand16Texel(u16 c, u32 ta0, u32 ta1, int aem)
{
    u32 r = (c & 0x1Fu) << 3;
    u32 g = ((c >> 5) & 0x1Fu) << 3;
    u32 b = ((c >> 10) & 0x1Fu) << 3;
    u32 a = (c & 0x8000u) ? ta1 : (aem && c == 0 ? 0u : ta0);
    return r | (g << 8) | (b << 16) | (a << 24);
}

static void decodeLinearImage(u32 *dst, const Texture *img, const GsState *s, const u32 *pal)
{
    u32 count = img->width * img->height, i;
    u32 psm = img->format;
    int aem = (s->flags & GS_AEM) != 0;

    if (s->flags & GS_INDEXED) {
        if (psm == PSMT8 || psm == PSMT8H) {
            const u8 *src = img->pixels;
            for (i = 0; i < count; i++) {
                dst[i] = pal ? pal[src[i]] : 0xFFFFFFFFu;
            }
        } else {
            const u8 *src = img->pixels;
            for (i = 0; i < count; i++) {
                u32 idx = (i & 1u) ? (src[i >> 1] >> 4) : (src[i >> 1] & 15u);
                dst[i] = pal ? pal[idx] : 0xFFFFFFFFu;
            }
        }
    } else if ((psm & 7u) == 2u) {
        const u16 *src = (const u16 *)img->pixels;
        for (i = 0; i < count; i++) {
            dst[i] = expand16Texel(src[i], s->ta0, s->ta1, aem);
        }
    } else if (psm == PSMCT24) {
        const u32 *src = (const u32 *)img->pixels;
        for (i = 0; i < count; i++) {
            u32 c = src[i] & 0xFFFFFFu;
            u32 a = (aem && c == 0) ? 0u : s->ta0;
            dst[i] = c | (a << 24);
        }
    } else {
        memcpy(dst, img->pixels, count * 4);
    }
}

static void decodeGsMemoryTexture(u32 *dst, const GsState *s, const u32 *pal, u32 w, u32 h,
                                  u32 rx0, u32 ry0, u32 rx1, u32 ry1, const GsPages *pages)
{
    int aem = (s->flags & GS_AEM) != 0;

    textureRestore(pages);
    if (rx0 > 0 || ry0 > 0 || rx1 + 1 < w || ry1 + 1 < h) {
        memset(dst, 0, (size_t)w * h * 4);
    }
    for (u32 y = ry0; y <= ry1; y++) {
        u32 *row = dst + (size_t)y * w;
        gsReadRow(s->tpsm, s->tbp0, s->tbw0, rx0, y, rx1 - rx0 + 1, row + rx0);
        if (s->flags & GS_INDEXED) {
            for (u32 x = rx0; x <= rx1; x++) {
                row[x] = pal ? pal[row[x]] : 0xFFFFFFFFu;
            }
        } else if ((s->tpsm & 7u) == 2u) {
            for (u32 x = rx0; x <= rx1; x++) {
                row[x] = expand16Texel((u16)row[x], s->ta0, s->ta1, aem);
            }
        } else if (s->tpsm == PSMCT24) {
            for (u32 x = rx0; x <= rx1; x++) {
                row[x] |= (aem && row[x] == 0) ? 0u : s->ta0 << 24;
            }
        }
    }
    /* Pad a 4-texel clamped border around partial REGION_CLAMP sub-rects so bilinear
     * filtering near sub-rect edges never bleeds zeroed/uninitialized atlas texels. */
    if (rx0 > 0 || ry0 > 0 || rx1 + 1 < w || ry1 + 1 < h) {
        u32 px0 = rx0 > 4 ? rx0 - 4 : 0;
        u32 px1 = rx1 + 4 < w ? rx1 + 4 : w - 1;
        u32 py0 = ry0 > 4 ? ry0 - 4 : 0;
        u32 py1 = ry1 + 4 < h ? ry1 + 4 : h - 1;
        for (u32 y = ry0; y <= ry1; y++) {
            u32 *row = dst + (size_t)y * w;
            for (u32 x = px0; x < rx0; x++) row[x] = row[rx0];
            for (u32 x = rx1 + 1; x <= px1; x++) row[x] = row[rx1];
        }
        size_t spanBytes = (size_t)(px1 - px0 + 1) * 4;
        for (u32 y = py0; y < ry0; y++) {
            memcpy(dst + (size_t)y * w + px0, dst + (size_t)ry0 * w + px0, spanBytes);
        }
        for (u32 y = ry1 + 1; y <= py1; y++) {
            memcpy(dst + (size_t)y * w + px0, dst + (size_t)ry1 * w + px0, spanBytes);
        }
    }
}

/* ---- render target & depth buffer caches ---- */

enum { MAX_RTS = 128, MAX_DEPTHS = 32 };

typedef struct HwRT {
    u32 fbp, fbw;
    u32 lw, lh;             /* logical PS2 size */
    int scale;
    SDL_GPUTexture *tex;
    u64 vramBytes;
    u32 lastUsedFrame;
    u8 valid, drawn, cleared, cpuDirty, fpsm, hasAlpha;
    u32 clearColor;         /* RGBA8, for the next pass when not cleared */
} HwRT;

typedef struct HwDepth {
    u32 zbp;
    u32 lw, lh;
    int scale;
    SDL_GPUTexture *tex;
    u64 vramBytes;
    u32 lastUsedFrame;
    float clearDepth;
    u8 valid, cleared, drawn, fbw, zpsm;
} HwDepth;

typedef struct HwDepthTrack {
    u32 zbp, fbw, zpsm, lh;
    GsPages pages;
    GsPages fillPages;
    u32 fillWord;
    u8 valid, fillActive;
    u32 round;              /* the last submission that drew here: a height counts for one frame only */
} HwDepthTrack;

static HwRT s_RTs[MAX_RTS];
static HwDepth s_Depths[MAX_DEPTHS];
static HwDepthTrack s_DepthTrack[MAX_DEPTHS];

static HwDepthTrack s_ColorTrack[MAX_DEPTHS];      /* the same for frame buffers: zbp and zpsm are those of the frame */

static u32 s_SubmitRound = 1;

static void trackSurface(HwDepthTrack *table, u32 bp, u32 bw, u32 psm, const GsWindow *win)
{
    static u32 next;
    int slot = -1, freeSlot = -1;
    for (int i = 0; i < MAX_DEPTHS; i++) {
        if (table[i].valid && table[i].zbp == bp) {
            slot = i;
            break;
        }
        if (!table[i].valid && freeSlot < 0) {
            freeSlot = i;
        }
    }
    if (slot < 0) {
        slot = freeSlot >= 0 ? freeSlot : (int)(next++ % MAX_DEPTHS);
        memset(&table[slot], 0, sizeof(table[slot]));
    }
    HwDepthTrack *t = &table[slot];
    t->fillActive = 0;
    u32 lh = win->y1 > 64 ? (u32)win->y1 : 64u;
    int fresh = t->round != s_SubmitRound;
    t->round = s_SubmitRound;
    if (!t->valid || t->fbw != bw || t->zpsm != psm || lh > t->lh || (fresh && lh != t->lh)) {
        t->zbp = bp;
        t->fbw = bw;
        t->zpsm = psm;
        if (lh > t->lh || fresh) {
            t->lh = lh;
        }
        memset(&t->pages, 0, sizeof(t->pages));
        gsSurfacePages(&t->pages, t->zpsm, t->zbp, t->fbw, t->lh);
        t->valid = 1;
    }
}

static void trackSurfaces(const GsState *s, const GsWindow *win)
{
    trackSurface(s_DepthTrack, s->zbp, s->fbw, s->zpsm, win);
    trackSurface(s_ColorTrack, s->fbp, s->fbw, s->fpsm, win);
}

/* The game wrote a block of a surface. Returns 1 when that completes a fill of the whole surface with one value. */
static int trackFill(HwDepthTrack *t, const FfxBlockWrite *write)
{
    u32 page = write->block / 32;
    const u32 *words = gsMemory + write->block * 64;
    int half = (t->zpsm & 15u) == PSMCT16 || (t->zpsm & 15u) == PSMCT16S, uniform = 1;
    u32 used = (t->zpsm & 15u) == PSMCT24 ? 0x00FFFFFFu : 0xFFFFFFFFu, first = words[0] & used;

    if (!t->valid || !(t->pages.bits[page / 64] >> (page % 64) & 1u)) {
        return 0;
    }
    if (half && (first & 0xFFFFu) != first >> 16) {
        uniform = 0;
    }
    for (int k = 1; uniform && k < 64; k++) {
        uniform = (words[k] & used) == first;
    }
    if (!uniform) {
        t->fillActive = 0;
        return 0;
    }
    if (!t->fillActive) {
        t->fillActive = 1;
        t->fillWord = first;
        memset(&t->fillPages, 0, sizeof(t->fillPages));
    } else if (t->fillWord != first) {
        t->fillActive = 0;
        return 0;
    }
    t->fillPages.bits[page / 64] |= 1ull << (page % 64);
    for (int w = 0; w < GS_PAGES / 64; w++) {
        if (t->pages.bits[w] & ~t->fillPages.bits[w]) {
            return 0;
        }
    }
    t->fillActive = 0;
    return 1;
}

static HwDrawCall *appendClear(u8 kind);

static GsPages s_DrawnPages;
static GsPages s_DrawnDepthPages;
static GsPages s_CpuDirtyPages;
static GsPages s_HighWrittenPages; /* bits 24..31 were written after the last draw with alpha: textures lie there, a readback must keep them */
static u64 s_RtDrawnPageMask[GS_PAGES / 64]; /* bit (fbp/32) set immediately in hwDrawVertices for same-frame RTT */
static s16 s_PageOwner[GS_PAGES]; /* index into s_RTs[] that last drew into each GS page, or -1 */

/* VRAM accounting (bytes of live GPU textures & buffers) */
static u64 s_VramRtBytes, s_VramDepthBytes, s_VramTexBytes, s_VramBufBytes;
static u64 s_VramPeakBytes, s_VramPeakRt, s_VramPeakDepth, s_VramPeakTex, s_VramPeakBuf;
static u64 s_FeedbackBytes, s_DisplayBytes, s_BgBytes, s_ReadBytes, s_DepthReadBytes, s_VertBufBytes, s_StaticVbBytes;
static u32 s_FeedbackLastFrame, s_LastDisplayFbp = ~0u;
static volatile int s_NeedReclaim;
static SDL_GPUTexture *s_BgTex, *s_ReadTex, *s_DepthReadTex;
static SDL_GPUTexture *s_PauseSnapTex;
static u32 s_PauseSnapW, s_PauseSnapH;
static int s_PauseSnapScale;
static u64 s_PauseSnapBytes;
static volatile int s_PauseSnapValid;
static u32 s_BgW, s_BgH, s_ReadW, s_ReadH, s_DepthReadW, s_DepthReadH;
static SDL_GPUTransferBuffer *s_BgTb, *s_ReadTb;
static u32 s_BgTbSize, s_ReadRoom;
static SDL_GPUGraphicsPipeline *s_DepthCopyPipe;
static int s_DepthReadSupported;

static u64 texMipBytes(u32 w, u32 h, u32 levels)
{
    u64 total = 0;
    for (u32 l = 0; l < levels; l++) {
        total += (u64)w * (u64)h * 4ull;
        w = w > 1 ? w >> 1 : 1;
        h = h > 1 ? h >> 1 : 1;
    }
    return total;
}

static void vramTrackPeak(void)
{
    u64 total = s_VramRtBytes + s_VramDepthBytes + s_VramTexBytes + s_VramBufBytes;
    if (total > s_VramPeakBytes) {
        s_VramPeakBytes = total;
        s_VramPeakRt = s_VramRtBytes;
        s_VramPeakDepth = s_VramDepthBytes;
        s_VramPeakTex = s_VramTexBytes;
        s_VramPeakBuf = s_VramBufBytes;
    }
}

static void hwReadRtPages(SDL_GPUDevice *dev, int idx, const GsPages *rtPages, int markCpuDirty);
static void hwReclaimIdle(SDL_GPUDevice *dev, u32 rtAge, u32 depthAge, u64 texBudget, int allowReadback);

static void releaseRT(SDL_GPUDevice *dev, int idx, int readback)
{
    HwRT *rt = &s_RTs[idx];
    if (!rt->valid) {
        return;
    }
    if (readback && rt->drawn && rt->tex) {
        GsPages owned = { 0 };
        int hit = 0;
        for (u32 p = 0; p < GS_PAGES; p++) {
            if (s_PageOwner[p] == idx && ((s_DrawnPages.bits[p / 64] >> (p % 64)) & 1ull)) {
                owned.bits[p / 64] |= 1ull << (p % 64);
                hit = 1;
            }
        }
        if (hit) {
            hwReadRtPages(dev, idx, &owned, 1);
        }
    }
    for (u32 p = 0; p < GS_PAGES; p++) {
        if (s_PageOwner[p] == idx) {
            s_PageOwner[p] = -1;
        }
    }
    if (rt->tex) {
        SDL_ReleaseGPUTexture(dev, rt->tex);
        s_VramRtBytes -= rt->vramBytes;
    }
    memset(rt, 0, sizeof(*rt));
}

static void releaseDepth(SDL_GPUDevice *dev, int idx)
{
    HwDepth *d = &s_Depths[idx];
    if (!d->valid) {
        return;
    }
    if (d->tex) {
        SDL_ReleaseGPUTexture(dev, d->tex);
        s_VramDepthBytes -= d->vramBytes;
    }
    memset(d, 0, sizeof(*d));
}

static void evictTexToBudget(SDL_GPUDevice *dev, u64 budget, u32 minAge)
{
    int evictedAny = 0;
    while (s_VramTexBytes > budget) {
        int oldest = -1;
        u32 oldestUse = ~0u;
        for (u32 i = 0; i < TEX_CACHE_SIZE; i++) {
            if (s_TexCache[i].gpuTex && (s_TexUseCounter - s_TexCache[i].lastUsed) >= minAge &&
                s_TexCache[i].lastUsed < oldestUse) {
                oldestUse = s_TexCache[i].lastUsed;
                oldest = (int)i;
            }
        }
        if (oldest < 0) {
            break;
        }
        SDL_ReleaseGPUTexture(dev, s_TexCache[oldest].gpuTex);
        s_VramTexBytes -= s_TexCache[oldest].vramBytes;
        s_TexCache[oldest].gpuTex = NULL;
        s_TexCache[oldest].vramBytes = 0;
        s_TexCache[oldest].gpuW = 0;
        s_TexCache[oldest].gpuH = 0;
        s_TexCache[oldest].gpuMipLevels = 0;
        s_TexCache[oldest].valid = 0;
        evictedAny = 1;
    }
    if (evictedAny) {
        resetTexHash();
    }
}

static SDL_GPUTexture *createGpuTexChecked(SDL_GPUDevice *dev, SDL_GPUTextureCreateInfo *info, int allowScaleDown, u32 logicalW, u32 logicalH)
{
    SDL_GPUTexture *tex = SDL_CreateGPUTexture(dev, info);
    if (tex) {
        return tex;
    }
    /* Retry 1: reclaim all idle GPU resources and trim texture cache */
    hwReclaimIdle(dev, 1, 1, 16u * 1024u * 1024u, 0);
    tex = SDL_CreateGPUTexture(dev, info);
    if (tex) {
        return tex;
    }
    /* Retry 2: step down internal resolution scale rather than aborting */
    while (allowScaleDown && gsScale > 1) {
        gsScale--;
        if (ffxOptions.scale > gsScale) {
            ffxOptions.scale = gsScale;
        }
        ffxLog("hw: GPU out of memory, reducing internal scale to %dx", gsScale);
        hwReclaimIdle(dev, 0, 0, 8u * 1024u * 1024u, 0);
        info->width = logicalW * (u32)gsScale;
        info->height = logicalH * (u32)gsScale;
        tex = SDL_CreateGPUTexture(dev, info);
        if (tex) {
            return tex;
        }
    }
    ffxLog("hw: GPU texture allocation failed (%ux%u): %s", info->width, info->height, SDL_GetError());
    return NULL;
}

static HwRT *findRT(u32 fbp, u32 fbw)
{
    for (int i = 0; i < MAX_RTS; i++) {
        if (s_RTs[i].valid && s_RTs[i].fbp == fbp && (!fbw || s_RTs[i].fbw == fbw)) {
            return &s_RTs[i];
        }
    }
    return NULL;
}

/* Resolve an RT that either matches fbp directly or owns fbp as a horizontal sub-slice
 * (same fbw, page-row aligned offset yOff strictly inside parent->lh, e.g. 0x1E80 inside 0x1E00). */
static HwRT *findRTSub(u32 fbp, u32 fbw, u32 *outYOff)
{
    *outYOff = 0;
    HwRT *rt = findRT(fbp, fbw);
    if (rt) {
        return rt;
    }
    if ((fbp % 32u) == 0) {
        u32 page = fbp / 32u;
        if (page < GS_PAGES) {
            int owner = s_PageOwner[page];
            if (owner >= 0 && owner < MAX_RTS) {
                HwRT *p = &s_RTs[owner];
                if (p->valid && p->drawn && p->tex && p->scale == gsScale &&
                    fbp > p->fbp && (!fbw || p->fbw == fbw) && p->fbw > 0) {
                    u32 rowBlocks = p->fbw * 32u;
                    u32 diff = fbp - p->fbp;
                    if ((diff % rowBlocks) == 0) {
                        u32 pageH = (p->fpsm == PSMCT16 || p->fpsm == PSMCT16S) ? 64u : 32u;
                        u32 yOff = (diff / rowBlocks) * pageH;
                        if (yOff < p->lh) {
                            *outYOff = yOff;
                            return p;
                        }
                    }
                }
            }
        }
    }
    return NULL;
}

static u32 rtPageCount(const HwRT *rt)
{
    u32 pw = rt->fbw ? rt->fbw : 8;
    u32 ph = (rt->lh + 31u) / 32u;
    return pw * ph;
}

static int rtHasCpuDirtyPages(u32 fbp)
{
    u32 base = fbp / 32u;
    if (base >= 512u) {
        return 0;
    }
    return (int)((s_CpuDirtyPages.bits[base / 64] >> (base % 64)) & 1ull);
}

static HwRT *getOrCreateRT(SDL_GPUCommandBuffer *commands, u32 fbp, u32 fbw, u32 needH)
{
    SDL_GPUDevice *dev = sdlDevice();
    if (!fbw) {
        fbw = 8;
    }
    u32 lw = fbw * 64;
    u32 maxLh = lw <= 768 ? 576 : 512;
    u32 lh = (needH + 31u) & ~31u;
    if (lh < 64u) lh = 64u;
    if (lh > maxLh) lh = maxLh;
    int freeSlot = -1;

    for (int i = 0; i < MAX_RTS; i++) {
        if (s_RTs[i].valid && s_RTs[i].fbp == fbp) {
            if (s_RTs[i].fbw == fbw && s_RTs[i].scale == gsScale && s_RTs[i].tex) {
                if (s_RTs[i].lh >= lh) {
                    if (!s_RTs[i].drawn && rtHasCpuDirtyPages(fbp)) {
                        s_RTs[i].cpuDirty = 1;
                    }
                    s_RTs[i].lastUsedFrame = ffxFrameCount;
                    return &s_RTs[i];
                }
                /* Grow RT height on demand while preserving already-drawn top region */
                SDL_GPUTextureCreateInfo gi = {
                    .type = SDL_GPU_TEXTURETYPE_2D,
                    .format = SDL_GPU_TEXTUREFORMAT_R8G8B8A8_UNORM,
                    .usage = SDL_GPU_TEXTUREUSAGE_COLOR_TARGET | SDL_GPU_TEXTUREUSAGE_SAMPLER,
                    .width = lw * (u32)gsScale,
                    .height = lh * (u32)gsScale,
                    .layer_count_or_depth = 1,
                    .num_levels = 1,
                };
                SDL_GPUTexture *grown = createGpuTexChecked(dev, &gi, 1, lw, lh);
                if (grown) {
                    if (commands && s_RTs[i].drawn && s_RTs[i].scale == gsScale) {
                        u32 copyW = lw * (u32)gsScale, copyH = s_RTs[i].lh * (u32)gsScale;
                        SDL_GPUBlitInfo blit = {
                            .source = { .texture = s_RTs[i].tex, .w = copyW, .h = copyH },
                            .destination = { .texture = grown, .w = copyW, .h = copyH },
                            .load_op = SDL_GPU_LOADOP_CLEAR,
                            .clear_color = { 0, 0, 0, 0 },
                            .filter = SDL_GPU_FILTER_NEAREST,
                        };
                        SDL_BlitGPUTexture(commands, &blit);
                    }
                    SDL_ReleaseGPUTexture(dev, s_RTs[i].tex);
                    s_VramRtBytes -= s_RTs[i].vramBytes;
                    s_RTs[i].tex = grown;
                    s_RTs[i].lh = lh;
                    s_RTs[i].scale = gsScale;
                    s_RTs[i].vramBytes = (u64)gi.width * (u64)gi.height * 4ull;
                    s_VramRtBytes += s_RTs[i].vramBytes;
                    vramTrackPeak();
                    s_RTs[i].lastUsedFrame = ffxFrameCount;
                    return &s_RTs[i];
                }
                s_RTs[i].lastUsedFrame = ffxFrameCount;
                return &s_RTs[i];
            }
            releaseRT(dev, i, 0);
            freeSlot = i;
            break;
        }
        if (!s_RTs[i].valid && freeSlot < 0) {
            freeSlot = i;
        }
    }
    if (freeSlot < 0) {
        freeSlot = 0;
        for (int i = 1; i < MAX_RTS; i++) {
            if (s_RTs[i].lastUsedFrame < s_RTs[freeSlot].lastUsedFrame) {
                freeSlot = i;
            }
        }
        releaseRT(dev, freeSlot, 0);
    }
    SDL_GPUTextureCreateInfo info = {
        .type = SDL_GPU_TEXTURETYPE_2D,
        .format = SDL_GPU_TEXTUREFORMAT_R8G8B8A8_UNORM,
        .usage = SDL_GPU_TEXTUREUSAGE_COLOR_TARGET | SDL_GPU_TEXTUREUSAGE_SAMPLER,
        .width = lw * (u32)gsScale,
        .height = lh * (u32)gsScale,
        .layer_count_or_depth = 1,
        .num_levels = 1,
    };
    SDL_GPUTexture *tex = createGpuTexChecked(dev, &info, 1, lw, lh);
    if (!tex) {
        return NULL;
    }
    HwRT *rt = &s_RTs[freeSlot];
    memset(rt, 0, sizeof(*rt));
    rt->fbp = fbp;
    rt->fbw = fbw;
    rt->lw = lw;
    rt->lh = lh;
    rt->scale = gsScale;
    rt->tex = tex;
    rt->vramBytes = (u64)info.width * (u64)info.height * 4ull;
    s_VramRtBytes += rt->vramBytes;
    vramTrackPeak();
    rt->valid = 1;
    rt->lastUsedFrame = ffxFrameCount;
    /* A new target starts with what the memory holds: a 24-bit one keeps the alpha there, which a texture may use later.
     * Not where another target was drawn: the memory is out of date. */
    rt->cpuDirty = (u8)rtHasCpuDirtyPages(fbp);
    if (!rt->cpuDirty && fbp / 32u < GS_PAGES) {
        u32 last = fbp / 32u + rtPageCount(rt);
        rt->cpuDirty = 1;
        for (u32 p = fbp / 32u; p < last && p < GS_PAGES; p++) {
            if (s_PageOwner[p] >= 0) {
                rt->cpuDirty = 0;
            }
        }
    }
    return rt;
}

static HwDepth *getOrCreateDepth(u32 zbp, u32 lw, u32 lh)
{
    SDL_GPUDevice *dev = sdlDevice();
    int freeSlot = -1;

    for (int i = 0; i < MAX_DEPTHS; i++) {
        if (s_Depths[i].valid && s_Depths[i].zbp == zbp &&
            s_Depths[i].lw == lw && s_Depths[i].lh == lh && s_Depths[i].scale == gsScale && s_Depths[i].tex) {
            s_Depths[i].lastUsedFrame = ffxFrameCount;
            return &s_Depths[i];
        }
        if (!s_Depths[i].valid && freeSlot < 0) {
            freeSlot = i;
        }
    }
    if (freeSlot < 0) {
        freeSlot = 0;
        for (int i = 1; i < MAX_DEPTHS; i++) {
            if (s_Depths[i].lastUsedFrame < s_Depths[freeSlot].lastUsedFrame) {
                freeSlot = i;
            }
        }
        releaseDepth(dev, freeSlot);
    }
    SDL_GPUTextureCreateInfo info = {
        .type = SDL_GPU_TEXTURETYPE_2D,
        .format = SDL_GPU_TEXTUREFORMAT_D32_FLOAT,
        .usage = SDL_GPU_TEXTUREUSAGE_DEPTH_STENCIL_TARGET | (s_DepthReadSupported ? SDL_GPU_TEXTUREUSAGE_SAMPLER : 0),
        .width = lw * (u32)gsScale,
        .height = lh * (u32)gsScale,
        .layer_count_or_depth = 1,
        .num_levels = 1,
    };
    SDL_GPUTexture *tex = createGpuTexChecked(dev, &info, 1, lw, lh);
    if (!tex) {
        return NULL;
    }
    HwDepth *d = &s_Depths[freeSlot];
    memset(d, 0, sizeof(*d));
    d->zbp = zbp;
    d->lw = lw;
    d->lh = lh;
    d->scale = gsScale;
    d->tex = tex;
    d->vramBytes = (u64)info.width * (u64)info.height * 4ull;
    s_VramDepthBytes += d->vramBytes;
    vramTrackPeak();
    d->valid = 1;
    d->lastUsedFrame = ffxFrameCount;
    return d;
}

/* ---- GPU objects & pipeline cache ---- */

static int s_HwOpen;
static SDL_GPUShader *s_VertShader, *s_Vert3dShader, *s_FragShader, *s_FragOpaqueShader;
static SDL_GPUBuffer *s_VertBuffer;
static u32 s_VertBufferSize;
static SDL_GPUTransferBuffer *s_VertTransfer, *s_TexTransfer;
static u32 s_VertTransferSize, s_TexTransferSize;
static SDL_GPUTexture *s_WhiteTex, *s_FeedbackScratch, *s_DisplayTex;
static u32 s_FeedbackW, s_FeedbackH;
static int s_DisplayScale;
static SDL_GPUSampler *s_Samplers[32]; /* bit0: magLin, bit1: minLin, bit2: repeatU, bit3: repeatV, bit4: allowAniso */
static int s_SamplerAniso = -1;
static SDL_GPUFence *s_HwFences[2];

typedef struct HwPipeEntry {
    u32 key;
    SDL_GPUGraphicsPipeline *pipe;
} HwPipeEntry;
static HwPipeEntry *s_Pipes;
static u32 s_PipeCount, s_PipeRoom;

static struct {
    unsigned long long frames, draws, verts, texUploads, texHits, feedbacks, passes, cpuDirtys, hidden;
    unsigned long long recordTicks, fenceTicks, cpuDirtyTicks;
} s_HwStats;

/* Encode PS2 blend mode (alpha register low byte) into a canonical 5-bit ID */
enum {
    HW_BLEND_NONE = 0,
    HW_BLEND_SRC_ALPHA,          /* Cs*As + Cd*(1-As) */
    HW_BLEND_DST_ALPHA,          /* Cs*Ad + Cd*(1-Ad) */
    HW_BLEND_FIX_ALPHA,          /* Cs*FIX + Cd*(1-FIX) */
    HW_BLEND_ADD_SRC,            /* Cs*As + Cd */
    HW_BLEND_ADD_DST,            /* Cs*Ad + Cd */
    HW_BLEND_ADD_FIX,            /* Cs*FIX + Cd */
    HW_BLEND_SUB_SRC,            /* Cd - Cs*As */
    HW_BLEND_SUB_DST,            /* Cd - Cs*Ad */
    HW_BLEND_SUB_FIX,            /* Cd - Cs*FIX */
    HW_BLEND_MOD_SRC,            /* Cs*As */
    HW_BLEND_MOD_FIX,            /* Cs*FIX */
    HW_BLEND_KEEP_DST,           /* Cd */
    HW_BLEND_ZERO,               /* 0 */
    HW_BLEND_ADD_ONE_SRC,        /* Cs + Cd*As */
    HW_BLEND_ADD_ONE_FIX,        /* Cs + Cd*FIX */
    HW_BLEND_DST_MUL_SRC,        /* Cd*As */
    HW_BLEND_DST_MUL_FIX,        /* Cd*FIX */
    HW_BLEND_DST_INV_SRC,        /* Cd*(1-As) */
    HW_BLEND_DST_INV_DST,        /* Cd*(1-Ad) */
    HW_BLEND_DST_INV_FIX,        /* Cd*(1-FIX) */
    HW_BLEND_BRIGHTEN_SRC,       /* (Cd-Cs)*As + Cd => Cd*(1 + As - Cs*As) */
    HW_BLEND_REV_SUB_SRC,        /* (Cd-Cs)*As */
    HW_BLEND_REV_SUB_DST,        /* (Cd-Cs)*Ad */
    HW_BLEND_REV_SUB_FIX,        /* (Cd-Cs)*FIX */
    HW_BLEND_SRC_ALPHA_OVER,     /* (Cs-Cd)*As + Cd with As > 128 => Cs*(1+t) - Cd*t */
};

static u32 classifyBlend(u32 alpha, u32 *alphaMode)
{
    u32 a = alpha & 3u, b = (alpha >> 2) & 3u, c = (alpha >> 4) & 3u, d = (alpha >> 6) & 3u;

    *alphaMode = (c == 0u) ? 1u : 0u;
    if (a == b) {
        *alphaMode = 0u;
        if (d == 0u) return HW_BLEND_NONE;
        if (d == 1u) return HW_BLEND_KEEP_DST;
        return HW_BLEND_ZERO;
    }
    /* Standard alpha blend: (Cs - Cd) * C + Cd */
    if (a == 0u && b == 1u && d == 1u) {
        return c == 0u ? HW_BLEND_SRC_ALPHA : c == 1u ? HW_BLEND_DST_ALPHA : HW_BLEND_FIX_ALPHA;
    }
    /* Additive: (Cs - 0) * C + Cd */
    if (a == 0u && b == 2u && d == 1u) {
        if (c == 0u) {
            *alphaMode = 3u;
            return HW_BLEND_ADD_SRC;
        }
        return c == 1u ? HW_BLEND_ADD_DST : HW_BLEND_ADD_FIX;
    }
    /* Subtractive: (0 - Cs) * C + Cd */
    if (a == 2u && b == 0u && d == 1u) {
        if (c == 0u) {
            *alphaMode = 3u;
            return HW_BLEND_SUB_SRC;
        }
        return c == 1u ? HW_BLEND_SUB_DST : HW_BLEND_SUB_FIX;
    }
    /* Brighten / logo glow: (Cd - Cs) * C + Cd (PS2 alpha 0x41) */
    if (a == 1u && b == 0u && d == 1u) {
        *alphaMode = 2u;
        return HW_BLEND_BRIGHTEN_SRC;
    }
    /* Darken / shadow: (0 - Cd) * C + Cd = Cd * (1 - C) */
    if (a == 2u && b == 1u && d == 1u) {
        return c == 0u ? HW_BLEND_DST_INV_SRC : c == 1u ? HW_BLEND_DST_INV_DST : HW_BLEND_DST_INV_FIX;
    }
    /* Cs * C */
    if (a == 0u && b == 2u && d == 2u) {
        return c == 0u ? HW_BLEND_MOD_SRC : HW_BLEND_MOD_FIX;
    }
    /* Cs + Cd * C */
    if (a == 1u && b == 2u && d == 0u) {
        return c == 0u ? HW_BLEND_ADD_ONE_SRC : HW_BLEND_ADD_ONE_FIX;
    }
    /* Cd * C */
    if (a == 1u && b == 2u && d == 2u) {
        return c == 0u ? HW_BLEND_DST_MUL_SRC : HW_BLEND_DST_MUL_FIX;
    }
    /* (Cd - Cs) * C (e.g. PS2 alpha 0xA1: (Cd - Cs) * FIX) */
    if (a == 1u && b == 0u && d == 2u) {
        return c == 0u ? HW_BLEND_REV_SUB_SRC : c == 1u ? HW_BLEND_REV_SUB_DST : HW_BLEND_REV_SUB_FIX;
    }
    /* Fallback: standard alpha blend */
    return c == 0u ? HW_BLEND_SRC_ALPHA : c == 1u ? HW_BLEND_DST_ALPHA : HW_BLEND_FIX_ALPHA;
}

static void fillBlendState(SDL_GPUColorTargetBlendState *bs, u32 mode)
{
    memset(bs, 0, sizeof(*bs));
    if (mode == HW_BLEND_NONE) {
        bs->enable_blend = false;
        return;
    }
    bs->enable_blend = true;
    bs->color_blend_op = SDL_GPU_BLENDOP_ADD;
    bs->alpha_blend_op = SDL_GPU_BLENDOP_ADD;
    bs->src_alpha_blendfactor = SDL_GPU_BLENDFACTOR_ONE;
    bs->dst_alpha_blendfactor = SDL_GPU_BLENDFACTOR_ZERO;
    switch (mode) {
    case HW_BLEND_SRC_ALPHA:
        bs->src_color_blendfactor = SDL_GPU_BLENDFACTOR_SRC_ALPHA;
        bs->dst_color_blendfactor = SDL_GPU_BLENDFACTOR_ONE_MINUS_SRC_ALPHA;
        break;
    case HW_BLEND_DST_ALPHA:
        bs->src_color_blendfactor = SDL_GPU_BLENDFACTOR_DST_ALPHA;
        bs->dst_color_blendfactor = SDL_GPU_BLENDFACTOR_ONE_MINUS_DST_ALPHA;
        break;
    case HW_BLEND_FIX_ALPHA:
        bs->src_color_blendfactor = SDL_GPU_BLENDFACTOR_CONSTANT_COLOR;
        bs->dst_color_blendfactor = SDL_GPU_BLENDFACTOR_ONE_MINUS_CONSTANT_COLOR;
        break;
    case HW_BLEND_ADD_SRC:
        bs->src_color_blendfactor = SDL_GPU_BLENDFACTOR_ONE;
        bs->dst_color_blendfactor = SDL_GPU_BLENDFACTOR_ONE;
        break;
    case HW_BLEND_ADD_DST:
        bs->src_color_blendfactor = SDL_GPU_BLENDFACTOR_DST_ALPHA;
        bs->dst_color_blendfactor = SDL_GPU_BLENDFACTOR_ONE;
        break;
    case HW_BLEND_ADD_FIX:
        bs->src_color_blendfactor = SDL_GPU_BLENDFACTOR_CONSTANT_COLOR;
        bs->dst_color_blendfactor = SDL_GPU_BLENDFACTOR_ONE;
        break;
    case HW_BLEND_SUB_SRC:
        bs->color_blend_op = SDL_GPU_BLENDOP_REVERSE_SUBTRACT;
        bs->src_color_blendfactor = SDL_GPU_BLENDFACTOR_ONE;
        bs->dst_color_blendfactor = SDL_GPU_BLENDFACTOR_ONE;
        break;
    case HW_BLEND_SUB_DST:
        bs->color_blend_op = SDL_GPU_BLENDOP_REVERSE_SUBTRACT;
        bs->src_color_blendfactor = SDL_GPU_BLENDFACTOR_DST_ALPHA;
        bs->dst_color_blendfactor = SDL_GPU_BLENDFACTOR_ONE;
        break;
    case HW_BLEND_SUB_FIX:
        bs->color_blend_op = SDL_GPU_BLENDOP_REVERSE_SUBTRACT;
        bs->src_color_blendfactor = SDL_GPU_BLENDFACTOR_CONSTANT_COLOR;
        bs->dst_color_blendfactor = SDL_GPU_BLENDFACTOR_ONE;
        break;
    case HW_BLEND_MOD_SRC:
        bs->src_color_blendfactor = SDL_GPU_BLENDFACTOR_SRC_ALPHA;
        bs->dst_color_blendfactor = SDL_GPU_BLENDFACTOR_ZERO;
        break;
    case HW_BLEND_MOD_FIX:
        bs->src_color_blendfactor = SDL_GPU_BLENDFACTOR_CONSTANT_COLOR;
        bs->dst_color_blendfactor = SDL_GPU_BLENDFACTOR_ZERO;
        break;
    case HW_BLEND_KEEP_DST:
        bs->src_color_blendfactor = SDL_GPU_BLENDFACTOR_ZERO;
        bs->dst_color_blendfactor = SDL_GPU_BLENDFACTOR_ONE;
        break;
    case HW_BLEND_ZERO:
        bs->src_color_blendfactor = SDL_GPU_BLENDFACTOR_ZERO;
        bs->dst_color_blendfactor = SDL_GPU_BLENDFACTOR_ZERO;
        break;
    case HW_BLEND_ADD_ONE_SRC:
        bs->src_color_blendfactor = SDL_GPU_BLENDFACTOR_ONE;
        bs->dst_color_blendfactor = SDL_GPU_BLENDFACTOR_SRC_ALPHA;
        break;
    case HW_BLEND_ADD_ONE_FIX:
        bs->src_color_blendfactor = SDL_GPU_BLENDFACTOR_ONE;
        bs->dst_color_blendfactor = SDL_GPU_BLENDFACTOR_CONSTANT_COLOR;
        break;
    case HW_BLEND_DST_MUL_SRC:
        bs->src_color_blendfactor = SDL_GPU_BLENDFACTOR_ZERO;
        bs->dst_color_blendfactor = SDL_GPU_BLENDFACTOR_SRC_ALPHA;
        break;
    case HW_BLEND_DST_MUL_FIX:
        bs->src_color_blendfactor = SDL_GPU_BLENDFACTOR_ZERO;
        bs->dst_color_blendfactor = SDL_GPU_BLENDFACTOR_CONSTANT_COLOR;
        break;
    case HW_BLEND_DST_INV_SRC:
        bs->src_color_blendfactor = SDL_GPU_BLENDFACTOR_ZERO;
        bs->dst_color_blendfactor = SDL_GPU_BLENDFACTOR_ONE_MINUS_SRC_ALPHA;
        break;
    case HW_BLEND_DST_INV_DST:
        bs->src_color_blendfactor = SDL_GPU_BLENDFACTOR_ZERO;
        bs->dst_color_blendfactor = SDL_GPU_BLENDFACTOR_ONE_MINUS_DST_ALPHA;
        break;
    case HW_BLEND_DST_INV_FIX:
        bs->src_color_blendfactor = SDL_GPU_BLENDFACTOR_ZERO;
        bs->dst_color_blendfactor = SDL_GPU_BLENDFACTOR_ONE_MINUS_CONSTANT_COLOR;
        break;
    case HW_BLEND_BRIGHTEN_SRC:
        bs->src_color_blendfactor = SDL_GPU_BLENDFACTOR_DST_COLOR;
        bs->dst_color_blendfactor = SDL_GPU_BLENDFACTOR_ONE;
        break;
    case HW_BLEND_REV_SUB_SRC:
        bs->color_blend_op = SDL_GPU_BLENDOP_REVERSE_SUBTRACT;
        bs->src_color_blendfactor = SDL_GPU_BLENDFACTOR_SRC_ALPHA;
        bs->dst_color_blendfactor = SDL_GPU_BLENDFACTOR_SRC_ALPHA;
        break;
    case HW_BLEND_REV_SUB_DST:
        bs->color_blend_op = SDL_GPU_BLENDOP_REVERSE_SUBTRACT;
        bs->src_color_blendfactor = SDL_GPU_BLENDFACTOR_DST_ALPHA;
        bs->dst_color_blendfactor = SDL_GPU_BLENDFACTOR_DST_ALPHA;
        break;
    case HW_BLEND_REV_SUB_FIX:
        bs->color_blend_op = SDL_GPU_BLENDOP_REVERSE_SUBTRACT;
        bs->src_color_blendfactor = SDL_GPU_BLENDFACTOR_CONSTANT_COLOR;
        bs->dst_color_blendfactor = SDL_GPU_BLENDFACTOR_CONSTANT_COLOR;
        break;
    case HW_BLEND_SRC_ALPHA_OVER:
        bs->color_blend_op = SDL_GPU_BLENDOP_SUBTRACT;
        bs->src_color_blendfactor = SDL_GPU_BLENDFACTOR_ONE;
        bs->dst_color_blendfactor = SDL_GPU_BLENDFACTOR_SRC_ALPHA;
        break;
    default:
        bs->enable_blend = false;
        break;
    }
}

static SDL_GPUGraphicsPipeline *getPipeline(u32 key)
{
    for (u32 i = 0; i < s_PipeCount; i++) {
        if (s_Pipes[i].key == key) {
            return s_Pipes[i].pipe;
        }
    }
    u32 blendMode = key & 31u;
    u32 ztst = (key >> 5) & 3u;
    u32 zwrite = (key >> 7) & 1u;
    u32 colorMask = (key >> 8) & 15u;
    u32 hasDiscard = (key >> 12) & 1u;
    u32 is3d = (key >> 13) & 1u;
    u32 cullBack = (key >> 14) & 1u;

    SDL_GPUVertexBufferDescription vbDesc = {
        .slot = 0,
        .pitch = is3d ? sizeof(HwMapVertex) : sizeof(HwVertex),
        .input_rate = SDL_GPU_VERTEXINPUTRATE_VERTEX,
    };
    SDL_GPUVertexAttribute attrs2d[3] = {
        { .location = 0, .buffer_slot = 0, .format = SDL_GPU_VERTEXELEMENTFORMAT_FLOAT4, .offset = 0 },
        { .location = 1, .buffer_slot = 0, .format = SDL_GPU_VERTEXELEMENTFORMAT_FLOAT4, .offset = 16 },
        { .location = 2, .buffer_slot = 0, .format = SDL_GPU_VERTEXELEMENTFORMAT_UBYTE4_NORM, .offset = 32 },
    };
    SDL_GPUVertexAttribute attrs3d[4] = {
        { .location = 0, .buffer_slot = 0, .format = SDL_GPU_VERTEXELEMENTFORMAT_FLOAT3, .offset = 0 },
        { .location = 1, .buffer_slot = 0, .format = SDL_GPU_VERTEXELEMENTFORMAT_FLOAT3, .offset = 12 },
        { .location = 2, .buffer_slot = 0, .format = SDL_GPU_VERTEXELEMENTFORMAT_UBYTE4_NORM, .offset = 24 },
        { .location = 3, .buffer_slot = 0, .format = SDL_GPU_VERTEXELEMENTFORMAT_UBYTE4_NORM, .offset = 28 },
    };
    SDL_GPUColorTargetDescription colorDesc = {
        .format = SDL_GPU_TEXTUREFORMAT_R8G8B8A8_UNORM,
    };
    fillBlendState(&colorDesc.blend_state, blendMode);
    colorDesc.blend_state.enable_color_write_mask = (colorMask != 15u);
    colorDesc.blend_state.color_write_mask = (SDL_GPUColorComponentFlags)colorMask;

    static const SDL_GPUCompareOp zOps[4] = {
        SDL_GPU_COMPAREOP_NEVER,
        SDL_GPU_COMPAREOP_ALWAYS,
        SDL_GPU_COMPAREOP_GREATER_OR_EQUAL,
        SDL_GPU_COMPAREOP_GREATER,
    };
    SDL_GPUGraphicsPipelineCreateInfo info = {
        .vertex_shader = is3d ? s_Vert3dShader : s_VertShader,
        .fragment_shader = hasDiscard ? s_FragShader : s_FragOpaqueShader,
        .vertex_input_state = {
            .vertex_buffer_descriptions = &vbDesc,
            .num_vertex_buffers = 1,
            .vertex_attributes = is3d ? attrs3d : attrs2d,
            .num_vertex_attributes = is3d ? 4 : 3,
        },
        .primitive_type = SDL_GPU_PRIMITIVETYPE_TRIANGLELIST,
        .rasterizer_state = {
            .fill_mode = SDL_GPU_FILLMODE_FILL,
            .cull_mode = (is3d && cullBack) ? SDL_GPU_CULLMODE_FRONT : SDL_GPU_CULLMODE_NONE,
            .front_face = SDL_GPU_FRONTFACE_COUNTER_CLOCKWISE,
            .enable_depth_clip = is3d ? true : false,
        },
        .depth_stencil_state = {
            .compare_op = zOps[ztst],
            .enable_depth_test = (ztst != 1u || zwrite != 0u),
            .enable_depth_write = (zwrite != 0u),
        },
        .target_info = {
            .color_target_descriptions = &colorDesc,
            .num_color_targets = 1,
            .depth_stencil_format = SDL_GPU_TEXTUREFORMAT_D32_FLOAT,
            .has_depth_stencil_target = true,
        },
    };
    SDL_GPUGraphicsPipeline *p = SDL_CreateGPUGraphicsPipeline(sdlDevice(), &info);
    if (!p) {
        ffxFatal("hw: graphics pipeline failed: %s", SDL_GetError());
    }
    s_Pipes = growArray(s_Pipes, &s_PipeRoom, s_PipeCount + 1, sizeof(*s_Pipes));
    s_Pipes[s_PipeCount].key = key;
    s_Pipes[s_PipeCount].pipe = p;
    s_PipeCount++;
    return p;
}

static void ensureSamplers(void)
{
    int aniso = ffxOptions.aniso;
    if (s_SamplerAniso == aniso && s_Samplers[0]) {
        return;
    }
    SDL_GPUDevice *dev = sdlDevice();
    for (int i = 0; i < 32; i++) {
        if (s_Samplers[i]) {
            SDL_ReleaseGPUSampler(dev, s_Samplers[i]);
            s_Samplers[i] = NULL;
        }
        int magLin = i & 1;
        int minLin = (i >> 1) & 1;
        int repU = (i >> 2) & 1;
        int repV = (i >> 3) & 1;
        int allowAniso = (i >> 4) & 1;
        SDL_GPUSamplerCreateInfo si = {
            .min_filter = minLin ? SDL_GPU_FILTER_LINEAR : SDL_GPU_FILTER_NEAREST,
            .mag_filter = magLin ? SDL_GPU_FILTER_LINEAR : SDL_GPU_FILTER_NEAREST,
            .mipmap_mode = (allowAniso && minLin) ? SDL_GPU_SAMPLERMIPMAPMODE_LINEAR : SDL_GPU_SAMPLERMIPMAPMODE_NEAREST,
            .address_mode_u = repU ? SDL_GPU_SAMPLERADDRESSMODE_REPEAT : SDL_GPU_SAMPLERADDRESSMODE_CLAMP_TO_EDGE,
            .address_mode_v = repV ? SDL_GPU_SAMPLERADDRESSMODE_REPEAT : SDL_GPU_SAMPLERADDRESSMODE_CLAMP_TO_EDGE,
            .address_mode_w = SDL_GPU_SAMPLERADDRESSMODE_CLAMP_TO_EDGE,
            .min_lod = 0.0f,
            .max_lod = (allowAniso && minLin) ? 1000.0f : 0.0f,
            .enable_anisotropy = (magLin && minLin && allowAniso && aniso > 0),
            .max_anisotropy = aniso >= 2 ? 8.0f : 4.0f,
        };
        s_Samplers[i] = SDL_CreateGPUSampler(dev, &si);
    }
    s_SamplerAniso = aniso;
}

/* ---- draws that nothing shows ---- */

/* When the game runs faster than the screen, the draws of several frames wait in the list for one picture. Most of an earlier
 * frame disappears below the later one in the same buffer. Going backwards, `covered` is what later draws replace completely
 * without a look at what was there; a draw whose colour and depth both end there is left out. A buffer that is read in
 * between, as a texture or by blending, is not covered: such a frame is drawn as ever. */
typedef struct Cover {
    int x0, y0, x1, y1;
    u32 mask;
} Cover;

typedef struct Surface {
    u32 bp, bw;
    int fixed;      /* used with two widths, which makes a new texture each time: keep everything */
    Cover covered;
} Surface;

enum { MAX_SURFACES = 64 };

static u8 *s_Dead;
static u32 s_DeadRoom;

static Surface *surface(Surface *list, u32 *count, u32 bp, u32 bw)
{
    u32 i;

    for (i = 0; i < *count; i++) {
        if (list[i].bp == bp) {
            list[i].fixed |= list[i].bw != bw;
            return &list[i];
        }
    }
    if (i == MAX_SURFACES) {
        return NULL;
    }
    list[i] = (Surface){ .bp = bp, .bw = bw };
    *count = i + 1;
    return &list[i];
}

/* The part of its scissor that a draw fills: sprites side by side, as the game clears its buffers. Empty for anything else. */
static Cover filled(const HwDrawCall *dc, u32 mask)
{
    Cover all = { 0 };
    int x0, y0, x1, y1;

    if (dc->is3d || dc->vertCount % 6 || dc->vertCount > 6 * 64) {
        return all;
    }
    for (u32 i = 0; i < dc->vertCount; i += 6) {
        const HwVertex *v = s_Verts + dc->firstVert + i;

        /* the order of the corners of a GS_SPRITE in hwDrawVertices */
        if (v[1].y != v[0].y || v[2].x != v[0].x || v[1].x != v[4].x || v[2].y != v[4].y || v[4].x <= v[0].x || v[4].y <= v[0].y ||
            memcmp(&v[1], &v[3], sizeof(*v)) || memcmp(&v[2], &v[5], sizeof(*v))) {
            return (Cover){ 0 };
        }
        x0 = (int)ceilf(v[0].x);
        y0 = (int)ceilf(v[0].y);
        x1 = (int)floorf(v[4].x);
        y1 = (int)floorf(v[4].y);
        if (!i) {
            all = (Cover){ x0, y0, x1, y1, mask };
        } else if (y0 == all.y0 && y1 == all.y1 && x0 <= all.x1 && x1 > all.x1 && x0 >= all.x0) {
            all.x1 = x1;
        } else if (x0 == all.x0 && x1 == all.x1 && y0 <= all.y1 && y1 > all.y1 && y0 >= all.y0) {
            all.y1 = y1;
        } else {
            return (Cover){ 0 };
        }
    }
    all.x0 = all.x0 > dc->scX0 ? all.x0 : dc->scX0;
    all.y0 = all.y0 > dc->scY0 ? all.y0 : dc->scY0;
    all.x1 = all.x1 < dc->scX1 ? all.x1 : dc->scX1;
    all.y1 = all.y1 < dc->scY1 ? all.y1 : dc->scY1;
    return all;
}

static int hidden(const HwDrawCall *dc, const Cover *c, u32 mask)
{
    return !(mask & ~c->mask) && dc->scX0 >= c->x0 && dc->scY0 >= c->y0 && dc->scX1 <= c->x1 && dc->scY1 <= c->y1;
}

static void cover(Surface *s, const Cover *by)
{
    Cover *c = &s->covered;

    if (!(c->mask & ~by->mask) && (!c->mask || (by->x0 <= c->x0 && by->y0 <= c->y0 && by->x1 >= c->x1 && by->y1 >= c->y1))) {
        *c = *by;
    }
}

static void findDead(void)
{
    static Surface colors[MAX_SURFACES], depths[MAX_SURFACES];
    u32 colorCount = 0, depthCount = 0, i, k;

    s_Dead = growArray(s_Dead, &s_DeadRoom, s_DrawCount, 1);
    memset(s_Dead, 0, s_DrawCount);
    for (i = 0; i < s_DrawCount; i++) {
        if (s_Draws[i].isDepthClear) {
            continue;
        }
        if (!surface(colors, &colorCount, s_Draws[i].fbp, s_Draws[i].fbw) || !surface(depths, &depthCount, s_Draws[i].zbp, s_Draws[i].fbw)) {
            return;
        }
    }
    for (i = s_DrawCount; i-- > 0;) {
        const HwDrawCall *dc = &s_Draws[i];
        if (dc->isDepthClear) {
            for (k = 0; k < depthCount; k++) {
                if (depths[k].bp == dc->zbp) {
                    depths[k].covered = (Cover){ 0 };
                }
            }
            continue;
        }
        Surface *color = surface(colors, &colorCount, dc->fbp, dc->fbw), *depth = surface(depths, &depthCount, dc->zbp, dc->fbw);
        u32 key = dc->pipeKey, blend = key & 31u, test = key >> 5 & 3u, writesZ = key >> 7 & 1u, mask = key >> 8 & 15u;
        int discards = key >> 12 & 1u, plain = !discards && test == 1u;
        Cover all;

        if (!color->fixed && !depth->fixed && (!mask || hidden(dc, &color->covered, mask)) && (!writesZ || hidden(dc, &depth->covered, 1))) {
            s_Dead[i] = 1;
            continue;
        }
        all = plain ? filled(dc, mask) : (Cover){ 0 };
        if (mask) {
            if (plain && (blend == HW_BLEND_NONE || blend == HW_BLEND_ZERO) && all.mask) {
                cover(color, &all);
            } else {
                color->covered = (Cover){ 0 };
            }
        }
        if (writesZ && plain && all.x1 > all.x0) {
            all.mask = 1;
            cover(depth, &all);
        } else if (writesZ || test > 1u) {
            depth->covered = (Cover){ 0 };
        }
        if (dc->texIsRt) {
            for (k = 0; k < colorCount; k++) {
                if (colors[k].bp == dc->texRtFbp) {
                    colors[k].covered = (Cover){ 0 };
                }
            }
        }
    }
}

/* Takes the dead draws out of the list, with their vertices. A texture that only they used is forgotten: it has not been
 * uploaded, so the cache must not find it. */
static void dropDead(void)
{
    static u8 used[TEX_CACHE_SIZE];
    u32 i, n = 0, verts = 0, kept = 0, forgotten = 0;

    findDead();
    for (i = 0; i < s_DrawCount; i++) {
        n += s_Dead[i];
    }
    if (!n) {
        return;
    }
    s_HwStats.hidden += n;
    memset(used, 0, sizeof(used));
    n = 0;
    for (i = 0; i < s_DrawCount; i++) {
        HwDrawCall dc = s_Draws[i];

        if (s_Dead[i]) {
            continue;
        }
        if (!dc.is3d) {
            memmove(s_Verts + verts, s_Verts + dc.firstVert, dc.vertCount * sizeof(*s_Verts));
            dc.firstVert = verts;
            verts += dc.vertCount;
        }
        if (dc.texCacheSlot < TEX_CACHE_SIZE) {
            used[dc.texCacheSlot] = 1;
        }
        s_Draws[n++] = dc;
    }
    s_DrawCount = n;
    s_VertCount = verts;
    for (i = 0; i < s_PendingTexCount; i++) {
        HwPendingTex *pt = &s_PendingTex[i];

        if (used[pt->slot]) {
            s_PendingTex[kept++] = *pt;
        } else {
            forgotten |= s_TexCache[pt->slot].valid;
            s_TexCache[pt->slot].valid = 0;
        }
    }
    s_PendingTexCount = kept;
    if (forgotten) {
        resetTexHash();
    }
}

/* ---- recording and submitting to SDL3 GPU ---- */

static void hwSendCommands(SDL_GPUCommandBuffer *commands, int wait)
{
    SDL_GPUDevice *dev = sdlDevice();
    SDL_GPUFence *oldest = s_HwFences[0], *next;

    Uint64 tFence0 = SDL_GetPerformanceCounter();
    if (oldest && !SDL_WaitForGPUFences(dev, true, &oldest, 1)) {
        ffxFatal("hw: fence wait failed: %s", SDL_GetError());
    }
    s_HwStats.fenceTicks += SDL_GetPerformanceCounter() - tFence0;
    next = SDL_SubmitGPUCommandBufferAndAcquireFence(commands);
    if (!next) {
        ffxFatal("hw: submit failed: %s", SDL_GetError());
    }
    if (oldest) {
        SDL_ReleaseGPUFence(dev, oldest);
    }
    s_HwFences[0] = s_HwFences[1];
    s_HwFences[1] = next;
    if (wait && !SDL_WaitForGPUFences(dev, true, &next, 1)) {
        ffxFatal("hw: fence wait failed: %s", SDL_GetError());
    }
}

static void hwRecord(SDL_GPUCommandBuffer *commands)
{
    SDL_GPUDevice *dev = sdlDevice();

    if (!s_DrawCount) {
        return;
    }
    Uint64 tRec0 = SDL_GetPerformanceCounter();
    ensureSamplers();
    dropDead();

    /* 1. Upload vertices and any newly decoded textures in ONE copy pass */
    u32 vBytes = s_VertCount * sizeof(HwVertex);
    if (vBytes > 0) {
        if (vBytes > s_VertBufferSize || !s_VertBuffer) {
            if (s_VertBuffer) {
                SDL_ReleaseGPUBuffer(dev, s_VertBuffer);
                s_VramBufBytes -= s_VertBufBytes;
                s_VertBufBytes = 0;
            }
            s_VertBufferSize = vBytes * 2 > 262144 ? vBytes * 2 : 262144;
            SDL_GPUBufferCreateInfo bi = { .usage = SDL_GPU_BUFFERUSAGE_VERTEX, .size = s_VertBufferSize };
            s_VertBuffer = SDL_CreateGPUBuffer(dev, &bi);
            if (s_VertBuffer) {
                s_VertBufBytes = s_VertBufferSize;
                s_VramBufBytes += s_VertBufBytes;
                vramTrackPeak();
            }
        }
        if (vBytes > s_VertTransferSize || !s_VertTransfer) {
            if (s_VertTransfer) SDL_ReleaseGPUTransferBuffer(dev, s_VertTransfer);
            s_VertTransferSize = vBytes * 2 > 262144 ? vBytes * 2 : 262144;
            SDL_GPUTransferBufferCreateInfo ti = { .usage = SDL_GPU_TRANSFERBUFFERUSAGE_UPLOAD, .size = s_VertTransferSize };
            s_VertTransfer = SDL_CreateGPUTransferBuffer(dev, &ti);
        }
        void *vMap = SDL_MapGPUTransferBuffer(dev, s_VertTransfer, true);
        memcpy(vMap, s_Verts, vBytes);
        SDL_UnmapGPUTransferBuffer(dev, s_VertTransfer);
    }

    u32 staticBytes = s_StaticStagingCount * sizeof(HwMapVertex);
    if (s_PendingStaticCount && staticBytes > 0) {
        if (!s_StaticVb) {
            u32 sbSize = STATIC_VB_CAP * sizeof(HwMapVertex);
            SDL_GPUBufferCreateInfo bi = { .usage = SDL_GPU_BUFFERUSAGE_VERTEX, .size = sbSize };
            s_StaticVb = SDL_CreateGPUBuffer(dev, &bi);
            if (s_StaticVb) {
                s_StaticVbBytes = sbSize;
                s_VramBufBytes += s_StaticVbBytes;
                vramTrackPeak();
            }
        }
        if (staticBytes > s_StaticTransferSize || !s_StaticTransfer) {
            if (s_StaticTransfer) SDL_ReleaseGPUTransferBuffer(dev, s_StaticTransfer);
            s_StaticTransferSize = staticBytes * 2 > 262144 ? staticBytes * 2 : 262144;
            SDL_GPUTransferBufferCreateInfo ti = { .usage = SDL_GPU_TRANSFERBUFFERUSAGE_UPLOAD, .size = s_StaticTransferSize };
            s_StaticTransfer = SDL_CreateGPUTransferBuffer(dev, &ti);
        }
        void *sMap = SDL_MapGPUTransferBuffer(dev, s_StaticTransfer, true);
        memcpy(sMap, s_StaticStaging, staticBytes);
        SDL_UnmapGPUTransferBuffer(dev, s_StaticTransfer);
    }

    if (s_PendingTexCount) {
        if (s_TexStagingSize > s_TexTransferSize || !s_TexTransfer) {
            if (s_TexTransfer) SDL_ReleaseGPUTransferBuffer(dev, s_TexTransfer);
            s_TexTransferSize = s_TexStagingSize * 2 > 1048576 ? s_TexStagingSize * 2 : 1048576;
            SDL_GPUTransferBufferCreateInfo ti = { .usage = SDL_GPU_TRANSFERBUFFERUSAGE_UPLOAD, .size = s_TexTransferSize };
            s_TexTransfer = SDL_CreateGPUTransferBuffer(dev, &ti);
        }
        void *tMap = SDL_MapGPUTransferBuffer(dev, s_TexTransfer, true);
        memcpy(tMap, s_TexStaging, s_TexStagingSize);
        SDL_UnmapGPUTransferBuffer(dev, s_TexTransfer);
    }

    if (vBytes > 0 || s_PendingStaticCount || s_PendingTexCount) {
        SDL_GPUCopyPass *copy = SDL_BeginGPUCopyPass(commands);
        if (vBytes > 0) {
            SDL_GPUTransferBufferLocation from = { s_VertTransfer, 0 };
            SDL_GPUBufferRegion to = { s_VertBuffer, 0, vBytes };
            SDL_UploadToGPUBuffer(copy, &from, &to, true);
        }
        for (u32 i = 0; i < s_PendingStaticCount; i++) {
            HwPendingStatic *ps = &s_PendingStatic[i];
            SDL_GPUTransferBufferLocation from = { s_StaticTransfer, ps->srcFirstVert * (u32)sizeof(HwMapVertex) };
            SDL_GPUBufferRegion to = { s_StaticVb, ps->dstFirstVert * (u32)sizeof(HwMapVertex), ps->vertCount * (u32)sizeof(HwMapVertex) };
            SDL_UploadToGPUBuffer(copy, &from, &to, false);
        }
        for (u32 i = 0; i < s_PendingTexCount; i++) {
            HwPendingTex *pt = &s_PendingTex[i];
            HwTexEntry *e = &s_TexCache[pt->slot];
            /* Skip mipmap generation for textures containing alpha==0 cutout pixels (meshes,
             * grates, nets, foliage): GPU box-filter mipmaps average alpha=0 holes with opaque
             * wires into alpha>0, causing ATST=GREATER/NOTEQUAL 0 to pass and fill holes solid. */
            int hasAlphaZero = 0;
            const u32 *px = (const u32 *)(s_TexStaging + pt->byteOffset);
            u32 nPx = pt->width * pt->height;
            for (u32 p = 0; p < nPx; p++) {
                if ((px[p] & 0xFF000000u) == 0u) {
                    hasAlphaZero = 1;
                    break;
                }
            }
            u32 levels = 1;
            if (!hasAlphaZero) {
                for (u32 dim = pt->width > pt->height ? pt->width : pt->height; dim >= 16 && levels < 6; dim >>= 1) {
                    levels++;
                }
            }
            if (!e->gpuTex || e->gpuW != pt->width || e->gpuH != pt->height || e->gpuMipLevels != (u8)levels) {
                if (e->gpuTex) {
                    SDL_ReleaseGPUTexture(dev, e->gpuTex);
                    s_VramTexBytes -= e->vramBytes;
                    e->gpuTex = NULL;
                    e->vramBytes = 0;
                }
                SDL_GPUTextureCreateInfo ti = {
                    .type = SDL_GPU_TEXTURETYPE_2D,
                    .format = SDL_GPU_TEXTUREFORMAT_R8G8B8A8_UNORM,
                    .usage = levels > 1 ? (SDL_GPU_TEXTUREUSAGE_SAMPLER | SDL_GPU_TEXTUREUSAGE_COLOR_TARGET)
                                        : SDL_GPU_TEXTUREUSAGE_SAMPLER,
                    .width = pt->width,
                    .height = pt->height,
                    .layer_count_or_depth = 1,
                    .num_levels = levels,
                };
                e->gpuTex = createGpuTexChecked(dev, &ti, 0, pt->width, pt->height);
                if (e->gpuTex) {
                    e->gpuW = pt->width;
                    e->gpuH = pt->height;
                    e->gpuMipLevels = (u8)levels;
                    e->vramBytes = texMipBytes(pt->width, pt->height, levels);
                    s_VramTexBytes += e->vramBytes;
                    vramTrackPeak();
                } else {
                    e->gpuW = e->gpuH = 0;
                    e->gpuMipLevels = 0;
                    e->valid = 0;
                    continue;
                }
            }
            SDL_GPUTextureTransferInfo from = { .transfer_buffer = s_TexTransfer, .offset = pt->byteOffset };
            SDL_GPUTextureRegion to = { .texture = e->gpuTex, .w = pt->width, .h = pt->height, .d = 1 };
            SDL_UploadToGPUTexture(copy, &from, &to, true);
            s_HwStats.texUploads++;
        }
        SDL_EndGPUCopyPass(copy);
        for (u32 i = 0; i < s_PendingTexCount; i++) {
            HwTexEntry *e = &s_TexCache[s_PendingTex[i].slot];
            if (e->gpuTex && e->gpuMipLevels > 1) {
                SDL_GenerateMipmapsForGPUTexture(commands, e->gpuTex);
            }
        }
    }

    /* 2. Execute hardware render passes, batching consecutive draws that share (fbp, fbw, zbp) */
    SDL_GPURenderPass *pass = NULL;
    u32 curFbp = ~0u, curFbw = ~0u, curZbp = ~0u, curPipeKey = ~0u;
    float curFixAlpha = -1.0f;
    SDL_Rect curScissor = { -1, -1, -1, -1 };
    SDL_GPUTexture *curTex = NULL;
    u8 curSamplerIdx = 255;
    int curIs3d = -1;
    HwRT *curRt = NULL;
    HwRT *ownerRt = NULL;
    SDL_Rect ownerSc = { -1, -1, -1, -1 };
    u32 ownerPsm = ~0u;
    int curRtIdx = -1;
    u32 curRtYOff = 0;

    for (u32 i = 0; i < s_DrawCount; i++) {
        const HwDrawCall *dc = &s_Draws[i];
        if (dc->isDepthClear) {
            if (pass) {
                SDL_EndGPURenderPass(pass);
                pass = NULL;
                curFbp = ~0u;
                curZbp = ~0u;
            }
            for (int r = 0; dc->isDepthClear == 2 && r < MAX_RTS; r++) {
                if (s_RTs[r].valid && s_RTs[r].fbp == dc->fbp) {
                    s_RTs[r].cleared = 0;
                    s_RTs[r].clearColor = dc->fogcol;
                }
            }
            for (int d = 0; dc->isDepthClear == 1 && d < MAX_DEPTHS; d++) {
                if (s_Depths[d].valid && s_Depths[d].zbp == dc->zbp) {
                    s_Depths[d].cleared = 0;
                    s_Depths[d].clearDepth = dc->fixAlpha;
                }
            }
            continue;
        }
        int needFeedbackCopy = dc->isFeedback && dc->texIsRt && dc->texRtFbp == dc->fbp;

        if (!pass || dc->fbp != curFbp || dc->fbw != curFbw || dc->zbp != curZbp || needFeedbackCopy) {
            if (pass) {
                SDL_EndGPURenderPass(pass);
                pass = NULL;
            }
            /* Compute the actual used height for this render pass so RTs do not waste VRAM */
            u32 needH = 64u;
            for (u32 j = i; j < s_DrawCount; j++) {
                const HwDrawCall *dj = &s_Draws[j];
                if (dj->fbp != dc->fbp || dj->fbw != dc->fbw || dj->zbp != dc->zbp) {
                    break;
                }
                if (dj->scY1 > (int)needH) {
                    needH = (u32)dj->scY1;
                }
            }
            u32 rtYOff = 0;
            curRt = findRTSub(dc->fbp, dc->fbw, &rtYOff);
            if (!curRt || rtYOff == 0) {
                curRt = getOrCreateRT(commands, dc->fbp, dc->fbw, needH);
                rtYOff = 0;
            }
            HwDepth *depth = curRt ? getOrCreateDepth(dc->zbp, curRt->lw, curRt->lh) : NULL;
            if (!curRt || !depth) {
                curFbp = ~0u;
                continue;
            }

            /* If CPU/IPU DMA wrote into this RT's VRAM (e.g. FMV backdrop behind 3D geometry),
             * upload those GS VRAM pixels into curRt->tex before starting the 3D render pass. */
            if (curRt->cpuDirty) {
                Uint64 tCd0 = SDL_GetPerformanceCounter();
                s_HwStats.cpuDirtys++;
                u32 lw = curRt->lw, lh = curRt->lh;
                u32 bytes = lw * lh * 4u;
                GsPages rtPages = { 0 };
                u32 base = curRt->fbp / 32u;
                u32 pCount = rtPageCount(curRt);
                if (base + pCount > 512u) pCount = base < 512u ? 512u - base : 0u;
                for (u32 p = base; p < base + pCount; p++) {
                    rtPages.bits[p / 64] |= 1ull << (p % 64);
                    s_CpuDirtyPages.bits[p / 64] &= ~(1ull << (p % 64));
                }
                textureRestore(&rtPages);
                if (!s_BgTex || s_BgW != lw || s_BgH != lh) {
                    if (s_BgTex) {
                        SDL_ReleaseGPUTexture(dev, s_BgTex);
                        s_VramBufBytes -= s_BgBytes;
                        s_BgBytes = 0;
                    }
                    SDL_GPUTextureCreateInfo bi = {
                        .type = SDL_GPU_TEXTURETYPE_2D,
                        .format = SDL_GPU_TEXTUREFORMAT_R8G8B8A8_UNORM,
                        .usage = SDL_GPU_TEXTUREUSAGE_SAMPLER,
                        .width = lw, .height = lh, .layer_count_or_depth = 1, .num_levels = 1,
                    };
                    s_BgTex = createGpuTexChecked(dev, &bi, 0, lw, lh);
                    s_BgW = s_BgTex ? lw : 0;
                    s_BgH = s_BgTex ? lh : 0;
                    if (s_BgTex) {
                        s_BgBytes = (u64)lw * (u64)lh * 4ull;
                        s_VramBufBytes += s_BgBytes;
                        vramTrackPeak();
                    }
                }
                if (bytes > s_BgTbSize) {
                    if (s_BgTb) SDL_ReleaseGPUTransferBuffer(dev, s_BgTb);
                    SDL_GPUTransferBufferCreateInfo ti = {
                        .usage = SDL_GPU_TRANSFERBUFFERUSAGE_UPLOAD,
                        .size = bytes,
                    };
                    s_BgTb = SDL_CreateGPUTransferBuffer(dev, &ti);
                    s_BgTbSize = s_BgTb ? bytes : 0;
                }
                u32 *dst = (s_BgTex && s_BgTb) ? SDL_MapGPUTransferBuffer(dev, s_BgTb, true) : NULL;
                if (dst) {
                u32 psm = dc->fpsm;
                for (u32 y = 0; y < lh; y++) {
                    u32 *row = dst + (size_t)y * lw;
                    for (u32 x = 0; x < lw; x++) {
                        u32 px = gsReadPixel(psm, curRt->fbp, curRt->fbw, x, y);
                        if (psm == PSMCT24) {
                            px = gsReadPixel(PSMCT32, curRt->fbp, curRt->fbw, x, y);
                        } else if (psm == 2u || psm == 10u) {
                            u32 r = (px & 0x1Fu) << 3;
                            u32 g = ((px >> 5) & 0x1Fu) << 3;
                            u32 b = ((px >> 10) & 0x1Fu) << 3;
                            u32 a = (px & 0x8000u) ? 0x80u : 0u;
                            px = r | (g << 8) | (b << 16) | (a << 24);
                        }
                        row[x] = px;
                    }
                }
                SDL_UnmapGPUTransferBuffer(dev, s_BgTb);
                SDL_GPUCopyPass *cp = SDL_BeginGPUCopyPass(commands);
                SDL_GPUTextureTransferInfo from = { .transfer_buffer = s_BgTb, .offset = 0 };
                SDL_GPUTextureRegion to = { .texture = s_BgTex, .w = lw, .h = lh, .d = 1 };
                SDL_UploadToGPUTexture(cp, &from, &to, true);
                SDL_EndGPUCopyPass(cp);
                SDL_GPUBlitInfo blit = {
                    .source = { .texture = s_BgTex, .w = lw, .h = lh },
                    .destination = { .texture = curRt->tex, .w = lw * (u32)gsScale, .h = lh * (u32)gsScale },
                    .load_op = SDL_GPU_LOADOP_DONT_CARE,
                    .filter = SDL_GPU_FILTER_LINEAR,
                };
                SDL_BlitGPUTexture(commands, &blit);
                }
                curRt->cpuDirty = 0;
                curRt->cleared = 1;
                s_HwStats.cpuDirtyTicks += SDL_GetPerformanceCounter() - tCd0;
            }

            if (needFeedbackCopy) {
                u32 fw = curRt->lw * (u32)gsScale, fh = curRt->lh * (u32)gsScale;
                if (!s_FeedbackScratch || s_FeedbackW != fw || s_FeedbackH != fh) {
                    if (s_FeedbackScratch) {
                        SDL_ReleaseGPUTexture(dev, s_FeedbackScratch);
                        s_VramBufBytes -= s_FeedbackBytes;
                        s_FeedbackBytes = 0;
                    }
                    SDL_GPUTextureCreateInfo fi = {
                        .type = SDL_GPU_TEXTURETYPE_2D,
                        .format = SDL_GPU_TEXTUREFORMAT_R8G8B8A8_UNORM,
                        .usage = SDL_GPU_TEXTUREUSAGE_COLOR_TARGET | SDL_GPU_TEXTUREUSAGE_SAMPLER,
                        .width = fw, .height = fh, .layer_count_or_depth = 1, .num_levels = 1,
                    };
                    s_FeedbackScratch = createGpuTexChecked(dev, &fi, 0, curRt->lw, curRt->lh);
                    s_FeedbackW = s_FeedbackScratch ? fw : 0;
                    s_FeedbackH = s_FeedbackScratch ? fh : 0;
                    if (s_FeedbackScratch) {
                        s_FeedbackBytes = (u64)fw * (u64)fh * 4ull;
                        s_VramBufBytes += s_FeedbackBytes;
                        vramTrackPeak();
                    }
                }
                if (s_FeedbackScratch) {
                    SDL_GPUBlitInfo blit = {
                        .source = { .texture = curRt->tex, .w = fw, .h = fh },
                        .destination = { .texture = s_FeedbackScratch, .w = fw, .h = fh },
                        .load_op = SDL_GPU_LOADOP_DONT_CARE,
                        .filter = SDL_GPU_FILTER_NEAREST,
                    };
                    SDL_BlitGPUTexture(commands, &blit);
                    s_FeedbackLastFrame = ffxFrameCount;
                    s_HwStats.feedbacks++;
                }
            }

            SDL_GPUColorTargetInfo colorTarget = {
                .texture = curRt->tex,
                .clear_color = { (float)(curRt->clearColor & 255u) / 255.0f, (float)(curRt->clearColor >> 8 & 255u) / 255.0f,
                                 (float)(curRt->clearColor >> 16 & 255u) / 255.0f, (float)(curRt->clearColor >> 24) / 255.0f },
                .load_op = curRt->cleared ? SDL_GPU_LOADOP_LOAD : SDL_GPU_LOADOP_CLEAR,
                .store_op = SDL_GPU_STOREOP_STORE,
            };
            SDL_GPUDepthStencilTargetInfo depthTarget = {
                .texture = depth->tex,
                .clear_depth = depth->clearDepth,
                .load_op = depth->cleared ? SDL_GPU_LOADOP_LOAD : SDL_GPU_LOADOP_CLEAR,
                .store_op = SDL_GPU_STOREOP_STORE,
                .stencil_load_op = SDL_GPU_LOADOP_DONT_CARE,
                .stencil_store_op = SDL_GPU_STOREOP_DONT_CARE,
            };
            curRt->cleared = 1;
            curRt->clearColor = 0;
            if (!curRt->drawn) {
                curRt->drawn = 1;
                s_RtGen++;
            }
            depth->cleared = 1;
            depth->clearDepth = 0.0f;
            depth->fbw = (u8)curRt->fbw;
            depth->zpsm = (u8)dc->zpsm;
            depth->drawn = 1;

            pass = SDL_BeginGPURenderPass(commands, &colorTarget, 1, &depthTarget);
            s_HwStats.passes++;
            u32 subH = curRt->lh - rtYOff;
            SDL_GPUViewport vp = { 0, (float)(rtYOff * (u32)gsScale), (float)(curRt->lw * (u32)gsScale), (float)(subH * (u32)gsScale), 0.0f, 1.0f };
            SDL_SetGPUViewport(pass, &vp);

            curFbp = dc->fbp;
            curFbw = dc->fbw;
            curZbp = dc->zbp;
            curRtIdx = (int)(curRt - s_RTs);
            curRtYOff = rtYOff;
            curPipeKey = ~0u;
            curFixAlpha = -1.0f;
            curScissor = (SDL_Rect){ -1, -1, -1, -1 };
            curTex = NULL;
            curSamplerIdx = 255;
            curIs3d = -1;
        }

        if ((int)dc->is3d != curIs3d) {
            SDL_GPUBufferBinding vb = { .buffer = dc->is3d ? s_StaticVb : s_VertBuffer, .offset = 0 };
            SDL_BindGPUVertexBuffers(pass, 0, &vb, 1);
            if (!dc->is3d) {
                u32 subH = curRt->lh - curRtYOff;
                float vpUniform[4] = { 2.0f / (float)curRt->lw, 2.0f / (float)subH, 0.0f, 0.0f };
                SDL_PushGPUVertexUniformData(commands, 0, vpUniform, sizeof(vpUniform));
            }
            curIs3d = (int)dc->is3d;
        }

        if (dc->pipeKey != curPipeKey) {
            SDL_BindGPUGraphicsPipeline(pass, getPipeline(dc->pipeKey));
            curPipeKey = dc->pipeKey;
        }
        if (dc->fixAlpha != curFixAlpha) {
            SDL_SetGPUBlendConstants(pass, (SDL_FColor){ dc->fixAlpha, dc->fixAlpha, dc->fixAlpha, dc->fixAlpha });
            curFixAlpha = dc->fixAlpha;
        }

        int sx0 = dc->scX0 * gsScale, sy0 = (dc->scY0 + (int)curRtYOff) * gsScale;
        int sx1 = dc->scX1 * gsScale, sy1 = (dc->scY1 + (int)curRtYOff) * gsScale;
        int maxW = (int)(curRt->lw * (u32)gsScale), maxH = (int)(curRt->lh * (u32)gsScale);
        if (sx0 < 0) sx0 = 0;
        if (sy0 < 0) sy0 = 0;
        if (sx1 > maxW) sx1 = maxW;
        if (sy1 > maxH) sy1 = maxH;
        if (sx1 <= sx0 || sy1 <= sy0) {
            continue;
        }
        u32 colorMask = (dc->pipeKey >> 8) & 0xFu;
        if (colorMask != 0 && curRtIdx >= 0) {
            curRt->fpsm = (u8)dc->fpsm;
            if (dc->fpsm == PSMCT32 && (colorMask & SDL_GPU_COLORCOMPONENT_A)) {
                curRt->hasAlpha = 1;
            }
            int lx0 = dc->scX0 < 0 ? 0 : dc->scX0;
            int ly0 = dc->scY0 + (int)curRtYOff;
            if (ly0 < 0) ly0 = 0;
            int lx1 = dc->scX1 > (int)curRt->lw ? (int)curRt->lw : dc->scX1;
            int ly1 = dc->scY1 + (int)curRtYOff;
            if (ly1 > (int)curRt->lh) ly1 = (int)curRt->lh;
            if (lx1 > lx0 && ly1 > ly0 &&
                (curRt != ownerRt || lx0 != ownerSc.x || ly0 != ownerSc.y ||
                 (lx1 - lx0) != ownerSc.w || (ly1 - ly0) != ownerSc.h || dc->fpsm != ownerPsm)) {
                GsPages dp = { 0 };
                gsPagesOf(&dp, dc->fpsm, curRt->fbp, curRt->fbw, (u32)lx0, (u32)ly0, (u32)(lx1 - lx0), (u32)(ly1 - ly0));
                for (int w = 0; w < GS_PAGES / 64; w++) {
                    u64 bits = dp.bits[w];
                    while (bits) {
                        unsigned int bit = (unsigned int)__builtin_ctzll(bits);
                        s_PageOwner[w * 64 + (int)bit] = (s16)curRtIdx;
                        bits &= bits - 1;
                    }
                }
                ownerRt = curRt;
                ownerSc = (SDL_Rect){ lx0, ly0, lx1 - lx0, ly1 - ly0 };
                ownerPsm = dc->fpsm;
            }
        }
        SDL_Rect sc = { sx0, sy0, sx1 - sx0, sy1 - sy0 };
        if (sc.x != curScissor.x || sc.y != curScissor.y || sc.w != curScissor.w || sc.h != curScissor.h) {
            SDL_SetGPUScissor(pass, &sc);
            curScissor = sc;
        }

        SDL_GPUTexture *tex = s_WhiteTex;
        float texW = dc->texW, texH = dc->texH;
        u32 fragFlagsZ = dc->fragFlagsZ;
        float minu = dc->minu, maxu = dc->maxu, minv = dc->minv, maxv = dc->maxv;
        if (dc->gsFlags & GS_TEXTURE) {
            if (dc->texIsRt == 2) {
                if (s_PauseSnapTex && s_PauseSnapScale == gsScale) {
                    tex = s_PauseSnapTex;
                    texW = (float)s_PauseSnapW;
                    texH = (float)s_PauseSnapH;
                }
            } else if (dc->texIsRt) {
                if (needFeedbackCopy && s_FeedbackScratch) {
                    tex = s_FeedbackScratch;
                    texW = (float)curRt->lw;
                    texH = (float)curRt->lh;
                } else {
                    u32 srcYOff = 0;
                    HwRT *srcRt = findRTSub(dc->texRtFbp, 0, &srcYOff);
                    if (srcRt && srcRt->tex && srcRt->drawn && srcRt->scale == gsScale) {
                        tex = srcRt->tex;
                        texW = (float)srcRt->lw;
                        texH = (float)srcRt->lh;
                        if (srcYOff > 0 || (u32)dc->texH < srcRt->lh) {
                            u32 wmt = (fragFlagsZ >> 2u) & 3u;
                            u32 th = (u32)dc->texH;
                            if (wmt == 0u && th > 0 && (th & (th - 1u)) == 0 && (srcYOff & (th - 1u)) == 0) {
                                fragFlagsZ = (fragFlagsZ & ~(3u << 2u)) | (3u << 2u);
                                minv = (float)(th - 1u);
                                maxv = (float)srcYOff;
                            } else if (wmt == 1u && th > 0) {
                                fragFlagsZ = (fragFlagsZ & ~(3u << 2u)) | (2u << 2u);
                                minv = (float)srcYOff;
                                maxv = (float)(srcYOff + th - 1u);
                            }
                        }
                        if ((u32)dc->texW < srcRt->lw) {
                            u32 wms = fragFlagsZ & 3u;
                            u32 tw = (u32)dc->texW;
                            if (wms == 0u && tw > 0 && (tw & (tw - 1u)) == 0) {
                                fragFlagsZ = (fragFlagsZ & ~3u) | 3u;
                                minu = (float)(tw - 1u);
                                maxu = 0.0f;
                            } else if (wms == 1u && tw > 0) {
                                fragFlagsZ = (fragFlagsZ & ~3u) | 2u;
                                minu = 0.0f;
                                maxu = (float)(tw - 1u);
                            }
                        }
                    }
                }
            } else if (dc->texCacheSlot != ~0u && s_TexCache[dc->texCacheSlot].gpuTex) {
                tex = s_TexCache[dc->texCacheSlot].gpuTex;
            }
        }
        u8 sampIdx = dc->samplerIdx & 31;
        if (tex != curTex || sampIdx != curSamplerIdx) {
            SDL_GPUTextureSamplerBinding bind = { .texture = tex, .sampler = s_Samplers[sampIdx] };
            SDL_BindGPUFragmentSamplers(pass, 0, &bind, 1);
            curTex = tex;
            curSamplerIdx = sampIdx;
        }

        if (dc->is3d) {
            const HwUniform3d *u = &s_Uniforms3d[dc->uniform3dIdx];
            float invW = 2.0f / (float)curRt->lw;
            float invH = 2.0f / (float)curRt->lh;
            struct {
                float mvp[16];
                float vp[4];
                float fogTex[4];
                float texSize[4];
                float tint[4];
                float bias[4];
                float envMat[16];
            } vu;
            memcpy(vu.mvp, u->mvp, sizeof(vu.mvp));
            vu.vp[0] = invW;
            vu.vp[1] = invH;
            float halfPx = 0.5f / (float)gsScale;
            vu.vp[2] = (u->ofxPx - halfPx) * invW + 1.0f;
            vu.vp[3] = 1.0f + (u->ofyPx - halfPx) * invH;
            vu.fogTex[0] = u->fog0 * (1.0f / 255.0f);
            vu.fogTex[1] = u->fog1 * (1.0f / 255.0f);
            vu.fogTex[2] = u->invZMax;
            vu.fogTex[3] = u->envEnabled;
            vu.texSize[0] = texW;
            vu.texSize[1] = texH;
            vu.texSize[2] = u->colorAnimWeight;
            vu.texSize[3] = 0.0f;
            memcpy(vu.tint, u->tint, sizeof(vu.tint));
            memcpy(vu.bias, u->bias, sizeof(vu.bias));
            memcpy(vu.envMat, u->envMat, sizeof(vu.envMat));
            SDL_PushGPUVertexUniformData(commands, 0, &vu, sizeof(vu));
        }

        u32 fixByte = (dc->pipeKey & 31u) == HW_BLEND_FIX_ALPHA ? (u32)(dc->fixAlpha * 128.0f + 0.5f) : 0u;
        struct {
            u32 flags[4];
            float texSize[4];
            float texClamp[4];
        } fu = {
            .flags = { dc->gsFlags, dc->fragFlagsY, fragFlagsZ | (dc->texIsRt == 1 ? 128u : 0u), (dc->fogcol & 0xFFFFFFu) | fixByte << 24 },
            .texSize = { texW, texH, texW > 0.0f ? 1.0f / texW : 1.0f, texH > 0.0f ? 1.0f / texH : 1.0f },
            .texClamp = { minu, maxu, minv, maxv },
        };
        /* Exact PS2 AFAIL=FB_ONLY (afail==1) with depth write: two-pass so translucent hair/fur edges
         * do NOT pollute the depth buffer and punch holes through underlying hair/fur layers. */
        u32 ate = (dc->fragFlagsY >> 2u) & 1u;
        u32 atst = (dc->fragFlagsY >> 3u) & 7u;
        u32 afail = (dc->fragFlagsY >> 6u) & 3u;
        u32 zwrite = (dc->pipeKey >> 7u) & 1u;
        if (ate && afail == 1u && atst >= 2u && zwrite) {
            /* Pass 1: opaque passing pixels (writes color + depth) */
            fu.flags[1] = dc->fragFlagsY | (1u << 18u);
            SDL_PushGPUFragmentUniformData(commands, 0, &fu, sizeof(fu));
            SDL_DrawGPUPrimitives(pass, dc->vertCount, 1, dc->firstVert, 0);
            /* Pass 2: translucent failing pixels (writes color only, depth write disabled) */
            u32 noZKey = dc->pipeKey & ~(1u << 7u);
            SDL_BindGPUGraphicsPipeline(pass, getPipeline(noZKey));
            curPipeKey = noZKey;
            fu.flags[1] = dc->fragFlagsY | (2u << 18u);
            SDL_PushGPUFragmentUniformData(commands, 0, &fu, sizeof(fu));
            SDL_DrawGPUPrimitives(pass, dc->vertCount, 1, dc->firstVert, 0);
            s_HwStats.draws += 2;
            s_HwStats.verts += dc->vertCount * 2;
        } else if (dc->isOver) {
            /* Cs * As + Cd * (1 - As) with As up to 2: the hardware clips Cs * As before it takes Cd * (As - 1) away. Pixels up to
             * As = 1 are drawn as usual; for the others the part above 1 is added in a pass of its own. */
            static const struct { u32 blend, alphaMode, side, z; } passes[] = {
                { HW_BLEND_SRC_ALPHA, 1, 1, 1 }, { HW_BLEND_SRC_ALPHA_OVER, 4, 2, 1 }, { HW_BLEND_ADD_SRC, 5, 2, 0 },
            };
            for (u32 k = 0; k < 3; k++) {
                u32 key = (dc->pipeKey & ~31u) | passes[k].blend | 1u << 12;
                if (!passes[k].z) {
                    key &= ~(1u << 7);
                }
                SDL_BindGPUGraphicsPipeline(pass, getPipeline(key));
                curPipeKey = key;
                fu.flags[1] = (dc->fragFlagsY & ~(7u << 20)) | passes[k].alphaMode << 20 | passes[k].side << 23;
                SDL_PushGPUFragmentUniformData(commands, 0, &fu, sizeof(fu));
                SDL_DrawGPUPrimitives(pass, dc->vertCount, 1, dc->firstVert, 0);
            }
            s_HwStats.draws += 3;
            s_HwStats.verts += dc->vertCount * 3;
        } else {
            SDL_PushGPUFragmentUniformData(commands, 0, &fu, sizeof(fu));
            SDL_DrawGPUPrimitives(pass, dc->vertCount, 1, dc->firstVert, 0);
            s_HwStats.draws++;
            s_HwStats.verts += dc->vertCount;
        }
    }

    if (pass) {
        SDL_EndGPURenderPass(pass);
    }
    s_VertCount = 0;
    s_DrawCount = 0;
    s_SubmitRound++;
    s_Uniform3dCount = 0;
    s_PendingStaticCount = 0;
    s_StaticStagingCount = 0;
    /* Many small meshes fill the table long before the vertex buffer: from then on new places had holes in the ground. */
    if (s_StaticFull || s_StaticVertCursor > (STATIC_VB_CAP * 3) / 4 || s_StaticMeshCount > STATIC_MESH_CAP / 2) {
        SDL_WaitForGPUIdle(dev);
        memset(s_StaticMeshes, 0, sizeof(s_StaticMeshes));
        s_StaticVertCursor = 0;
        s_StaticMeshCount = 0;
        s_StaticFull = 0;
    }
    s_PendingTexCount = 0;
    s_TexStagingSize = 0;
    s_HwStats.recordTicks += SDL_GetPerformanceCounter() - tRec0;
}

static void hwSubmitOnMain(void *unused)
{
    (void)unused;
    SDL_GPUDevice *dev = sdlDevice();
    if (s_DrawCount) {
        SDL_GPUCommandBuffer *commands = SDL_AcquireGPUCommandBuffer(dev);
        if (!commands) {
            ffxFatal("hw: acquire cmd failed: %s", SDL_GetError());
        }
        hwRecord(commands);
        hwSendCommands(commands, 0);
    }
    hwReclaimIdle(dev, RT_IDLE_FRAMES, DEPTH_IDLE_FRAMES, TEX_VRAM_BUDGET, 1);
}

static void hwReclaimOnMain(void *unused)
{
    (void)unused;
    s_NeedReclaim = 0;
    if (s_HwOpen && sdlDevice()) {
        hwReclaimIdle(sdlDevice(), RT_IDLE_FRAMES, DEPTH_IDLE_FRAMES, TEX_VRAM_BUDGET, 1);
    }
}

/* ---- FfxRenderer callbacks ---- */

static void hwOpenOnMain(void *arg)
{
    const char **error = arg;
    SDL_GPUDevice *dev = sdlDevice();

    if (!dev) {
        *error = sdlDeviceError();
        return;
    }
    gpuEnsurePostPipelines();
    if (!s_VertShader) {
        SDL_GPUShaderCreateInfo vi = { .stage = SDL_GPU_SHADERSTAGE_VERTEX, .num_uniform_buffers = 1 };
        gpuShaderCode(&vi, hw_vert_spv, sizeof(hw_vert_spv), hw_vert_msl, hw_vert_hlsl, "vs_5_1");
        if (vi.code) {
            s_VertShader = SDL_CreateGPUShader(dev, &vi);
            gpuFreeCode(&vi);
        }
    }
    if (!s_Vert3dShader) {
        SDL_GPUShaderCreateInfo vi = { .stage = SDL_GPU_SHADERSTAGE_VERTEX, .num_uniform_buffers = 1 };
        gpuShaderCode(&vi, hw_vert_3d_spv, sizeof(hw_vert_3d_spv), hw_vert_3d_msl, hw_vert_3d_hlsl, "vs_5_1");
        if (vi.code) {
            s_Vert3dShader = SDL_CreateGPUShader(dev, &vi);
            gpuFreeCode(&vi);
        }
    }
    if (!s_FragShader) {
        SDL_GPUShaderCreateInfo fi = { .stage = SDL_GPU_SHADERSTAGE_FRAGMENT, .num_samplers = 1, .num_uniform_buffers = 1 };
        gpuShaderCode(&fi, hw_frag_spv, sizeof(hw_frag_spv), hw_frag_msl, hw_frag_hlsl, "ps_5_1");
        if (fi.code) {
            s_FragShader = SDL_CreateGPUShader(dev, &fi);
            gpuFreeCode(&fi);
        }
    }
    if (!s_FragOpaqueShader) {
        SDL_GPUShaderCreateInfo fi = { .stage = SDL_GPU_SHADERSTAGE_FRAGMENT, .num_samplers = 1, .num_uniform_buffers = 1 };
        gpuShaderCode(&fi, hw_frag_opaque_spv, sizeof(hw_frag_opaque_spv), hw_frag_opaque_msl, hw_frag_opaque_hlsl, "ps_5_1");
        if (fi.code) {
            s_FragOpaqueShader = SDL_CreateGPUShader(dev, &fi);
            gpuFreeCode(&fi);
        }
    }
    if (!s_VertShader || !s_Vert3dShader || !s_FragShader || !s_FragOpaqueShader) {
        *error = "hw shader compilation failed";
        return;
    }
    s_DepthReadSupported =
        SDL_GPUTextureSupportsFormat(dev, SDL_GPU_TEXTUREFORMAT_D32_FLOAT, SDL_GPU_TEXTURETYPE_2D,
                                     SDL_GPU_TEXTUREUSAGE_DEPTH_STENCIL_TARGET | SDL_GPU_TEXTUREUSAGE_SAMPLER) &&
        SDL_GPUTextureSupportsFormat(dev, SDL_GPU_TEXTUREFORMAT_R32_FLOAT, SDL_GPU_TEXTURETYPE_2D,
                                     SDL_GPU_TEXTUREUSAGE_COLOR_TARGET);
    if (s_DepthReadSupported && !s_DepthCopyPipe) {
        SDL_GPUShader *vs = NULL, *fs = NULL;
        SDL_GPUShaderCreateInfo vi = { .stage = SDL_GPU_SHADERSTAGE_VERTEX };
        gpuShaderCode(&vi, fullscreen_spv, sizeof(fullscreen_spv), fullscreen_msl, fullscreen_hlsl, "vs_5_1");
        if (vi.code) {
            vs = SDL_CreateGPUShader(dev, &vi);
            gpuFreeCode(&vi);
        }
        SDL_GPUShaderCreateInfo fi = { .stage = SDL_GPU_SHADERSTAGE_FRAGMENT, .num_samplers = 1, .num_uniform_buffers = 1 };
        gpuShaderCode(&fi, depth_copy_spv, sizeof(depth_copy_spv), depth_copy_msl, depth_copy_hlsl, "ps_5_1");
        if (fi.code) {
            fs = SDL_CreateGPUShader(dev, &fi);
            gpuFreeCode(&fi);
        }
        if (vs && fs) {
            SDL_GPUColorTargetDescription target = { .format = SDL_GPU_TEXTUREFORMAT_R32_FLOAT };
            SDL_GPUGraphicsPipelineCreateInfo pi = {
                .vertex_shader = vs,
                .fragment_shader = fs,
                .primitive_type = SDL_GPU_PRIMITIVETYPE_TRIANGLELIST,
                .rasterizer_state = { .fill_mode = SDL_GPU_FILLMODE_FILL, .cull_mode = SDL_GPU_CULLMODE_NONE },
                .target_info = { .color_target_descriptions = &target, .num_color_targets = 1 },
            };
            s_DepthCopyPipe = SDL_CreateGPUGraphicsPipeline(dev, &pi);
        }
        if (vs) SDL_ReleaseGPUShader(dev, vs);
        if (fs) SDL_ReleaseGPUShader(dev, fs);
        if (!s_DepthCopyPipe) {
            s_DepthReadSupported = 0;
        }
    }
    if (!s_WhiteTex) {
        SDL_GPUTextureCreateInfo wi = {
            .type = SDL_GPU_TEXTURETYPE_2D,
            .format = SDL_GPU_TEXTUREFORMAT_R8G8B8A8_UNORM,
            .usage = SDL_GPU_TEXTUREUSAGE_SAMPLER,
            .width = 1, .height = 1, .layer_count_or_depth = 1, .num_levels = 1,
        };
        s_WhiteTex = SDL_CreateGPUTexture(dev, &wi);
        SDL_GPUTransferBufferCreateInfo ti = { .usage = SDL_GPU_TRANSFERBUFFERUSAGE_UPLOAD, .size = 4 };
        SDL_GPUTransferBuffer *tb = SDL_CreateGPUTransferBuffer(dev, &ti);
        u32 white = 0xFFFFFFFFu;
        memcpy(SDL_MapGPUTransferBuffer(dev, tb, false), &white, 4);
        SDL_UnmapGPUTransferBuffer(dev, tb);
        SDL_GPUCommandBuffer *cmd = SDL_AcquireGPUCommandBuffer(dev);
        SDL_GPUCopyPass *cp = SDL_BeginGPUCopyPass(cmd);
        SDL_GPUTextureTransferInfo from = { .transfer_buffer = tb, .offset = 0 };
        SDL_GPUTextureRegion to = { .texture = s_WhiteTex, .w = 1, .h = 1, .d = 1 };
        SDL_UploadToGPUTexture(cp, &from, &to, false);
        SDL_EndGPUCopyPass(cp);
        SDL_SubmitGPUCommandBuffer(cmd);
        SDL_ReleaseGPUTransferBuffer(dev, tb);
    }
    ensureSamplers();
    memset(&s_DrawnPages, 0, sizeof(s_DrawnPages));
    memset(&s_DrawnDepthPages, 0, sizeof(s_DrawnDepthPages));
    memset(&s_CpuDirtyPages, 0, sizeof(s_CpuDirtyPages));
    memset(&s_HighWrittenPages, 0, sizeof(s_HighWrittenPages));
    memset(s_RtDrawnPageMask, 0, sizeof(s_RtDrawnPageMask));
    memset(s_PageOwner, -1, sizeof(s_PageOwner));
    for (int i = 0; i < MAX_RTS; i++) {
        s_RTs[i].drawn = 0;
        s_RTs[i].cleared = 0;
        s_RTs[i].hasAlpha = 0;
    }
    for (int i = 0; i < MAX_DEPTHS; i++) {
        s_Depths[i].cleared = 0;
    }
    memset(s_DepthTrack, 0, sizeof(s_DepthTrack));
    memset(s_ColorTrack, 0, sizeof(s_ColorTrack));
}

static const char *hwOpen(void)
{
    const char *error = NULL;
    if (!sdlRunning()) {
        return "the program was not started with a window or this renderer";
    }
    sdlCall(hwOpenOnMain, &error);
    s_HwOpen = !error;
    return error;
}

static void hwClose(void)
{
    if (s_DrawCount) {
        sdlCall(hwSubmitOnMain, NULL);
    }
    s_HwOpen = 0;
}

int hwGpuIsOpen(void)
{
    return s_HwOpen;
}

static u32 packRgba(const u8 rgba[4])
{
    return (u32)rgba[0] | ((u32)rgba[1] << 8) | ((u32)rgba[2] << 16) | ((u32)rgba[3] << 24);
}

static void markDrawn(const GsState *s, const GsWindow *win)
{
    GsPages framePages = { 0 };
    u32 fbw = s->fbw ? s->fbw : 8u;
    int lw = (int)(fbw * 64u);
    int lh = lw <= 768 ? 576 : 512;
    int x0 = win->x0 < 0 ? 0 : win->x0;
    int y0 = win->y0 < 0 ? 0 : win->y0;
    int x1 = win->x1 > lw ? lw : win->x1;
    int y1 = win->y1 > lh ? lh : win->y1;

    if (x1 > x0 && y1 > y0) {
        gsPagesOf(&framePages, s->fpsm, s->fbp, fbw, (u32)x0, (u32)y0, (u32)(x1 - x0), (u32)(y1 - y0));
        if ((s->test & (1u << 16)) && (s->flags & GS_Z_WRITE)) {
            GsPages zPages = { 0 };
            gsPagesOf(&zPages, s->zpsm, s->zbp, fbw, (u32)x0, (u32)y0, (u32)(x1 - x0), (u32)(y1 - y0));
            for (int i = 0; i < GS_PAGES / 64; i++) {
                s_DrawnDepthPages.bits[i] |= zPages.bits[i];
            }
        }
    }
    for (int i = 0; i < GS_PAGES / 64; i++) {
        s_DrawnPages.bits[i] |= framePages.bits[i];
        s_CpuDirtyPages.bits[i] &= ~framePages.bits[i];
        if (s->fpsm == PSMCT32 && (s->fbmsk >> 24) != 0xFFu) {
            s_HighWrittenPages.bits[i] &= ~framePages.bits[i];
        }
    }
    if (s->fbp / 32u < GS_PAGES) {
        u32 fp = s->fbp / 32u;
        s_RtDrawnPageMask[fp / 64] |= 1ull << (fp % 64);
    }
}

/* For the fragment shader: the texture is a render target. Seen as PSMCT24, its alpha comes from TEXA. */
static u32 rtTextureFlags(const GsState *s)
{
    return s->tpsm == PSMCT24 ? 16u | 32u | (s->flags & GS_AEM ? 64u : 0u) | (s->ta0 & 255u) << 8 : 16u;
}

static GsVertex lerpGsVertex(const GsVertex *a, const GsVertex *b, float t)
{
    GsVertex m = *a;
    m.x = (s32)((float)a->x + (float)(b->x - a->x) * t + 0.5f);
    m.y = (s32)((float)a->y + (float)(b->y - a->y) * t + 0.5f);
    m.z = (u32)((double)a->z + ((double)b->z - (double)a->z) * (double)t + 0.5);
    for (int i = 0; i < 3; i++) {
        m.rgba[i] = (u8)((float)a->rgba[i] + (float)((int)b->rgba[i] - (int)a->rgba[i]) * t + 0.5f);
    }
    m.rgba[3] = 128u;
    m.fog = (u8)((float)a->fog + (float)((int)b->fog - (int)a->fog) * t + 0.5f);
    return m;
}

static void hwDrawVertices(const GsState *s, u32 stateGen, const u32 *palette, u32 paletteKey, int kind, const void *vertsPtr, int gouraud, const void *windowPtr)
{
    const GsVertex *v = (const GsVertex *)vertsPtr;
    const GsWindow *win = (const GsWindow *)windowPtr;

    /* Split untextured src-alpha triangles that straddle As=128 so <=128 uses
     * HW_BLEND_SRC_ALPHA and >=128 uses HW_BLEND_SRC_ALPHA_OVER (only when
     * max(rgb)*max(alpha) <= 255*128 so shader output Cs*(1+t) never clips). */
    if (kind == GS_TRIANGLE && gouraud && !(s->flags & GS_TEXTURE) && (s->flags & GS_BLEND) &&
        (s->alpha & 0xFFu) == 0x44u) {
        u32 maxRgb = 0, maxA = 0;
        for (int k = 0; k < 3; k++) {
            if (v[k].rgba[0] > maxRgb) maxRgb = v[k].rgba[0];
            if (v[k].rgba[1] > maxRgb) maxRgb = v[k].rgba[1];
            if (v[k].rgba[2] > maxRgb) maxRgb = v[k].rgba[2];
            if (v[k].rgba[3] > maxA) maxA = v[k].rgba[3];
        }
        int o0 = v[0].rgba[3] > 128u, o1 = v[1].rgba[3] > 128u, o2 = v[2].rgba[3] > 128u;
        int u0 = v[0].rgba[3] < 128u, u1 = v[1].rgba[3] < 128u, u2 = v[2].rgba[3] < 128u;
        if (maxRgb * maxA <= 255u * 128u && (o0 || o1 || o2) && (u0 || u1 || u2)) {
            if ((o0 + o1 + o2) == 1 && (u0 + u1 + u2) == 1) {
                /* One vertex >128, one <128, one ==128: single cut into 2 triangles */
                int hi = o0 ? 0 : o1 ? 1 : 2;
                int lo = u0 ? 0 : u1 ? 1 : 2;
                int eq = 3 - hi - lo;
                float t = (128.0f - (float)v[lo].rgba[3]) / (float)((int)v[hi].rgba[3] - (int)v[lo].rgba[3]);
                GsVertex m = lerpGsVertex(&v[lo], &v[hi], t);
                GsVertex tri1[3] = { v[lo], m, v[eq] };
                GsVertex tri2[3] = { m, v[hi], v[eq] };
                hwDrawVertices(s, stateGen, palette, paletteKey, kind, tri1, gouraud, windowPtr);
                hwDrawVertices(s, stateGen, palette, paletteKey, kind, tri2, gouraud, windowPtr);
                return;
            }
            int lone = ((o0 + o1 + o2) == 1) ? (o0 ? 0 : o1 ? 1 : 2) : (u0 ? 0 : u1 ? 1 : 2);
            int p = (lone + 1) % 3, q = (lone + 2) % 3;
            float t1 = (128.0f - (float)v[lone].rgba[3]) / (float)((int)v[p].rgba[3] - (int)v[lone].rgba[3]);
            float t2 = (128.0f - (float)v[lone].rgba[3]) / (float)((int)v[q].rgba[3] - (int)v[lone].rgba[3]);
            GsVertex m1 = lerpGsVertex(&v[lone], &v[p], t1);
            GsVertex m2 = lerpGsVertex(&v[lone], &v[q], t2);
            GsVertex tri1[3] = { v[lone], m1, m2 };
            GsVertex tri2[3] = { m1, v[p], v[q] };
            GsVertex tri3[3] = { m1, v[q], m2 };
            hwDrawVertices(s, stateGen, palette, paletteKey, kind, tri1, gouraud, windowPtr);
            hwDrawVertices(s, stateGen, palette, paletteKey, kind, tri2, gouraud, windowPtr);
            hwDrawVertices(s, stateGen, palette, paletteKey, kind, tri3, gouraud, windowPtr);
            return;
        }
    }

    float invZMaxF = s->zpsm == PSMZ32 ? (1.0f / 4294967295.0f) : s->zpsm == PSMZ24 ? (1.0f / 16777215.0f) : (1.0f / 65535.0f);
    float texW = (float)(1u << s->tw);
    float texH = (float)(1u << s->th);
    int fixedUv = (s->flags & GS_FIXED_UV) != 0;

    /* Ensure room for up to 6 vertices directly in s_Verts (avoids tmp + memcpy per primitive) */
    if (s_VertCount + 6 > s_VertRoom) {
        s_Verts = growArray(s_Verts, &s_VertRoom, s_VertCount + 6, sizeof(*s_Verts));
    }
    HwVertex *out = s_Verts + s_VertCount;
    u32 nVerts = 0;

    float halfPx = (!fixedUv && (kind == GS_TRIANGLE || kind == GS_LINE)) ? (0.5f / (float)gsScale) : 0.0f;
#define MAKE_V(dst, srcV, colorV) do { \
    (dst).x = (float)((srcV).x - win->ofx) * (1.0f / 16.0f) + halfPx; \
    (dst).y = (float)((srcV).y - win->ofy) * (1.0f / 16.0f) + halfPx; \
    float zn = (float)(colorV).z * invZMaxF; \
    (dst).z = zn > 1.0f ? 1.0f : zn < 0.0f ? 0.0f : zn; \
    if (fixedUv) { \
        (dst).q = 1.0f; \
        (dst).u = (float)(srcV).u * (1.0f / 16.0f); \
        (dst).v = (float)(srcV).v * (1.0f / 16.0f); \
    } else { \
        (dst).q = (srcV).q; \
        (dst).u = (srcV).s * texW; \
        (dst).v = (srcV).t * texH; \
    } \
    (dst).fog = (float)(colorV).fog * (1.0f / 255.0f); \
    (dst).pad = 0.0f; \
    (dst).rgba = packRgba((colorV).rgba); \
} while (0)

    if (kind == GS_TRIANGLE) {
        MAKE_V(out[0], v[0], gouraud ? v[0] : v[2]);
        MAKE_V(out[1], v[1], gouraud ? v[1] : v[2]);
        MAKE_V(out[2], v[2], v[2]);
        if (!gouraud) {
            float z0 = (float)v[0].z * invZMaxF, z1 = (float)v[1].z * invZMaxF;
            out[0].z = z0 > 1.0f ? 1.0f : z0 < 0.0f ? 0.0f : z0;
            out[1].z = z1 > 1.0f ? 1.0f : z1 < 0.0f ? 0.0f : z1;
            out[0].fog = (float)v[0].fog * (1.0f / 255.0f);
            out[1].fog = (float)v[1].fog * (1.0f / 255.0f);
        }
        /* For axis-aligned 2D UV quads (e.g. PAUSE sprite, dialog glyphs) drawn with linear
         * magnification at >1x scale, inset integer UV bounds by 0.5 texel so bilinear filtering
         * cannot bleed adjacent rows/columns from the texture atlas (matches gs_setup limitTriangle). */
        if (fixedUv && gsScale > 1 && (s->wms != 2 || s->wmt != 2)) {
            float uMin = out[0].u, uMax = out[0].u, vMin = out[0].v, vMax = out[0].v;
            for (int k = 1; k < 3; k++) {
                if (out[k].u < uMin) uMin = out[k].u;
                if (out[k].u > uMax) uMax = out[k].u;
                if (out[k].v < vMin) vMin = out[k].v;
                if (out[k].v > vMax) vMax = out[k].v;
            }
            if (uMax - uMin >= 2.0f && vMax - vMin >= 2.0f) {
                for (int k = 0; k < 3; k++) {
                    int uf = v[k].u & 15, vf = v[k].v & 15;
                    if (out[k].u == uMin && uf == 0) out[k].u += 0.5f;
                    else if (out[k].u == uMax && (uf == 0 || uf == 8)) out[k].u -= (uf == 8 ? 1.0f : 0.5f);
                    if (out[k].v == vMin && vf == 0) out[k].v += 0.5f;
                    else if (out[k].v == vMax && (vf == 0 || vf == 8)) out[k].v -= (vf == 8 ? 1.0f : 0.5f);
                }
            }
        }
        nVerts = 3;
    } else if (kind == GS_SPRITE) {
        HwVertex a, b;
        MAKE_V(a, v[0], v[1]);
        MAKE_V(b, v[1], v[1]);
        /* The GS rounds the edges of a sprite up (ceil16 in gs_setup.c). One over the whole window from -0.5 to 511.5 fills
         * 0..511; at a higher resolution half a pixel at the right and the bottom would keep an old picture, so such a sprite is
         * rounded to whole pixels of the PS2. Everything else keeps the finer place, or letters and windows would move. */
        float unit = b.x - a.x >= (float)(win->x1 - win->x0) - 1.0f && b.y - a.y >= (float)(win->y1 - win->y0) - 1.0f ? 1.0f : (float)gsScale;
        a.x = ceilf(a.x * unit) / unit;
        a.y = ceilf(a.y * unit) / unit;
        b.x = ceilf(b.x * unit) / unit;
        b.y = ceilf(b.y * unit) / unit;
        if (ffxPauseSnapStrip >= 0 && ffxPauseSnapStrip < 13 &&
            s_PauseSnapValid && s_PauseSnapScale == gsScale && gsScale > 1 && (s->flags & GS_TEXTURE)) {
            a.u = 0.0f;
            b.u = 512.0f;
            a.v = (float)(ffxPauseSnapStrip * 32);
            b.v = (float)((ffxPauseSnapStrip + 1) * 32);
        } else if (fixedUv && (s->flags & GS_TEXTURE)) {
            int uf0 = v[0].u & 15, uf1 = v[1].u & 15, vf0 = v[0].v & 15, vf1 = v[1].v & 15;
            /* PS2 GS_SPRITE evaluates UV at integer pixel corners (floor), so FFX adds +15/16
             * to the bottom-right UV (e.g. 512.9375, 416.9375 for 512x416 motion blur). On a GPU
             * evaluating at pixel centers (+0.5), that +15/16 shifts the right/bottom halves by
             * +1 px per frame and wraps y=415 to y=0. Strip the +15/16 padding so 1:1 stays exact. */
            if (uf1 == 15 && b.u - a.u >= 2.0f) {
                b.u -= 15.0f / 16.0f;
                uf1 = 0;
            }
            if (vf1 == 15 && b.v - a.v >= 2.0f) {
                b.v -= 15.0f / 16.0f;
                vf1 = 0;
            }
            /* Only inset 2D atlas sprites at >1x when linear filtering is active and not sampling a GPU RT. */
            int isRtTex = 0;
            if (!(s->flags & GS_INDEXED)) {
                u32 tp = s->tbp0 / 32u;
                if ((s->tbp0 % 32u == 0 && tp < GS_PAGES && ((s_RtDrawnPageMask[tp / 64] >> (tp % 64)) & 1ull)) ||
                    (findRT(s->tbp0, 0) && findRT(s->tbp0, 0)->drawn)) {
                    isRtTex = 1;
                }
            }
            int isLinear = (s->flags & GS_MAG_LINEAR) || (s->mmin >= 1);
            if (gsScale > 1 && isLinear && !isRtTex && (s->wms != 2 || s->wmt != 2)) {
                if (b.u - a.u >= 2.0f) {
                    if (uf0 == 0) a.u += 0.5f;
                    if (uf1 == 0 || uf1 == 8) b.u -= (uf1 == 8 ? 1.0f : 0.5f);
                }
                if (b.v - a.v >= 2.0f) {
                    if (vf0 == 0) a.v += 0.5f;
                    if (vf1 == 0 || vf1 == 8) b.v -= (vf1 == 8 ? 1.0f : 0.5f);
                }
            }
        }
        HwVertex tr = a; tr.x = b.x; tr.u = b.u;
        HwVertex bl = a; bl.y = b.y; bl.v = b.v;
        out[0] = a;  out[1] = tr; out[2] = bl;
        out[3] = tr; out[4] = b;  out[5] = bl;
        nVerts = 6;
    } else if (kind == GS_LINE) {
        HwVertex a, b;
        MAKE_V(a, v[0], gouraud ? v[0] : v[1]);
        MAKE_V(b, v[1], v[1]);
        if (!gouraud) {
            float z0 = (float)v[0].z * invZMaxF;
            a.z = z0 > 1.0f ? 1.0f : z0 < 0.0f ? 0.0f : z0;
        }
        float dx = b.x - a.x, dy = b.y - a.y;
        float len = sqrtf(dx * dx + dy * dy);
        float nx = len > 1e-4f ? (-dy / len) * 0.5f : 0.0f;
        float ny = len > 1e-4f ? (dx / len) * 0.5f : 0.5f;
        HwVertex a0 = a, a1 = a, b0 = b, b1 = b;
        a0.x += nx; a0.y += ny; a1.x -= nx; a1.y -= ny;
        b0.x += nx; b0.y += ny; b1.x -= nx; b1.y -= ny;
        out[0] = a0; out[1] = b0; out[2] = a1;
        out[3] = b0; out[4] = b1; out[5] = a1;
        nVerts = 6;
    } else { /* GS_POINT */
        HwVertex a;
        MAKE_V(a, v[0], v[0]);
        HwVertex v0 = a, v1 = a, v2 = a, v3 = a;
        v0.x -= 0.5f; v0.y -= 0.5f;
        v1.x += 0.5f; v1.y -= 0.5f;
        v2.x -= 0.5f; v2.y += 0.5f;
        v3.x += 0.5f; v3.y += 0.5f;
        out[0] = v0; out[1] = v1; out[2] = v2;
        out[3] = v1; out[4] = v3; out[5] = v2;
        nVerts = 6;
    }
#undef MAKE_V

    /* Fast path: check monotonic stateGen first (0 memcmp); fall back to memcmp on
     * redundant GS register writes so we still skip textureBound/gsPagesOf/texCache! */
    static GsState s_CachedState;
    static u32 s_CachedStateGen;
    static u32 s_CachedPalKey;
    static u32 s_CachedWriteGen, s_CachedRtGen;
    static u32 s_LastHashPalKey;
    static u64 s_LastHashPalVal;
    u8 isFeedback = (s->flags & GS_FEEDBACK) != 0;
    int fbCanCoalesce = 0;
    u32 fbDstMask = 0;
    int fbDy0 = 0, fbDy1 = -1;
    if (isFeedback && kind == GS_TRIANGLE) {
        float area = (out[1].x - out[0].x) * (out[2].y - out[0].y) -
                     (out[1].y - out[0].y) * (out[2].x - out[0].x);
        if (fabsf(area) < 1e-4f) {
            return;
        }
        float x0 = out[0].x, x1 = out[0].x, y0 = out[0].y, y1 = out[0].y;
        float u0 = out[0].u / (out[0].q > 1e-6f ? out[0].q : 1.0f), u1 = u0;
        float v0 = out[0].v / (out[0].q > 1e-6f ? out[0].q : 1.0f), v1 = v0;
        float minShift = fmaxf(fabsf(u0 - x0), fabsf(v0 - y0));
        for (int k = 1; k < 3; k++) {
            if (out[k].x < x0) x0 = out[k].x;
            if (out[k].x > x1) x1 = out[k].x;
            if (out[k].y < y0) y0 = out[k].y;
            if (out[k].y > y1) y1 = out[k].y;
            float iq = out[k].q > 1e-6f ? (1.0f / out[k].q) : 1.0f;
            float uk = out[k].u * iq, vk = out[k].v * iq;
            if (uk < u0) u0 = uk;
            if (uk > u1) u1 = uk;
            if (vk < v0) v0 = vk;
            if (vk > v1) v1 = vk;
            float sh = fmaxf(fabsf(uk - out[k].x), fabsf(vk - out[k].y));
            if (sh < minShift) minShift = sh;
        }
        if (x1 <= (float)win->x0 || x0 >= (float)win->x1 || y1 <= (float)win->y0 || y0 >= (float)win->y1) {
            return;
        }
        u32 uMask = 0, dummy = 0;
        int ux0, ux1, uy0, uy1, dx0, dx1;
        int hasDst = fbTileMask(x0, x1, 31, &fbDstMask, &dx0, &dx1) &&
                     fbTileMask(y0, y1, 31, &dummy, &fbDy0, &fbDy1);
        int hasSrc = fbTileMask(u0, u1, 31, &uMask, &ux0, &ux1) &&
                     fbTileMask(v0, v1, 31, &dummy, &uy0, &uy1);
        if (!hasDst) {
            fbDy1 = -1;
        }
        /* Split into a fresh feedback copy whenever a translationally shifted distortion
         * triangle (every vertex UV displaced >= 1.5 px from XY, e.g. vortex/lens effects
         * 69 & 276) samples a 16x16 tile already written by the current batch. Pure radial
         * heat-haze puffs anchored at uv(p0)==xy(p0) (e.g. Hellfire) stay coalesced. */
        int overlap = 0;
        if (minShift >= 1.5f && hasSrc) {
            for (int ty = uy0; ty <= uy1; ty++) {
                if (s_FbTiles[ty] & uMask) {
                    overlap = 1;
                    break;
                }
            }
        }
        fbCanCoalesce = !overlap;
    }
    int overAlpha = 0;
    u8 isOver = 0;
    if ((s->flags & GS_TEXTURE) && (s->flags & GS_BLEND) && (s->alpha & 0xFFu) == 0x44u) {
        u32 maxVertA = 0;
        for (u32 k = 0; k < nVerts; k++) {
            u32 a = out[k].rgba >> 24;
            if (a > maxVertA) maxVertA = a;
        }
        if (maxVertA > 128u) {
            isOver = 1;
        } else if ((s->flags & GS_INDEXED) && (s->flags & 16u) && palette) {
            static u32 s_LastMaxAPalKey;
            static u8 s_LastMaxAPalVal;
            u32 maxPalA;
            if (paletteKey && paletteKey == s_LastMaxAPalKey) {
                maxPalA = s_LastMaxAPalVal;
            } else {
                u32 entries = (s->tpsm == PSMT8 || s->tpsm == PSMT8H) ? 256u : 16u;
                maxPalA = 0;
                for (u32 k = 0; k < entries; k++) {
                    u32 pa = palette[k] >> 24;
                    if (pa > maxPalA) maxPalA = pa;
                }
                if (paletteKey) {
                    s_LastMaxAPalKey = paletteKey;
                    s_LastMaxAPalVal = (u8)maxPalA;
                }
            }
            if (maxPalA > 128u) {
                if (s->tfx == 1u || s->tfx == 3u) {
                    isOver = 1;
                } else if (s->tfx == 2u) {
                    isOver = (maxPalA + maxVertA > 128u);
                } else {
                    isOver = (maxPalA * maxVertA > 128u * 128u);
                }
            }
        }
    }
    if (!(s->flags & GS_TEXTURE) && (s->flags & GS_BLEND)) {
        u32 maxRgb = 0, maxA = 0;
        for (u32 k = 0; k < nVerts; k++) {
            u32 c = out[k].rgba;
            u32 r = c & 255u, g = (c >> 8) & 255u, b = (c >> 16) & 255u, a = c >> 24;
            if (r > maxRgb) maxRgb = r;
            if (g > maxRgb) maxRgb = g;
            if (b > maxRgb) maxRgb = b;
            if (a > maxA) maxA = a;
        }
        if (maxA > 128u && maxRgb * maxA <= 255u * 128u) {
            overAlpha = 1;
        }
    }

    if (s_DrawCount > 0 &&
        s_CachedWriteGen == s_GsWriteGen && s_CachedRtGen == s_RtGen &&
        s_CachedPalKey == paletteKey &&
        (s_CachedStateGen == stateGen || ((!isFeedback || kind == GS_TRIANGLE) && memcmp(s, &s_CachedState, sizeof(GsState)) == 0))) {
        HwDrawCall *prev = &s_Draws[s_DrawCount - 1];
        u32 prevBm = prev->pipeKey & 31u;
        int fbOk = !isFeedback ? !prev->isFeedback : (prev->isFeedback && fbCanCoalesce);
        if (fbOk && !prev->is3d && !prev->isDepthClear && prev->isOver == isOver &&
            !(overAlpha && prevBm == HW_BLEND_SRC_ALPHA) &&
            !(!overAlpha && prevBm == HW_BLEND_SRC_ALPHA_OVER) &&
            prev->scX0 == win->x0 && prev->scY0 == win->y0 && prev->scX1 == win->x1 && prev->scY1 == win->y1) {
            s_CachedStateGen = stateGen;
            s_VertCount += nVerts;
            prev->vertCount += nVerts;
            if (isFeedback) {
                for (int ty = fbDy0; ty <= fbDy1; ty++) {
                    s_FbTiles[ty] |= fbDstMask;
                }
            }
            return;
        }
    }

    /* Track drawn pages so loadClut/readBack know about HW targets, and mark fbp immediately
     * so same-frame render-to-texture (e.g. hilltop FFX logo refraction rings at fbp=0x1A00)
     * resolves as a GPU RT instead of reading stale gsMemory! */
    markDrawn(s, win);

    /* Compute pipeline key and fragment flags */
    u32 ate = s->test & 1u;
    u32 atst = (s->test >> 1) & 7u;
    u32 aref = (s->test >> 4) & 255u;
    u32 afail = (s->test >> 12) & 3u;
    u32 zte = (s->test >> 16) & 1u;
    u32 ztst = zte ? ((s->test >> 17) & 3u) : 1u; /* 1 = ALWAYS */
    u32 zwrite = (zte && (s->flags & GS_Z_WRITE)) ? 1u : 0u;
    u32 colorMask = 0;
    if ((s->fbmsk & 0x000000FFu) != 0x000000FFu) colorMask |= SDL_GPU_COLORCOMPONENT_R;
    if ((s->fbmsk & 0x0000FF00u) != 0x0000FF00u) colorMask |= SDL_GPU_COLORCOMPONENT_G;
    if ((s->fbmsk & 0x00FF0000u) != 0x00FF0000u) colorMask |= SDL_GPU_COLORCOMPONENT_B;
    if (s->fpsm != PSMCT24 && (s->fbmsk & 0xFF000000u) != 0xFF000000u) colorMask |= SDL_GPU_COLORCOMPONENT_A;
    if (ate && atst == 0u) {
        if (afail == 1u) zwrite = 0u;      /* FB_ONLY: color only, no Z write */
        else if (afail == 2u) colorMask = 0u; /* ZB_ONLY: Z only, no color write */
    }
    u32 alphaMode = 0;
    u32 blendMode = (s->flags & GS_BLEND) ? classifyBlend(s->alpha, &alphaMode) : HW_BLEND_NONE;
    if (blendMode == HW_BLEND_SRC_ALPHA && overAlpha) {
        blendMode = HW_BLEND_SRC_ALPHA_OVER;
        alphaMode = 4u;
    }
    u32 hasDiscard = (ate && atst != 1u && !(atst == 0u && afail == 2u)) ? 1u : 0u;
    u32 pipeKey = blendMode | (ztst << 5) | (zwrite << 7) | (colorMask << 8) | (hasDiscard << 12);
    u32 fragFlagsY = (s->tfx & 3u) | (ate << 2) | (atst << 3) | (afail << 6) | (aref << 8) | (alphaMode << 20);
    u32 fragFlagsZ = (s->wms & 3u) | ((s->wmt & 3u) << 2);
    float fixAlpha = (float)s->fix * (1.0f / 128.0f);
    if (fixAlpha > 1.0f) fixAlpha = 1.0f;

    /* Resolve texture */
    u8 texIsRt = 0;
    u32 texRtFbp = 0;
    u32 texSlot = ~0u;

    if (s->flags & GS_TEXTURE) {
        int usePauseSnap = (kind == GS_SPRITE && ffxPauseSnapStrip >= 0 && ffxPauseSnapStrip < 13 &&
                            s_PauseSnapValid && s_PauseSnapScale == gsScale && gsScale > 1);
        /* A color render target is never an indexed texture (PSMT8H/4HL/4HH share upper byte of 24-bit FBs). */
        int rtDrawn = 0;
        if (usePauseSnap) {
            texIsRt = 2;
            texW = (float)s_PauseSnapW;
            texH = (float)s_PauseSnapH;
            fragFlagsZ = (fragFlagsZ & ~15u) | 1u | (1u << 2) | 16u;
        } else {
        if (!(s->flags & GS_INDEXED)) {
            u32 tp = s->tbp0 / 32u;
            if ((s->tbp0 % 32u == 0) && tp < GS_PAGES && ((s_RtDrawnPageMask[tp / 64] >> (tp % 64)) & 1ull)) {
                rtDrawn = 1;
            } else {
                HwRT *rt = findRT(s->tbp0, 0);
                if (rt && rt->drawn) {
                    rtDrawn = 1;
                }
            }
        }
        if (rtDrawn) {
            texIsRt = 1;
            texRtFbp = s->tbp0;
            fragFlagsZ |= rtTextureFlags(s);
        } else {
            u64 palHash = 0;
            if (s->flags & GS_INDEXED) {
                if (paletteKey && paletteKey == s_LastHashPalKey) {
                    palHash = s_LastHashPalVal;
                } else {
                    palHash = hashPalette(palette, s->tpsm);
                    s_LastHashPalKey = paletteKey;
                    s_LastHashPalVal = palHash;
                }
            }
            const Texture *img = textureBound(s);
            if (!img) img = textureView(s);
            if (img) {
                int useHd = (img->hdPixels && img->hdWidth && img->hdHeight);
                u64 key = img->serial * 0x9E3779B97F4A7C15ull ^ (palHash * 0xBF58476D1CE4E5B9ull) ^ (useHd ? 1ull : 0ull);
                key ^= ((u64)s->ta0 << 40) ^ ((u64)s->ta1 << 48) ^ ((u64)((s->flags & GS_AEM) != 0) << 56);
                int hit = 0;
                texSlot = findOrAllocTexSlot(key, &hit);
                if (hit) {
                    s_HwStats.texHits++;
                } else if (useHd) {
                    u8 *dst = allocTexStaging(texSlot, img->hdWidth, img->hdHeight);
                    memcpy(dst, img->hdPixels, (size_t)img->hdWidth * img->hdHeight * 4);
                } else {
                    u32 *dst = (u32 *)allocTexStaging(texSlot, img->width, img->height);
                    decodeLinearImage(dst, img, s, palette);
                    if (ffxModTextureDumpEnabled()) {
                        ffxModTextureDump(&img->source, dst, img->width, img->height);
                    }
                }
            } else {
                u32 tw = 1u << s->tw, th = 1u << s->th;
                if (tw > 1024) tw = 1024;
                if (th > 1024) th = 1024;
                /* REGION_CLAMP (wms/wmt == 2): track and decode ONLY the clamped sub-rect [minu..maxu, minv..maxv]
                 * so animated textures in another corner of a shared GS buffer never invalidate static map textures! */
                u32 rx0 = (s->wms == 2 && s->minu < tw) ? s->minu : 0;
                u32 rx1 = (s->wms == 2 && s->maxu < tw && s->maxu >= rx0) ? s->maxu : (tw - 1);
                u32 ry0 = (s->wmt == 2 && s->minv < th) ? s->minv : 0;
                u32 ry1 = (s->wmt == 2 && s->maxv < th && s->maxv >= ry0) ? s->maxv : (th - 1);
                GsPages tp = { 0 };
                if (rx0 > 0 || ry0 > 0 || rx1 + 1 < tw || ry1 + 1 < th) {
                    gsPagesOf(&tp, s->tpsm, s->tbp0, s->tbw0, rx0, ry0, rx1 - rx0 + 1, ry1 - ry0 + 1);
                } else {
                    gsTexturePages(s, &tp);
                }
                u32 pgen = 0;
                for (u32 w = 0; w < GS_PAGES / 64; w++) {
                    u64 bits = tp.bits[w];
                    while (bits) {
                        u32 b = (u32)__builtin_ctzll(bits);
                        u32 g = s_PageGen[w * 64 + b];
                        if (g > pgen) pgen = g;
                        bits &= bits - 1;
                    }
                }
                u64 meta[5] = {
                    ((u64)s->tbp0 << 32) | ((u64)s->tbw0 << 16) | s->tpsm,
                    ((u64)tw << 32) | th,
                    palHash,
                    ((u64)pgen << 16) | ((u64)s->ta0 << 8) | s->ta1,
                    ((u64)rx0 << 48) | ((u64)rx1 << 32) | ((u64)ry0 << 16) | ry1,
                };
                u64 key = fnv64(meta, sizeof(meta), 0x84222325CBF29CE4ull);
                int hit = 0;
                texSlot = findOrAllocTexSlot(key, &hit);
                if (hit) {
                    s_HwStats.texHits++;
                } else {
                    u32 *dst = (u32 *)allocTexStaging(texSlot, tw, th);
                    decodeGsMemoryTexture(dst, s, palette, tw, th, rx0, ry0, rx1, ry1, &tp);
                }
            }
        }
        }
    }

    extern volatile int ffxPauseSpriteDraw;
    int pauseFilter = ((ffxPauseSpriteDraw || texIsRt == 2) && gsScale > 1);
    int magLin = ((s->flags & GS_MAG_LINEAR) != 0) || pauseFilter;
    int minLin = (s->mmin >= 1) || pauseFilter;
    /* Only enable mipmaps + anisotropy on 3D full-texture draws (never on 2D GS_FIXED_UV fonts/UI
     * or partial REGION_CLAMP / REGION_REPEAT atlas sub-rects where derivatives cross sub-rect edges). */
    int fullU = (s->wms < 2) || (s->wms == 2 && s->minu == 0 && s->maxu + 1 >= (1u << s->tw));
    int fullV = (s->wmt < 2) || (s->wmt == 2 && s->minv == 0 && s->maxv + 1 >= (1u << s->th));
    int allowAniso = !fixedUv && fullU && fullV;
    u8 samplerIdx = (u8)((magLin ? 1 : 0) | (minLin ? 2 : 0) | (s->wms == 0 ? 4 : 0) | (s->wmt == 0 ? 8 : 0) | (allowAniso ? 16 : 0));

    /* Vertices were already written directly to s_Verts[s_VertCount..s_VertCount+nVerts) */
    u32 firstVert = s_VertCount;
    s_VertCount += nVerts;

    /* Coalesce with previous draw call if all state matches (for feedback, only non-overlapping
     * GS_TRIANGLE draws coalesce; overlapping distortion layers and GS_SPRITE blurs keep separate copies). */
    if (s_DrawCount > 0 && (!isFeedback || fbCanCoalesce)) {
        HwDrawCall *prev = &s_Draws[s_DrawCount - 1];
        if (prev->isFeedback == isFeedback && !prev->is3d && !prev->isDepthClear && prev->isOver == isOver &&
            prev->fbp == s->fbp && prev->fbw == s->fbw && prev->zbp == s->zbp &&
            prev->scX0 == win->x0 && prev->scY0 == win->y0 && prev->scX1 == win->x1 && prev->scY1 == win->y1 &&
            prev->pipeKey == pipeKey && prev->gsFlags == s->flags &&
            prev->fragFlagsY == fragFlagsY && prev->fragFlagsZ == fragFlagsZ &&
            prev->fogcol == s->fogcol && prev->fixAlpha == fixAlpha &&
            prev->samplerIdx == samplerIdx && prev->texIsRt == texIsRt &&
            prev->texRtFbp == texRtFbp && prev->texCacheSlot == texSlot &&
            prev->texW == texW && prev->texH == texH &&
            prev->minu == (float)s->minu && prev->maxu == (float)s->maxu &&
            prev->minv == (float)s->minv && prev->maxv == (float)s->maxv) {
            prev->vertCount += nVerts;
            if (isFeedback) {
                for (int ty = fbDy0; ty <= fbDy1; ty++) {
                    s_FbTiles[ty] |= fbDstMask;
                }
            }
            return;
        }
    }

    if (isFeedback) {
        memset(s_FbTiles, 0, sizeof(s_FbTiles));
        for (int ty = fbDy0; ty <= fbDy1; ty++) {
            s_FbTiles[ty] |= fbDstMask;
        }
    }

    s_Draws = growArray(s_Draws, &s_DrawRoom, s_DrawCount + 1, sizeof(*s_Draws));
    HwDrawCall *dc = &s_Draws[s_DrawCount++];
    dc->firstVert = firstVert;
    dc->vertCount = nVerts;
    dc->fbp = s->fbp;
    dc->fbw = s->fbw;
    dc->fpsm = s->fpsm;
    dc->zbp = s->zbp;
    dc->zpsm = s->zpsm;
    dc->scX0 = win->x0;
    dc->scY0 = win->y0;
    dc->scX1 = win->x1;
    dc->scY1 = win->y1;
    dc->pipeKey = pipeKey;
    dc->gsFlags = s->flags;
    dc->fragFlagsY = fragFlagsY;
    dc->fragFlagsZ = fragFlagsZ;
    dc->fogcol = s->fogcol;
    dc->fixAlpha = fixAlpha;
    dc->texW = texW;
    dc->texH = texH;
    dc->minu = (float)s->minu;
    dc->maxu = (float)s->maxu;
    dc->minv = (float)s->minv;
    dc->maxv = (float)s->maxv;
    dc->samplerIdx = samplerIdx;
    dc->isFeedback = isFeedback;
    dc->texIsRt = texIsRt;
    dc->is3d = 0;
    dc->isDepthClear = 0;
    dc->texRtFbp = texRtFbp;
    dc->texCacheSlot = texSlot;
    dc->isOver = isOver;
    dc->uniform3dIdx = 0;
    trackSurfaces(s, win);
    s_CachedState = *s;
    s_CachedStateGen = stateGen;
    s_CachedPalKey = paletteKey;
    s_CachedWriteGen = s_GsWriteGen;
    s_CachedRtGen = s_RtGen;
}

static void hwDrawStaticMap(const GsState *s, u32 stateGen, const u32 *palette, u32 paletteKey, const void *windowPtr,
                            u64 meshKey, const void *verts3dPtr, u32 vertCount,
                            const float mvp[16], const float envMat[16], const float fog[2], const float tint[4], const float bias[4],
                            float colorAnimWeight, int cull)
{
    const GsWindow *win = (const GsWindow *)windowPtr;
    const HwMapVertex *verts3d = (const HwMapVertex *)verts3dPtr;
    (void)stateGen;

    u32 firstVert = findOrAllocStaticMesh(meshKey, verts3d, vertCount);
    if (firstVert == ~0u) {
        return;
    }

    float invZMaxF = s->zpsm == PSMZ32 ? (1.0f / 4294967295.0f) : s->zpsm == PSMZ24 ? (1.0f / 16777215.0f) : (1.0f / 65535.0f);
    float texW = (float)(1u << s->tw);
    float texH = (float)(1u << s->th);
    u8 isFeedback = (s->flags & GS_FEEDBACK) != 0;

    markDrawn(s, win);

    u32 ate = s->test & 1u;
    u32 atst = (s->test >> 1) & 7u;
    u32 aref = (s->test >> 4) & 255u;
    u32 afail = (s->test >> 12) & 3u;
    u32 zte = (s->test >> 16) & 1u;
    u32 ztst = zte ? ((s->test >> 17) & 3u) : 1u;
    u32 zwrite = (zte && (s->flags & GS_Z_WRITE)) ? 1u : 0u;
    u32 colorMask = 0;
    if ((s->fbmsk & 0x000000FFu) != 0x000000FFu) colorMask |= SDL_GPU_COLORCOMPONENT_R;
    if ((s->fbmsk & 0x0000FF00u) != 0x0000FF00u) colorMask |= SDL_GPU_COLORCOMPONENT_G;
    if ((s->fbmsk & 0x00FF0000u) != 0x00FF0000u) colorMask |= SDL_GPU_COLORCOMPONENT_B;
    if (s->fpsm != PSMCT24 && (s->fbmsk & 0xFF000000u) != 0xFF000000u) colorMask |= SDL_GPU_COLORCOMPONENT_A;
    if (ate && atst == 0u) {
        if (afail == 1u) zwrite = 0u;
        else if (afail == 2u) colorMask = 0u;
    }
    u32 alphaMode = 0;
    u32 blendMode = (s->flags & GS_BLEND) ? classifyBlend(s->alpha, &alphaMode) : HW_BLEND_NONE;
    u32 hasDiscard = (ate && atst != 1u && !(atst == 0u && afail == 2u)) ? 1u : 0u;
    u32 pipeKey = blendMode | (ztst << 5) | (zwrite << 7) | (colorMask << 8) | (hasDiscard << 12) |
                  (1u << 13) | ((cull ? 1u : 0u) << 14);
    u32 fragFlagsY = (s->tfx & 3u) | (ate << 2) | (atst << 3) | (afail << 6) | (aref << 8) | (alphaMode << 20);
    u32 fragFlagsZ = (s->wms & 3u) | ((s->wmt & 3u) << 2);
    float fixAlpha = (float)s->fix * (1.0f / 128.0f);
    if (fixAlpha > 1.0f) fixAlpha = 1.0f;

    u8 texIsRt = 0;
    u32 texRtFbp = 0;
    u32 texSlot = ~0u;

    if (s->flags & GS_TEXTURE) {
        int rtDrawn = 0;
        if (!(s->flags & GS_INDEXED)) {
            u32 tp = s->tbp0 / 32u;
            if ((s->tbp0 % 32u == 0) && tp < GS_PAGES && ((s_RtDrawnPageMask[tp / 64] >> (tp % 64)) & 1ull)) {
                rtDrawn = 1;
            } else {
                HwRT *rt = findRT(s->tbp0, 0);
                if (rt && rt->drawn) rtDrawn = 1;
            }
        }
        if (rtDrawn) {
            texIsRt = 1;
            texRtFbp = s->tbp0;
            fragFlagsZ |= rtTextureFlags(s);
        } else {
            static u32 s_LastHashPalKey3d;
            static u64 s_LastHashPalVal3d;
            u64 palHash = 0;
            if (s->flags & GS_INDEXED) {
                if (paletteKey && paletteKey == s_LastHashPalKey3d) {
                    palHash = s_LastHashPalVal3d;
                } else {
                    palHash = hashPalette(palette, s->tpsm);
                    s_LastHashPalKey3d = paletteKey;
                    s_LastHashPalVal3d = palHash;
                }
            }
            const Texture *img = textureBound(s);
            if (!img) img = textureView(s);
            if (img) {
                int useHd = (img->hdPixels && img->hdWidth && img->hdHeight);
                u64 key = img->serial * 0x9E3779B97F4A7C15ull ^ (palHash * 0xBF58476D1CE4E5B9ull) ^ (useHd ? 1ull : 0ull);
                key ^= ((u64)s->ta0 << 40) ^ ((u64)s->ta1 << 48) ^ ((u64)((s->flags & GS_AEM) != 0) << 56);
                int hit = 0;
                texSlot = findOrAllocTexSlot(key, &hit);
                if (hit) {
                    s_HwStats.texHits++;
                } else if (useHd) {
                    u8 *dst = allocTexStaging(texSlot, img->hdWidth, img->hdHeight);
                    memcpy(dst, img->hdPixels, (size_t)img->hdWidth * img->hdHeight * 4);
                } else {
                    u32 *dst = (u32 *)allocTexStaging(texSlot, img->width, img->height);
                    decodeLinearImage(dst, img, s, palette);
                    if (ffxModTextureDumpEnabled()) {
                        ffxModTextureDump(&img->source, dst, img->width, img->height);
                    }
                }
            } else {
                u32 tw = 1u << s->tw, th = 1u << s->th;
                if (tw > 1024) tw = 1024;
                if (th > 1024) th = 1024;
                u32 rx0 = (s->wms == 2 && s->minu < tw) ? s->minu : 0;
                u32 rx1 = (s->wms == 2 && s->maxu < tw && s->maxu >= rx0) ? s->maxu : (tw - 1);
                u32 ry0 = (s->wmt == 2 && s->minv < th) ? s->minv : 0;
                u32 ry1 = (s->wmt == 2 && s->maxv < th && s->maxv >= ry0) ? s->maxv : (th - 1);
                GsPages tp = { 0 };
                if (rx0 > 0 || ry0 > 0 || rx1 + 1 < tw || ry1 + 1 < th) {
                    gsPagesOf(&tp, s->tpsm, s->tbp0, s->tbw0, rx0, ry0, rx1 - rx0 + 1, ry1 - ry0 + 1);
                } else {
                    gsTexturePages(s, &tp);
                }
                u32 pgen = 0;
                for (u32 w = 0; w < GS_PAGES / 64; w++) {
                    u64 bits = tp.bits[w];
                    while (bits) {
                        u32 b = (u32)__builtin_ctzll(bits);
                        u32 g = s_PageGen[w * 64 + b];
                        if (g > pgen) pgen = g;
                        bits &= bits - 1;
                    }
                }
                u64 meta[5] = {
                    ((u64)s->tbp0 << 32) | ((u64)s->tbw0 << 16) | s->tpsm,
                    ((u64)tw << 32) | th,
                    palHash,
                    ((u64)pgen << 16) | ((u64)s->ta0 << 8) | s->ta1,
                    ((u64)rx0 << 48) | ((u64)rx1 << 32) | ((u64)ry0 << 16) | ry1,
                };
                u64 key = fnv64(meta, sizeof(meta), 0x84222325CBF29CE4ull);
                int hit = 0;
                texSlot = findOrAllocTexSlot(key, &hit);
                if (hit) {
                    s_HwStats.texHits++;
                } else {
                    u32 *dst = (u32 *)allocTexStaging(texSlot, tw, th);
                    decodeGsMemoryTexture(dst, s, palette, tw, th, rx0, ry0, rx1, ry1, &tp);
                }
            }
        }
    }

    extern volatile int ffxPauseSpriteDraw;
    int pauseFilter = (ffxPauseSpriteDraw && gsScale > 1);
    int magLin = ((s->flags & GS_MAG_LINEAR) != 0) || pauseFilter;
    int minLin = (s->mmin >= 1) || pauseFilter;
    /* Only enable mipmaps + anisotropy on 3D full-texture draws (never on 2D GS_FIXED_UV fonts/UI
     * or partial REGION_CLAMP / REGION_REPEAT atlas sub-rects where derivatives cross sub-rect edges). */
    int fullU = (s->wms < 2) || (s->wms == 2 && s->minu == 0 && s->maxu + 1 >= (1u << s->tw));
    int fullV = (s->wmt < 2) || (s->wmt == 2 && s->minv == 0 && s->maxv + 1 >= (1u << s->th));
    int allowAniso = fullU && fullV;
    u8 samplerIdx = (u8)((magLin ? 1 : 0) | (minLin ? 2 : 0) | (s->wms == 0 ? 4 : 0) | (s->wmt == 0 ? 8 : 0) | (allowAniso ? 16 : 0));

    s_Uniforms3d = growArray(s_Uniforms3d, &s_Uniform3dRoom, s_Uniform3dCount + 1, sizeof(*s_Uniforms3d));
    u32 uIdx = s_Uniform3dCount++;
    HwUniform3d *u = &s_Uniforms3d[uIdx];
    memcpy(u->mvp, mvp, sizeof(u->mvp));
    if (envMat) {
        memcpy(u->envMat, envMat, sizeof(u->envMat));
        u->envEnabled = 1.0f;
    } else {
        memset(u->envMat, 0, sizeof(u->envMat));
        u->envEnabled = 0.0f;
    }
    u->ofxPx = (float)win->ofx * (1.0f / 16.0f);
    u->ofyPx = (float)win->ofy * (1.0f / 16.0f);
    u->invZMax = invZMaxF;
    u->fog0 = fog[0];
    u->fog1 = fog[1];
    u->colorAnimWeight = colorAnimWeight;
    u->pad2 = 0.0f;
    memcpy(u->tint, tint, sizeof(u->tint));
    memcpy(u->bias, bias, sizeof(u->bias));

    s_Draws = growArray(s_Draws, &s_DrawRoom, s_DrawCount + 1, sizeof(*s_Draws));
    HwDrawCall *dc = &s_Draws[s_DrawCount++];
    dc->firstVert = firstVert;
    dc->vertCount = vertCount;
    dc->fbp = s->fbp;
    dc->fbw = s->fbw;
    dc->fpsm = s->fpsm;
    dc->zbp = s->zbp;
    dc->zpsm = s->zpsm;
    dc->scX0 = win->x0;
    dc->scY0 = win->y0;
    dc->scX1 = win->x1;
    dc->scY1 = win->y1;
    dc->pipeKey = pipeKey;
    dc->gsFlags = s->flags;
    dc->fragFlagsY = fragFlagsY;
    dc->fragFlagsZ = fragFlagsZ;
    dc->fogcol = s->fogcol;
    dc->fixAlpha = fixAlpha;
    dc->texW = texW;
    dc->texH = texH;
    dc->minu = (float)s->minu;
    dc->maxu = (float)s->maxu;
    dc->minv = (float)s->minv;
    dc->maxv = (float)s->maxv;
    dc->samplerIdx = samplerIdx;
    dc->isFeedback = isFeedback;
    dc->texIsRt = texIsRt;
    dc->is3d = 1;
    dc->isDepthClear = 0;
    dc->texRtFbp = texRtFbp;
    dc->texCacheSlot = texSlot;
    dc->isOver = 0;
    dc->uniform3dIdx = uIdx;
    trackSurfaces(s, win);
}

static void hwDrawPrims(const GsState *states, u32 stateCount, const u32 (*palettes)[256], u32 paletteCount, const GsPrim *prims, u32 count)
{
    /* Unused when drawVertices is active; kept non-NULL to satisfy FfxRenderer contract */
    (void)states; (void)stateCount; (void)palettes; (void)paletteCount; (void)prims; (void)count;
}

static HwDrawCall *appendClear(u8 kind)
{
    s_Draws = growArray(s_Draws, &s_DrawRoom, s_DrawCount + 1, sizeof(*s_Draws));
    HwDrawCall *dc = &s_Draws[s_DrawCount++];
    memset(dc, 0, sizeof(*dc));
    dc->isDepthClear = kind;
    dc->texCacheSlot = ~0u;
    return dc;
}

static void hwWritten(const FfxBlockWrite *blocks, u32 count)
{
    s_GsWriteGen++;
    for (u32 i = 0; i < count; i++) {
        u32 page = blocks[i].block / 32;
        u64 bit = 1ull << (page % 64);
        int touchesRgb = 1;
        if (blocks[i].mask) {
            u32 rgbMask = 0;
            for (int k = 0; k < 64; k++) {
                rgbMask |= blocks[i].mask[k] & 0x00FFFFFFu;
            }
            touchesRgb = (rgbMask != 0);
        }
        s_PageGen[page] = s_GsWriteGen;
        /* High-byte-only uploads (PSMT8H / PSMT4HL / PSMT4HH, mask only in bits 24..31)
         * share GS pages with PSMCT24/PSMZ24 frame/depth buffers without touching RGB.
         * Invalidate the texture cache via s_PageGen, but keep GPU RGB render targets live
         * so stale gsMemory (e.g. from an earlier hwRead during pause/menu) is not displayed. */
        if (!touchesRgb) {
            s_HighWrittenPages.bits[page / 64] |= bit;
            continue;
        }
        s_CpuDirtyPages.bits[page / 64] |= bit;
        s_DrawnPages.bits[page / 64] &= ~bit;
        s_DrawnDepthPages.bits[page / 64] &= ~bit;
        s_RtDrawnPageMask[page / 64] &= ~bit;
        s_PageOwner[page] = -1;
        for (int r = 0; r < MAX_RTS; r++) {
            if (s_RTs[r].valid && s_RTs[r].fbp / 32u == page) {
                s_RTs[r].drawn = 0;
                s_RTs[r].cpuDirty = 1;
                s_RTs[r].hasAlpha = 0;
            }
        }
        /* The game blackens the frame buffer between two draws by writing to it (e.g. behind a lens that shows a copy of the
         * scene). An upload before the next pass would come before the draws that are already waiting: clear it in its turn. */
        for (int d = 0; s_DrawCount > 0 && d < MAX_DEPTHS; d++) {
            HwDepthTrack *t = &s_ColorTrack[d];
            if (!trackFill(t, &blocks[i])) {
                continue;
            }
            for (int r = 0; r < MAX_RTS; r++) {
                if (s_RTs[r].valid && s_RTs[r].fbp == t->zbp && s_RTs[r].fbw == t->fbw) {
                    u32 c = t->fillWord;
                    if (t->zpsm == PSMCT24) {
                        c |= 0x80000000u;
                    } else if (t->zpsm == PSMCT16 || t->zpsm == PSMCT16S) {
                        c = (c & 0x1Fu) << 3 | (c >> 5 & 0x1Fu) << 11 | (c >> 10 & 0x1Fu) << 19 | (c & 0x8000u) << 16;
                    }
                    s_RTs[r].cpuDirty = 0;
                    for (int w = 0; w < GS_PAGES / 64; w++) {
                        s_CpuDirtyPages.bits[w] &= ~t->pages.bits[w];
                    }
                    HwDrawCall *dc = appendClear(2);
                    dc->fbp = t->zbp;
                    dc->fbw = t->fbw;
                    dc->zbp = ~0u;
                    dc->fogcol = c;
                }
            }
        }
        /* Mid-frame uniform fill of an entire depth buffer (e.g. op_zbuf_fill(0) in Delta Attack,
         * Magus Sisters summon, Scan, etc.): trigger only once all pages of that depth buffer
         * have been filled with the same depth value, using that buffer's own zpsm. */
        for (int d = 0; d < MAX_DEPTHS; d++) {
            HwDepthTrack *t = &s_DepthTrack[d];
            if (!trackFill(t, &blocks[i])) {
                continue;
            }
            float clearZ = t->zpsm == PSMZ32 ? (float)t->fillWord * (1.0f / 4294967295.0f)
                         : t->zpsm == PSMZ24 ? (float)(t->fillWord & 0x00FFFFFFu) * (1.0f / 16777215.0f)
                         : (float)(t->fillWord & 0xFFFFu) * (1.0f / 65535.0f);
            if (s_DrawCount > 0) {
                if (s_Draws[s_DrawCount - 1].isDepthClear == 1 && s_Draws[s_DrawCount - 1].zbp == t->zbp) {
                    s_Draws[s_DrawCount - 1].fixAlpha = clearZ;
                } else {
                    HwDrawCall *dc = appendClear(1);
                    dc->zbp = t->zbp;
                    dc->fixAlpha = clearZ;
                }
            } else {
                for (int j = 0; j < MAX_DEPTHS; j++) {
                    if (s_Depths[j].valid && s_Depths[j].zbp == t->zbp) {
                        s_Depths[j].cleared = 0;
                        s_Depths[j].clearDepth = clearZ;
                    }
                }
            }
        }
    }
}

static void hwImagePages(u32 first, u32 count)
{
    s_GsWriteGen++;
    for (u32 page = first; page < first + count; page++) {
        u64 bit = 1ull << (page % 64);
        s_PageGen[page] = s_GsWriteGen;
        s_CpuDirtyPages.bits[page / 64] |= bit;
        s_DrawnPages.bits[page / 64] &= ~bit;
        s_DrawnDepthPages.bits[page / 64] &= ~bit;
        s_RtDrawnPageMask[page / 64] &= ~bit;
        s_PageOwner[page] = -1;
    }
    for (int r = 0; r < MAX_RTS; r++) {
        if (s_RTs[r].valid) {
            u32 basePage = s_RTs[r].fbp / 32u;
            if (basePage >= first && basePage < first + count) {
                s_RTs[r].drawn = 0;
                s_RTs[r].cpuDirty = 1;
                s_RTs[r].hasAlpha = 0;
            }
        }
    }
}

static void hwReadRtPages(SDL_GPUDevice *dev, int idx, const GsPages *rtPages, int markCpuDirty)
{
    HwRT *rt = &s_RTs[idx];
    u32 w = rt->lw, h = rt->lh, size = w * h * 4u;
    if (!rt->tex || !w || !h) {
        return;
    }
    if (size > s_ReadRoom) {
        if (s_ReadTb) SDL_ReleaseGPUTransferBuffer(dev, s_ReadTb);
        SDL_GPUTransferBufferCreateInfo ti = { .usage = SDL_GPU_TRANSFERBUFFERUSAGE_DOWNLOAD, .size = size };
        s_ReadTb = SDL_CreateGPUTransferBuffer(dev, &ti);
        s_ReadRoom = s_ReadTb ? size : 0;
    }
    if (!s_ReadTb) {
        return;
    }
    SDL_GPUTexture *srcTex = rt->tex;
    SDL_GPUCommandBuffer *cmd = SDL_AcquireGPUCommandBuffer(dev);
    if (!cmd) {
        return;
    }
    if (rt->scale > 1) {
        if (!s_ReadTex || s_ReadW != w || s_ReadH != h) {
            if (s_ReadTex) {
                SDL_ReleaseGPUTexture(dev, s_ReadTex);
                s_VramBufBytes -= s_ReadBytes;
                s_ReadBytes = 0;
            }
            SDL_GPUTextureCreateInfo ci = {
                .type = SDL_GPU_TEXTURETYPE_2D,
                .format = SDL_GPU_TEXTUREFORMAT_R8G8B8A8_UNORM,
                .usage = SDL_GPU_TEXTUREUSAGE_COLOR_TARGET | SDL_GPU_TEXTUREUSAGE_SAMPLER,
                .width = w, .height = h,
                .layer_count_or_depth = 1, .num_levels = 1,
            };
            s_ReadTex = SDL_CreateGPUTexture(dev, &ci);
            s_ReadW = s_ReadTex ? w : 0;
            s_ReadH = s_ReadTex ? h : 0;
            if (s_ReadTex) {
                s_ReadBytes = (u64)w * (u64)h * 4ull;
                s_VramBufBytes += s_ReadBytes;
                vramTrackPeak();
            }
        }
        if (s_ReadTex) {
            SDL_GPUBlitInfo blit = {
                .source = { .texture = rt->tex, .w = w * (u32)rt->scale, .h = h * (u32)rt->scale },
                .destination = { .texture = s_ReadTex, .w = w, .h = h },
                .load_op = SDL_GPU_LOADOP_DONT_CARE,
                .filter = SDL_GPU_FILTER_LINEAR,
            };
            SDL_BlitGPUTexture(cmd, &blit);
            srcTex = s_ReadTex;
        }
    }
    SDL_GPUTextureRegion from = { .texture = srcTex, .w = w, .h = h, .d = 1 };
    SDL_GPUTextureTransferInfo to = { .transfer_buffer = s_ReadTb, .offset = 0 };
    SDL_GPUCopyPass *cp = SDL_BeginGPUCopyPass(cmd);
    SDL_DownloadFromGPUTexture(cp, &from, &to);
    SDL_EndGPUCopyPass(cp);
    hwSendCommands(cmd, 1);

    /* Preserve bits 24..31 (PSMT8H/PSMT4HL/PSMT4HH textures) when reading back
     * PSMCT24 targets or PSMCT32 targets whose alpha channel was masked off. */
    u32 psm = rt->fpsm;
    if (psm == PSMCT32 && !rt->hasAlpha) {
        psm = PSMCT24;
    }
    u32 pageH = (psm & 7) == 2 ? 64u : 32u;
    const u32 *px = (const u32 *)SDL_MapGPUTransferBuffer(dev, s_ReadTb, false);
    if (px) {
        for (u32 y = 0; y < h; y++) {
            const u32 *row = px + (size_t)y * w;
            u32 rowBase = rt->fbp / 32u + (y / pageH) * rt->fbw;
            for (u32 x = 0; x < w && x < rt->fbw * 64u; x++) {
                u32 page = (rowBase + x / 64u) % GS_PAGES;
                if (!(rtPages->bits[page / 64] >> (page % 64) & 1ull)) {
                    x |= 63u;
                    continue;
                }
                u32 val = row[x];
                if ((psm & 7) == 2) {
                    u32 r = (val >> 3) & 31u;
                    u32 g = (val >> 11) & 31u;
                    u32 b = (val >> 19) & 31u;
                    u32 a = (val & 0x80000000u) ? 0x8000u : 0u;
                    val = r | (g << 5) | (b << 10) | a;
                }
                gsWritePixel(psm == PSMCT32 && (s_HighWrittenPages.bits[page / 64] >> (page % 64) & 1ull) ? PSMCT24 : psm,
                             rt->fbp, rt->fbw, x, y, val);
            }
        }
        SDL_UnmapGPUTransferBuffer(dev, s_ReadTb);
    }
    for (int word = 0; word < GS_PAGES / 64; word++) {
        s_DrawnPages.bits[word] &= ~rtPages->bits[word];
        if (markCpuDirty) {
            s_CpuDirtyPages.bits[word] |= rtPages->bits[word];
        }
    }
}

static void hwReclaimIdle(SDL_GPUDevice *dev, u32 rtAge, u32 depthAge, u64 texBudget, int allowReadback)
{
    if (!dev) {
        return;
    }
    for (int i = 0; i < MAX_DEPTHS; i++) {
        if (s_Depths[i].valid && (depthAge == 0 || ffxFrameCount - s_Depths[i].lastUsedFrame > depthAge)) {
            releaseDepth(dev, i);
        }
    }
    for (int i = 0; i < MAX_RTS; i++) {
        if (!s_RTs[i].valid) {
            continue;
        }
        if (rtAge > 0 && s_RTs[i].fbp == s_LastDisplayFbp) {
            continue;
        }
        if (rtAge == 0 || ffxFrameCount - s_RTs[i].lastUsedFrame > rtAge) {
            if (!allowReadback && s_RTs[i].drawn) {
                /* Defer readback-required RT eviction until outside an active command buffer */
                int hasOwned = 0;
                for (u32 p = 0; p < GS_PAGES; p++) {
                    if (s_PageOwner[p] == i && ((s_DrawnPages.bits[p / 64] >> (p % 64)) & 1ull)) {
                        hasOwned = 1;
                        break;
                    }
                }
                if (hasOwned) {
                    s_NeedReclaim = 1;
                    continue;
                }
            }
            releaseRT(dev, i, allowReadback);
        }
    }
    if (s_FeedbackScratch && (rtAge == 0 || ffxFrameCount - s_FeedbackLastFrame > SCRATCH_IDLE_FRAMES)) {
        SDL_ReleaseGPUTexture(dev, s_FeedbackScratch);
        s_FeedbackScratch = NULL;
        s_FeedbackW = s_FeedbackH = 0;
        s_VramBufBytes -= s_FeedbackBytes;
        s_FeedbackBytes = 0;
    }
    if (rtAge == 0) {
        if (s_BgTex) {
            SDL_ReleaseGPUTexture(dev, s_BgTex);
            s_BgTex = NULL;
            s_BgW = s_BgH = 0;
            s_VramBufBytes -= s_BgBytes;
            s_BgBytes = 0;
        }
        if (s_ReadTex) {
            SDL_ReleaseGPUTexture(dev, s_ReadTex);
            s_ReadTex = NULL;
            s_ReadW = s_ReadH = 0;
            s_VramBufBytes -= s_ReadBytes;
            s_ReadBytes = 0;
        }
        if (s_DepthReadTex) {
            SDL_ReleaseGPUTexture(dev, s_DepthReadTex);
            s_DepthReadTex = NULL;
            s_DepthReadW = s_DepthReadH = 0;
            s_VramBufBytes -= s_DepthReadBytes;
            s_DepthReadBytes = 0;
        }
        if (s_PauseSnapTex) {
            SDL_ReleaseGPUTexture(dev, s_PauseSnapTex);
            s_PauseSnapTex = NULL;
            s_PauseSnapW = s_PauseSnapH = 0;
            s_PauseSnapScale = 0;
            s_PauseSnapValid = 0;
            s_VramBufBytes -= s_PauseSnapBytes;
            s_PauseSnapBytes = 0;
        }
    }
    if (s_VramTexBytes > texBudget) {
        evictTexToBudget(dev, texBudget * 3 / 4, rtAge == 0 ? 0u : 2u);
    }
}

static void hwReadDepthPages(SDL_GPUDevice *dev, int idx, const GsPages *dPages)
{
    HwDepth *d = &s_Depths[idx];
    u32 w = d->lw, h = d->lh, fbw = d->fbw;
    u32 sc = (u32)(d->scale > 0 ? d->scale : 1);
    if (!d->tex || !w || !h || !fbw) {
        return;
    }
    if (!s_DepthReadSupported || !s_DepthCopyPipe) {
        for (int word = 0; word < GS_PAGES / 64; word++) {
            s_DrawnDepthPages.bits[word] &= ~dPages->bits[word];
        }
        return;
    }
    u32 psm = d->zpsm;
    u32 pageH = (psm & 7) == 2 ? 64u : 32u;
    u32 yMin = h, yMax = 0;
    for (u32 py = 0; py * pageH < h; py++) {
        u32 rowBase = d->zbp / 32u + py * fbw;
        for (u32 px = 0; px < fbw && px * 64u < w; px++) {
            u32 page = (rowBase + px) % GS_PAGES;
            if ((dPages->bits[page / 64] >> (page % 64)) & 1ull) {
                u32 ry0 = py * pageH;
                u32 ry1 = ry0 + pageH;
                if (ry1 > h) ry1 = h;
                if (ry0 < yMin) yMin = ry0;
                if (ry1 > yMax) yMax = ry1;
            }
        }
    }
    if (yMin >= yMax) {
        return;
    }
    if (!s_DepthReadTex || s_DepthReadW != w || s_DepthReadH != h) {
        if (s_DepthReadTex) {
            SDL_ReleaseGPUTexture(dev, s_DepthReadTex);
            s_VramBufBytes -= s_DepthReadBytes;
            s_DepthReadBytes = 0;
        }
        SDL_GPUTextureCreateInfo ci = {
            .type = SDL_GPU_TEXTURETYPE_2D,
            .format = SDL_GPU_TEXTUREFORMAT_R32_FLOAT,
            .usage = SDL_GPU_TEXTUREUSAGE_COLOR_TARGET,
            .width = w,
            .height = h,
            .layer_count_or_depth = 1,
            .num_levels = 1,
        };
        s_DepthReadTex = SDL_CreateGPUTexture(dev, &ci);
        s_DepthReadW = s_DepthReadTex ? w : 0;
        s_DepthReadH = s_DepthReadTex ? h : 0;
        if (s_DepthReadTex) {
            s_DepthReadBytes = (u64)w * (u64)h * 4ull;
            s_VramBufBytes += s_DepthReadBytes;
            vramTrackPeak();
        }
    }
    if (!s_DepthReadTex) {
        return;
    }
    u32 bandH = yMax - yMin;
    u32 size = w * bandH * 4u;
    if (size > s_ReadRoom) {
        if (s_ReadTb) SDL_ReleaseGPUTransferBuffer(dev, s_ReadTb);
        SDL_GPUTransferBufferCreateInfo ti = { .usage = SDL_GPU_TRANSFERBUFFERUSAGE_DOWNLOAD, .size = size };
        s_ReadTb = SDL_CreateGPUTransferBuffer(dev, &ti);
        s_ReadRoom = s_ReadTb ? size : 0;
    }
    if (!s_ReadTb) {
        return;
    }
    SDL_GPUCommandBuffer *cmd = SDL_AcquireGPUCommandBuffer(dev);
    if (!cmd) {
        return;
    }
    /* Copy the requested 1x band from D32_FLOAT into an R32_FLOAT color target before
     * downloading: D3D12 CopyTextureRegion does not allow sub-rect copies of depth textures,
     * and downsampling in the shader transfers 16x less data at 4x scale. */
    SDL_GPUColorTargetInfo colorTarget = {
        .texture = s_DepthReadTex,
        .load_op = SDL_GPU_LOADOP_DONT_CARE,
        .store_op = SDL_GPU_STOREOP_STORE,
    };
    SDL_GPURenderPass *rp = SDL_BeginGPURenderPass(cmd, &colorTarget, 1, NULL);
    SDL_GPUViewport vp = { 0, 0, (float)w, (float)bandH, 0.0f, 1.0f };
    SDL_SetGPUViewport(rp, &vp);
    SDL_BindGPUGraphicsPipeline(rp, s_DepthCopyPipe);
    SDL_GPUTextureSamplerBinding bind = { .texture = d->tex, .sampler = s_Samplers[0] };
    SDL_BindGPUFragmentSamplers(rp, 0, &bind, 1);
    float params[4] = { 1.0f / (float)(w * sc), 1.0f / (float)(h * sc), (float)yMin, (float)sc };
    SDL_PushGPUFragmentUniformData(cmd, 0, params, sizeof(params));
    SDL_DrawGPUPrimitives(rp, 3, 1, 0, 0);
    SDL_EndGPURenderPass(rp);

    SDL_GPUTextureRegion from = { .texture = s_DepthReadTex, .x = 0, .y = 0, .w = w, .h = bandH, .d = 1 };
    SDL_GPUTextureTransferInfo to = { .transfer_buffer = s_ReadTb, .offset = 0 };
    SDL_GPUCopyPass *cp = SDL_BeginGPUCopyPass(cmd);
    SDL_DownloadFromGPUTexture(cp, &from, &to);
    SDL_EndGPUCopyPass(cp);
    hwSendCommands(cmd, 1);

    double zMax = psm == PSMZ32 ? 4294967295.0 : psm == PSMZ24 ? 16777215.0 : 65535.0;
    const float *zbuf = (const float *)SDL_MapGPUTransferBuffer(dev, s_ReadTb, false);
    if (zbuf) {
        for (u32 y = yMin; y < yMax; y++) {
            const float *row = zbuf + (size_t)(y - yMin) * w;
            u32 rowBase = d->zbp / 32u + (y / pageH) * fbw;
            for (u32 x = 0; x < w && x < fbw * 64u; x++) {
                u32 page = (rowBase + x / 64u) % GS_PAGES;
                if (!((dPages->bits[page / 64] >> (page % 64)) & 1ull)) {
                    x |= 63u;
                    continue;
                }
                float fz = row[x];
                if (fz < 0.0f) fz = 0.0f;
                if (fz > 1.0f) fz = 1.0f;
                u32 zv = (u32)(fz * zMax + 0.5);
                gsWritePixel(psm, d->zbp, fbw, x, y, zv);
            }
        }
        SDL_UnmapGPUTransferBuffer(dev, s_ReadTb);
    }
    for (int word = 0; word < GS_PAGES / 64; word++) {
        s_DrawnDepthPages.bits[word] &= ~dPages->bits[word];
    }
}

static void hwReadOnMain(void *arg)
{
    const u64 *pages = (const u64 *)arg;
    SDL_GPUDevice *dev = sdlDevice();

    if (!s_HwOpen || !dev) {
        return;
    }
    /* First flush any queued GPU work so RTs and depth buffers contain the latest rendered scene. */
    if (s_DrawCount || s_PendingTexCount || s_PendingStaticCount) {
        SDL_GPUCommandBuffer *cmd = SDL_AcquireGPUCommandBuffer(dev);
        hwRecord(cmd);
        hwSendCommands(cmd, 1);
    }
    for (int i = 0; i < MAX_RTS; i++) {
        HwRT *rt = &s_RTs[i];
        GsPages rtPages = { 0 };
        if (!rt->valid || !rt->drawn || !rt->tex || !rt->lw || !rt->lh) {
            continue;
        }
        int hit = 0;
        /* Only read back pages whose most recent GPU writer is this exact RT. */
        for (u32 p = 0; p < GS_PAGES; p++) {
            if (s_PageOwner[p] == i &&
                ((pages[p / 64] >> (p % 64)) & 1ull) &&
                ((s_DrawnPages.bits[p / 64] >> (p % 64)) & 1ull)) {
                rtPages.bits[p / 64] |= 1ull << (p % 64);
                hit = 1;
            }
        }
        if (!hit) {
            continue;
        }
        hwReadRtPages(dev, i, &rtPages, 0);
    }
    for (int i = 0; i < MAX_DEPTHS; i++) {
        HwDepth *d = &s_Depths[i];
        if (!d->valid || !d->drawn || !d->tex || !d->lw || !d->lh || !d->fbw) {
            continue;
        }
        GsPages allPages = { 0 }, dPages = { 0 };
        gsSurfacePages(&allPages, d->zpsm, d->zbp, d->fbw, d->lh);
        int hit = 0;
        for (int w = 0; w < GS_PAGES / 64; w++) {
            u64 m = allPages.bits[w] & pages[w] & s_DrawnDepthPages.bits[w];
            if (m) {
                dPages.bits[w] = m;
                hit = 1;
            }
        }
        if (!hit) {
            continue;
        }
        hwReadDepthPages(dev, i, &dPages);
    }
}

static void hwRead(const u64 *pages)
{
    /* A read waits for the GPU, so only do it when the game itself asks for the picture. */
    if (!s_HwOpen || !gsHostRead) {
        return;
    }
    int need = 0;
    for (int w = 0; w < 8; w++) {
        if ((s_DrawnPages.bits[w] | s_DrawnDepthPages.bits[w]) & pages[w]) {
            need = 1;
            break;
        }
    }
    if (!need) {
        return;
    }
    sdlCall(hwReadOnMain, (void *)pages);
}

static void hwReleasePauseScreenOnMain(void *arg)
{
    SDL_GPUDevice *dev = sdlDevice();

    (void)arg;
    s_PauseSnapValid = 0;
    if (s_PauseSnapTex && dev) {
        SDL_ReleaseGPUTexture(dev, s_PauseSnapTex);
        s_PauseSnapTex = NULL;
        s_PauseSnapW = s_PauseSnapH = 0;
        s_PauseSnapScale = 0;
        s_VramBufBytes -= s_PauseSnapBytes;
        s_PauseSnapBytes = 0;
    }
}

static void hwCapturePauseScreenOnMain(void *arg)
{
    unsigned int fbpPages = *(const unsigned int *)arg;
    SDL_GPUDevice *dev = sdlDevice();

    s_PauseSnapValid = 0;
    if (!s_HwOpen || !dev || gsScale <= 1 || fbpPages >= GS_PAGES) {
        return;
    }
    if (s_DrawCount || s_PendingTexCount || s_PendingStaticCount) {
        SDL_GPUCommandBuffer *cmd = SDL_AcquireGPUCommandBuffer(dev);
        hwRecord(cmd);
        hwSendCommands(cmd, 1);
    }
    s16 ownerIdx = s_PageOwner[fbpPages];
    HwRT *srcRt = (ownerIdx >= 0 && ownerIdx < MAX_RTS) ? &s_RTs[ownerIdx] : NULL;
    if (!srcRt || !srcRt->valid || !srcRt->drawn || !srcRt->tex ||
        srcRt->fbp != fbpPages * 32u || srcRt->scale != gsScale ||
        srcRt->lw < 512u || srcRt->lh < 416u) {
        return;
    }
    u32 pw = 512u * (u32)gsScale;
    u32 ph = 416u * (u32)gsScale;
    if (!s_PauseSnapTex || s_PauseSnapScale != gsScale) {
        if (s_PauseSnapTex) {
            SDL_ReleaseGPUTexture(dev, s_PauseSnapTex);
            s_PauseSnapTex = NULL;
            s_VramBufBytes -= s_PauseSnapBytes;
            s_PauseSnapBytes = 0;
        }
        SDL_GPUTextureCreateInfo ti = {
            .type = SDL_GPU_TEXTURETYPE_2D,
            .format = SDL_GPU_TEXTUREFORMAT_R8G8B8A8_UNORM,
            .usage = SDL_GPU_TEXTUREUSAGE_SAMPLER | SDL_GPU_TEXTUREUSAGE_COLOR_TARGET,
            .width = pw, .height = ph, .layer_count_or_depth = 1, .num_levels = 1,
        };
        s_PauseSnapTex = createGpuTexChecked(dev, &ti, 0, pw, ph);
        if (!s_PauseSnapTex) {
            s_PauseSnapW = s_PauseSnapH = 0;
            s_PauseSnapScale = 0;
            return;
        }
        s_PauseSnapBytes = (u64)pw * (u64)ph * 4ull;
        s_VramBufBytes += s_PauseSnapBytes;
        vramTrackPeak();
    }
    SDL_GPUCommandBuffer *cmd = SDL_AcquireGPUCommandBuffer(dev);
    SDL_GPUCopyPass *cp = SDL_BeginGPUCopyPass(cmd);
    SDL_GPUTextureLocation srcLoc = { .texture = srcRt->tex, .x = 0, .y = 0 };
    SDL_GPUTextureLocation dstLoc = { .texture = s_PauseSnapTex, .x = 0, .y = 0 };
    SDL_CopyGPUTextureToTexture(cp, &srcLoc, &dstLoc, pw, ph, 1, false);
    SDL_EndGPUCopyPass(cp);
    hwSendCommands(cmd, 0);
    s_PauseSnapW = 512u;
    s_PauseSnapH = 416u;
    s_PauseSnapScale = gsScale;
    s_PauseSnapValid = 1;
}

void ffxHwCapturePauseScreen(unsigned int fbpPages)
{
    if (!s_HwOpen || gsScale <= 1) {
        return;
    }
    sdlCall(hwCapturePauseScreenOnMain, &fbpPages);
}

void ffxHwReleasePauseScreen(void)
{
    if (!s_PauseSnapValid && !s_PauseSnapTex) {
        return;
    }
    sdlCall(hwReleasePauseScreenOnMain, NULL);
}

SDL_GPUTexture *hwGpuDisplay(SDL_GPUCommandBuffer *commands, const FfxDisplayState *display, int *width, int *height)
{
    GsDisplay d;
    SDL_GPUDevice *dev = sdlDevice();

    if (!s_HwOpen) {
        return NULL;
    }
    hwRecord(commands);
    s_HwStats.frames++;
    gsDescribeDisplay(&d, display);
    if (!d.width || !d.height) {
        return NULL;
    }
    u32 outW = (u32)(d.width * gsScale), outH = (u32)(d.height * gsScale);
    if (!s_DisplayTex || s_DisplayScale != gsScale) {
        if (s_DisplayTex) {
            SDL_ReleaseGPUTexture(dev, s_DisplayTex);
            s_VramBufBytes -= s_DisplayBytes;
            s_DisplayBytes = 0;
        }
        SDL_GPUTextureCreateInfo info = {
            .type = SDL_GPU_TEXTURETYPE_2D,
            .format = SDL_GPU_TEXTUREFORMAT_R8G8B8A8_UNORM,
            .usage = SDL_GPU_TEXTUREUSAGE_SAMPLER | SDL_GPU_TEXTUREUSAGE_COLOR_TARGET,
            .width = (u32)(FFX_PICTURE_WIDTH * gsScale),
            .height = (u32)(FFX_PICTURE_HEIGHT * gsScale),
            .layer_count_or_depth = 1,
            .num_levels = 1,
        };
        s_DisplayTex = createGpuTexChecked(dev, &info, 1, FFX_PICTURE_WIDTH, FFX_PICTURE_HEIGHT);
        if (!s_DisplayTex) {
            return NULL;
        }
        s_DisplayScale = gsScale;
        s_DisplayBytes = (u64)info.width * (u64)info.height * 4ull;
        s_VramBufBytes += s_DisplayBytes;
        vramTrackPeak();
        outW = (u32)(d.width * gsScale);
        outH = (u32)(d.height * gsScale);
    }

    /* Check which display circuit is active (circuit 2 is primary in FFX, fallback to circuit 1) */
    int en1 = (int)(display->pmode & 1u);
    int en2 = (int)((display->pmode >> 1) & 1u);
    u64 dispfb = en2 ? display->dispfb2 : (en1 ? display->dispfb1 : display->dispfb2);
    u32 fbp = (u32)((dispfb & 0x1FFu) * 32u);
    s_LastDisplayFbp = fbp;
    u32 dx = (u32)((dispfb >> 32) & 0x7FFu);
    u32 dy = (u32)((dispfb >> 43) & 0x7FFu);

    HwRT *rt = findRT(fbp, 0);
    if (rt && rt->drawn && rt->tex) {
        u32 sx = dx * (u32)gsScale, sy = dy * (u32)gsScale;
        u32 sw = outW, sh = outH;
        u32 maxW = rt->lw * (u32)gsScale, maxH = rt->lh * (u32)gsScale;
        if (sx + sw > maxW) sw = sx < maxW ? maxW - sx : 0;
        if (sy + sh > maxH) sh = sy < maxH ? maxH - sy : 0;
        if (sw > 0 && sh > 0) {
            SDL_GPUBlitInfo blit = {
                .source = { .texture = rt->tex, .x = sx, .y = sy, .w = sw, .h = sh },
                .destination = { .texture = s_DisplayTex, .x = 0, .y = 0, .w = outW, .h = outH },
                .load_op = SDL_GPU_LOADOP_CLEAR,
                .clear_color = { 0, 0, 0, 1 },
                .filter = SDL_GPU_FILTER_NEAREST,
            };
            SDL_BlitGPUTexture(commands, &blit);
        }
    } else {
        /* CPU-uploaded screen (FMV movie, SquareSoft logo, static bitmap): only read gsMemory
         * if CPU/IPU actually uploaded to these display pages since hwOpen(); otherwise clear
         * to black so stale gsMemory from a gs -> hw renderer switch never flashes on screen. */
        GsPages pages = { 0 };
        int hasCpu = 0;

        gsDisplayPages(&pages, &d);
        for (int i = 0; i < GS_PAGES / 64; i++) {
            if (pages.bits[i] & s_CpuDirtyPages.bits[i]) {
                hasCpu = 1;
                break;
            }
        }
        if (!hasCpu) {
            SDL_GPUColorTargetInfo clearTarget = {
                .texture = s_DisplayTex,
                .load_op = SDL_GPU_LOADOP_CLEAR,
                .clear_color = { 0, 0, 0, 1 },
                .store_op = SDL_GPU_STOREOP_STORE,
            };
            SDL_GPURenderPass *clearPass = SDL_BeginGPURenderPass(commands, &clearTarget, 1, NULL);
            SDL_EndGPURenderPass(clearPass);
        } else {
            static u32 cpuPixels[FFX_PICTURE_WIDTH * FFX_PICTURE_HEIGHT];
            static SDL_GPUTransferBuffer *cpuTb;
            FfxPicture pic = { .pixels = cpuPixels, .stride = FFX_PICTURE_WIDTH };

            textureRestore(&pages);
            gsReadDisplay(display, &pic);
            if (pic.width > 0 && pic.height > 0) {
                if (!cpuTb) {
                    SDL_GPUTransferBufferCreateInfo ti = {
                        .usage = SDL_GPU_TRANSFERBUFFERUSAGE_UPLOAD,
                        .size = FFX_PICTURE_WIDTH * FFX_PICTURE_HEIGHT * 4,
                    };
                    cpuTb = SDL_CreateGPUTransferBuffer(dev, &ti);
                }
                static SDL_GPUTexture *cpuTex;
                if (!cpuTex) {
                    SDL_GPUTextureCreateInfo ti = {
                        .type = SDL_GPU_TEXTURETYPE_2D,
                        .format = SDL_GPU_TEXTUREFORMAT_R8G8B8A8_UNORM,
                        .usage = SDL_GPU_TEXTUREUSAGE_SAMPLER,
                        .width = FFX_PICTURE_WIDTH, .height = FFX_PICTURE_HEIGHT,
                        .layer_count_or_depth = 1, .num_levels = 1,
                    };
                    cpuTex = SDL_CreateGPUTexture(dev, &ti);
                }
                u8 *dst = SDL_MapGPUTransferBuffer(dev, cpuTb, true);
                for (int y = 0; y < pic.height; y++) {
                    memcpy(dst + (size_t)y * (size_t)pic.width * 4, pic.pixels + (size_t)y * (size_t)pic.stride, (size_t)pic.width * 4);
                }
                SDL_UnmapGPUTransferBuffer(dev, cpuTb);
                SDL_GPUCopyPass *cp = SDL_BeginGPUCopyPass(commands);
                SDL_GPUTextureTransferInfo from = { .transfer_buffer = cpuTb, .offset = 0 };
                SDL_GPUTextureRegion to = { .texture = cpuTex, .w = (u32)pic.width, .h = (u32)pic.height, .d = 1 };
                SDL_UploadToGPUTexture(cp, &from, &to, true);
                SDL_EndGPUCopyPass(cp);

                SDL_GPUBlitInfo blit = {
                    .source = { .texture = cpuTex, .w = (u32)pic.width, .h = (u32)pic.height },
                    .destination = { .texture = s_DisplayTex, .w = outW, .h = outH },
                    .load_op = SDL_GPU_LOADOP_DONT_CARE,
                    .filter = SDL_GPU_FILTER_LINEAR,
                };
                SDL_BlitGPUTexture(commands, &blit);
            }
        }
    }

    *width = (int)outW;
    *height = (int)outH;
    {
        static u32 s_LastEvictFrame;
        if (ffxFrameCount != s_LastEvictFrame) {
            s_LastEvictFrame = ffxFrameCount;
            hwReclaimIdle(dev, RT_IDLE_FRAMES, DEPTH_IDLE_FRAMES, TEX_VRAM_BUDGET, 0);
        }
    }
    return s_DisplayTex;
}

static void hwShowOnMain(void *arg)
{
    static u32 *pixels;
    static SDL_GPUTransferBuffer *transfer;
    static int room;
    struct Show { const FfxDisplayState *display; FfxPicture *picture; } *show = arg;
    FfxPicture *p = show->picture;
    SDL_GPUDevice *dev = sdlDevice();
    SDL_GPUCommandBuffer *commands = SDL_AcquireGPUCommandBuffer(dev);
    SDL_GPUTexture *texture;
    int size;

    p->width = p->height = 0;
    texture = gpuDisplay(commands, show->display, &p->width, &p->height);
    size = p->width * p->height * 4;
    if (texture && size > 0) {
        if (size > room) {
            if (transfer) SDL_ReleaseGPUTransferBuffer(dev, transfer);
            SDL_GPUTransferBufferCreateInfo ti = { .usage = SDL_GPU_TRANSFERBUFFERUSAGE_DOWNLOAD, .size = (u32)size };
            transfer = SDL_CreateGPUTransferBuffer(dev, &ti);
            pixels = realloc(pixels, (size_t)size);
            room = size;
            if (!pixels) ffxFatal("hw: out of memory");
        }
        SDL_GPUTextureRegion from = { .texture = texture, .w = (u32)p->width, .h = (u32)p->height, .d = 1 };
        SDL_GPUTextureTransferInfo to = { .transfer_buffer = transfer };
        SDL_GPUCopyPass *cp = SDL_BeginGPUCopyPass(commands);
        SDL_DownloadFromGPUTexture(cp, &from, &to);
        SDL_EndGPUCopyPass(cp);
    }
    hwSendCommands(commands, 1);
    if (texture && size > 0) {
        memcpy(pixels, SDL_MapGPUTransferBuffer(dev, transfer, false), (size_t)size);
        SDL_UnmapGPUTransferBuffer(dev, transfer);
        p->pixels = pixels;
        p->stride = p->width;
    }
}

static void hwShow(const FfxDisplayState *display, FfxPicture *picture)
{
    struct { const FfxDisplayState *display; FfxPicture *picture; } show = { display, picture };
    sdlCall(hwShowOnMain, &show);
}

static void hwVsync(void)
{
    if (!sdlWindowIsOpen()) {
        sdlCall(hwSubmitOnMain, NULL);
    } else if (s_NeedReclaim) {
        sdlCall(hwReclaimOnMain, NULL);
    }
}

void hwGpuGetFrameStats(unsigned long long *frames, unsigned long long *draws, unsigned long long *verts,
                        unsigned long long *passes, unsigned long long *texUploads, double *gpuMs)
{
    double freq = (double)SDL_GetPerformanceFrequency() / 1000.0;
    if (frames) *frames = s_HwStats.frames;
    if (draws) *draws = s_HwStats.draws;
    if (verts) *verts = s_HwStats.verts;
    if (passes) *passes = s_HwStats.passes;
    if (texUploads) *texUploads = s_HwStats.texUploads;
    if (gpuMs) *gpuMs = freq > 0.0 ? (double)(s_HwStats.recordTicks + s_HwStats.fenceTicks) / freq : 0.0;
}

static void hwReport(void)
{
    if (s_HwStats.draws || s_HwStats.frames) {
        double freq = (double)SDL_GetPerformanceFrequency() / 1000.0;
        const double mb = 1024.0 * 1024.0;
        fprintf(stderr, "ffx: HW GPU: %llu frames, %llu passes, %llu draws (%llu hidden), %llu verts, %llu texUploads (%llu hits), %llu feedbacks, %llu cpuDirty (%.1f ms), record=%.1f ms, fence=%.1f ms, %u pipes\n",
                s_HwStats.frames, s_HwStats.passes, s_HwStats.draws, s_HwStats.hidden, s_HwStats.verts, s_HwStats.texUploads, s_HwStats.texHits,
                s_HwStats.feedbacks, s_HwStats.cpuDirtys,
                (double)s_HwStats.cpuDirtyTicks / freq,
                (double)s_HwStats.recordTicks / freq,
                (double)s_HwStats.fenceTicks / freq,
                s_PipeCount);
        fprintf(stderr, "ffx: HW VRAM: live %.1f MB (RT %.1f, depth %.1f, tex %.1f, buf %.1f), peak %.1f MB (RT %.1f, depth %.1f, tex %.1f, buf %.1f)\n",
                (double)(s_VramRtBytes + s_VramDepthBytes + s_VramTexBytes + s_VramBufBytes) / mb,
                (double)s_VramRtBytes / mb, (double)s_VramDepthBytes / mb,
                (double)s_VramTexBytes / mb, (double)s_VramBufBytes / mb,
                (double)s_VramPeakBytes / mb,
                (double)s_VramPeakRt / mb, (double)s_VramPeakDepth / mb,
                (double)s_VramPeakTex / mb, (double)s_VramPeakBuf / mb);
    }
}

const FfxRenderer ffxRendererHw = {
    "hw", "native hardware GPU renderer (Metal/Vulkan/D3D12)",
    hwOpen, hwClose, hwDrawPrims, hwWritten, hwRead, hwShow, hwVsync, hwReport, hwImagePages, s_DrawnPages.bits, hwDrawVertices, hwDrawStaticMap,
};
