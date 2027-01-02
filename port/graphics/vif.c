/* DMA chains and the two vector interfaces. VIF0 fills vector data. VIF1 forwards DIRECT packets to the GIF. */
#include "gs.h"
#include "vu0_math.h"
#include "../platform/platform.h"
#include <string.h>

/* ---- VIF0 and VIF1 ---- */

typedef struct Vif {
    u32 code, need, have;      /* the current command and how many words of data it needs and has */
    u32 direct;                /* words of DIRECT data to come */
    u32 cycle, mask, mode;
    u32 row[4], col[4];
    u32 data[256 * 4 + 16];      /* an incomplete command belongs to its channel */
} Vif;

static Vif s_Channels[2];
static u32 s_Half[4], s_HalfCount;               /* a quadword for the GIF that came in two parts */

enum { UNPACK = 0x60 };

static u32 unpackElements(u32 num, u32 cl, u32 wl)
{
    u32 rest;

    if (wl <= cl) {
        return num;
    }
    rest = num % wl;
    return cl * (num / wl) + (rest > cl ? cl : rest);
}

static u32 unpackWords(Vif *vif, u32 code)
{
    u32 cmd = code >> 24, vn = cmd >> 2 & 3, vl = cmd & 3, num = (code >> 16 & 255) ? code >> 16 & 255 : 256;
    u32 cl = vif->cycle & 255, wl = vif->cycle >> 8 & 255;
    u32 bits = vl == 3 ? 16 : (32 >> vl) * (vn + 1);

    return (unpackElements(num, cl, wl ? wl : 256) * bits + 31) / 32;
}

static void unpack(Vif *vif, u32 code, const u32 *data)
{
    u32 cmd = code >> 24, vn = cmd >> 2 & 3, vl = cmd & 3, num = (code >> 16 & 255) ? code >> 16 & 255 : 256;
    u32 cl = vif->cycle & 255, wl = vif->cycle >> 8 & 255, masked = cmd >> 4 & 1, isSigned = !(code >> 14 & 1);
    u32 address = code & 255, cycle = 0, i;
    const u8 *p = (const u8 *)data;

    wl = wl ? wl : 256;
    if (vl == 3 && vn != 3) {
        FFX_STUB("VIF unpack format", "ignored");
        return;
    }
    while (num) {
        u32 *out = vu0_data_mem[address & 255].u;
        u32 v[4] = { 0, 0, 0, 0 };
        int filled = wl > cl && cycle >= cl;      /* filling write: no data for this one */

        if (!filled) {
            if (vl == 3) {
                u32 c = *(const u16 *)p;

                v[0] = (c & 0x1F) << 3;
                v[1] = (c >> 5 & 0x1F) << 3;
                v[2] = (c >> 10 & 0x1F) << 3;
                v[3] = (c >> 15) << 7;
                p += 2;
            } else {
                for (i = 0; i <= vn; i++) {
                    if (vl == 0) {
                        v[i] = *(const u32 *)p;
                        p += 4;
                    } else if (vl == 1) {
                        v[i] = isSigned ? (u32) * (const s16 *)p : *(const u16 *)p;
                        p += 2;
                    } else {
                        v[i] = isSigned ? (u32) * (const s8 *)p : *p;
                        p += 1;
                    }
                }
                if (vn == 0) {
                    v[1] = v[2] = v[3] = v[0];
                } else if (vn == 1) {
                    v[2] = v[0];
                    v[3] = v[1];
                } else if (vn == 2) {      /* w is the beginning of the next element */
                    v[3] = vl == 0 ? *(const u32 *)p : vl == 1 ? (u32) * (const s16 *)p : (u32) * (const s8 *)p;
                }
            }
        }
        for (i = 0; i < 4; i++) {
            u32 what = masked ? vif->mask >> ((cycle > 3 ? 3 : cycle) * 8 + i * 2) & 3 : filled ? 1 : 0;

            if (what == 0) {
                u32 value = v[i];

                if (vl != 3 && vif->mode == 1) {
                    value += vif->row[i];
                } else if (vl != 3 && vif->mode == 2) {
                    value = vif->row[i] += value;
                }
                out[i] = value;
            } else if (what == 1) {
                out[i] = vif->row[i];
            } else if (what == 2) {
                out[i] = vif->col[cycle > 3 ? 3 : cycle];
            }
        }
        address++;
        num--;
        cycle++;
        if (cl >= wl) {
            if (cycle == wl) {      /* skipping write */
                address += cl - wl;
                cycle = 0;
            }
        } else if (cycle == wl) {
            cycle = 0;
        }
    }
}

