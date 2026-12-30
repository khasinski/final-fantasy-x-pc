/* The local memory of the GS: 4 MB, in which the order of the pixels depends on the format, and the display controller. */
#include "gs.h"
#include <string.h>

static u32 s_Memory[GS_WORDS];
u32 *gsMemory = s_Memory;
int gsScale = 1;

#define FN static __attribute__((unused))
#define S (*(const GsState *)0)      /* only the address calculation is used here */
#define P (*(const GsPrim *)0)
#define MEMORY(i) s_Memory[i]
#define TEXEL(i) s_Memory[i]
#define PALETTE(i) 0u
#ifdef __clang__
#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Wnull-dereference"
#endif
#include "gs_pixel.h"
#ifdef __clang__
#pragma clang diagnostic pop
#endif
#undef S
#undef P

int gsKnownFormat(u32 psm)
{
    return gsBitsPerPixel(psm) != 0;
}

int gsBitsPerPixel(u32 psm)
{
    switch (psm) {
    case PSMCT32:
    case PSMZ32:
        return 32;
    case PSMCT24:
    case PSMZ24:
        return 24;
    case PSMCT16:
    case PSMCT16S:
    case PSMZ16:
    case PSMZ16S:
        return 16;
    case PSMT8:
    case PSMT8H:
        return 8;
    case PSMT4:
    case PSMT4HL:
    case PSMT4HH:
        return 4;
    }
    return 0;
}

static u32 pixelMask(u32 psm)
{
    int bits = gsBitsPerPixel(psm);

    return bits == 32 ? ~0u : (1u << bits) - 1;
}

u32 gsReadPixel(u32 psm, u32 bp, u32 bw, u32 x, u32 y)
{
    u32 a = gsAddress(psm, bp, bw, x, y);

    return s_Memory[a >> 3] >> (a & 7) * 4 & pixelMask(psm);
}

/* gsAddress depends on the page only through its number, so a table for one page of each order is enough. */
void gsReadRow(u32 psm, u32 bp, u32 bw, u32 x, u32 y, u32 count, u32 *out)
{
    static u16 s_Order[64][128 * 128];
    static u8 s_Ready[64];
    u32 wide = psm == PSMT8 || psm == PSMT4;
    u32 pageW = wide ? 128 : 64, pageH = psm == PSMT4 ? 128 : psm == PSMT8 || (psm & 7) == 2 ? 64 : 32;
    u32 first = bp * 512 + y / pageH * (wide ? bw >> 1 : bw) * 16384, mask = pixelMask(psm);
    const u16 *order;

    psm &= 63;
    if (!s_Ready[psm]) {
        for (u32 i = 0; i < pageW * pageH; i++) {
            s_Order[psm][i] = (u16)gsAddress(psm, 0, 0, i % pageW, i / pageW);
        }
        s_Ready[psm] = 1;
    }
    order = s_Order[psm] + y % pageH * pageW;
    while (count) {
        u32 page = first + x / pageW * 16384, at = x % pageW, n = pageW - at < count ? pageW - at : count;

        for (u32 i = 0; i < n; i++) {
            u32 a = (page + order[at + i]) & 0x7FFFFF;

            out[i] = s_Memory[a >> 3] >> (a & 7) * 4 & mask;
        }
        out += n;
        x += n;
        count -= n;
    }
}

void gsWritePixel(u32 psm, u32 bp, u32 bw, u32 x, u32 y, u32 value)
{
    u32 a = gsAddress(psm, bp, bw, x, y), shift = (a & 7) * 4, mask = pixelMask(psm) << shift;

    s_Memory[a >> 3] = (s_Memory[a >> 3] & ~mask) | (value << shift & mask);
}

void gsPagesOf(GsPages *pages, u32 psm, u32 bp, u32 bw, u32 x, u32 y, u32 w, u32 h)
{
    u32 pageW = psm == PSMT8 || psm == PSMT4 ? 128 : 64;
    u32 pageH = psm == PSMT4 ? 128 : psm == PSMT8 || (psm & 7) == 2 ? 64 : 32;
    u32 perRow = pageW == 128 ? bw >> 1 : bw, px, py;

    if (!w || !h) {
        return;
    }
    for (py = y / pageH; py <= (y + h - 1) / pageH; py++) {
        for (px = x / pageW; px <= (x + w - 1) / pageW; px++) {
            u32 block = bp + (py * perRow + px) * 32, page = block / 32 % GS_PAGES;

            pages->bits[page / 64] |= 1ull << page % 64;
            if (block % 32) {
                page = (page + 1) % GS_PAGES;
                pages->bits[page / 64] |= 1ull << page % 64;
            }
        }
    }
}

