#ifndef FFX_OP_MD_C_H
#define FFX_OP_MD_C_H

/* C versions of the macros in op_md_vu0.h, for compilers that do not target the EE. The asm there is one written-out
 * loop per primitive type; here one face reader and one packet writer serve all of them, selected by the MD_ flags.
 *
 * Common to all drawers: the clip bounds are in $vf27-$vf29 (OP_MD_LOAD_CLIP_BOUNDS), vertexRows holds a projected
 * vertex (x / w, y / w, z / w, 1 / w) per index, and the packets are built in two scratchpad buffers behind the
 * ModelRenderScratch, one filled while the other is sent. */
#include "vu0.h"
#include "op_vu0.h"
#include "op_md_scratch.h"
#include "ffx/dma_channel.h"
#include "ffx/model_draw.h"

enum {
    MD_QUAD = 0x1,          /* four vertices; the first two get the "no drawing kick" bit, not with MD_ENV */
    MD_TEX = 0x2,           /* texture coordinates */
    MD_NORMAL = 0x4,        /* the record has normal indices */
    MD_LIT = MD_NORMAL | 0x8, /* rows[normal index] = light colour */
    MD_FOG = 0x10,          /* rows[vertex index].z = colour scale, .w = fog value */
    MD_ENV = MD_NORMAL | MD_TEX | 0x20, /* texture coordinates from the reflection map table */
    MD_FLAT = 0x40,         /* OmdFlatTriangle records, which have no colours */
    MD_PRIM_COLOR = 0x80,   /* colour of the primitive from OP_MD_UNPACK_PRIM_COLOR (else 0x80 for MD_FLAT) */
    MD_CLOCKWISE = 0x100,   /* the visible side is the other one */
    MD_WIDE_VERTEX = 0x200, /* vertices of OP_MD_TRANSFORM_VERTS_CHARA: 0x20 bytes, with the fog value */
    MD_FACE20 = 0x400,      /* OmdTriangle20 records, 9 quadwords of packet per face */
    MD_OVERLAY = 0x800,     /* Korean two-pass overlay: 0x20-byte vertices with UV offset in second row */
};

/* Packets and tables count in quadwords. A packet starts with its DMA tag, the GIF tag stands behind it. */
#define MD_QWORD 0x10
#define MD_FACE_CORNERS(form) ((form) & MD_QUAD ? 4 : 3)
#define MD_WIDE_VERTEX_SIZE (2 * MD_QWORD)
#define MD_WIDE_VERTEX_FOG 0x1C /* the fog value in the second row of a wide vertex */
#define MD_FACE20_PADDING (3 * MD_QWORD) /* of the 9 quadwords of an OmdTriangle20 only 6 are written */
#define MD_ONE8_SETTINGS 7 /* quadwords in front of the packet of OP_MD_DRAW_ONE8_*: the chain of ModelDrawScratch */
#define MD_CUT_SIDES 5 /* a face is cut at the four sides of the view and at one of the two in z */
#define MD_ENV_DEPTH 0x4000 /* the reflection map is drawn this much in front of the model, 28.4 */

/* Fixed point and units: a colour or level of 128 leaves everything as it is */
#define MD_COLOR_ONE 128.0f
#define MD_COLOR_MAX 255.0f
#define MD_XYZ_FRACTION 4 /* screen position, depth and fog value */
#define MD_XYZ_ONE ((float)(1 << MD_XYZ_FRACTION))
#define MD_UV_FRACTION 12
#define MD_NORMAL_ONE 4096.0f

#define MD_BATCH_FACES 8
#define MD_BATCH_CLIP_VERTICES 20
#define MD_ONE8_CHAIN_LIMIT 0xF0000 /* start another DMA tag when a chain reaches this size */
#define MD_NO_KICK 0x8000
#define MD_TAG_EOP 0x8000 /* end of packet, above the number of loops in a GIF tag */
/* Scratchpad behind the ModelRenderScratch: the table of MD_ENV and two packet buffers */
#define MD_BUFFERS 0x800
#define MD_BUFFER_SIZE 0x800
#define MD_BUFFER_SIZE_OT 0x1000 /* ordering table and one8 */

/* One face of any record type */
typedef struct {
    u32 color[4];
    u32 uv[4]; /* u in the low half, v in the high half */
    u16 v[4], n[4];
} OpMdFace;

/* ---- DMA ---- */

/* Waits until the channel is idle and returns its CHCR */
static inline u32 opMdWaitDma(DmaChannel *channel)
{
    u32 control;

    do {
        control = channel->chcr.word;
    } while (control & DMA_CHCR_STR);
    return control;
}

/* control is the value from opMdWaitDma. The strip ends with a chain in main memory. */
static inline void opMdStartGifChain(u32 address, u32 control)
{
    if (DMA_GIF_CHANNEL->tadr != 0xFFFFFFFFU) {
        DMA_GIF_CHANNEL->tadr = address;
    }
    DMA_GIF_CHANNEL->qwc = 0;
    DMA_GIF_CHANNEL->chcr.word = (control & ~0xCU) | DMA_CHCR_SEND_CHAIN;
}

static inline void opMdStartGif(const void *chain, u32 control)
{
    opMdStartGifChain(DMA_SCRATCHPAD_ADDR(chain), control);
}

/* Copies qwc quadwords from the scratchpad to memory. The transfer runs on after the return. */
static inline void opMdCopyFromSpr(const void *scratch, void *memory, u32 qwc)
{
    opMdWaitDma(DMA_FROM_SPR_CHANNEL);
    DMA_FROM_SPR_CHANNEL->sadr = DISC_ADDR(scratch);
    DMA_FROM_SPR_CHANNEL->madr = DISC_ADDR(memory);
    DMA_FROM_SPR_CHANNEL->qwc = qwc;
    DMA_FROM_SPR_CHANNEL->chcr.word = DMA_CHCR_STR;
}

/* Bucket of the ordering table for a depth, the first or last one for a depth outside of the table */
static inline OpChain10 *opMdBucket(void *table, s32 depth)
{
    return (OpChain10 *)table + (depth < 0 ? 0 : depth >= OP_MODEL_BUCKETS ? OP_MODEL_BUCKETS - 1 : depth);
}

/* Appends to the bucket a packet that starts with its own DMA tag. The packet can still be in the scratchpad: written
 * is where it is now, address where it will be. */
static inline void opMdLinkPacket(OpChain10 *bucket, void *written, void *address)
{
    OpChain10 *last = DISC_PTR(OpChain10, bucket->last);

    bucket->last = DISC_ADDR(address);
    last->next = DISC_ADDR(address);
    __builtin_memcpy((u8 *)written + __builtin_offsetof(OpChain10, next), &(u32){ DISC_ADDR(bucket + 1) }, sizeof(u32));
}

/* ---- faces ---- */

/* Reads one record and returns the next one */
static inline const u8 *opMdReadFace(const u8 *record, int form, OpMdFace *face)
{
    int corners = MD_FACE_CORNERS(form);

    if (form & MD_FLAT) {
        const OmdFlatTriangle *flat = (const OmdFlatTriangle *)record;

        __builtin_memcpy(face->v, flat->v, 3 * sizeof(u16));
        __builtin_memcpy(face->uv, flat->uv, 3 * sizeof(u32));
        __builtin_memcpy(face->n, flat->n, 3 * sizeof(u16));
        return record + sizeof(OmdFlatTriangle);
    }
    /* all others start with the vertex colours */
    __builtin_memcpy(face->color, record, corners * sizeof(u32));
    if (form & MD_QUAD) {
        if (form & MD_TEX) {
            const OmdGT4 *quad = (const OmdGT4 *)record;

            __builtin_memcpy(face->v, quad->v, sizeof(quad->v));
            __builtin_memcpy(face->uv, quad->uv, sizeof(quad->uv));
            if (form & MD_NORMAL) {
                __builtin_memcpy(face->n, ((const OmdGT4L *)record)->normal, 4 * sizeof(u16));
                return record + sizeof(OmdGT4L);
            }
            return record + sizeof(OmdGT4);
        }
        __builtin_memcpy(face->v, ((const OmdG4 *)record)->v, 4 * sizeof(u16));
        if (form & MD_NORMAL) {
            __builtin_memcpy(face->n, ((const OmdG4L *)record)->n, 4 * sizeof(u16));
            return record + sizeof(OmdG4L);
        }
        return record + sizeof(OmdG4);
    }
    if (form & MD_TEX) {
        const OmdGT3 *triangle = (const OmdGT3 *)record;

        __builtin_memcpy(face->v, triangle->v, 3 * sizeof(u16));
        __builtin_memcpy(face->uv, triangle->st, 3 * sizeof(u32));
        if (form & MD_NORMAL) {
            __builtin_memcpy(face->n, ((const OmdGT3L *)record)->ni, 3 * sizeof(u16));
            return record + sizeof(OmdGT3L);
        }
        return record + sizeof(OmdGT3);
    }
    __builtin_memcpy(face->v, ((const OmdG3 *)record)->v, 3 * sizeof(u16));
    if (form & MD_NORMAL) {
        __builtin_memcpy(face->n, ((const OmdG3L *)record)->n, 3 * sizeof(u16));
        return record + sizeof(OmdG3L);
    }
    return record + (form & MD_FACE20 ? sizeof(OmdTriangle20) : sizeof(OmdG3));
}

