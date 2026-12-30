/* GIF packets, the registers of the GS, transfers to its memory, palettes, and vertices up to complete primitives. */
#include "gs.h"
#include "texture.h"
#include "../platform/platform.h"
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* ---- registers ---- */

typedef struct Context {
    u64 tex0, tex1, clamp, miptbp1, miptbp2, xyoffset, scissor, alpha, test, fba, frame, zbuf;
} Context;

static Context s_Context[2];
static u64 s_Prim, s_PrMode, s_PrModeCont, s_TexClut, s_TexA, s_FogCol, s_Dimx, s_Dthe, s_ColClamp, s_Pabe;
static u64 s_BitBltBuf, s_TrxPos, s_TrxReg, s_TrxDir = 3;
static u32 s_CsaBase[2];
static u16 s_Clut[512];                 /* the palette memory: 512 x 16 bits; for 32 bits, the upper halves are 256 further on */
enum { CLUT_CACHE_SIZE = 32 };
typedef struct ClutCacheEntry {
    int valid;
    u32 cbp, cpsm, csm, entries;
    u64 texClut;
    GsPages pages;
    u16 low[256];
    u16 high[256];
} ClutCacheEntry;
static ClutCacheEntry s_ClutCache[CLUT_CACHE_SIZE];
static u32 s_ClutCacheNext;
static int s_LastClutIdx = -1;
static u32 s_LastClutCsa;
static u32 s_PaletteGen, s_StateGen;

static void clutCacheClearAll(void)
{
    for (u32 i = 0; i < CLUT_CACHE_SIZE; i++) {
        s_ClutCache[i].valid = 0;
    }
    s_LastClutIdx = -1;
}

static void clutCacheInvalidatePages(const GsPages *pages)
{
    for (u32 i = 0; i < CLUT_CACHE_SIZE; i++) {
        if (s_ClutCache[i].valid && gsPagesMeet(&s_ClutCache[i].pages, pages)) {
            s_ClutCache[i].valid = 0;
            if ((int)i == s_LastClutIdx) {
                s_LastClutIdx = -1;
            }
        }
    }
}

/* ---- what waits for the module ---- */

enum { MAX_PRIMS = 65536, MAX_STATES = 4096, MAX_PALETTES = 2048 };
static GsPrim s_Prims[MAX_PRIMS];
static GsState s_States[MAX_STATES];
static u32 s_Palettes[MAX_PALETTES][256];
static u32 s_PrimCount, s_StateCount, s_PaletteCount;
static GsWindow s_Window;
enum { SCREEN_WIDTH = 512, EDGE = 8, SCREEN_SECOND = 0x68 * 32 };
static int squeezed(const GsState *s);
static int squeezeX(int x, int center);
static int s_HudShift;
static int s_StateDirty = 1, s_PaletteDirty = 1, s_Indexed;
static u32 s_PaletteIndex, s_PaletteKey;
static GsPages s_Targets;               /* that the waiting primitives draw to */

static void finishWrites(void);

FILE *gsTrace;

/* For looking for mistakes: what is drawn, in text. See --trace-gs. */
static void trace(void)
{
    u32 i, last = ~0u;

    for (i = 0; i < s_PrimCount; i++) {
        const GsPrim *p = &s_Prims[i];

        if (p->state != last) {
            const GsState *s = &s_States[last = p->state];

            fprintf(gsTrace, "state flags %X frame %X/%u/%u mask %08X z %X/%u test %05X alpha %02X/%u", s->flags, s->fbp, s->fbw, s->fpsm,
                    s->fbmsk, s->zbp, s->zpsm, s->test, s->alpha, s->fix);
            if (s->flags & GS_TEXTURE) {
                fprintf(gsTrace, " tex %X/%u/%u %ux%u tfx %u min %u mxl %u L %u K %d wrap %u %u (%u %u %u %u)", s->tbp0, s->tbw0, s->tpsm,
                        1u << s->tw, 1u << s->th, s->tfx, s->mmin, s->mxl, s->lodL, s->lodK, s->wms, s->wmt, s->minu, s->maxu, s->minv, s->maxv);
            }
            fputc('\n', gsTrace);
        }
        fprintf(gsTrace, "  %d,%d-%d,%d rgba %d %d %d %d z %X uv %d %d stq %g %g %g\n", p->x0, p->y0, p->x1, p->y1, p->r >> 16, p->g >> 16,
                p->b >> 16, p->a >> 16, p->zhi << 16 | p->zlo >> 16, p->u >> 20, p->v >> 20, p->s, p->t, p->q);
    }
}

void gsFlush(void)
{
    const FfxRenderer *module = frontModule();

    if (s_PrimCount && module) {
        finishWrites();
        if (gsTrace) {
            trace();
        }
        module->draw(s_States, s_StateCount, (const u32 (*)[256])s_Palettes, s_PaletteCount, s_Prims, s_PrimCount);
    }
    s_PrimCount = s_StateCount = s_PaletteCount = 0;
    s_StateDirty = s_PaletteDirty = 1;
    memset(&s_Targets, 0, sizeof(s_Targets));
}

int gsHostRead;

/* Brings the pages up to date in gsMemory */
static void readBack(const GsPages *pages)
{
    if (s_PrimCount && gsPagesMeet(pages, &s_Targets)) {
        gsFlush();
    }
    textureRestore(pages);
    if (frontModule()) {
        finishWrites();
        frontModule()->read(pages->bits);
    }
}

/* ---- palette ---- */

static u32 expand16(u16 c)
{
    u32 a = c & 0x8000 ? (u32)(s_TexA >> 32 & 255) : (s_TexA >> 15 & 1) && !c ? 0 : (u32)(s_TexA & 255);

    return (c & 0x1F) << 3 | (c & 0x3E0) << 6 | (c & 0x7C00) << 9 | a << 24;
}