/* The frame and depth buffers are asked for with every change of state, and there are only a few of them. */
void gsSurfacePages(GsPages *pages, u32 psm, u32 bp, u32 bw, u32 lines)
{
    static struct { u32 psm, bp, bw, lines; GsPages pages; } s_Known[8];
    static u32 s_Next;
    u32 i, w;

    for (i = 0; i < 8; i++) {
        if (s_Known[i].bp == bp && s_Known[i].psm == psm && s_Known[i].bw == bw && s_Known[i].lines == lines) {
            break;
        }
    }
    if (i == 8) {
        i = s_Next++ % 8;
        s_Known[i].psm = psm;
        s_Known[i].bp = bp;
        s_Known[i].bw = bw;
        s_Known[i].lines = lines;
        memset(&s_Known[i].pages, 0, sizeof(s_Known[i].pages));
        gsPagesOf(&s_Known[i].pages, psm, bp, bw, 0, 0, bw * 64, lines);
    }
    for (w = 0; w < GS_PAGES / 64; w++) {
        pages->bits[w] |= s_Known[i].pages.bits[w];
    }
}

/* Transfer coordinates wrap at 2048 independently on each axis. */
void gsTransferPages(GsPages *pages, u32 psm, u32 bp, u32 bw, u32 x, u32 y, u32 w, u32 h)
{
    x &= 2047;
    y &= 2047;
    while (h) {
        u32 rows = h < 2048 - y ? h : 2048 - y;

        for (u32 left = w, u = x; left; u = 0) {
            u32 columns = left < 2048 - u ? left : 2048 - u;

            gsPagesOf(pages, psm, bp, bw, u, y, columns, rows);
            left -= columns;
        }
        h -= rows;
        y = 0;
    }
}

/* Pages still needed from the packed copy. Include region repeat, mip levels
 * and address wrap even when the declared size extends past the last page. */
void gsSamplePages(GsPages *pages, const GsState *s, int direct)
{
    u32 u = s->wms < 2 ? (1u << s->tw) - 1 : s->minu | s->maxu;
    u32 v = s->wmt < 2 ? (1u << s->th) - 1 : s->minv | s->maxv;
    u32 first = direct && u < (1u << s->tw) && v < (1u << s->th);

    for (u32 level = first; level <= (s->mmin >= 2 ? s->mxl : 0); level++) {
        gsPagesOf(pages, s->tpsm, (&s->tbp0)[level], (&s->tbw0)[level], 0, 0, (u >> level) + 1, (v >> level) + 1);
    }
}

int gsPagesMeet(const GsPages *a, const GsPages *b)
{
    int i;

    for (i = 0; i < GS_PAGES / 64; i++) {
        if (a->bits[i] & b->bits[i]) {
            return 1;
        }
    }
    return 0;
}

/* ---- display controller ---- */

typedef struct Circuit {
    int on, x, y, w, h;        /* on the screen, in pixels of the frame buffer and lines */
    int sx, sy;                /* first pixel in the buffer */
    u32 bp, bw, psm;
} Circuit;

static Circuit circuit(int on, u64 dispfb, u64 display)
{
    Circuit c;
    int magh = (int)(display >> 23 & 15) + 1, magv = (int)(display >> 27 & 3) + 1;

    c.on = on;
    c.x = (int)(display & 0xFFF) / magh;
    c.y = (int)(display >> 12 & 0x7FF) / magv;
    c.w = ((int)(display >> 32 & 0xFFF) + 1) / magh;
    c.h = ((int)(display >> 44 & 0x7FF) + 1) / magv;
    c.bp = (u32)(dispfb & 0x1FF) * 32;
    c.bw = (u32)(dispfb >> 9 & 63);
    c.psm = (u32)(dispfb >> 15 & 31);
    c.sx = (int)(dispfb >> 32 & 0x7FF);
    c.sy = (int)(dispfb >> 43 & 0x7FF);
    return c;
}

static void describeCircuit(s32 *out, const Circuit *c)
{
    int on = c->on && gsKnownFormat(c->psm);

    out[0] = c->x;
    out[1] = c->y;
    out[2] = on ? c->w : 0;
    out[3] = c->h;
    out[4] = c->sx;
    out[5] = c->sy;
    out[6] = (s32)c->psm;
    out[8] = (s32)c->bp;
    out[9] = (s32)c->bw;
}

void gsDescribeDisplay(GsDisplay *out, const FfxDisplayState *d)
{
    Circuit c1 = circuit(d->pmode & 1, d->dispfb1, d->display1), c2 = circuit(d->pmode >> 1 & 1, d->dispfb2, d->display2);
    const Circuit *big = c2.on ? &c2 : &c1;

    memset(out, 0, sizeof(*out));
    if (!big->on) {
        return;
    }
    out->width = big->w < FFX_PICTURE_WIDTH ? big->w : FFX_PICTURE_WIDTH;
    out->height = big->h < FFX_PICTURE_HEIGHT ? big->h : FFX_PICTURE_HEIGHT;
    describeCircuit(&out->uniforms[0], &c1);
    describeCircuit(&out->uniforms[12], &c2);
    out->uniforms[10] = gsScale;
    /* Against flicker on a television the game shows the mean of each line and the next one: the circuits read the same buffer
     * one line apart. In a finer grid that would draw every edge twice, so there they are one sample apart. */
    if (c1.on && c2.on && c1.bp == c2.bp && c1.bw == c2.bw && c1.psm == c2.psm) {
        int apart = c1.sy - c1.y - (c2.sy - c2.y);

        out->uniforms[22] = apart == 1 || apart == -1 ? apart * (1 - gsScale) : 0;
    }
    out->uniforms[7] = d->field;
    out->uniforms[24] = big->x;
    out->uniforms[25] = big->y;
    out->uniforms[26] = out->width;
    out->uniforms[27] = out->height;
    out->uniforms[28] = d->pmode >> 5 & 1;
    out->uniforms[29] = d->pmode >> 8 & 255;
    out->uniforms[30] = d->pmode >> 7 & 1;
    out->uniforms[31] = d->bgcolor & 0xFFFFFF;
}