static void execute(Vif *vif)
{
    u32 code = vif->code, cmd = code >> 24 & 0x7F, imm = code & 0xFFFF;

    if (gsTrace) {
        fprintf(gsTrace, "vif %08X\n", code);
        if (cmd == 0x6C && vif->need <= 80) {
            u32 i;

            for (i = 0; i < vif->need; i++) {
                fprintf(gsTrace, "%s%g", i % 4 ? " " : "\n    ", *(float *)&vif->data[i]);
            }
            fputc('\n', gsTrace);
        }
    }
    if (vif == s_Channels) {
        if (cmd == 0x4A) {      /* MPG wraps in the 4 KiB instruction memory */
            u32 i;

            for (i = 0; i < vif->need; i += 2) {
                memcpy(ffxRegister(0x11000000 + ((imm + i / 2) & 511) * 8), vif->data + i, 8);
            }
            return;
        }
        if (cmd == 0x14 || cmd == 0x15 || cmd == 0x17) {
            FFX_STUB("VIF0 MSCAL/MSCNT", "the uploaded VU0 program does not run");
            return;
        }
    }
    switch (cmd) {
    case 0x00:      /* NOP */
    case 0x07:      /* MARK */
    case 0x10:      /* FLUSHE, FLUSH, FLUSHA: everything is complete */
    case 0x11:
    case 0x13:
        break;
    case 0x06:      /* MSKPATH3: transfers on path 3 are complete at once, so there is nothing to hold back */
        break;
    case 0x01:
        vif->cycle = imm;
        break;
    case 0x02:      /* OFFSET, BASE and ITOP have no consumer */
    case 0x03:
    case 0x04:
        break;
    case 0x05:
        vif->mode = imm & 3;
        break;
    case 0x14:
    case 0x15:
    case 0x17:
    case 0x4A:
        ffxFatal("unexpected geometry program on VIF1 (%08X)", code);
        break;
    case 0x20:
        vif->mask = vif->data[0];
        break;
    case 0x30:
        memcpy(vif->row, vif->data, 16);
        break;
    case 0x31:
        memcpy(vif->col, vif->data, 16);
        break;
    default:
        if (cmd >= UNPACK) {
            if (vif == s_Channels) {
                unpack(vif, code, vif->data);
            }
        } else {
            FFX_STUB("VIF command", "an unknown VIF code is ignored");
        }
        break;
    }
}

/* DIRECT data goes on to the GIF in quadwords */
static void direct(const u32 *words, u32 count)
{
    if (s_HalfCount) {
        while (s_HalfCount < 4 && count) {
            s_Half[s_HalfCount++] = *words++;
            count--;
        }
        if (s_HalfCount < 4) {
            return;
        }
        gifWrite(GIF_PATH2, s_Half, 1);
        s_HalfCount = 0;
    }
    gifWrite(GIF_PATH2, words, count / 4);
    words += count & ~3u;
    for (count &= 3; count; count--) {
        s_Half[s_HalfCount++] = *words++;
    }
}

static void vifWrite(int channel, const u32 *words, u32 count)
{
    Vif *vif = &s_Channels[channel];

    while (count) {
        u32 n, cmd;

        if (vif->direct) {
            n = vif->direct < count ? vif->direct : count;
            direct(words, n);
            vif->direct -= n;
            words += n;
            count -= n;
            continue;
        }
        if (vif->have < vif->need) {
            n = vif->need - vif->have;
            n = n < count ? n : count;
            memcpy(vif->data + vif->have, words, n * 4);
            vif->have += n;
            words += n;
            count -= n;
            if (vif->have == vif->need) {
                vif->data[vif->need] = 0;
                execute(vif);
                vif->have = vif->need = 0;
            }
            continue;
        }
        vif->code = *words++;
        count--;
        cmd = vif->code >> 24 & 0x7F;
        if (channel == FFX_DMA_VIF1 && (cmd == 0x50 || cmd == 0x51)) {
            vif->direct = (vif->code & 0xFFFF ? vif->code & 0xFFFF : 0x10000) * 4;
            s_HalfCount = 0;
            continue;
        }
        if (cmd == 0x4A) {
            n = (vif->code >> 16 & 255 ? vif->code >> 16 & 255 : 256) * 2;
        } else if (cmd >= UNPACK) {
            n = unpackWords(vif, vif->code);
        } else {
            n = cmd == 0x20 ? 1 : cmd == 0x30 || cmd == 0x31 ? 4 : 0;
        }
        vif->need = n;
        vif->have = 0;
        if (!n) {
            execute(vif);
        }
    }
}

static u32 s_FifoLeft;

void vifReset(void)
{
    memset(s_Channels, 0, sizeof(s_Channels));
    s_HalfCount = 0;
    s_FifoLeft = 0;
}