/* TEX0 was written: the GS copies the palette from local memory if CLD says so. */
static void loadClut(u64 tex0)
{
    u32 cbp = tex0 >> 37 & 0x3FFF, cpsm = tex0 >> 51 & 15, csm = tex0 >> 55 & 1, csa = tex0 >> 56 & 31, cld = tex0 >> 61 & 7;
    u32 psm = tex0 >> 20 & 63, entries, i, psmClut;
    const FfxRenderer *module = frontModule();
    int direct = !module || module->targets;
    GsPages pages = { 0 };

    if (psm == PSMT8 || psm == PSMT8H) {
        entries = 256;
    } else if (psm == PSMT4 || psm == PSMT4HL || psm == PSMT4HH) {
        entries = 16;
    } else {
        return;
    }
    if (cld == 0 || (cld == 4 && s_CsaBase[0] == cbp) || (cld == 5 && s_CsaBase[1] == cbp)) {
        return;
    }
    if (cld == 2 || cld == 4) {
        s_CsaBase[0] = cbp;
    } else if (cld == 3 || cld == 5) {
        s_CsaBase[1] = cbp;
    }
    if (!ffxOptions.textureList) {
        /* Fast path: exact same CLUT and CSA already loaded in s_Clut — do NOT dirty state/palette! */
        if (s_LastClutIdx >= 0) {
            const ClutCacheEntry *le = &s_ClutCache[s_LastClutIdx];
            if (le->valid && s_LastClutCsa == csa && le->cbp == cbp && le->cpsm == cpsm && le->csm == csm &&
                le->entries == entries && (!csm || le->texClut == s_TexClut) &&
                !gsPagesMeet(&le->pages, &s_Targets) &&
                (!module || !module->targets || !gsPagesMeet(&le->pages, (const GsPages *)module->targets))) {
                return;
            }
        }
        for (u32 ci = 0; ci < CLUT_CACHE_SIZE; ci++) {
            const ClutCacheEntry *ce = &s_ClutCache[ci];
            if (ce->valid && ce->cbp == cbp && ce->cpsm == cpsm && ce->csm == csm &&
                ce->entries == entries && (!csm || ce->texClut == s_TexClut) &&
                !gsPagesMeet(&ce->pages, &s_Targets) &&
                (!module || !module->targets || !gsPagesMeet(&ce->pages, (const GsPages *)module->targets))) {
                s_StateDirty = s_PaletteDirty = 1;
                if (cpsm < 2) {
                    for (i = 0; i < entries; i++) {
                        u32 at = (csa * 16 + i) & 255;
                        s_Clut[at] = ce->low[i];
                        s_Clut[at + 256] = ce->high[i];
                    }
                } else {
                    for (i = 0; i < entries; i++) {
                        s_Clut[(csa * 16 + i) & 511] = ce->low[i];
                    }
                }
                s_LastClutIdx = (int)ci;
                s_LastClutCsa = csa;
                return;
            }
        }
    }
    psmClut = cpsm;
    if (csm) {
        gsPagesOf(&pages, psmClut, cbp, s_TexClut & 63, (s_TexClut >> 6 & 63) * 16, s_TexClut >> 12 & 1023, entries, 1);
    } else {
        u32 last = cbp + (entries == 16 ? 0 : cpsm < 2 ? 3 : 1);      /* blocks; gsPagesOf would only count whole pages */

        pages.bits[(cbp / 32 & 511) / 64] |= 1ull << cbp / 32 % 64;
        pages.bits[(last / 32 & 511) / 64] |= 1ull << last / 32 % 64;
    }
    if (direct) {
        if (s_PrimCount && gsPagesMeet(&pages, &s_Targets)) {
            gsFlush();
        }
        finishWrites();
    } else {
        readBack(&pages);
    }
    s_StateDirty = s_PaletteDirty = 1;
    for (i = 0; i < entries; i++) {
        u32 x, y, color, width = 1;

        if (csm) {
            width = s_TexClut & 63;
            x = (u32)(s_TexClut >> 6 & 63) * 16 + i;
            y = s_TexClut >> 12 & 1023;
        } else if (entries == 256) {
            x = (i & 7) | (i & 16) >> 1;
            y = (i >> 5) * 2 | (i >> 3 & 1);
        } else {
            x = i & 7;
            y = i >> 3;
        }
        if (direct) {
            u32 a = gsPixelAddress(psmClut, cbp, width, x, y);

            if (textureReadWord(a >> 3, module ? module->targets : NULL, &color)) {
                color >>= (a & 7) * 4;
            } else {
                readBack(&pages);
                direct = 0;
            }
        }
        if (!direct) {
            color = gsReadPixel(psmClut, cbp, width, x, y);
        }
        if (ffxOptions.textureList) {
            materialClut((csa * 16 + i) & (cpsm < 2 ? 255 : 511), psmClut, cbp, width, x, y);
        }
        if (cpsm < 2) {
            u32 at = (csa * 16 + i) & 255;

            s_Clut[at] = (u16)color;
            s_Clut[at + 256] = (u16)(color >> 16);
        } else {
            s_Clut[(csa * 16 + i) & 511] = (u16)color;
        }
    }
    {
        u32 slot = s_ClutCacheNext++ % CLUT_CACHE_SIZE;
        ClutCacheEntry *ce = &s_ClutCache[slot];
        ce->valid = 1;
        ce->cbp = cbp;
        ce->cpsm = cpsm;
        ce->csm = csm;
        ce->entries = entries;
        ce->texClut = s_TexClut;
        ce->pages = pages;
        if (cpsm < 2) {
            for (i = 0; i < entries; i++) {
                u32 at = (csa * 16 + i) & 255;
                ce->low[i] = s_Clut[at];
                ce->high[i] = s_Clut[at + 256];
            }
        } else {
            for (i = 0; i < entries; i++) {
                ce->low[i] = s_Clut[(csa * 16 + i) & 511];
            }
        }
        s_LastClutIdx = (int)slot;
        s_LastClutCsa = csa;
    }
}

static void buildPalette(u64 tex0)
{
    u32 cpsm = tex0 >> 51 & 15, csa = tex0 >> 56 & 31, psm = tex0 >> 20 & 63, i;
    u32 entries = psm == PSMT8 || psm == PSMT8H ? 256 : 16;
    u32 *out;

    if (s_PaletteCount == MAX_PALETTES) {
        gsFlush();
    }
    s_PaletteGen++;
    out = s_Palettes[s_PaletteCount++];
    for (i = 0; i < entries; i++) {
        if (cpsm < 2) {
            u32 at = (csa * 16 + i) & 255, c = s_Clut[at] | (u32)s_Clut[at + 256] << 16;

            if (cpsm == 1) {
                c &= 0xFFFFFF;
                c |= ((s_TexA >> 15 & 1) && !c ? 0 : (u32)(s_TexA & 255)) << 24;
            }
            out[i] = c;
        } else {
            out[i] = expand16(s_Clut[(csa * 16 + i) & 511]);
        }
    }
    for (; i < 256; i++) {
        out[i] = 0;
    }
}

/* ---- state ---- */

/* PRIM holds the type; its other bits come from PRMODE if PRMODECONT is 0 */
static u32 mode(void)
{
    return (u32)(s_PrModeCont & 1 ? s_Prim : (s_Prim & 7) | (s_PrMode & 0x7F8));
}

static u32 maskFor(u32 psm, u32 mask)
{
    if ((psm & 7) == 2) {
        return (mask >> 3 & 0x1F) | (mask >> 6 & 0x3E0) | (mask >> 9 & 0x7C00) | (mask >> 16 & 0x8000);
    }
    return psm == PSMCT24 || psm == PSMZ24 ? mask | 0xFF000000u : mask;
}

/* Pages that the primitives of a state can read as a texture. The game declares some textures larger than they are; what
 * would lie behind the end of the memory, at its beginning, does not count. */
