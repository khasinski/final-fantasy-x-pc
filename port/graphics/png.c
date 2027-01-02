/* Writes a picture as a PNG file, without compression. */
#include "gs.h"
#include <stdio.h>
#include <stdlib.h>

static u32 crc(u32 c, const u8 *p, size_t n)
{
    int k;

    for (; n; n--) {
        c ^= *p++;
        for (k = 0; k < 8; k++) {
            c = c >> 1 ^ (0xEDB88320u & (0u - (c & 1)));
        }
    }
    return c;
}

static void big(u8 *p, u32 v)
{
    p[0] = (u8)(v >> 24), p[1] = (u8)(v >> 16), p[2] = (u8)(v >> 8), p[3] = (u8)v;
}

/* data has 8 bytes of room in front of it and 4 behind it */
static int chunk(FILE *f, const char *type, u8 *data, size_t size)
{
    int i;

    big(data - 8, (u32)size);
    for (i = 0; i < 4; i++) {
        data[i - 4] = (u8)type[i];
    }
    big(data + size, ~crc(~0u, data - 4, size + 4));
    return fwrite(data - 8, 1, size + 12, f) == size + 12;
}

int pngWritePixels(const char *path, const u32 *pixels, int width, int height, int stride)
{
    static const u8 signature[8] = { 0x89, 'P', 'N', 'G', '\r', '\n', 0x1A, '\n' };
    size_t row = (size_t)width * 3 + 1, bytes = 2 + (row + 5) * height + 4, at = 0;
    u8 *raw, *data, head[8 + 13 + 4], end[12];
    u32 a = 1, b = 0;
    int x, y, ok;
    FILE *f;

    if (width <= 0 || height <= 0 || row > 0xFFFF || !(raw = malloc(bytes + 12))) {
        return -1;
    }
    data = raw + 8;
    data[at++] = 0x78;
    data[at++] = 0x01;
    for (y = 0; y < height; y++) {      /* one stored block per row */
        const u32 *from = pixels + (size_t)y * stride;
        size_t start;

        data[at++] = y == height - 1;
        data[at++] = (u8)row, data[at++] = (u8)(row >> 8), data[at++] = (u8)~row, data[at++] = (u8)(~row >> 8);
        start = at;
        data[at++] = 0;
        for (x = 0; x < width; x++) {
            data[at++] = (u8)from[x], data[at++] = (u8)(from[x] >> 8), data[at++] = (u8)(from[x] >> 16);
        }
        for (; start < at; start++) {
            a = (a + data[start]) % 65521;
            b = (b + a) % 65521;
        }
    }
    big(data + at, b << 16 | a);
    at += 4;
    big(head + 8, (u32)width);
    big(head + 12, (u32)height);
    head[16] = 8, head[17] = 2, head[18] = head[19] = head[20] = 0;
    f = fopen(path, "wb");
    ok = f && fwrite(signature, 1, 8, f) == 8 && chunk(f, "IHDR", head + 8, 13) && chunk(f, "IDAT", data, at) && chunk(f, "IEND", end + 8, 0);
    if (f && fclose(f) != 0) {
        ok = 0;
    }
    free(raw);
    return ok ? 0 : -1;
}

int pngWrite(const char *path, const FfxPicture *picture)
{
    return pngWritePixels(path, picture->pixels, picture->width, picture->height, picture->stride);
}

