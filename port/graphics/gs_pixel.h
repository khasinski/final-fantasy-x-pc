/* What the GS does with one pixel. This file is C and GLSL at once: the software renderer (soft.c) compiles it as C, the GPU
 * renderer (shaders/raster.comp) as a compute shader, so both follow the same rules. Only what both languages know may be
 * used: int, uint, float, bool, structures of them, no pointers, no initialisers of structures, no arrays in functions.
 *
 * The includer defines
 *   MEMORY(i)    word i of the GS's local memory, for the frame and depth buffers
 *   TEXEL(i)     the same for textures. Differs from MEMORY if a primitive reads the buffer that it draws to.
 *   PALETTE(i)   colour i of the palette of the current state, 32 bits
 *   S            the current GsState, P the current GsPrim
 *   FN           what stands before a function
 */

/* C lacks a few things of GLSL. They are taken away again at the end of the file. */
#ifndef GLSL
#include <math.h>
#include <string.h>
#define int(x) ((int)(x))
#define uint(x) ((uint)(x))
#define float(x) ((float)(x))
#define floor(x) floorf(x)
#define abs(x) fabsf(x)
#define min(a, b) ((a) < (b) ? (a) : (b))
#if !defined(__STDC_VERSION__) || __STDC_VERSION__ < 202311L
typedef int bool;
#define true 1
#define false 0
#endif
FN uint floatBitsToUint(float x)
{
    uint bits;

    memcpy(&bits, &x, sizeof(bits));
    return bits;
}
#endif

/* ---- local memory ---- */

/* Where a pixel lies: in units of 4 bits, 23 bits long. The memory consists of pages of 8 KB, 32 blocks each, 4 columns each.
 * bp counts blocks, bw 64 pixels. */
FN uint gsAddress(uint psm, uint bp, uint bw, uint x, uint y)
{
    uint page, block, column, word, swapped;

    if (psm == PSMT8) {
        page = (y >> 6) * (bw >> 1) + (x >> 7);
        block = ((x >> 4) & 1u) | ((x >> 3) & 4u) | ((x >> 2) & 16u) | ((y >> 3) & 2u) | ((y >> 2) & 8u);
        column = (y >> 2) & 3u;
        swapped = (((y >> 1) ^ column) & 1u) << 2;
        x ^= swapped;
        word = (x & 1u) | ((y & 1u) << 1) | ((x & 6u) << 1);
        return ((((bp + page * 32u + block) & 0x3FFFu) * 64u + column * 16u + word) << 3) + ((y & 2u) | ((x & 8u) >> 1));
    }
    if (psm == PSMT4) {
        page = (y >> 7) * (bw >> 1) + (x >> 7);
        block = ((x >> 4) & 2u) | ((x >> 3) & 8u) | ((y >> 4) & 1u) | ((y >> 3) & 4u) | ((y >> 2) & 16u);
        column = (y >> 2) & 3u;
        swapped = (((y >> 1) ^ column) & 1u) << 2;
        x ^= swapped;
        word = (x & 1u) | ((y & 1u) << 1) | ((x & 6u) << 1);
        return ((((bp + page * 32u + block) & 0x3FFFu) * 64u + column * 16u + word) << 3) + (((y >> 1) & 1u) | ((x >> 2) & 6u));
    }
    if ((psm & 7u) == 2u) {      /* 16 bits */
        page = (y >> 6) * bw + (x >> 6);
        if ((psm & 8u) != 0u) {
            block = ((x >> 3) & 2u) | ((x >> 1) & 16u) | ((y >> 3) & 1u) | ((y >> 1) & 8u) | ((y >> 3) & 4u);
        } else {
            block = ((x >> 3) & 2u) | ((x >> 2) & 8u) | ((y >> 3) & 1u) | ((y >> 2) & 4u) | ((y >> 1) & 16u);
        }
        if (psm >= PSMZ32) {
            block ^= 24u;
        }
        word = ((y & 6u) << 3) | (x & 1u) | ((y & 1u) << 1) | ((x & 6u) << 1);
        return ((((bp + page * 32u + block) & 0x3FFFu) * 64u + word) << 3) + ((x & 8u) >> 1);
    }
    page = (y >> 5) * bw + (x >> 6);
    block = ((x >> 3) & 1u) | ((x >> 2) & 4u) | ((x >> 1) & 16u) | ((y >> 2) & 2u) | ((y >> 1) & 8u);
    if (psm >= PSMZ32) {
        block ^= 24u;
    }
    word = ((y & 6u) << 3) | (x & 1u) | ((y & 1u) << 1) | ((x & 6u) << 1);
    return ((((bp + page * 32u + block) & 0x3FFFu) * 64u + word) << 3) +
           (psm == PSMT8H || psm == PSMT4HL ? 6u : psm == PSMT4HH ? 7u : 0u);
}

