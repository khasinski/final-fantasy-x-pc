/* Runtime detailed character model substitution (shadow Chr in dedicated host arena).
 *
 * The game runs untouched on the low-poly Chr (c001-c008, c043 bride Yuna, c044 groom Seymour)
 * in PS2 32 MB RAM so physics, saves, cameras, and Cache_SweepBG budgets are 100% unchanged.
 * Right before drawing, a shadow Chr holding the detailed cutscene model (c101-c108, c121, c122)
 * in our host-allocated shadow arena (FFX_SHADOW_BASE) is posed from the low-poly skeleton
 * (with articulated 5-bone fingers), skinned via native Apply_Envelope, stepped via Sg_ClothStep,
 * and substituted for the draw call.
 *
 * Toggling ffxFeatures.forceHighPoly takes effect live on the very next frame with zero map reload.
 */

#include <math.h>
#include <stdlib.h>
#include <string.h>

#include "detailed_models.h"
#include "common.h"
#include "ffx/types.h"
#include "ffx/globals.h"
#include "ee_data.h"
#include "ee_hw.h"
#include "ffx_features.h"
#include "platform.h"

typedef struct SgMemHeap {
    s8 needsRelink;
    s8 active;
    u8 pad02[2];
    s32 id;
    u8 *size;
    void *first, *last;
    void *free_min;
} SgMemHeap;

extern SgMemHeap g_SgMemHeaps[3];
extern s16 g_ChrRomModuleByKind[];
extern int Ch_RomGetNumNoSideEffects(int id);
extern int cd_module_file_sector(int group, int index);
extern void Sg_MemInit(int id, uptr start, uptr end);
extern void Ch_CbArcMapping(ChrParam *blk, ParamTbl *arc);
extern void SG_InitBones(Chr *chr);
extern void Ch_TextureSetup(Chr *chr);
extern s32 Ch_TextureSetImageBase(Chr *chr, s32 v, s32 w);
extern s32 Ch_TextureSetClutBase(Chr *chr, s32 v, s32 w);
extern void Apply_Envelope(Chr *chr);
extern int Sg_ClothStep(Chr *chr);
extern void Ch_ClothReset2(void *a);
extern int sa_decode(void *dst, u8 *p);

enum {
    DM_FIGURES = 10,
    DM_SLICE_SIZE = FFX_SHADOW_SIZE / DM_FIGURES, /* 2 MB per figure */
    DM_MAX_BONES = 300,
    DM_MAX_FINGERS = 10,
    DM_MAX_MOUTH_BONES = 16
};

/* 3x3 column-major rotation/scale + translation, matching ChrSlot.baseMatrix + pos. */
typedef struct Turn {
    float m[3][3]; /* [col][row] */
    float p[3];
} Turn;

static Turn turnIdentity(void)
{
    Turn r;
    memset(&r, 0, sizeof(r));
    r.m[0][0] = 1.0f;
    r.m[1][1] = 1.0f;
    r.m[2][2] = 1.0f;
    return r;
}

static Turn turnMul(Turn a, Turn b)
{
    Turn r;
    int k, i;

    for (k = 0; k < 3; k++) {
        for (i = 0; i < 3; i++) {
            r.m[k][i] = a.m[0][i] * b.m[k][0] + a.m[1][i] * b.m[k][1] + a.m[2][i] * b.m[k][2];
        }
    }
    for (i = 0; i < 3; i++) {
        r.p[i] = a.m[0][i] * b.p[0] + a.m[1][i] * b.p[1] + a.m[2][i] * b.p[2] + a.p[i];
    }
    return r;
}

static Turn turnAbout(int axis, float angle)
{
    Turn r = turnIdentity();
    int a = (axis + 1) % 3;
    int b = (axis + 2) % 3;
    float c = cosf(angle), s = sinf(angle);

    r.m[a][a] = c;
    r.m[b][b] = c;
    r.m[a][b] = s;
    r.m[b][a] = -s;
    return r;
}

static Turn turnOnlyRot(Turn t)
{
    t.p[0] = t.p[1] = t.p[2] = 0.0f;
    return t;
}

static Turn turnTranspose(Turn t)
{
    Turn r = turnIdentity();
    int i, k;

    for (i = 0; i < 3; i++) {
        for (k = 0; k < 3; k++) {
            r.m[i][k] = t.m[k][i];
        }
    }
    return r;
}