int pngWriteRgba(const char *path, const u32 *pixels, int width, int height, int stride)
{
    static const u8 signature[8] = { 0x89, 'P', 'N', 'G', '\r', '\n', 0x1A, '\n' };
    size_t row = (size_t)width * 4 + 1, bytes = 2 + (row + 5) * height + 4, at = 0;
    u8 *raw, *data, head[8 + 13 + 4], end[12];
    u32 a = 1, b = 0;
    int x, y, ok;
    FILE *f;

    if (width <= 0 || height <= 0 || row > 0xFFFF || !(raw = malloc(bytes + 12))) {
        return -1;
    }
    data = raw + 8;
    data[at++] = 0x78;
    data[at++] = 0x01;
    for (y = 0; y < height; y++) {
        const u32 *from = pixels + (size_t)y * stride;
        size_t start;

        data[at++] = y == height - 1;
        data[at++] = (u8)row, data[at++] = (u8)(row >> 8), data[at++] = (u8)~row, data[at++] = (u8)(~row >> 8);
        start = at;
        data[at++] = 0;
        for (x = 0; x < width; x++) {
            u32 px = from[x];
            data[at++] = (u8)px;
            data[at++] = (u8)(px >> 8);
            data[at++] = (u8)(px >> 16);
            data[at++] = (u8)(px >> 24);
        }
        for (; start < at; start++) {
            a = (a + data[start]) % 65521;
            b = (b + a) % 65521;
        }
    }
    big(data + at, b << 16 | a);
    at += 4;
    big(head + 8, (u32)width);
    big(head + 12, (u32)height);
    head[16] = 8, head[17] = 6, head[18] = head[19] = head[20] = 0;
    f = fopen(path, "wb");
    ok = f && fwrite(signature, 1, 8, f) == 8 && chunk(f, "IHDR", head + 8, 13) && chunk(f, "IDAT", data, at) && chunk(f, "IEND", end + 8, 0);
    if (f && fclose(f) != 0) {
        ok = 0;
    }
    free(raw);
    return ok ? 0 : -1;
}

/* ---- Self-contained PNG + RFC 1950/1951 DEFLATE decoder (for HD mod textures) ---- */

typedef struct BitReader {
    const u8 *data;
    size_t size, pos;
    u32 bits;
    int count;
} BitReader;

static int brFill(BitReader *r, int need)
{
    while (r->count < need) {
        if (r->pos >= r->size) {
            return -1;
        }
        r->bits |= (u32)r->data[r->pos++] << r->count;
        r->count += 8;
    }
    return 0;
}

static int brRead(BitReader *r, int n)
{
    int v;

    if (n == 0) {
        return 0;
    }
    if (brFill(r, n) < 0) {
        return -1;
    }
    v = (int)(r->bits & ((1u << n) - 1u));
    r->bits >>= n;
    r->count -= n;
    return v;
}

typedef struct Huff {
    u16 counts[16];
    u16 symbols[288];
} Huff;

static int huffBuild(Huff *h, const u8 *lengths, int n)
{
    u16 offs[16];
    int i, left = 1;

    for (i = 0; i < 16; i++) {
        h->counts[i] = 0;
    }
    for (i = 0; i < n; i++) {
        if (lengths[i] >= 16) {
            return -1;
        }
        h->counts[lengths[i]]++;
    }
    if (h->counts[0] == n) {
        return 0;
    }
    for (i = 1; i < 16; i++) {
        left = (left << 1) - h->counts[i];
        if (left < 0) {
            return -1;
        }
    }
    offs[1] = 0;
    for (i = 1; i < 15; i++) {
        offs[i + 1] = (u16)(offs[i] + h->counts[i]);
    }
    for (i = 0; i < n; i++) {
        if (lengths[i]) {
            h->symbols[offs[lengths[i]]++] = (u16)i;
        }
    }
    return 0;
}

static int huffDecode(BitReader *r, const Huff *h)
{
    int code = 0, first = 0, index = 0, len;

    for (len = 1; len < 16; len++) {
        int bit = brRead(r, 1);
        int count = h->counts[len];

        if (bit < 0) {
            return -1;
        }
        code = (code << 1) | bit;
        if (code - count < first) {
            return h->symbols[index + (code - first)];
        }
        index += count;
        first = (first + count) << 1;
    }
    return -1;
}