/* ---- arithmetic ---- */

/* base + step * n, modulo 2^64; 0 <= n < 65536 */
FN GsWide gsWideStep(GsWide base, uint lo, uint hi, uint n)
{
    GsWide r;
    uint low = (lo & 0xFFFFu) * n, middle = (lo >> 16) * n, sum = low + (middle << 16);
    uint high = (middle >> 16) + hi * n + (sum < low ? 1u : 0u);

    r.lo = base.lo + sum;
    r.hi = base.hi + high + (r.lo < base.lo ? 1u : 0u);
    return r;
}

FN int gsClampInt(int x, int low, int high)
{
    return x < low ? low : x > high ? high : x;
}

/* A float to an integer, without the cases that C or a GPU leaves undefined */
FN int gsToInt(float x)
{
    return x > 1.0e9f ? 1000000000 : x < -1.0e9f ? -1000000000 : x == x ? int(x) : 0;
}

FN uint gsPack(int r, int g, int b, int a)
{
    return uint(r) | uint(g) << 8 | uint(b) << 16 | uint(a) << 24;
}

/* 16 bits as the GS expands them in the frame buffer */
FN uint gsExpand16(uint c)
{
    return ((c & 0x1Fu) << 3) | ((c & 0x3E0u) << 6) | ((c & 0x7C00u) << 9) | ((c & 0x8000u) << 16);
}

FN uint gsReduce16(uint c)
{
    return ((c >> 3) & 0x1Fu) | ((c >> 6) & 0x3E0u) | ((c >> 9) & 0x7C00u) | ((c >> 16) & 0x8000u);
}

/* ---- textures ---- */

FN int gsWrap(int x, uint mode, int size, int low, int high, uint level)
{
    if (mode == 0u) {
        return x & (size - 1);
    }
    if (mode == 1u) {
        return gsClampInt(x, 0, size - 1);
    }
    if (mode == 2u) {
        return gsClampInt(x, low >> level, high >> level);
    }
    {
        int m = low >> level, o = high >> level;
        if (((m + 1) & m) != 0) {
            int span = m + 1;
            int r = x - (x / span) * span;
            if (r < 0) {
                r += span;
            }
            return r + o;
        }
        return (x & m) | o;
    }
}

FN uint gsTexel(int u, int v, uint level)
{
    uint bp, bw, address, c, a;
    int w = 1 << (S.tw > level ? S.tw - level : 0u), h = 1 << (S.th > level ? S.th - level : 0u);

    if (level == 0u) {
        bp = S.tbp0, bw = S.tbw0;
    } else if (level == 1u) {
        bp = S.tbp1, bw = S.tbw1;
    } else if (level == 2u) {
        bp = S.tbp2, bw = S.tbw2;
    } else if (level == 3u) {
        bp = S.tbp3, bw = S.tbw3;
    } else if (level == 4u) {
        bp = S.tbp4, bw = S.tbw4;
    } else if (level == 5u) {
        bp = S.tbp5, bw = S.tbw5;
    } else {
        bp = S.tbp6, bw = S.tbw6;
    }
    u = gsWrap(u, S.wms, w, int(S.minu), int(S.maxu), level);
    v = gsWrap(v, S.wmt, h, int(S.minv), int(S.maxv), level);
#ifdef IMAGE
    uint image = 0u, texel = 0u;
    if (S.image != 0u && level == 0u && uint(u) < uint(w) && uint(v) < uint(h)) {
        image = S.image;
        texel = uint(v) * uint(w) + uint(u);
    } else if (S.atlas != 0u) {
        uint table = S.atlas - 1u;
        uint grid = table + IMAGE(table + level);
        uint width = S.tpsm == PSMT8 || S.tpsm == PSMT4 ? 128u : 64u;
        uint height = S.tpsm == PSMT4 ? 128u : S.tpsm == PSMT8 || (S.tpsm & 7u) == 2u ? 64u : 32u;

        image = IMAGE(grid + 1u + uint(v) / height * IMAGE(grid) + uint(u) / width);
        texel = uint(v) % height * width + uint(u) % width;
    }
    if (image != 0u) {
        uint colorBits = (S.tpsm & 7u) == 2u ? 16u : 32u;
        uint bits = (S.flags & GS_INDEXED) == 0u ? colorBits : S.tpsm == PSMT8 || S.tpsm == PSMT8H ? 8u : 4u;
        uint bit = texel * bits;

        c = IMAGE(image - 1u + (bit >> 5)) >> (bit & 31u);
    } else
#endif
    {
        address = gsAddress(S.tpsm, bp, bw, uint(u), uint(v));
        c = TEXEL(address >> 3) >> ((address & 7u) * 4u);
    }
    if ((S.flags & GS_INDEXED) != 0u) {
        return PALETTE(S.tpsm == PSMT8 || S.tpsm == PSMT8H ? c & 0xFFu : c & 0xFu);
    }
    if ((S.tpsm & 7u) == 2u) {
        c &= 0xFFFFu;
        a = (c & 0x8000u) != 0u ? S.ta1 : (S.flags & GS_AEM) != 0u && c == 0u ? 0u : S.ta0;
        return (gsExpand16(c) & 0xFFFFFFu) | a << 24;
    }
    if ((S.tpsm & 1u) != 0u) {
        c &= 0xFFFFFFu;
        return c | ((S.flags & GS_AEM) != 0u && c == 0u ? 0u : S.ta0) << 24;
    }
    return c;
}