void gsTexturePages(const GsState *s, GsPages *pages)
{
    u32 i, w = 1u << s->tw, h = 1u << s->th;
    u32 wide = s->tpsm == PSMT8 || s->tpsm == PSMT4 ? 128 : 64;
    u32 high = s->tpsm == PSMT4 ? 128 : s->tpsm == PSMT8 || (s->tpsm & 7) == 2 ? 64 : 32;

    if (s->wms == 2) {
        w = s->maxu + 1;
    }
    if (s->wmt == 2) {
        h = s->maxv + 1;
    }
    for (i = 0; i <= (s->mmin >= 2 ? s->mxl : 0); i++) {
        u32 bp = (&s->tbp0)[i], bw = (&s->tbw0)[i], row = (wide == 128 ? bw >> 1 : bw) * 32, rows, fit;

        rows = ((h >> i) + high - 1) / high;
        fit = row ? (GS_BLOCKS - bp) / row : rows;
        rows = rows > fit ? fit : rows;
        rows = rows ? rows : 1;
        gsPagesOf(pages, s->tpsm, bp, bw, 0, 0, (w >> i) + !(w >> i), (rows - 1) * high + 1);
    }
}

/* Bits of a word that a texture format uses. The game keeps textures in the top byte of its 24-bit frame and depth buffers. */
static u32 textureBits(u32 psm)
{
    return psm == PSMT8H ? 0xFF000000u : psm == PSMT4HL ? 0x0F000000u : psm == PSMT4HH ? 0xF0000000u : psm == PSMCT24 || psm == PSMZ24 ? 0x00FFFFFFu : ~0u;
}

static void buildState(void)
{
    u32 prim = mode();
    const Context *c = &s_Context[prim >> 9 & 1];
    GsState *s;
    u32 psm;

    if (s_StateCount == MAX_STATES) {
        gsFlush();
    }
    s = &s_States[s_StateCount];
    memset(s, 0, sizeof(*s));
    s->fbp = (u32)(c->frame & 0x1FF) * 32;
    s->fbw = c->frame >> 16 & 63;
    s->fpsm = c->frame >> 24 & 63;
    s->fbmsk = maskFor(s->fpsm, (u32)(c->frame >> 32));
    s->zbp = (u32)(c->zbuf & 0x1FF) * 32;
    s->zpsm = (c->zbuf >> 24 & 15) | 48;
    s->test = (u32)c->test & 0x7FFFF;
    s->alpha = (u32)c->alpha & 255;
    s->fix = c->alpha >> 32 & 255;
    s->flags = (prim & 0x20 ? GS_FOG : 0) | (prim & 0x40 ? GS_BLEND : 0) | (s_Dthe & 1 ? GS_DITHER : 0) |
               (s_ColClamp & 1 ? GS_CLAMP_COLOR : 0) | (s_Pabe & 1 ? GS_PABE : 0) | (c->fba & 1 ? GS_FBA : 0) |
               (c->zbuf >> 32 & 1 ? 0 : GS_Z_WRITE);
    s->fogcol = (u32)s_FogCol & 0xFFFFFF;
    s->dimx0 = (u32)s_Dimx;
    s->dimx1 = (u32)(s_Dimx >> 32);
    /* rows 0 and 1 are in the low word, 2 and 3 in the high one */
    if ((prim & 0x80) && (prim & 7) >= 1 && (prim & 7) <= 5) {
        s->flags |= (prim & 7) <= 2 ? GS_AA_LINE : GS_AA_TRIANGLE;
    }
    if (!gsKnownFormat(s->fpsm) || !gsKnownFormat(s->zpsm)) {
        FFX_STUB("GS frame format", "unknown format of a frame or depth buffer");
        s->fbmsk = 0xFFFFFFFFu;
        s->flags &= ~GS_Z_WRITE;
        s->fpsm = PSMCT32;
        s->zpsm = PSMZ32;
    }
    s_Indexed = 0;
    if (prim & 0x10) {
        u64 t = c->tex0;

        s->flags |= GS_TEXTURE | (prim & 0x100 ? GS_FIXED_UV : 0) | (t >> 34 & 1 ? GS_TCC : 0) | (s_TexA >> 15 & 1 ? GS_AEM : 0) |
                    (c->tex1 & 1 ? GS_LCM : 0) | (c->tex1 >> 5 & 1 ? GS_MAG_LINEAR : 0);
        s->tbp0 = t & 0x3FFF;
        s->tbw0 = t >> 14 & 63;
        if (s->tbw0 == 0) {
            s->tbw0 = 1;
        }
        psm = t >> 20 & 63;
        if (psm == 8) {
            psm = PSMCT32;
        } else if (psm == 9) {
            psm = PSMCT24;
        }
        s->tpsm = psm;
        s->tw = t >> 26 & 15;
        s->th = t >> 30 & 15;
        s->tw = s->tw > 10 ? 10 : s->tw;
        s->th = s->th > 10 ? 10 : s->th;
        s->tfx = t >> 35 & 3;
        s->mxl = c->tex1 >> 2 & 7;
        s->mxl = s->mxl > 6 ? 6 : s->mxl;
        s->mmin = c->tex1 >> 6 & 7;
        s->mmin = s->mmin > 5 ? 5 : s->mmin;
        s->lodL = c->tex1 >> 19 & 3;
        s->lodK = (s32)((u32)(c->tex1 >> 32) << 20) >> 20;
        s->tbp1 = c->miptbp1 & 0x3FFF;
        s->tbw1 = c->miptbp1 >> 14 & 63;
        s->tbp2 = c->miptbp1 >> 20 & 0x3FFF;
        s->tbw2 = c->miptbp1 >> 34 & 63;
        s->tbp3 = c->miptbp1 >> 40 & 0x3FFF;
        s->tbw3 = c->miptbp1 >> 54 & 63;
        s->tbp4 = c->miptbp2 & 0x3FFF;
        s->tbw4 = c->miptbp2 >> 14 & 63;
        s->tbp5 = c->miptbp2 >> 20 & 0x3FFF;
        s->tbw5 = c->miptbp2 >> 34 & 63;
        s->tbp6 = c->miptbp2 >> 40 & 0x3FFF;
        s->tbw6 = c->miptbp2 >> 54 & 63;
        s->wms = c->clamp & 3;
        s->wmt = c->clamp >> 2 & 3;
        s->minu = c->clamp >> 4 & 1023;
        s->maxu = c->clamp >> 14 & 1023;
        s->minv = c->clamp >> 24 & 1023;
        s->maxv = c->clamp >> 34 & 1023;
        s->ta0 = s_TexA & 255;
        s->ta1 = s_TexA >> 32 & 255;
        if (!gsKnownFormat(psm)) {
            FFX_STUB("GS texture format", "drawn without the texture");
            s->flags &= ~GS_TEXTURE;
        } else {
            GsPages texture = { 0 }, target = { 0 };

            s_Indexed = gsBitsPerPixel(psm) <= 8;
            s->flags |= s_Indexed ? GS_INDEXED : 0;
            gsTexturePages(s, &texture);
            if (gsBitsPerPixel(s->fpsm) == 16 || (textureBits(psm) & ~s->fbmsk)) {
                gsSurfacePages(&target, s->fpsm, s->fbp, s->fbw, (u32)(c->scissor >> 48 & 0x7FF) + 1);
            }
            if ((s->flags & GS_Z_WRITE) && (s->zpsm != PSMZ24 || (textureBits(psm) & 0xFFFFFF))) {
                gsSurfacePages(&target, s->zpsm, s->zbp, s->fbw, (u32)(c->scissor >> 48 & 0x7FF) + 1);
            }
            if (gsPagesMeet(&texture, &target)) {
                s->flags |= GS_FEEDBACK;
            }
        }
    }
    s_Window.ofx = c->xyoffset & 0xFFFF;
    s_Window.ofy = c->xyoffset >> 32 & 0xFFFF;
    s_Window.x0 = c->scissor & 0x7FF;
    s_Window.x1 = (int)(c->scissor >> 16 & 0x7FF) + 1;
    s_Window.y0 = c->scissor >> 32 & 0x7FF;
    s_Window.y1 = (int)(c->scissor >> 48 & 0x7FF) + 1;
    if (s_Window.x1 > (int)s->fbw * 64) {      /* further right lies the next row of pages */
        s_Window.x1 = (int)s->fbw * 64;
    }
    if (squeezed(s) && (s_Window.x0 > EDGE || s_Window.x1 < SCREEN_WIDTH - EDGE)) {
        s_Window.x0 = squeezeX(s_Window.x0, SCREEN_WIDTH / 2) + s_HudShift;
        s_Window.x1 = squeezeX(s_Window.x1, SCREEN_WIDTH / 2) + s_HudShift;
        if (s_Window.x0 < 0) s_Window.x0 = 0;
        if (s_Window.x1 > SCREEN_WIDTH) s_Window.x1 = SCREEN_WIDTH;
    }
    if (squeezed(s) && gsScale == 1) {
        s->flags |= GS_MAG_LINEAR | GS_NARROW;      /* letters lose columns at 1x otherwise */
        s->mmin |= 1;
    }
    if (s_Indexed) {
        u32 key = (u32)(c->tex0 >> 51 & 0x3EF) << 8 | s->tpsm;      /* format of the palette, its place, format of the texture */

        if (s_PaletteDirty || key != s_PaletteKey) {
            GsState saved = *s;

            buildPalette(c->tex0);
            s_States[s_StateCount] = saved;      /* gsFlush, to make room, has moved the place */
        }
        s_PaletteIndex = s_PaletteCount - 1;
        s_PaletteKey = key;
        s_PaletteDirty = 0;
    }
    s = &s_States[s_StateCount++];
    s_StateGen++;
    gsSurfacePages(&s_Targets, s->fpsm, s->fbp, s->fbw, (u32)s_Window.y1);
    if (s->flags & GS_Z_WRITE) {
        gsSurfacePages(&s_Targets, s->zpsm, s->zbp, s->fbw, (u32)s_Window.y1);
    }
    s_StateDirty = 0;
}