static Turn turnNormalize(Turn t)
{
    int k, i;

    for (k = 0; k < 3; k++) {
        float len = sqrtf(t.m[k][0] * t.m[k][0] + t.m[k][1] * t.m[k][1] + t.m[k][2] * t.m[k][2]);
        if (len > 1e-6f) {
            float inv = 1.0f / len;
            for (i = 0; i < 3; i++) {
                t.m[k][i] *= inv;
            }
        }
    }
    return t;
}

static Turn turnHalf(Turn t)
{
    float tr = 1.0f + t.m[0][0] + t.m[1][1] + t.m[2][2];
    float w = sqrtf(tr > 0.0f ? tr : 0.0f) * 0.5f;
    float qx, qy, qz, qs, len, inv;
    Turn r;

    if (w < 1e-3f) {
        return t;
    }
    qx = (t.m[1][2] - t.m[2][1]) / (4.0f * w);
    qy = (t.m[2][0] - t.m[0][2]) / (4.0f * w);
    qz = (t.m[0][1] - t.m[1][0]) / (4.0f * w);
    qs = w + 1.0f;
    len = sqrtf(qx * qx + qy * qy + qz * qz + qs * qs);
    inv = 1.0f / len;
    qx *= inv;
    qy *= inv;
    qz *= inv;
    qs *= inv;

    r = turnIdentity();
    r.m[0][0] = 1.0f - 2.0f * (qy * qy + qz * qz);
    r.m[0][1] = 2.0f * (qx * qy + qz * qs);
    r.m[0][2] = 2.0f * (qx * qz - qy * qs);
    r.m[1][0] = 2.0f * (qx * qy - qz * qs);
    r.m[1][1] = 1.0f - 2.0f * (qx * qx + qz * qz);
    r.m[1][2] = 2.0f * (qy * qz + qx * qs);
    r.m[2][0] = 2.0f * (qx * qz + qy * qs);
    r.m[2][1] = 2.0f * (qy * qz - qx * qs);
    r.m[2][2] = 1.0f - 2.0f * (qx * qx + qy * qy);
    return r;
}

static Turn slotGetMatrix(const ChrSlot *slot)
{
    Turn r;
    float cols[3][4];
    int k, i;

    memcpy(cols, slot->baseMatrix, sizeof(cols));
    for (k = 0; k < 3; k++) {
        for (i = 0; i < 3; i++) {
            r.m[k][i] = cols[k][i];
        }
    }
    for (i = 0; i < 3; i++) {
        r.p[i] = slot->pos[i];
    }
    return r;
}

static void slotSetMatrix(ChrSlot *slot, Turn t)
{
    float cols[3][4];
    int k, i;

    for (k = 0; k < 3; k++) {
        for (i = 0; i < 3; i++) {
            cols[k][i] = t.m[k][i];
        }
        cols[k][3] = 0.0f;
    }
    memcpy(slot->baseMatrix, cols, sizeof(cols));
    for (i = 0; i < 3; i++) {
        slot->pos[i] = t.p[i];
    }
    slot->pos[3] = 1.0f;
}

typedef struct Finger {
    u16 hand, first, nearBone, farBone;
} Finger;

typedef struct Kind {
    u16 id;           /* low-poly Chr.id (1..8, 43, 44) */
    u16 targetId;     /* detailed model id (101..108, 121, 122) */
    u16 bones;        /* detailed skeleton bone count */
    u16 simple;       /* low-poly skeleton bone count */
    int fingerCount;
    Finger fingers[DM_MAX_FINGERS];
    int clearMouthFrom; /* wedding models: don't copy low-poly jaw from boneRemap */
    int mouthBoneCount;
    u16 mouthBones[DM_MAX_MOUTH_BONES];
} Kind;

