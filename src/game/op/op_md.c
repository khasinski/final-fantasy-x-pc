/* tu_331 0x2b6b50-0x2cec08: medium; ~op (config/tu_map.tsv) */
/* Draws the 3D models and sprite shapes of the effects. The first part changes texture addresses in models. Used by the
 * effect scripts, particles, Sphere Grid and overlays.
 *
 * The path of a model (OmdH: vertices, normals and groups of faces) through this file:
 * 1. A caller fills an OpMdDrawReq: matrices, colours, lights, a work buffer, and packet, where free memory for packets
 *    begins. op1_md_draw picks a renderer by its flags; many callers name one themselves.
 *      op_md_path3, _path3_fog, _path3_clip   to the GS at once, the faces in the order of the model
 *      op_md_prim_ot, _prim_ot_fog            into the ordering table, every face at its own depth
 *      op_md_one8, _one8_fog                  into the ordering table, the whole model at the depth of its origin
 *      op_md_chara_path3                      a part of a character model (MDC), with the light of the scene and fog
 *      op_md_ref_nolight                      the reflection map in place of the textures
 *      op_md_draw_zbuf                        every vertex at one given depth
 * 2. The renderer takes a block from the scratchpad stack (g_OpScratchStack) and copies the request into it.
 * 3. A VU0 block projects all vertices into rows of 16 bytes (op_md_chara_path3: 32, with the fog) in the work buffer.
 *    secondMatrix, if there is one, only gives the depth. Behind them stand rows for the normals, lit once each, or for the fog.
 * 4. The settings are written as A+D pairs: ALPHA, ZBUF, CLAMP, for the ordering table also TEST, and for each group TEX0. Only
 *    ALPHA, CLAMP and TEX0 go into the packets of op_md_prim_ot and op_md_prim_ot_fog; their TEST and ZBUF reach no packet.
 * 5. A switch goes over the groups up to OMD_PRIM_END. Every type of group has its own VU0 block (op_md_vu0.h):
 *      G3, GT3, G4, GT4    triangles and quads, T with a texture
 *      ... with L          faces that name a normal per corner, to be lit
 *      0x10, 0x20, 0x22    triangles with a longer group header
 *    The block drops the faces outside of the view, with MODEL_REQ_CULL_BACK also those that show their back, and builds
 *    up to eight others at a time (the clipping one has another limit) in one of two buffers in the scratchpad, while the
 *    DMA empties the other.
 *
 * The block in the scratchpad (ModelRenderScratch in op_md_scratch.h):
 *   0x100  the settings, with a DMA tag and a GIF tag in front of them
 *   0x180  the ordering table; 0x1E0 faces drawn; 0x1F0 GIF tag of the current group
 *   0x200  two matrices for clipping; op_md_prim_ot has the buckets of its eight faces at 0x240
 *   0x300  the copy of the request; from 0x350 on the colour, texture scroll and specular colour for the blocks
 *   0x390  the addresses of the rows; 0x3D0 $s2 to $s0 while a block uses them
 *   0x400  op_md_ref_nolight, op_md_draw_zbuf: their own data; op_md_path3_clip: the corners of a face while it is cut
 *   0x800  the two buffers, 0x800 bytes each over PATH3, 0x1000 for the ordering table
 *
 * How the packets are linked: over PATH3 not at all, each buffer is a chain of one tag for the GIF channel. For the
 * ordering table the channel from the scratchpad copies the buffer to request.packet, which moves on. A bucket is a DMA tag
 * that leads to the next bucket, and the address of its last packet. A new packet goes behind the last one and leads to
 * the next bucket, so equal depths are drawn in the order of the calls. The bucket is the depth / MD_BUCKET_DEPTH, that of a
 * face the mean of its corners. op_md_one8 links one long packet; a block that has passed 0xF0000 bytes closes it and begins another.
 */
#include "common.h"
#include "ffx/op_debug.h"
#include "ffx/gs_regs.h"
#include "ffx/gs_prim.h"
#include "ffx/gs_values.h"
#include "ffx/disc_ptr.h"
#include "ffx/dma_channel.h"
#include "ffx/gs_env.h"
#include "ffx/menu_to_ext.h" /* SCE_GIF_SET_TAG, SCE_GS_SET_* */
#include "ffx/model_draw.h"
#include "ffx/oef2.h"
#include "vu0.h"
#include "ffx/op_trail.h"
#include "ffx/op_packed_resource.h"
#include "ffx/particle_slot.h"
#include "ffx/platform_cd.h"
#include "op_vu0.h"
#include "op_md_scratch.h"
#ifdef FFX_TARGET_INTL
#include "op_deferred.h"
#endif
#include "ffx/host_hooks.h"

extern s32 g_OpMdPrimSizeTable[];

enum {
    MODEL_ROW_BYTES = 16, /* one vertex, normal or fog value in the work buffer */
    S16_VECTOR_BYTES = 3 * 2 /* one vertex or normal of a model with s16 */
};
/* Bytes of scratchpad for one drawer. The ordering table paths collect larger packets. */
#define MODEL_SCRATCH_SIZE 0x1800
#define MODEL_SCRATCH_SIZE_OT 0x2800
#define SHAPE_SCRATCH_SIZE 0x1800

#define MODEL_CLEAR_COUNTERS(spr) MMI_SQ_ZERO(0x1E0, spr) /* the quadword of triangles and quads */

/* PRIM register: the primitives of the models */
enum {
    MODEL_TRIANGLE = GS_PRIM_TRIANGLE | GS_PRIM_GOURAUD | GS_PRIM_BLEND,
    MODEL_QUAD = GS_PRIM_TRIANGLE_STRIP | GS_PRIM_GOURAUD | GS_PRIM_BLEND,
    MODEL_CLIPPED = GS_PRIM_TRIANGLE_FAN | GS_PRIM_GOURAUD | GS_PRIM_BLEND
};

/* GIF tags: one primitive of nreg registers, the vertices of a primitive (the block fills in their number), and nreg
 * register writes in A+D form */
#define MODEL_PRIM_TAG(prim, nreg) SCE_GIF_SET_TAG(1, 1, 1, prim, 0, nreg)
#define MODEL_VERTEX_TAG(prim, nreg) SCE_GIF_SET_TAG(0, 1, 1, prim, 0, nreg)
#define MODEL_AD_TAG(nreg) SCE_GIF_SET_TAG(1, 1, 0, 0, 0, nreg)

/* The low nibble names the first GIF register. Textured corners add ST. */
#define MODEL_REGS_VERTEX GIF_REGS2(GIF_REG_RGBAQ, GIF_REG_XYZF2)
#define MODEL_REGS_TRI (MODEL_REGS_VERTEX | (MODEL_REGS_VERTEX << 8) | (MODEL_REGS_VERTEX << 16))
#define MODEL_REGS_QUAD (MODEL_REGS_TRI | (MODEL_REGS_VERTEX << 24))
#define MODEL_REGS_SPRITE GIF_REGS3(GIF_REG_RGBAQ, GIF_REG_XYZF2, GIF_REG_XYZF2)
#define MODEL_REGS_TEX_VERTEX GIF_REGS3(GIF_REG_ST, GIF_REG_RGBAQ, GIF_REG_XYZF2)
#define MODEL_REGS_TEX_TRI GIF_REGS_TRIANGLE(GIF_REG_ST, GIF_REG_RGBAQ, GIF_REG_XYZF2)
#define MODEL_REGS_TEX_QUAD (MODEL_REGS_TEX_TRI | (MODEL_REGS_TEX_VERTEX << 36))
#define MODEL_REGS_AFTER_AD(n, list) ((list) << (4 * (n)) | GIF_REGS_AD(n)) /* n A+D writes in front of the vertices */

/* TEX0 in two words: the texture base at bit 0 of the first, the palette base at bit 5 of the second */
#define TEX0_BASE_MASK 0x3FFF
#define TEX0_CBP_SHIFT 5
#define TEX0_CBP_SHIFT64 (32 + TEX0_CBP_SHIFT) /* in the whole register */
#define TEX0_CBP_MASK (TEX0_BASE_MASK << TEX0_CBP_SHIFT)

/* Values of a request for a model without settings of its own, with MODEL_COLOR_NEUTRAL */
#define MODEL_ALPHA_BY_SOURCE SCE_GS_SET_ALPHA(0, 2, 0, 2, 0) /* ALPHA: the colour times its alpha, without the frame */
#define MODEL_SPECULAR_HALF 0x40404040

/* The packets of a model in the ordering table begin at a multiple of 64 bytes, those of its faces follow without a gap. In
 * each the GIF tag of the face and nreg registers stand behind the DMA tag. */
#define OT_PACKET_ALIGN 0x40
#define OT_PACKET_START(address) \
    ((u8 *)(((uptr)(address) + (OT_PACKET_ALIGN - 1)) & (EE_ADDRESS_MASK & ~(uptr)(OT_PACKET_ALIGN - 1))))
#define OT_PACKET_TAG(nreg) DMA_TAG_NEXT(1 + (nreg))

#define GS_ZBUF_ZMSK (1ULL << 32) /* do not write the depth */
#define GS_CLAMP_REPEAT 0ULL
#define GS_CLAMP_EDGE SCE_GS_SET_CLAMP(1, 1, 0, 0, 0, 0) /* clamp s and t */
#define GS_TEST_ALPHA_ONLY SCE_GS_SET_TEST(1, 6, 0, 0, 0, 0, 1, 1) /* pass every alpha above 0 at any depth */

/* Points and normals of the request: the tables it brings, or those of the model where it has none. pointTable is read
 * by the caller, in op_md_one8 and op_md_one8_fog before the packet address is aligned. */
#define OP_MD_RESOLVE_GEOMETRY(req, model, pointTable) { \
    void *points_; \
    void *normals_; \
    void *normalTable; \
    if ((pointTable) == 0) { \
        points_ = (u8 *)(model) + (model)->va; \
    } else { \
        points_ = (pointTable); \
    } \
    normalTable = EE_GET(void *, (req)->geometry.normals); \
    if (normalTable == 0) { \
        normals_ = (u8 *)(model) + (model)->na; \
    } else { \
        normals_ = normalTable; \
    } \
    (req)->geometry.points = EE_PUT(points_); \
    (req)->geometry.normals = EE_PUT(normals_); \
}

/* The group behind prim: a header, then prim->pc records whose size depends on the type */
static inline OmdPrimH *omdNextPrim(OmdPrimH *prim, u8 type)
{
    return (OmdPrimH *)((u8 *)prim + g_OpMdPrimSizeTable[type & OMD_PRIM_TYPE_MASK] * prim->pc) + 1;
}

/* Size of a model in bytes, rounded up to 16: the groups up to the end mark, then the s16 vertices and normals behind it.
 * 0 for the models with a longer group header. */
s32 op_md_size_get(void *model)
{
    OmdH *hdr = model;
    OmdPrimH *group = hdr->prim;

    while (1) {
        s32 size;
        s32 type; /* DEBT(FAKE): then the size of one record of the type; with a variable for it 6 instructions off, omdNextPrim 10 */

        switch (group->ptype & 0xF0) {
        case MDC_TRIANGLE_GROUP:
        case OMD_EXTENDED_G3:
            return 0;
        case OMD_PRIM_END & 0xF0:
            group++;
            size = (u8 *)group - (u8 *)hdr;
            size += hdr->vc * S16_VECTOR_BYTES;
            size += hdr->nc * S16_VECTOR_BYTES;
            return (size + 0xF) & 0x7FFFFFF0;
        }
        type = (u8)group->ptype & OMD_PRIM_TYPE_MASK;
        type = g_OpMdPrimSizeTable[type];
        group = (OmdPrimH *)(type * group->pc + (u8 *)group);
        group++;
    }
}

extern char g_OpMdCopyZeroSizeErrMsg[];
extern void func_002EA328(s32 status) __attribute__((noreturn));

/* Copies a whole model. Stops the game if its size is unknown. */
void op_md_copy(u_long128 *src, u_long128 *dst)
{
    s32 n = op_md_size_get(src);
    u_long128 *s;
    u_long128 *d;

    if (n == 0) {
        DebugPrintf(g_OpMdCopyZeroSizeErrMsg);
        func_002EA328(1);
    }
    s = src;
    d = dst;
    for (n /= 16; n > 0; n--) {
        *d++ = *s++;
    }
}

/* Moves the textures of a model that lie between the addresses first and last: the lowest texture base of the model goes
 * to the one in tex0, the lowest palette base likewise, and the distances between the textures stay.
 * DEBT(FAKE): OP_TEX0_BASES takes the two bases out of tex0 in asm */
OpTex0Result op_md_tex0_change_limit(OmdH *model, u64 tex0, s32 first, s32 last)
{
    u16 firstTbp = first;
    u16 lastTbp = last;
    OmdPrimH *group;
    OmdPrimH *firstGroup;
    int tbp;
    int cbp;
    s16 base;
#ifdef FFX_TARGET_INTL
    int minTbp EE_ONLY();
    int minCbp EE_ONLY();
    u64 origTex0 = 0;
#else
    s16 minTbp;
    s16 minCbp;
#endif
    s32 recordSize; /* DEBT(FAKE): the step of omdNextPrim in two parts; the call 9 instructions off in either loop, a size in each loop 8 */

    OP_TEX0_BASES(tbp, cbp, tex0);
    /* the lowest bases, as distances from the ones in tex0 */
    group = model->prim;
    firstGroup = group;
    minCbp = TEX0_BASE_MASK;
    minTbp = TEX0_BASE_MASK;
    while (1) {
        u8 type = (u8)group->ptype;

        /* DEBT(FAKE): the end of the loop in the else; while (group->ptype != OMD_PRIM_END) 30 instructions off */
        if (group->ptype != OMD_PRIM_END) {
            if (type & OMD_PRIM_TEXTURED) {
                base = group->tex0.halves[0] & TEX0_BASE_MASK;
                base -= tbp;
                if (base < minTbp) {
                    minTbp = base;
                }
                base = (group->tex0.words[1] >> TEX0_CBP_SHIFT) & TEX0_BASE_MASK;
                base -= cbp;
                if (base < minCbp) {
                    minCbp = base;
                }
            }
            recordSize = g_OpMdPrimSizeTable[type & OMD_PRIM_TYPE_MASK];
            group = (OmdPrimH *)(recordSize * group->pc + (u8 *)group);
            group++;
        } else {
            break;
        }
    }

    /* take the distances off the textures between firstTbp and lastTbp */
    group = firstGroup;
    while (1) {
        u8 type = (u8)group->ptype;

        if (group->ptype == OMD_PRIM_END) {
#ifdef FFX_TARGET_INTL
            return origTex0;
#else
            return;
#endif
        }
        if (type & OMD_PRIM_TEXTURED) {
#ifdef FFX_TARGET_INTL
            if (origTex0 == 0) {
                origTex0 = ((u64)group->tex0.words[1] << 32) | group->tex0.words[0];
            }
#endif
            base = group->tex0.halves[0] & TEX0_BASE_MASK;
            if (base >= firstTbp && base <= lastTbp) {
                base -= minTbp;
                if (base < 0) {
                    base = 0;
                }
                group->tex0.words[0] = (group->tex0.words[0] & ~TEX0_BASE_MASK) | base;
                base = (group->tex0.words[1] >> TEX0_CBP_SHIFT) & TEX0_BASE_MASK;
                base -= minCbp;
                if (base < 0) {
                    base = 0;
                }
                group->tex0.words[1] = (group->tex0.words[1] & ~TEX0_CBP_MASK) | (base << TEX0_CBP_SHIFT);
            }
        }
        recordSize = g_OpMdPrimSizeTable[type & OMD_PRIM_TYPE_MASK];
        group = (OmdPrimH *)(recordSize * group->pc + (u8 *)group);
        group++;
    }
}

/* The same for all textures of the model. */
OpTex0Result op_md_tex0_change(OmdH *model, u64 tex0) {
    return op_md_tex0_change_limit(model, tex0, 0, TEX0_BASE_MASK + 1);
}

/* op_md_tex0_change with the two bases as numbers instead of a TEX0. */
OpTex0Result op_md_tex0_change_tbp_cbp(OmdH *model, u16 tbp, u16 cbp) {
    u64 tex0;

    OP_TEX0_FROM_BASES(tex0, tbp, cbp);
    return op_md_tex0_change(model, tex0);
}

/* The same for the textures between firstTbp and lastTbp. */
void op_md_tex0_change_limit_tbp_cbp(OmdH *model, u16 tbp, u16 cbp, u16 firstTbp, u16 lastTbp) {
    u64 tex0;

    OP_TEX0_FROM_BASES(tex0, tbp, cbp);
    op_md_tex0_change_limit(model, tex0, firstTbp, lastTbp);
}

/* Gives every group of the model the same TEX0. */
void op_md_tex0_reset(void *model, u64 tex0)
{
    OmdPrimH *group = ((OmdH *)model)->prim;

    while (1) {
        u8 type EE_ONLY();
        u32 highWord;
        if (group->ptype == OMD_PRIM_END) {
            return;
        }
        type = (u8)group->ptype;
        /* DEBT(FAKE): the two words of tex0 are stored in asm; in C gcc splits them once, in front of the loop */
        OP_STORE_TEX0(group, tex0, highWord);
        group = omdNextPrim(group, type);
    }
}

/* Replaces one texture base and one palette base by another in all textured groups. */
void op_md_tex0_remap(void *model, u16 oldTbp, u16 oldCbp, u16 newTbp, u16 newCbp)
{
    u32 word;
    u32 base;
    u32 type;
    OmdPrimH *group;
    u32 oldCbpBits = oldCbp << TEX0_CBP_SHIFT;
    u32 newCbpBits = newCbp << TEX0_CBP_SHIFT;

    group = ((OmdH *)model)->prim;
    while (1) {
        if (group->ptype == OMD_PRIM_END) {
            return;
        }
        type = (u8)group->ptype & OMD_PRIM_TYPE_MASK;
        if (type & OMD_PRIM_TEXTURED) {
            word = group->tex0.words[0];
            base = word & TEX0_BASE_MASK;
            if (base == oldTbp) {
                group->tex0.words[0] = (word & ~TEX0_BASE_MASK) | newTbp;
            }
            word = group->tex0.words[1];
            base = word & TEX0_CBP_MASK;
            if (base == oldCbpBits) {
                group->tex0.words[1] = (word & ~TEX0_CBP_MASK) | newCbpBits;
            }
        }
        group = omdNextPrim(group, type);
    }
}

/* Not 0 would make the drawers leave the model out. Always 0 in this version. */
s32 op_md_packet_size_check(OmdH *model, u8 *packet, int count) {
    return 0;
}

void op_md_vn_index_sub(MdcTriangle *triangle, MdcVertexNormals *work);

/* Writes a list of the normals of each vertex to out: how many different ones its triangles use, then their indices. work
 * holds one fixed list per vertex. Returns the next free address behind the lists. */