#ifdef TEXEL_COPY
FN uint gsTexelCopy(int u, int v, uint copyOff)
{
    uint address, c, a;
    int w = 1 << S.tw, h = 1 << S.th;

    u = gsWrap(u, S.wms, w, int(S.minu), int(S.maxu), 0u);
    v = gsWrap(v, S.wmt, h, int(S.minv), int(S.maxv), 0u);
    address = gsAddress(S.tpsm, S.tbp0, S.tbw0, uint(u), uint(v));
    c = TEXEL_COPY(copyOff, address >> 3) >> ((address & 7u) * 4u);
    if ((S.tpsm & 7u) == 2u) {
        c &= 0xFFFFu;
        a = (c & 0x8000u) != 0u ? S.ta1 : (S.flags & GS_AEM) != 0u && c == 0u ? 0u : S.ta0;
        return (gsExpand16(c) & 0xFFFFFFu) | a << 24;
    }
    if ((S.tpsm & 1u) != 0u) {
        c &= 0xFFFFFFu;
        return c | ((S.flags & GS_AEM) != 0u && c == 0u ? 0u : S.ta0) << 24;
    }
    return c;
}
#endif

/* Two colours, weight 0 to 16 for the second */
FN uint gsMix(uint a, uint b, uint w)
{
    uint even = ((a & 0xFF00FFu) * (16u - w) + (b & 0xFF00FFu) * w) >> 4;
    uint odd = (((a >> 8) & 0xFF00FFu) * (16u - w) + ((b >> 8) & 0xFF00FFu) * w) >> 4;

    return (even & 0xFF00FFu) | (odd & 0xFF00FFu) << 8;
}

/* u and v in 1/16 texel of level 0 */
FN uint gsSample(int u, int v, uint level, bool linear)
{
    int i;
    uint fu = 0u, fv = 0u, even = 0u, odd = 0u;

#ifdef TEXEL_COPY
    /* High-res render-target sampling: when reading a non-indexed GS render target (frozen
     * transition frame, cross-fade, reflection, shatter) at scale > 1 with P.exact == 0,
     * sample from the full scale x scale sub-pixel copies instead of dropping to 1x copy 0. */
    if (P.scale > 1 && P.exact == 0u && level == 0u && S.image == 0u && S.atlas == 0u && (S.flags & GS_INDEXED) == 0u) {
        int hu = u * P.scale, hv = v * P.scale;

        if (linear) {
            hu -= 8;
            hv -= 8;
            fu = uint(hu & 15);
            fv = uint(hv & 15);
        }
        for (i = 0; i < 4; i++) {
            uint weight = ((i & 1) != 0 ? fu : 16u - fu) * ((i & 2) != 0 ? fv : 16u - fv);
            if (weight != 0u) {
                int ix = (hu >> 4) + (i & 1), iy = (hv >> 4) + (i >> 1);
                int pu = ix >= 0 ? ix / P.scale : (ix - P.scale + 1) / P.scale;
                int pv = iy >= 0 ? iy / P.scale : (iy - P.scale + 1) / P.scale;
                int subX = ix - pu * P.scale, subY = iy - pv * P.scale;
                uint c = gsTexelCopy(pu, pv, uint(subY * P.scale + subX) * 0x100000u);
                even += (c & 0xFF00FFu) * weight;
                odd += ((c >> 8) & 0xFF00FFu) * weight;
            }
        }
        return ((even >> 8) & 0xFF00FFu) | (odd & 0xFF00FF00u);
    }
#endif

    u >>= level;
    v >>= level;
    if (linear) {
        u -= 8;
        v -= 8;
        fu = uint(u & 15);
        fv = uint(v & 15);
    }
    /* the sums of two components at a time: 8 bits + 8 bits of weight fit into 16 */
    for (i = 0; i < 4; i++) {
        uint weight = ((i & 1) != 0 ? fu : 16u - fu) * ((i & 2) != 0 ? fv : 16u - fv), c;

        if (weight != 0u) {
            c = gsTexel((u >> 4) + (i & 1), (v >> 4) + (i >> 1), level);
            even += (c & 0xFF00FFu) * weight;
            odd += ((c >> 8) & 0xFF00FFu) * weight;
        }
    }
    return ((even >> 8) & 0xFF00FFu) | (odd & 0xFF00FF00u);
}