static const Kind s_Kinds[DM_FIGURES] = {
    /* 0: Tidus c001 -> c101 */
    { 1, 101, 217, 136, 10,
      { {17, 23, 18, 19}, {17, 33, 18, 19}, {17, 28, 20, 21}, {17, 38, 20, 21}, {17, 43, 22, 0},
        {63, 79, 44, 45}, {63, 69, 44, 45}, {63, 84, 46, 47}, {63, 74, 46, 47}, {63, 89, 48, 0} },
      0, 0, { 0 } },
    /* 1: Yuna c002 -> c102 */
    { 2, 102, 225, 142, 10,
      { {17, 28, 18, 19}, {17, 33, 18, 19}, {17, 23, 20, 21}, {17, 38, 20, 21}, {17, 43, 22, 0},
        {62, 78, 43, 44}, {62, 73, 43, 44}, {62, 83, 45, 46}, {62, 68, 45, 46}, {62, 88, 47, 0} },
      0, 0, { 0 } },
    /* 2: Auron c003 -> c103 */
    { 3, 103, 243, 153, 10,
      { {95, 122, 60, 61}, {95, 117, 60, 61}, {95, 112, 58, 59}, {95, 107, 58, 59}, {95, 127, 57, 0},
        {168, 180, 108, 109}, {168, 185, 108, 109}, {168, 190, 106, 107}, {168, 195, 106, 107}, {168, 175, 105, 0} },
      0, 0, { 0 } },
    /* 3: Kimahri c004 -> c104 */
    { 4, 104, 232, 156, 10,
      { {64, 70, 33, 34}, {64, 75, 33, 34}, {64, 80, 31, 32}, {64, 85, 31, 32}, {64, 90, 29, 30},
        {110, 121, 56, 57}, {110, 131, 56, 57}, {110, 126, 58, 59}, {110, 116, 58, 59}, {110, 136, 60, 61} },
      0, 0, { 0 } },
    /* 4: Wakka c005 -> c105 */
    { 5, 105, 218, 134, 10,
      { {94, 115, 54, 55}, {94, 110, 54, 55}, {94, 105, 51, 52}, {94, 100, 51, 52}, {94, 120, 53, 0},
        {141, 162, 81, 82}, {141, 157, 81, 82}, {141, 152, 79, 80}, {141, 147, 79, 80}, {141, 167, 78, 0} },
      0, 0, { 0 } },
    /* 5: Lulu c006 -> c106 */
    { 6, 106, 260, 181, 10,
      { {90, 106, 92, 93}, {90, 111, 92, 93}, {90, 116, 90, 91}, {90, 101, 90, 91}, {90, 96, 94, 0},
        {135, 151, 117, 118}, {135, 156, 117, 118}, {135, 161, 115, 116}, {135, 146, 115, 116}, {135, 141, 119, 0} },
      0, 0, { 0 } },
    /* 6: Rikku c007 -> c107 */
    { 7, 107, 244, 162, 10,
      { {15, 26, 17, 18}, {15, 31, 17, 18}, {15, 36, 19, 20}, {15, 41, 19, 20}, {15, 46, 16, 0},
        {72, 78, 49, 50}, {72, 83, 49, 50}, {72, 88, 51, 52}, {72, 93, 51, 52}, {72, 98, 48, 0} },
      0, 0, { 0 } },
    /* 7: Seymour c008 -> c108 */
    { 8, 108, 238, 156, 10,
      { {148, 164, 108, 109}, {148, 169, 108, 109}, {148, 174, 110, 111}, {148, 159, 110, 111}, {148, 154, 107, 0},
        {194, 210, 135, 136}, {194, 205, 135, 136}, {194, 200, 133, 134}, {194, 215, 133, 134}, {194, 220, 137, 0} },
      0, 0, { 0 } },
    /* 8: Bride Yuna c043 -> c121 */
    { 43, 121, 278, 197, 10,
      { {21, 27, 24, 25}, {21, 42, 24, 25}, {21, 32, 22, 23}, {21, 37, 22, 23}, {21, 47, 26, 0},
        {67, 78, 49, 50}, {67, 93, 49, 50}, {67, 83, 47, 48}, {67, 88, 47, 48}, {67, 73, 51, 0} },
      1, 6, { 109, 110, 114, 115, 116, 117 } },
    /* 9: Groom Seymour c044 -> c122 */
    { 44, 122, 220, 141, 10,
      { {129, 135, 92, 93}, {129, 140, 92, 93}, {129, 145, 94, 95}, {129, 150, 94, 95}, {129, 155, 91, 0},
        {175, 181, 119, 120}, {175, 186, 119, 120}, {175, 191, 117, 118}, {175, 196, 117, 118}, {175, 201, 121, 0} },
      1, 7, { 83, 84, 88, 104, 105, 106, 107 } }
};