/* True for the back side of the triangle screen[0..2] if the request drops it */
static inline int opMdBackFace(const ModelRenderScratch *scratch, int form, const Vu0Vec *screen)
{
    s32 side;

    if (!(scratch->state.request.flags & MODEL_REQ_CULL_BACK)) {
        return 0;
    }
    side = vu0m_ftoi(((screen[0].f[0] - screen[1].f[0]) * (screen[2].f[1] - screen[1].f[1]) -
                      (screen[2].f[0] - screen[1].f[0]) * (screen[0].f[1] - screen[1].f[1])) * MD_XYZ_ONE);
    return form & MD_CLOCKWISE ? side <= 0 : side >= 0;
}

/* True if the box around the n points need not be drawn. bounds[0].xyz is the centre of the view. In x and y the box must reach
 * the square of half size bounds[1].w and must not leave the one of half size bounds[2].w; in z it must reach the depth range of
 * half size bounds[0].w. */
static inline int opMdOutside(const Vu0Vec *points, int n, const Vu0Vec *bounds)
{
    Vu0Vec low = vu0m_subv(points[0], bounds[0], 3), high = low;
    float inside = __builtin_fabsf(bounds[1].f[3]), limit = __builtin_fabsf(bounds[2].f[3]);
    float depthLimit = __builtin_fabsf(bounds[0].f[3]);
    int point, axis;

    for (point = 1; point < n; point++) {
        Vu0Vec offset = vu0m_subv(points[point], bounds[0], 3);

        for (axis = 0; axis < 3; axis++) {
            low.f[axis] = offset.f[axis] < low.f[axis] ? offset.f[axis] : low.f[axis];
            high.f[axis] = offset.f[axis] > high.f[axis] ? offset.f[axis] : high.f[axis];
        }
    }
    for (axis = 0; axis < 2; axis++) {
        if (high.f[axis] < -inside || low.f[axis] > inside || high.f[axis] > limit || low.f[axis] < -limit) {
            return 1;
        }
    }
    return high.f[2] < -depthLimit || low.f[2] > depthLimit;
}

static inline Vu0Vec opMdBytes(u32 word)
{
    return vu0m_vec((float)(word & 0xFF), (float)(word >> 8 & 0xFF), (float)(word >> 16 & 0xFF), (float)(word >> 24));
}

/* Colour of one corner, limited to (0, 0, 0, 1)..255 */
static inline Vu0Vec opMdFaceColor(const ModelRenderScratch *scratch, int form, const OpMdFace *face, int corner,
                                   const Vu0Vec *rows)
{
    Vu0Vec color;

    if (form & MD_PRIM_COLOR) {
        color = vu0m_load(&scratch->adTag);
    } else {
        color = opMdBytes(form & MD_FLAT ? MODEL_COLOR_NEUTRAL : face->color[corner]);
    }
    if ((form & MD_LIT) == MD_LIT) {
        color = vu0m_mulv(color, rows[face->n[corner]], 3);
    }
    color = vu0m_mulv(color, vu0m_load(&scratch->state.shading.color), 4);
    if (form & MD_FOG) {
        color = vu0m_scalev(color, rows[face->v[corner]].f[2], 4);
    }
    color = vu0m_clampv(vu0m_addv(color, vu0m_load(&scratch->state.shading.specular), 4), 0.0f, MD_COLOR_MAX, 4);
    color.f[3] = color.f[3] < 1.0f ? 1.0f : color.f[3];
    return color;
}

/* Texture coordinates of one corner with the scroll offset, before the division by w: (u, v, 1) */
static inline Vu0Vec opMdFaceUv(const ModelRenderScratch *scratch, int form, const OpMdFace *face, int corner, int isSigned)
{
    const s32 *scroll = scratch->state.shading.uvScroll;
    Vu0Vec uv;

    if ((form & MD_ENV) == MD_ENV) {
        const Vu0Vec *table = (const Vu0Vec *)((const ModelReflectionScratch *)scratch)->envUv;

        /* the original gives the fourth corner of a quad the coordinates of the third */
        uv = vu0m_load(&table[face->n[corner == 3 ? 2 : corner]]);
    } else if (isSigned) {
        uv.i[0] = (s16)face->uv[corner];
        uv.i[1] = (s16)(face->uv[corner] >> 16);
    } else {
        uv.i[0] = (u16)face->uv[corner];
        uv.i[1] = (u16)(face->uv[corner] >> 16);
    }
    uv.i[0] += scroll[0];
    uv.i[1] += scroll[1];
    uv.i[2] = (1 << MD_UV_FRACTION) + scroll[2];
    uv.i[3] = 0;
    return vu0m_itofv(uv, MD_UV_FRACTION, 3);
}

/* Reads the record at *record and writes the packet of the face behind out, unless the face is not visible: per
 * corner [texture coordinates,] colour and position as 28.4 fixed point. Returns the end of the packet, or 0.
 * *depth = sum of the z of all corners, 28.4. */
static inline u8 *opMdWriteFace(u8 *out, const u8 **record, const ModelRenderScratch *scratch, const u8 *vertexRows,
                                const Vu0Vec *rows, int form, s32 *depth)
{
    const Vu0Vec *bounds = &vu0_regs.vf[27];
    int corners = MD_FACE_CORNERS(form);
    OpMdFace face;
    Vu0Vec screen[4];
    int corner;

    *record = opMdReadFace(*record, form, &face);
    for (corner = 0; corner < corners; corner++) {
        screen[corner] = vu0m_load(vertexRows + face.v[corner] * (form & (MD_WIDE_VERTEX | MD_OVERLAY) ? MD_WIDE_VERTEX_SIZE : MD_QWORD));
    }
    if (opMdBackFace(scratch, form, screen) || opMdOutside(screen, corners, bounds)) {
        return 0;
    }
    *depth = 0;
    for (corner = 0; corner < corners; corner++) {
        Vu0Vec xyz = vu0m_ftoiv(screen[corner], MD_XYZ_FRACTION, 3);

        *depth = (s32)((u32)*depth + (u32)xyz.i[2]);
        if (form & MD_TEX) {
            Vu0Vec uv = opMdFaceUv(scratch, form, &face, corner, 1);
            if (form & MD_OVERLAY) {
                Vu0Vec ofs = vu0m_load(vertexRows + face.v[corner] * MD_WIDE_VERTEX_SIZE + MD_QWORD);
                uv.f[0] += ofs.f[0];
                uv.f[1] += ofs.f[1];
            }
            vu0m_store(out, vu0m_scalev(uv, screen[corner].f[3], 3));
            out += MD_QWORD;
        }
        vu0m_store(out, vu0m_ftoiv(opMdFaceColor(scratch, form, &face, corner, rows), 0, 4));
        xyz.i[3] = 0;
        if (form & MD_FOG) {
            xyz.i[3] = vu0m_ftoi(rows[face.v[corner]].f[3] * MD_XYZ_ONE);
        } else if (form & MD_WIDE_VERTEX) {
            __builtin_memcpy(&xyz.i[3], vertexRows + face.v[corner] * MD_WIDE_VERTEX_SIZE + MD_WIDE_VERTEX_FOG, sizeof(s32));
        }
        if ((form & MD_ENV) == MD_ENV) {
            xyz.i[2] += MD_ENV_DEPTH;
        } else if ((form & MD_QUAD) && corner < 2) {
            xyz.i[3] |= MD_NO_KICK;
        }
        vu0m_store(out + MD_QWORD, xyz);
        out += 2 * MD_QWORD;
    }
    return out + (form & MD_FACE20 ? MD_FACE20_PADDING : 0);
}

static inline s32 *opMdDrawnCount(ModelRenderScratch *scratch, int form)
{
    return form & MD_QUAD ? &scratch->quads : &scratch->triangles;
}

/* Registers per loop of a GIF tag (NREG) */
static inline int opMdTagRegisters(const void *tag)
{
    return ((const u8 *)tag)[7] >> 4;
}

/* packetQwords, packetBytes = size of one face: the registers of its GIF tag plus extra quadwords */
static inline void opMdSetPacketSize(ModelRenderScratch *scratch, int extra)
{
    scratch->packetQwords = opMdTagRegisters(&scratch->primitiveTag) + extra;
    scratch->packetBytes = scratch->packetQwords * MD_QWORD;
}

/* ---- drawers: all return the record behind the last face ---- */

