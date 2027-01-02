/* Runtime detailed character model substitution (shadow Chr in dedicated host arena).
 *
 * The game runs untouched on the low-poly Chr (c001-c008, c043 bride Yuna, c044 groom Seymour)
 * in PS2 32 MB RAM so physics, saves, cameras, and Cache_SweepBG budgets are 100% unchanged.
 * Right before drawing, a shadow Chr holding the detailed cutscene model (c101-c108, c121, c122)
 * in our host-allocated shadow arena (FFX_SHADOW_BASE) is posed from the low-poly skeleton
 * (with articulated 5-bone fingers, voice-driven talking mouths, and TexAnim-driven blinks &
 * facial expressions), skinned via native Apply_Envelope, stepped via Sg_ClothStep, and
 * substituted for drawing.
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

/* Mirror of TexAnim structs from include/ffx/yi_map.h and include/ffx/tex_anim.h
 * (kept local to avoid pulling game libc prototypes from funcs_platform.h). */
typedef struct DmTexAnimTexture {
    s16 h00, h02, w, h;
    s32 offset;
} DmTexAnimTexture;

typedef struct DmTexAnimChannel {
    u8 *image;
    s32 keyIndex;
    s16 x, y, width, height, h10, h12;
    s16 elapsed, extraDuration, timer, phase, mode, hidden;
    s16 textureIndex, h22;
    float stepX, stepY, offsetX, offsetY;
} DmTexAnimChannel;

typedef struct DmTexAnimWorkNew {
    s32 count;
    Chr *owner;
    DmTexAnimChannel ent[64];
    s8 map[32];
    u32 images[4];
    u16 widths[4], heights[4];
    s32 status;
} DmTexAnimWorkNew;

typedef struct DmTexAnimSlot {
    TexAnimHeader *header;
    void *work;
    s32 animation;
    s8 kind, version, speed;
    u8 flags[32];
    u8 pad2F;
} DmTexAnimSlot;

extern SgMemHeap g_SgMemHeaps[3];
extern DmTexAnimSlot g_TexAnimSlots[64];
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
    DM_MAX_MOUTH_BONES = 16,
    DM_MAX_AROUND_BONES = 20,
    DM_MAX_TALKS = 3,
    DM_MAX_LOOKS = 6,
    DM_MAX_SHOWN = 24,
    DM_GROUP_EVENTS = 12,
    DM_TEX_ANIM_SCROLL = 3
};

/* 3x3 column-major rotation/scale + translation, matching ChrSlot.baseMatrix + pos. */
typedef struct Turn {
    float m[3][3]; /* [col][row] */
    float p[3];
} Turn;

/* A bone's local transform under its parent: rotation (deg), translation, scale. */
typedef struct Nine {
    float v[9];
} Nine;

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

static Turn turnFromNine(Nine n)
{
    const float kDeg = 3.14159265f / 180.0f;
    Turn t = turnMul(turnMul(turnAbout(2, n.v[2] * kDeg), turnAbout(1, n.v[1] * kDeg)),
                     turnAbout(0, n.v[0] * kDeg));
    int i, r;

    for (i = 0; i < 3; i++) {
        for (r = 0; r < 3; r++) {
            t.m[i][r] *= n.v[6 + i];
        }
        t.p[i] = n.v[3 + i];
    }
    return t;
}