typedef struct ShadowFigure {
    int tried;
    int ready;
    int posed;
    Chr *chr;
    ChrParam *param;
    u16 bones;
    u16 from[DM_MAX_BONES];
    u16 parent[DM_MAX_BONES];
    Turn rest[DM_MAX_BONES];
    struct {
        int seen;
        int anew;
        s16 fastRepeat;
        u64 flags;
    } cloth;
    u64 lastClothFrame;
} ShadowFigure;

static ShadowFigure s_Figures[DM_FIGURES];
static int s_WasOn;
static u64 s_FrameCounter;

static int detailedLog(void)
{
    static int on = -1;
    if (on < 0) {
        on = getenv("FFX_DETAILED_LOG") != NULL;
    }
    return on;
}

static int figureOf(const Chr *simple)
{
    int f;

    if (!simple || !simple->hdr) {
        return -1;
    }
    /* When fieldYuna is active, id=1 (Tidus) loads Yuna's low-poly c002 (142 bones). */
    if (ffxFeatures.fieldYuna && simple->id == 1 && simple->hdr->boneCount == s_Kinds[1].simple) {
        return 1;
    }
    for (f = 0; f < DM_FIGURES; f++) {
        if (simple->id == s_Kinds[f].id) {
            return simple->hdr->boneCount == s_Kinds[f].simple ? f : -1;
        }
    }
    return -1;
}

static int containsU16(const u16 *arr, int count, u16 val)
{
    int i;
    for (i = 0; i < count; i++) {
        if (arr[i] == val) {
            return 1;
        }
    }
    return 0;
}

/* Read a character model file directly from the disc FAT (region-independent via Ch_RomGetNumNoSideEffects). */
static u32 readModelArchive(int targetId, u8 *dst, u32 maxBytes)
{
    int romIdx, group, fatIdx, compressed;
    u32 *fat, startSec, endSec, sectors, storedBytes, rawBytes;
    u8 *raw;
    u32 outSize = 0;

    if (!g_CdSys.fat || !g_CdSys.groupOffsets) {
        return 0;
    }
    romIdx = Ch_RomGetNumNoSideEffects(targetId);
    if (romIdx < 0) {
        return 0;
    }
    group = g_ChrRomModuleByKind[0];
    fatIdx = g_CdSys.groupOffsets[group] + romIdx;
    fat = (u32 *)g_CdSys.fat + fatIdx;
    if (*fat & 0x800000u) {
        return 0;
    }
    startSec = (u32)cd_module_file_sector(group, romIdx);
    endSec = fat[1] & 0x3FFFFFu;
    if (endSec <= (*fat & 0x3FFFFFu)) {
        return 0;
    }
    sectors = endSec - (*fat & 0x3FFFFFu);
    if (sectors == 0 || sectors > 2048) {
        return 0;
    }
    storedBytes = (sectors << 11) - ((*fat >> 24) << 3);
    compressed = (*fat & 0x400000u) != 0;
    rawBytes = sectors << 11;

    if (!compressed) {
        if (rawBytes > maxBytes) {
            return 0;
        }
        if (ffxDiscRead(startSec, sectors, dst) != 0) {
            return 0;
        }
        return storedBytes;
    }

    raw = (u8 *)malloc(rawBytes);
    if (!raw) {
        return 0;
    }
    if (ffxDiscRead(startSec, sectors, raw) != 0) {
        free(raw);
        return 0;
    }
    if (storedBytes >= 5 && (raw[0] == 1 || raw[0] == 2)) {
        u32 unpacked = (u32)raw[1] | ((u32)raw[2] << 8) | ((u32)raw[3] << 16) | ((u32)raw[4] << 24);
        if (unpacked > 0 && unpacked <= maxBytes) {
            sa_decode(dst, raw);
            outSize = unpacked;
        }
    }
    free(raw);
    return outSize;
}