/* Straight to the GIF, up to eight faces per packet */
static inline const u8 *opMdDrawDirect(const void *prim, s32 count, void *blockScratch, const void *vertexRows,
                                       const void *rows, int form)
{
    ModelRenderScratch *scratch = blockScratch;
    const u8 *record = prim;
    int buffer = 0;

    opMdSetPacketSize(scratch, 2);
    while (count > 0) {
        u8 *packet, *out;
        int faces = 0;
        u32 control, tag[4] = { 0, 0, 0, 0 };
        s32 depth;

        buffer ^= 1;
        packet = (u8 *)blockScratch + MD_BUFFERS + buffer * MD_BUFFER_SIZE;
        out = packet + 2 * MD_QWORD;
        vu0m_copy(packet + MD_QWORD, &scratch->primitiveTag);
        do {
            u8 *end = opMdWriteFace(out, &record, scratch, vertexRows, rows, form, &depth);

            if (end != 0) {
                out = end;
                faces++;
            }
            count--;
        } while (faces < MD_BATCH_FACES && count > 0);
        *opMdDrawnCount(scratch, form) += faces;
        if (faces == 0) {
            continue;
        }
        control = opMdWaitDma(DMA_GIF_CHANNEL);
        packet[MD_QWORD] = faces;
        tag[0] = DMA_TAG_END(opMdTagRegisters(packet + MD_QWORD) * faces + 1);
        __builtin_memcpy(packet, tag, sizeof(tag));
        opMdStartGif(packet, control);
    }
    return record;
}

/* Strip history ends where the continuation GIF tag starts. */
typedef struct {
    Vu0Vec last, before;
    u32 lastFlags, beforeFlags;
    u16 noKick;
    u8 pad[2];
    u8 restart, winding, reserved[2];
} OpMdStripState;

#ifndef FFX_PARSE
typedef char OpMdStripLayout[0x1A0 + sizeof(OpMdStripState) == offsetof(ModelRenderScratch, continuation) ? 1 : -1];
#endif

static inline u32 opMdClipXY(Vu0Vec d, float limit)
{
    return (d.f[0] > limit) | (d.f[0] < -limit) << 1 | (d.f[1] > limit) << 2 | (d.f[1] < -limit) << 3;
}

/* A strip record is one colour, a vertex index with the no-kick bit and two unused bytes.
 * Keep the previous two vertices across packets. A vertex outside the outer box is absent
 * from the packet, so the two vertices after it must start a new strip. */
static inline const u8 *opMdDrawDirectStrip(const void *prim, s32 count, void *spr, const u8 *vtx, const void *endPacket)
{
    ModelRenderScratch *scratch = spr;
    const Vu0Vec *bounds = &vu0_regs.vf[27];
    const u8 *record = prim;
    float inner = __builtin_fabsf(bounds[1].f[3]), outer = __builtin_fabsf(bounds[2].f[3]);
    float depth = __builtin_fabsf(bounds[0].f[3]);
    OpMdStripState *strip = (OpMdStripState *)((u8 *)spr + 0x1A0);
    int buffer = 0;

    opMdSetPacketSize(scratch, 2);
    while (count > 0) {
        u8 *base, *out;
        u32 vertices = 0, control, tag[4] = { 0, 0, 0, 0 };

        buffer ^= 1;
        base = (u8 *)spr + MD_BUFFERS + buffer * MD_BUFFER_SIZE;
        out = base + 0x20;
        vu0m_copy(base + 0x10, &scratch->primitiveTag);
        do {
            u16 index = *(const u16 *)(record + 4);
            u32 noKick = index & MD_NO_KICK;
            Vu0Vec p = vu0m_load(vtx + (index & 0x7FFF) * 16);
            Vu0Vec d = vu0m_subv(p, bounds[0], 3);
            /* Three vclipw results, six bits each. Retain the previous Z result above them. */
            u32 flags = ((strip->lastFlags & 63) << 18) | (opMdClipXY(d, inner) << 12) | (opMdClipXY(d, outer) << 6) |
                        ((d.f[2] > depth) << 4) | ((d.f[2] < -depth) << 5);
            u32 sameSide = flags & strip->lastFlags & strip->beforeFlags & 0xF000;
            OpMdFace face;
            Vu0Vec xyz;

            if (scratch->state.request.flags & MODEL_REQ_CULL_BACK) {
                Vu0Vec last = strip->last, before = strip->before;
                int winding = noKick ? 0 : strip->winding & 1;
                s32 side = vu0m_ftoi(((p.f[0] - last.f[0]) * (before.f[1] - last.f[1]) -
                                      (before.f[0] - last.f[0]) * (p.f[1] - last.f[1])) * 16.0f);
                strip->winding = winding + 1;
                if (winding ? side < 0 : side > 0) {
                    noKick = MD_NO_KICK;
                }
            }
            strip->before = strip->last;
            strip->last = p;
            strip->beforeFlags = strip->lastFlags;
            strip->lastFlags = flags;
            strip->noKick = noKick;
            __builtin_memcpy(&face.color[0], record, sizeof(u32));
            record += 8;
            count--;
            if (flags & 0x3F0) {
                strip->restart = 3; /* suppress the next two drawing kicks */
                continue;
            }
            if (sameSide || strip->restart) {
                strip->noKick = MD_NO_KICK;
                strip->restart >>= 1;
            }
            vu0m_store(out, vu0m_ftoiv(opMdFaceColor(scratch, 0, &face, 0, 0), 0, 4));
            xyz = vu0m_ftoiv(p, 4, 3);
            xyz.i[3] = strip->noKick;
            vu0m_store(out + 0x10, xyz);
            if (!strip->noKick) {
                scratch->triangles++;
            }
            out += 0x20;
            vertices++;
        } while (vertices < MD_BATCH_FACES && count > 0);
        if (!vertices) {
            continue;
        }
        control = opMdWaitDma(DMA_GIF_CHANNEL);
        __builtin_memcpy(base + 0x10, &vertices, sizeof(vertices));
        /* Only the first packet of the strip sets PRIM. */
        scratch->primitiveTag.tag = scratch->continuation;
        tag[0] = DMA_TAG_END(opMdTagRegisters(base + 0x10) * vertices + 1);
        __builtin_memcpy(base, tag, sizeof(tag));
        opMdStartGif(base, control);
    }
    opMdStartGifChain(DISC_ADDR(endPacket), opMdWaitDma(DMA_GIF_CHANNEL));
    return record;
}

/* Into the ordering table: each face is a packet of its own with DMA tag, GIF tag and settings, sorted by its depth.
 * Up to eight are built in the scratchpad and copied to request.packet. */
static inline const u8 *opMdDrawSorted(const void *prim, s32 count, void *blockScratch, const void *vertexRows,
                                       const void *rows, int form)
{
    ModelRenderScratch *scratch = blockScratch;
    const u8 *record = prim;
    int buffer = 0;

    opMdSetPacketSize(scratch, 2);
    while (count > 0) {
        u8 *batch = (u8 *)blockScratch + MD_BUFFERS + buffer * MD_BUFFER_SIZE_OT, *out = batch;
        OpChain10 *buckets[MD_BATCH_FACES];
        u8 *packet = EE_GET(u8 *, scratch->state.request.packet);
        int faces = 0, face;

        do {
            u8 *vertices = out + ((form & MD_TEX ? 5 : 4) * MD_QWORD);
            s32 depth;
            u8 *end = opMdWriteFace(vertices, &record, scratch, vertexRows, rows, form, &depth);

            if (end != 0) {
                vu0m_copy(out, &MODEL_DRAW(blockScratch)->dma);
                vu0m_copy(out + MD_QWORD, &scratch->primitiveTag);
                if (form & MD_TEX) {
                    vu0m_copy(out + 2 * MD_QWORD, &MODEL_DRAW(blockScratch)->tex0);
                }
                vu0m_copy(vertices - 2 * MD_QWORD, &MODEL_DRAW(blockScratch)->blend);
                vu0m_copy(vertices - MD_QWORD, &MODEL_FULL(blockScratch)->clamp);
                buckets[faces] = opMdBucket(EE_GET(u8 *, scratch->orderingTable), depth / (MD_FACE_CORNERS(form) * MD_BUCKET_DEPTH));
                /* While the batch is built, the last packet of the bucket is the one in the scratchpad, so that the
                 * next face can still write its link; the address in memory replaces it below. */
                opMdLinkPacket(buckets[faces], out, packet + scratch->packetBytes * faces);
                buckets[faces]->last = DISC_ADDR(out);
                out = end;
                faces++;
            }
            count--;
        } while (faces < MD_BATCH_FACES && count > 0);
        *opMdDrawnCount(scratch, form) += faces;
        if (faces == 0) {
            continue;
        }
        for (face = 0; face < faces; face++) {
            buckets[face]->last = DISC_ADDR(packet + scratch->packetBytes * face);
        }
        opMdCopyFromSpr(batch, packet, scratch->packetQwords * faces);
        scratch->state.request.packet = EE_PUT(packet + scratch->packetQwords * faces * MD_QWORD);
        opMdWaitDma(DMA_FROM_SPR_CHANNEL);
        buffer ^= 1;
    }
    return record;
}