/* ---- windows on a wide screen ---- */

static float s_Squeeze = 1.0f;
static int s_HudShift;

void gsSqueeze(float width)
{
    s_StateDirty |= width != s_Squeeze;
    s_Squeeze = width;
}

void gsHudShift(int pixels)
{
    s_StateDirty |= pixels != s_HudShift;
    s_HudShift = pixels;
}

/* Only what goes to one of the two frame buffers: the game also draws into textures */
static int squeezed(const GsState *s)
{
    return s_Squeeze != 1.0f && s->fbw == SCREEN_WIDTH / 64 && (s->fbp == 0 || s->fbp == SCREEN_SECOND);
}

static int squeezeX(int x, int center)
{
    return center + (int)floorf((float)(x - center) * s_Squeeze + 0.5f);
}

/* ---- vertices ---- */

static GsVertex s_Current, s_Queue[3];
static int s_Queued;

static void drawPrimitive(int kind, const GsVertex *v, int gouraud)
{
    GsVertex narrow[3];
    int i, count = kind == GS_TRIANGLE ? 3 : kind == GS_POINT ? 1 : 2, left, right;

    if (!frontModule()) {
        return;
    }
    if (s_PrimCount == MAX_PRIMS) {
        gsFlush();
    }
    if (s_StateDirty) {
        buildState();
    }
    s_Window.scale = gsScale;
    s_Window.snap = 0;
    if (squeezed(&s_States[s_StateCount - 1])) {
        const GsState *st = &s_States[s_StateCount - 1];
        int isFullScreenEffect = !(st->flags & GS_TEXTURE) || (st->flags & GS_FEEDBACK) ||
                                 st->tbp0 == 0 || st->tbp0 == SCREEN_SECOND;

        left = right = v[0].x;
        for (i = 1; i < count; i++) {
            left = v[i].x < left ? v[i].x : left;
            right = v[i].x > right ? v[i].x : right;
        }
        /* Untextured fades/bars and framebuffer feedback effects still cover the whole 16:9 width;
         * normal textured 2D sprites (e.g. expanding title logo fade-out) stay 4:3 squeezed. */
        if (!isFullScreenEffect || left - s_Window.ofx > EDGE * 16 || right - s_Window.ofx < (SCREEN_WIDTH - EDGE) * 16) {
            memcpy(narrow, v, count * sizeof(*v));
            for (i = 0; i < count; i++) {
                narrow[i].x = squeezeX(v[i].x, s_Window.ofx + SCREEN_WIDTH / 2 * 16) + s_HudShift * 16;
            }
            if (kind == GS_SPRITE && narrow[0].x == narrow[1].x && v[0].x != v[1].x) {
                narrow[v[0].x < v[1].x].x++;
            }
            s_Window.snap = kind == GS_SPRITE;
            v = narrow;
        }
    }
    if (frontModule()->drawVertices) {
        finishWrites();
        frontModule()->drawVertices(&s_States[s_StateCount - 1], s_StateGen, s_Indexed ? s_Palettes[s_PaletteIndex] : NULL,
                                    s_Indexed ? s_PaletteGen : 0, kind, v, gouraud, &s_Window);
        frontCount(1);
        return;
    }
    if (gsSetup(&s_Prims[s_PrimCount], kind, v, gouraud, &s_States[s_StateCount - 1], &s_Window)) {
        s_Prims[s_PrimCount].state = s_StateCount - 1;
        s_Prims[s_PrimCount].palette = s_Indexed ? s_PaletteIndex : 0;
        if (ffxOptions.textureList) {
            int first = !s_PrimCount || s_Prims[s_PrimCount - 1].state != s_StateCount - 1;

            materialDraw(&s_States[s_StateCount - 1], &s_Prims[s_PrimCount], s_PaletteKey, first);
        }
        s_PrimCount++;
        frontCount(1);
    }
}