/* Copy current frame state from simple Chr into shadow Chr while preserving shadow's own allocations. */
static void followSimple(ShadowFigure *sf, const Chr *simple)
{
    Chr *dst = sf->chr;
    Chr kept = *dst;
    u64 keptFlags = kept.flags.raw;
    const u64 keepClothMask = (1ULL << CHR_FLAG_HAS_CLOTH);
    const u64 clearNormMask = (1ULL << CHR_FLAG_NORMALS_REQUESTED) | (1ULL << CHR_FLAG_NORMALS_ONCE);

    *dst = *simple;

    /* Restore shadow's own pointers and texture/bone/cloth ownership. */
    dst->ents = kept.ents;
    dst->hdr = kept.hdr;
    dst->param = kept.param;
    dst->slots = kept.slots;
    dst->collisionWork = kept.collisionWork;
    dst->work6E8 = kept.work6E8;
    dst->textureLinks = kept.textureLinks;
    dst->clutUploads = kept.clutUploads;
    dst->clutCount = kept.clutCount;
    dst->clutBlocks = kept.clutBlocks;
    dst->imageUploads = kept.imageUploads;
    dst->imageCount = kept.imageCount;
    dst->imageBlocks = kept.imageBlocks;
    dst->textureLinkCount = kept.textureLinkCount;
    dst->textureAnim = kept.textureAnim;
    dst->textureAnimSlot = kept.textureAnimSlot;
    dst->channels = kept.channels;
    dst->boneRemap = kept.boneRemap;

    dst->flags.raw = (dst->flags.raw & ~(keepClothMask | clearNormMask))
                   | (keptFlags & keepClothMask)
                   | (1ULL << CHR_FLAG_CALC_NORMALS);
}