/* Closes the primitive at primitiveStart: GIF tag with the number of faces up to request.packet. Returns that number. */
static inline s32 opMdOne8ClosePrimitive(ModelRenderScratch *scratch)
{
    s32 faces = (s32)(EE_GET(u8 *, scratch->state.request.packet) - EE_GET(u8 *, scratch->primitiveStart)) / scratch->packetBytes;

    if (faces != 0) {
        u32 loops = (u32)faces | MD_TAG_EOP;

        opMdWaitDma(DMA_FROM_SPR_CHANNEL);
        vu0m_copy(EE_GET(u8 *, scratch->primitiveStart), &scratch->primitiveTag);
        __builtin_memcpy(EE_GET(u8 *, scratch->primitiveStart), &loops, sizeof(loops));
    }
    return faces;
}

/* Writes the DMA tag at dmaStart for the data up to request.packet and appends it to the bucket of the model */
static inline void opMdOne8CloseChain(ModelRenderScratch *scratch)
{
    u8 *start = EE_GET(u8 *, scratch->dmaStart);
    u32 tag[4] = { 0, 0, 0, 0 };

    tag[0] = DMA_TAG_NEXT((u16)((EE_GET(u8 *, scratch->state.request.packet) - start) / MD_QWORD - 1));
    __builtin_memcpy(start, tag, sizeof(tag));
    opMdLinkPacket((OpChain10 *)EE_GET(u8 *, scratch->bucket), start, start);
}

/* The faces of one group, behind those of the groups before it in the one packet of the model. OP_MD_INIT_ONE8_OT
 * starts the packet and OP_MD_FLUSH_ONE8_OT links it.
 * Not as in the original: when the packet reaches MD_ONE8_CHAIN_LIMIT the asm starts a new DMA tag but no new GIF tag
 * and goes on with the buffer it has just sent. Here the rest of the primitive starts a new packet with both. */
static inline const u8 *opMdDrawOne8(const void *prim, s32 count, void *blockScratch, const void *vertexRows,
                                     const void *rows, int form)
{
    ModelRenderScratch *scratch = blockScratch;
    const u8 *record = prim;
    u8 *packet = EE_GET(u8 *, scratch->state.request.packet);
    int buffer = 0;

    opMdSetPacketSize(scratch, 0);
    if (form & MD_TEX) {
        vu0m_copy(packet, &scratch->adTag);
        vu0m_copy(packet + MD_QWORD, &MODEL_DRAW(blockScratch)->tex0);
        packet += 2 * MD_QWORD;
    }
    scratch->primitiveStart = EE_PUT(packet);
    scratch->state.request.packet = EE_PUT(packet + MD_QWORD);
    while (count > 0) {
        u8 *batch = (u8 *)blockScratch + MD_BUFFERS + buffer * MD_BUFFER_SIZE_OT, *out = batch;
        int faces = 0;
        s32 depth;

        do {
            u8 *end = opMdWriteFace(out, &record, scratch, vertexRows, rows, form, &depth);

            if (end != 0) {
                out = end;
                faces++;
            }
            count--;
        } while (faces < MD_BATCH_FACES && count > 0);
        *opMdDrawnCount(scratch, form) += faces;
        if (faces == 0) {
            continue;
        }
        opMdCopyFromSpr(batch, EE_GET(u8 *, scratch->state.request.packet), scratch->packetQwords * faces);
        EE_STEP(u8 *, scratch->state.request.packet, + ( scratch->packetQwords * faces * MD_QWORD));
        buffer ^= 1;
        if (EE_GET(u8 *, scratch->state.request.packet) - EE_GET(u8 *, scratch->dmaStart) >= MD_ONE8_CHAIN_LIMIT) {
            opMdOne8ClosePrimitive(scratch);
            opMdOne8CloseChain(scratch);
            scratch->dmaStart = scratch->state.request.packet;
            scratch->primitiveStart = EE_PUT(EE_GET(u8 *, scratch->dmaStart) + MD_QWORD);
            scratch->state.request.packet = EE_PUT(EE_GET(u8 *, scratch->dmaStart) + 2 * MD_QWORD);
        }
    }
    if (opMdOne8ClosePrimitive(scratch) == 0) {
        scratch->state.request.packet = scratch->primitiveStart;
    }
    return record;
}

/* Corner of a polygon that crosses the edge of the view */
typedef struct {
    Vu0Vec clip, view, color, uv;
} OpMdCorner;

/* A cut makes a face that crosses itself longer by half at most: 4, 6, 9, 13, 19, 28 corners. One more place closes the list. */
#define MD_CUT_CORNERS (28 + 1)

/* Cuts the polygon in at one side of the view: the part with side * clip[axis] > |w| goes away. Returns the number of
 * corners in out. Behind the last corner stands the first one again, in both lists.
 * It looks at one edge even if in is empty, as on the PS2: that edge is left from the cut before and can give one or two corners.
 * They draw nothing, but they are in the packet and in the drawn counter.
 * Not as on the PS2: its lists have room for eight places, so one of eight or more corners is closed with a wrong corner there. */
static inline int opMdCutPolygon(OpMdCorner *out, const OpMdCorner *in, int corners, int axis, float side)
{
    int corner = 0, row, kept = 0;

    do {
        const OpMdCorner *start = &in[corner], *end = &in[corner + 1];
        float startDistance = start->clip.f[axis] - side * start->clip.f[3];
        float endDistance = end->clip.f[axis] - side * end->clip.f[3];
        int startOut = side * start->clip.f[axis] > __builtin_fabsf(start->clip.f[3]);
        int endOut = side * end->clip.f[axis] > __builtin_fabsf(end->clip.f[3]);

        if (!startOut) {
            out[kept++] = *start;
        }
        if (startOut != endOut) {
            float part = __builtin_fabsf(vu0m_div(startDistance, endDistance - startDistance));
            const Vu0Vec *from = &start->clip, *to = &end->clip;
            Vu0Vec *cut = &out[kept++].clip;

            for (row = 0; row < (int)(sizeof(OpMdCorner) / sizeof(Vu0Vec)); row++) {
                cut[row] = vu0m_addv(vu0m_scalev(vu0m_subv(to[row], from[row], 4), part, 4), from[row], 4);
            }
        }
    } while (++corner < corners);
    out[kept] = out[0];
    return kept;
}

/* Writes the number of loops of the GIF tag at tag, whose data ends at end. An empty tag stays as it is. */
static inline void opMdCloseTag(u8 *tag, const u8 *end)
{
    s32 bytes = (s32)(end - tag) - MD_QWORD;

    if (bytes > 0) {
        tag[0] = bytes / (opMdTagRegisters(tag) * MD_QWORD);
    }
}

/* Triangle fan of the part of the face inside the view: sets the number of corners and returns the end of the packet.
 * scratch->clip and scratch->vertices hold the vertices in clip space and before the transform by modelMatrix. */
static inline u8 *opMdWriteClipped(u8 *out, ModelRenderScratch *scratch, const OpMdFace *face, int form, int *corners)
{
    static const struct { s8 axis, side; } sides[MD_CUT_SIDES] = { { 2, -1 }, { 0, -1 }, { 0, 1 }, { 1, -1 }, { 1, 1 } };
    OpMdCorner polygon[2][MD_CUT_CORNERS];
    Vu0Vec matrix[4];
    int count = MD_FACE_CORNERS(form), current = 0, i;

    for (i = 0; i < count; i++) {
        /* a quad is a strip: its corners go around in the order 0, 1, 3, 2 */
        int source = count == 4 && i >= 2 ? 5 - i : i;
        OpMdCorner *corner = &polygon[0][i];

        corner->clip = vu0m_load((const Vu0Vec *)EE_GET(u8 *, scratch->clip) + face->v[source]);
        corner->view = vu0m_load((const Vu0Vec *)EE_GET(u8 *, scratch->vertices) + face->v[source]);
        corner->color = opMdFaceColor(scratch, form, face, source, 0);
        if (form & MD_TEX) {
            corner->uv = opMdFaceUv(scratch, form, face, source, 0);
        } else {
            corner->uv = vu0m_vec(0.0f, 0.0f, 0.0f, 0.0f);
        }
    }
    polygon[0][count] = polygon[0][0];
    for (i = 0; i < MD_CUT_SIDES; i++) {
        count = opMdCutPolygon(polygon[current ^ 1], polygon[current], count, sides[i].axis, sides[i].side);
        if (i == 0) {
            /* the first result stands in both lists, as on the PS2: a later cut that leaves nothing finds it there */
            __builtin_memcpy(polygon[0], polygon[1], (count + 1) * sizeof(OpMdCorner));
        } else {
            current ^= 1;
        }
    }
    opMdCloseTag((u8 *)EE_GET(GifPacketTag *, scratch->activeTag), out);
    vu0m_copy(out, &scratch->clipTag);
    out[0] = count;
    out += MD_QWORD;
    vu0m_load4(matrix, &scratch->modelMatrix);
    for (i = 0; i < count; i++) {
        const OpMdCorner *corner = &polygon[current][i];
        Vu0Vec screen = vu0m_xform(matrix, corner->view.f[0], corner->view.f[1], corner->view.f[2], corner->view.f[3]);
        float inverseW = vu0m_div(1.0f, screen.f[3]);

        if (form & MD_TEX) {
            vu0m_store(out, vu0m_scalev(corner->uv, inverseW, 3));
            out += MD_QWORD;
        }
        vu0m_store(out, vu0m_ftoiv(corner->color, 0, 4));
        screen = vu0m_ftoiv(vu0m_scalev(screen, inverseW, 3), MD_XYZ_FRACTION, 3);
        screen.i[3] = i < 2 ? MD_NO_KICK : 0;
        vu0m_store(out + MD_QWORD, screen);
        out += 2 * MD_QWORD;
    }
    vu0m_copy(out, &scratch->primitiveTag);
    scratch->activeTag = EE_PUT((GifPacketTag *)out);
    *corners = count;
    return out + MD_QWORD;
}