static int inflateBlocks(const u8 *src, size_t srcLen, u8 *dst, size_t dstLen)
{
    static const u16 lenBase[29] = {
        3, 4, 5, 6, 7, 8, 9, 10, 11, 13, 15, 17, 19, 23, 27, 31,
        35, 43, 51, 59, 67, 83, 99, 115, 131, 163, 195, 227, 258
    };
    static const u8 lenExtra[29] = {
        0, 0, 0, 0, 0, 0, 0, 0, 1, 1, 1, 1, 2, 2, 2, 2,
        3, 3, 3, 3, 4, 4, 4, 4, 5, 5, 5, 5, 0
    };
    static const u16 distBase[30] = {
        1, 2, 3, 4, 5, 7, 9, 13, 17, 25, 33, 49, 65, 97, 129, 193,
        257, 385, 513, 769, 1025, 1537, 2049, 3073, 4097, 6145, 8193, 12289, 16385, 24577
    };
    static const u8 distExtra[30] = {
        0, 0, 0, 0, 1, 1, 2, 2, 3, 3, 4, 4, 5, 5, 6, 6,
        7, 7, 8, 8, 9, 9, 10, 10, 11, 11, 12, 12, 13, 13
    };
    static const u8 clOrder[19] = { 16, 17, 18, 0, 8, 7, 9, 6, 10, 5, 11, 4, 12, 3, 13, 2, 14, 1, 15 };
    BitReader r;
    size_t out = 0;
    int bfinal = 0;

    if (srcLen < 6) {
        return -1;
    }
    /* Verify zlib CMF/FLG header (deflate method 8, valid FCHECK, no preset dict) */
    if ((src[0] & 0x0F) != 8 || (((u32)src[0] << 8) | src[1]) % 31 != 0 || (src[1] & 0x20)) {
        return -1;
    }
    r = (BitReader){ src + 2, srcLen - 2, 0, 0, 0 };

    while (!bfinal) {
        int btype;
        Huff litHuff, distHuff;

        bfinal = brRead(&r, 1);
        btype = brRead(&r, 2);
        if (bfinal < 0 || btype < 0 || btype == 3) {
            return -1;
        }
        if (btype == 0) {
            u16 len, nlen;

            r.bits = 0;
            r.count = 0;
            if (r.pos + 4 > r.size) {
                return -1;
            }
            len = (u16)(r.data[r.pos] | (r.data[r.pos + 1] << 8));
            nlen = (u16)(r.data[r.pos + 2] | (r.data[r.pos + 3] << 8));
            r.pos += 4;
            if ((u16)(len ^ 0xFFFFu) != nlen || r.pos + len > r.size || out + len > dstLen) {
                return -1;
            }
            for (u16 i = 0; i < len; i++) {
                dst[out++] = r.data[r.pos++];
            }
            continue;
        }
        if (btype == 1) {
            u8 litLen[288], distLen[32];
            int i;

            for (i = 0; i < 144; i++) litLen[i] = 8;
            for (; i < 256; i++) litLen[i] = 9;
            for (; i < 280; i++) litLen[i] = 7;
            for (; i < 288; i++) litLen[i] = 8;
            for (i = 0; i < 32; i++) distLen[i] = 5;
            if (huffBuild(&litHuff, litLen, 288) < 0 || huffBuild(&distHuff, distLen, 32) < 0) {
                return -1;
            }
        } else {
            int hlit = brRead(&r, 5) + 257;
            int hdist = brRead(&r, 5) + 1;
            int hclen = brRead(&r, 4) + 4;
            u8 clLen[19] = { 0 }, lengths[320];
            Huff clHuff;
            int i;

            if (hlit > 286 || hdist > 30 || hclen > 19) {
                return -1;
            }
            for (i = 0; i < hclen; i++) {
                int v = brRead(&r, 3);
                if (v < 0) return -1;
                clLen[clOrder[i]] = (u8)v;
            }
            if (huffBuild(&clHuff, clLen, 19) < 0) {
                return -1;
            }
            for (i = 0; i < hlit + hdist;) {
                int sym = huffDecode(&r, &clHuff);
                if (sym < 0) return -1;
                if (sym < 16) {
                    lengths[i++] = (u8)sym;
                } else {
                    int rep = 0, val = 0;
                    if (sym == 16) {
                        if (i == 0) return -1;
                        val = lengths[i - 1];
                        rep = brRead(&r, 2) + 3;
                    } else if (sym == 17) {
                        rep = brRead(&r, 3) + 3;
                    } else {
                        rep = brRead(&r, 7) + 11;
                    }
                    if (rep < 0 || i + rep > hlit + hdist) return -1;
                    while (rep--) {
                        lengths[i++] = (u8)val;
                    }
                }
            }
            if (huffBuild(&litHuff, lengths, hlit) < 0 || huffBuild(&distHuff, lengths + hlit, hdist) < 0) {
                return -1;
            }
        }
        for (;;) {
            int sym = huffDecode(&r, &litHuff);
            if (sym < 0) {
                return -1;
            }
            if (sym < 256) {
                if (out >= dstLen) {
                    return -1;
                }
                dst[out++] = (u8)sym;
            } else if (sym == 256) {
                break;
            } else {
                int li = sym - 257, dsym, extra, length, dist;
                if (li < 0 || li >= 29) {
                    return -1;
                }
                extra = brRead(&r, lenExtra[li]);
                if (extra < 0) return -1;
                length = lenBase[li] + extra;
                dsym = huffDecode(&r, &distHuff);
                if (dsym < 0 || dsym >= 30) return -1;
                extra = brRead(&r, distExtra[dsym]);
                if (extra < 0) return -1;
                dist = distBase[dsym] + extra;
                if ((size_t)dist > out || out + (size_t)length > dstLen) {
                    return -1;
                }
                while (length--) {
                    dst[out] = dst[out - (size_t)dist];
                    out++;
                }
            }
        }
    }
    return out == dstLen ? 0 : -1;
}