static void vertex(u32 x, u32 y, u32 z, int draw)
{
    u32 prim = mode();
    int gouraud = prim >> 3 & 1;

    s_Current.x = (s32)x;
    s_Current.y = (s32)y;
    s_Current.z = z;
    s_Queue[s_Queued++] = s_Current;
    switch (prim & 7) {
    case 0:
        if (draw) {
            drawPrimitive(GS_POINT, s_Queue, 1);
        }
        s_Queued = 0;
        break;
    case 1:
    case 2:
        if (s_Queued == 2) {
            if (draw) {
                drawPrimitive(GS_LINE, s_Queue, gouraud);
            }
            s_Queue[0] = s_Queue[1];
            s_Queued = (prim & 7) == 2;
        }
        break;
    case 3:
        if (s_Queued == 3) {
            if (draw) {
                drawPrimitive(GS_TRIANGLE, s_Queue, gouraud);
            }
            s_Queued = 0;
        }
        break;
    case 4:
    case 5:
        if (s_Queued == 3) {
            if (draw) {
                drawPrimitive(GS_TRIANGLE, s_Queue, gouraud);
            }
            if ((prim & 7) == 4) {
                s_Queue[0] = s_Queue[1];
            }
            s_Queue[1] = s_Queue[2];
            s_Queued = 2;
        }
        break;
    case 6:
        if (s_Queued == 2) {
            if (draw) {
                drawPrimitive(GS_SPRITE, s_Queue, gouraud);
            }
            s_Queued = 0;
        }
        break;
    default:
        s_Queued = 0;
        break;
    }
}

/* ---- transfers ---- */

static u32 s_X, s_Y, s_Left;            /* the next pixel of the transfer; pixels to come */
static u8 s_Rest[16];
static u32 s_RestBytes;
static u32 s_Mask[GS_WORDS];            /* bits written by the transfer */
static u8 s_Touched[GS_BLOCKS];
static u32 s_Blocks[GS_BLOCKS], s_BlockCount;
static FfxFileSource s_PatchSource;

static void touch(u32 address, u32 bits)
{
    u32 word = address >> 3, block = word >> 6;

    if (!s_Touched[block]) {
        s_Touched[block] = 1;
        s_Blocks[s_BlockCount++] = block;
    }
    s_Mask[word] |= bits;
}

/* Tells the module what was written */
static void finishWrites(void)
{
    static FfxBlockWrite writes[GS_BLOCKS];
    u32 i, j;

    if (!s_BlockCount) {
        return;
    }
    {
        GsPages writtenPages = { 0 };
        for (i = 0; i < s_BlockCount; i++) {
            u32 page = s_Blocks[i] / 32;
            writtenPages.bits[page / 64] |= 1ull << (page % 64);
        }
        clutCacheInvalidatePages(&writtenPages);
    }
    for (i = 0; i < s_BlockCount; i++) {
        const u32 *mask = &s_Mask[s_Blocks[i] * 64];

        for (j = 0; j < 64 && mask[j] == ~0u; j++) {
        }
        writes[i].block = s_Blocks[i];
        writes[i].mask = j < 64 ? mask : 0;
        texturePatch(s_Blocks[i], gsMemory + s_Blocks[i] * 64, writes[i].mask, s_PatchSource);
    }
    if (frontModule()) {
        frontModule()->written(writes, s_BlockCount);
    }
    for (i = 0; i < s_BlockCount; i++) {
        memset(&s_Mask[s_Blocks[i] * 64], 0, 64 * sizeof(u32));
        s_Touched[s_Blocks[i]] = 0;
    }
    s_BlockCount = 0;
}

static void put(u32 psm, u32 bp, u32 bw, u32 x, u32 y, u32 value, int bits)
{
    u32 a = gsPixelAddress(psm, bp, bw, x & 2047, y & 2047), shift = (a & 7) * 4;
    u32 mask = (bits == 32 ? ~0u : (1u << bits) - 1) << shift;

    gsMemory[a >> 3] = (gsMemory[a >> 3] & ~mask) | (value << shift & mask);
    touch(a, mask);
}

static void restoreRectangle(u32 psm, u32 bp, u32 bw, u32 x, u32 y, u32 w, u32 h)
{
    GsPages pages = { 0 };

    gsTransferPages(&pages, psm, bp, bw, x, y, w, h);
    textureRestore(&pages);
}

static void copyLocal(void)
{
    u32 sbp = s_BitBltBuf & 0x3FFF, sbw = s_BitBltBuf >> 16 & 63, spsm = s_BitBltBuf >> 24 & 63;
    u32 dbp = s_BitBltBuf >> 32 & 0x3FFF, dbw = s_BitBltBuf >> 48 & 63, dpsm = s_BitBltBuf >> 56 & 63;
    u32 sx = s_TrxPos & 2047, sy = s_TrxPos >> 16 & 2047, dx = s_TrxPos >> 32 & 2047, dy = s_TrxPos >> 48 & 2047;
    u32 w = s_TrxReg & 4095, h = s_TrxReg >> 32 & 4095, x, y, dir = s_TrxPos >> 59 & 3;
    int bits = gsBitsPerPixel(spsm);
    GsPages pages = { 0 };
    u32 *copy;

    if (!bits || bits != gsBitsPerPixel(dpsm)) {
        FFX_STUB("GS local copy", "not done, the formats differ in size");
        return;
    }
    if (dir) {
        FFX_STUB("GS local copy direction", "ignored; overlapping copies read the old contents");
    }
    gsTransferPages(&pages, spsm, sbp, sbw, sx, sy, w, h);
    readBack(&pages);
    restoreRectangle(dpsm, dbp, dbw, dx, dy, w, h);
    copy = malloc((size_t)w * h * 4 + 4);
    for (y = 0; y < h; y++) {
        for (x = 0; x < w; x++) {
            copy[y * w + x] = gsReadPixel(spsm, sbp, sbw, (sx + x) & 2047, (sy + y) & 2047);
        }
    }
    for (y = 0; y < h; y++) {
        for (x = 0; x < w; x++) {
            put(dpsm, dbp, dbw, dx + x, dy + y, copy[y * w + x], bits);
        }
    }
    free(copy);
    if (ffxOptions.textureList) {
        materialCopy(s_BitBltBuf, s_TrxPos, w, h);
    }
    finishWrites();
}

static void startTransfer(void)
{
    s_X = s_Y = s_RestBytes = 0;
    s_PatchSource = (FfxFileSource){ -1, -1, 0 };
    s_Left = (u32)(s_TrxReg & 4095) * (u32)(s_TrxReg >> 32 & 4095);
    if (gsTrace) {
        fprintf(gsTrace, "transfer %d buf %016llX pos %016llX size %016llX\n", (int)s_TrxDir, (unsigned long long)s_BitBltBuf,
                (unsigned long long)s_TrxPos, (unsigned long long)s_TrxReg);
    }
    if (s_TrxDir == 2) {
        copyLocal();
    } else if (s_TrxDir == 0 && !gsKnownFormat(s_BitBltBuf >> 56 & 63)) {
        FFX_STUB("GS transfer format", "the data is dropped");
        s_Left = 0;
    }
}