/* log2(x) in 1/16, for x > 0 */
FN int gsLog2(float x)
{
    uint bits = floatBitsToUint(x);

    return (int((bits >> 23) & 0xFFu) - 127) * 16 + int((bits >> 19) & 15u);
}

#ifdef IMAGE
FN int gsHdWrap(int x, uint mode, int hdSize, int ps2Size, int low, int high)
{
    if (mode == 0u) {
        int m = x % hdSize;
        return m < 0 ? m + hdSize : m;
    }
    if (mode == 1u) {
        return gsClampInt(x, 0, hdSize - 1);
    }
    if (mode == 2u) {
        int hdLow = (low * hdSize) / ps2Size;
        int hdHigh = ((high + 1) * hdSize) / ps2Size - 1;
        return gsClampInt(x, gsClampInt(hdLow, 0, hdSize - 1), gsClampInt(hdHigh, 0, hdSize - 1));
    }
    int ps2X = (x * ps2Size) / hdSize;
    int wrappedPs2 = (ps2X & low) | high;
    int sub = x - (ps2X * hdSize) / ps2Size;
    return gsClampInt((wrappedPs2 * hdSize) / ps2Size + sub, 0, hdSize - 1);
}

FN uint gsHdTexel(int ix, int iy)
{
    uint c = IMAGE(S.hdImage - 1u + uint(iy) * S.hdWidth + uint(ix));
    /* Standard PNG alpha is 0..255; PS2 GS alpha is 0..128 (0x80 = opaque). */
    uint a = ((c >> 24) + 1u) >> 1;
    return (c & 0xFFFFFFu) | (a << 24);
}

FN uint gsHdSample(float un, float vn, bool linear)
{
    int hdW = int(S.hdWidth), hdH = int(S.hdHeight);
    int ps2W = 1 << S.tw, ps2H = 1 << S.th;

    if (!linear) {
        int ix = gsHdWrap(gsToInt(floor(un * float(hdW))), S.wms, hdW, ps2W, int(S.minu), int(S.maxu));
        int iy = gsHdWrap(gsToInt(floor(vn * float(hdH))), S.wmt, hdH, ps2H, int(S.minv), int(S.maxv));
        return gsHdTexel(ix, iy);
    }
    float fx = un * float(hdW) - 0.5f;
    float fy = vn * float(hdH) - 0.5f;
    float flx = floor(fx), fly = floor(fy);
    int x0 = gsToInt(flx), y0 = gsToInt(fly);
    uint fu = uint(gsClampInt(gsToInt((fx - flx) * 16.0f + 0.5f), 0, 16));
    uint fv = uint(gsClampInt(gsToInt((fy - fly) * 16.0f + 0.5f), 0, 16));
    int wx0 = gsHdWrap(x0, S.wms, hdW, ps2W, int(S.minu), int(S.maxu));
    int wx1 = gsHdWrap(x0 + 1, S.wms, hdW, ps2W, int(S.minu), int(S.maxu));
    int wy0 = gsHdWrap(y0, S.wmt, hdH, ps2H, int(S.minv), int(S.maxv));
    int wy1 = gsHdWrap(y0 + 1, S.wmt, hdH, ps2H, int(S.minv), int(S.maxv));
    uint even = 0u, odd = 0u;
    int i;

    for (i = 0; i < 4; i++) {
        uint weight = ((i & 1) != 0 ? fu : 16u - fu) * ((i & 2) != 0 ? fv : 16u - fv);
        if (weight != 0u) {
            uint c = gsHdTexel((i & 1) != 0 ? wx1 : wx0, (i & 2) != 0 ? wy1 : wy0);
            even += (c & 0xFF00FFu) * weight;
            odd += ((c >> 8) & 0xFF00FFu) * weight;
        }
    }
    return ((even >> 8) & 0xFF00FFu) | (odd & 0xFF00FF00u);
}
#endif