static int buildFigure(int figure, const Chr *simple)
{
    const Kind *k = &s_Kinds[figure];
    ShadowFigure *sf = &s_Figures[figure];
    unsigned char *arena = ffxShadowEnsure();
    u8 *slice, *arcBuf;
    u32 arcSize, heapOff;
    SgMemHeap savedHeaps[2];
    u8 savedScratch[FFX_SCRATCHPAD_SIZE];
    Chr *shadow;
    ChrParam *shadowParam;
    ChrBoneInit *boneInit;
    u16 b;
    s32 i;

    if (!arena || !simple || !simple->param) {
        return 0;
    }

    slice = arena + (size_t)figure * DM_SLICE_SIZE;
    memset(slice, 0, DM_SLICE_SIZE);

    shadow = (Chr *)(slice + 0x100);
    shadowParam = (ChrParam *)(slice + 0x1000);
    arcBuf = slice + 0x2000;

    arcSize = readModelArchive(k->targetId, arcBuf, DM_SLICE_SIZE - 0x40000);
    if (arcSize < 0x100) {
        return 0;
    }

    *shadow = *simple;
    *shadowParam = *simple->param;
    shadow->ents = 0;
    shadow->hdr = 0;
    shadow->param = 0;
    shadow->slots = 0;
    shadow->collisionWork = 0;
    shadow->work6E8 = 0;
    shadow->textureLinks = 0;
    shadow->clutUploads = 0;
    shadow->clutCount = 0;
    shadow->clutBlocks = 0;
    shadow->imageUploads = 0;
    shadow->imageCount = 0;
    shadow->imageBlocks = 0;
    shadow->textureLinkCount = 0;
    shadow->textureAnim = 0;
    shadow->textureAnimSlot = 0;
    shadow->channels = 0;
    shadow->boneRemap = 0;
    shadow->flags.raw &= ~((1ULL << CHR_FLAG_HAS_CLOTH) | (1ULL << 37));

    /* Temporarily point heap 0 into the free tail of this figure's 2 MB shadow slice. */
    savedHeaps[0] = g_SgMemHeaps[0];
    savedHeaps[1] = g_SgMemHeaps[1];
    memcpy(savedScratch, ffxScratchpad, sizeof(savedScratch));

    heapOff = (0x2000u + arcSize + 0xFFFu) & ~0xFFFu;
    Sg_MemInit(0, (uptr)(slice + heapOff), (uptr)(slice + DM_SLICE_SIZE - 0x1000));
    g_SgMemHeaps[1].active = 0;

    Ch_CbArcMapping(shadowParam, (ParamTbl *)arcBuf);
    shadow->hdr = shadowParam->hdr;
    shadow->param = shadowParam;
    SG_InitBones(shadow);
    Ch_TextureSetup(shadow);
    Ch_TextureSetImageBase(shadow, -1, -1);
    Ch_TextureSetClutBase(shadow, -1, -1);

    g_SgMemHeaps[0] = savedHeaps[0];
    g_SgMemHeaps[1] = savedHeaps[1];
    memcpy(ffxScratchpad, savedScratch, sizeof(savedScratch));

    if (!shadow->hdr || !shadow->slots || shadow->hdr->boneCount != k->bones || k->bones > DM_MAX_BONES) {
        return 0;
    }

    sf->chr = shadow;
    sf->param = shadowParam;
    sf->bones = (u16)shadow->hdr->boneCount;

    for (b = 0; b < sf->bones; b++) {
        sf->from[b] = 0xFFFF;
        sf->parent[b] = 0xFFFF;
        sf->rest[b] = turnIdentity();
    }

    /* Build inverse bone mapping (detailed bone -> simple bone) from the archive's remap table. */
    if (shadowParam->boneRemaps && shadowParam->boneRemapCount > 0) {
        for (i = 0; i < shadowParam->boneRemapCount; i++) {
            ChrBoneRemap *rm = DISC_PTR(ChrBoneRemap, shadowParam->boneRemaps[i]);
            if (!rm || rm->group != (s16)k->id || rm->count != k->simple) {
                continue;
            }
            for (b = 0; b < rm->count; b++) {
                u16 to = rm->indices[b];
                if (to < sf->bones) {
                    sf->from[to] = b;
                }
            }
        }
    }

    /* Capture parent hierarchy and exact rest local transforms (using fractional bi->scale / 4096.0f). */
    boneInit = DISC_GET(ChrBoneInit, shadow->hdr->boneInit);
    for (b = 0; b < sf->bones; b++) {
        const ChrSlot *slot = &shadow->slots[b];
        const ChrBoneInit *bi = &boneInit[b];
        Turn t;
        int axis, row;

        if (slot->parent >= shadow->slots && slot->parent < slot) {
            sf->parent[b] = (u16)(slot->parent - shadow->slots);
        }
        t = turnMul(turnMul(turnAbout(2, slot->rotation[2]), turnAbout(1, slot->rotation[1])),
                    turnAbout(0, slot->rotation[0]));
        {
            float sx = (float)bi->scaleX / 4096.0f;
            float sy = (float)bi->scaleY / 4096.0f;
            float sz = (float)bi->scaleZ / 4096.0f;
            float sc[3] = { sx, sy, sz };
            for (axis = 0; axis < 3; axis++) {
                for (row = 0; row < 3; row++) {
                    t.m[axis][row] *= sc[axis];
                }
                t.p[axis] = slot->translation[axis];
            }
        }
        sf->rest[b] = t;
    }

    /* Wedding low-poly heads have a jaw in a different place: keep mouth & children on rest pose. */
    if (k->clearMouthFrom) {
        for (b = 0; b < sf->bones; b++) {
            u16 up = sf->parent[b];
            if (containsU16(k->mouthBones, k->mouthBoneCount, b) ||
                (up < b && sf->from[up] == 0xFFFF && containsU16(k->mouthBones, k->mouthBoneCount, up))) {
                sf->from[b] = 0xFFFF;
            }
        }
    }

    if (detailedLog()) {
        int mapped = 0;
        for (b = 0; b < sf->bones; b++) {
            if (sf->from[b] != 0xFFFF) {
                mapped++;
            }
        }
        ffxLog("[detailed] figure %d (c%03u -> c%03u): %u bones (%d mapped), %u KB archive",
               figure, k->id, k->targetId, sf->bones, mapped, arcSize >> 10);
    }
    return 1;
}