/* True if all corners are outside of the same side of the view */
static inline int opMdSameSideOut(const Vu0Vec *clip, int corners)
{
    int axis, corner;

    for (axis = 0; axis < 3; axis++) {
        int below = 0, above = 0;

        for (corner = 0; corner < corners; corner++) {
            float limit = __builtin_fabsf(clip[corner].f[3]);

            above += clip[corner].f[axis] > limit;
            below += clip[corner].f[axis] < -limit;
        }
        if (above == corners || below == corners) {
            return 1;
        }
    }
    return 0;
}

/* Straight to the GIF, with faces that cross an edge of the view cut there; screenRows decides which ones do, see
 * op_md_path3_clip. A batch ends at MD_BATCH_CLIP_VERTICES corners, and the drawn counter counts corners. */
static inline const u8 *opMdDrawClipped(const void *prim, s32 count, void *blockScratch, const void *screenRows, int form)
{
    ModelRenderScratch *scratch = blockScratch;
    const Vu0Vec *bounds = &vu0_regs.vf[27];
    const u8 *record = prim;
    int corners = MD_FACE_CORNERS(form), buffer = 0;

    opMdSetPacketSize(scratch, 2);
    while (count > 0) {
        u8 *packet, *out;
        int written = 0;
        u32 control;

        buffer ^= 1;
        packet = (u8 *)blockScratch + MD_BUFFERS + buffer * MD_BUFFER_SIZE;
        out = packet + 2 * MD_QWORD;
        vu0m_copy(packet + MD_QWORD, &scratch->primitiveTag);
        scratch->activeTag = EE_PUT((GifPacketTag *)(packet + MD_QWORD));
        do {
            OpMdFace face;
            Vu0Vec screen[4], clip[4];
            int corner, crosses = 0;

            record = opMdReadFace(record, form, &face);
            count--;
            for (corner = 0; corner < corners; corner++) {
                screen[corner] = vu0m_load((const Vu0Vec *)screenRows + face.v[corner]);
                clip[corner] = vu0m_load((const Vu0Vec *)EE_GET(u8 *, scratch->clip) + face.v[corner]);
            }
            if (opMdBackFace(scratch, form, screen) || opMdSameSideOut(clip, corners)) {
                continue;
            }
            for (corner = 0; corner < corners; corner++) {
                Vu0Vec offset = vu0m_subv(screen[corner], bounds[0], 3);

                /* the PS2 does not test the depth of the first corner of a quad */
                crosses |= __builtin_fabsf(offset.f[0]) > __builtin_fabsf(bounds[1].f[3]) ||
                           __builtin_fabsf(offset.f[1]) > __builtin_fabsf(bounds[1].f[3]) ||
                           (corner >= corners - 3 && __builtin_fabsf(offset.f[2]) > __builtin_fabsf(bounds[0].f[3]));
            }
            if (crosses) {
                int cutCorners;

                out = opMdWriteClipped(out, scratch, &face, form, &cutCorners);
                written += cutCorners;
            } else {
                for (corner = 0; corner < corners; corner++) {
                    Vu0Vec xyz = vu0m_ftoiv(screen[corner], MD_XYZ_FRACTION, 3);

                    if (form & MD_TEX) {
                        vu0m_store(out, vu0m_scalev(opMdFaceUv(scratch, form, &face, corner, 1), screen[corner].f[3], 3));
                        out += MD_QWORD;
                    }
                    vu0m_store(out, vu0m_ftoiv(opMdFaceColor(scratch, form, &face, corner, 0), 0, 4));
                    xyz.i[3] = (form & MD_QUAD) && corner < 2 ? MD_NO_KICK : 0;
                    vu0m_store(out + MD_QWORD, xyz);
                    out += 2 * MD_QWORD;
                }
                written += corners;
            }
        } while (written < MD_BATCH_CLIP_VERTICES && count > 0);
        *opMdDrawnCount(scratch, form) += written;
        if (written == 0) {
            continue;
        }
        control = opMdWaitDma(DMA_GIF_CHANNEL);
        opMdCloseTag((u8 *)EE_GET(GifPacketTag *, scratch->activeTag), out);
        *(u16 *)packet = (out - packet) / MD_QWORD - 1;
        packet[3] = DMA_TAG_END(0) >> 24;
        opMdStartGif(packet, control);
    }
    return record;
}

/* prim and count advance as in the asm: prim to the next primitive, count to 0 */
#define OP_MD_RUN(prim, count, call) ((prim) = (void *)(uptr)(call), (count) = 0)
#define OP_MD_DIRECT(prim, count, blockScratch, vertexRows, rows, form) \
    OP_MD_RUN(prim, count, opMdDrawDirect(prim, count, blockScratch, vertexRows, rows, form))
#define OP_MD_SORTED(prim, count, blockScratch, vertexRows, rows, form) \
    OP_MD_RUN(prim, count, opMdDrawSorted(prim, count, blockScratch, vertexRows, rows, form))
#define OP_MD_ONE8(prim, count, blockScratch, vertexRows, rows, form) \
    OP_MD_RUN(prim, count, opMdDrawOne8(prim, count, blockScratch, vertexRows, rows, form))
#define OP_MD_CLIPPED(prim, count, blockScratch, screenRows, form) \
    OP_MD_RUN(prim, count, opMdDrawClipped(prim, count, blockScratch, screenRows, form))

#define OP_MD_DRAW_TRI_UNLIT(prim, count, blockScratch, vertexRows) \
    OP_MD_DIRECT(prim, count, blockScratch, vertexRows, 0, MD_FLAT | MD_TEX | MD_PRIM_COLOR | MD_CLOCKWISE | MD_WIDE_VERTEX)
#define OP_MD_DRAW_TRI_LIT(prim, count, blockScratch, vertexRows, normalRows) \
    OP_MD_DIRECT(prim, count, blockScratch, vertexRows, normalRows, \
                 MD_FLAT | MD_TEX | MD_LIT | MD_PRIM_COLOR | MD_CLOCKWISE | MD_WIDE_VERTEX)
#define OP_MD_DRAW_ENV_TRI_FLAT(prim, count, blockScratch, vertexRows, normalRows) \
    OP_MD_DIRECT(prim, count, blockScratch, vertexRows, normalRows, MD_FLAT | MD_ENV | MD_CLOCKWISE)
#define OP_MD_DRAW_ENV_TRI_VCOL(prim, count, blockScratch, vertexRows, normalRows) \
    OP_MD_DIRECT(prim, count, blockScratch, vertexRows, normalRows, MD_ENV)
#define OP_MD_DRAW_ENV_QUAD_VCOL(prim, count, blockScratch, vertexRows, normalRows) \
    OP_MD_DIRECT(prim, count, blockScratch, vertexRows, normalRows, MD_ENV | MD_QUAD)

#define OP_MD_DRAW_ZBUF_TRI_UNTEX(prim, count, blockScratch, vertexRows) \
    OP_MD_DIRECT(prim, count, blockScratch, vertexRows, 0, 0)
#define OP_MD_DRAW_ZBUF_TRI_TEX(prim, count, blockScratch, vertexRows) \
    OP_MD_DIRECT(prim, count, blockScratch, vertexRows, 0, MD_TEX)
#define OP_MD_DRAW_ZBUF_QUAD_UNTEX(prim, count, blockScratch, vertexRows) \
    OP_MD_DIRECT(prim, count, blockScratch, vertexRows, 0, MD_QUAD)
#define OP_MD_DRAW_ZBUF_QUAD_TEX(prim, count, blockScratch, vertexRows, normalRows) \
    OP_MD_DIRECT(prim, count, blockScratch, vertexRows, normalRows, MD_QUAD | MD_TEX)

#define OP_MD_DRAW_DIRECT_TRI_UNTEX(prim, count, blockScratch, vertexRows) \
    OP_MD_DIRECT(prim, count, blockScratch, vertexRows, 0, 0)
#define OP_MD_DRAW_DIRECT_TRI_TEX(prim, count, blockScratch, vertexRows) \
    OP_MD_DIRECT(prim, count, blockScratch, vertexRows, 0, MD_TEX)
#define OP_MD_DRAW_DIRECT_QUAD_UNTEX(prim, count, blockScratch, vertexRows) \
    OP_MD_DIRECT(prim, count, blockScratch, vertexRows, 0, MD_QUAD)
#define OP_MD_DRAW_DIRECT_QUAD_TEX(prim, count, blockScratch, vertexRows) \
    OP_MD_DIRECT(prim, count, blockScratch, vertexRows, 0, MD_QUAD | MD_TEX)