sptr op_md_vn_index(OmdH *model, MdcNormalIndex *out, MdcVertexNormals *work)
{
    int i;
    MdcTriangleGroup *group;
    MdcTriangle *triangle;
    u16 *dst;
    u16 *src;
    s16 n;

    model->vna = (u8 *)out - (u8 *)model;
    model->flag |= OMD_NORMAL_INDEX;
    src = (u16 *)work;
    for (i = 0; i < model->vc; i++, src += sizeof(*work) / sizeof(*src)) {
        *src = 0;
    }
    group = mdcTriangleGroups(model);
    while (group->type != -1) {
        triangle = group->triangles;
        for (i = 0; i < group->count; i++, triangle++) {
            op_md_vn_index_sub(triangle, work);
        }
        group = (MdcTriangleGroup *)triangle;
    }
    /* DEBT(FAKE): the count through the pointer of the lists; as member 39 instructions off */
    dst = &out->normalCount;
    *dst = model->nc;
    dst = out->lists;
    for (i = 0; i < model->vc; i++) {
        /* DEBT(CAST): &work[i] with the terms of the sum the other way round; written so 1 instruction off */
        src = (u16 *)(i * (int)sizeof(*work) + (uptr)work);
        n = *src++;
        *dst++ = n;
        for (; n > 0; n--) {
            *dst++ = *src++;
        }
    }
    return ((sptr)dst + 0xF) & (EE_ADDRESS_MASK & ~(uptr)0xF);
}

/* Adds the normals of one triangle to the lists of its three vertices. */
void op_md_vn_index_sub(MdcTriangle *triangle, MdcVertexNormals *work)
{
    MdcVertexNormals *list;
    s16 n;
    s16 *p;
    int i;

    /* a normal that is in the list already is not added again */
#define ADD_NORMAL(corner) \
    i = 0; \
    list = &work[(u16)triangle->vertex[corner]]; \
    n = list->count; \
    p = list->indices; \
    for (; i < n; i++, p++) { \
        if (*p == triangle->normal[corner]) goto next##corner; /* goto: normal already listed: skip the append */ \
    } \
    *p = triangle->normal[corner]; \
    list->count = n + 1; \
next##corner:
    ADD_NORMAL(0);
    ADD_NORMAL(1);
    ADD_NORMAL(2);
#undef ADD_NORMAL
}

/* Reads the three lights of the scene and the ambient light in the form the model drawers want: directions turned round,
 * w = 1, and the ambient colour as RGBA8. */
void op_ffxlight_to_omdlight(ModelLightTable *colors, ModelLightTable *directions, u32 *ambient)
{
    V2Vec4 color;
    u32 packed;

    Sg_LightGetDir(0, &directions->vectors[0]);
    Sg_LightGetDir(1, &directions->vectors[1]);
    Sg_LightGetDir(2, &directions->vectors[2]);
    MMI_SQ_ZERO(0x30, directions);
    op_light_flip_directions(directions);
    Sg_LightGetColor(0, &colors->vectors[0]);
    Sg_LightGetColor(1, &colors->vectors[1]);
    Sg_LightGetColor(2, &colors->vectors[2]);
    MMI_SQ_ZERO(0x30, colors);
    EE_PROTO(int (*)(int, void *), Sg_LightGetColor)(3, color.f);
    OP_LIGHT_COLOR_RGBA(packed, color.f);
    *ambient = packed;
}

/* ambient light colour packed to RGBA8, with alpha 0 */
u32 op_ffxambient_to_omdambient(void)
{
    V2Vec4 color;
    u32 packed;

    EE_PROTO(int (*)(int, void *), Sg_LightGetColor)(3, color.f);
    OP_LIGHT_COLOR_RGB(packed, color.f);
    return packed;
}

/* Address of the model of entry index, or 0 if it has none. A table above 0xFFFFF is an address and so are its
 * entries, before the relocation both are offsets from the resource. */
void *op_oef2_entry_link(HeapCfg *resource, int index)
{
    T6_LtRes *entry;
    OmdH *shape;

    if (resource->res > 0xFFFFF) {
        entry = DISC_PTR(T6_LtRes, resource->res) + index;
        shape = DISC_PTR(OmdH, entry->shape);
        if ((void *)shape == (void *)resource) {
            shape = 0;
        }
        return shape;
    }

    /* not relocated: both words are offsets from the resource */
    entry = (T6_LtRes *)((u8 *)resource + resource->res) + index;
    if (entry->shape == 0) {
        return 0;
    }
    return (u8 *)resource + entry->shape;
}

/* Prepares the scratchpad block at spr for one model: copies the request, resolves the vertex and normal tables, splits
 * the work buffer, and writes the constant part of the register packet at 0x100. Returns the copy of the request. */
OpMdDrawReq *op_md_spr_init(OmdH *omd, OpMdDrawReq *req, void *spr)
{
    ModelRenderScratch *scratch = MODEL_RENDER(spr);
    ModelCompactDraw *draw = MODEL_COMPACT(spr);
    OpMdDrawReq *copy = &scratch->state.request;
    u8 *work;

    __builtin_memcpy(copy, req, MODEL_REQUEST_PREFIX);
    vu0m_zero(&scratch->triangles, 16);
    if (copy->geometry.points == 0) {
        copy->geometry.points = EE_PUT((u8 *)omd + omd->va);
    }
    if (copy->geometry.normals == 0) {
        copy->geometry.normals = EE_PUT((u8 *)omd + omd->na);
    }
    work = EE_GET(void *, copy->workBuffer);
    scratch->vertices = EE_PUT(work);
    scratch->normals = EE_PUT(work + omd->vc * 16);
    scratch->fog = EE_PUT(EE_GET(u8 *, scratch->normals) + omd->nc * 16);

    draw->head.dma.tag = DMA_TAG_END(5);
    draw->head.dma.upper = 0;
    draw->head.gif.tag = MODEL_AD_TAG(4);
    draw->head.gif.registers = GIF_REGS_AD(8);
    draw->head.tex0.reg = GS_REG_TEX0_1;
    if (copy->alphaBlend != 0) {
        draw->head.blend.alpha = MODEL_ALPHA(copy);
        draw->head.blend.fix = MODEL_ALPHA_FIX(copy);
    } else {
        draw->head.blend.alpha = omd->blend.bytes.alpha;
        draw->head.blend.fix = omd->blend.bytes.alphafix;
    }
    draw->head.blend.reg = GS_REG_ALPHA_1;
    draw->zbuf = copy->flags & MODEL_REQ_MODEL_ZBUF ? g_OpMdGsEnvPacket.zbuf.quad : g_GsEnvInitPacket.zbuf.quad;
    if (omd->flag & OMD_REGION_CLAMP) { /* clamp to the region of the request */
        draw->clamp.data = SCE_GS_SET_CLAMP(2, 2, (u16)req->left, (u16)req->right, (u16)req->top, (u16)req->bottom);
    } else {
        draw->clamp.data = omd->flag & OMD_TEXTURE_REPEAT ? GS_CLAMP_REPEAT : GS_CLAMP_EDGE;
    }
    draw->clamp.reg = GS_REG_CLAMP_1;
    return copy;
}

extern float g_OpMdEtcLightAngle0;
extern float g_OpMdEtcLightVec0[4];
extern float g_OpMdEtcLightAngle1;
extern float g_OpMdEtcLightVec1[4];
extern float g_OpMdEtcLightAngle2;
extern float g_OpMdEtcLightVec2[4];
extern float g_OpMdEtcLightAngle3;
extern float g_OpMdEtcLightVec3[4];
extern float g_OpMdEtcLightPositions[16];
extern u8 g_OpMdEtcPacket[];
extern u_long128 g_OpMdEtcLightMarkerColors[];
extern Vec4 g_OpMdEtcLightColors[4];

enum { MODEL_TEST_ALPHA = 0x88 }; /* (Cs - 0) * As + 0 */
#define ETC_LIGHT_RADIANS(a) ((a) * 3.1415920257568359375f * 0.00048828125f)

/* a square on the screen where a light stands */
typedef struct {
    u_long128 color;
    GsXyzf2 corner[2];
} EtcMarker;

typedef struct {
    DmaTagPair dma;
    GifPacketTag gif;
    EtcMarker markers[4];
} EtcMarkerPacket;

/* Draws a model lit by four lights that stand at the angles g_OpMdEtcLightAngle0 to 3 around it, and a square at each light. */
void opu_md_etc_draw(void *model, void *matrix, void *local, void *transform, void *workBuffer)
{
    Vec4 lightColors[4]; /* DEBT(PADDING): nothing uses these 0x80 bytes; opus_encount4_draw has its four point lights here, this function has them in globals */
    Vec4 lightPositions[4];
    OpMdDrawBlock block;
    float *buffer; /* DEBT(TYPE): the light positions, then the packet; with a pointer for each 135 instructions off */
    EtcMarkerPacket *chain;
    EtcMarker *marker;
    u_long128 *markerColor;
    int i;
    float *light0 = g_OpMdEtcLightVec0;
    float *light1 = g_OpMdEtcLightVec1;
    float *light3;
    float *light2;

    light2 = g_OpMdEtcLightVec2;
    light3 = g_OpMdEtcLightVec3;
    buffer = g_OpMdEtcLightPositions;

    light0[0] = sin(ETC_LIGHT_RADIANS(g_OpMdEtcLightAngle0)) * 40.0;
    light0[1] = 0.0f;
    light0[2] = cos(ETC_LIGHT_RADIANS(g_OpMdEtcLightAngle0)) * 40.0;
    light1[0] = 0.0f;
    light1[1] = sin(ETC_LIGHT_RADIANS(g_OpMdEtcLightAngle1)) * 40.0;
    light1[2] = cos(ETC_LIGHT_RADIANS(g_OpMdEtcLightAngle1)) * 40.0;
    light2[0] = sin(ETC_LIGHT_RADIANS(g_OpMdEtcLightAngle2)) * 0.0;
    light2[1] = sin(ETC_LIGHT_RADIANS(g_OpMdEtcLightAngle2)) * 40.0;
    light2[2] = cos(ETC_LIGHT_RADIANS(g_OpMdEtcLightAngle2)) * 40.0;
    light3[0] = sin(ETC_LIGHT_RADIANS(g_OpMdEtcLightAngle3)) * 50.0;
    light3[1] = cos(ETC_LIGHT_RADIANS(g_OpMdEtcLightAngle3)) * 80.0;
    light3[2] = cos(ETC_LIGHT_RADIANS(g_OpMdEtcLightAngle3)) * 80.0;

    /* turned round: the request takes them as directions, from the light to the model */
    buffer[0] = -light0[0];
    buffer[1] = -light0[1];
    buffer[2] = -light0[2];
    buffer[3] = 1.0f;
    buffer[4] = -light1[0];
    buffer[5] = -light1[1];
    buffer[6] = -light1[2];
    buffer[7] = 1.0f;
    buffer[8] = -light2[0];
    buffer[9] = -light2[1];
    buffer[10] = -light2[2];
    buffer[11] = 1.0f;
    buffer[12] = -light3[0];
    buffer[13] = -light3[1];
    buffer[14] = -light3[2];
    buffer[15] = 1.0f;

    /* the squares at the lights, in a packet of their own */
    buffer = (float *)g_OpMdEtcPacket;
    chain = (EtcMarkerPacket *)buffer;
    chain->gif.tag = SCE_GIF_SET_TAG(4, 1, 1, GS_PRIM_SPRITE, 0, 3);
    chain->gif.registers = MODEL_REGS_SPRITE;
    marker = chain->markers;
    sceVu0RotTransPers(&chain->markers[0].corner[0], transform, light0, 0);
    sceVu0RotTransPers(&chain->markers[1].corner[0], transform, light1, 0);
    sceVu0RotTransPers(&chain->markers[2].corner[0], transform, light2, 0);
    sceVu0RotTransPers(&chain->markers[3].corner[0], transform, light3, 0);
    markerColor = g_OpMdEtcLightMarkerColors;
    for (i = 3; i >= 0; i--) {
        /* DEBT(CAST): stores through a union delay the marker colour load. */
        *(u_long128 *)&marker->corner[1] = *(u_long128 *)&marker->corner[0];
        marker->corner[0].x -= 0x100;
        marker->corner[0].y -= 0x80;
        marker->corner[1].x += 0x100;
        marker->corner[1].y += 0x80;
        marker->color = *markerColor++;
        marker++;
    }
    op_packet_add_ot_after_ppp((OpChain10 *)buffer, ((u8 *)marker - (u8 *)buffer) / 16, 0, 0);

    /* the model */
    sceVu0InversMatrix((u_long128 *)local, (const u_long128 *)local);
    block.request.flags = MODEL_REQ_FLOAT_VERTICES | MODEL_REQ_CULL_BACK | MODEL_REQ_MODEL_ZBUF | MODEL_REQ_PATH3;
    block.request.workBuffer = EE_PUT(workBuffer);
    block.request.alphaBlend = MODEL_TEST_ALPHA;
    block.request.textureOffsets.packed = 0;
    block.request.color.packed = MODEL_COLOR_NEUTRAL;
    block.request.specular = 0x40404040;
    block.request.secondMatrix = EE_PUT(matrix);
    block.request.matrix = EE_PUT(matrix);
    block.request.lightColors = EE_PUT(g_OpMdEtcLightColors);
    block.request.lightPositions = EE_PUT(g_OpMdEtcLightPositions);
    block.request.localMatrix = EE_PUT(local);
    block.request.packet = EE_PUT(EE_ADDR(OP_DEV_MODEL_WORK));
    __builtin_memset(&block.request.geometry, 0, sizeof(ModelGeometry));
    block.request.drawParams = 0;
    op_md_chara_path3(model, &block.request);
}

/* Draws a model with float vertices over PATH3 in a neutral colour, with default settings. */
void op_md_draw_map_test(OmdH *model, void *matrix, void *workBuffer)
{
    OpMdDrawReq req;

    req.matrix = EE_PUT(matrix);
    req.workBuffer = EE_PUT(workBuffer);
    req.alphaBlend = MODEL_TEST_ALPHA;
    req.color.packed = MODEL_COLOR_NEUTRAL;
    req.flags = MODEL_REQ_FLOAT_VERTICES | MODEL_REQ_CULL_BACK | MODEL_REQ_MODEL_ZBUF | MODEL_REQ_PATH3;
    req.textureOffsets.packed = 0;
    req.uv.packed = 0;
    req.specular = 0;
    req.secondMatrix = 0;
    req.packet = 0;
    __builtin_memset(&req.geometry, 0, sizeof(ModelGeometry));
    req.drawParams = 0;
    op_md_path3(model, &req);
}

extern s32 g_Op1MdDrawSavedRa;
extern u8 g_OpCameraMatrix[];
extern u8 g_OpScreenMatrix[];
void op_mul_m(void *a, void *b, void *c);
u8 *op_md_path3_clip(OmdH *omd, OpMdDrawReq *req);
u8 *op_md_path3_fog(OmdH *omd, OpMdDrawReq *req);
u8 *op_md_prim_ot_fog(OmdH *omd, OpMdDrawReq *req);
u8 *op_md_prim_ot(OmdH *omd, OpMdDrawReq *req);
u8 *op_md_one8_fog(OmdH *omd, OpMdDrawReq *req);
u8 *op_md_one8(OmdH *omd, OpMdDrawReq *req);