/* ---- DMA ---- */

static void deliver(int channel, const void *data, u32 quadwords)
{
    if (!quadwords) {
        return;
    }
    if (channel == FFX_DMA_VIF1 || channel == FFX_DMA_VIF0) {
        vifWrite(channel, data, quadwords * 4);
    } else if (channel == FFX_DMA_TO_IPU) {
        ipuInput(data, quadwords);
    } else {
        gifWrite(GIF_PATH3, data, quadwords);
    }
}

enum { REFE, CNT, NEXT, REF, REFS, CALL, RET, END };

static void badTag(const u32 *tag, const char *where)
{
    static int count;

    if (count++ < 20) {
        ffxLog("DMA: bad tag %08X %08X in %s", tag[0], tag[1], where);
    }
}

/* Whether a transfer can read there */
static const void *dmaSource(const u32 *tag, u32 quadwords)
{
    u32 address = tag[1];
    const u8 *p;

    if ((address & 0x80000000u) || (address & 0x70000000u) == 0x70000000u) {
        address = (address & 0x3FF0) + 0x70000000u;
        if ((address & 0x3FFF) + quadwords * 16 > 0x4000) {
            badTag(tag, "the scratchpad");
            return 0;
        }
        return ffxHostAddress(address);
    }
    address &= 0x0FFFFFFF;
    if (address < 0x1000 || address + quadwords * 16 > (ffxShadowMem ? FFX_SHADOW_BASE + FFX_SHADOW_SIZE : FFX_DEVKIT_END)) {
        badTag(tag, "a chain");
        return 0;
    }
    p = ffxHostAddress(address);
    return p;
}

static void chain(int channel, const u32 *tag, int tags)
{
    const u32 *stack[2];
    int depth = 0, guard;

    for (guard = 0; guard < 1000000; guard++) {
        u32 quadwords = tag[0] & 0xFFFF, id = tag[0] >> 28 & 7;
        const u32 *data = tag + 4, *next = data + quadwords * 4;

        if (id == REFE || id == REF || id == REFS) {
            next = tag + 4;
            data = quadwords ? dmaSource(tag, quadwords) : tag;
            if (!data) {
                return;
            }
        }
        if (gsTrace) {
            fprintf(gsTrace, "channel %d tag %08X %08X %08X %08X\n", channel, tag[0], tag[1], tag[2], tag[3]);
        }
        if (tags && (channel == FFX_DMA_VIF1 || channel == FFX_DMA_VIF0)) {
            vifWrite(channel, tag + 2, 2);
        }
        deliver(channel, data, quadwords);
        switch (id) {
        case REFE:
        case END:
            return;
        case CALL:
            if (depth == 2) {
                badTag(tag, "a chain with too many calls");
                return;
            }
            stack[depth++] = next;
            next = dmaSource(tag, 1);
            break;
        case NEXT:
            next = dmaSource(tag, 1);
            break;
        case RET:
            if (!depth) {
                return;
            }
            next = stack[--depth];
            break;
        }
        if (!next) {
            return;
        }
        tag = next;
    }
    badTag(tag, "an endless chain");
}

void vifDma(const FfxDma *transfer)
{
    if (transfer->chain) {
        chain(transfer->channel, transfer->data, transfer->tags);
    } else {
        deliver(transfer->channel, transfer->data, transfer->quadwords);
    }
}

/* The MFIFO: the chain comes in pieces, and a tag's data may be in the next one. */
void vifFifo(const void *data, u32 quadwords)
{
    const u32 *p = data;

    while (quadwords) {
        u32 id, n;

        if (s_FifoLeft) {
            n = s_FifoLeft < quadwords ? s_FifoLeft : quadwords;
            vifWrite(FFX_DMA_VIF1, p, n * 4);
            s_FifoLeft -= n;
            p += n * 4;
            quadwords -= n;
            continue;
        }
        id = p[0] >> 28 & 7;
        n = p[0] & 0xFFFF;
        if (gsTrace) {
            fprintf(gsTrace, "mfifo tag %08X %08X %08X %08X\n", p[0], p[1], p[2], p[3]);
        }
        vifWrite(FFX_DMA_VIF1, p + 2, 2);
        if (id == REF || id == REFS || id == REFE) {
            const u32 *source = n ? dmaSource(p, n) : 0;

            if (source) {
                vifWrite(FFX_DMA_VIF1, source, n * 4);
            }
        } else if (id == CNT || id == END || id == NEXT) {      /* NEXT leads to the data that follows in the ring */
            s_FifoLeft = n;
        } else {
            badTag(p, "the MFIFO");
        }
        p += 4;
        quadwords--;
    }
}