/* Reuse the renderer layout only for complete images. Partial writes still
 * merge with the existing pixels below, including animated eyes and mouths. */
static void uploadImage(const Texture *image, u32 base)
{
    static FfxBlockWrite blocks[GS_BLOCKS];
    u32 count = image->bytes / 256;

    {
        GsPages imgPages = { 0 };
        u32 p0 = base / 32, p1 = (base + count - 1) / 32;
        for (u32 p = p0; p <= p1 && p < GS_PAGES; p++) {
            imgPages.bits[p / 64] |= 1ull << (p % 64);
        }
        clutCacheInvalidatePages(&imgPages);
    }

    if (base % 32 == 0 && (!frontModule() || frontModule()->imagePages)) {
        textureDefer(image, base / 32);
        if (frontModule()) {
            frontModule()->imagePages(base / 32, count / 32);
        }
        return;
    }
    if (base % 32) {
        for (u32 i = base / 32; i <= (base + count - 1) / 32; i++) {
            textureRestorePage(i);
        }
    }
    memcpy(gsMemory + base * 64, texturePacked(image), image->bytes);
    if (frontModule()) {
        for (u32 i = 0; i < count; i++) {
            blocks[i].block = base + i;
        }
        frontModule()->written(blocks, count);
    }
}

static void imageData(const u8 *data, u32 bytes)
{
    u32 dbp = s_BitBltBuf >> 32 & 0x3FFF, dbw = s_BitBltBuf >> 48 & 63, psm = s_BitBltBuf >> 56 & 63;
    u32 dx = s_TrxPos >> 32 & 2047, dy = s_TrxPos >> 48 & 2047, w = s_TrxReg & 4095;
    int bits = gsBitsPerPixel(psm);
    u32 i = 0;

    if (s_TrxDir != 0 || !s_Left) {
        return;
    }
    if (gsTrace) {
        FfxFileSource source;
        u32 length = (s_Left * bits + 7) / 8;

        length = length < bytes ? length : bytes;
        for (u32 at = 0; at < length;) {
            u32 span = ffxFileSpan(data + at, &source);

            if (!span) {
                fprintf(gsTrace, "upload %u bytes from unidentified buffer\n", length - at);
                break;
            }
            span = span < length - at ? span : length - at;
            if (source.group == FFX_FILE_EXECUTABLE) {
                fprintf(gsTrace, "upload %u bytes from SCES_504.90 offset %u\n", span, source.offset);
            } else {
                fprintf(gsTrace, "upload %u bytes from group %d file %d offset %u\n", span, source.group, source.file, source.offset);
            }
            at += span;
        }
    }
    if (ffxOptions.textureList && bits && w) {
        u32 pixels = bytes * 8 / bits;

        materialUpload(data, bytes, psm, dbp, dbw, dx, dy, w, s_Y * w + s_X, pixels < s_Left ? pixels : s_Left);
    }
    if (!dx && !dy && !s_X && !s_Y && !s_BlockCount &&
        bytes <= (GS_BLOCKS - dbp) * 256) {
        const Texture *image = textureImage(data, w, s_TrxReg >> 32 & 4095, psm, dbw, bytes);

        if (image) {
            uploadImage(image, dbp);
            textureBind(image, dbp, data);
            s_Left = 0;
            return;
        }
    }
    /* Fast path for uniform 16x16 24-bit block fills (e.g. op_zbuf_fill / op_vram_fill_rgb
     * which clears VRAM via ~187 separate 16x16 PSMZ24/PSMCT24 transfers per frame).
     * In GS 24-bit layout, 16x16 at (0,0) is a bijection onto 4 contiguous blocks:
     * (dbp + (psm >= PSMZ32 ? 24 : 0) + 0..3) & 0x3FFF. */
    if (!dx && !dy && !s_X && !s_Y && !s_BlockCount &&
        w == 16 && (s_TrxReg >> 32 & 4095) == 16 && s_Left == 256 && bytes >= 768 &&
        (psm == PSMZ24 || psm == PSMCT24)) {
        u32 v = (u32)data[0] | ((u32)data[1] << 8) | ((u32)data[2] << 16);
        int uniform = 1;
        if (v == 0) {
            u64 acc = 0;
            for (u32 k = 0; k < 768; k += 8) {
                u64 w8;
                memcpy(&w8, data + k, 8);
                acc |= w8;
            }
            uniform = (acc == 0);
        } else {
            for (u32 k = 3; k < 768; k += 3) {
                if (data[k] != (u8)v || data[k + 1] != (u8)(v >> 8) || data[k + 2] != (u8)(v >> 16)) {
                    uniform = 0;
                    break;
                }
            }
        }
        if (uniform) {
            static u32 kMask24[64];
            if (!kMask24[0]) {
                for (u32 k = 0; k < 64; k++) kMask24[k] = 0x00FFFFFFu;
            }
            static const FfxFileSource kNoSource = { -1, -1, 0 };
            restoreRectangle(psm, dbp, dbw, 0, 0, 16, 16);
            u32 base = (psm >= PSMZ32) ? 24u : 0u;
            FfxBlockWrite writes[4];
            GsPages writtenPages = { 0 };
            for (u32 b = 0; b < 4; b++) {
                u32 blk = (dbp + base + b) & 0x3FFFu;
                u32 *dst = gsMemory + blk * 64;
                for (u32 k = 0; k < 64; k++) {
                    dst[k] = (dst[k] & 0xFF000000u) | v;
                }
                u32 page = blk / 32;
                writtenPages.bits[page / 64] |= 1ull << (page % 64);
                writes[b].block = blk;
                writes[b].mask = kMask24;
                texturePatch(blk, dst, kMask24, kNoSource);
            }
            clutCacheInvalidatePages(&writtenPages);
            if (frontModule()) {
                frontModule()->written(writes, 4);
            }
            s_Left = 0;
            return;
        }
    }
    if (!s_X && !s_Y) {
        ffxFileSpan(data, &s_PatchSource);
        restoreRectangle(psm, dbp, dbw, dx, dy, w, s_TrxReg >> 32 & 4095);
    }
#define NEXT(value) \
    do { \
        put(psm, dbp, dbw, dx + s_X, dy + s_Y, value, bits); \
        if (++s_X == w) { \
            s_X = 0; \
            s_Y++; \
        } \
        s_Left--; \
    } while (0)
    switch (bits) {
    case 32:
        for (; i + 4 <= bytes && s_Left; i += 4) {
            NEXT(*(const u32 *)(data + i));
        }
        break;
    case 24:      /* a pixel may lie in two pieces of data */
        for (; i < bytes && s_Left; i++) {
            s_Rest[s_RestBytes++] = data[i];
            if (s_RestBytes == 3) {
                NEXT(s_Rest[0] | (u32)s_Rest[1] << 8 | (u32)s_Rest[2] << 16);
                s_RestBytes = 0;
            }
        }
        break;
    case 16:
        for (; i + 2 <= bytes && s_Left; i += 2) {
            NEXT(*(const u16 *)(data + i));
        }
        break;
    case 8:
        for (; i < bytes && s_Left; i++) {
            NEXT(data[i]);
        }
        break;
    case 4:
        for (; i < bytes && s_Left; i++) {
            NEXT(data[i] & 15);
            if (s_Left) {
                NEXT(data[i] >> 4);
            }
        }
        break;
    }
    if (!s_Left) {
        finishWrites();
    }
}