/* quarter: how many quarters of a pixel further right */
FN uint gsTexture(int dx, int dy, int quarter)
{
    int u, v, lod;
    uint level, between, texel;
    bool linear;
    float q = 1.0f;

#ifdef IMAGE
    if (S.hdImage != 0u) {
        float invW = 1.0f / float(1u << S.tw);
        float invH = 1.0f / float(1u << S.th);
        float un, vn;
        bool hdLinear = (S.flags & GS_MAG_LINEAR) != 0u || (S.mmin & 1u) != 0u || S.mmin >= 4u;

        if ((S.flags & GS_FIXED_UV) != 0u) {
            un = float(P.u + P.ux * dx + P.uy * dy + (P.ux >> 2) * quarter) * (invW / 1048576.0f);
            vn = float(P.v + P.vx * dx + P.vy * dy + (P.vx >> 2) * quarter) * (invH / 1048576.0f);
        } else {
            float fx = float(dx) + 0.25f * float(quarter), fy = float(dy);
            q = P.q + P.qx * fx + P.qy * fy;
            float invQ = q != 0.0f ? 1.0f / q : 0.0f;
            un = (P.s + P.sx * fx + P.sy * fy) * invQ * (invW / 16.0f);
            vn = (P.t + P.tx * fx + P.ty * fy) * invQ * (invH / 16.0f);
        }
        texel = gsHdSample(un, vn, hdLinear);
#ifdef GS_ANISO
        if (GS_ANISO > 1u && (S.flags & GS_FIXED_UV) == 0u && hdLinear && q != 0.0f) {
            float fx = float(dx) + 0.25f * float(quarter), fy = float(dy);
            float sVal = P.s + P.sx * fx + P.sy * fy;
            float tVal = P.t + P.tx * fx + P.ty * fy;
            float invQ2 = 1.0f / (q * q);
            float dudx = (P.sx * q - sVal * P.qx) * invQ2 * (invW / 16.0f);
            float dvdx = (P.tx * q - tVal * P.qx) * invQ2 * (invH / 16.0f);
            float dudy = (P.sy * q - sVal * P.qy) * invQ2 * (invW / 16.0f);
            float dvdy = (P.ty * q - tVal * P.qy) * invQ2 * (invH / 16.0f);
            float hdWf = float(S.hdWidth), hdHf = float(S.hdHeight);
            float lx = sqrt(dudx * dudx * hdWf * hdWf + dvdx * dvdx * hdHf * hdHf);
            float ly = sqrt(dudy * dudy * hdWf * hdWf + dvdy * dvdy * hdHf * hdHf);
            float major = max(lx, ly), minor = min(lx, ly);

            if (major > minor * 1.4f && major > 1.0f) {
                uint taps = min(GS_ANISO, uint(clamp(ceil(major / max(minor, 0.25f)), 2.0f, 8.0f)));
                float ax = lx >= ly ? dudx : dudy;
                float ay = lx >= ly ? dvdx : dvdy;
                uint sumR = 0u, sumG = 0u, sumB = 0u, sumA = 0u;
                for (uint k = 0u; k < taps; k++) {
                    float off = (float(k) + 0.5f) / float(taps) - 0.5f;
                    uint sc = gsHdSample(un + ax * off, vn + ay * off, true);
                    sumR += sc & 0xFFu;
                    sumG += (sc >> 8) & 0xFFu;
                    sumB += (sc >> 16) & 0xFFu;
                    sumA += sc >> 24;
                }
                texel = (sumR / taps) | ((sumG / taps) << 8) | ((sumB / taps) << 16) | ((sumA / taps) << 24);
            }
        }
#endif
        return texel;
    }
#endif

    if ((S.flags & GS_FIXED_UV) != 0u) {
        u = (P.u + P.ux * dx + P.uy * dy + (P.ux >> 2) * quarter) >> 16;
        v = (P.v + P.vx * dx + P.vy * dy + (P.vx >> 2) * quarter) >> 16;
    } else {
        float fx = float(dx) + 0.25f * float(quarter), fy = float(dy);

        q = P.q + P.qx * fx + P.qy * fy;
        /* 1/32: a quotient that should be a whole number must not fall below it */
        u = gsToInt(floor((P.s + P.sx * fx + P.sy * fy) / q + 0.03125f));
        v = gsToInt(floor((P.t + P.tx * fx + P.ty * fy) / q + 0.03125f));
    }
    level = 0u;
    between = 0u;
    linear = (S.flags & GS_MAG_LINEAR) != 0u;
    if (S.mxl != 0u || linear != ((S.mmin & 1u) != 0u) || S.mmin >= 2u) {
        if ((S.flags & GS_LCM) != 0u || (S.flags & GS_FIXED_UV) != 0u || q == 0.0f) {
            lod = S.lodK;
        } else {
            lod = -(gsLog2(abs(q)) << S.lodL) + S.lodK;
        }
        if (lod > 0 && S.mmin < 2u) {
            linear = S.mmin == 1u;
        } else if (lod > 0) {
            linear = S.mmin >= 4u;
            if ((S.flags & (GS_LCM | GS_FIXED_UV)) == 0u) {
                lod = lod > P.bias ? lod - P.bias : 0;
            }
            if ((S.mmin & 1u) == 0u) {      /* the nearest level */
                level = uint(lod + 8) >> 4;
            } else {                        /* between two */
                level = uint(lod) >> 4;
                between = level < S.mxl ? uint(lod & 15) : 0u;
            }
            level = min(level, S.mxl);
        }
    }
    texel = gsSample(u, v, level, linear);
    if (between != 0u) {
        texel = gsMix(texel, gsSample(u, v, level + 1u, linear), between);
    }
#ifdef GS_ANISO
    /* Optional anisotropic texture filtering on oblique perspective-mapped surfaces (GPU only, OFF by default). */
    if (GS_ANISO > 1u && (S.flags & GS_FIXED_UV) == 0u && linear && q != 0.0f) {
        float fx = float(dx) + 0.25f * float(quarter), fy = float(dy);
        float sVal = P.s + P.sx * fx + P.sy * fy;
        float tVal = P.t + P.tx * fx + P.ty * fy;
        float invQ2 = 1.0f / (q * q);
        float dudx = (P.sx * q - sVal * P.qx) * invQ2;
        float dvdx = (P.tx * q - tVal * P.qx) * invQ2;
        float dudy = (P.sy * q - sVal * P.qy) * invQ2;
        float dvdy = (P.ty * q - tVal * P.qy) * invQ2;
        float lx = sqrt(dudx * dudx + dvdx * dvdx);
        float ly = sqrt(dudy * dudy + dvdy * dvdy);
        float major = max(lx, ly), minor = min(lx, ly);

        if (major > minor * 1.4f && major > 8.0f) {
            uint taps = min(GS_ANISO, uint(clamp(ceil(major / max(minor, 1.0f)), 2.0f, 8.0f)));
            float ax = lx >= ly ? dudx : dudy;
            float ay = lx >= ly ? dvdx : dvdy;
            uint aLevel = 0u;
            if (S.mxl != 0u && S.mmin >= 2u && minor > 16.0f) {
                aLevel = min(uint(max(gsLog2(minor * 0.0625f), 0)) >> 4, S.mxl);
            }
            uint sumR = 0u, sumG = 0u, sumB = 0u, sumA = 0u;
            for (uint k = 0u; k < taps; k++) {
                float off = (float(k) + 0.5f) / float(taps) - 0.5f;
                int su = u + gsToInt(ax * off);
                int sv = v + gsToInt(ay * off);
                uint sc = gsSample(su, sv, aLevel, true);
                sumR += sc & 0xFFu;
                sumG += (sc >> 8) & 0xFFu;
                sumB += (sc >> 16) & 0xFFu;
                sumA += sc >> 24;
            }
            texel = (sumR / taps) | ((sumG / taps) << 8) | ((sumB / taps) << 16) | ((sumA / taps) << 24);
        }
    }
#endif
    return texel;
}