static Nine nineBetween(Nine a, Nine b, float t)
{
    Nine r;
    int i;

    for (i = 0; i < 9; i++) {
        float d = (i < 3) ? remainderf(b.v[i] - a.v[i], 360.0f) : (b.v[i] - a.v[i]);
        r.v[i] = a.v[i] + d * t;
    }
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

/* A talking clip in CD Group 12 (events): relIdx = index relative to g_CdSys.groupOffsets[12]. */
typedef struct TalkSpec {
    u32 relIdx;
    u32 at;
    u32 first;
    u32 count;
} TalkSpec;

/* A single-frame facial expression pose in CD Group 12 (events). */
typedef struct LookSpec {
    u32 relIdx;
    u32 at;
    u32 picture;
} LookSpec;

/* Maps a low-poly TexAnim picture index to a detailed Look pose. */
typedef struct ShownSpec {
    s8 look;    /* -1: neutral rest pose */
    float much; /* blend factor 0..1 */
    u8 lids;    /* 1: eyelids only (leave brows/mouth untouched) */
} ShownSpec;

typedef struct FaceSpec {
    int mouthCount;
    u16 mouthBones[DM_MAX_MOUTH_BONES];
    u16 jaw, lower, upper;
    int talkCount;
    TalkSpec talks[DM_MAX_TALKS];
    int aroundCount;
    u16 aroundBones[DM_MAX_AROUND_BONES];
    u16 firstLid, lastLid;
    int lookCount;
    LookSpec looks[DM_MAX_LOOKS];
    int shownCount;
    ShownSpec shown[DM_MAX_SHOWN];
    u8 mouths; /* 1: Look poses also drive mouth expression (smiles, laughs, etc.) */
    u16 whose; /* non-zero for wedding models: motion clips belong to this boneCount */
    u16 mouthBonesThere[DM_MAX_MOUTH_BONES];
    u16 aroundBonesThere[DM_MAX_AROUND_BONES];
} FaceSpec;

typedef struct Kind {
    u16 id;           /* low-poly Chr.id (1..8, 43, 44) */
    u16 targetId;     /* detailed model id (101..108, 121, 122) */
    u16 bones;        /* detailed skeleton bone count */
    u16 simple;       /* low-poly skeleton bone count */
    int fingerCount;
    Finger fingers[DM_MAX_FINGERS];
    FaceSpec face;
} Kind;

static const Kind s_Kinds[DM_FIGURES] = {
    /* 0: Tidus c001 -> c101 */
    { 1, 101, 217, 136, 10,
      { {17, 23, 18, 19}, {17, 33, 18, 19}, {17, 28, 20, 21}, {17, 38, 20, 21}, {17, 43, 22, 0},
        {63, 79, 44, 45}, {63, 69, 44, 45}, {63, 84, 46, 47}, {63, 74, 46, 47}, {63, 89, 48, 0} },
      { 12, {104, 105, 106, 107, 108, 109, 110, 111, 112, 113, 114, 115}, 104, 105, 113,
        3, { {4036, 361048, 20, 200}, {3459, 445816, 0, 179}, {2019, 565832, 1300, 200} },
        17, {116, 117, 118, 119, 120, 121, 122, 123, 124, 125, 126, 127, 128, 129, 130, 131, 132}, 129, 132,
        6, { {4989, 476368, 18}, {4036, 361048, 153}, {2019, 565832, 1026}, {2398, 24, 1089}, {7059, 122232, 1146}, {1137, 727656, 525} },
        23, { {-1, 0.0f, 1}, {0, 1.0f, 1},
              {3, 0.3f, 0}, {1, 0.4f, 0}, {1, 0.8f, 0}, {1, 1.0f, 0},
              {5, 0.3f, 0}, {5, 0.6f, 0}, {5, 0.9f, 0},
              {3, 0.3f, 0}, {3, 0.55f, 0}, {3, 0.8f, 0}, {3, 1.0f, 0},
              {2, 0.15f, 0}, {2, 0.4f, 0}, {2, 0.75f, 0}, {2, 1.0f, 0},
              {4, 0.35f, 0}, {4, 0.7f, 0}, {4, 1.0f, 0},
              {3, 0.35f, 0}, {3, 0.7f, 0}, {3, 1.0f, 0} },
        0, 0, { 0 }, { 0 } } },
    /* 1: Yuna c002 -> c102 */
    { 2, 102, 225, 142, 10,
      { {17, 28, 18, 19}, {17, 33, 18, 19}, {17, 23, 20, 21}, {17, 38, 20, 21}, {17, 43, 22, 0},
        {62, 78, 43, 44}, {62, 73, 43, 44}, {62, 83, 45, 46}, {62, 68, 45, 46}, {62, 88, 47, 0} },
      { 10, {103, 104, 105, 106, 109, 110, 111, 112, 113, 114}, 103, 104, 112,
        3, { {4036, 510104, 200, 200}, {1701, 355024, 160, 200}, {2019, 1608552, 680, 200} },
        19, {115, 116, 117, 118, 119, 120, 121, 122, 123, 124, 125, 126, 127, 128, 129, 130, 131, 132, 133}, 128, 133,
        6, { {1066, 357616, 0}, {5873, 86424, 20}, {2020, 843240, 284}, {2379, 1834224, 1348}, {5874, 327712, 148}, {4989, 543832, 56} },
        12, { {-1, 0.0f, 1}, {0, 1.0f, 1}, {1, 0.8f, 0}, {1, 0.8f, 0}, {2, 0.5f, 0}, {2, 0.5f, 0},
              {3, 1.0f, 0}, {3, 1.0f, 0}, {4, 0.9f, 0}, {4, 0.9f, 0}, {5, 1.0f, 0}, {5, 1.0f, 0} },
        1, 0, { 0 }, { 0 } } },
    /* 2: Auron c003 -> c103 */
    { 3, 103, 243, 153, 10,
      { {95, 122, 60, 61}, {95, 117, 60, 61}, {95, 112, 58, 59}, {95, 107, 58, 59}, {95, 127, 57, 0},
        {168, 180, 108, 109}, {168, 185, 108, 109}, {168, 190, 106, 107}, {168, 195, 106, 107}, {168, 175, 105, 0} },
      { 11, {49, 50, 51, 52, 53, 54, 55, 70, 71, 72, 73}, 49, 50, 71,
        3, { {2021, 744872, 160, 200}, {5746, 158888, 40, 200}, {4470, 208968, 40, 200} },
        16, {56, 57, 58, 59, 60, 61, 62, 63, 64, 65, 66, 67, 68, 69, 74, 75}, 67, 69,
        1, { {1965, 661096, 12} },
        2, { {-1, 0.0f, 1}, {0, 1.0f, 1} },
        0, 0, { 0 }, { 0 } } },
    /* 3: Kimahri c004 -> c104 */
    { 4, 104, 232, 156, 10,
      { {64, 70, 33, 34}, {64, 75, 33, 34}, {64, 80, 31, 32}, {64, 85, 31, 32}, {64, 90, 29, 30},
        {110, 121, 56, 57}, {110, 131, 56, 57}, {110, 126, 58, 59}, {110, 116, 58, 59}, {110, 136, 60, 61} },
      { 10, {25, 26, 27, 28, 29, 30, 38, 40, 41, 44}, 25, 26, 26,
        3, { {5728, 232904, 40, 200}, {1680, 116744, 0, 149}, {3459, 786088, 0, 200} },
        13, {20, 21, 22, 23, 24, 31, 32, 33, 34, 35, 36, 37, 39}, 31, 34,
        1, { {5046, 265496, 48} },
        2, { {-1, 0.0f, 1}, {0, 1.0f, 1} },
        0, 0, { 0 }, { 0 } } },
    /* 4: Wakka c005 -> c105 */
    { 5, 105, 218, 134, 10,
      { {94, 115, 54, 55}, {94, 110, 54, 55}, {94, 105, 51, 52}, {94, 100, 51, 52}, {94, 120, 53, 0},
        {141, 162, 81, 82}, {141, 157, 81, 82}, {141, 152, 79, 80}, {141, 147, 79, 80}, {141, 167, 78, 0} },
      { 11, {45, 46, 47, 48, 51, 69, 70, 71, 72, 73, 74}, 45, 46, 70,
        3, { {3946, 185648, 200, 200}, {1803, 819384, 0, 196}, {2399, 250344, 1300, 200} },
        17, {52, 53, 54, 55, 56, 57, 58, 59, 60, 61, 62, 63, 64, 65, 66, 67, 68}, 65, 68,
        4, { {1227, 327984, 32}, {3730, 421976, 8}, {741, 448360, 180}, {741, 296808, 92} },
        6, { {-1, 0.0f, 1}, {0, 1.0f, 1}, {1, 1.0f, 0}, {2, 0.8f, 0}, {3, 1.0f, 0}, {3, 0.9f, 0} },
        1, 0, { 0 }, { 0 } } },
    /* 5: Lulu c006 -> c106 */
    { 6, 106, 260, 181, 10,
      { {90, 106, 92, 93}, {90, 111, 92, 93}, {90, 116, 90, 91}, {90, 101, 90, 91}, {90, 96, 94, 0},
        {135, 151, 117, 118}, {135, 156, 117, 118}, {135, 161, 115, 116}, {135, 146, 115, 116}, {135, 141, 119, 0} },
      { 10, {212, 213, 214, 215, 216, 217, 233, 234, 235, 236}, 212, 213, 234,
        3, { {3459, 927624, 140, 200}, {1012, 287064, 260, 200}, {2433, 1329136, 500, 200} },
        17, {218, 219, 220, 221, 222, 223, 224, 225, 226, 227, 228, 229, 230, 231, 232, 237, 238}, 229, 232,
        3, { {2433, 1329136, 716}, {3947, 125480, 108}, {1299, 1224800, 360} },
        4, { {-1, 0.0f, 1}, {0, 1.0f, 1}, {1, 0.8f, 0}, {2, 0.6f, 0} },
        1, 0, { 0 }, { 0 } } },
    /* 6: Rikku c007 -> c107 */
    { 7, 107, 244, 162, 10,
      { {15, 26, 17, 18}, {15, 31, 17, 18}, {15, 36, 19, 20}, {15, 41, 19, 20}, {15, 46, 16, 0},
        {72, 78, 49, 50}, {72, 83, 49, 50}, {72, 88, 51, 52}, {72, 93, 51, 52}, {72, 98, 48, 0} },
      { 10, {160, 161, 162, 163, 164, 165, 166, 167, 168, 169}, 160, 161, 167,
        3, { {5045, 126208, 140, 200}, {2433, 1446832, 0, 200}, {3459, 1128576, 20, 200} },
        17, {143, 144, 145, 146, 147, 148, 149, 150, 151, 152, 153, 154, 155, 156, 157, 158, 159}, 145, 148,
        5, { {2433, 1423080, 4}, {5603, 483096, 208}, {1965, 827968, 96}, {2433, 1616472, 324}, {5603, 391512, 48} },
        6, { {-1, 0.0f, 1}, {0, 1.0f, 1}, {1, 0.8f, 0}, {2, 1.0f, 0}, {3, 1.0f, 0}, {4, 0.8f, 0} },
        1, 0, { 0 }, { 0 } } },
    /* 7: Seymour c008 -> c108 */
    { 8, 108, 238, 156, 10,
      { {148, 164, 108, 109}, {148, 169, 108, 109}, {148, 174, 110, 111}, {148, 159, 110, 111}, {148, 154, 107, 0},
        {194, 210, 135, 136}, {194, 205, 135, 136}, {194, 200, 133, 134}, {194, 215, 133, 134}, {194, 220, 137, 0} },
      { 10, {99, 100, 101, 102, 103, 104, 118, 119, 120, 121}, 99, 103, 119,
        3, { {3549, 1340032, 740, 200}, {3748, 682608, 100, 200}, {2364, 123016, 60, 200} },
        17, {105, 106, 107, 108, 109, 110, 111, 112, 113, 114, 115, 116, 117, 122, 123, 124, 125}, 114, 117,
        3, { {1066, 364232, 116}, {3748, 885368, 800}, {3748, 682608, 404} },
        4, { {-1, 0.0f, 1}, {0, 1.0f, 1}, {1, 0.6f, 0}, {2, 0.7f, 0} },
        1, 0, { 0 }, { 0 } } },
    /* 8: Bride Yuna c043 -> c121 (uses Yuna's 225-bone talk & blink clips) */
    { 43, 121, 278, 197, 10,
      { {21, 27, 24, 25}, {21, 42, 24, 25}, {21, 32, 22, 23}, {21, 37, 22, 23}, {21, 47, 26, 0},
        {67, 78, 49, 50}, {67, 93, 49, 50}, {67, 83, 47, 48}, {67, 88, 47, 48}, {67, 73, 51, 0} },
      { 6, {109, 110, 114, 115, 116, 117}, 109, 110, 117,
        3, { {4036, 510104, 200, 200}, {1701, 355024, 160, 200}, {2019, 1608552, 680, 200} },
        15, {118, 119, 120, 121, 122, 123, 124, 125, 126, 127, 128, 129, 131, 133, 134}, 129, 134,
        1, { {1066, 357616, 0} },
        2, { {-1, 0.0f, 1}, {0, 1.0f, 1} },
        0, 225,
        {103, 104, 109, 110, 111, 112},
        {115, 116, 117, 118, 119, 120, 121, 122, 123, 126, 127, 128, 130, 132, 133} } },
    /* 9: Groom Seymour c044 -> c122 (uses Seymour's 238-bone talk & blink clips) */
    { 44, 122, 220, 141, 10,
      { {129, 135, 92, 93}, {129, 140, 92, 93}, {129, 145, 94, 95}, {129, 150, 94, 95}, {129, 155, 91, 0},
        {175, 181, 119, 120}, {175, 186, 119, 120}, {175, 191, 117, 118}, {175, 196, 117, 118}, {175, 201, 121, 0} },
      { 7, {83, 84, 88, 104, 105, 106, 107}, 83, 84, 105,
        3, { {3549, 1340032, 740, 200}, {3748, 682608, 100, 200}, {2364, 123016, 60, 200} },
        17, {89, 90, 91, 92, 93, 94, 95, 96, 97, 98, 99, 100, 101, 102, 103, 108, 109}, 100, 103,
        1, { {1066, 364232, 116} },
        2, { {-1, 0.0f, 1}, {0, 1.0f, 1} },
        0, 238,
        {99, 103, 102, 118, 119, 120, 121},
        {105, 106, 107, 108, 109, 110, 111, 112, 113, 124, 125, 114, 115, 116, 117, 122, 123} } }
};

typedef struct TalkClip {
    u32 count;
    int boneCount;
    Nine *frames; /* [count * boneCount] */
    float *open;  /* [count], normalized 0..1 */
} TalkClip;

typedef struct MouthState {
    Nine shut[DM_MAX_MOUTH_BONES];
    Nine now[DM_MAX_MOUTH_BONES];
    int hasNow;
    int talkCount;
    TalkClip talks[DM_MAX_TALKS];
    int talking;
    int heard;
    u64 since;
    u64 last;
    int talkIdx;
    int turn;
    float at;
    float much;
    float loud;
    float loudest;
} MouthState;

typedef struct EyesState {
    Nine plain[DM_MAX_AROUND_BONES];
    Nine now[DM_MAX_AROUND_BONES];
    Nine mouth[DM_MAX_MOUTH_BONES];
    Nine looks[DM_MAX_LOOKS][DM_MAX_AROUND_BONES];
    Nine lookMouths[DM_MAX_LOOKS][DM_MAX_MOUTH_BONES];
    int hasNow;
    int hasMouth;
    u64 last;
    int shown;
} EyesState;

typedef struct ShadowFigure {
    int tried;
    int ready;
    int posed;
    Chr *chr;
    ChrParam *param;
    u16 bones;
    u16 from[DM_MAX_BONES];
    u16 parent[DM_MAX_BONES];
    s8 mouthBoneIdx[DM_MAX_BONES];
    s8 aroundBoneIdx[DM_MAX_BONES];
    Turn rest[DM_MAX_BONES];
    MouthState mouth;
    EyesState eyes;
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
static int s_FrameSpeechLevel;

/* Single-entry decoded event-file cache used while loading a figure's clips. */
static struct {
    int relIdx;
    u8 *data;
    u32 size;
} s_FileCache = { -1, NULL, 0 };

static int detailedLog(void)
{
    static int on = -1;
    if (on < 0) {
        on = getenv("FFX_DETAILED_LOG") != NULL;
    }
    return on;
}

static int mouthLog(void)
{
    static int on = -1;
    if (on < 0) {
        on = getenv("FFX_MOUTH_LOG") != NULL;
    }
    return on;
}

static int forcedLookIndex(void)
{
    static int val = -2;
    if (val == -2) {
        const char *s = getenv("FFX_MODEL_LOOK");
        val = (s && *s) ? atoi(s) : -1;
    }
    return val;
}

static int figureOf(const Chr *simple)
{
    int f;

    if (!simple || !simple->hdr) {
        return -1;
    }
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

static int findU16(const u16 *arr, int count, u16 val)
{
    int i;
    for (i = 0; i < count; i++) {
        if (arr[i] == val) {
            return i;
        }
    }
    return -1;
}

static u16 rdU16(const u8 *d, u32 size, u32 a)
{
    u16 v = 0;
    if (a + 2 <= size) {
        memcpy(&v, d + a, 2);
    }
    return v;
}

static u32 rdU32(const u8 *d, u32 size, u32 a)
{
    u32 v = 0;
    if (a + 4 <= size) {
        memcpy(&v, d + a, 4);
    }
    return v;
}

/* Read & decompress a file from a CD group (region-independent via g_CdSys.groupOffsets). */
static u8 *readGroupFileAlloc(int group, int relIdx, u32 *outSize)
{
    int fatIdx, compressed;
    u32 *fat, startSec, endSec, sectors, storedBytes, rawBytes;
    u8 *raw, *dst;

    *outSize = 0;
    if (!g_CdSys.fat || !g_CdSys.groupOffsets || relIdx < 0) {
        return NULL;
    }
    fatIdx = g_CdSys.groupOffsets[group] + relIdx;
    if (fatIdx < 0) {
        return NULL;
    }
    fat = (u32 *)g_CdSys.fat + fatIdx;
    if (*fat & 0x800000u) {
        return NULL;
    }
    startSec = (u32)cd_module_file_sector(group, relIdx);
    endSec = fat[1] & 0x3FFFFFu;
    if (endSec <= (*fat & 0x3FFFFFu)) {
        return NULL;
    }
    sectors = endSec - (*fat & 0x3FFFFFu);
    if (sectors == 0 || sectors > 2048) {
        return NULL;
    }
    storedBytes = (sectors << 11) - ((*fat >> 24) << 3);
    compressed = (*fat & 0x400000u) != 0;
    rawBytes = sectors << 11;

    raw = (u8 *)malloc(rawBytes);
    if (!raw) {
        return NULL;
    }
    if (ffxDiscRead(startSec, sectors, raw) != 0) {
        free(raw);
        return NULL;
    }
    if (!compressed) {
        *outSize = storedBytes;
        return raw;
    }
    if (storedBytes >= 5 && (raw[0] == 1 || raw[0] == 2)) {
        u32 unpacked = (u32)raw[1] | ((u32)raw[2] << 8) | ((u32)raw[3] << 16) | ((u32)raw[4] << 24);
        if (unpacked > 0 && unpacked <= (4u << 20)) {
            dst = (u8 *)malloc(unpacked + 0x1000);
            if (dst) {
                sa_decode(dst, raw);
                free(raw);
                *outSize = unpacked;
                return dst;
            }
        }
    }
    free(raw);
    return NULL;
}

static const u8 *getEventFileCached(int relIdx, u32 *outSize)
{
    if (s_FileCache.relIdx == relIdx && s_FileCache.data) {
        *outSize = s_FileCache.size;
        return s_FileCache.data;
    }
    free(s_FileCache.data);
    s_FileCache.data = readGroupFileAlloc(DM_GROUP_EVENTS, relIdx, &s_FileCache.size);
    s_FileCache.relIdx = s_FileCache.data ? relIdx : -1;
    *outSize = s_FileCache.size;
    return s_FileCache.data;
}

static void clearFileCache(void)
{
    free(s_FileCache.data);
    s_FileCache.data = NULL;
    s_FileCache.size = 0;
    s_FileCache.relIdx = -1;
}

/* Read a character model archive directly into the shadow slice buffer. */
static u32 readModelArchive(int targetId, u8 *dst, u32 maxBytes)
{
    int romIdx, group;
    u32 sz = 0;
    u8 *buf;

    if (!g_CdSys.fat || !g_CdSys.groupOffsets) {
        return 0;
    }
    romIdx = Ch_RomGetNumNoSideEffects(targetId);
    if (romIdx < 0) {
        return 0;
    }
    group = g_ChrRomModuleByKind[0];
    buf = readGroupFileAlloc(group, romIdx, &sz);
    if (!buf) {
        return 0;
    }
    if (sz > maxBytes) {
        free(buf);
        return 0;
    }
    memcpy(dst, buf, sz);
    free(buf);
    return sz;
}

/* Decode a slice [first .. first+count) of FFX motion curves for a subset of bones. */
static Nine *decodeMotionPiece(const TalkSpec *w, const u16 *which, int whichCount,
                               const Nine *plain, u16 expectedBones)
{
    u32 dSize = 0;
    const u8 *d = getEventFileCached((int)w->relIdx, &dSize);
    u32 bits, at, i, f;
    Nine *out;
    int b, c;

    if (!d || w->at + 16 > dSize || whichCount <= 0 || w->count == 0) {
        return NULL;
    }
    if (rdU16(d, dSize, w->at + 2) != expectedBones || rdU16(d, dSize, w->at) < w->first + w->count) {
        return NULL;
    }
    bits = w->at + rdU32(d, dSize, w->at + 8);
    at = w->at + rdU32(d, dSize, w->at + 12);

    out = (Nine *)calloc((size_t)w->count * (size_t)whichCount, sizeof(Nine));
    if (!out) {
        return NULL;
    }

    for (i = 0; i < (u32)expectedBones * 9u; i++) {
        u32 wordOff = bits + (i / 32u) * 8u + ((i % 32u) / 16u) * 4u;
        u32 kind = (rdU32(d, dSize, wordOff) >> ((i % 16u) * 2u)) & 3u;
        int boneIdx = findU16(which, whichCount, (u16)(i / 9u));
        int curve = (int)(i % 9u);

        if (kind < 3u) {
            int val = (kind == 0u) ? 0 : (kind == 1u) ? 4096 : (s16)rdU16(d, dSize, at);
            if (kind == 2u) {
                at += 2u;
            }
            if (boneIdx >= 0) {
                float fv = (curve < 3) ? ((float)val * 360.0f / 4096.0f)
                         : (curve < 6) ? (float)val
                                       : ((float)val / 4096.0f);
                for (f = 0; f < w->count; f++) {
                    out[f * (u32)whichCount + (u32)boneIdx].v[curve] = fv;
                }
            }
            continue;
        }
        {
            u32 len = (u32)rdU16(d, dSize, at) & ~1u;
            u32 end = at + len;
            int val = 0, step = 0, again = 0;
            u32 p = at + 2u;

            if (end <= at || end > dSize) {
                free(out);
                return NULL;
            }
            if (boneIdx >= 0) {
                for (f = 0; f < w->first + w->count; f++) {
                    if (again) {
                        again--;
                    } else if (p < end) {
                        int ch = d[p++];
                        if ((ch & 0xC0) == 0xC0) {
                            int hi = (s8)d[p < end ? p : end - 1];
                            step = (ch & 63) | (hi * 64);
                            p++;
                        } else if (ch & 0x80) {
                            again = ch & 63;
                        } else {
                            step = (ch & 0x40) ? (ch - 128) : ch;
                        }
                    }
                    val += step;
                    if (f >= w->first) {
                        float fv = (curve < 3) ? ((float)val * 360.0f / 4096.0f)
                                 : (curve < 6) ? (float)val
                                               : ((float)val / 4096.0f);
                        out[(f - w->first) * (u32)whichCount + (u32)boneIdx].v[curve] = fv;
                    }
                }
            }
            at = end;
        }
    }

    for (f = 0; f < w->count; f++) {
        for (b = 0; b < whichCount; b++) {
            Nine *n = &out[f * (u32)whichCount + (u32)b];
            for (c = 3; c < 6; c++) {
                n->v[c] = plain[b].v[c] + (n->v[c] - truncf(plain[b].v[c] / 10.0f)) * 10.0f;
            }
        }
    }
    return out;
}

static int cmpFloat(const void *a, const void *b)
{
    float fa = *(const float *)a;
    float fb = *(const float *)b;
    return (fa > fb) - (fa < fb);
}

static int loadTalkClip(const TalkSpec *w, const FaceSpec *face, const Nine *shut, u16 modelBones, TalkClip *dst)
{
    const u16 *readBones = face->whose ? face->mouthBonesThere : face->mouthBones;
    u16 expectedBones = face->whose ? face->whose : modelBones;
    Nine *frames = decodeMotionPiece(w, readBones, face->mouthCount, shut, expectedBones);
    int jawIdx, lowIdx, upIdx;
    float *open, *sorted, least, most;
    u32 f;

    if (!frames || w->count <= 20) {
        free(frames);
        return 0;
    }
    jawIdx = findU16(face->mouthBones, face->mouthCount, face->jaw);
    lowIdx = findU16(face->mouthBones, face->mouthCount, face->lower);
    upIdx = findU16(face->mouthBones, face->mouthCount, face->upper);
    if (jawIdx < 0 || lowIdx < 0 || upIdx < 0) {
        free(frames);
        return 0;
    }
    open = (float *)malloc(w->count * sizeof(float));
    sorted = (float *)malloc(w->count * sizeof(float));
    if (!open || !sorted) {
        free(frames);
        free(open);
        free(sorted);
        return 0;
    }

    for (f = 0; f < w->count; f++) {
        const Nine *pic = &frames[f * (u32)face->mouthCount];
        float v = remainderf(pic[jawIdx].v[0], 360.0f) * 11.0f
                + (pic[lowIdx].v[4] - shut[lowIdx].v[4] - pic[upIdx].v[4] + shut[upIdx].v[4]) * 0.6f;
        open[f] = v;
        sorted[f] = v;
    }
    qsort(sorted, w->count, sizeof(float), cmpFloat);
    least = sorted[w->count / 20u];
    most = sorted[(w->count * 9u) / 10u];
    if (most < least + 1.0f) {
        most = least + 1.0f;
    }
    for (f = 0; f < w->count; f++) {
        float v = (open[f] - least) / (most - least);
        open[f] = v < 0.0f ? 0.0f : v > 1.0f ? 1.0f : v;
    }
    free(sorted);

    dst->count = w->count;
    dst->boneCount = face->mouthCount;
    dst->frames = frames;
    dst->open = open;
    return 1;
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

static void capturePlainNine(const ChrBoneInit *boneInit, const u16 *which, int count, Nine *out)
{
    int i;
    for (i = 0; i < count; i++) {
        const ChrBoneInit *bi = &boneInit[which[i]];
        out[i].v[0] = (float)bi->rotX / 100.0f;
        out[i].v[1] = (float)bi->rotY / 100.0f;
        out[i].v[2] = (float)bi->rotZ / 100.0f;
        out[i].v[3] = (float)bi->transX;
        out[i].v[4] = (float)bi->transY;
        out[i].v[5] = (float)bi->transZ;
        out[i].v[6] = (float)bi->scaleX / 4096.0f;
        out[i].v[7] = (float)bi->scaleY / 4096.0f;
        out[i].v[8] = (float)bi->scaleZ / 4096.0f;
    }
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
    u16 b, whose;
    s32 i;
    int loadedLooks = 0;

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
        sf->mouthBoneIdx[b] = (s8)findU16(k->face.mouthBones, k->face.mouthCount, b);
        sf->aroundBoneIdx[b] = (s8)findU16(k->face.aroundBones, k->face.aroundCount, b);
        sf->rest[b] = turnIdentity();
    }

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
            float sc[3] = { (float)bi->scaleX / 4096.0f, (float)bi->scaleY / 4096.0f, (float)bi->scaleZ / 4096.0f };
            for (axis = 0; axis < 3; axis++) {
                for (row = 0; row < 3; row++) {
                    t.m[axis][row] *= sc[axis];
                }
                t.p[axis] = slot->translation[axis];
            }
        }
        sf->rest[b] = t;
    }

    /* Wedding low-poly heads have a jaw in a different place: keep mouth & children unmapped. */
    if (k->face.whose) {
        for (b = 0; b < sf->bones; b++) {
            u16 up = sf->parent[b];
            if (findU16(k->face.mouthBones, k->face.mouthCount, b) >= 0 ||
                (up < b && sf->from[up] == 0xFFFF &&
                 findU16(k->face.mouthBones, k->face.mouthCount, up) >= 0)) {
                sf->from[b] = 0xFFFF;
            }
        }
    }

    /* Load rest poses + close-up facial expressions (looks) + talking clips. */
    memset(&sf->mouth, 0, sizeof(sf->mouth));
    memset(&sf->eyes, 0, sizeof(sf->eyes));
    sf->mouth.loudest = 7000.0f;
    sf->eyes.shown = -2;

    capturePlainNine(boneInit, k->face.mouthBones, k->face.mouthCount, sf->mouth.shut);
    capturePlainNine(boneInit, k->face.aroundBones, k->face.aroundCount, sf->eyes.plain);

    whose = k->face.whose ? k->face.whose : sf->bones;
    for (i = 0; i < k->face.lookCount; i++) {
        const LookSpec *lk = &k->face.looks[i];
        TalkSpec oneSpec = { lk->relIdx, lk->at, lk->picture, 1 };
        const u16 *readAround = k->face.whose ? k->face.aroundBonesThere : k->face.aroundBones;
        Nine *pose = decodeMotionPiece(&oneSpec, readAround, k->face.aroundCount, sf->eyes.plain, whose);

        if (pose) {
            memcpy(sf->eyes.looks[i], pose, (size_t)k->face.aroundCount * sizeof(Nine));
            free(pose);
            loadedLooks++;
        } else {
            memcpy(sf->eyes.looks[i], sf->eyes.plain, (size_t)k->face.aroundCount * sizeof(Nine));
        }
        if (k->face.mouths) {
            const u16 *readMouth = k->face.whose ? k->face.mouthBonesThere : k->face.mouthBones;
            Nine *mp = decodeMotionPiece(&oneSpec, readMouth, k->face.mouthCount, sf->mouth.shut, whose);
            if (mp) {
                memcpy(sf->eyes.lookMouths[i], mp, (size_t)k->face.mouthCount * sizeof(Nine));
                free(mp);
            } else {
                memcpy(sf->eyes.lookMouths[i], sf->mouth.shut, (size_t)k->face.mouthCount * sizeof(Nine));
            }
        }
    }

    for (i = 0; i < k->face.talkCount; i++) {
        if (loadTalkClip(&k->face.talks[i], &k->face, sf->mouth.shut, sf->bones,
                         &sf->mouth.talks[sf->mouth.talkCount])) {
            sf->mouth.talkCount++;
        }
    }
    clearFileCache();
    if (sf->mouth.talkCount > 0) {
        ffxSoundWantSpeechLevel(1);
    }

    if (detailedLog()) {
        int mapped = 0;
        for (b = 0; b < sf->bones; b++) {
            if (sf->from[b] != 0xFFFF) {
                mapped++;
            }
        }
        ffxLog("[detailed] figure %d (c%03u -> c%03u): %u bones (%d mapped), %d talks, %d/%d looks, %u KB",
               figure, k->id, k->targetId, sf->bones, mapped, sf->mouth.talkCount,
               loadedLooks, k->face.lookCount, arcSize >> 10);
    }
    return 1;
}

static void applyShownPicture(const EyesState *e, const FaceSpec *face, const Nine *shut,
                              int picture, Nine *toAround, Nine *toMouth)
{
    const ShownSpec *w = &face->shown[picture];
    int b;

    for (b = 0; b < face->aroundCount; b++) {
        if (w->lids && (face->aroundBones[b] < face->firstLid || face->aroundBones[b] > face->lastLid)) {
            continue;
        }
        toAround[b] = (w->look < 0) ? e->plain[b] : nineBetween(e->plain[b], e->looks[w->look][b], w->much);
    }
    if (face->mouths && !w->lids && w->look >= 0) {
        for (b = 0; b < face->mouthCount; b++) {
            toMouth[b] = nineBetween(shut[b], e->lookMouths[w->look][b], w->much);
        }
    }
}

/* Drive eyelids, brows, cheeks, and (where supported) smile/frown mouth from simple's TexAnim. */
static void stepEyes(EyesState *e, const FaceSpec *face, const Nine *shut, const Chr *simple)
{
    Nine toAround[DM_MAX_AROUND_BONES];
    Nine toMouth[DM_MAX_MOUTH_BONES];
    int shown = -1;
    int forced = forcedLookIndex();
    u64 frame = s_FrameCounter;
    int b;

    memcpy(toAround, e->plain, (size_t)face->aroundCount * sizeof(Nine));
    if (face->mouths) {
        memcpy(toMouth, shut, (size_t)face->mouthCount * sizeof(Nine));
    }

    if (forced >= 0 && forced < face->shownCount) {
        applyShownPicture(e, face, shut, forced, toAround, toMouth);
        shown = forced;
    } else if (simple->textureAnim) {
        const DmTexAnimSlot *slot = &g_TexAnimSlots[simple->textureAnimSlot & 63];
        const TexAnimHeader *hdr = slot->header;
        const DmTexAnimWorkNew *work = (const DmTexAnimWorkNew *)slot->work;
        if (hdr && work && hdr->kind == 2) {
            const DmTexAnimTexture *texTbl = (const DmTexAnimTexture *)((const u8 *)hdr + hdr->texturesOffset);
            s32 areas = work->count < 32 ? work->count : 32;
            s32 i;
            for (i = 0; i < areas; i++) {
                const DmTexAnimChannel *ent = &work->ent[i];
                int n;
                if (!ent->image || work->map[i] == -1 || ent->hidden || ent->mode == DM_TEX_ANIM_SCROLL) {
                    continue;
                }
                for (n = 0; n < face->shownCount; n++) {
                    if ((const u8 *)hdr + texTbl[n].offset == ent->image) {
                        applyShownPicture(e, face, shut, n, toAround, toMouth);
                        shown = n;
                        break;
                    }
                }
            }
        }
    }

    if (detailedLog() && shown != e->shown) {
        ffxLog("[detailed] figure c%03u looks: %d (frame %llu)",
               simple->id, shown, (unsigned long long)frame);
    }
    e->shown = shown;

    if (!e->hasNow || frame < e->last || frame - e->last > 30) {
        memcpy(e->now, toAround, (size_t)face->aroundCount * sizeof(Nine));
        if (face->mouths) {
            memcpy(e->mouth, toMouth, (size_t)face->mouthCount * sizeof(Nine));
            e->hasMouth = 1;
        } else {
            e->hasMouth = 0;
        }
        e->hasNow = 1;
    } else {
        float pictures = (float)(frame - e->last);
        float part;
        if (pictures > 4.0f) {
            pictures = 4.0f;
        }
        part = 1.0f - powf(0.4f, pictures);
        for (b = 0; b < face->aroundCount; b++) {
            e->now[b] = nineBetween(e->now[b], toAround[b], part);
        }
        if (face->mouths) {
            for (b = 0; b < face->mouthCount; b++) {
                e->mouth[b] = nineBetween(e->mouth[b], toMouth[b], part);
            }
            e->hasMouth = 1;
        }
    }
    e->last = frame;
}

/* Advance voice-driven mouth animation, blending with expression mouth (e.g. smile) when present. */
static int stepMouth(MouthState *m, int boneCount, int talks, const Nine *stillMouth, int hasStill, Nine *outMouth)
{
    u64 frame = s_FrameCounter;
    float pictures;
    int level = s_FrameSpeechLevel;
    const TalkClip *clip;
    float most, wanted = 0.0f;
    int b;
    u32 a;

    if (frame < m->last || frame - m->last > 30) {
        m->much = 0.0f;
        m->talking = 0;
        m->hasNow = 0;
    }
    pictures = (float)(frame - m->last);
    if (pictures < 0.0f) {
        pictures = 0.0f;
    } else if (pictures > 4.0f) {
        pictures = 4.0f;
    }
    m->last = frame;

    if (m->talkCount <= 0) {
        if (hasStill) {
            memcpy(outMouth, stillMouth, (size_t)boneCount * sizeof(Nine));
            return 1;
        }
        return 0;
    }
    if (talks && !m->talking) {
        m->talkIdx = m->turn % m->talkCount;
        m->at = (float)((m->turn * 67) % (int)(m->talks[m->talkIdx].count - 10u));
        m->turn++;
        m->since = frame;
        m->heard = 0;
        m->loud = 0.0f;
    }
    m->talking = talks;

    clip = &m->talks[m->talkIdx];
    most = (float)(clip->count - 2u);
    if (talks && pictures > 0.0f) {
        int anew = (level > 250 && !m->heard);
        float decay;
        if (level > 250) {
            m->heard = 1;
        }
        decay = m->loudest * (1.0f - 0.002f * pictures);
        m->loudest = decay > (float)level ? decay : (float)level;
        if (m->loudest < 3000.0f) {
            m->loudest = 3000.0f;
        }
        if (m->heard) {
            float best = 1e9f, to = m->at;
            int far = anew ? (int)most - 1 : 40;
            int i;
            m->loud = (float)level / m->loudest;
            if (m->loud > 1.0f) {
                m->loud = 1.0f;
            }
            for (i = 1; i <= far; i++) {
                float cand = fmodf(m->at + (float)i * pictures, most);
                float pen = (i <= 5) ? (0.03f * (float)(i - 1))
                          : anew ? 0.3f
                                 : (0.3f + 0.004f * (float)(i - 5));
                float off = fabsf(clip->open[(u32)cand] - m->loud) + pen;
                if (off < best) {
                    best = off;
                    to = cand;
                }
            }
            m->at = to;
            wanted = m->loud * 5.0f;
            if (wanted > 1.0f) {
                wanted = 1.0f;
            }
        } else if (frame - m->since > 15) {
            m->at = (m->at + pictures > most) ? 0.0f : (m->at + pictures);
            wanted = 1.0f;
        }
    }

    {
        float blend = 0.55f * pictures;
        if (blend > 1.0f) {
            blend = 1.0f;
        }
        m->much += (wanted - m->much) * blend;
    }

    if (mouthLog() && talks) {
        ffxLog("[mouth] frame %llu: voice %d loud %.2f clip %d at %.1f open %.2f much %.2f",
               (unsigned long long)frame, level, m->loud, m->talkIdx, m->at,
               clip->open[(u32)m->at], m->much);
    }

    if (m->much < 0.01f) {
        m->hasNow = 0;
        if (hasStill) {
            memcpy(outMouth, stillMouth, (size_t)boneCount * sizeof(Nine));
            return 1;
        }
        return 0;
    }

    a = (u32)m->at;
    if (a + 1u >= clip->count) {
        a = clip->count - 2u;
    }
    {
        float frac = m->at - (float)a;
        float smooth = 0.65f * pictures;
        if (smooth > 1.0f) {
            smooth = 1.0f;
        }
        for (b = 0; b < boneCount; b++) {
            Nine cur = nineBetween(clip->frames[a * (u32)boneCount + (u32)b],
                                   clip->frames[(a + 1u) * (u32)boneCount + (u32)b], frac);
            Nine base = hasStill ? stillMouth[b] : m->shut[b];
            Nine r;
            if (hasStill) {
                int c;
                for (c = 0; c < 9; c++) {
                    float d = (c < 3) ? remainderf(stillMouth[b].v[c] - m->shut[b].v[c], 360.0f)
                                      : (stillMouth[b].v[c] - m->shut[b].v[c]);
                    cur.v[c] += d * 0.5f;
                }
            }
            r = nineBetween(base, cur, m->much);
            if (m->hasNow) {
                r = nineBetween(m->now[b], r, smooth);
            }
            m->now[b] = r;
            outMouth[b] = r;
        }
        m->hasNow = 1;
    }
    return 1;
}

static void poseFigure(ShadowFigure *sf, const Kind *k, const Chr *simple)
{
    Turn now[DM_MAX_BONES];
    Nine mouthPose[DM_MAX_MOUTH_BONES];
    int hasMouth;
    u16 b;
    int fi, i, j;

    stepEyes(&sf->eyes, &k->face, sf->mouth.shut, simple);
    hasMouth = stepMouth(&sf->mouth, k->face.mouthCount, simple->mouthAutoTalk != 0,
                         sf->eyes.mouth, sf->eyes.hasMouth, mouthPose);

    for (b = 0; b < sf->bones; b++) {
        if (sf->from[b] != 0xFFFF) {
            now[b] = slotGetMatrix(&simple->slots[sf->from[b]]);
        } else {
            Turn local = sf->rest[b];
            if (hasMouth && sf->mouthBoneIdx[b] >= 0) {
                local = turnFromNine(mouthPose[sf->mouthBoneIdx[b]]);
            }
            if (sf->eyes.hasNow && sf->aroundBoneIdx[b] >= 0) {
                local = turnFromNine(sf->eyes.now[sf->aroundBoneIdx[b]]);
            }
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
        if (s_WasOn) {
            ffxSoundWantSpeechLevel(0);
            s_WasOn = 0;
        }
        s_FrameSpeechLevel = 0;
        return;
    }
    s_FrameSpeechLevel = ffxSoundGetSpeechLevel();
    if (!s_WasOn) {
        for (f = 0; f < DM_FIGURES; f++) {
            s_Figures[f].posed = 0;
            if (s_Figures[f].ready && s_Figures[f].mouth.talkCount > 0) {
                ffxSoundWantSpeechLevel(1);
            }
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
    /* Sync only fields modified by Ch_PLightCalc / qsort between skinning and drawing. */
    memcpy(sf->chr->lightColors, simple->lightColors, sizeof(sf->chr->lightColors));
    memcpy(sf->chr->lightDirections, simple->lightDirections, sizeof(sf->chr->lightDirections));
    sf->chr->shadeEffectR = simple->shadeEffectR;
    sf->chr->shadeEffectG = simple->shadeEffectG;
    sf->chr->shadeEffectB = simple->shadeEffectB;
    sf->chr->drawOrderZ = simple->drawOrderZ;
    sf->chr->hideFlags = simple->hideFlags;
    memcpy(sf->chr->tweens, simple->tweens, sizeof(sf->chr->tweens));
    return sf->chr;
}