/* The other direction: the rectangle of the registers in the form in which the GS would send it. */
void gsStoreImage(u64 bitbltbuf, u64 trxpos, u64 trxreg, void *out, u32 size)
{
    u32 bp = bitbltbuf & 0x3FFF, bw = bitbltbuf >> 16 & 63, psm = bitbltbuf >> 24 & 63;
    u32 sx = trxpos & 2047, sy = trxpos >> 16 & 2047, w = trxreg & 4095, h = trxreg >> 32 & 4095, x, y;
    u8 *p = out, *end = p + size;
    int bits = gsBitsPerPixel(psm), half = 0;
    GsPages pages = { 0 };

    gsFlush();
    gsTransferPages(&pages, psm, bp, bw, sx, sy, w, h);
    gsHostRead = 1;
    readBack(&pages);
    gsHostRead = 0;
    memset(out, 0, size);
    for (y = 0; y < h; y++) {
        for (x = 0; x < w && p + (bits + 7) / 8 <= end; x++) {
            u32 c = gsReadPixel(psm, bp, bw, (sx + x) & 2047, (sy + y) & 2047);

            if (bits == 4) {
                *p |= c << half * 4;
                p += half;
                half ^= 1;
            } else {
                memcpy(p, &c, bits / 8);
                p += bits / 8;
            }
        }
    }
    if (ffxOptions.textureList && psm == PSMCT32 && !sx && !sy && bw == 8 && w == 512 && h == 32 &&
        size >= 65536 && bp <= GS_BLOCKS - 256) {
        materialStore(out, bp);
    }
}

void gsStoreCurrent(void *out, u32 size)
{
    gsStoreImage(s_BitBltBuf, s_TrxPos, s_TrxReg, out, size);
}

/* ---- register writes ---- */

static void setState(u64 *reg, u64 value)
{
    if (*reg != value) {
        *reg = value;
        s_StateDirty = 1;
    }
}

static void setTex0(Context *c, u64 value)
{
    setState(&c->tex0, value);
    if (value >> 61 & 7) {      /* CLD: the palette may change */
        loadClut(value);
    }
    if (c->tex1 >> 9 & 1) {      /* MTBA: levels 1 to 3 follow the texture */
        u32 bp = value & 0x3FFF, bw = value >> 14 & 63, i;
        u32 size = ((1u << (value >> 26 & 15)) * (1u << (value >> 30 & 15)) * (u32)gsBitsPerPixel(value >> 20 & 63)) / 2048;
        u64 levels = 0;

        for (i = 0; i < 3; i++) {
            bp += size;
            size /= 4;
            bw = bw > 1 ? bw / 2 : 1;
            levels |= (u64)((bp & 0x3FFF) | bw << 14) << i * 20;
        }
        c->miptbp1 = levels;
    }
}

void gsWriteRegister(u32 reg, u64 value)
{
    Context *c = &s_Context[reg & 1];

    switch (reg) {
    case 0x00:
        if ((s_Prim ^ value) & 0x7F8) {
            s_StateDirty = 1;
        }
        s_Prim = value & 0x7FF;
        s_Queued = 0;
        break;
    case 0x01: {
        u32 color = (u32)value, q = (u32)(value >> 32);

        memcpy(s_Current.rgba, &color, 4);
        memcpy(&s_Current.q, &q, 4);
        break;
    }
    case 0x02: {
        u32 s = (u32)value, t = (u32)(value >> 32);

        memcpy(&s_Current.s, &s, 4);
        memcpy(&s_Current.t, &t, 4);
        break;
    }
    case 0x03:
        s_Current.u = value & 0x3FFF;
        s_Current.v = value >> 16 & 0x3FFF;
        break;
    case 0x04:
    case 0x0C:
        s_Current.fog = (u8)(value >> 56);
        vertex(value & 0xFFFF, value >> 16 & 0xFFFF, value >> 32 & 0xFFFFFF, reg == 0x04);
        break;
    case 0x05:
    case 0x0D:
        vertex(value & 0xFFFF, value >> 16 & 0xFFFF, (u32)(value >> 32), reg == 0x05);
        break;
    case 0x06:
    case 0x07:
        setTex0(c, value);
        break;
    case 0x08:
    case 0x09:
        setState(&c->clamp, value);
        break;
    case 0x0A:
        s_Current.fog = (u8)(value >> 56);
        break;
    case 0x0F:
        break;
    case 0x14:
    case 0x15:
        setState(&c->tex1, value);
        break;
    case 0x16:
    case 0x17:      /* TEX2: the parts of TEX0 for the format and the palette */
        setTex0(c, (c->tex0 & ~0xFFFFFFE003F00000ull) | (value & 0xFFFFFFE003F00000ull));
        break;
    case 0x18:
    case 0x19:
        setState(&c->xyoffset, value);
        break;
    case 0x1A:
        setState(&s_PrModeCont, value);
        break;
    case 0x1B:
        setState(&s_PrMode, value);
        break;
    case 0x1C:
        s_TexClut = value;
        break;
    case 0x22:
        if (value & 3) {
            FFX_STUB("GS SCANMSK", "every line is drawn");
        }
        break;
    case 0x34:
    case 0x35:
        setState(&c->miptbp1, value);
        break;
    case 0x36:
    case 0x37:
        setState(&c->miptbp2, value);
        break;
    case 0x3B:
        if (s_TexA != value) {
            s_PaletteDirty = 1;
        }
        setState(&s_TexA, value);
        break;
    case 0x3D:
        setState(&s_FogCol, value);
        break;
    case 0x3F:      /* TEXFLUSH: textures are always read from memory */
        break;
    case 0x40:
    case 0x41:
        setState(&c->scissor, value);
        break;
    case 0x42:
    case 0x43:
        setState(&c->alpha, value);
        break;
    case 0x44:
        setState(&s_Dimx, value);
        break;
    case 0x45:
        setState(&s_Dthe, value);
        break;
    case 0x46:
        setState(&s_ColClamp, value);
        break;
    case 0x47:
        setState(&s_Context[0].test, value);
        break;
    case 0x48:
        setState(&s_Context[1].test, value);
        break;
    case 0x49:
        setState(&s_Pabe, value);
        break;
    case 0x4A:
    case 0x4B:
        setState(&c->fba, value);
        break;
    case 0x4C:
    case 0x4D:
        setState(&c->frame, value);
        break;
    case 0x4E:
    case 0x4F:
        setState(&c->zbuf, value);
        break;
    case 0x50:
        s_BitBltBuf = value;
        break;
    case 0x51:
        s_TrxPos = value;
        break;
    case 0x52:
        s_TrxReg = value;
        break;
    case 0x53:
        finishWrites();
        gsFlush();
        s_TrxDir = value & 3;
        startTransfer();
        break;
    case 0x54:
        gsFlush();
        imageData((const u8 *)&value, 8);
        break;
    case 0x60:
    case 0x61:
    case 0x62:      /* SIGNAL, FINISH, LABEL: nobody waits */
        break;
    default:
        FFX_STUB("GS register", "a write to an unknown register is ignored");
        break;
    }
}