/* ---- one pixel ---- */

FN int gsDither(uint x, uint y)
{
    uint n = (((y & 1u) * 4u + (x & 3u)) * 4u), d = (((y & 2u) != 0u ? S.dimx1 : S.dimx0) >> n) & 7u;

    return int(d) - int((d & 4u) << 1);
}

FN int gsBlend(int cs, int cd, int as, int ad, uint alpha, int fix)
{
    uint a = alpha & 3u, b = (alpha >> 2) & 3u, c = (alpha >> 4) & 3u, d = (alpha >> 6) & 3u;
    int va = a == 0u ? cs : a == 1u ? cd : 0;
    int vb = b == 0u ? cs : b == 1u ? cd : 0;
    int vc = c == 0u ? as : c == 1u ? ad : fix;
    int vd = d == 0u ? cs : d == 1u ? cd : 0;

    return (((va - vb) * vc) >> 7) + vd;
}

FN bool gsCompare(uint mode, uint a, uint ref)
{
    return mode == 1u || (mode == 2u && a < ref) || (mode == 3u && a <= ref) || (mode == 4u && a == ref) ||
           (mode == 5u && a >= ref) || (mode == 6u && a > ref) || (mode == 7u && a != ref);
}

/* Signed edge values change by ex and ey per pixel. AA1 fades over one pixel (or more, for lines in a finer grid) on the shorter axis. */
FN int gsCoverage(int e, int ex, int ey, int pixels)
{
    int width = -min(min(ex, -ex), min(ey, -ey)) * pixels;

    return e >= 0 ? 128 : e <= -width ? 0 : 128 + e * 128 / width;
}