#define OP_MD_DRAW_DIRECT_TRI_UNTEX_20(prim, count, blockScratch, vertexRows) \
    OP_MD_DIRECT(prim, count, blockScratch, vertexRows, 0, MD_FACE20)
#define OP_MD_DRAW_DIRECT_TRI_TEX_22(prim, count, blockScratch, vertexRows, normalRows) \
    OP_MD_DIRECT(prim, count, blockScratch, vertexRows, 0, MD_TEX)
#define OP_MD_DRAW_DIRECT_TRI_UNTEX_LIT(prim, count, blockScratch, vertexRows, normalRows) \
    OP_MD_DIRECT(prim, count, blockScratch, vertexRows, normalRows, MD_LIT)
#define OP_MD_DRAW_DIRECT_TRI_TEX_LIT(prim, count, blockScratch, vertexRows, normalRows) \
    OP_MD_DIRECT(prim, count, blockScratch, vertexRows, normalRows, MD_LIT | MD_TEX)
#define OP_MD_DRAW_DIRECT_QUAD_UNTEX_LIT(prim, count, blockScratch, vertexRows, normalRows) \
    OP_MD_DIRECT(prim, count, blockScratch, vertexRows, normalRows, MD_LIT | MD_QUAD)
#define OP_MD_DRAW_DIRECT_QUAD_TEX_LIT(prim, count, blockScratch, vertexRows, normalRows) \
    OP_MD_DIRECT(prim, count, blockScratch, vertexRows, normalRows, MD_LIT | MD_QUAD | MD_TEX)

#define OP_MD_DRAW_FOG_TRI_UNTEX(prim, count, blockScratch, vertexRows, fogRows) \
    OP_MD_DIRECT(prim, count, blockScratch, vertexRows, fogRows, MD_FOG)
#define OP_MD_DRAW_FOG_TRI_TEX(prim, count, blockScratch, vertexRows, fogRows) \
    OP_MD_DIRECT(prim, count, blockScratch, vertexRows, fogRows, MD_FOG | MD_TEX)
#define OP_MD_DRAW_FOG_QUAD_UNTEX(prim, count, blockScratch, vertexRows, fogRows) \
    OP_MD_DIRECT(prim, count, blockScratch, vertexRows, fogRows, MD_FOG | MD_QUAD)
#define OP_MD_DRAW_FOG_QUAD_TEX(prim, count, blockScratch, vertexRows, fogRows) \
    OP_MD_DIRECT(prim, count, blockScratch, vertexRows, fogRows, MD_FOG | MD_QUAD | MD_TEX)

#define OP_MD_DRAW_OT_TRI_UNTEX(prim, count, blockScratch, vertexRows) OP_MD_SORTED(prim, count, blockScratch, vertexRows, 0, 0)
#define OP_MD_DRAW_OT_TRI_TEX(prim, count, blockScratch, vertexRows) \
    OP_MD_SORTED(prim, count, blockScratch, vertexRows, 0, MD_TEX)
#define OP_MD_DRAW_OT_QUAD_UNTEX(prim, count, blockScratch, vertexRows) \
    OP_MD_SORTED(prim, count, blockScratch, vertexRows, 0, MD_QUAD)
#define OP_MD_DRAW_OT_QUAD_TEX(prim, count, blockScratch, vertexRows) \
    OP_MD_SORTED(prim, count, blockScratch, vertexRows, 0, MD_QUAD | MD_TEX)
#define OP_MD_DRAW_OT_TRI_UNTEX_LIT(prim, count, blockScratch, vertexRows, normalRows) \
    OP_MD_SORTED(prim, count, blockScratch, vertexRows, normalRows, MD_LIT)
#define OP_MD_DRAW_OT_TRI_TEX_LIT(prim, count, blockScratch, vertexRows, normalRows) \
    OP_MD_SORTED(prim, count, blockScratch, vertexRows, normalRows, MD_LIT | MD_TEX)
#define OP_MD_DRAW_OT_QUAD_UNTEX_LIT(prim, count, blockScratch, vertexRows, normalRows) \
    OP_MD_SORTED(prim, count, blockScratch, vertexRows, normalRows, MD_LIT | MD_QUAD)
#define OP_MD_DRAW_OT_QUAD_TEX_LIT(prim, count, blockScratch, vertexRows, normalRows) \
    OP_MD_SORTED(prim, count, blockScratch, vertexRows, normalRows, MD_LIT | MD_QUAD | MD_TEX)
#define OP_MD_DRAW_OT_FOG_TRI_UNTEX(prim, count, blockScratch, vertexRows, fogRows) \
    OP_MD_SORTED(prim, count, blockScratch, vertexRows, fogRows, MD_FOG)
#define OP_MD_DRAW_OT_FOG_TRI_TEX(prim, count, blockScratch, vertexRows, fogRows) \
    OP_MD_SORTED(prim, count, blockScratch, vertexRows, fogRows, MD_FOG | MD_TEX)
#define OP_MD_DRAW_OT_FOG_QUAD_UNTEX(prim, count, blockScratch, vertexRows, fogRows) \
    OP_MD_SORTED(prim, count, blockScratch, vertexRows, fogRows, MD_FOG | MD_QUAD)
#define OP_MD_DRAW_OT_FOG_QUAD_TEX(prim, count, blockScratch, vertexRows, fogRows) \
    OP_MD_SORTED(prim, count, blockScratch, vertexRows, fogRows, MD_FOG | MD_QUAD | MD_TEX)

#define OP_MD_DRAW_ONE8_TRI_UNTEX(prim, count, blockScratch, vertexRows, normalRows) \
    OP_MD_ONE8(prim, count, blockScratch, vertexRows, normalRows, 0)
#define OP_MD_DRAW_ONE8_TRI_TEX(prim, count, blockScratch, vertexRows, normalRows) \
    OP_MD_ONE8(prim, count, blockScratch, vertexRows, normalRows, MD_TEX)
#define OP_MD_DRAW_ONE8_QUAD_UNTEX(prim, count, blockScratch, vertexRows, normalRows) \
    OP_MD_ONE8(prim, count, blockScratch, vertexRows, normalRows, MD_QUAD)
#define OP_MD_DRAW_ONE8_QUAD_TEX(prim, count, blockScratch, vertexRows, normalRows) \
    OP_MD_ONE8(prim, count, blockScratch, vertexRows, normalRows, MD_QUAD | MD_TEX)
#define OP_MD_DRAW_ONE8_FOG_TRI_UNTEX(prim, count, blockScratch, vertexRows, fogRows) \
    OP_MD_ONE8(prim, count, blockScratch, vertexRows, fogRows, MD_FOG)
#define OP_MD_DRAW_ONE8_FOG_TRI_TEX(prim, count, blockScratch, vertexRows, fogRows) \
    OP_MD_ONE8(prim, count, blockScratch, vertexRows, fogRows, MD_FOG | MD_TEX)
#define OP_MD_DRAW_ONE8_FOG_QUAD_UNTEX(prim, count, blockScratch, vertexRows, fogRows) \
    OP_MD_ONE8(prim, count, blockScratch, vertexRows, fogRows, MD_FOG | MD_QUAD)
#define OP_MD_DRAW_ONE8_FOG_QUAD_TEX(prim, count, blockScratch, vertexRows, fogRows) \
    OP_MD_ONE8(prim, count, blockScratch, vertexRows, fogRows, MD_FOG | MD_QUAD | MD_TEX)

#define OP_MD_DRAW_CLIP_TRI_UNTEX(prim, count, blockScratch, screenRows) OP_MD_CLIPPED(prim, count, blockScratch, screenRows, 0)
#define OP_MD_DRAW_CLIP_TRI_TEX(prim, count, blockScratch, screenRows) \
    OP_MD_CLIPPED(prim, count, blockScratch, screenRows, MD_TEX)
#define OP_MD_DRAW_CLIP_QUAD_UNTEX(prim, count, blockScratch, screenRows) \
    OP_MD_CLIPPED(prim, count, blockScratch, screenRows, MD_QUAD)
#define OP_MD_DRAW_CLIP_QUAD_TEX(prim, count, blockScratch, screenRows) \
    OP_MD_CLIPPED(prim, count, blockScratch, screenRows, MD_QUAD | MD_TEX)

/* Start of the packet of OP_MD_DRAW_ONE8_*: copies the settings and picks the bucket from the depth of the origin of
 * the model */
static inline void OP_MD_INIT_ONE8_OT(void *blockScratch)
{
    ModelRenderScratch *scratch = blockScratch;
    u8 *packet = EE_GET(u8 *, scratch->state.request.packet);
    const Vu0Vec *matrix = EE_GET(void *, scratch->state.request.secondMatrix);

    opMdCopyFromSpr(&MODEL_DRAW(blockScratch)->dma, packet, MD_ONE8_SETTINGS);
    scratch->dmaStart = EE_PUT(packet);
    scratch->primitiveStart = 0;
    scratch->state.request.packet = EE_PUT(packet + MD_ONE8_SETTINGS * MD_QWORD);
    scratch->bucket = EE_PUT((u8 *)opMdBucket(EE_GET(u8 *,scratch->orderingTable),
                                       vu0m_ftoi(matrix[3].f[2] * vu0m_div(1.0f, matrix[3].f[3]) * MD_XYZ_ONE) / MD_BUCKET_DEPTH));
}