static void poseFigure(ShadowFigure *sf, const Kind *k, const Chr *simple)
{
    Turn now[DM_MAX_BONES];
    u16 b;
    int fi, i, j;

    for (b = 0; b < sf->bones; b++) {
        if (sf->from[b] != 0xFFFF) {
            now[b] = slotGetMatrix(&simple->slots[sf->from[b]]);
        } else {
            Turn local = sf->rest[b];
            now[b] = sf->parent[b] == 0xFFFF ? local : turnMul(now[sf->parent[b]], local);
        }
    }

    /* Articulated 5-bone fingers driven by the simple hand's near/far finger bones. */
    for (fi = 0; fi < k->fingerCount; fi++) {
        const Finger *f = &k->fingers[fi];
        u16 handSimple = sf->from[f->hand];
        Turn in, nearRot, farRot, midRot, bend[5], flat;
        u16 above;

        if (handSimple == 0xFFFF) {
            continue;
        }
        in = turnTranspose(turnNormalize(turnOnlyRot(slotGetMatrix(&simple->slots[handSimple]))));
        nearRot = turnMul(in, turnNormalize(turnOnlyRot(slotGetMatrix(&simple->slots[f->nearBone]))));
        farRot = f->farBone ? turnMul(in, turnNormalize(turnOnlyRot(slotGetMatrix(&simple->slots[f->farBone])))) : nearRot;
        midRot = f->farBone ? turnMul(nearRot, turnHalf(turnMul(turnTranspose(nearRot), farRot))) : nearRot;

        bend[0] = turnIdentity();
        bend[1] = nearRot;
        bend[2] = midRot;
        bend[3] = farRot;
        bend[4] = farRot;

        flat = turnIdentity();
        above = f->hand;
        for (i = 0; i < 5; i++) {
            u16 fb = (u16)(f->first + i);
            Turn place;
            if (fb >= sf->bones) {
                break;
            }
            flat = turnMul(flat, sf->rest[fb]);
            place = turnMul(now[above], sf->rest[fb]);
            now[fb] = turnMul(turnMul(turnOnlyRot(now[f->hand]), bend[i]), turnOnlyRot(flat));
            for (j = 0; j < 3; j++) {
                now[fb].p[j] = place.p[j];
            }
            above = fb;
        }
    }

    for (b = 0; b < sf->bones; b++) {
        slotSetMatrix(&sf->chr->slots[b], now[b]);
    }
}

void ffxDetailedBeginFrame(void)
{
    int f;

    s_FrameCounter++;
    if (!ffxFeatures.forceHighPoly) {
        s_WasOn = 0;
        return;
    }
    if (!s_WasOn) {
        /* Just toggled on: don't substitute any figure until it has been posed this frame. */
        for (f = 0; f < DM_FIGURES; f++) {
            s_Figures[f].posed = 0;
        }
        s_WasOn = 1;
    }
}

void ffxDetailedBeforeCloth(Chr *simple)
{
    int f;
    ShadowFigure *sf;

    if (!ffxFeatures.forceHighPoly) {
        return;
    }
    f = figureOf(simple);
    if (f < 0) {
        return;
    }
    sf = &s_Figures[f];
    sf->cloth.seen = 1;
    sf->cloth.anew = ((simple->flags.raw >> CHR_FLAG_CLOTH_RESET) & 1ULL) != 0;
    sf->cloth.fastRepeat = simple->clothFastRepeat;
    sf->cloth.flags = simple->clothState.flags;
}

void ffxDetailedAfterSkin(Chr *simple)
{
    int f;
    ShadowFigure *sf;

    if (!ffxFeatures.forceHighPoly) {
        return;
    }
    f = figureOf(simple);
    if (f < 0) {
        return;
    }
    sf = &s_Figures[f];
    if (!sf->tried) {
        sf->tried = 1;
        sf->ready = buildFigure(f, simple);
        if (!sf->ready) {
            ffxLog("[detailed] figure %d (c%03u): failed to build shadow model, keeping simple",
                   f, s_Kinds[f].targetId);
        }
    }
    if (!sf->ready) {
        return;
    }

    followSimple(sf, simple);
    poseFigure(sf, &s_Kinds[f], simple);
    Apply_Envelope(sf->chr);

    if (sf->cloth.seen && ((sf->chr->flags.raw >> CHR_FLAG_HAS_CLOTH) & 1ULL)) {
        int anew = sf->cloth.anew || s_FrameCounter < sf->lastClothFrame ||
                   (s_FrameCounter - sf->lastClothFrame) > 30;
        sf->chr->clothState.flags = sf->cloth.flags;
        sf->chr->clothFastRepeat = (anew && sf->cloth.fastRepeat < 1) ? 1 : sf->cloth.fastRepeat;
        if (anew) {
            Ch_ClothReset2(sf->chr);
        }
        Sg_ClothStep(sf->chr);
        sf->lastClothFrame = s_FrameCounter;
    }
    sf->cloth.seen = 0;
    sf->posed = 1;
}

Chr *ffxDetailedDrawChr(Chr *simple)
{
    int f;
    ShadowFigure *sf;

    if (!ffxFeatures.forceHighPoly) {
        return simple;
    }
    f = figureOf(simple);
    if (f < 0) {
        return simple;
    }
    sf = &s_Figures[f];
    if (!sf->ready || !sf->posed) {
        return simple;
    }
    followSimple(sf, simple);
    return sf->chr;
}