/* Draws one model with the renderer that the flags of the request ask for. Returns the next free address for packets. */
u8 *op1_md_draw(OmdH *omd, OpMdDrawReq *req)
{
    u32 flags;
#ifdef FFX_TARGET_INTL
    s32 mode;
    u32 clip EE_ONLY();
    u32 doClip EE_ONLY();
#endif

    MIPS_STORE_RA(&g_Op1MdDrawSavedRa);
#ifdef FFX_TARGET_INTL
    clip = flags = mode = req->flags;
    if (!(mode & MODEL_REQ_PATH3) && (flags & OP_DRAW_DEFERRED)) {

        OpDeferredPacket *pkt EE_ONLY();
        u_long128 header;
        OpMdDrawReq *copy EE_ONLY();
        OpMdDrawReq *saved EE_ONLY();
        void *secondMatrix;
        const u_long128 *in;
        s32 scale;
        s32 depth;
        u8 *next;

        /* Queue eight quadwords of request data after the packet header. */
        in = (const u_long128 *)req;
        header = in[0];
        pkt = EE_GET(OpDeferredPacket *, req->packet);
        secondMatrix = EE_GET(void *, req->secondMatrix);
        pkt->request[0] = header;

        copy = (OpMdDrawReq *)pkt->request;
        saved = copy;
        ((u_long128 *)copy)[1] = in[1];
        ((u_long128 *)copy)[2] = in[2];
        ((u_long128 *)copy)[3] = in[3];
        ((u_long128 *)copy)[4] = in[4];
        ((u_long128 *)copy)[5] = in[5];
        ((u_long128 *)copy)[6] = in[6];
        ((u_long128 *)copy)[7] = in[7];
        OP_SAVE_TRANSFORMS(copy, req, secondMatrix, 128, 192, 32, 68);
        /* The original cursor is relative to pkt even when a second
         * transform extends past that offset. */
        next = (u8 *)pkt + 256;
        scale = MD_BUCKET_DEPTH;
        OP_DRAW_DEPTH(depth, saved, scale);
        op_packet_add_ot_deferred(pkt, depth / scale, 0, 0, 0);
        pkt->object = omd;
        saved->flags |= MODEL_REQ_PATH3;
        saved->flags &= ~(OP_DRAW_DEFERRED | MODEL_REQ_ORDERED);

        if (omd->nc != 0) {

            u_long128 last EE_ONLY();
            Vec4 *pos = (Vec4 *)(next + 64);
            void *local = next + 128;
            u_long128 *out = (u_long128 *)next;

            in = EE_GET(const u_long128 *, req->lightColors);
            out[0] = in[0];
            out[1] = in[1];
            out[2] = in[2];
            out[3] = in[3];

            in = EE_GET(const u_long128 *, req->lightPositions);
            out[4] = in[0];
            out[5] = in[1];
            out[6] = in[2];
            last = in[3];
            out[7] = last;

            in = EE_GET(const u_long128 *, req->localMatrix);
            out[8] = in[0];
            out[9] = in[1];
            out[10] = in[2];
            out[11] = in[3];

            saved->lightColors = EE_PUT((Vec4 *)next);
            saved->lightPositions = EE_PUT(pos);
            saved->localMatrix = EE_PUT(local);
            next += 192;
        }
        if (req->flags & MODEL_REQ_CLIP) {
            u_long128 *out = (u_long128 *)next;

            in = EE_GET(const u_long128 *, req->viewMatrix);
            out[0] = in[0];
            out[1] = in[1];
            out[2] = in[2];
            out[3] = in[3];
            saved->viewMatrix = EE_PUT(next);
            next += 64;
        }
        return next;
    }
    doClip = clip & MODEL_REQ_CLIP;
    if (doClip) {
#else
    flags = req->flags;
    if (flags & MODEL_REQ_CLIP) {
#endif
        return op_md_path3_clip(omd, req);
    } else if (flags & MODEL_REQ_PATH3) {
        if (flags & MODEL_REQ_FOG) {
            return op_md_path3_fog(omd, req);
        } else {
            return op_md_path3(omd, req);
        }
    } else if (flags & MODEL_REQ_ORDERED) {
        if (flags & MODEL_REQ_FOG) {
            return op_md_prim_ot_fog(omd, req);
        } else {
            return op_md_prim_ot(omd, req);
        }
    } else {
        if (flags & MODEL_REQ_FOG) {
            return op_md_one8_fog(omd, req);
        } else {
            return op_md_one8(omd, req);
        }
    }
}

/* Draws all parts of a character model, each with its own matrix below rootMatrix. Without cameraMatrix or screenMatrix the
 * ones of the current view are used. */
u8 *op1_mdc_draw(MdcHdr *mdc, OpMdDrawReq *req, void *rootMatrix, void *cameraMatrix, void *screenMatrix)
{
    u8 cameraScreen[0x40];
    u8 partScreen[0x40];
    u8 partLocal[0x40];
    u8 pad[0x80]; /* DEBT(PADDING): unused stack space */
    void *savedMatrix;
    void *savedLocalMatrix HOST_ONLY(= EE_GET(void *, req->localMatrix)); /* never set in the original: a wrong pointer is restored */
    MdcModelEntry *part;
    int i;
    u8 *ret;

    savedMatrix = EE_GET(void *, req->matrix);
    req->matrix = EE_PUT(partScreen);
    req->localMatrix = EE_PUT(partLocal);
    if (cameraMatrix == 0) {
        cameraMatrix = g_OpCameraMatrix;
    }
    if (screenMatrix == 0) {
        screenMatrix = g_OpScreenMatrix;
    }
    op_mul_m(cameraScreen, screenMatrix, cameraMatrix);
    part = mdc->entries;
    i = mdc->count;
    ret = EE_GET(u8 *, req->packet);
    for (; i > 0; i--, part++) {
        op_mul_m(partLocal, rootMatrix, EE_GET(void *, part->mat));
        op_mul_m(partScreen, cameraScreen, partLocal);
        op_md_chara_path3(mdcModel(part), req);
    }
    req->matrix = EE_PUT(savedMatrix);
    req->localMatrix = EE_PUT(savedLocalMatrix);
    return ret;
}

/* The same for a reflection map (op_md_ref_nolight). envRootMatrix turns the normals that select the place in envTex. */
sptr op1_mdc_ref_nolight(MdcHdr *mdc, OpMdDrawReq *req, void *rootMatrix, void *cameraMatrix, void *screenMatrix, const Oef2Texture *envTex, float scale, void *envRootMatrix)
{
    u8 cameraScreen[0x40];
    u8 partScreen[0x40];
    u8 partLocal[0x40];
    u8 pad[0x80]; /* DEBT(PADDING): unused stack space */
    void *savedMatrix;
    void *savedLocalMatrix HOST_ONLY(= EE_GET(void *, req->localMatrix)); /* never set in the original: a wrong pointer is restored */
    MdcModelEntry *part;
    int i;

    savedMatrix = EE_GET(void *, req->matrix);
    req->matrix = EE_PUT(partScreen);
    req->localMatrix = EE_PUT(partLocal);
    if (cameraMatrix == 0) {
        cameraMatrix = g_OpCameraMatrix;
    }
    if (screenMatrix == 0) {
        screenMatrix = g_OpScreenMatrix;
    }
    op_mul_m(cameraScreen, screenMatrix, cameraMatrix);
    part = mdc->entries;
    for (i = mdc->count; i > 0; i--, part++) {
        op_mul_m(partLocal, rootMatrix, EE_GET(void *, part->mat));
        op_mul_m(partScreen, cameraScreen, partLocal);
        op_mul_m(partLocal, envRootMatrix, EE_GET(void *, part->mat));
        op_md_ref_nolight(mdcModel(part), req, envTex, scale);
    }
    req->matrix = EE_PUT(savedMatrix);
    req->localMatrix = EE_PUT(savedLocalMatrix);
    return (sptr)EE_GET(u8 *, req->packet);
}

/* Number of triangles in the triangle groups of all parts. */
int op_mdc_triangle_count(MdcHdr *mdc)
{
    int total = 0;
    int i;
    MdcModelEntry *part = mdc->entries;
    MdcTriangleGroup *group;

    for (i = 0; i < mdc->count; part++, i++) {
        group = mdcTriangleGroups(mdcModel(part));
        while (group->type == MDC_TRIANGLE_GROUP) {
            total += group->count;
            group = (MdcTriangleGroup *)((u8 *)group + group->count * sizeof(MdcTriangle));
            group++;
        }
    }
    return total;
}

/* Sets min and max (xyz) to the box around all vertices of all parts, each vertex transformed by its part's matrix and then by
 * matrix. The box is kept in $vf16 and $vf17; it starts inside out, at +-2^24. */
void op_md_list_bounds(MdcHdr *mdc, void *matrix, float *min, float *max)
{
    MatrixRows partMatrix;
    int i;
    MdcModelEntry *part;

    min[0] = min[1] = min[2] = 16777216.0f;
    max[0] = max[1] = max[2] = -16777216.0f;
    VU0_LQC2(16, 0, min);
    VU0_LQC2(17, 0, max);
    part = mdc->entries;
    for (i = mdc->count; i > 0; i--, part++) {
        OmdH *mesh = EE_GET(OmdH *, part->pkt);
        Vec4 *vertices = (Vec4 *)(mesh->va + (sptr)mesh);
        int vertexCount = mesh->vc;

        op_mul_m(partMatrix, matrix, EE_GET(void *, part->mat));
        OP_MD_BBOX_TRANSFORM_VERTS(partMatrix, vertices, vertexCount);
    }
    VU0_SQC2(16, 0, min);
    VU0_SQC2(17, 0, max);
}

extern u8 g_OpModelOrderingTable[];
extern u8 g_OpFogParam[];
extern u32 g_OpTexSizeTable[];
extern char g_OpMdOne8LightErrMsg[];
extern char g_OpMdOnefLightErrMsg[];
extern char g_OpMdCharaPath3Fmt[];
extern char g_OpMdDrawZbufLightErrMsg[];
extern void op_matrix_light4_vector(Vec4 *output, const Vec4 *input, const Vec4 *axes);
extern void op_md_vertex_point4_s16(void *, void *, void *);
extern void op_md_vertex_point4_float(void *, void *, void *);
extern OpMdDrawReq *op_md_spr_init(OmdH *omd, OpMdDrawReq *req, void *spr);
extern void op_md_ref_uv_make(OmdH *omd, OpMdDrawReq *request, u8 *unused, Vec4 *uv, int scale, u32 width, u32 height);
void op_md_normal_light4_plus_ffx(void *omd, void *req, void *spr);
void op_md_vertex_point4_plus_ffx_fog(void *omd, void *req, void *spr);


static inline u16 opTextureBase(const u16 *base) { return *base; }
static inline u32 opUvOffset(const s32 *offset) { return *offset; }
static inline u32 opTex0Word(const u32 *words, int index) { return words[index]; }

/* Faces of a group. op_md_path3_clip needs the call, op_md_chara_path3 the member itself. */
static inline s16 omdPrimCount(const OmdPrimH *prim) { return prim->pc; }

/* The two words of TEX0 for a group: its own TEX0, with the texture and palette base moved by the offsets of the request */
#define MODEL_TEX0_LOW(prim, request) \
    (opTex0Word((prim)->tex0.words, 0) + opTextureBase(&(request)->textureOffsets.base.texture))
#define MODEL_TEX0_HIGH(prim, request) \
    (opTex0Word((prim)->tex0.words, 1) + (opTextureBase(&(request)->textureOffsets.base.palette) << TEX0_CBP_SHIFT))

#include "op_md_vu0.h"

/* Steps that several renderers share: the colours of the request as four words each, and the texture scroll of a group. The first
 * scroll macro also sends the settings, for the renderers over PATH3. */
#define OP_MD_SETUP_COLOR_SPECULAR(request, scratch) \
    { \
        OP_MD_UNPACK_COLOR_STORE((request)->color.packed, scratch); \
        OP_MD_UNPACK_SPECULAR(&(request)->specular, scratch); \
    }

#define OP_MD_UV_SCROLL_KICK_FROM_REQ(scratch, sizeTable, request) \
    { \
        u32 scrollU = opUvOffset(&(request)->uv.offset.u); \
        u32 scrollV = opUvOffset(&(request)->uv.offset.v); \
        OP_MD_ENV_UV_SCROLL_AND_KICK(scratch, sizeTable, scrollU, scrollV); \
    }

#define OP_MD_OT_UV_SCROLL_FROM_REQ(scratch, sizeTable, request) \
    { \
        u32 *table = (sizeTable); \
        u32 scrollU = opUvOffset(&(request)->uv.offset.u); \
        u32 scrollV = opUvOffset(&(request)->uv.offset.v); \
        OP_MD_OT_UV_SCROLL(scratch, table, scrollU, scrollV); \
    }

#define OP_MD_ADD_STAT_S8(field, cnt) \
    { \
        OpDrawStats *stats = &g_OpDrawStats; \
        s32 submitted = stats->field; \
        stats->field = submitted + (cnt); \
    }


#define OP_MD_KEEP_GROUP_TYPE(v) (void)0

static inline void opMdCopyRequest(OpMdDrawReq *dst, const u8 *src)
{
    OP_MD_COPY_REQUEST(dst, src, 0);
    OP_MD_COPY_REQUEST(&dst->uv, src + 0x10, 1);
    OP_MD_COPY_REQUEST(&dst->matrix, src + 0x20, 2);
    OP_MD_COPY_REQUEST(&dst->viewMatrix, src + 0x30, 3);
    OP_MD_COPY_REQUEST(&dst->drawParams, src + 0x40, 4);
}

static inline void opMdSetScratchDepth(int depth)
{
    g_OpScratchStackIdx = depth;
}

/* Gives the block of a renderer back to the scratchpad stack. */
static inline void opMdPopScratch(void)
{
    opMdSetScratchDepth(g_OpScratchStackIdx - 1);
}

/* The head of the settings: a DMA tag, and the GIF tag for a run of A+D writes, of which TEX0 is the first */
static inline void opMdBeginSettings(ModelDrawScratch *draw, u64 dmaTag, u64 gifTag, u64 registers)
{
    draw->dma.tag = dmaTag;
    draw->dma.upper = 0;
    draw->gif.tag = gifTag;
    draw->gif.registers = registers;
    draw->tex0.reg = GS_REG_TEX0_1;
}

/* ZBUF of one of the two environments */
static inline void opMdSetZbuf(u_long128 *zbuf, const OpMdDrawReq *request, const GsEnvPacket *initEnv, const GsEnvPacket *packetEnv)
{
    if (request->flags & MODEL_REQ_MODEL_ZBUF) {
        *zbuf = gsEnvQuad(&packetEnv->zbuf);
    } else {
        *zbuf = gsEnvQuad(&initEnv->zbuf);
    }
}

/* ALPHA from the request, or from the model where the request has none. A macro: as a function 12 instructions off in op_md_prim_ot */
#define OP_MD_SET_BLEND(draw, request, omd) \
    { \
        if ((s16)(request)->alphaBlend != 0) { \
            (draw)->blend.alpha = MODEL_ALPHA(request); \
            (draw)->blend.fix = MODEL_ALPHA_FIX(request); \
        } else { \
            (draw)->blend.alpha = (omd)->blend.bytes.alpha; \
            (draw)->blend.fix = (omd)->blend.bytes.alphafix; \
        } \
        (draw)->blend.reg = GS_REG_ALPHA_1; \
    }

/* CLAMP: repeat the texture or not. draw is MODEL_FULL or MODEL_COMPACT. A macro: as a function 2 to 19 instructions off */
#define OP_MD_SET_CLAMP(draw, omd) \
    { \
        if ((omd)->flag & OMD_TEXTURE_REPEAT) { \
            (draw)->clamp.data = GS_CLAMP_REPEAT; \
        } else { \
            (draw)->clamp.data = GS_CLAMP_EDGE; \
        } \
        (draw)->clamp.reg = GS_REG_CLAMP_1; \
    }

/* TEX0 of a group. A macro: as a function 38 instructions off in op_md_prim_ot */
#define OP_MD_SET_TEX0(draw, prim, request) \
    { \
        (draw)->tex0.words[0] = MODEL_TEX0_LOW(prim, request); \
        (draw)->tex0.words[1] = MODEL_TEX0_HIGH(prim, request); \
        (draw)->tex0.reg = GS_REG_TEX0_1; \
    }

/* The light of every normal from the four directions of the request, one row each at normalRows. lightMatrices is room for them turned into
 * the space of the model, count a variable for the loop. A macro: as a function 9 and 25 instructions off */
#define OP_MD_LIGHT_NORMALS(omd, request, lightMatrices, normalRows, count) \
    { \
        u8 *normalSrc; \
        u8 *normalDst = (normalRows); \
        \
        op_matrix_light4_vector(lightMatrices, EE_GET(struct Vec4 *, (request)->lightPositions), EE_GET(void *, (request)->localMatrix)); \
        OP_MD_LOAD_LIGHT_MATRICES(lightMatrices, request); \
        normalSrc = EE_GET(void *, (request)->geometry.normals); \
        for ((count) = (omd)->nc; (count) > 0; (count)--) { \
            OP_MD_LIGHT_NORMAL_S16(normalSrc, normalDst); \
            normalDst += MODEL_ROW_BYTES; \
            normalSrc += S16_VECTOR_BYTES; \
        } \
    }

/* The faces that the blocks have counted in the scratchpad (op_md_path3_clip: their corners) */
static inline void opMdAddDrawn(const ModelRenderScratch *scratch)
{
    g_OpDrawStats.drawnTriangles += scratch->triangles;
    g_OpDrawStats.drawnQuads += scratch->quads;
}

/* Waits for the end of the last transfer from the scratchpad, as dmaWaitGif does for the GIF. */
static inline void dmaWaitFromSpr(void)
{
wait:
    if (DMA_FROM_SPR_CHCR & 0x100) {
        goto wait; /* goto: no loop, two of these waits start at 4 mod 8 (docs/GOTO_EVIDENCE.md, waits) */
    }
}

/* Draws a model through the ordering table: every face becomes a packet of its own, with DMA tag, ALPHA, CLAMP and TEX0,
 * built in the scratchpad, copied to request.packet and linked into g_OpModelOrderingTable at the depth of the face. Groups of the
 * types with L are lit, by four directional or four point lights. op_md_prim_ot_fog is the version with fog, op_md_one8
 * gives the whole model one depth. Returns the free memory behind the packets. */
u8 *op_md_prim_ot(OmdH *omd, OpMdDrawReq *sourceRequest)
{
    u32 stackPad[8]; /* DEBT(PADDING): 32 bytes of the frame that nothing uses */
    u8 lightMatrices[0x80]; /* the lights relative to the model */
    u8 *savedPacket; /* request.packet in front of a group of type GT4; nothing reads it */
    u8 *requestBytes = (u8 *)sourceRequest; /* the request as given, then its copy in the scratchpad */
    u8 *blockScratch; /* the same address as scratch, for the asm blocks */
    u8 *vertexRows;
    u8 *scratch;
    OpMdDrawReq *request;
    u8 *normalRows;
    s32 count;
    OmdPrimH *prim;
    int stackIndex;

    if (op_md_packet_size_check(omd, EE_GET(u8 *, sourceRequest->packet), 1) != 0) {
        return EE_GET(u8 *, sourceRequest->packet);
    }

    stackIndex = g_OpScratchStackIdx;
    {
        EE_PTR(u8) *scratchStack = g_OpScratchStack.cursor;
        scratch = EE_GET(u8 *, scratchStack[stackIndex]);
        stackIndex++;
        g_OpScratchStackIdx = stackIndex;
        blockScratch = scratch;
        request = &MODEL_RENDER(scratch)->state.request;
        scratchStack[stackIndex] = EE_PUT(scratch + MODEL_SCRATCH_SIZE_OT);
    }

    /* the request, copied to the scratchpad and completed */
    opMdCopyRequest(request, requestBytes);
    requestBytes = (u8 *)request;
    MODEL_CLEAR_COUNTERS(blockScratch);
    request->packet = EE_PUT(OT_PACKET_START(EE_GET(u8 *, request->packet)));
    OP_MD_RESOLVE_GEOMETRY(request, omd, EE_GET(void *, request->geometry.points));

    OP_MD_SETUP_COLOR_SPECULAR(request, blockScratch);

    /* transformed vertices and lit normals in the work buffer, 16 bytes each */
    {
        s32 vertexCount = omd->vc;
        u8 *vertices = EE_GET(u8 *, request->workBuffer);
        u8 *normals = vertices + (vertexCount << 4);
        u32 flags;

        MODEL_RENDER(scratch)->vertices = EE_PUT(vertices);
        MODEL_RENDER(scratch)->normals = EE_PUT(normals);
        flags = request->flags;
        if (!(flags & MODEL_REQ_POINT_LIGHTS)) {
            if ((flags | omd->flag) & MODEL_REQ_FLOAT_VERTICES) {
                OP_MD_TRANSFORM_VERTS_DUAL(omd, requestBytes, blockScratch);
            } else {
                OP_MD_TRANSFORM_VERTS_S16(omd, requestBytes, blockScratch);
            }
            if (omd->nc != 0 && !(flags & MODEL_REQ_UNLIT)) {
                OP_MD_LIGHT_NORMALS(omd, request, lightMatrices, EE_GET(u8 *, MODEL_RENDER(scratch)->normals), count);
            }
        } else {
            op_md_vertex_point4_s16(omd, request, scratch);
        }

        /* the settings of the model; the packets of the faces take only ALPHA and CLAMP from here */
        {
            GsEnvPacket *initEnv;
            GsEnvPacket *packetEnv;
            u8 *vertexStart = EE_GET(u8 *, MODEL_RENDER(scratch)->vertices);
            u8 *normalStart = EE_GET(u8 *, MODEL_RENDER(scratch)->normals);
            vertexRows = vertexStart;
            normalRows = normalStart;
            prim = omdPrimitives(omd);
            initEnv = &g_GsEnvInitPacket;
            packetEnv = &g_OpMdGsEnvPacket;
            MODEL_DRAW(scratch)->gif.tag = MODEL_AD_TAG(5);
            MODEL_DRAW(scratch)->gif.registers = GIF_REGS_AD(5);
            MODEL_DRAW(scratch)->tex0.reg = GS_REG_TEX0_1;

            OP_MD_SET_BLEND(MODEL_DRAW(scratch), request, omd);
            MODEL_FULL(scratch)->test = gsEnvQuad(&packetEnv->test);
            MODEL_FULL(scratch)->zbuf = gsEnvQuad(&initEnv->zbuf);
            OP_MD_SET_CLAMP(MODEL_FULL(scratch), omd);
            OP_MD_LOAD_CLIP_BOUNDS(&g_OpClipBounds);
            MODEL_RENDER(scratch)->orderingTable = EE_PUT(g_OpModelOrderingTable);
        }
    }

    /* one case per type of group, up to the end mark */
    {
        u32 groupType = (u8)prim->ptype; /* type of the group, read before the wait for its predecessor */
        OP_MD_WAIT_SPR_DMA(groupType);
    next_prim:
        switch ((s8)groupType) {
        case OMD_G3:
        case OMD_G3L:
            MODEL_DRAW(scratch)->dma.tag = OT_PACKET_TAG(8);
            MODEL_RENDER(scratch)->primitiveTag.tag = MODEL_PRIM_TAG(MODEL_TRIANGLE, 8);
            MODEL_RENDER(scratch)->primitiveTag.registers = MODEL_REGS_AFTER_AD(2, MODEL_REGS_TRI);
            count = omdPrimCount(prim);
            g_OpDrawStats.submittedTriangles += count;
            {
                s32 type = prim->ptype;
                prim++;
                if (type == OMD_G3L) {
                    goto lit_tri_untex; /* DEBT(GOTO): the drawing written in its case is 523 instructions off */
                }
            }
            OP_MD_DRAW_OT_TRI_UNTEX(prim, count, blockScratch, vertexRows);
            groupType = (u8)prim->ptype;
            goto tail_0; /* DEBT(GOTO): the wait written in its case is 22 instructions off, all four 67 */

        case OMD_GT3:
        case OMD_GT3L:
            MODEL_DRAW(scratch)->dma.tag = OT_PACKET_TAG(12);
            MODEL_RENDER(scratch)->primitiveTag.tag = MODEL_PRIM_TAG(MODEL_TRIANGLE | GS_PRIM_TEXTURED, 12);
            MODEL_RENDER(scratch)->primitiveTag.registers = MODEL_REGS_AFTER_AD(3, MODEL_REGS_TEX_TRI);
            OP_MD_SET_TEX0(MODEL_DRAW(scratch), prim, request);
            OP_MD_OT_UV_SCROLL_FROM_REQ(blockScratch, g_OpTexSizeTable, request);
            count = omdPrimCount(prim);
            g_OpDrawStats.submittedTriangles += count;
            {
                s32 type = prim->ptype;
                prim++;
                if (type == OMD_GT3L) {
                    goto lit_tri_tex; /* DEBT(GOTO): the drawing written in its case is 594 instructions off */
                }
            }
            OP_MD_DRAW_OT_TRI_TEX(prim, count, blockScratch, vertexRows);
            groupType = (u8)prim->ptype;
            goto tail_2; /* DEBT(GOTO): the wait written in its case is 22 instructions off, all four 67 */

        case OMD_G4:
        case OMD_G4L:
            MODEL_DRAW(scratch)->dma.tag = OT_PACKET_TAG(10);
            MODEL_RENDER(scratch)->primitiveTag.tag = MODEL_PRIM_TAG(MODEL_QUAD, 10);
            MODEL_RENDER(scratch)->primitiveTag.registers = MODEL_REGS_AFTER_AD(2, MODEL_REGS_QUAD);
            count = omdPrimCount(prim);
            g_OpDrawStats.submittedQuads += count;
            {
                s32 type = prim->ptype;
                prim++;
                if (type == OMD_G4L) {
                    goto lit_quad_untex; /* DEBT(GOTO): the drawing written in its case is 583 instructions off */
                }
            }
            OP_MD_DRAW_OT_QUAD_UNTEX(prim, count, blockScratch, vertexRows);
            groupType = (u8)prim->ptype;
            goto tail_4; /* DEBT(GOTO): the wait written in its case is 22 instructions off, all four 67 */

        case OMD_GT4:
        case OMD_GT4L:
            MODEL_DRAW(scratch)->dma.tag = OT_PACKET_TAG(15);
            MODEL_RENDER(scratch)->primitiveTag.tag = MODEL_PRIM_TAG(MODEL_QUAD | GS_PRIM_TEXTURED, 15);
            MODEL_RENDER(scratch)->primitiveTag.registers = MODEL_REGS_AFTER_AD(3, MODEL_REGS_TEX_QUAD);
            OP_MD_SET_TEX0(MODEL_DRAW(scratch), prim, request);
            OP_MD_OT_UV_SCROLL_FROM_REQ(blockScratch, g_OpTexSizeTable, request);
            count = omdPrimCount(prim);
            {
                s32 submitted = g_OpDrawStats.submittedQuads;
                u8 **savedPacketSlot = &savedPacket;
                u8 *packet;
                s32 type;
                g_OpDrawStats.submittedQuads = submitted + count;
                packet = EE_GET(u8 *, MODEL_RENDER(blockScratch)->state.request.packet);
                *savedPacketSlot = packet;
                type = prim->ptype;
                prim++;
                if (type == OMD_GT4L) {
                    goto lit_quad_tex; /* DEBT(GOTO): the drawing written in its case is 415 instructions off */
                }
            }
            OP_MD_DRAW_OT_QUAD_TEX(prim, count, blockScratch, vertexRows);
            groupType = (u8)prim->ptype;
            goto tail_6; /* DEBT(GOTO): the wait written in its case is 22 instructions off, all four 67 */

        tail_0:
            dmaWaitFromSpr();
            OP_MD_RESTORE_S012(blockScratch);
            OP_MD_KEEP_GROUP_TYPE(groupType);
            goto next_prim; /* goto: state machine, not a loop (docs/GOTO_EVIDENCE.md) */

        lit_tri_untex:
            OP_MD_DRAW_OT_TRI_UNTEX_LIT(prim, count, blockScratch, vertexRows, normalRows);
            groupType = (u8)prim->ptype;
            OP_MD_WAIT_SPR_DMA(groupType);
            OP_MD_RESTORE_S012(blockScratch);
            goto next_prim; /* goto: state machine, not a loop (docs/GOTO_EVIDENCE.md) */

        tail_2:
            dmaWaitFromSpr();
            OP_MD_RESTORE_S012(blockScratch);
            OP_MD_KEEP_GROUP_TYPE(groupType);
            goto next_prim; /* goto: state machine, not a loop (docs/GOTO_EVIDENCE.md) */

        lit_tri_tex:
            OP_MD_DRAW_OT_TRI_TEX_LIT(prim, count, blockScratch, vertexRows, normalRows);
            groupType = (u8)prim->ptype;
            OP_MD_WAIT_SPR_DMA(groupType);
            OP_MD_RESTORE_S012(blockScratch);
            goto next_prim; /* goto: state machine, not a loop (docs/GOTO_EVIDENCE.md) */

        tail_4:
            dmaWaitFromSpr();
            OP_MD_RESTORE_S012(blockScratch);
            OP_MD_KEEP_GROUP_TYPE(groupType);
            goto next_prim; /* goto: state machine, not a loop (docs/GOTO_EVIDENCE.md) */

        lit_quad_untex:
            OP_MD_DRAW_OT_QUAD_UNTEX_LIT(prim, count, blockScratch, vertexRows, normalRows);
            groupType = (u8)prim->ptype;
            OP_MD_WAIT_SPR_DMA(groupType);
            OP_MD_RESTORE_S012(blockScratch);
            goto next_prim; /* goto: state machine, not a loop (docs/GOTO_EVIDENCE.md) */

        tail_6:
            dmaWaitFromSpr();
            OP_MD_RESTORE_S012(blockScratch);
            OP_MD_KEEP_GROUP_TYPE(groupType);
            goto next_prim; /* goto: state machine, not a loop (docs/GOTO_EVIDENCE.md) */

        lit_quad_tex:
            OP_MD_DRAW_OT_QUAD_TEX_LIT(prim, count, blockScratch, vertexRows, normalRows);
            groupType = (u8)prim->ptype;
            OP_MD_WAIT_SPR_DMA(groupType);
            OP_MD_RESTORE_S012(blockScratch);
            goto next_prim; /* goto: state machine, not a loop (docs/GOTO_EVIDENCE.md) */

        default:
            break;
        }
    }

    opMdAddDrawn(MODEL_RENDER(scratch));
    opMdPopScratch();
    return EE_GET(u8 *, MODEL_RENDER(scratch)->state.request.packet);
}

/* op_md_prim_ot with fog: each vertex gets a fog value for the GS and a scale for its colour, both from its depth and
 * g_OpFogParam. There is no lighting, and a group of a type with L ends the loop. */
u8 *op_md_prim_ot_fog(OmdH *omd, OpMdDrawReq *sourceRequest)
{
    u8 *volatile savedPacket; /* DEBT(FAKE): volatile only keeps the store, the address is never read back; without volatile 24 instructions off */
    u8 *requestBytes = (u8 *)sourceRequest; /* the request as given, then its copy in the scratchpad */
    u8 *blockScratch; /* the scratch address for the asm blocks */
    u8 *scratch;
    u8 *vertexRows;
    OpMdDrawReq *request;
    u8 *fogRows;
    s32 count;
    OmdPrimH *prim;
    int stackIndex;

    if (op_md_packet_size_check(omd, EE_GET(u8 *, sourceRequest->packet), 1) != 0) {
        return EE_GET(u8 *, sourceRequest->packet);
    }

    stackIndex = g_OpScratchStackIdx;
    {
        EE_PTR(u8) *scratchStack = g_OpScratchStack.cursor;
        scratch = EE_GET(u8 *, scratchStack[stackIndex]);
        stackIndex++;
        g_OpScratchStackIdx = stackIndex;
        blockScratch = scratch;
        request = &MODEL_RENDER(scratch)->state.request;
        scratchStack[stackIndex] = EE_PUT(scratch + MODEL_SCRATCH_SIZE_OT);
    }

    /* the request, copied to the scratchpad and completed */
    opMdCopyRequest(request, requestBytes);
    requestBytes = (u8 *)request;
    MODEL_CLEAR_COUNTERS(blockScratch);
    request->packet = EE_PUT(OT_PACKET_START(EE_GET(u8 *, request->packet)));
    OP_MD_RESOLVE_GEOMETRY(request, omd, EE_GET(void *, request->geometry.points));

    OP_MD_SETUP_COLOR_SPECULAR(request, blockScratch);

    /* transformed vertices and one fog value for each in the work buffer, 16 bytes each */
    {
        u8 *vertices = EE_GET(u8 *, request->workBuffer);
        u8 *fog;

        MODEL_RENDER(scratch)->vertices = EE_PUT(vertices);
        fog = vertices + (omd->vc << 4);
        MODEL_RENDER(scratch)->fog = EE_PUT(fog);
        OP_MD_TRANSFORM_VERTS_S16_FOG(omd, requestBytes, blockScratch, g_OpFogParam);
        vertexRows = vertices;
        fogRows = fog;
    }

    /* the settings of the model; the packets of the faces take only ALPHA and CLAMP from here */
    {
        GsEnvPacket *initEnv;
        GsEnvPacket *packetEnv;

        MODEL_DRAW(scratch)->gif.tag = MODEL_AD_TAG(5);
        MODEL_DRAW(scratch)->gif.registers = GIF_REGS_AD(5);
        MODEL_DRAW(scratch)->tex0.reg = GS_REG_TEX0_1;
        initEnv = &g_GsEnvInitPacket;
        packetEnv = &g_OpMdGsEnvPacket;
        prim = omdPrimitives(omd);
        OP_MD_SET_BLEND(MODEL_DRAW(scratch), request, omd);
        MODEL_FULL(scratch)->test = gsEnvQuad(&packetEnv->test);
        MODEL_FULL(scratch)->zbuf = gsEnvQuad(&initEnv->zbuf);
        OP_MD_SET_CLAMP(MODEL_FULL(scratch), omd);
        OP_MD_LOAD_CLIP_BOUNDS(&g_OpClipBounds);
        MODEL_RENDER(scratch)->orderingTable = EE_PUT(g_OpModelOrderingTable);
    }

    /* One pass per group of primitives. The type is read once in front of the loop and once in each case, before the wait
     * for the scratchpad DMA; the end mark goes to default, which closes the model. */
    {
        u32 groupType = (u8)prim->ptype; /* type of the group, read before the wait for its predecessor */
        OP_MD_WAIT_SPR_DMA(groupType);
        for (;;) {
            switch ((s8)groupType) {
            case OMD_G3:
                MODEL_DRAW(scratch)->dma.tag = OT_PACKET_TAG(8);
                MODEL_RENDER(scratch)->primitiveTag.tag = MODEL_PRIM_TAG(MODEL_TRIANGLE | GS_PRIM_FOG, 8);
                MODEL_RENDER(scratch)->primitiveTag.registers = MODEL_REGS_AFTER_AD(2, MODEL_REGS_TRI);
                count = omdPrimCount(prim);
                g_OpDrawStats.submittedTriangles += count;
                prim++;
                OP_MD_DRAW_OT_FOG_TRI_UNTEX(prim, count, blockScratch, vertexRows, fogRows);
                groupType = (u8)prim->ptype;
                goto tail_0; /* DEBT(GOTO): the wait written in its case is 22 instructions off, all four 67 */

            case OMD_GT3:
                MODEL_DRAW(scratch)->dma.tag = OT_PACKET_TAG(12);
                MODEL_RENDER(scratch)->primitiveTag.tag = MODEL_PRIM_TAG(MODEL_TRIANGLE | GS_PRIM_TEXTURED | GS_PRIM_FOG, 12);
                MODEL_RENDER(scratch)->primitiveTag.registers = MODEL_REGS_AFTER_AD(3, MODEL_REGS_TEX_TRI);
                OP_MD_SET_TEX0(MODEL_DRAW(scratch), prim, request);
                OP_MD_OT_UV_SCROLL_FROM_REQ(blockScratch, g_OpTexSizeTable, request);
                count = omdPrimCount(prim);
                g_OpDrawStats.submittedTriangles += count;
                prim++;
                OP_MD_DRAW_OT_FOG_TRI_TEX(prim, count, blockScratch, vertexRows, fogRows);
                groupType = (u8)prim->ptype;
                goto tail_2; /* DEBT(GOTO): the wait written in its case is 22 instructions off, all four 67 */

            case OMD_G4:
                MODEL_DRAW(scratch)->dma.tag = OT_PACKET_TAG(10);
                MODEL_RENDER(scratch)->primitiveTag.tag = MODEL_PRIM_TAG(MODEL_QUAD | GS_PRIM_FOG, 10);
                MODEL_RENDER(scratch)->primitiveTag.registers = MODEL_REGS_AFTER_AD(2, MODEL_REGS_QUAD);
                count = omdPrimCount(prim);
                g_OpDrawStats.submittedQuads += count;
                prim++;
                OP_MD_DRAW_OT_FOG_QUAD_UNTEX(prim, count, blockScratch, vertexRows, fogRows);
                groupType = (u8)prim->ptype;
                goto tail_4; /* DEBT(GOTO): the wait written in its case is 22 instructions off, all four 67 */

            case OMD_GT4:
                MODEL_DRAW(scratch)->dma.tag = OT_PACKET_TAG(15);
                MODEL_RENDER(scratch)->primitiveTag.tag = MODEL_PRIM_TAG(MODEL_QUAD | GS_PRIM_TEXTURED | GS_PRIM_FOG, 15);
                MODEL_RENDER(scratch)->primitiveTag.registers = MODEL_REGS_AFTER_AD(3, MODEL_REGS_TEX_QUAD);
                OP_MD_SET_TEX0(MODEL_DRAW(scratch), prim, request);
                OP_MD_OT_UV_SCROLL_FROM_REQ(blockScratch, g_OpTexSizeTable, request);
                count = omdPrimCount(prim);
                {
                    s32 submitted = g_OpDrawStats.submittedQuads;

                    g_OpDrawStats.submittedQuads = submitted + count;
                }
                savedPacket = EE_GET(u8 *, MODEL_RENDER(blockScratch)->state.request.packet);
                prim++;
                OP_MD_DRAW_OT_FOG_QUAD_TEX(prim, count, blockScratch, vertexRows, fogRows);
                groupType = (u8)prim->ptype;
                goto tail_6; /* DEBT(GOTO): the wait written in its case is 1 instruction off, the jump; all four 67 */

            tail_0:
                dmaWaitFromSpr();
                OP_MD_RESTORE_S012(blockScratch);
                OP_MD_KEEP_GROUP_TYPE(groupType);
                break;

            tail_2:
                dmaWaitFromSpr();
                OP_MD_RESTORE_S012(blockScratch);
                OP_MD_KEEP_GROUP_TYPE(groupType);
                break;

            tail_4:
                dmaWaitFromSpr();
                OP_MD_RESTORE_S012(blockScratch);
                OP_MD_KEEP_GROUP_TYPE(groupType);
                break;

            tail_6:
                dmaWaitFromSpr();
                OP_MD_RESTORE_S012(blockScratch);
                OP_MD_KEEP_GROUP_TYPE(groupType);
                break;

            default:
                opMdAddDrawn(MODEL_RENDER(scratch));
                opMdPopScratch();
                return EE_GET(u8 *, MODEL_RENDER(scratch)->state.request.packet) + OT_PACKET_ALIGN;
            }
        }
    }
}

/* Draws a model at once over PATH3, in the order of its groups. The settings are sent once per group, the faces follow
 * in batches from the scratchpad. Lights as in op_md_prim_ot; also draws the extended groups, of which OMD_EXTENDED_GT3
 * brings a second TEX0 and a CLAMP value. Nothing goes to memory: request.packet is returned as it came. */
u8 *op_md_path3(OmdH *omd, OpMdDrawReq *request)
{
    u32 stackPad[8]; /* DEBT(PADDING): preserve original 0x150 stack frame */
    ModelLightTable localLights[2]; /* Only the first table is filled. */
    uptr vertexCount;
    u8 *normalDst;
    s32 count;
    OmdPrimH *prim;
    s32 groupType;
    u8 *blockScratch; /* the same address as scratch, for the asm blocks */
    u8 *vertexRows;
    u8 *scratch;
    u8 *normalRows;
    int stackIndex;


    stackIndex = g_OpScratchStackIdx;
    {
        EE_PTR(u8) *scratchStack = g_OpScratchStack.cursor;
        scratch = EE_GET(u8 *, scratchStack[stackIndex]);
        stackIndex++;
        g_OpScratchStackIdx = stackIndex;
        blockScratch = scratch;
        scratchStack[stackIndex] = EE_PUT(scratch + MODEL_SCRATCH_SIZE);
    }
    request = op_md_spr_init(omd, request, scratch);
    MODEL_CLEAR_COUNTERS(blockScratch);

    OP_MD_SETUP_COLOR_SPECULAR(request, blockScratch);

    /* transformed vertices and lit normals in the work buffer, 16 bytes each */
    {
        u8 *vertices = EE_GET(u8 *, request->workBuffer);
        u8 *normals;
        u32 flags;
        vertexCount = (u16)omd->vc;
        normals = vertices + (omd->vc << 4);
        MODEL_RENDER(scratch)->vertices = EE_PUT(vertices);
        MODEL_RENDER(scratch)->normals = EE_PUT(normals);
        flags = request->flags;
        if (!(flags & MODEL_REQ_POINT_LIGHTS)) {
            if ((flags | omd->flag) & MODEL_REQ_FLOAT_VERTICES) {
                OP_MD_TRANSFORM_VERTS_DUAL(omd, request, blockScratch);
            } else {
                OP_MD_TRANSFORM_VERTS_S16(omd, request, blockScratch);
            }
            if (omd->nc != 0) {
                if (!(flags & MODEL_REQ_UNLIT)) {
                    normalDst = EE_GET(u8 *, MODEL_RENDER(scratch)->normals);
                    op_matrix_light4_vector(localLights[0].vectors, EE_GET(struct Vec4 *, request->lightPositions), EE_GET(void *, request->localMatrix));
                    OP_MD_LOAD_LIGHT_MATRICES(localLights[0].vectors, request);
                    {
                        u8 *normalSrc = EE_GET(void *, request->geometry.normals);
                        for (count = omd->nc; count > 0; count--) {
                            OP_MD_LIGHT_NORMAL_S16(normalSrc, normalDst);
                            normalDst += 0x10;
                            normalSrc += 6;
                        }
                    }
                } else {
                    op_md_white_vectors(omd, (sptr)request, MODEL_RENDER(scratch));
                }
            }
        } else {
            /* four point lights: the light depends on the position, so vertices and normals go together */
            u32 modelFlags = omd->flag;
            u8 *vertexDst = vertices;
            normalDst = normals;
            if ((flags | modelFlags) & MODEL_REQ_FLOAT_VERTICES) {
                if (modelFlags & OMD_NORMAL_INDEX) {
                    OP_MD_TRANSFORM_POINT_LIGHT(request, omd, vertexCount, normalDst, vertexDst);
                } else {
                    op_md_vertex_point4_float(omd, request, scratch);
                }
            } else {
                op_md_vertex_point4_s16(omd, request, scratch);
            }
        }

        vertexRows = EE_GET(u8 *, MODEL_RENDER(scratch)->vertices);
        normalRows = EE_GET(u8 *, MODEL_RENDER(scratch)->normals);
        prim = omdPrimitives(omd);
        OP_MD_LOAD_CLIP_BOUNDS(&g_OpClipBounds);
    }

    /* One pass per group of primitives. The type is read once in front of the loop and once at the end of each pass; the end
     * mark goes to default, which closes the model. */
    groupType = prim->ptype;
    for (;;) {
        switch (groupType) {
        case OMD_G3:
        case OMD_G3L:
            MODEL_RENDER(scratch)->primitiveTag.tag = MODEL_PRIM_TAG(MODEL_TRIANGLE, 6);
            MODEL_RENDER(scratch)->primitiveTag.registers = MODEL_REGS_TRI;
            OP_MD_KICK_STATE(blockScratch);
            {
                s32 type;
                count = omdPrimCount(prim);
                g_OpDrawStats.submittedTriangles += count;
                type = prim->ptype;
                prim++;
                if (type == OMD_G3L) {
                    goto lit_tri_untex; /* DEBT(GOTO): the drawing written in its case is 417 instructions off */
                }
            }
            OP_MD_DRAW_DIRECT_TRI_UNTEX(prim, count, blockScratch, vertexRows);
            break;

        case OMD_GT3:
        case OMD_GT3L:
            {
                MODEL_RENDER(scratch)->primitiveTag.tag = MODEL_PRIM_TAG(MODEL_TRIANGLE | GS_PRIM_TEXTURED, 9);
                MODEL_DRAW(scratch)->tex0.words[0] = MODEL_TEX0_LOW(prim, request);
                MODEL_RENDER(scratch)->primitiveTag.registers = MODEL_REGS_TEX_TRI;
                MODEL_DRAW(scratch)->tex0.words[1] = MODEL_TEX0_HIGH(prim, request);
                OP_MD_UV_SCROLL_KICK_FROM_REQ(blockScratch, g_OpTexSizeTable, request);
            }
            {
                s32 type;
                count = omdPrimCount(prim);
                g_OpDrawStats.submittedTriangles += count;
                type = prim->ptype;
                prim++;
                if (type == OMD_GT3L) {
                    goto lit_tri_tex; /* DEBT(GOTO): the drawing written in its case is 485 instructions off */
                }
            }
            OP_MD_DRAW_DIRECT_TRI_TEX(prim, count, blockScratch, vertexRows);
            break;

        case OMD_G4:
        case OMD_G4L:
            MODEL_RENDER(scratch)->primitiveTag.tag = MODEL_PRIM_TAG(MODEL_QUAD, 8);
            MODEL_RENDER(scratch)->primitiveTag.registers = MODEL_REGS_QUAD;
            OP_MD_KICK_STATE(blockScratch);
            count = omdPrimCount(prim);
            g_OpDrawStats.submittedQuads += count;
            {
                s32 type = prim->ptype;
                prim++;
                if (type == OMD_G4L) {
                    goto lit_quad_untex; /* DEBT(GOTO): the drawing written in its case is 475 instructions off */
                }
            }
            OP_MD_DRAW_DIRECT_QUAD_UNTEX(prim, count, blockScratch, vertexRows);
            break;

        case OMD_GT4:
        case OMD_GT4L:
            {
                MODEL_RENDER(scratch)->primitiveTag.tag = MODEL_PRIM_TAG(MODEL_QUAD | GS_PRIM_TEXTURED, 12);
                MODEL_DRAW(scratch)->tex0.words[0] = MODEL_TEX0_LOW(prim, request);
                MODEL_RENDER(scratch)->primitiveTag.registers = MODEL_REGS_TEX_QUAD;
                MODEL_DRAW(scratch)->tex0.words[1] = MODEL_TEX0_HIGH(prim, request);
                OP_MD_UV_SCROLL_KICK_FROM_REQ(blockScratch, g_OpTexSizeTable, request);
            }
            count = omdPrimCount(prim);
            g_OpDrawStats.submittedQuads += count;
            {
                s32 type = prim->ptype;
                prim++;
                if (type == OMD_GT4L) {
                    goto lit_quad_tex; /* DEBT(GOTO): the drawing written in its case is 565 instructions off */
                }
            }
            OP_MD_DRAW_DIRECT_QUAD_TEX(prim, count, blockScratch, vertexRows);
            break;

        case OMD_EXTENDED_G3:
            {
                s32 records = prim->pc; /* DEBT(FAKE): copied to count below; read into count at once 4 instructions off */
                if (records == 0) {
                    prim += sizeof(OmdExtendedGroup) / sizeof(*prim);
                    break;
                }
                MODEL_RENDER(scratch)->primitiveTag.tag = MODEL_PRIM_TAG(MODEL_TRIANGLE, 6);
                MODEL_RENDER(scratch)->primitiveTag.registers = MODEL_REGS_TRI;
                OP_MD_KICK_STATE(blockScratch);
                {
                    count = records;
                    prim += sizeof(OmdExtendedGroup) / sizeof(*prim);
                    g_OpDrawStats.submittedTriangles += count;
                }
            }
            OP_MD_DRAW_DIRECT_TRI_UNTEX_20(prim, count, blockScratch, vertexRows);
            break;

        case OMD_EXTENDED_GT3:
            if (prim->pc == 0) {
                prim += sizeof(OmdExtendedGroup) / sizeof(*prim);
                break;
            }
            {
                MODEL_RENDER(scratch)->primitiveTag.tag = MODEL_PRIM_TAG(MODEL_TRIANGLE | GS_PRIM_TEXTURED, 9);
                MODEL_DRAW(scratch)->tex0.words[0] = MODEL_TEX0_LOW(prim, request);
                MODEL_RENDER(scratch)->primitiveTag.registers = MODEL_REGS_TEX_TRI;
                MODEL_DRAW(scratch)->tex0.words[1] = MODEL_TEX0_HIGH(prim, request);
            }
            OP_MD_OT_UV_SCROLL_FROM_REQ(blockScratch, g_OpTexSizeTable, request);
            {
                u64 secondTex0;
                MODEL_DRAW(scratch)->dma.tag = DMA_TAG_END(6);
                MODEL_DRAW(scratch)->gif.tag = MODEL_AD_TAG(5);
                MODEL_EXTRA(scratch)->clamp.data = ((OmdExtendedGroup *)prim)->clamp;
                secondTex0 = ((OmdExtendedGroup *)prim)->tex0;
                if (secondTex0 == 0) {
                    secondTex0 = ((ModelPackedTex *)scratch)->tex0.data;
                }
                MODEL_EXTRA(scratch)->tex0.data = secondTex0;
                MODEL_EXTRA(scratch)->tex0.reg = GS_REG_TEX0_1;
            }
            func_002B37A0(); /* empty */
            OP_MD_KICK_STATE(blockScratch);
            {
                count = omdPrimCount(prim);
                prim += sizeof(OmdExtendedGroup) / sizeof(*prim);
                g_OpDrawStats.submittedTriangles += count;
            }
            OP_MD_DRAW_DIRECT_TRI_TEX_22(prim, count, blockScratch, vertexRows, normalRows);
            break;

        lit_tri_untex:
            OP_MD_DRAW_DIRECT_TRI_UNTEX_LIT(prim, count, blockScratch, vertexRows, normalRows);
            break;

        lit_tri_tex:
            OP_MD_DRAW_DIRECT_TRI_TEX_LIT(prim, count, blockScratch, vertexRows, normalRows);
            break;

        lit_quad_untex:
            OP_MD_DRAW_DIRECT_QUAD_UNTEX_LIT(prim, count, blockScratch, vertexRows, normalRows);
            break;

        lit_quad_tex:
            OP_MD_DRAW_DIRECT_QUAD_TEX_LIT(prim, count, blockScratch, vertexRows, normalRows);
            break;

        default:
            opMdAddDrawn(MODEL_RENDER(scratch));
            dmaWaitGif();
            opMdPopScratch();
            return EE_GET(u8 *, MODEL_RENDER(scratch)->state.request.packet);
        }
        groupType = prim->ptype;
    }
}

/* op_md_path3 with the fog of op_md_prim_ot_fog: only the four types without light, and no extended groups. */
u8 *op_md_path3_fog(OmdH *omd, OpMdDrawReq *sourceRequest)
{
    u32 stackPad[40]; /* DEBT(PADDING): 32 bytes that nothing uses, as in op_md_path3, and 0x80, the size of its lightMatrices */
    s32 count;
    u8 *vertexRows;
    OmdPrimH *prim;
    u8 *blockScratch; /* the same address as scratch, for the asm blocks */
    u8 *scratch;
    OpMdDrawReq *request;
    u8 *fogRows;
    GsEnvPacket *initEnv;
    GsEnvPacket *packetEnv;


    {
        int stackIndex = g_OpScratchStackIdx;
        EE_PTR(u8) *scratchStack = g_OpScratchStack.cursor;

        scratch = EE_GET(u8 *, scratchStack[stackIndex]);
        stackIndex++;
        g_OpScratchStackIdx = stackIndex;
        blockScratch = scratch;
        scratchStack[stackIndex] = EE_PUT(scratch + MODEL_SCRATCH_SIZE);
    }
    request = &MODEL_RENDER(scratch)->state.request;
    /* the request, copied to the scratchpad and completed */
    opMdCopyRequest(request, (u8 *)sourceRequest);
    sourceRequest = request; /* the blocks below read the copy */
    MODEL_CLEAR_COUNTERS(blockScratch);
    OP_MD_RESOLVE_GEOMETRY(request, omd, EE_GET(void *, request->geometry.points));
    OP_MD_SETUP_COLOR_SPECULAR(request, blockScratch);

    /* transformed vertices and one fog value for each in the work buffer, 16 bytes each */
    {
        u8 *vertices = EE_GET(u8 *, request->workBuffer);
        u8 *fog;

        MODEL_RENDER(scratch)->vertices = EE_PUT(vertices);
        fog = vertices + (omd->vc << 4);
        MODEL_RENDER(scratch)->fog = EE_PUT(fog);
        OP_MD_TRANSFORM_VERTS_S16_FOG(omd, sourceRequest, blockScratch, g_OpFogParam);
        vertexRows = vertices;
        fogRows = fog;
    }

    /* the settings of the model */
    initEnv = &g_GsEnvInitPacket;
    packetEnv = &g_OpMdGsEnvPacket;
    prim = omdPrimitives(omd);
    opMdBeginSettings(MODEL_DRAW(scratch), DMA_TAG_END(5), MODEL_AD_TAG(4), GIF_REGS_AD(4));

    OP_MD_SET_BLEND(MODEL_DRAW(scratch), request, omd);
    opMdSetZbuf(&MODEL_COMPACT(scratch)->zbuf, request, initEnv, packetEnv);
    OP_MD_SET_CLAMP(MODEL_COMPACT(scratch), omd);

    OP_MD_LOAD_CLIP_BOUNDS(&g_OpClipBounds);

    /* one case per type of group, up to the end mark */
next_prim:
    switch (prim->ptype) {
    case OMD_G3:
        MODEL_RENDER(scratch)->primitiveTag.tag = MODEL_PRIM_TAG(MODEL_TRIANGLE | GS_PRIM_FOG, 6);
        MODEL_RENDER(scratch)->primitiveTag.registers = MODEL_REGS_TRI;
        OP_MD_KICK_STATE(blockScratch);
        count = omdPrimCount(prim);
        g_OpDrawStats.submittedTriangles += count;
        prim++;
        OP_MD_DRAW_FOG_TRI_UNTEX(prim, count, blockScratch, vertexRows, fogRows);
        goto next_prim; /* goto: state machine, not a loop (docs/GOTO_EVIDENCE.md) */

    case OMD_GT3:
        MODEL_RENDER(scratch)->primitiveTag.tag = MODEL_PRIM_TAG(MODEL_TRIANGLE | GS_PRIM_TEXTURED | GS_PRIM_FOG, 9);
        MODEL_RENDER(scratch)->primitiveTag.registers = MODEL_REGS_TEX_TRI;
        MODEL_DRAW(scratch)->tex0.words[0] = MODEL_TEX0_LOW(prim, request);
        MODEL_DRAW(scratch)->tex0.words[1] = MODEL_TEX0_HIGH(prim, request);
        OP_MD_UV_SCROLL_KICK_FROM_REQ(blockScratch, g_OpTexSizeTable, request);
        count = omdPrimCount(prim);
        g_OpDrawStats.submittedTriangles += count;
        prim++;
        OP_MD_DRAW_FOG_TRI_TEX(prim, count, blockScratch, vertexRows, fogRows);
        goto next_prim; /* goto: state machine, not a loop (docs/GOTO_EVIDENCE.md) */

    case OMD_G4:
        MODEL_RENDER(scratch)->primitiveTag.tag = MODEL_PRIM_TAG(MODEL_QUAD | GS_PRIM_FOG, 8);
        MODEL_RENDER(scratch)->primitiveTag.registers = MODEL_REGS_QUAD;
        OP_MD_KICK_STATE(blockScratch);
        count = omdPrimCount(prim);
        g_OpDrawStats.submittedQuads += count;
        prim++;
        OP_MD_DRAW_FOG_QUAD_UNTEX(prim, count, blockScratch, vertexRows, fogRows);
        goto next_prim; /* goto: state machine, not a loop (docs/GOTO_EVIDENCE.md) */

    case OMD_GT4:
        MODEL_RENDER(scratch)->primitiveTag.tag = MODEL_PRIM_TAG(MODEL_QUAD | GS_PRIM_TEXTURED | GS_PRIM_FOG, 12);
        MODEL_RENDER(scratch)->primitiveTag.registers = MODEL_REGS_TEX_QUAD;
        MODEL_DRAW(scratch)->tex0.words[0] = MODEL_TEX0_LOW(prim, request);
        MODEL_DRAW(scratch)->tex0.words[1] = MODEL_TEX0_HIGH(prim, request);
        OP_MD_UV_SCROLL_KICK_FROM_REQ(blockScratch, g_OpTexSizeTable, request);
        count = omdPrimCount(prim);
        g_OpDrawStats.submittedQuads += count;
        prim++;
        OP_MD_DRAW_FOG_QUAD_TEX(prim, count, blockScratch, vertexRows, fogRows);
        goto next_prim; /* goto: state machine, not a loop (docs/GOTO_EVIDENCE.md) */

    default:
        break;
    }

    opMdAddDrawn(MODEL_RENDER(scratch));
    dmaWaitGif();
    opMdPopScratch();
    return EE_GET(u8 *, MODEL_RENDER(scratch)->state.request.packet);
}

/* op_md_path3 with clipping: a face that crosses an edge of the view is cut there and sent as a triangle fan, where the
 * other drawers send or drop whole faces. The drawing blocks get the rows as read where they want those on the screen, as
 * in the original. They look for the back side and for the edges of the view with them, so nearly every face takes the way
 * of a cut one, which projects its corners itself. Needs request.viewMatrix for the clip matrix, and keeps three rows per vertex:
 * on the screen, as read, and in clip space. The colours are not lit. */
u8 *op_md_path3_clip(OmdH *omd, OpMdDrawReq *sourceRequest)
{
    void *specularOrRows;
    u_long128 *matrix;
    float *clipMatrix;
    u8 *vertexSource;
    s32 count;
    u8 *blockScratch; /* the same address as scratch, for the asm blocks */
    u8 *scratch;
    OpMdDrawReq *request;
    u32 reserved;
    OmdPrimH *prim;
    u8 *rawRows;
    u32 colorOrBias; /* The colour, then the offset on z. */
    int stackIndex;


    stackIndex = g_OpScratchStackIdx;
    {
        EE_PTR(u8) *scratchStack = g_OpScratchStack.cursor;
        scratch = EE_GET(u8 *, scratchStack[stackIndex]);
        stackIndex++;
        g_OpScratchStackIdx = stackIndex;
        blockScratch = scratch;
        request = &MODEL_RENDER(scratch)->state.request;
        scratchStack[stackIndex] = EE_PUT(scratch + MODEL_SCRATCH_SIZE);
    }

    /* the request, copied to the scratchpad and completed */
    opMdCopyRequest(request, (u8 *)sourceRequest);
    MODEL_CLEAR_COUNTERS(blockScratch);

    {
        u8 *points = EE_GET(void *, request->geometry.points);
        if (points == 0) {
            vertexSource = (u8 *)omd + omd->va;
        } else {
            vertexSource = points;
        }
    }
    {
        void *table = EE_GET(void *, request->geometry.normals);
        u8 *normalSource;

        if (table == 0) {
            normalSource = (u8 *)omd + omd->na;
        } else {
            normalSource = table;
        }
        request->geometry.normals = EE_PUT(normalSource);
    }
    request->geometry.points = EE_PUT(vertexSource);

    colorOrBias = request->color.packed;
    OP_MD_UNPACK_COLOR(colorOrBias);
    OP_MD_STORE_COLOR(blockScratch);
    specularOrRows = &request->specular;
    OP_MD_UNPACK_SPECULAR(specularOrRows, blockScratch);

    /* clip matrix: a projection behind request.viewMatrix. The two numbers fit planes at 1 and 65536 (a guess): (f + n) / (f - n), 2fn / (f - n) */
    clipMatrix = MODEL_RENDER(scratch)->clipMatrix.matrix.flat;
    {
        float one = 1.0f;
        op_unit_m(clipMatrix);
        MODEL_RENDER(scratch)->clipMatrix.matrix.flat[0] = ffxWide;
        clipMatrix[5] = one;
        clipMatrix[11] = one;
        clipMatrix[15] = 0.0f;
        clipMatrix[10] = 1.000030517578125f;
        clipMatrix[14] = -2.000030517578125f;
        op_mul_m(clipMatrix, clipMatrix, EE_GET(void *, request->viewMatrix));
    }

    {
        u8 *screenRows = EE_GET(void *, request->workBuffer);
        sptr vertexCount;
        u8 *clipRows;
        sptr bytesOrMatrix; /* the size of one set of rows, then the clip matrix */
        matrix = EE_GET(u_long128 *, request->matrix);
        colorOrBias = 0;

        /* three rows per vertex in the work buffer: on the screen, as read, in clip space */
        MODEL_RENDER(scratch)->normals = EE_PUT(screenRows);
        {
            s32 clipOffset EE_ONLY();
            vertexCount = omd->vc;
            MODEL_RENDER(scratch)->modelMatrix.row[0] = matrix[0];
            bytesOrMatrix = vertexCount << 4;
            clipOffset = vertexCount << 5;
            specularOrRows = screenRows + bytesOrMatrix;
            clipRows = screenRows + clipOffset;
            MODEL_RENDER(scratch)->vertices = EE_PUT(specularOrRows);
            MODEL_RENDER(scratch)->modelMatrix.row[1] = matrix[1];
            MODEL_RENDER(scratch)->clip = EE_PUT(clipRows);
        }
        {
            u32 requestFlags = request->flags;
            u32 modelFlags;
            u8 *src;
            u8 *screenDst;
            u8 *clipDst;
            u8 *rawDst;
            MODEL_RENDER(scratch)->modelMatrix.row[2] = matrix[2];
            modelFlags = omd->flag;
            MODEL_RENDER(scratch)->modelMatrix.row[3] = matrix[3];
            if ((requestFlags | modelFlags) & MODEL_REQ_FLOAT_VERTICES) {
                s32 remaining;

                bytesOrMatrix = (sptr)clipMatrix;
                src = vertexSource;
                screenDst = screenRows;
                clipDst = clipRows;
                rawDst = specularOrRows;
                OP_MD_LOAD_CLIP_MTX(matrix, (float *)bytesOrMatrix, colorOrBias);
                for (remaining = vertexCount; remaining > 0; remaining--) {
                    OP_MD_TRANSFORM_CLIP_VERT_F32(src, screenDst, rawDst, clipDst);
                    src += 0x10;
                    screenDst += 0x10;
                    rawDst += 0x10;
                    clipDst += 0x10;
                }
            } else {
                s32 remaining;

                bytesOrMatrix = (sptr)clipMatrix;
                src = vertexSource;
                screenDst = screenRows;
                clipDst = clipRows;
                rawDst = specularOrRows;
                OP_MD_LOAD_CLIP_MTX(matrix, (float *)bytesOrMatrix, colorOrBias);
                remaining = vertexCount;
                if (remaining > 0) {
                    do {
                        OP_MD_TRANSFORM_CLIP_VERT_S16(src, screenDst, rawDst, clipDst);
                        src += 0x6;
                        screenDst += 0x10;
                        rawDst += 0x10;
                        clipDst += 0x10;
                        remaining--;
                    } while (remaining > 0);
                }
            }
        }

        /* the settings of the model */
        {
            GsEnvPacket *initEnv;
            GsEnvPacket *packetEnv;
            prim = omdPrimitives(omd);
            rawRows = EE_GET(u8 *, MODEL_RENDER(scratch)->vertices);
            initEnv = &g_GsEnvInitPacket;
            packetEnv = &g_OpMdGsEnvPacket;
            opMdBeginSettings(MODEL_DRAW(scratch), DMA_TAG_END(5), MODEL_AD_TAG(4), GIF_REGS_AD(4));
            OP_MD_SET_BLEND(MODEL_DRAW(scratch), request, omd);
            opMdSetZbuf(&MODEL_COMPACT(scratch)->zbuf, request, initEnv, packetEnv);
            if (omd->flag & OMD_TEXTURE_REPEAT) {

                /* DEBT(FAKE): 40 empty statements extend the live range so GCC assigns fp to the clip address; without them 24 instructions off. */
#define EMPTY10 (void)0;     \
                EMPTY10 EMPTY10 EMPTY10 EMPTY10
#undef EMPTY10
                MODEL_COMPACT(scratch)->clamp.data = GS_CLAMP_REPEAT;
            } else {
                MODEL_COMPACT(scratch)->clamp.data = GS_CLAMP_EDGE;
            }
            MODEL_COMPACT(scratch)->clamp.reg = GS_REG_CLAMP_1;
            OP_MD_LOAD_CLIP_BOUNDS(&g_OpClipBounds);
        }
    }

    /* one case per type of group, up to the end mark */
next_prim:
    switch (prim->ptype) {
    case OMD_G3:
    case OMD_G3L:
        MODEL_RENDER(scratch)->primitiveTag.tag = MODEL_VERTEX_TAG(MODEL_TRIANGLE, 2);
        MODEL_RENDER(scratch)->clipTag.tag = MODEL_VERTEX_TAG(MODEL_CLIPPED, 2);
        MODEL_RENDER(scratch)->primitiveTag.registers = MODEL_REGS_VERTEX;
        MODEL_RENDER(scratch)->clipTag.registers = MODEL_REGS_VERTEX;
        OP_MD_KICK_STATE(blockScratch);
        count = omdPrimCount(prim);
        g_OpDrawStats.submittedTriangles += count;
        prim++;
        OP_MD_DRAW_CLIP_TRI_UNTEX(prim, count, blockScratch, rawRows);
        goto next_prim; /* DEBT(GOTO): for(;;)+switch dispatch likely original */

    case OMD_GT3:
    case OMD_GT3L:
        {
            u64 registerList = MODEL_REGS_TEX_VERTEX;
            MODEL_DRAW(scratch)->tex0.words[0] = MODEL_TEX0_LOW(prim, request);
            MODEL_RENDER(scratch)->primitiveTag.tag = MODEL_VERTEX_TAG(MODEL_TRIANGLE | GS_PRIM_TEXTURED, 3);
            MODEL_RENDER(scratch)->primitiveTag.registers = registerList;
            MODEL_RENDER(scratch)->clipTag.tag = MODEL_VERTEX_TAG(MODEL_CLIPPED | GS_PRIM_TEXTURED, 3);
            MODEL_DRAW(scratch)->tex0.words[1] = MODEL_TEX0_HIGH(prim, request);
            MODEL_RENDER(scratch)->clipTag.registers = registerList;
            OP_MD_UV_SCROLL_KICK_FROM_REQ(blockScratch, g_OpTexSizeTable, request);
        }
        count = omdPrimCount(prim);
        g_OpDrawStats.submittedTriangles += count;
        prim++;
        OP_MD_DRAW_CLIP_TRI_TEX(prim, count, blockScratch, rawRows);
        goto next_prim; /* DEBT(GOTO): for(;;)+switch dispatch likely original */

    case OMD_G4:
    case OMD_G4L:
        MODEL_RENDER(scratch)->primitiveTag.tag = MODEL_VERTEX_TAG(MODEL_QUAD, 2);
        MODEL_RENDER(scratch)->clipTag.tag = MODEL_VERTEX_TAG(MODEL_CLIPPED, 2);
        MODEL_RENDER(scratch)->primitiveTag.registers = MODEL_REGS_VERTEX;
        MODEL_RENDER(scratch)->clipTag.registers = MODEL_REGS_VERTEX;
        OP_MD_KICK_STATE(blockScratch);
        count = omdPrimCount(prim);
        g_OpDrawStats.submittedQuads += count;
        prim++;
        OP_MD_DRAW_CLIP_QUAD_UNTEX(prim, count, blockScratch, rawRows);
        goto next_prim; /* DEBT(GOTO): for(;;)+switch dispatch likely original */

    case OMD_GT4:
    case OMD_GT4L:
        {
            u64 registerList = MODEL_REGS_TEX_VERTEX;
            MODEL_DRAW(scratch)->tex0.words[0] = MODEL_TEX0_LOW(prim, request);
            MODEL_RENDER(scratch)->primitiveTag.tag = MODEL_VERTEX_TAG(MODEL_QUAD | GS_PRIM_TEXTURED, 3);
            MODEL_RENDER(scratch)->primitiveTag.registers = registerList;
            MODEL_RENDER(scratch)->clipTag.tag = MODEL_VERTEX_TAG(MODEL_CLIPPED | GS_PRIM_TEXTURED, 3);
            MODEL_DRAW(scratch)->tex0.words[1] = MODEL_TEX0_HIGH(prim, request);
            MODEL_RENDER(scratch)->clipTag.registers = registerList;
            OP_MD_UV_SCROLL_KICK_FROM_REQ(blockScratch, g_OpTexSizeTable, request);
        }
        count = omdPrimCount(prim);
        g_OpDrawStats.submittedQuads += count;
        prim++;
        OP_MD_DRAW_CLIP_QUAD_TEX(prim, count, blockScratch, rawRows);
        goto next_prim; /* DEBT(GOTO): for(;;)+switch dispatch likely original */

    default:
        break;
    }

    opMdAddDrawn(MODEL_RENDER(scratch));
    OP_MD_WAIT_GIF_DMA();
    opMdPopScratch();
    return EE_GET(u8 *, MODEL_RENDER(scratch)->state.request.packet);
}

/* Draws a model through the ordering table as one unit: settings and faces are collected in one chain in request.packet,
 * which goes into the bucket for the depth of the origin of request.secondMatrix. The faces are not sorted among each
 * other. The normals are lit, but no block reads the result; a group of a type with L stops with an error message. */
u8 *op_md_one8(OmdH *omd, OpMdDrawReq *sourceRequest)
{
    u32 stackPad[8]; /* DEBT(PADDING): 32 bytes of the frame that nothing uses */
    ModelLightTable localLights[2]; /* Only the first table is filled. */
    u8 *blockScratch; /* the same address as scratch, for the asm blocks */
    u8 *vertexRows;
    u8 *scratch;
    OpMdDrawReq *request;
    u8 *normalRows;
    s32 count;
    OmdPrimH *prim;
    s32 groupType;
    GsEnvPacket *initEnv;
    GsEnvPacket *packetEnv;

    if (op_md_packet_size_check(omd, EE_GET(u8 *, sourceRequest->packet), 1) != 0) {
        return EE_GET(u8 *, sourceRequest->packet);
    }
    {
        int stackIndex = g_OpScratchStackIdx;
        EE_PTR(u8) *scratchStack = g_OpScratchStack.cursor;

        scratch = EE_GET(u8 *, scratchStack[stackIndex]);
        stackIndex++;
        g_OpScratchStackIdx = stackIndex;
        blockScratch = scratch;
        request = &MODEL_RENDER(scratch)->state.request;
        scratchStack[stackIndex] = EE_PUT(scratch + MODEL_SCRATCH_SIZE_OT);
    }
    /* the request, copied to the scratchpad and completed */
    opMdCopyRequest(request, (u8 *)sourceRequest);
    sourceRequest = request; /* the blocks below read the copy */
    MODEL_CLEAR_COUNTERS(blockScratch);
    {
        void *points = EE_GET(void *, request->geometry.points);

        request->packet = EE_PUT(OT_PACKET_START(EE_GET(u8 *, request->packet)));
        OP_MD_RESOLVE_GEOMETRY(request, omd, points);
    }

    OP_MD_SETUP_COLOR_SPECULAR(request, blockScratch);

    /* transformed vertices and lit normals in the work buffer, 16 bytes each */
    {
        u8 *vertices = EE_GET(u8 *, request->workBuffer);
        u8 *normals = vertices + (omd->vc << 4);
        u32 flags;

        MODEL_RENDER(scratch)->vertices = EE_PUT(vertices);
        MODEL_RENDER(scratch)->normals = EE_PUT(normals);
        flags = request->flags;
        if (!(flags & MODEL_REQ_POINT_LIGHTS)) {
            OP_MD_TRANSFORM_VERTS_S16(omd, sourceRequest, blockScratch);
            if (omd->nc != 0 && !(flags & MODEL_REQ_UNLIT)) {
                OP_MD_LIGHT_NORMALS(omd, request, localLights[0].vectors, normals, count);
            }
        } else {
            if (request->secondMatrix == 0) {
                request->secondMatrix = request->matrix;
            }
            op_md_vertex_point4_s16(omd, request, scratch);
        }
    }

    {
        u8 *vertices = EE_GET(u8 *, MODEL_RENDER(scratch)->vertices);
        u8 *normals = EE_GET(u8 *, MODEL_RENDER(scratch)->normals);
        vertexRows = vertices;
        normalRows = normals;
        prim = omdPrimitives(omd);
        initEnv = &g_GsEnvInitPacket;
        packetEnv = &g_OpMdGsEnvPacket;
    }
    /* the settings of the model */
    opMdBeginSettings(MODEL_DRAW(scratch), DMA_TAG_NEXT(0), MODEL_AD_TAG(5), GIF_REGS_AD(5));

    OP_MD_SET_BLEND(MODEL_DRAW(scratch), request, omd);
    MODEL_FULL(scratch)->test = gsEnvQuad(&packetEnv->test);
    opMdSetZbuf(&MODEL_FULL(scratch)->zbuf, request, initEnv, packetEnv);
    OP_MD_SET_CLAMP(MODEL_FULL(scratch), omd);
    MODEL_RENDER(scratch)->adTag.tag = MODEL_AD_TAG(1);
    MODEL_RENDER(scratch)->adTag.registers = GIF_REGS_AD(1);
    OP_MD_LOAD_CLIP_BOUNDS(&g_OpClipBounds);
    MODEL_RENDER(scratch)->orderingTable = EE_PUT(g_OpModelOrderingTable);

    OP_MD_INIT_ONE8_OT(blockScratch);

    /* One pass per group of primitives. The type is read once in front of the loop and once at the end of each pass; the end
     * mark goes to default, which closes the model. */
    groupType = prim->ptype;
    for (;;) {
        switch (groupType) {
        case OMD_G3:
        case OMD_G3L:
            MODEL_RENDER(scratch)->primitiveTag.tag = MODEL_PRIM_TAG(MODEL_TRIANGLE, 6);
            MODEL_RENDER(scratch)->primitiveTag.registers = MODEL_REGS_TRI;
            count = omdPrimCount(prim);
            g_OpDrawStats.submittedTriangles += count;
            if (prim->ptype == OMD_G3L) {
                goto prim_err; /* goto: the error call is shared by four cases; written out in each case it is 18 instructions off */
            }
            prim++;
            OP_MD_DRAW_ONE8_TRI_UNTEX(prim, count, blockScratch, vertexRows, normalRows);
            break;

        case OMD_GT3:
        case OMD_GT3L:
            MODEL_RENDER(scratch)->primitiveTag.tag = MODEL_PRIM_TAG(MODEL_TRIANGLE | GS_PRIM_TEXTURED, 9);
            MODEL_DRAW(scratch)->tex0.words[0] = MODEL_TEX0_LOW(prim, request);
            MODEL_RENDER(scratch)->primitiveTag.registers = MODEL_REGS_TEX_TRI;
            MODEL_DRAW(scratch)->tex0.words[1] = MODEL_TEX0_HIGH(prim, request);
            OP_MD_OT_UV_SCROLL_FROM_REQ(blockScratch, g_OpTexSizeTable, request);
            count = omdPrimCount(prim);
            g_OpDrawStats.submittedTriangles += count;
            if (prim->ptype == OMD_GT3L) {
                goto prim_err; /* goto: the error call is shared by four cases; written out in each case it is 18 instructions off */
            }
            prim++;
            OP_MD_DRAW_ONE8_TRI_TEX(prim, count, blockScratch, vertexRows, normalRows);
            break;

        case OMD_G4:
        case OMD_G4L:
            MODEL_RENDER(scratch)->primitiveTag.tag = MODEL_PRIM_TAG(MODEL_QUAD, 8);
            MODEL_RENDER(scratch)->primitiveTag.registers = MODEL_REGS_QUAD;
            count = omdPrimCount(prim);
            g_OpDrawStats.submittedQuads += count;
            if (prim->ptype == OMD_G4L) {
                goto prim_err; /* goto: the error call is shared by four cases; written out in each case it is 18 instructions off */
            }
            prim++;
            OP_MD_DRAW_ONE8_QUAD_UNTEX(prim, count, blockScratch, vertexRows, normalRows);
            break;

        case OMD_GT4:
        case OMD_GT4L:
            MODEL_RENDER(scratch)->primitiveTag.tag = MODEL_PRIM_TAG(MODEL_QUAD | GS_PRIM_TEXTURED, 12);
            MODEL_DRAW(scratch)->tex0.words[0] = MODEL_TEX0_LOW(prim, request);
            MODEL_RENDER(scratch)->primitiveTag.registers = MODEL_REGS_TEX_QUAD;
            MODEL_DRAW(scratch)->tex0.words[1] = MODEL_TEX0_HIGH(prim, request);
            OP_MD_OT_UV_SCROLL_FROM_REQ(blockScratch, g_OpTexSizeTable, request);
            count = omdPrimCount(prim);
            g_OpDrawStats.submittedQuads += count;
            if (prim->ptype != OMD_GT4L) {
                prim++;
                OP_MD_DRAW_ONE8_QUAD_TEX(prim, count, blockScratch, vertexRows, normalRows);
                break;
            }
        prim_err:
            DebugPrintf(g_OpMdOne8LightErrMsg);
            func_002EA328(1); /* does not return */

        default:
            opMdAddDrawn(MODEL_RENDER(scratch));
            OP_MD_FLUSH_ONE8_OT(blockScratch);
            opMdPopScratch();
            return EE_GET(u8 *, MODEL_RENDER(scratch)->state.request.packet) + OT_PACKET_ALIGN;
        }
        groupType = prim->ptype;
    }
}

/* op_md_one8 with the fog of op_md_prim_ot_fog, and without the lighting of normals. */
u8 *op_md_one8_fog(OmdH *omd, OpMdDrawReq *sourceRequest)
{
    u32 stackPad[32]; /* DEBT(PADDING): 0x80 bytes that nothing uses, the size of lightMatrices in op_md_one8 */
    OmdPrimH *prim;
    u8 *vertexRows;
    u8 *blockScratch; /* the same address as scratch, for the asm blocks */
    GsEnvPacket *initEnv;
    GsEnvPacket *packetEnv;
    u8 *fogRows;
    u8 *scratch;
    OpMdDrawReq *request;
    s32 count;

    if (op_md_packet_size_check(omd, EE_GET(u8 *, sourceRequest->packet), 1) != 0) {
        return EE_GET(u8 *, sourceRequest->packet);
    }

    {
        int stackIndex = g_OpScratchStackIdx;
        EE_PTR(u8) *scratchStack = g_OpScratchStack.cursor;

        scratch = EE_GET(u8 *, scratchStack[stackIndex]);
        stackIndex++;
        g_OpScratchStackIdx = stackIndex;
        blockScratch = scratch;
        scratchStack[stackIndex] = EE_PUT(scratch + MODEL_SCRATCH_SIZE_OT);
    }
    request = &MODEL_RENDER(scratch)->state.request;
    /* the request, copied to the scratchpad and completed */
    opMdCopyRequest(request, (u8 *)sourceRequest);
    sourceRequest = request; /* the blocks below read the copy */
    MODEL_CLEAR_COUNTERS(blockScratch);
    {
        void *points = EE_GET(void *, request->geometry.points);
        request->packet = EE_PUT(OT_PACKET_START(EE_GET(u8 *, request->packet)));
        OP_MD_RESOLVE_GEOMETRY(request, omd, points);
    }
    OP_MD_SETUP_COLOR_SPECULAR(request, blockScratch);

    /* transformed vertices and one fog value for each in the work buffer, 16 bytes each */
    {
        u8 *vertices = EE_GET(u8 *, request->workBuffer);
        u8 *fog;

        MODEL_RENDER(scratch)->vertices = EE_PUT(vertices);
        fog = vertices + (omd->vc << 4);
        MODEL_RENDER(scratch)->fog = EE_PUT(fog);
        OP_MD_TRANSFORM_VERTS_S16_FOG(omd, sourceRequest, blockScratch, g_OpFogParam);
        vertexRows = vertices;
        fogRows = fog;
    }

    /* the settings of the model */
    initEnv = &g_GsEnvInitPacket;
    packetEnv = &g_OpMdGsEnvPacket;
    prim = omdPrimitives(omd);
    opMdBeginSettings(MODEL_DRAW(scratch), DMA_TAG_NEXT(0), MODEL_AD_TAG(5), GIF_REGS_AD(5));

    OP_MD_SET_BLEND(MODEL_DRAW(scratch), request, omd);
    MODEL_FULL(scratch)->test = gsEnvQuad(&packetEnv->test);
    opMdSetZbuf(&MODEL_FULL(scratch)->zbuf, request, initEnv, packetEnv);
    OP_MD_SET_CLAMP(MODEL_FULL(scratch), omd);
    MODEL_RENDER(scratch)->adTag.tag = MODEL_AD_TAG(1);
    MODEL_RENDER(scratch)->adTag.registers = GIF_REGS_AD(1);

    OP_MD_LOAD_CLIP_BOUNDS(&g_OpClipBounds);
    MODEL_RENDER(scratch)->orderingTable = EE_PUT(g_OpModelOrderingTable);
    OP_MD_INIT_ONE8_OT(blockScratch);

    /* one case per type of group, up to the end mark */
next_prim:
    switch (prim->ptype) {
    case OMD_G3:
        MODEL_RENDER(scratch)->primitiveTag.tag = MODEL_PRIM_TAG(MODEL_TRIANGLE | GS_PRIM_FOG, 6);
        MODEL_RENDER(scratch)->primitiveTag.registers = MODEL_REGS_TRI;
        count = omdPrimCount(prim);
        g_OpDrawStats.submittedTriangles += count;
        prim++;
        OP_MD_DRAW_ONE8_FOG_TRI_UNTEX(prim, count, blockScratch, vertexRows, fogRows);
        goto next_prim; /* goto: state machine, not a loop (docs/GOTO_EVIDENCE.md) */

    case OMD_GT3:
        MODEL_RENDER(scratch)->primitiveTag.tag = MODEL_PRIM_TAG(MODEL_TRIANGLE | GS_PRIM_TEXTURED | GS_PRIM_FOG, 9);
        MODEL_RENDER(scratch)->primitiveTag.registers = MODEL_REGS_TEX_TRI;
        MODEL_DRAW(scratch)->tex0.words[0] = MODEL_TEX0_LOW(prim, request);
        MODEL_DRAW(scratch)->tex0.words[1] = MODEL_TEX0_HIGH(prim, request);
        OP_MD_OT_UV_SCROLL_FROM_REQ(blockScratch, g_OpTexSizeTable, request);
        count = omdPrimCount(prim);
        g_OpDrawStats.submittedTriangles += count;
        prim++;
        OP_MD_DRAW_ONE8_FOG_TRI_TEX(prim, count, blockScratch, vertexRows, fogRows);
        goto next_prim; /* goto: state machine, not a loop (docs/GOTO_EVIDENCE.md) */

    case OMD_G4:
        MODEL_RENDER(scratch)->primitiveTag.tag = MODEL_PRIM_TAG(MODEL_QUAD | GS_PRIM_FOG, 8);
        MODEL_RENDER(scratch)->primitiveTag.registers = MODEL_REGS_QUAD;
        count = omdPrimCount(prim);
        g_OpDrawStats.submittedQuads += count;
        prim++;
        OP_MD_DRAW_ONE8_FOG_QUAD_UNTEX(prim, count, blockScratch, vertexRows, fogRows);
        goto next_prim; /* goto: state machine, not a loop (docs/GOTO_EVIDENCE.md) */

    case OMD_GT4:
        MODEL_RENDER(scratch)->primitiveTag.tag = MODEL_PRIM_TAG(MODEL_QUAD | GS_PRIM_TEXTURED | GS_PRIM_FOG, 12);
        MODEL_RENDER(scratch)->primitiveTag.registers = MODEL_REGS_TEX_QUAD;
        MODEL_DRAW(scratch)->tex0.words[0] = MODEL_TEX0_LOW(prim, request);
        MODEL_DRAW(scratch)->tex0.words[1] = MODEL_TEX0_HIGH(prim, request);
        OP_MD_OT_UV_SCROLL_FROM_REQ(blockScratch, g_OpTexSizeTable, request);
        count = omdPrimCount(prim);
        g_OpDrawStats.submittedQuads += count;
        prim++;
        OP_MD_DRAW_ONE8_FOG_QUAD_TEX(prim, count, blockScratch, vertexRows, fogRows);
        goto next_prim; /* goto: state machine, not a loop (docs/GOTO_EVIDENCE.md) */

    case OMD_G3L:
    case OMD_GT3L:
    case OMD_G4L:
    case OMD_GT4L:
        DebugPrintf(g_OpMdOnefLightErrMsg);
        func_002EA328(1);
        break;

    default:
        break;
    }

    opMdAddDrawn(MODEL_RENDER(scratch));
    OP_MD_FLUSH_ONE8_OT(blockScratch);
    opMdPopScratch();
    return EE_GET(u8 *, MODEL_RENDER(scratch)->state.request.packet) + OT_PACKET_ALIGN;
}

/* Draws one part of a character model (MDC) over PATH3. Only textured triangle groups with the colour in their header;
 * a plain triangle group stops with an error message. Unlike op_md_path3 it adds the light of the scene
 * (op_ffxambient_to_omdambient, op_md_normal_light4_plus_ffx) and always has fog. */
u8 *op_md_chara_path3(OmdH *omd, OpMdDrawReq *sourceRequest)
{
    u32 stackPad[8]; /* DEBT(PADDING): 32 bytes of the frame that nothing uses */
    u8 *requestBytes = (u8 *)sourceRequest; /* the request as given, then its copy in the scratchpad */
    u8 *blockScratch; /* the same address as scratch, for the asm blocks */
    u8 *scratch;
    OpMdDrawReq *request;
    u8 *vertexRows;
    u8 *normalRows;
    s32 count;
    OmdPrimH *prim;
    int stackIndex;

    {
        EE_PTR(u8) *scratchStack;

        stackIndex = g_OpScratchStackIdx;
        scratchStack = g_OpScratchStack.cursor;
        scratch = EE_GET(u8 *, scratchStack[stackIndex]);
        blockScratch = scratch;
        g_OpScratchStackIdx = ++stackIndex;
        scratchStack[stackIndex] = EE_PUT(scratch + MODEL_SCRATCH_SIZE);
        request = &MODEL_RENDER(scratch)->state.request;
    }

    /* the request, copied to the scratchpad and completed */
    opMdCopyRequest(request, requestBytes);
    requestBytes = (u8 *)request;
    MODEL_CLEAR_COUNTERS(blockScratch);
    OP_MD_RESOLVE_GEOMETRY(request, omd, EE_GET(void *, request->geometry.points));

    /* the colours, with the ambient light of the scene */
    {
        u32 color = request->color.packed; /* then the light of the scene */
        u32 *specular;

        OP_MD_UNPACK_COLOR_STORE(color, blockScratch);
        color = op_ffxambient_to_omdambient();
        specular = &request->specular;
        OP_MD_INIT_FOG_SPECULAR(specular, request->baseLevel, color, blockScratch);
    }

    /* two rows per vertex in the work buffer, the normals behind them */
    {
        s32 vertexCount = omd->vc;
        u8 *vertices = EE_GET(u8 *, request->workBuffer);
        u32 flags;

        MODEL_RENDER(scratch)->vertices = EE_PUT(vertices);
        MODEL_RENDER(scratch)->normals = EE_PUT(vertices + (vertexCount << 5));
        flags = request->flags;
        if (!(flags & MODEL_REQ_POINT_LIGHTS)) {
            OP_MD_TRANSFORM_VERTS_CHARA(omd, requestBytes, blockScratch);
            if (omd->nc != 0) {
                if (!(flags & MODEL_REQ_UNLIT)) {
                    op_md_normal_light4_plus_ffx(omd, request, scratch);
                }
            }
        } else {
            op_md_vertex_point4_plus_ffx_fog(omd, request, scratch);
        }
    }

    /* the settings of the model */
    {
        GsEnvPacket *initEnv = &g_GsEnvInitPacket;
        GsEnvPacket *packetEnv = &g_OpMdGsEnvPacket;

        opMdBeginSettings(MODEL_DRAW(scratch), DMA_TAG_END(5), MODEL_AD_TAG(4), GIF_REGS_AD(8));

        prim = omdPrimitives(omd);
        vertexRows = EE_GET(u8 *, MODEL_RENDER(scratch)->vertices);
        normalRows = EE_GET(u8 *, MODEL_RENDER(scratch)->normals);

        OP_MD_SET_BLEND(MODEL_DRAW(scratch), request, omd);
        opMdSetZbuf(&MODEL_COMPACT(scratch)->zbuf, request, initEnv, packetEnv);
        OP_MD_SET_CLAMP(MODEL_COMPACT(scratch), omd);
    }

    OP_MD_LOAD_CLIP_BOUNDS(&g_OpClipBounds);

    /* one case per type of group, up to the end mark */
next_prim:
    switch (prim->ptype) {
    /* not expected in a character model: stop with a message */
    case OMD_G3:
    case OMD_G3L:
        MODEL_RENDER(scratch)->primitiveTag.tag = MODEL_PRIM_TAG(GS_PRIM_TRIANGLE | GS_PRIM_GOURAUD, 6);
        MODEL_RENDER(scratch)->primitiveTag.registers = MODEL_REGS_TRI;
        OpDebugPrintf(g_OpMdCharaPath3Fmt, prim);
        func_002EA328(1);
        break;

    case MDC_TRIANGLE_GROUP:
        MODEL_RENDER(scratch)->primitiveTag.tag = MODEL_PRIM_TAG(MODEL_TRIANGLE | GS_PRIM_TEXTURED | GS_PRIM_FOG, 9);
        MODEL_DRAW(scratch)->tex0.words[0] = MODEL_TEX0_LOW(prim, request);
        MODEL_RENDER(scratch)->primitiveTag.registers = MODEL_REGS_TEX_TRI;
        MODEL_DRAW(scratch)->tex0.words[1] = MODEL_TEX0_HIGH(prim, request);
        OP_MD_UNPACK_PRIM_COLOR(prim, blockScratch);
        OP_MD_UV_SCROLL_KICK_FROM_REQ(blockScratch, g_OpTexSizeTable, request);
        g_OpDrawStats.submittedTriangles += prim->pc;
        count = prim->pc;
        prim += sizeof(OmdExtendedGroup) / sizeof(*prim);
        if (request->flags & MODEL_REQ_UNLIT) {
            OP_MD_DRAW_TRI_UNLIT(prim, count, blockScratch, vertexRows);
        } else {
            OP_MD_DRAW_TRI_LIT(prim, count, blockScratch, vertexRows, normalRows);
        }
        goto next_prim; /* goto: state machine, not a loop (docs/GOTO_EVIDENCE.md) */

    default:
        break;
    }

    opMdAddDrawn(MODEL_RENDER(scratch));
    dmaWaitGif();
    opMdPopScratch();
    return EE_GET(u8 *, MODEL_RENDER(scratch)->state.request.packet);
}

/* Draws a model over PATH3 with the reflection map envTex in place of its own textures. op_md_ref_uv_make computes the
 * coordinates per normal, so the groups need normals: textured types with L, and the triangles of a character model.
 * scale tells how far the place of a vertex moves the coordinates, 4096 for one texel per unit of length.
 * No lighting and no fog; repeats the texture from now on, also for later drawers of the model. */
void op_md_ref_nolight(OmdH *omd, OpMdDrawReq *request, const Oef2Texture *envTex, float scale)
{
    s32 count;
    u8 *scratch;
    u8 *normalRows;
    OmdPrimH *prim;
    u8 *vertexRows;
    Vec4 *envUv; /* behind the normals: first two matrices, then the texture coordinates of each normal in their place */

    scratch = (u8 *)op_spr_alloc(MODEL_SCRATCH_SIZE);
    omd->flag |= OMD_TEXTURE_REPEAT;
    request = op_md_spr_init(omd, request, scratch);

    OP_MD_SETUP_COLOR_SPECULAR(request, scratch);

    envUv = EE_GET(Vec4 *, MODEL_RENDER(scratch)->normals) + omd->nc;
    ((ModelReflectionScratch *)scratch)->envUv = envUv;

    /* transformed vertices, and the place in envTex for every normal */
    OP_MD_TRANSFORM_VERTS_DUAL(omd, request, scratch);
    op_md_ref_uv_make(omd, request, scratch, envUv, (int)scale, envTex->bufferWidth * 16, envTex->bufferHeight * 16);

    prim = omdPrimitives(omd);
    vertexRows = EE_GET(u8 *, MODEL_RENDER(scratch)->vertices);
    normalRows = EE_GET(u8 *, MODEL_RENDER(scratch)->normals);
    OP_MD_LOAD_CLIP_BOUNDS(&g_OpClipBounds);

    /* one case per type of group, up to the end mark */
next_prim:
    switch (prim->ptype) {
    case OMD_GT3L:
        MODEL_RENDER(scratch)->primitiveTag.tag = MODEL_PRIM_TAG(MODEL_TRIANGLE | GS_PRIM_TEXTURED, 9);
        MODEL_RENDER(scratch)->primitiveTag.registers = MODEL_REGS_TEX_TRI;
        ((ModelPackedTex *)scratch)->tex0.data = envTex->header.tex0;
        OP_MD_UV_SCROLL_KICK_FROM_REQ(scratch, g_OpTexSizeTable, request);
        count = omdPrimCount(prim);
        g_OpDrawStats.submittedTriangles += count;
        prim++;
        OP_MD_DRAW_ENV_TRI_VCOL(prim, count, scratch, vertexRows, normalRows);
        goto next_prim; /* goto: state machine, not a loop (docs/GOTO_EVIDENCE.md) */

    case OMD_GT4L:
        MODEL_RENDER(scratch)->primitiveTag.tag = MODEL_PRIM_TAG(MODEL_QUAD | GS_PRIM_TEXTURED, 12);
        MODEL_RENDER(scratch)->primitiveTag.registers = MODEL_REGS_TEX_QUAD;
        ((ModelPackedTex *)scratch)->tex0.data = envTex->header.tex0;
        OP_MD_UV_SCROLL_KICK_FROM_REQ(scratch, g_OpTexSizeTable, request);
        count = omdPrimCount(prim);
        g_OpDrawStats.submittedQuads += count;
        prim++;
        OP_MD_DRAW_ENV_QUAD_VCOL(prim, count, scratch, vertexRows, normalRows);
        goto next_prim; /* goto: state machine, not a loop (docs/GOTO_EVIDENCE.md) */

    case MDC_TRIANGLE_GROUP:
        MODEL_RENDER(scratch)->primitiveTag.tag = MODEL_PRIM_TAG(MODEL_TRIANGLE | GS_PRIM_TEXTURED, 9);
        MODEL_RENDER(scratch)->primitiveTag.registers = MODEL_REGS_TEX_TRI;
        ((ModelPackedTex *)scratch)->tex0.data = envTex->header.tex0;
        OP_MD_UV_SCROLL_KICK_FROM_REQ(scratch, g_OpTexSizeTable, request);
        count = omdPrimCount(prim);
        g_OpDrawStats.submittedTriangles += count;
        prim += sizeof(OmdExtendedGroup) / sizeof(*prim);
        OP_MD_DRAW_ENV_TRI_FLAT(prim, count, scratch, vertexRows, normalRows);
        goto next_prim; /* goto: state machine, not a loop (docs/GOTO_EVIDENCE.md) */

    default:
        break;
    }

    opMdAddDrawn(MODEL_RENDER(scratch));
    dmaWaitGif();
    op_spr_free(MODEL_SCRATCH_SIZE);
}

/* one A+D write, the value in two words */
typedef struct {
    u32 low, high;
    u64 reg;
} ModelGsWrite;

/* The packets of op_md_draw_zbuf in front of the model and behind it */
typedef struct {
    u8 reserved[0x400];
    struct {
        DmaTagPair dma;
        GifPacketTag gif;
        ModelGsWrite test, frame, zbuf;
    } setup;
    u8 pad450[0x30];
    struct {
        DmaTagPair dma;
        GifPacketTag gif;
        u_long128 test, frame, zbuf;
    } restore;
} ModelGsScratch;

/* The number of vertices as the signed value of OmdH. op_md_draw_zbuf needs the call, a cast in place gives other code. */
static inline s16 omdVertexCount(u16 count) { return count; }

/* Draws a model over PATH3 with every vertex at the depth zValue, whatever the depth buffer holds: a packet in front
 * sets TEST, FRAME (with frameMask as write mask) and ZBUF, one behind it restores them. Only the types without light. */
u8 *op_md_draw_zbuf(OmdH *omd, OpMdDrawReq *request, s32 zValue, u32 frameMask)
{
    u8 *blockScratch; /* the same address as scratch, for the asm blocks */
    u8 *scratch;
    u8 *vertexRows;
    u8 *normalRows; /* loaded, but no instruction uses it */
    s32 count;
    OmdPrimH *prim;
    GsEnvPacket *env;
    u16 vertexCount;
    int stackIndex;
    ModelGsScratch *packets;


    request->flags |= MODEL_REQ_MODEL_ZBUF;
    stackIndex = g_OpScratchStackIdx;
    {
        EE_PTR(u8) *scratchStack = g_OpScratchStack.cursor;
        scratch = EE_GET(u8 *, scratchStack[stackIndex]);
        stackIndex++;
        g_OpScratchStackIdx = stackIndex;
        scratchStack[stackIndex] = EE_PUT(scratch + MODEL_SCRATCH_SIZE);
    }
    request = op_md_spr_init(omd, request, scratch);
    blockScratch = scratch;
    MODEL_CLEAR_COUNTERS(blockScratch);
    OP_MD_SETUP_COLOR_SPECULAR(request, blockScratch);

    /* transformed vertices in the work buffer, 16 bytes each; the place of the normals stays empty */
    {
        u8 *vertices = EE_GET(u8 *, request->workBuffer);
        int rowBytes = omd->vc << 4;

        vertexCount = omd->vc;
        MODEL_RENDER(scratch)->vertices = EE_PUT(vertices);
        MODEL_RENDER(scratch)->normals = EE_PUT(vertices + rowBytes);
    }
    if ((request->flags | omd->flag) & MODEL_REQ_FLOAT_VERTICES) {
        OP_MD_TRANSFORM_VERTS_DUAL(omd, request, blockScratch);
    } else {
        OP_MD_TRANSFORM_VERTS_S16_DUAL(omd, request, blockScratch);
    }

    /* the same depth for every vertex */
    {
        float z = (float)zValue;
        Vec4 *vertex = EE_GET(Vec4 *, MODEL_RENDER(scratch)->vertices);

        for (count = 0; count < omdVertexCount(vertexCount); count++, vertex++) {
            vertex->z = z;
        }
    }

    /* the packets around the model: setup changes TEST, FRAME and ZBUF, restore has the usual values */
    packets = (ModelGsScratch *)scratch;
    packets->setup.dma.tag = DMA_TAG_END(4);
    packets->setup.dma.upper = 0ULL;
    packets->setup.gif.tag = MODEL_AD_TAG(3);
    packets->setup.gif.registers = GIF_REGS_AD(8);
    env = &g_GsEnvInitPacket;
    packets->setup.test.low = GS_TEST_ALPHA_ONLY;
    packets->setup.test.reg = gsEnvRegister(&env->test);
    packets->restore.test = gsEnvQuad(&env->test);
    packets->setup.frame.low = gsEnvLowWord(&env->frame);
    packets->setup.frame.high = frameMask;
    packets->setup.frame.reg = gsEnvRegister(&env->frame);
    packets->restore.frame = gsEnvQuad(&env->frame);
    packets->setup.zbuf.low = gsEnvLowWord(&env->zbuf);
    packets->setup.zbuf.high = 0;
    packets->setup.zbuf.reg = gsEnvRegister(&env->zbuf);
    packets->restore.dma.tag = DMA_TAG_END(4);
    packets->restore.dma.upper = 0ULL;
    packets->restore.gif.tag = MODEL_AD_TAG(3);
    packets->restore.gif.registers = GIF_REGS_AD(8);
    packets->restore.zbuf = gsEnvQuad(&env->zbuf);

    op_gif_dma_wait();
    sceDmaSend(g_OpDmaGif, DMA_SCRATCHPAD_CHAIN(&packets->setup));

    prim = omdPrimitives(omd);
    vertexRows = EE_GET(u8 *, MODEL_RENDER(scratch)->vertices);
    normalRows = EE_GET(u8 *, MODEL_RENDER(scratch)->normals);
    OP_MD_LOAD_CLIP_BOUNDS(&g_OpClipBounds);

    /* one case per type of group, up to the end mark */
next_prim:
    switch (prim->ptype) {
    case OMD_G3:
        MODEL_RENDER(scratch)->primitiveTag.tag = MODEL_PRIM_TAG(MODEL_TRIANGLE, 6);
        MODEL_RENDER(scratch)->primitiveTag.registers = MODEL_REGS_TRI;
        OP_MD_KICK_STATE(blockScratch);
        count = omdPrimCount(prim);
        g_OpDrawStats.submittedTriangles += count;
        prim++;
        OP_MD_DRAW_ZBUF_TRI_UNTEX(prim, count, blockScratch, vertexRows);
        goto next_prim; /* goto: state machine, not a loop (docs/GOTO_EVIDENCE.md) */

    case OMD_GT3:
        MODEL_RENDER(scratch)->primitiveTag.tag = MODEL_PRIM_TAG(MODEL_TRIANGLE | GS_PRIM_TEXTURED, 9);
        MODEL_DRAW(scratch)->tex0.words[0] = MODEL_TEX0_LOW(prim, request);
        MODEL_RENDER(scratch)->primitiveTag.registers = MODEL_REGS_TEX_TRI;
        MODEL_DRAW(scratch)->tex0.words[1] = MODEL_TEX0_HIGH(prim, request);
        OP_MD_UV_SCROLL_KICK_FROM_REQ(blockScratch, g_OpTexSizeTable, request);
        count = omdPrimCount(prim);
        g_OpDrawStats.submittedTriangles += count;
        prim++;
        OP_MD_DRAW_ZBUF_TRI_TEX(prim, count, blockScratch, vertexRows);
        goto next_prim; /* goto: state machine, not a loop (docs/GOTO_EVIDENCE.md) */

    case OMD_G4:
        MODEL_RENDER(scratch)->primitiveTag.tag = MODEL_PRIM_TAG(MODEL_QUAD, 8);
        MODEL_RENDER(scratch)->primitiveTag.registers = MODEL_REGS_QUAD;
        OP_MD_KICK_STATE(blockScratch);
        count = omdPrimCount(prim);
        prim++;
        g_OpDrawStats.submittedQuads += count;
        OP_MD_DRAW_ZBUF_QUAD_UNTEX(prim, count, blockScratch, vertexRows);
        goto next_prim; /* goto: state machine, not a loop (docs/GOTO_EVIDENCE.md) */

    case OMD_GT4:
        MODEL_RENDER(scratch)->primitiveTag.tag = MODEL_PRIM_TAG(MODEL_QUAD | GS_PRIM_TEXTURED, 12);
        MODEL_DRAW(scratch)->tex0.words[0] = MODEL_TEX0_LOW(prim, request);
        MODEL_RENDER(scratch)->primitiveTag.registers = MODEL_REGS_TEX_QUAD;
        MODEL_DRAW(scratch)->tex0.words[1] = MODEL_TEX0_HIGH(prim, request);
        OP_MD_UV_SCROLL_KICK_FROM_REQ(blockScratch, g_OpTexSizeTable, request);
        count = omdPrimCount(prim);
        prim++;
        g_OpDrawStats.submittedQuads += count;
        OP_MD_DRAW_ZBUF_QUAD_TEX(prim, count, blockScratch, vertexRows, normalRows);
        goto next_prim; /* goto: state machine, not a loop (docs/GOTO_EVIDENCE.md) */

    case OMD_G3L:
    case OMD_GT3L:
    case OMD_G4L:
    case OMD_GT4L:
        DebugPrintf(g_OpMdDrawZbufLightErrMsg);
        func_002EA328(1);
        break;

    default:
        break;
    }

    opMdAddDrawn(MODEL_RENDER(scratch));
    op_gif_dma_wait();
    sceDmaSend(g_OpDmaGif, DMA_SCRATCHPAD_CHAIN(&packets->restore));
    op_gif_dma_wait();
    opMdPopScratch();
    return EE_GET(u8 *, MODEL_RENDER(scratch)->state.request.packet);
}

#include "op_shape_vu0.h"

extern u8 g_OpOtBucketMain[];

/* Head of the packet: CLAMP is set in front of the primitives. */
typedef struct {
    s64 dma;
    u64 reserved;
    GifPacketTag setup;
    u64 clamp[2]; /* Only the low half of this packed GIF register is written. */
    GifPacketTag draw;
} ShapeHead;

/* The same with TEST and ZBUF in front of the primitives; a ShapeRestore follows them. */
typedef struct {
    s64 dma;
    u64 reserved;
    GifPacketTag setup;
    u64 clamp[2];
    GsAdPacket test;
    GsAdPacket zbuf;
    GifPacketTag draw;
} ShapeStateHead;

typedef struct {
    GifPacketTag setup;
    u_long128 test;
    u_long128 zbuf;
} ShapeRestore;

enum {
    SHAPE_QUAD = GS_PRIM_TRIANGLE_STRIP | GS_PRIM_TEXTURED | GS_PRIM_BLEND,
    SHAPE_SPRITE = GS_PRIM_SPRITE | GS_PRIM_TEXTURED | GS_PRIM_BLEND
};
/* TEX0_1 and one A+D write, then ST, RGBAQ, XYZF2 per corner. The second corner of a sprite has no colour. */
#define SHAPE_TEXTURE_REGS GIF_REGS2(GIF_REG_TEX0_1, GIF_REG_AD)
#define SHAPE_REGS_QUAD (SHAPE_TEXTURE_REGS | (MODEL_REGS_TEX_QUAD << 8))
#define SHAPE_REGS_SPRITE (SHAPE_TEXTURE_REGS | (MODEL_REGS_TEX_VERTEX << 8) | (GIF_REGS2(GIF_REG_ST, GIF_REG_XYZF2) << 20))

/* Draws the sprites or quads of a 2D shape as one packet: over PATH3 from the scratchpad, or built at draw->packet and
 * linked into an ordering table, at a bucket from the caller or at the depth of the last corner. SHAPE_DRAW_Z_WRITE and
 * SHAPE_DRAW_ALPHA_ONLY put TEST and ZBUF in front and restore them behind. Returns the free memory behind the packet,
 * over PATH3 draw->packet as it came; but if nothing was drawn, the address behind the head, which over PATH3 is in the
 * scratchpad. */
void *op_shape_draw(OpShapePacket *sourceShape, ShapeDrawParams *draw)
{
    u32 stackPad[8]; /* DEBT(PADDING): 32 bytes of the frame that nothing uses */
    u8 *cursor; /* end of the packet so far */
    OpShapePacket *shape = sourceShape;
    ShapeHead *head;
    s16 *vertices;
    u8 *attributes;
    u32 num; /* primitives drawn by the blocks, then the registers of the setup tag */
    u32 count;
    ShapeRestore *restore;
    u32 total; /* tells whether the packet changes the GS state, then the number of shapes drawn so far */
    u32 primFog;
    s32 qwc;
    s32 bucket;

    if (!(draw->flags & SHAPE_DRAW_PATH3)) {
#ifdef FFX_TARGET_INTL
        if (draw->flags & OP_DRAW_DEFERRED) {

            OpDeferredPacket *pkt EE_ONLY() = EE_GET(OpDeferredPacket *, draw->packet);
            ShapeDrawParams *copy EE_ONLY() = (ShapeDrawParams *)pkt->request;
            s32 scale;
            s32 lastDepth;
            u_long128 middle EE_ONLY();
            void *secondMatrix = EE_GET(void *, draw->secondMatrix);
            /* The packet snapshots three quadwords, including 16 bytes
             * beyond the fixed fields of ShapeDrawParams on EE. */
            ((u_long128 *)copy)[0] = ((u_long128 *)draw)[0];
            middle = ((u_long128 *)draw)[1];
            ((u_long128 *)copy)[1] = middle;
            ((u_long128 *)copy)[2] = ((u_long128 *)draw)[2];
            OP_SAVE_TRANSFORMS(copy, draw, secondMatrix, 48, 112, 16, 28);
            scale = MD_BUCKET_DEPTH;
            OP_DRAW_DEPTH(lastDepth, copy, scale);
            op_packet_add_ot_deferred(pkt, lastDepth / scale, 0, 1, 1);
            /* DEBT(CAST): a void pointer store delays the secondMatrix load. */
            *(OpShapePacket **)&pkt->object = shape;
            copy->flags |= SHAPE_DRAW_PATH3;
            copy->flags &= ~OP_DRAW_DEFERRED;
            if (draw->secondMatrix == 0) {
                return EE_GET(u8 *, draw->packet) + 144;
            }
            return EE_GET(u8 *, draw->packet) + 208;
        }
#endif
        cursor = (u8 *)(((uptr)EE_GET(void *, draw->packet) + 0xF) & ~(uptr)0xF);
    } else {
        cursor = (u8 *)op_spr_alloc(SHAPE_SCRATCH_SIZE);
    }

    attributes = (u8 *)shape + shape->attrOffset;
    g_OpDrawStats.submittedShapes += shape->count;
    head = (ShapeHead *)cursor;
    vertices = shape->vertices;
    OP_VU0_LOAD_CLIP_BOUNDS(&g_OpClipBounds);

    cursor += sizeof(ShapeHead);
    /* room for TEST and ZBUF in front of the primitives */
    /* DEBT(FAKE): the variable of the sum below; the flags tested in place 5 instructions off */
    total = draw->flags & (SHAPE_DRAW_ALPHA_ONLY | SHAPE_DRAW_Z_WRITE);
    if (total) {
        cursor += 2 * sizeof(GsAdPacket);
    }

    /* the blocks write the corners at cursor, move it on, and count what they did not drop */
    if (!(shape->flags & SHAPE_QUADS)) {
        if (!(draw->flags & SHAPE_DRAW_FOG)) {
            if (draw->secondMatrix == 0) {
                OP_SHAPE_TRANSFORM_SPRITE(shape, draw, vertices, attributes, cursor, num);
            } else {
                OP_SHAPE_TRANSFORM_SPRITE_DUAL(shape, draw, vertices, attributes, cursor, num);
            }
        } else {
            OP_SHAPE_TRANSFORM_SPRITE_FOG(shape, draw, vertices, attributes, cursor, num);
        }
    } else {
        if (!(draw->flags & SHAPE_DRAW_FOG)) {
            if (draw->secondMatrix == 0) {
                OP_SHAPE_TRANSFORM_QUAD(shape, draw, vertices, attributes, cursor, num);
            } else {
                OP_SHAPE_TRANSFORM_QUAD_DUAL(shape, draw, vertices, attributes, cursor, num);
            }
        } else {
            OP_SHAPE_TRANSFORM_QUAD_FOG(shape, draw, vertices, attributes, cursor, num);
        }
    }

    {
        count = num;
        /* DEBT(FAKE): the sum in a variable; += 5 instructions off */
        total = g_OpDrawStats.drawnShapes + count;
        g_OpDrawStats.drawnShapes = total;

        /* the tags in front of the primitives, now that their number is known */
        primFog = (draw->flags & SHAPE_DRAW_FOG_VALUE) ? GS_PRIM_FOG : 0;
        if (count != 0) {
            if (draw->flags & (SHAPE_DRAW_ALPHA_ONLY | SHAPE_DRAW_Z_WRITE)) {
                GsEnvPacket *env = &g_GsEnvInitPacket;
                ShapeStateHead *stateHead = (ShapeStateHead *)head;

                restore = (ShapeRestore *)cursor;
                num = 3; /* DEBT(FAKE): the variable of the count is set again so that the copy `count` stays; that it holds the number of registers of the tag is a guess */
                stateHead->setup.tag = SCE_GIF_SET_TAG(1, 0, 0, 0, 0, num);
                stateHead->setup.registers = GIF_REGS_AD(2) << 4 | GS_REG_CLAMP_1;
                stateHead->clamp[0] = GS_CLAMP_EDGE;
                stateHead->test.reg = GS_REG_TEST_1;
                if (draw->flags & SHAPE_DRAW_ALPHA_ONLY) {
                    stateHead->test.data = GS_TEST_ALPHA_ONLY;
                } else {
                    stateHead->test.data = gsEnvData(&env->test);
                }
                stateHead->zbuf.reg = GS_REG_ZBUF_1;
                if (draw->flags & SHAPE_DRAW_Z_WRITE) {
                    stateHead->zbuf.data = gsEnvData(&env->zbuf) & ~GS_ZBUF_ZMSK;
                } else {
                    stateHead->zbuf.data = gsEnvData(&env->zbuf);
                }

                if (shape->flags & SHAPE_QUADS) {
                    stateHead->draw.registers = SHAPE_REGS_QUAD;
                    stateHead->draw.tag = SCE_GIF_SET_TAG((u16)count, 0, 1, primFog | SHAPE_QUAD, 0, 14);
                } else {
                    stateHead->draw.registers = SHAPE_REGS_SPRITE;
                    stateHead->draw.tag = SCE_GIF_SET_TAG((u16)count, 0, 1, primFog | SHAPE_SPRITE, 0, 7);
                }

                restore->setup.tag = MODEL_AD_TAG(2);
                restore->test = gsEnvQuad(&env->test);
                restore->setup.registers = GIF_REGS_AD(2);
                restore->zbuf = gsEnvQuad(&env->zbuf);
                cursor += sizeof(ShapeRestore);
            } else {
                num = 1; /* DEBT(FAKE): as num = 3 above */
                head->setup.tag = SCE_GIF_SET_TAG(1, 0, 0, 0, 0, num);
                head->setup.registers = GS_REG_CLAMP_1;
                head->clamp[0] = GS_CLAMP_EDGE;
                if (shape->flags & SHAPE_QUADS) {
                    head->draw.tag = SCE_GIF_SET_TAG((u16)count, 1, 1, primFog | SHAPE_QUAD, 0, 14);
                    head->draw.registers = SHAPE_REGS_QUAD;
                } else {
                    head->draw.tag = SCE_GIF_SET_TAG((u16)count, 1, 1, primFog | SHAPE_SPRITE, 0, 7);
                    head->draw.registers = SHAPE_REGS_SPRITE;
                }
            }

            /* send the packet, or link it into a table */
            qwc = (s32)(cursor - (u8 *)head) / 16;
            if (draw->flags & SHAPE_DRAW_PATH3) {
                head->dma = (s32)DMA_TAG_END(0) + (qwc - 1); /* the tag itself does not count */
                op_gif_dma_wait();
                sceDmaSend(g_OpDmaGif, DMA_SCRATCHPAD_CHAIN(head));
                op_gif_dma_wait();
                op_spr_free(SHAPE_SCRATCH_SIZE);
                return EE_GET(void *, draw->packet);
            }

            if (draw->flags & SHAPE_DRAW_MAIN_OT) {
                bucket = draw->params.otIndex;
                if (bucket < 0) {
                    bucket = 0;
                } else if (bucket >= OP_MAIN_BUCKETS) {
                    bucket = OP_MAIN_BUCKETS - 1;
                }
                OP_OT_LINK_PACKET(g_OpOtBucketMain, head, bucket, qwc);
                return cursor;
            } else {
                /* z of the last corner; behind a ShapeRestore it is the register number of ZBUF, which gives bucket 0 */
                bucket = ((const Qword *)cursor)[-1].xyzf2.z / MD_BUCKET_DEPTH;
                if (bucket < 0) {
                    bucket = 0;
                } else if (bucket >= OP_MODEL_BUCKETS) {
                    bucket = OP_MODEL_BUCKETS - 1;
                }
                OP_OT_LINK_PACKET(g_OpModelOrderingTable, head, bucket, qwc);
                return cursor;
            }
        } else {
            if (draw->flags & SHAPE_DRAW_PATH3) {
                op_spr_free(SHAPE_SCRATCH_SIZE);
            }
            return cursor;
        }
    }
}

#ifndef FFX_PARTIAL_EE
/* Draw and traversal both advance by pc records of the selected type. */
s32 g_OpMdPrimSizeTable[8] PAL_DATA("op_prim_sizes") = {
    [OMD_G3] = 0x14, [OMD_G3L] = 0x1C, [OMD_GT3] = 0x20, [OMD_GT3L] = 0x28,
    [OMD_G4] = 0x18, [OMD_G4L] = 0x20, [OMD_GT4] = 0x28, [OMD_GT4L] = 0x30
};

/* opu_md_etc_draw submits float colors for the model and integer RGBA
 * lanes for the four light markers, in blue, red, green, white order. */
Vec4 g_OpMdEtcLightColors[4] PAL_DATA("op_light_colors") = {
    { 0, 0, 1, 1 }, { 1, 0, 0, 0 }, { 0, 1, 0, 0 }, { 1, 1, 1, 0 }
};
u_long128 g_OpMdEtcLightMarkerColors[4] PAL_DATA("op_light_markers") = {
    U128(0000008000000080, 0000000000000000),
    U128(0000008000000000, 0000000000000080),
    U128(0000008000000000, 0000008000000000),
    U128(0000008000000080, 0000008000000080)
};
/* Angles use 4096 units per turn. The intervening floats are separate. */
float g_OpMdEtcLightVec0[4] PAL_DATA("op_light_vec0") = { 1, 0, 0, 1 };
float g_OpMdEtcLightAngle1 PAL_DATA("op_light_angle1") = -1024;
float g_OpMdEtcLightVec1[4] PAL_DATA("op_light_vec1") = { 0, -1, 0, 1 };
float g_OpMdEtcLightAngle2 PAL_DATA("op_light_angle2") = 2048;
float g_OpMdEtcLightVec2[4] PAL_DATA("op_light_vec2") = { 0, 0, 1, 1 };
float g_OpMdEtcLightAngle3 PAL_DATA("op_light_angle3") = 1024;
float g_OpMdEtcLightVec3[4] PAL_DATA("op_light_vec3") = { 0, 1, 0, 1 };
#endif