/* Links the packet if its last primitive is not empty */
static inline void OP_MD_FLUSH_ONE8_OT(void *blockScratch)
{
    ModelRenderScratch *scratch = blockScratch;

    if ((EE_GET(u8 *, scratch->state.request.packet) - EE_GET(u8 *, scratch->primitiveStart)) / scratch->packetBytes != 0) {
        opMdWaitDma(DMA_FROM_SPR_CHANNEL);
        opMdOne8CloseChain(scratch);
    }
}

/* ---- setup ---- */

/* The EE copies the request in five quadwords, row 0..4. With wider pointers they do not cover it, so the first step
 * copies all of it, up to the members that the scratchpad does not keep. */
#define OP_MD_COPY_REQUEST(dst, src, row) ((row) == 0 ? (void)__builtin_memcpy(dst, src, MODEL_REQUEST_PREFIX) : (void)(src))

/* color / 128 as four floats in $vf31 */
#define OP_MD_UNPACK_COLOR(color) (vu0_regs.vf[31] = vu0m_scalev(opMdBytes(color), 1.0f / MD_COLOR_ONE, 4))
#define OP_MD_STORE_COLOR(blockScratch) vu0m_store(&((ModelRenderScratch *)(blockScratch))->state.shading.color, vu0_regs.vf[31])
#define OP_MD_UNPACK_COLOR_STORE(rgba, blockScratch) (OP_MD_UNPACK_COLOR(rgba), OP_MD_STORE_COLOR(blockScratch))
#define OP_MD_UNPACK_SPECULAR(specularColor, blockScratch) \
    vu0m_store(&((ModelRenderScratch *)(blockScratch))->state.shading.specular, opMdBytes(*(const u32 *)(specularColor)))
#define OP_MD_UNPACK_COLOR_SPECULAR(request, rgba, blockScratch) \
    (OP_MD_UNPACK_COLOR(rgba), OP_MD_STORE_COLOR(blockScratch), OP_MD_UNPACK_SPECULAR(&(request)->specular, blockScratch))
#define OP_MD_UNPACK_PRIM_COLOR(prim, blockScratch) \
    vu0m_store(&((ModelRenderScratch *)(blockScratch))->adTag, opMdBytes(((const u32 *)(prim))[1]))

/* specular of the scratchpad = *specular * (1 - alpha / 128) + fogColor * alpha / 128 */
static inline void OP_MD_INIT_FOG_SPECULAR(const void *specular, s32 alpha, u32 fogColor, void *blockScratch)
{
    float fogPart = (float)alpha * (1.0f / MD_COLOR_ONE);

    vu0m_store(&((ModelRenderScratch *)blockScratch)->state.shading.specular,
               vu0m_addv(vu0m_scalev(opMdBytes(*(const u32 *)specular), 1.0f - fogPart, 4),
                         vu0m_scalev(opMdBytes(fogColor), fogPart, 4), 4));
}

#define OP_MD_LOAD_CLIP_BOUNDS(clipData) \
    (vu0_regs.vf[27] = vu0m_load(&(clipData)->bounds[0]), vu0_regs.vf[28] = vu0m_load(&(clipData)->bounds[1]), \
     vu0_regs.vf[29] = vu0m_load(&(clipData)->bounds[2]))

/* Texture scroll of the request in texels, 16.16, as a part of the texture, 4.12 fixed point. textureSizes has the size for
 * each value of the fields TW and TH of TEX0, which comes from the settings. */
#define TEX0_TW_SHIFT 26
#define TEX0_TH_SHIFT 30
static inline s32 opMdScroll(s32 scroll, s32 size)
{
    return (scroll % (size << 16) >> 4) / size;
}

static inline void OP_MD_OT_UV_SCROLL(void *blockScratch, const u32 *textureSizes, s32 scrollU, s32 scrollV)
{
    s32 *uvScroll = ((ModelRenderScratch *)blockScratch)->state.shading.uvScroll;
    u64 tex0;

    __builtin_memcpy(&tex0, &MODEL_DRAW(blockScratch)->tex0, sizeof(tex0));
    uvScroll[0] = opMdScroll(scrollU, textureSizes[tex0 >> TEX0_TW_SHIFT & 0xF]);
    uvScroll[1] = opMdScroll(scrollV, textureSizes[tex0 >> TEX0_TH_SHIFT & 0xF]);
    uvScroll[2] = uvScroll[3] = 0;
}

/* Sends the settings, the chain of ModelDrawScratch */
#define OP_MD_KICK_STATE(spr) opMdStartGif(&MODEL_DRAW(spr)->dma, opMdWaitDma(DMA_GIF_CHANNEL))
#define OP_MD_ENV_UV_SCROLL_AND_KICK(spr, sizes, u, v) (OP_MD_OT_UV_SCROLL(spr, sizes, u, v), OP_MD_KICK_STATE(spr))
#define OP_MD_UV_SCROLL_AND_KICK_STATE(req, spr) \
    OP_MD_ENV_UV_SCROLL_AND_KICK(spr, g_OpTexSizeTable, (req)->uv.offset.u, (req)->uv.offset.v)

#define OP_MD_WAIT_GIF_DMA() ((void)opMdWaitDma(DMA_GIF_CHANNEL))
#define OP_MD_WAIT_SPR_DMA(dep) ((void)opMdWaitDma(DMA_FROM_SPR_CHANNEL))
#define OP_MD_RESTORE_S012(blockScratch) ((void)0) /* the drawers above use no fixed registers */

/* ---- vertices ---- */

/* Vector number index of a table of rows, or of a packed table of s16[3] */
static inline Vu0Vec opMdPoint(const void *table, int index, int packed)
{
    const s16 *row = (const s16 *)table + index * 3;
    Vu0Vec point;

    if (packed) {
        return vu0m_vec(row[0], row[1], row[2], 1.0f);
    }
    point = vu0m_load((const Vu0Vec *)table + index);
    point.f[3] = 1.0f;
    return point;
}

static inline float opMdLimit(float value, float high, float low)
{
    value = value < high ? value : high;
    return value > low ? value : low;
}

/* scratch->vertices[i] = (x / w, y / w, z / w, 1 / w) of the vertex times request.matrix; (0, 0, 0, 1) if w <= 0.
 * With a secondMatrix the z is the one of that projection; without, it is set to matrix.
 * fogCurves = the rows of g_OpFogParam: scratch->fog[i] = { -, -, colour scale, fog value } from the depth. The flags of the
 * request select one of two curves for each. */
static inline void opMdTransform(const OmdH *omd, OpMdDrawReq *request, ModelRenderScratch *scratch, int packed,
                                 const Vu0Vec *fogCurves)
{
    const void *points = EE_GET(struct T6_LtPt *, request->geometry.points);
    Vu0Vec *vertexRows = (Vu0Vec *)EE_GET(u8 *,scratch->vertices), *fogRows = (Vu0Vec *)EE_GET(u8 *,scratch->fog);
    const Vu0Vec *depthMatrix = EE_GET(void *, request->secondMatrix);
    Vu0Vec matrix[4], depthProjection[4], valueCurve, scaleCurve;
    int i;

    vu0m_load4(matrix, EE_GET(void *, request->matrix));
    if (depthMatrix != 0) {
        vu0m_load4(depthProjection, depthMatrix);
    } else {
        request->secondMatrix = request->matrix;
    }
    if (fogCurves != 0) {
        valueCurve = vu0m_load(&fogCurves[request->flags & MODEL_REQ_FOG_VALUE ? 1 : 3]);
        scaleCurve = vu0m_load(&fogCurves[request->flags & MODEL_REQ_FOG_SCALE ? 2 : 4]);
    }
    for (i = 0; i < (u16)omd->vc; i++) {
        Vu0Vec point = opMdPoint(points, i, packed);
        Vu0Vec projected = vu0m_xform(matrix, point.f[0], point.f[1], point.f[2], point.f[3]), screen;

        if (!(projected.f[3] > 0.0f)) {
            vu0m_unit_w(&vertexRows[i]);
            continue;
        }
        screen = vu0m_scalev(projected, vu0m_div(1.0f, projected.f[3]), 3);
        screen.f[3] = vu0m_div(1.0f, projected.f[3]);
        if (depthMatrix != 0) {
            Vu0Vec depthPoint = vu0m_xform(depthProjection, point.f[0], point.f[1], point.f[2], point.f[3]);

            screen.f[2] = vu0m_clamp(depthPoint.f[2] * vu0m_div(1.0f, depthPoint.f[3]));
        }
        vu0m_store(&vertexRows[i], screen);
        if (fogCurves != 0) {
            fogRows[i].f[2] = opMdLimit(projected.f[3] * scaleCurve.f[0] + scaleCurve.f[2], scaleCurve.f[3], 0.0f) *
                              (1.0f / MD_COLOR_ONE);
            fogRows[i].f[3] = opMdLimit(projected.f[3] * valueCurve.f[0] + valueCurve.f[3], valueCurve.f[3], valueCurve.f[1]);
        }
    }
}
#define OP_MD_TRANSFORM_VERTS_DUAL(omd, request, blockScratch) \
    opMdTransform(omd, (OpMdDrawReq *)(request), (ModelRenderScratch *)(blockScratch), 0, 0)