static u32 readBe32(const u8 *p)
{
    return ((u32)p[0] << 24) | ((u32)p[1] << 16) | ((u32)p[2] << 8) | (u32)p[3];
}

static u8 paeth(int a, int b, int c)
{
    int p = a + b - c;
    int pa = p >= a ? p - a : a - p;
    int pb = p >= b ? p - b : b - p;
    int pc = p >= c ? p - c : c - p;

    return (u8)(pa <= pb && pa <= pc ? a : pb <= pc ? b : c);
}

u8 *pngReadPixels(const char *path, u32 *outWidth, u32 *outHeight)
{
    static const u8 sig[8] = { 0x89, 'P', 'N', 'G', '\r', '\n', 0x1A, '\n' };
    FILE *f = fopen(path, "rb");
    u8 *fileData = NULL, *idat = NULL, *raw = NULL, *rgba = NULL;
    size_t fileSize = 0, idatSize = 0, pos = 8;
    u32 w = 0, h = 0;
    u8 bitDepth = 0, colorType = 0, interlace = 0;
    u8 palette[256][3];
    u8 trns[256];
    int hasPlte = 0, hasTrns = 0, trnsGray = -1, trnsR = -1, trnsG = -1, trnsB = -1;
    int channels = 0, bpp = 0;
    size_t stride = 0, rawSize = 0;

    if (!f) {
        return NULL;
    }
    if (fseek(f, 0, SEEK_END) != 0) {
        fclose(f);
        return NULL;
    }
    {
        long sz = ftell(f);
        if (sz < 33 || sz > 64 * 1024 * 1024) {
            fclose(f);
            return NULL;
        }
        fileSize = (size_t)sz;
    }
    rewind(f);
    fileData = malloc(fileSize);
    if (!fileData || fread(fileData, 1, fileSize, f) != fileSize) {
        fclose(f);
        free(fileData);
        return NULL;
    }
    fclose(f);

    for (int i = 0; i < 8; i++) {
        if (fileData[i] != sig[i]) {
            goto fail;
        }
    }
    for (int i = 0; i < 256; i++) {
        trns[i] = 255;
    }

    while (pos + 12 <= fileSize) {
        u32 len = readBe32(fileData + pos);
        const u8 *type = fileData + pos + 4;
        const u8 *chunkData = fileData + pos + 8;

        if (pos + 12 + (size_t)len > fileSize) {
            goto fail;
        }
        if (type[0] == 'I' && type[1] == 'H' && type[2] == 'D' && type[3] == 'R') {
            if (len != 13) goto fail;
            w = readBe32(chunkData);
            h = readBe32(chunkData + 4);
            bitDepth = chunkData[8];
            colorType = chunkData[9];
            interlace = chunkData[12];
            if (!w || !h || w > 8192 || h > 8192 || chunkData[10] != 0 || chunkData[11] != 0 || interlace != 0) {
                goto fail;
            }
        } else if (type[0] == 'P' && type[1] == 'L' && type[2] == 'T' && type[3] == 'E') {
            u32 count = len / 3;
            if (count > 256) count = 256;
            for (u32 i = 0; i < count; i++) {
                palette[i][0] = chunkData[i * 3 + 0];
                palette[i][1] = chunkData[i * 3 + 1];
                palette[i][2] = chunkData[i * 3 + 2];
            }
            hasPlte = 1;
        } else if (type[0] == 't' && type[1] == 'R' && type[2] == 'N' && type[3] == 'S') {
            hasTrns = 1;
            if (colorType == 3) {
                u32 count = len < 256 ? len : 256;
                for (u32 i = 0; i < count; i++) trns[i] = chunkData[i];
            } else if (colorType == 0 && len >= 2) {
                trnsGray = (chunkData[0] << 8) | chunkData[1];
            } else if (colorType == 2 && len >= 6) {
                trnsR = (chunkData[0] << 8) | chunkData[1];
                trnsG = (chunkData[2] << 8) | chunkData[3];
                trnsB = (chunkData[4] << 8) | chunkData[5];
            }
        } else if (type[0] == 'I' && type[1] == 'D' && type[2] == 'A' && type[3] == 'T') {
            u8 *next = realloc(idat, idatSize + len);
            if (!next) goto fail;
            idat = next;
            for (u32 i = 0; i < len; i++) {
                idat[idatSize + i] = chunkData[i];
            }
            idatSize += len;
        } else if (type[0] == 'I' && type[1] == 'E' && type[2] == 'N' && type[3] == 'D') {
            break;
        }
        pos += 12 + (size_t)len;
    }

    if (!w || !h || !idat || (bitDepth != 8 && bitDepth != 16)) {
        goto fail;
    }
    switch (colorType) {
    case 0: channels = 1; break;
    case 2: channels = 3; break;
    case 3: if (!hasPlte || bitDepth != 8) goto fail; channels = 1; break;
    case 4: channels = 2; break;
    case 6: channels = 4; break;
    default: goto fail;
    }
    bpp = channels * (bitDepth / 8);
    stride = (size_t)w * (size_t)bpp;
    rawSize = (stride + 1) * (size_t)h;
    raw = malloc(rawSize);
    if (!raw || inflateBlocks(idat, idatSize, raw, rawSize) < 0) {
        goto fail;
    }

    /* Unfilter scanlines in place */
    for (u32 y = 0; y < h; y++) {
        u8 *row = raw + (size_t)y * (stride + 1);
        u8 *prev = y ? row - (stride + 1) + 1 : NULL;
        u8 filter = row[0];
        u8 *cur = row + 1;

        for (size_t x = 0; x < stride; x++) {
            int a = x >= (size_t)bpp ? cur[x - (size_t)bpp] : 0;
            int b = prev ? prev[x] : 0;
            int c = (prev && x >= (size_t)bpp) ? prev[x - (size_t)bpp] : 0;

            switch (filter) {
            case 0: break;
            case 1: cur[x] = (u8)(cur[x] + a); break;
            case 2: cur[x] = (u8)(cur[x] + b); break;
            case 3: cur[x] = (u8)(cur[x] + ((a + b) >> 1)); break;
            case 4: cur[x] = (u8)(cur[x] + paeth(a, b, c)); break;
            default: goto fail;
            }
        }
    }

    rgba = malloc((size_t)w * (size_t)h * 4);
    if (!rgba) {
        goto fail;
    }
    for (u32 y = 0; y < h; y++) {
        const u8 *src = raw + (size_t)y * (stride + 1) + 1;
        u8 *dst = rgba + (size_t)y * (size_t)w * 4;
        int step = bitDepth / 8;

        for (u32 x = 0; x < w; x++) {
            const u8 *p = src + (size_t)x * (size_t)bpp;
            u8 *o = dst + (size_t)x * 4;

            if (colorType == 6) {
                o[0] = p[0];
                o[1] = p[step];
                o[2] = p[step * 2];
                o[3] = p[step * 3];
            } else if (colorType == 2) {
                o[0] = p[0];
                o[1] = p[step];
                o[2] = p[step * 2];
                o[3] = (hasTrns && p[0] == trnsR && p[step] == trnsG && p[step * 2] == trnsB) ? 0 : 255;
            } else if (colorType == 3) {
                u8 idx = p[0];
                o[0] = palette[idx][0];
                o[1] = palette[idx][1];
                o[2] = palette[idx][2];
                o[3] = trns[idx];
            } else if (colorType == 4) {
                o[0] = o[1] = o[2] = p[0];
                o[3] = p[step];
            } else {
                o[0] = o[1] = o[2] = p[0];
                o[3] = (hasTrns && p[0] == trnsGray) ? 0 : 255;
            }
        }
    }

    free(fileData);
    free(idat);
    free(raw);
    if (outWidth) *outWidth = w;
    if (outHeight) *outHeight = h;
    return rgba;

fail:
    free(fileData);
    free(idat);
    free(raw);
    free(rgba);
    return NULL;
}