/* Draws primitive P at pixel (x, y), or at that sample of a finer grid, which must be inside its bounds */
FN GsPixel gsDraw(GsPixel old, int x, int y)
{
    GsPixel result = old;
    GsWide wide;
    int dx = x - P.x0, dy = y - P.y0;
    int r, g, b, a, dr, dg, db, da;
    uint z, texel, dest, color, mask = S.fbmsk;
    bool writeColor = true, writeZ = (S.flags & GS_Z_WRITE) != 0u, frame16 = (S.fpsm & 2u) != 0u;

    int e0 = P.e0 + P.e0x * dx + P.e0y * dy, e1 = P.e1 + P.e1x * dx + P.e1y * dy, e2 = P.e2 + P.e2x * dx + P.e2y * dy;
    int coverage = 128;
    bool edgePixel = (S.flags & GS_AA_LINE) != 0u;

    if (e0 < 0 || e1 < 0 || e2 < 0) {
        if ((S.flags & (GS_AA_LINE | GS_AA_TRIANGLE)) == 0u) {
            return result;
        }
        int pixels = (S.flags & GS_AA_LINE) != 0u ? P.scale : 1;

        coverage = min(gsCoverage(e0, P.e0x, P.e0y, pixels), gsCoverage(e1, P.e1x, P.e1y, pixels));
        coverage = min(coverage, gsCoverage(e2, P.e2x, P.e2y, pixels));
        if (coverage == 0) {
            return result;
        }
        edgePixel = true;
    }
    writeZ = writeZ && !edgePixel;
    wide.lo = P.zlo;
    wide.hi = P.zhi;
    wide = gsWideStep(wide, P.zxlo, P.zxhi, uint(dx));
    wide = gsWideStep(wide, P.zylo, P.zyhi, uint(dy));
    z = (wide.hi << 16) | (wide.lo >> 16);
    /* the depth test comes last on the GS, but nothing before it leaves a trace if it fails */
    if ((S.test & 0x10000u) != 0u) {
        uint mode = (S.test >> 17) & 3u, zd = S.zpsm == PSMZ24 ? old.z & 0xFFFFFFu : old.z;

        if (mode == 0u || (mode == 2u && z < zd) || (mode == 3u && z <= zd)) {
            return result;
        }
    }
    r = (P.r + P.rx * dx + P.ry * dy) >> 16 & 0xFF;
    g = (P.g + P.gx * dx + P.gy * dy) >> 16 & 0xFF;
    b = (P.b + P.bx * dx + P.by * dy) >> 16 & 0xFF;
    a = (P.a + P.ax * dx + P.ay * dy) >> 16 & 0xFF;

    if ((S.flags & GS_TEXTURE) != 0u) {
        int tr, tg, tb, ta;
        bool tcc = (S.flags & GS_TCC) != 0u;

        int tx = gsClampInt(x, P.tx0, P.tx1) - P.x0, ty = gsClampInt(y, P.ty0, P.ty1) - P.y0;

        if (P.exact != 0u) {
            tx = dx - x % P.scale;
            ty = dy - y % P.scale;
        }
        if ((S.flags & GS_NARROW) != 0u && P.scale == 1) {
            texel = gsMix(gsTexture(tx, ty, 0), gsTexture(tx, ty, 2), 8u);
        } else {
            texel = gsTexture(tx, ty, 0);
        }
        tr = int(texel & 0xFFu);
        tg = int((texel >> 8) & 0xFFu);
        tb = int((texel >> 16) & 0xFFu);
        ta = int(texel >> 24);
        if (S.tfx == 1u) {              /* decal */
            r = tr;
            g = tg;
            b = tb;
            a = tcc ? ta : a;
        } else {
            int add = S.tfx == 0u ? 0 : a;

            r = min((tr * r >> 7) + add, 255);
            g = min((tg * g >> 7) + add, 255);
            b = min((tb * b >> 7) + add, 255);
            if (tcc) {
                a = S.tfx == 0u ? min(ta * a >> 7, 255) : S.tfx == 2u ? min(ta + a, 255) : ta;
            }
        }
    }
    if ((S.flags & GS_FOG) != 0u) {
        int f = (P.fog + P.fogx * dx + P.fogy * dy) >> 16 & 0xFF;

        r = (r * f + int(S.fogcol & 0xFFu) * (256 - f)) >> 8;
        g = (g * f + int((S.fogcol >> 8) & 0xFFu) * (256 - f)) >> 8;
        b = (b * f + int((S.fogcol >> 16) & 0xFFu) * (256 - f)) >> 8;
    }
    if (edgePixel && ((S.flags & GS_BLEND) == 0u || a == 128)) {
        a = coverage;
    }
    if ((S.test & 1u) != 0u && !gsCompare((S.test >> 1) & 7u, uint(a), (S.test >> 4) & 0xFFu)) {
        uint fail = (S.test >> 12) & 3u;

        if (fail == 0u) {
            return result;
        }
        writeColor = fail != 2u;
        writeZ = writeZ && fail == 2u;
        if (fail == 3u) {      /* RGB only; the mask is in the format of the buffer */
            mask |= frame16 ? 0x8000u : 0xFF000000u;
        }
    }
    dest = frame16 ? gsExpand16(old.color) : S.fpsm == PSMCT24 ? (old.color & 0xFFFFFFu) | 0x80000000u : old.color;
    if ((S.test & 0x4000u) != 0u && S.fpsm != PSMCT24 && (dest >> 31) != ((S.test >> 15) & 1u)) {
        return result;
    }
    if (writeZ) {
        result.z = S.zpsm == PSMZ24 ? (old.z & 0xFF000000u) | (z & 0xFFFFFFu) : S.zpsm == PSMZ32 ? z : z & 0xFFFFu;
    }
    if (!writeColor) {
        return result;
    }
    if (edgePixel || ((S.flags & GS_BLEND) != 0u && ((S.flags & GS_PABE) == 0u || a >= 128))) {
        dr = int(dest & 0xFFu);
        dg = int((dest >> 8) & 0xFFu);
        db = int((dest >> 16) & 0xFFu);
        da = int(dest >> 24);
        r = gsBlend(r, dr, a, da, S.alpha, int(S.fix));
        g = gsBlend(g, dg, a, da, S.alpha, int(S.fix));
        b = gsBlend(b, db, a, da, S.alpha, int(S.fix));
    }
    if ((S.flags & GS_DITHER) != 0u && frame16) {
        int d = gsDither(uint(x / P.scale), uint(y / P.scale));

        r += d;
        g += d;
        b += d;
    }
    if ((S.flags & GS_CLAMP_COLOR) != 0u) {
        r = gsClampInt(r, 0, 255);
        g = gsClampInt(g, 0, 255);
        b = gsClampInt(b, 0, 255);
    } else {
        r &= 255;
        g &= 255;
        b &= 255;
    }
    if ((S.flags & GS_FBA) != 0u) {
        a |= 128;
    }
    color = gsPack(r, g, b, a);
    if (frame16) {
        color = gsReduce16(color);
    }
    result.color = (color & ~mask) | (old.color & mask);
    return result;
}

#ifndef GLSL
#undef int
#undef uint
#undef float
#undef floor
#undef abs
#undef min
#endif