/* A screen update needs only the two display rectangles. At higher scales
 * the first circuit can extend by a fraction of a line in either direction. */
void gsDisplayPages(GsPages *pages, const GsDisplay *display)
{
    for (u32 i = 0; i < 2; i++) {
        const s32 *c = display->uniforms + i * 12;
        int shift = i ? 0 : display->uniforms[22];
        u32 y = c[5], h = c[3];

        if (shift < 0 && y) {
            y--;
            h++;
        } else if (shift > 0) {
            h++;
        }
        gsTransferPages(pages, c[6], c[8], c[9], c[4], y, c[2], h);
    }
}

static int fetch(const Circuit *c, int x, int y, u32 *color)
{
    x -= c->x;
    y -= c->y;
    if (!c->on || x < 0 || y < 0 || x >= c->w || y >= c->h || !gsKnownFormat(c->psm)) {
        return 0;
    }
    *color = gsReadPixel(c->psm, c->bp, c->bw, (u32)(c->sx + x) & 2047, (u32)(c->sy + y) & 2047);
    if ((c->psm & 7) == 2) {
        *color = gsExpand16(*color);
    } else if (c->psm & 1) {
        *color |= 0x80000000u;
    }
    return 1;
}

/* The two read circuits and the background, merged as PMODE says. The picture is cut to the circuits' common frame. */
void gsReadDisplay(const FfxDisplayState *d, FfxPicture *picture)
{
    int x, y, i;
    Circuit c1 = circuit(d->pmode & 1, d->dispfb1, d->display1);
    Circuit c2 = circuit(d->pmode >> 1 & 1, d->dispfb2, d->display2);
    const Circuit *big = c2.on ? &c2 : &c1;
    int left = big->x, top = big->y;

    picture->stride = FFX_PICTURE_WIDTH;
    picture->width = big->on ? big->w : 0;
    picture->height = big->on ? big->h : 0;
    if (picture->width > FFX_PICTURE_WIDTH) {
        picture->width = FFX_PICTURE_WIDTH;
    }
    if (picture->height > FFX_PICTURE_HEIGHT) {
        picture->height = FFX_PICTURE_HEIGHT;
    }
    for (y = 0; y < picture->height; y++) {
        for (x = 0; x < picture->width; x++) {
            u32 a = 0, b, out = 0;
            int in1 = fetch(&c1, x + left, y + top, &a);

            if (d->pmode >> 7 & 1 || !fetch(&c2, x + left, y + top, &b)) {
                b = (u32)d->bgcolor & 0xFFFFFF;
            }
            if (in1) {
                int alpha = d->pmode >> 5 & 1 ? (int)(d->pmode >> 8 & 255) : (int)(a >> 24) * 2;

                alpha = alpha > 255 ? 255 : alpha;
                for (i = 0; i < 24; i += 8) {
                    out |= (((a >> i & 255) * alpha + (b >> i & 255) * (255 - alpha)) / 255) << i;
                }
            } else {
                out = b & 0xFFFFFF;
            }
            picture->pixels[y * FFX_PICTURE_WIDTH + x] = out | 0xFF000000u;
        }
    }
    /* Keep the scanlines of this field. Never mix in a line from the other instant. */
    if (d->field && picture->height > 1) {
        for (y = d->field & 1; y < picture->height; y += 2) {
            u32 *row = picture->pixels + y * FFX_PICTURE_WIDTH;
            const u32 *above = row + (y ? -FFX_PICTURE_WIDTH : FFX_PICTURE_WIDTH);
            const u32 *below = row + (y + 1 < picture->height ? FFX_PICTURE_WIDTH : -FFX_PICTURE_WIDTH);

            for (x = 0; x < picture->width; x++) {
                u32 a = above[x], b = below[x];

                row[x] = (a | b) - (((a ^ b) & 0xFEFEFEFEu) >> 1); /* per-channel rounded mean */
            }
        }
    }
}

u32 gsPixelAddress(u32 psm, u32 bp, u32 bw, u32 x, u32 y)
{
    return gsAddress(psm, bp, bw, x, y);
}