/* ---- GIF ---- */

typedef struct Path {
    u32 loops, regCount, reg, format;
    u64 regs;
} Path;

static Path s_Paths[2];
static float s_Q = 1.0f;      /* the Q of the last packed ST; packed RGBAQ takes it */

static void packed(u32 descriptor, const u32 *d)
{
    switch (descriptor) {
    case 0x0:
        gsWriteRegister(0, d[0] & 0x7FF);
        break;
    case 0x1:
        s_Current.rgba[0] = (u8)d[0];
        s_Current.rgba[1] = (u8)d[1];
        s_Current.rgba[2] = (u8)d[2];
        s_Current.rgba[3] = (u8)d[3];
        s_Current.q = s_Q;
        break;
    case 0x2:
        memcpy(&s_Current.s, &d[0], 4);
        memcpy(&s_Current.t, &d[1], 4);
        memcpy(&s_Q, &d[2], 4);
        break;
    case 0x3:
        s_Current.u = d[0] & 0x3FFF;
        s_Current.v = d[1] & 0x3FFF;
        break;
    case 0x4:
    case 0xC:
        s_Current.fog = (u8)(d[3] >> 4);
        vertex(d[0] & 0xFFFF, d[1] & 0xFFFF, d[2] >> 4 & 0xFFFFFF, descriptor == 0x4 && !(d[3] & 0x8000));
        break;
    case 0x5:
    case 0xD:
        vertex(d[0] & 0xFFFF, d[1] & 0xFFFF, d[2], descriptor == 0x5 && !(d[3] & 0x8000));
        break;
    case 0xA:
        s_Current.fog = (u8)(d[3] >> 4);
        break;
    case 0xE:
        gsWriteRegister(d[2] & 0xFF, d[0] | (u64)d[1] << 32);
        break;
    case 0xF:
        break;
    default:      /* TEX0, CLAMP: the lower 64 bits as they are */
        gsWriteRegister(descriptor, d[0] | (u64)d[1] << 32);
        break;
    }
}

void gsDrawSurface(u32 primitive, const void *vertices, u32 count, int perspective)
{
    const u32 *v = vertices;

    frontMarkSolid();
    s_Q = 1;
    gsWriteRegister(0, primitive);
    for (u32 i = 0; i < count; i++, v += 12) {
        packed(perspective ? 2 : 3, v);
        packed(1, v + 4);
        packed(4, v + 8);
    }
}

int gsDrawStaticMap(u32 primitive, u64 meshKey, const HwMapVertex *verts3d, u32 vertCount,
                    const float mvp[16], const float envMat[16], const float fog[2], const float tint[4], const float bias[4],
                    float colorAnimWeight, int cull)
{
    if (!frontModule() || !frontModule()->drawStaticMap || s_Squeeze != 1.0f || !vertCount) {
        return 0;
    }
    frontMarkSolid();
    s_Q = 1;
    gsWriteRegister(0, primitive);
    if (s_StateDirty || !s_StateCount) {
        buildState();
    }
    s_Window.scale = gsScale;
    s_Window.snap = 0;
    finishWrites();
    frontModule()->drawStaticMap(&s_States[s_StateCount - 1], s_StateGen,
                                 s_Indexed ? s_Palettes[s_PaletteIndex] : NULL,
                                 s_Indexed ? s_PaletteGen : 0,
                                 &s_Window, meshKey, verts3d, vertCount, mvp, envMat, fog, tint, bias, colorAnimWeight, cull);
    frontCount(vertCount / 3);
    return 1;
}

void gsDrawShadow(u32 primitive, const void *vertices, u32 count, const u32 *colour, int semi)
{
    const u32 *v = vertices;

    s_Q = 1;
    packed(1, colour);
    gsWriteRegister(0x22, semi ? 2 : 0);
    gsWriteRegister(0, primitive);
    for (u32 i = 0; i < count; i++, v += 8) {
        packed(3, v);
        packed(4, v + 4);
    }
    gsWriteRegister(0x22, 0);
}

void gifWrite(int path, const void *data, u32 quadwords)
{
    Path *p = &s_Paths[path];
    const u32 *d = data;
    u32 used = 0;

    while (used < quadwords) {
        if (!p->loops) {
            u64 tag = d[0] | (u64)d[1] << 32;

            p->regs = d[2] | (u64)d[3] << 32;
            p->loops = tag & 0x7FFF;
            p->format = tag >> 58 & 3;
            p->regCount = tag >> 60 ? (u32)(tag >> 60) : 16;
            p->reg = 0;
            d += 4;
            used++;
            if (p->loops) {
                s_Q = 1.0f;
                if (p->format == 0 && tag >> 46 & 1) {
                    gsWriteRegister(0, tag >> 47 & 0x7FF);
                }
            }
        } else if (p->format == 0) {
            packed(p->regs >> p->reg * 4 & 15, d);
            d += 4;
            used++;
            if (++p->reg == p->regCount) {
                p->reg = 0;
                p->loops--;
            }
        } else if (p->format == 1) {
            int half;

            for (half = 0; half < 2 && p->loops; half++) {
                u32 descriptor = p->regs >> p->reg * 4 & 15;

                if (descriptor != 0xE && descriptor != 0xF) {
                    gsWriteRegister(descriptor, d[half * 2] | (u64)d[half * 2 + 1] << 32);
                }
                if (++p->reg == p->regCount) {
                    p->reg = 0;
                    p->loops--;
                }
            }
            d += 4;
            used++;
        } else {
            u32 n = p->loops < quadwords - used ? p->loops : quadwords - used;

            gsFlush();
            imageData((const u8 *)d, n * 16);
            d += n * 4;
            used += n;
            p->loops -= n;
        }
    }
}

void gifReset(void)
{
    memset(s_Paths, 0, sizeof(s_Paths));
    clutCacheClearAll();
}