#define OP_MD_TRANSFORM_VERTS_S16_DUAL(omd, request, blockScratch) \
    opMdTransform(omd, (OpMdDrawReq *)(request), (ModelRenderScratch *)(blockScratch), 1, 0)
#define OP_MD_TRANSFORM_VERTS_S16(omd, request, blockScratch) OP_MD_TRANSFORM_VERTS_S16_DUAL(omd, request, blockScratch)
#define OP_MD_TRANSFORM_VERTS_S16_FOG(omd, request, blockScratch, fogParam) \
    opMdTransform(omd, (OpMdDrawReq *)(request), (ModelRenderScratch *)(blockScratch), 1, (const Vu0Vec *)(fogParam))

/* The same for the wide vertices of OP_MD_DRAW_TRI_*: a second row with the fog value, 28.4, in its last word */
static inline void opMdTransformWide(const OmdH *omd, OpMdDrawReq *request, ModelRenderScratch *scratch)
{
    extern u8 g_OpFogParamScale[];
    struct { Vu0Vec screen, fog; } *out = (void *)EE_GET(u8 *, scratch->vertices);
    Vu0Vec matrix[4], fogCurve = vu0m_load(g_OpFogParamScale);
    int i;

    vu0m_load4(matrix, EE_GET(void *, request->matrix));
    request->secondMatrix = request->matrix;
    for (i = 0; i < (u16)omd->vc; i++) {
        Vu0Vec point = opMdPoint(EE_GET(struct T6_LtPt *,request->geometry.points), i, 0);
        Vu0Vec projected = vu0m_xform(matrix, point.f[0], point.f[1], point.f[2], point.f[3]), screen;

        if (!(projected.f[3] > 0.0f)) {
            vu0m_unit_w(&out[i].screen);
            continue;
        }
        out[i].fog.i[3] = vu0m_ftoi(opMdLimit(projected.f[3] * fogCurve.f[0] + fogCurve.f[3], fogCurve.f[3], fogCurve.f[1]) *
                                  MD_XYZ_ONE);
        screen = vu0m_scalev(projected, vu0m_div(1.0f, projected.f[3]), 3);
        screen.f[3] = vu0m_div(1.0f, projected.f[3]);
        out[i].screen = screen;
    }
}
#define OP_MD_TRANSFORM_VERTS_CHARA(omd, request, blockScratch) \
    opMdTransformWide(omd, (OpMdDrawReq *)(request), (ModelRenderScratch *)(blockScratch))

/* One vertex for the clipping drawers: raw = the vertex, clip = in clip space, screen = projected with an offset on z,
 * or (0, 0, 0, 1) if w <= 0. $vf24-$vf27 = the projection, $vf20-$vf23 = clip matrix, $vf19.x = the offset. */
#define OP_MD_LOAD_CLIP_MTX(projection, clipMatrix, zOffset) \
    (vu0m_load4(&vu0_regs.vf[24], projection), vu0m_load4(&vu0_regs.vf[20], clipMatrix), \
     vu0_regs.vf[19].f[0] = VU0M_RAW(zOffset))
static inline void opMdTransformClip(Vu0Vec point, void *screenRow, void *rawRow, void *clipRow)
{
    Vu0Vec projected = vu0m_xform(&vu0_regs.vf[24], point.f[0], point.f[1], point.f[2], point.f[3]), screen;

    vu0m_store(rawRow, point);
    vu0m_store(clipRow, vu0m_xform(&vu0_regs.vf[20], point.f[0], point.f[1], point.f[2], point.f[3]));
    if (!(projected.f[3] > 0.0f)) {
        vu0m_unit_w(screenRow);
        return;
    }
    screen = vu0m_scalev(projected, vu0m_div(1.0f, projected.f[3]), 3);
    screen.f[2] += vu0_regs.vf[19].f[0];
    screen.f[3] = vu0m_div(1.0f, projected.f[3]);
    vu0m_store(screenRow, screen);
}
#define OP_MD_TRANSFORM_CLIP_VERT_F32(vertex, screenRow, rawRow, clipRow) \
    opMdTransformClip(vu0m_load(vertex), screenRow, rawRow, clipRow)
#define OP_MD_TRANSFORM_CLIP_VERT_S16(vertex, screenRow, rawRow, clipRow) \
    opMdTransformClip(opMdPoint(vertex, 0, 1), screenRow, rawRow, clipRow)

/* ---- lights ---- */

/* max(colours * max(directions * normal, 0), 0) for four lights: directions in $vf20-$vf23, colours in $vf24-$vf27 */
static inline Vu0Vec opMdLight(const Vu0Vec *direction, const Vu0Vec *color, Vu0Vec normal)
{
    Vu0Vec strength = vu0m_clampv(vu0m_xform(direction, normal.f[0], normal.f[1], normal.f[2], 1.0f), 0.0f, VU0_FLT_MAX, 4);

    return vu0m_clampv(vu0m_xform(color, strength.f[0], strength.f[1], strength.f[2], strength.f[3]), 0.0f, VU0_FLT_MAX, 4);
}
#define OP_MD_LOAD_LIGHT_MATRICES(directions, request) \
    (vu0m_load4(&vu0_regs.vf[20], directions), vu0m_load4(&vu0_regs.vf[24], EE_GET(struct Vec4 *, ((const OpMdDrawReq *)(request))->lightColors)))
#define OP_MD_LIGHT_NORMAL_S16(normal, normalRow) \
    vu0m_store(normalRow, opMdLight(&vu0_regs.vf[20], &vu0_regs.vf[24], \
                                    vu0m_scalev(opMdPoint(normal, 0, 1), 1.0f / MD_NORMAL_ONE, 3)))

/* Vertices and four point lights of a model with a list of normals per vertex (OMD_NORMAL_INDEX). Behind the omd->nc source
 * normal numbers at omd->vna stands a list per vertex: count, normal indices. A vertex without normals is skipped. The offset vna
 * counts from behind the first quadword of the header. */
static inline void opMdTransformAndLight(const OpMdDrawReq *request, const OmdH *omd, int vertexCount, Vu0Vec *normalRows,
                                         Vu0Vec *vertexRows)
{
    const u16 *source = (const u16 *)((const u8 *)omd + omd->vna + MD_QWORD), *list = source + omd->nc;
    const Vu0Vec *points = (const Vu0Vec *)EE_GET(struct Vec4 *,request->geometry.points), *normals = (const Vu0Vec *)EE_GET(struct Vec4 *,request->geometry.normals);
    Vu0Vec projection[4], lightColors[4], lightPositions[4], local[4], axis[3];
    int vertex, light, row;

    vu0m_load4(projection, EE_GET(void *, request->matrix));
    vu0m_load4(lightColors, EE_GET(struct Vec4 *, request->lightColors));
    vu0m_load4(lightPositions, EE_GET(struct Vec4 *, request->lightPositions));
    vu0m_load4(local, EE_GET(void *, request->localMatrix));
    for (row = 0; row < 3; row++) {
        axis[row] = vu0m_normalizev(local[row]);
    }
    for (vertex = 0; vertex < vertexCount; vertex++) {
        int normalCount = *list++;
        Vu0Vec point, screen, direction[4];

        if (normalCount == 0) {
            continue;
        }
        vu0m_apply(&point, local, &points[vertex]);
        for (light = 0; light < 4; light++) {
            Vu0Vec toLight = vu0m_subv(lightPositions[light], point, 3);

            toLight = vu0m_scalev(vu0m_scalev(toLight, lightPositions[light].f[3], 3),
                                  vu0m_div(1.0f, vu0m_dot3v(toLight, toLight)), 3);
            for (row = 0; row < 3; row++) {
                direction[row].f[light] = vu0m_dot3v(toLight, axis[row]);
            }
            direction[3].f[light] = 0.0f;
        }
        vu0m_apply(&point, projection, &points[vertex]);
        screen = vu0m_scalev(point, vu0m_div(1.0f, point.f[3]), 3);
        screen.f[3] = vu0m_div(1.0f, point.f[3]);
        vu0m_store(&vertexRows[vertex], screen);
        for (; normalCount > 0; normalCount--) {
            int index = *list++;

            vu0m_store(&normalRows[index], opMdLight(direction, lightColors, vu0m_load(&normals[source[index]])));
        }
    }
}
#define OP_MD_TRANSFORM_POINT_LIGHT(request, omd, vertexCount, normalRows, vertexRows) \
    opMdTransformAndLight(request, omd, vertexCount, (Vu0Vec *)(normalRows), (Vu0Vec *)(vertexRows))

#endif
