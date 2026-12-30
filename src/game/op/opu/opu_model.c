/* tu_321 0x2a43d8-0x2a6fe8: low; ~opu (config/tu_map.tsv) */
/* Commands of the effect scripts, called through the command table by opu_main_host in opus.c. They set the
 * matrix of a unit, place a unit on a bone of a character, or give the character the matrix of the unit. Others run
 * particle effects, play character motions and prepare models for drawing: effect models, copies of character models,
 * and models that break into flying triangles. The bone and matrix helpers also serve the drawing files. */
#include "common.h"
#include "ffx/opus_operand.h"
#include "ffx/model_draw.h"
#include "opu_vu0.h"
#include "../opp_vu0.h"
#include "../op_md_scratch.h"
#include "ffx/op_trail.h"
#include "ffx/op_packed_resource.h"
#include "ffx/particle_light.h"
#include "ffx/particle_work_ext.h"
#include "ffx/globals.h"
#include "ffx/host_hooks.h"

VU0_CHECK_OFFSET(ScriptSub, params[1], 0x40);
VU0_CHECK_OFFSET(ScriptSub, pos, 0x90);
VU0_CHECK_OFFSET(ScriptThread, drawMatrix, 0xC0);

void op_unit_m_scale2(void *dst, void *scale);
void op_rt_m_6(void *dst, void *matrix, void *angles, void *position, int order);
void op_mul_m33(void *dst, void *a, void *b);
void op_apply_m_w1(void *dst, void *matrix, void *point);

/* Where the textures of a character go for a copy of its models: base addresses of the pictures and of the palettes, in GS
 * blocks. -1 is the own place of the character. */
enum { COPY_IMAGE_BASE = 0x3C00, COPY_CLUT_BASE = 0x2EE0, OWN_TEXTURE_BASE = -1 };

/* The matrices of a character and its bones count thousandths of a unit of length */
#define CHARA_SCALE 0.001f

/* MD_ETC_DRAW: fixed addresses of the list of normals and of the work area for it. Only the 128 MB of a development unit
 * reach that far. */
#define ETC_NORMAL_INDEX ((void *)EE_ADDR(0x6800000))
#define ETC_NORMAL_WORK ((void *)EE_ADDR(0x6C00000))

typedef struct {
    u16 opcode;
    s16 xyz[3];
} OpuWorldScale;

/* Matrix of the unit from params[0] (angles) and its position, scale 1 or three operands / 256 (0x400). It is multiplied by the
 * matrix of the thread; 0x200: only the position is. 0x800: neither, with 0x200 all but the position. Bits 0x7000:
 * order of the turns, see op_rt_m_6. */
u16 *opu_world(ScriptThread *th, u16 *pc)
{
    const OpuWorldScale *cmd = (const OpuWorldScale *)pc;
    ScriptSub *sub;
    int order;

    sub = EE_GET(ScriptSub *, th->sub);

    if (th->flags & 0x400) {
        th->result.values[0][0] = cmd->xyz[0];
        th->result.values[0][1] = cmd->xyz[1];
        th->result.values[0][2] = cmd->xyz[2];
        th->result.values[0][0] *= 1.0f / OPU_FACTOR_ONE;
        th->result.values[0][1] *= 1.0f / OPU_FACTOR_ONE;
        th->result.values[0][2] *= 1.0f / OPU_FACTOR_ONE;
        pc += 4;
        op_unit_m_scale2(th, th);
    } else {
        op_unit_m_scale(th, 1.0f);
        pc += 1;
    }
    order = (th->flags & 0x7000) >> 12;
    sub->matrixFlags = order;
    op_rt_m_6(th, th, sub->params[0].xyz, sub->pos, order);
    if (!(th->flags & 0x800)) {
        if (!(th->flags & 0x200)) {
            op_mul_m(sub->data.localMatrix, th->localMatrix, th);
        } else {
            op_apply_m_w1(th->translation, th->localMatrix, th->translation);
            op_m_copy(sub->data.localMatrix, th);
        }
    } else {
        if (th->flags & 0x200) {
            float (*matrix)[4] = sub->data.localMatrix;
            op_mul_m33(matrix, th->localMatrix, th);
            MMI_COPY_VEC_V0_MEM(matrix[3], th->translation);
        } else {
            op_m_copy(sub->data.localMatrix, th);
        }
    }
    return pc;
}

void sceVu0CameraMatrix(void *dst, float *position, void *direction, s32 *up);
extern float g_OpuLocalEtcUpVec[];

/* Matrix along the line from one unit to another, at this unit or at 0 (0x400). 0x8000: multiplied by the matrix of the thread.
 * 0x200: instead a camera matrix at this unit with that direction. */
u16 *opu_local_etc(ScriptThread *th, u16 *pc)
{
    ScriptSub *sub = EE_GET(ScriptSub *, th->sub);
    ScriptSub *from = opus_no_get(&th->pool, sub, (s16)pc[1]);
    ScriptSub *to = opus_no_get(&th->pool, sub, (s16)pc[2]);
    float (*m)[4];
    u32 flags;

    OPU_POS_DELTA(th, from, to);
    flags = th->flags;
    flags &= 0x400;
    if (flags) {
        MMI_SQ_ZERO(0x10, th);
        m = th->workMatrix.values;
        op_vector_m(m[0], th->result.values[1], th->result.values[0]);
    } else {
        m = th->workMatrix.values;
        op_vector_m(m[0], sub->pos, th->result.values[0]);
        OPU_SET_TRANSLATION(m, sub);
    }
    flags = th->flags;
    if ((s16)flags & 0x8000) {
        op_mul_m(sub->data.localMatrix, th->localMatrix, m);
    } else if (flags & 0x200) {
        sceVu0CameraMatrix(sub->data.localMatrix, sub->pos, th, (s32 *)g_OpuLocalEtcUpVec);
    } else {
        op_m_copy(sub->data.localMatrix, m);
    }
    return pc + 3;
}

void opus_get_bone_matrix(void *dst, Chr *chr, int bone);
void opus_chara_root_m_get(void *dst, Chr *chr);
void opus_chara_matrix_jack(Chr *chr, float *matrix);
void op_rot_m(void *dst, void *matrix, void *angles);
void op_trans_m(void *dst, void *matrix, void *position);

enum {
    MATRIX_ETC_POSITION_INTO = 0,        /* the position goes into the space of the matrix of another unit */
    MATRIX_ETC_BONE = 0x1000,            /* matrix of a bone */
    MATRIX_ETC_APPLY_POSITION = 0x2000,  /* goes to the position, which it transforms itself */
    MATRIX_ETC_TIMES_THREAD = 0x3000,    /* times the matrix of the thread */
    MATRIX_ETC_MOVE = 0x4000,            /* moved by the position */
    MATRIX_ETC_CHARA_BONE = 0x5000,      /* matrix of the character times that of a bone */
    MATRIX_ETC_TO_CHARA = 0x6000,        /* the character gets the matrix */
    MATRIX_ETC_TURN = 0x7000,            /* turned by params[0] */
    MATRIX_ETC_CHARA_TIMES = 0x8000      /* matrix of the character times this one */
};

/* Works on the matrix of the unit. */
u16 *opu_matrix_etc(ScriptThread *th, u16 *pc)
{
    ScriptSub *sub = EE_GET(ScriptSub *, th->sub);
    Chr *chr = (Chr *)owu_chr_hd[sub->characterId];
    u16 savedLocalId;
    void *matrix;

    switch ((s16)th->flags & OPUS_OP_VARIANT) {
    case MATRIX_ETC_POSITION_INTO:
        savedLocalId = sub->control.local.id;
        sub->control.local.id = pc[1];
        matrix = opus_local_get(th, sub);
        pc += 2;
        sceVu0InversMatrix(th, matrix);
        op_apply_m_w1(sub->pos, th, sub->pos);
        op_xyz_scale(sub->params[1].xyz, sub->pos, OPU_POS_UNITS);
        sub->control.local.id = savedLocalId;
        break;
    case MATRIX_ETC_BONE:
        opus_get_bone_matrix(sub->data.localMatrix, chr, (s16)pc[1]);
        pc += 2;
        break;
    case MATRIX_ETC_CHARA_BONE:
        opus_chara_root_m_get(th, chr);
        matrix = th->workMatrix.values[0];
        opus_get_bone_matrix(matrix, chr, (s16)pc[1]);
        pc += 2;
        op_mul_m(sub->data.localMatrix, th, matrix);
        break;
    case MATRIX_ETC_APPLY_POSITION:
        op_apply_m_w1(sub->data.localMatrix[3], sub->data.localMatrix, sub->pos);
        pc += 1;
        break;
    case MATRIX_ETC_TIMES_THREAD:
        pc += 1;
        op_mul_m(sub->data.localMatrix, sub->data.localMatrix, th->localMatrix);
        break;
    case MATRIX_ETC_MOVE:
        pc += 1;
        op_trans_m(sub->data.localMatrix, sub->data.localMatrix, sub->pos);
        break;
    case MATRIX_ETC_TO_CHARA:
        opus_chara_matrix_jack(chr, sub->data.localMatrix[0]);
        pc += 1;
        break;
    case MATRIX_ETC_TURN:
        op_unit_m(th->result.values[0]);
        pc += 1;
        op_rot_m(th, th, sub->params[0].xyz);
        op_mul_m(sub->data.localMatrix, sub->data.localMatrix, th);
        break;
    case MATRIX_ETC_CHARA_TIMES:
        opus_chara_root_m_get(th, chr);
        pc += 1;
        op_mul_m(sub->data.localMatrix, th, sub->data.localMatrix);
        break;
    }
    return pc;
}

/* Matrix that the drawing commands of a unit start from, chosen by its control.local.id. 0: that of the thread. Above 0: that of
 * the unit with this serial, or of slot 0 if there is none. -0x100: its own. -1, -2 and so on: that of its parent, of the parent
 * of that one. 0xFE00 + n: that of the unit with number n in the group of 16 serials that the unit of the effect belongs to. */
void *opus_local_get(ScriptThread *th, ScriptSub *sub)
{
    s16 id = sub->control.local.id;
    IdList *slots = &th->pool.slots;
    s16 *list;
    int slot;

    if (id == 0) {
        return th->localMatrix;
    }
    if (id >= 0) {
search:
        list = EE_GET(s16 *, slots->lists[1]);
        for (slot = *list; slot >= 0; slot = *++list) {
            sub = &EE_GET(ScriptSub *, slots->subs)[slot];
            if (sub->serial == id) {
                return sub->data.localMatrix;
            }
        }
        list = EE_GET(s16 *, slots->lists[0]);
        for (slot = *list; slot >= 0; slot = *++list) {
            sub = &EE_GET(ScriptSub *, slots->subs)[slot];
            if (sub->serial == id) {
                return sub->data.localMatrix;
            }
        }
        list = EE_GET(s16 *, slots->lists[2]);
        for (slot = *list; slot >= 0; slot = *++list) {
            sub = &EE_GET(ScriptSub *, slots->subs)[slot];
            if (sub->serial == id) {
                return sub->data.localMatrix;
            }
        }
        return EE_GET(ScriptSub *, slots->subs)[0].data.localMatrix;
    }
    if (id == -0x100) {
        return sub->data.localMatrix;
    }
    if (id == -1) {
        sub = &EE_GET(ScriptSub *, slots->subs)[sub->parentIndex];
        return sub->data.localMatrix;
    }
    if ((id & 0xFF00) == 0xFE00) {
        OpEffectStatus *effect = &owu_eff_status[sub->effectIndex];
        sub = EE_GET(ScriptSub *, effect->sub);
        id = (sub->serial & 0x7FF0) | (id & 0xF);
        goto search; /* goto: back behind the sign test; a for (;;) with continue tests the sign again */
    }
    for (; id < 0; id++) {
        sub = &EE_GET(ScriptSub *, slots->subs)[sub->parentIndex];
    }
    return sub->data.localMatrix;
}

/* Projection to the screen: distance of the screen 512, scale of x and y, centre at 2048, 2048. The depth falls from 2^24 - 1 at
 * distance 1 to 1 at distance 65536. */
void opus_view_screen_matrix(void *matrix)
{
    sceVu0ViewScreenMatrix(matrix, 512.0f, 0.8f * ffxWide, 0.87285f, 2048.0f, 2048.0f, 1.0f, 16777215.0f, 1.0f, 65536.0f);
}

/* Draws the unit as a model of its effect file */
u16 *ope_md(ScriptThread *th, u16 *pc)
{
    int *model;
    ScriptSub *sub;

    sub = EE_GET(ScriptSub *, th->sub);
    model = op_oef2_a_get(EE_GET(struct Oef2Hdr *, th->pool.resources[sub->resourceIndex].effect), OEF2_TABLE_MODELS, pc[1]);
    sub->drawSelector = OPUS_MODEL_DRAW;
    sub->data.draw.playback.resource = EE_PUT(model);
    sub->data.draw.flags = MODEL_REQ_ORDERED;
    sub->data.draw.mode.alphaBlend = OPU_ALPHA_ADD;

    sub->scratch.ub[0] = ((s16)th->flags & 0xE000) >> 13;
    sub->scratch.ub[1] = ((u32)th->flags & 0xE00) >> 9;

    opus_draw_on(&th->pool.slots, th->slotIndex);
    return pc + 2;
}

void opus_md_tex0_reset_multi(Oef2Hdr *resource, int first, int last, u64 tex0);
extern int g_OpuMdEtcVnIndexDone;
extern float g_OpScreenMatrix[];
extern float g_OpCameraMatrix[];

enum {
    MD_ETC_COPY = 0,
    MD_ETC_FREE = 0x1000,
    MD_ETC_TEX0_FROM_FILE = 0x2000,  /* an entry of the texture table */
    MD_ETC_TEX0_BASES = 0x3000,      /* only the addresses of texture and palette */
    MD_ETC_TEX0 = 0x4000,            /* from the script */
    MD_ETC_DRAW = 0x5000,            /* opu_md_etc_draw */
    MD_ETC_TEX0_RANGE = 0x6000       /* MD_ETC_TEX0 for a range of models */
};

/* Models of the effect file. */
u16 *opu_md_etc(ScriptThread *th, u16 *pc)
{
    ScriptSub *sub = EE_GET(ScriptSub *, th->sub);
    Oef2Hdr *resource = EE_GET(struct Oef2Hdr *, th->pool.resources[sub->resourceIndex].effect);
    OmdH *model = op_oef2_a_get(resource, OEF2_TABLE_MODELS, pc[1]);
    u64 tex0;

    switch ((s16)th->flags & OPUS_OP_VARIANT) {
    case MD_ETC_COPY: {
        void *copy = (void *)op_malloc(EE_GET(void *, th->pool.heap), op_md_size_get(model));
        op_md_copy((u_long128 *)model, copy);
        op_oef2_a_set(resource, OEF2_TABLE_MODELS, (s16)pc[2], copy);
        pc += 3;
        break;
    }
    case MD_ETC_FREE:
        op_free(EE_GET(void *, th->pool.heap), model);
        pc += 2;
        break;
    case MD_ETC_TEX0_FROM_FILE: {
        u64 *newTex0 = (u64 *)op_oef2_a_get(resource, OEF2_TABLE_TEXTURES, (s16)pc[2]);
        pc += 3;
        op_md_tex0_change(model, *newTex0);
        break;
    }
    case MD_ETC_TEX0_BASES:
        op_md_tex0_change_tbp_cbp(model, pc[2], pc[3]);
        pc += 4;
        break;
    case MD_ETC_TEX0: {
        s16 *operand = (s16 *)((u8 *)pc + (s16)pc[2]);

        OPU_LOAD_TEX0(tex0, operand);
        op_md_tex0_reset(model, tex0);
        pc += 3;
        break;
    }
    case MD_ETC_DRAW: {
        void *indexedModel = op_oef2_a_get(resource, OEF2_TABLE_MODELS, (s16)pc[1]);
        void *viewScreen, *modelScreen, *local;
        if (g_OpuMdEtcVnIndexDone == 0) {
            op_md_vn_index(indexedModel, (MdcNormalIndex *)ETC_NORMAL_INDEX, ETC_NORMAL_WORK);
            g_OpuMdEtcVnIndexDone++;
        }
        viewScreen = th->workMatrix.values[0];
        modelScreen = th->drawMatrix[0];
        pc += 2;
        op_unit_m_scale(th, sub->params[0].w * (1.0f / 2097152.0f));
        local = opus_local_get(th, sub);
        op_mul_m(viewScreen, g_OpScreenMatrix, g_OpCameraMatrix);
        op_mul_m(modelScreen, local, th);
        op_mul_m(modelScreen, g_OpScreenMatrix, modelScreen);
        opu_md_etc_draw(indexedModel, modelScreen, th, viewScreen, EE_GET(void *, th->pool.slots.workBuffer));
        break;
    }
    case MD_ETC_TEX0_RANGE: {
        s16 *operand = (s16 *)((u8 *)pc + (s16)pc[3]);

        OPU_LOAD_TEX0(tex0, operand);
        opus_md_tex0_reset_multi(resource, (s16)pc[1], (s16)pc[2], tex0);
        pc += 4;
        break;
    }
    }
    return pc;
}

/* The same TEX0 for a range of models of the file */
void opus_md_tex0_reset_multi(Oef2Hdr *resource, int first, int last, u64 tex0)
{
    int i;
    int *model;

    for (i = first; i <= last; i++) {
        model = op_oef2_a_get(resource, OEF2_TABLE_MODELS, i);
        if (model != 0) {
            op_md_tex0_reset(model, tex0);
        }
    }
}

enum {
    DRAW_SELECT = 0,            /* draw function and two operands for it */
    DRAW_SET_FLAGS = 0x1000,
    DRAW_SELECT_LIST = 0x2000,  /* draw function, its operands are a list behind the command */
    DRAW_CLEAR_FLAGS = 0x3000,
    DRAW_OFF = 0x4000
};

/* How the unit is drawn. */
u16 *ope_draw(ScriptThread *th, u16 *pc)
{
    ScriptSub *sub = EE_GET(ScriptSub *, th->sub);
    u8 selector;

    switch ((s16)th->flags & OPUS_OP_VARIANT) {
    case DRAW_SELECT:
        selector = pc[1];
        sub->drawSelector = selector;
        sub->scratch.operands[0] = pc[2];
        sub->scratch.operands[1] = pc[3];
        pc += 4;
        opus_draw_on(&th->pool.slots, th->slotIndex);
        break;
    case DRAW_SET_FLAGS:
        sub->data.draw.flags = pc[1] | sub->data.draw.flags;
        pc += 2;
        break;
    case DRAW_SELECT_LIST:
        selector = pc[1];
        sub->drawSelector = selector;
        sub->scratch.p = EE_PUT(pc + 3);
        opus_draw_on(&th->pool.slots, th->slotIndex);
        pc = (u16 *)((u8 *)pc + (u16)((s16)pc[2] * 2) + 6);
        break;
    case DRAW_CLEAR_FLAGS:
        sub->data.draw.flags &= ~pc[1];
        pc += 2;
        break;
    case DRAW_OFF:
        sub->drawSelector = 0;
        opus_draw_off(&th->pool.slots, th->slotIndex);
        pc += 1;
        break;
    }
    return pc;
}

enum {
    PART_START = 0,              /* a particle effect of the effect file */
    PART_FIT_CHARA = 0x1000,     /* scale it by the larger of height and width of the character / 18 */
    PART_USE_AS_MODEL = 0x2000   /* an entry of a particle file becomes a model of the effect file */
};

u16 *opu_part_init(ScriptThread *th, u16 *pc)
{
    ScriptSub *sub = EE_GET(ScriptSub *, th->sub);
    Oef2Hdr *resource = EE_GET(struct Oef2Hdr *, th->pool.resources[sub->resourceIndex].effect);
    OpusPoolCallbacks *callbacks;
    float size, width;
    int partIndex;

    switch ((s16)th->flags & OPUS_OP_VARIANT) {
    case PART_START:
        partIndex = (s16)pc[2];
        sub->data.particle.config = EE_PUT(op_oef2_a_get(resource, OEF2_TABLE_PARTICLES, (s16)pc[1]));
        sub->data.particle.partIndex = partIndex;
        sub->data.particle.scale = (s16)pc[3] * (1.0f / OPU_FACTOR_ONE);
        pc += 4;
        callbacks = &EE_GET(OpusCallbacks *, th->pool.callbacks)->pool;
        EE_GET(void (*)(struct ScriptSub *), callbacks->prepareParticle)(sub);
        EE_GET(int (*)(struct ScriptSub *), callbacks->startParticle)(sub);
        sub->drawSelector = OPUS_PARTICLE_DRAW;
        break;
    case PART_FIT_CHARA:
        opu_code_name_print(th, pc);
        size = MsGetChrHeight(sub->characterId);
        width = MsGetChrWidth(sub->characterId);
        if (size < width) {
            size = width;
        }
        size /= 18.0f;
        pc += 1;
        sub->data.particle.scale *= size;
        break;
    case PART_USE_AS_MODEL: {
        void *link = op_oef2_entry_link(op_oef2_a_get(resource, OEF2_TABLE_PARTICLES, (s16)pc[1]), (s16)pc[2]);
        op_oef2_a_set(resource, OEF2_TABLE_MODELS, (s16)pc[3], link);
        pc += 4;
        break;
    }
    }
    return pc;
}

/* One tick of the particle effect at the position of the unit. Jumps when it has ended or if there is none. */
u16 *opu_part_run(ScriptThread *th, u16 *pc)
{
    ScriptSub *sub = EE_GET(ScriptSub *, th->sub);
    Slot80 *particle;
    u8 *configScale;
    float *angles = th->result.values[0];
    s8 finished;
    void *local;
    u8 *base;

    if (sub->drawSelector != OPUS_PARTICLE_DRAW) {
        return opusJumpAt(pc, 1);
    }
    if (th->updatesPaused != 0) {
        g_pppUpdatePaused = -1;
    } else {
        g_pppUpdatePaused = 0;
    }
    g_pppChrScale.x = 1.0f;
    g_pppChrScale.y = 1.0f;
    g_pppChrScale.z = 1.0f;
    g_pppChrScale.w = 1.0f;
    particle = EE_GET(struct PppMngFull *, sub->work.particle);
    if (owu_chr_drawoff_back[sub->characterId] & sub->flags.drawOffMask) {
        particle->scale[0] = 0;
        particle->scale[1] = 0;
        particle->scale[2] = 0;
        particle->scale[3] = 0;
    } else {
        u8 *color = sub->data.particle.color;
        /* 128 becomes 0x1000 */
        particle->scale[0] = color[0] << 5;
        particle->scale[1] = color[1] << 5;
        particle->scale[2] = color[2] << 5;
        particle->scale[3] = color[3] << 5;
    }
    base = (u8 *)EE_GET(HeapCfg *, sub->data.particle.config);
    configScale = base + (sub->data.particle.partIndex * 16 + 0x20);
    particle->pose.position.x = sub->pos[0];
    particle->pose.position.y = sub->pos[1];
    particle->pose.position.z = sub->pos[2];
    particle->pose.position.w = 1.0f;
    /* the particles have 0x10000 steps for one turn, the scripts 0x1000 */
    angles[0] = sub->params[0].xyz[0] * 16.0f;
    angles[1] = sub->params[0].xyz[1] * 16.0f;
    angles[2] = sub->params[0].xyz[2] * 16.0f;
    angles[3] = 1.0f;
    {
        base = (u8 *)particle->pose.angles;
        if (sub->data.particle.flags & 1) {
            angles[1] = -angles[1];
        }
        vu0_ftoi0_vf31(base, th);
    }
    sceVu0ScaleVector(particle->pose.scale, configScale, sub->data.particle.scale * sub->params[0].w * (1.0f / OPU_FACTOR_ONE));
    pppSetMatrix(particle);
    local = opus_local_get(th, sub);
    op_m_copy(g_pppCameraMatrix, local);
    if (sub->matrixFlags & OPUS_ALT_MATRIX) {
        OPP_COPY_MATRIX(g_pppScreenMatrix, g_OpViewScreenMatrix);
    } else {
        OPP_COPY_MATRIX(g_pppScreenMatrix, th->screenMatrix);
    }
    sceVu0MulMatrix(g_pppWorldViewMatrix, g_pppCameraMatrix, g_pppWorldMatrix);
    sceVu0MulMatrix(g_pppWorldScreenMatrix, g_pppScreenMatrix, g_pppWorldViewMatrix);
    if (sub->flags.mode & OPUS_GLOBAL_PACKET) {
        g_pppPacketPtr = EE_PUT(g_OpGlobalPacketCursor);
    } else {
        g_pppPacketPtr = th->pool.packetCursor;
    }
    finished = EE_GET(int (*)(struct ScriptSub *), EE_GET(OpusCallbacks *, th->pool.callbacks)->pool.runParticle)(EE_GET(ScriptSub *, th->sub));
    if (sub->flags.mode & OPUS_GLOBAL_PACKET) {
        g_OpGlobalPacketCursor = (sptr)EE_GET(u8 *, g_pppPacketPtr);
    } else {
        th->pool.packetCursor = g_pppPacketPtr;
    }
    if (finished != 0) {
        return opusJumpAt(pc, 1);
    }
    return pc + 2;
}

/* Ends the particle effect of the unit */
u16 *opu_part_kill(ScriptThread *th, u16 *pc)
{
    EE_GET(void (*)(struct ScriptSub *), EE_GET(OpusCallbacks *, th->pool.callbacks)->pool.releaseSub)(EE_GET(ScriptSub *, th->sub));
    return pc + 1;
}

/* True if the offsets of a particle file are addresses already: they are at least 1 MB then */
u32 op_part_init_check(const HeapCfg *config) {
    return DISC_ADDR(config->res) > 0xFFFFF;
}

int opus_motion_set(int id, int seq, int flag);
int MsEffectCheckMotion2(int chrid);
void Ch_MotionSetNextHokan(Chr *chr, int v);
void Ch_ClothReset2(Chr *chr);

enum {
    MOTION_PLAY_SKIP = 0,         /* battle motion; nothing reads the operand in front of it */
    MOTION_PLAY = 0x1000,         /* battle motion */
    MOTION_WAIT = 0x2000,         /* until no motion runs */
    MOTION_PLAY_LENGTH = 0x3000,  /* battle motion, its length goes to a float slot */
    MOTION_PLAY_EVENT = 0x4000,   /* event sequence */
    MOTION_NO_BLEND = 0x5000      /* no blending into the next motion, cloth reset */
};

HOST_ONLY(s8 ffxEffectWaitMotion(Chr *chr);) /* Ch_GetWaitMotion, except in the test of the effects */

/* Motions of the character of the unit. */
u16 *opu_motion(ScriptThread *th, u16 *pc)
{
    ScriptSub *sub = EE_GET(ScriptSub *, th->sub);

    switch ((s16)th->flags & OPUS_OP_VARIANT) {
    case MOTION_PLAY_SKIP:
        opus_motion_set(sub->characterId, pc[2], 0);
        pc += 3;
        break;
    case MOTION_PLAY:
        opus_motion_set(sub->characterId, pc[1], 0);
        pc += 2;
        break;
    case MOTION_WAIT: {
        int wait;
        if (th->inBattle != 0 && sub->characterId < OP_BATTLE_HANDLES) {
            wait = MsEffectCheckMotion2(sub->characterId);
            if (wait) {
                wait = 0;
            } else {
                wait = 1;
            }
        } else {
            wait = EE_ONLY(Ch_GetWaitMotion) HOST_ONLY(ffxEffectWaitMotion)((Chr *)owu_chr_hd[sub->characterId]);
        }
        if (wait == 0) {
            pc += 1;
        } else {
            th->yieldTicks = 1;
        }
        break;
    }
    case MOTION_PLAY_LENGTH:
        *OPUS_FLOAT_AT(sub, (s16)pc[2]) = (float)opus_motion_set(sub->characterId, pc[1], 0);
        pc += 3;
        break;
    case MOTION_PLAY_EVENT:
        opus_motion_set(sub->characterId, (pc[2] << 16) | pc[1], 1);
        pc += 3;
        break;
    case MOTION_NO_BLEND: {
        Chr *chr = (Chr *)owu_chr_hd[sub->characterId];
        pc += 1;
        Ch_MotionSetNextHokan(chr, 0);
        Ch_ClothReset2(chr);
        break;
    }
    }
    return pc;
}

extern int g_OpuMotionIdTable[];

enum {
    MOTION_SET_SPEED = 0,
    MOTION_END = 0x1000,
    MOTION_END_BY_TABLE = 0x2000   /* with an entry of g_OpuMotionIdTable */
};

/* Speed and end of the motion of the unit's character. */
u16 *opu_motion_etc(ScriptThread *th, u16 *pc)
{
    ScriptSub *sub = EE_GET(ScriptSub *, th->sub);
    Chr *chr = (Chr *)owu_chr_hd[sub->characterId];

    switch ((s16)th->flags & OPUS_OP_VARIANT) {
    case MOTION_SET_SPEED:
        Ch_SetMotionSpeed(chr, pc[1]);
        pc += 2;
        break;
    case MOTION_END:
        opu_code_name_print(th, pc);
        pc += 1;
        MsEffectEndMotion(sub->characterId, 0);
        break;
    case MOTION_END_BY_TABLE:
        opu_code_name_print(th, pc);
        MsEffectEndMotion(sub->characterId, g_OpuMotionIdTable[pc[1]]);
        pc += 2;
        break;
    }
    return pc;
}

void op_rot_m(void *dst, void *matrix, void *angles);
void op_rt_m(void *dst, void *matrix, void *angles, void *position);
void opus_chara_matrix_jack_free(Chr *chr);
void opus_get_bone_matrix(void *dst, Chr *chr, int bone);
void opus_chara_matrix_jack(Chr *chr, float *matrix);
void opus_rt_m_chara(void *dst, int id, float scale, void *angles, void *position, int inBattle);

enum {
    CHARA_MATRIX_TIMES_LOCAL = 0x800,         /* bit: multiplied by the matrix of opus_local_get */
    CHARA_MATRIX_SET = 0,
    CHARA_MATRIX_RELEASE = 0x1000,            /* its own matrix again */
    CHARA_MATRIX_SET_LOCAL = 0x2000,          /* CHARA_MATRIX_SET, always multiplied */
    CHARA_MATRIX_NO_POSITION = 0x4000,        /* CHARA_MATRIX_SET without the position */
    CHARA_MATRIX_NO_POSITION_LOCAL = 0x5000,  /* the same, always multiplied */
    CHARA_MATRIX_CENTER = 0x6000,             /* moved by half the offset of bone point 1, unless opus_chara_center_check */
    CHARA_MATRIX_TWO_SIZES = 0x7000           /* width from params[0].w, height from params[1].w */
};

/* Gives the character a matrix from its size, params[0] and the position of the unit. */
u16 *opu_matrix_chara(ScriptThread *th, u16 *pc)
{
    ScriptSub *sub = EE_GET(ScriptSub *, th->sub);
    Chr *chr = (Chr *)owu_chr_hd[sub->characterId];
    void *local;

    Ch_GetDataScale(chr);
    if (th->flags & CHARA_MATRIX_TIMES_LOCAL) {
        local = opus_local_get(th, sub);
    }
    switch (th->flags & OPUS_OP_VARIANT) {
    case CHARA_MATRIX_SET:
    case CHARA_MATRIX_NO_POSITION:
do_chara:
        opus_rt_m_chara(th, sub->characterId, sub->params[0].w, 0, 0, th->inBattle);
        if (th->flags & CHARA_MATRIX_NO_POSITION) {
            op_rot_m(th, th, sub->params[0].xyz);
        } else {
            op_rt_m(th, th, sub->params[0].xyz, sub->pos);
        }
        if (th->flags & CHARA_MATRIX_TIMES_LOCAL) {
            op_mul_m(sub->data.localMatrix, local, th);
        } else {
            op_m_copy(sub->data.localMatrix, th);
        }
        opus_chara_matrix_jack(chr, sub->data.localMatrix[0]);
        pc += 1;
        break;
    case CHARA_MATRIX_RELEASE:
        opus_chara_matrix_jack_free(chr);
        pc += 1;
        break;
    case CHARA_MATRIX_SET_LOCAL:
    case CHARA_MATRIX_NO_POSITION_LOCAL:
        local = opus_local_get(th, sub);
        if (((s16)th->flags & OPUS_OP_VARIANT) == CHARA_MATRIX_SET_LOCAL) {
            th->flags = CHARA_MATRIX_TIMES_LOCAL;
        } else {
            th->flags = CHARA_MATRIX_NO_POSITION | CHARA_MATRIX_TIMES_LOCAL;
        }
        goto do_chara; /* goto: the end of CHARA_MATRIX_SET with other flags; written twice 24 instructions off */
    case CHARA_MATRIX_CENTER: {
        void *sizeMatrix = th->scratch.matrix;
        opus_rt_m_chara(sizeMatrix, sub->characterId, sub->params[0].w, 0, 0, th->inBattle);
        op_rt_m(th, sizeMatrix, sub->params[0].xyz, sub->pos);
        if (th->flags & CHARA_MATRIX_TIMES_LOCAL) {
            op_mul_m(th, local, th);
        }
        opus_get_bone_matrix(th->modelMatrix[0], chr, OPU_BONE_POINT | 1);
        if (EE_PROTO(int (*)(int), opus_chara_center_check)(sub->characterId HOST_ONLY(, 1) /* $a1 holds a pointer */) == 0) {
            op_apply_m_w1(th->workMatrix.values[1], sizeMatrix, th->modelMatrix[3]);
            op_apply_m_w1(th->workMatrix.values[0], th, th->modelMatrix[3]);
            th->translation[1] -= (th->workMatrix.values[0][1] - th->translation[1]) * 0.5f;
            th->translation[0] -= (th->workMatrix.values[0][0] - th->translation[0]) * 0.5f;
            th->translation[2] -= (th->workMatrix.values[0][2] - th->translation[2]) * 0.5f;
            th->translation[1] += th->workMatrix.values[1][1] * 0.5f;
        }
        op_m_copy(sub->data.localMatrix, th);
        pc += 1;
        opus_chara_matrix_jack(chr, sub->data.localMatrix[0]);
        break;
    }
    case CHARA_MATRIX_TWO_SIZES: {
        float xz = sub->params[0].w * (1.0f / OPU_FACTOR_ONE) * CHARA_SCALE;
        th->workMatrix.values[0][2] = xz;
        th->workMatrix.values[0][0] = xz;
        th->workMatrix.values[0][1] = sub->params[1].w * (1.0f / OPU_FACTOR_ONE) * CHARA_SCALE;
        op_unit_m_scale2(th, th->workMatrix.values[0]);
        op_rt_m(th, th, sub->params[0].xyz, sub->pos);
        if (th->flags & CHARA_MATRIX_TIMES_LOCAL) {
            op_mul_m(sub->data.localMatrix, local, th);
        } else {
            op_m_copy(sub->data.localMatrix, th);
        }
        opus_chara_matrix_jack(chr, sub->data.localMatrix[0]);
        pc += 1;
        break;
    }
    }
    return pc;
}

float Ch_GetDataScale(Chr *chr);
int op_irandom_p(int n);
extern float eff_sin_t[];
extern u8 g_OpuVEnBoneAxisOrderTable[];

enum { /* the upper four bits of the opcode */
    BONE_POSITION = 0,
    BONE_PLUS_PARAM = 1,       /* plus params[0] */
    BONE_NAMED_POINT = 2,
    BONE_RANDOM = 3,           /* any bone from 4 on */
    BONE_BY_PARAM = 4,         /* BONE_PLUS_PARAM, the operand is the component of params[0] with the number of the bone */
    BONE_PLUS_OPERANDS = 5,    /* plus three operands */
    BONE_RANDOM_IN_RANGE = 6,
    BONE_RANDOM_IN_LIST = 7,
    BONE_POLAR = 8,            /* around the bone, in polar coordinates of params[1] */
    BONE_WEAPON = 9,           /* between two bones of the weapon */
    BONE_BY_SLOT = 10          /* number of the bone from a float slot */
};

/* Position of the unit from a bone, in the world or (even opcode) in the space of the character. */
u16 *opu_v_en_bone(ScriptThread *th, u16 *pc)
{
    ScriptSub *sub = EE_GET(ScriptSub *, th->sub);
    int lastBone;
    int inWorld = th->flags & 1;
    u16 bone = pc[1];
    Chr *chr = (Chr *)owu_chr_hd[sub->characterId];
    float scale = Ch_GetDataScale(chr);
    float value;
    float *localPosition;
    int bound;
    int n;

    switch (((s16)th->flags & OPUS_OP_VARIANT) >> 12) {
    case BONE_POSITION:
        if (inWorld) {
            opus_get_bone_vertex(&th->result.vectors[0], chr, bone);
            op_xyz_scale(sub->params[1].xyz, th->result.values[0], OPU_POS_UNITS);
        } else {
            Ch_ElemGetBaseMatrix(chr, bone, th);
            op_xyz_scale(sub->params[1].xyz, th->translation, OPU_POS_UNITS * CHARA_SCALE);
        }
        pc += 2;
        break;
    case BONE_PLUS_PARAM:
        localPosition = sub->params[0].xyz;
    case1_body:
        if (inWorld) {
            void *boneMatrix = th->workMatrix.values[0];
            void *point = th->modelMatrix[0];
            opus_chara_root_m_get(th, chr);
            opus_get_bone_matrix(boneMatrix, chr, bone);
            op_mul_m(th, th, boneMatrix);
            op_xyz_scale(point, localPosition, 10.0f / scale);
            op_apply_m_w1(boneMatrix, th, point);
            op_xyz_scale(sub->params[1].xyz, boneMatrix, OPU_POS_UNITS);
        } else {
            void *boneMatrix = th->workMatrix.values[0];
            void *point = th->modelMatrix[0];
            opus_get_bone_matrix(boneMatrix, chr, bone);
            op_xyz_scale(point, localPosition, 10.0f / scale);
            op_apply_m_w1(boneMatrix, th, point);
            op_xyz_scale(sub->params[1].xyz, boneMatrix, OPU_POS_UNITS * CHARA_SCALE);
        }
        pc += 2;
        break;
    case BONE_NAMED_POINT:
        if (inWorld) {
            Ch_OptposGet(chr, bone, th);
            op_xyz_scale(sub->params[1].xyz, th->result.values[0], OPU_POS_UNITS);
        }
        pc += 2;
        break;
    case BONE_RANDOM: {
        int count = Ch_GetNbElem(chr);
        lastBone = count - 1;
        if (lastBone >= 4) {
            bone = op_irandom_p(count - 5) + 4;
        } else {
            bone = lastBone;
        }
        if ((int)bone > lastBone) {
            bone = lastBone;
        }
        if (inWorld) {
            opus_chara_root_m_get(th, chr);
            opus_get_bone_matrix(th->workMatrix.values[0], chr, bone);
            op_apply_m_w1(th, th, th->workMatrix.values[3]);
            op_xyz_scale(sub->params[1].xyz, th->result.values[0], OPU_POS_UNITS);
        }
        pc += 1;
        break;
    }
    case BONE_BY_PARAM: {
        float *operands = sub->params[0].xyz;

        localPosition = operands;
        value = operands[bone];
        bone = (u16)(int)value;
        goto case1_body; /* goto: as BONE_PLUS_PARAM from here on; as one case with a test 21 instructions off */
    }
    case BONE_PLUS_OPERANDS:
        value = (s16)pc[2];
        th->drawMatrix[0][0] = value;
        value = (s16)pc[3];
        th->drawMatrix[0][1] = value;
        value = (s16)pc[4];
        th->drawMatrix[0][2] = value;
        op_xyz_scale(th->drawMatrix[0], th->drawMatrix[0], 10.0f / scale);
        if (inWorld) {
            opus_chara_root_m_get(th, chr);
            opus_get_bone_matrix(th->workMatrix.values[0], chr, bone);
            op_mul_m(th, th, th->workMatrix.values[0]);
            op_apply_m_w1(th->workMatrix.values[0], th, th->drawMatrix[0]);
            op_xyz_scale(sub->params[1].xyz, th->workMatrix.values[0], OPU_POS_UNITS);
        } else {
            opus_get_bone_matrix(th->workMatrix.values[0], chr, bone);
            op_apply_m_w1(th->workMatrix.values[0], th, th->drawMatrix[0]);
            op_xyz_scale(sub->params[1].xyz, th->workMatrix.values[0], OPU_POS_UNITS * CHARA_SCALE);
        }
        pc += 5;
        break;
    case BONE_RANDOM_IN_RANGE:
        n = Ch_GetNbElem(chr) - 1;
        lastBone = n;
        bound = (s16)pc[2];
        if (bound < n) {
            n = bound;
        }
        bound = (s16)pc[1];
        bone = op_irandom_p(n - bound) + bound;
        if (bone > lastBone) {
            bone = lastBone;
        }
        if (inWorld) {
            Ch_ElemGetPos(chr, bone, 0, &th->result.vectors[0]);
            op_xyz_scale(sub->params[1].xyz, th->result.values[0], OPU_POS_UNITS);
        }
        pc += 3;
        break;
    case BONE_RANDOM_IN_LIST: {
        s16 *boneTable = (s16 *)((u8 *)pc + (s16)pc[1]);
        s16 choice;
        bound = boneTable[0];
        choice = op_irandom_p(bound);
        if (choice >= bound) {
            choice = bound - 1;
        }
        bone = (u16)boneTable[choice + 1];
        if (inWorld) {
            Ch_ElemGetPos(chr, bone, 0, &th->result.vectors[0]);
            op_xyz_scale(sub->params[1].xyz, th->result.values[0], OPU_POS_UNITS);
        }
        pc += 2;
        break;
    }
    case BONE_POLAR: {
        float *offset;
        int axis;
        u8 mode = sub->flags.mode;

        n = *(u32 *)&sub->params[1].xyz[2];
        VU0_FTOI0_INPLACE(n);
        n &= OPU_ANGLE_MASK;
        {
            float *sinTable;
            MIPS_HI_V(sinTable, eff_sin_t); /* DEBT(FAKE): the flag is set between the halves of this address; plain C is 16 instructions off */
            mode |= OPUS_SKIP_POSITION_UPDATE;
            MIPS_LO_V(sinTable, eff_sin_t); /* DEBT(FAKE): the second half */
            sub->flags.mode = mode;
            value = sinTable[n];
            th->result.vectors[0].x = (value * sub->params[1].xyz[0] * (1.0f / OPU_POS_UNITS)) / CHARA_SCALE;
            n = (n + OPU_QUARTER_TURN) & OPU_ANGLE_MASK;
            value = sinTable[n];
        }
        th->result.vectors[0].z = (value * sub->params[1].xyz[0] * (1.0f / OPU_POS_UNITS)) / CHARA_SCALE;
        th->result.vectors[0].y = (sub->params[1].xyz[1] * (1.0f / OPU_POS_UNITS)) / CHARA_SCALE;
        offset = th->drawMatrix[0];
        axis = (s16)((s16)pc[2] * 4);
        /* n: byte offset of the component that takes x, y and z */
        n = g_OpuVEnBoneAxisOrderTable[axis] * sizeof(float);
        *(float *)((u8 *)offset + n) = th->result.vectors[0].x;
        n = g_OpuVEnBoneAxisOrderTable[axis + 1] * sizeof(float);
        *(float *)((u8 *)offset + n) = th->result.vectors[0].y;
        n = g_OpuVEnBoneAxisOrderTable[axis + 2] * sizeof(float);
        *(float *)((u8 *)offset + n) = th->result.vectors[0].z;
        opus_chara_root_m_get(th, chr);
        opus_get_bone_matrix(th->workMatrix.values[0], chr, (s16)pc[1]);
        op_mul_m(th, th, th->workMatrix.values[0]);
        op_xyz_scale(offset, offset, 10.0f / scale);
        op_apply_m_w1(sub->pos, th, offset);
        return pc + 3;
    }
    case BONE_WEAPON:
        opu_code_name_print(th, pc);
        chr = MsGetWeaponHandle(sub->characterId, 0);
        if (chr != 0) {
            value = *OPUS_FLOAT_AT(sub, (s16)pc[1]);
            value *= 1.0f / OPU_FACTOR_ONE;
            opus_chara_root_m_get(th, chr);
            opus_get_bone_matrix(th->workMatrix.values[0], chr, (s16)pc[2]);
            opus_get_bone_matrix(th->modelMatrix[0], chr, (s16)pc[3]);
            op_mul_m(th->drawMatrix[0], th, th->workMatrix.values[3]);
            op_mul_m(th->drawMatrix[1], th, th->modelMatrix[3]);
            {
                u32 fraction;
                OPU_LERP_BONES(sub, th, value, fraction);
            }
        }
        pc += 4;
        break;
    case BONE_BY_SLOT:
        value = *OPUS_FLOAT_AT(sub, (s16)pc[1]);
        opus_get_bone_vertex(&th->result.vectors[0], chr, (u16)(int)value);
        pc += 2;
        op_xyz_scale(sub->params[1].xyz, th->result.values[0], OPU_POS_UNITS);
        break;
    default:
        opu_code_name_print(th, pc);
        MsGetChrPos(sub->characterId, th->result.values[0]);
        op_xyz_scale(sub->params[1].xyz, th->result.values[0], OPU_POS_UNITS);
        sub->params[1].xyz[1] -= 256.0f;
        break;
    }
    op_xyz_scale(sub->pos, sub->params[1].xyz, 1.0f / OPU_POS_UNITS);
    return pc;
}

int op_mdc_size_get(Chr *chr, int mode, int skipHidden);
void *op_malloc(void *, int);
int opus_get_chr_status_index(Chr *, int, int);

enum {
    MDC_COPY_MAKE = 0,
    MDC_COPY_FREE = 0x1000,
    MDC_COPY_DRAW = 0x2000,
    MDC_COPY_NOTHING = 0x3000,
    MDC_COPY_TEXTURES_BACK = 0x4000,  /* to their own place */
    MDC_COPY_TEXTURES_LOAD = 0x5000,
    MDC_COPY_DRAW_ONE = 0x6000        /* only one of the models, its number is in a float slot */
};

/* Copy of the models of the character. */
u16 *opu_mdc(ScriptThread *th, u16 *pc)
{
    OpusPool *pool = &th->pool;
    ScriptSub *sub = EE_GET(ScriptSub *, th->sub);
    Oef2Hdr *resource = EE_GET(struct Oef2Hdr *, pool->resources[sub->resourceIndex].effect);
    void *charaMatrix;
    Chr *chr = (Chr *)owu_chr_hd[sub->characterId];
    void *m80;
    void *charaScreen;
    OpMdDrawReq *request;
    void *local;
    MdcHdr *mdc;

    switch ((s16)th->flags & OPUS_OP_VARIANT) {
    case MDC_COPY_MAKE:
        {
            s16 mode;
            int size;
            void *memory;
            s16 id;
            int status;

            opus_mdc_free(resource, chr, EE_GET(void *, th->pool.heap));
            mode = (s16)pc[2];
            Ch_TextureSetImageBase(chr, -1, COPY_IMAGE_BASE);
            Ch_TextureSetClutBase(chr, -1, COPY_CLUT_BASE);
            size = op_mdc_size_get(chr, mode, 1);
            if (size == 0) {
                return pc + 3;
            }
            memory = op_malloc(EE_GET(void *, th->pool.heap), size);
            id = (s16)pc[1];
            op_oef2_a_set(resource, OEF2_TABLE_MODELS, id, memory);
            if (th->flags & 0x800) {
                op_mdc_all_make(memory, chr, mode, EE_GET(void *, pool->slots.workBuffer));
            } else {
                op_mdc_all_make_delhide(memory, chr, mode, EE_GET(void *, pool->slots.workBuffer));
            }
            status = opus_get_chr_status_index(chr, 0, 0);
            {
                OpCharacterStatus *entry = &owu_chr_status[status];
                if ((th->flags & 0x400) == 0) {
                    if ((uptr)sub <= EE_INT(0x1AFFFFF)) {
                        entry->mdcSlot[0] = id;
                    } else {
                        entry->mdcSlot[1] = id;
                    }
                }
            }
            pc += 3;
            break;
        }
    case MDC_COPY_FREE:
        opus_mdc_free(resource, chr, EE_GET(void *, th->pool.heap));
        pc += 2;
        break;
    case MDC_COPY_DRAW:
        charaMatrix = th->modelMatrix[0];
        charaScreen = th->drawMatrix[0];
        request = &th->scratch.draw;
        MMI_COPY_VEC_V0_MEM(th->result.values[0], &sub->params[0]);
        th->result.words[0] = 0;
        opus_rt_m_chara(charaMatrix, sub->characterId, sub->params[0].w, th, sub->pos, th->inBattle);
        op_mul_m(charaScreen, opus_local_get(th, sub), charaMatrix);
        op_mul_m(charaScreen, th->screenMatrix[0], charaScreen);
        mdc = opps_mdc_init(request, th, pool, sub, (s16)pc[1]);
        request->flags |= MODEL_REQ_POINT_LIGHTS;
        opps_mdc_point4_init(request, th, pool, sub, (s16 *)pc + 1);
        pc += 6;
        pool->packetCursor = EE_PUT(op1_mdc_draw(mdc, request, charaMatrix, th->localMatrix[0], th->screenMatrix[0]));
        break;
    case MDC_COPY_NOTHING:
        break;
    case MDC_COPY_TEXTURES_BACK:
        Ch_TextureSetImageBase(chr, -1, OWN_TEXTURE_BASE);
        pc += 1;
        Ch_TextureSetClutBase(chr, -1, OWN_TEXTURE_BASE);
        Ch_ClutDispose(chr);
        break;
    case MDC_COPY_TEXTURES_LOAD:
        Ch_TextureLoadImage(chr, -1);
        pc += 1;
        Ch_TextureLoadClut(chr, -1);
        break;
    case MDC_COPY_DRAW_ONE:
        {
            MdcModelEntry *modelEntry;

            charaMatrix = th->modelMatrix[0];
            charaScreen = th->drawMatrix[0];
            request = &th->scratch.draw;
            MMI_COPY_VEC_V0_MEM(th->result.values[0], &sub->params[0]);
            if ((th->flags & 0x200) == 0) {
                th->result.words[0] = 0;
            } else {
                th->result.vectors[0].x = sub->data.localMatrix[0][3];
            }
            opus_rt_m_chara(charaMatrix, sub->characterId, sub->params[0].w, th, sub->pos, th->inBattle);
            local = opus_local_get(th, sub);
            op_mul_m(charaScreen, local, charaMatrix);
            op_mul_m(charaScreen, th->screenMatrix[0], charaScreen);
            if ((th->flags & 0x200) == 0) {
                mdc = opps_mdc_init(request, th, pool, sub, (s16)pc[1]);
            } else {
                mdc = opps_mdc_init_notc(request, th, pool, sub, (s16)pc[1]);
            }
            request->flags |= MODEL_REQ_POINT_LIGHTS;
            opps_mdc_point4_init(request, th, pool, sub, (s16 *)pc + 1);
            modelEntry = &mdc->entries[(int)*OPUS_FLOAT_AT(sub, (s16)pc[6])];
            request->matrix = EE_PUT(charaScreen);
            request->localMatrix = EE_PUT(charaMatrix);
            pc += 7;
            op_mul_m(charaMatrix, charaMatrix, EE_GET(void *, modelEntry->mat));
            op_mul_m(charaScreen, local, charaMatrix);
            op_mul_m(charaScreen, th->screenMatrix[0], charaScreen);
            op_md_chara_path3(mdcModel(modelEntry), request);
            break;
        }
    }
    return pc;
}

enum {
    SITUATION_SET = 0,            /* Ch_DrawSetSituation of the character */
    SITUATION_DRAW = 0x1000,      /* draw the characters of one situation now */
    SITUATION_CLIP_ON = 0x2000,
    SITUATION_CLIP_OFF = 0x3000
};

u16 *opu_situation(ScriptThread *th, u16 *pc)
{
    u_long128 saved[64];
    ScriptSub *sub = EE_GET(ScriptSub *, th->sub);

    switch ((s16)th->flags & OPUS_OP_VARIANT) {
    case SITUATION_SET:
        Ch_DrawSetSituation((Chr *)owu_chr_hd[sub->characterId], (s16)pc[1]);
        pc += 2;
        break;
    case SITUATION_DRAW:
        opus_copy_1k_save((u_long128 *)th, saved);
        Ch_DrawMainSituation((s16)pc[1]);
        pc += 2;
        opus_copy_1k_restore((u_long128 *)th, saved);
        break;
    case SITUATION_CLIP_ON:
        Ch_EnClip((Chr *)owu_chr_hd[sub->characterId], 1);
        pc += 1;
        break;
    case SITUATION_CLIP_OFF:
        Ch_EnClip((Chr *)owu_chr_hd[sub->characterId], 0);
        pc += 1;
        break;
    }
    return pc;
}

enum {
    MATRIX_BONE_BY_NUMBER = 0,
    MATRIX_BONE_BY_SLOT = 0x1000   /* number of the bone from a float slot */
};

/* Matrix on a bone, turned by params[0] and moved by the position, without the scale. */
u16 *opu_matrix_bone(ScriptThread *th, u16 *pc)
{
    ScriptSub *sub = EE_GET(ScriptSub *, th->sub);
    Chr *chr = (Chr *)owu_chr_hd[sub->characterId];
    int bone;

    switch ((s16)th->flags & OPUS_OP_VARIANT) {
    case MATRIX_BONE_BY_NUMBER:
        opu_code_name_print(th, pc);
        bone = (s16)pc[1];
        break;
    case MATRIX_BONE_BY_SLOT:
        opu_code_name_print(th, pc);
        bone = (int)*OPUS_FLOAT_AT(sub, (u8)pc[1]);
        break;
    default:
        return pc;
    }
    opus_chara_root_m_get(th, chr);
    opus_get_bone_matrix(th->workMatrix.values, chr, bone);
    op_mul_m(th, th, th->workMatrix.values);
    op_unit_m_scale(th->modelMatrix, 1.0f / CHARA_SCALE);
    op_xyz_scale(th->drawMatrix[0], sub->pos, 1.0f / CHARA_SCALE);
    op_rt_m(th->modelMatrix, th->modelMatrix, sub->params[0].xyz, th->drawMatrix);
    op_mul_m(th, th, th->modelMatrix);
    OPU_NORMALIZE_BASIS(th);
    pc += 2;
    op_mul_m(sub->data.localMatrix, th->localMatrix, th);
    return pc;
}

float MsGetChrGround(int id);
enum {
    MDC_BREAK_BASE = 0x1B00000,
    MDC_BREAK_STRIDE = 0x100000,
    MDC_BREAK_SLOTS = 3,
    MDC_BREAK_MODEL = MDC_BREAK_BASE + MDC_BREAK_SLOTS * MDC_BREAK_STRIDE
};
void MsEffectWaitFlag(int a);

enum {
    MDC_BREAK_PREPARE = 0,    /* one of three work areas; waits if all are in use */
    MDC_BREAK_DRAW = 0x1000,  /* move and draw the triangles */
    MDC_BREAK_END = 0x2000    /* give the area back */
};

/* Breaks the models of the character into triangles. */
u16 *opu_mdc_break(ScriptThread *th, u16 *pc)
{
    OpusPool *pool = &th->pool;
    ScriptSub *sub = EE_GET(ScriptSub *, th->sub);
    Chr *chr = (Chr *)owu_chr_hd[sub->characterId];
    MdcBreakWork *work;
    int i;
    s8 bit;

    switch ((s16)th->flags & OPUS_OP_VARIANT) {
    case MDC_BREAK_PREPARE:
        {
            MdcBreakParams *params;
            void *center;

            opu_code_name_print(th, pc);
            bit = 1;
            for (i = 0; i < MDC_BREAK_SLOTS; i++) {
                if ((bit & pool->breakSlots) == 0) {
                    goto found; /* goto: with a break and a test behind the loop 12 instructions off */
                }
                bit <<= 1;
            }
            th->yieldTicks = 1;
            return pc;
        found:
            work = (MdcBreakWork *)EE_ADDR(MDC_BREAK_BASE + i * MDC_BREAK_STRIDE);
            pool->breakSlots |= bit;
            Ch_TextureSetImageBase(chr, -1, COPY_IMAGE_BASE);
            center = th->workMatrix.values;
            Ch_TextureSetClutBase(chr, -1, COPY_CLUT_BASE);
            op_mdc_all_make_delhide((MdcHdr *)EE_ADDR(MDC_BREAK_MODEL), chr, 0, EE_GET(void *, pool->slots.workBuffer));
            op_mdc_mem_transfer_cue_free(chr);
            params = (MdcBreakParams *)((u8 *)pc + (s16)pc[1]);
            sub->scratch.breakWork = EE_PUT(work);
            opus_rt_m_chara(th, sub->characterId, sub->params[0].w, sub->params[0].xyz, sub->pos, th->inBattle);
            pc += 2;
            opus_get_bone_vertex(center, chr, OPU_BONE_POINT | 0x10);
            opus_mdc_break_make_VitaSafe((MdcHdr *)EE_ADDR(MDC_BREAK_MODEL), work, params, th, center, MsGetChrGround(sub->characterId));
        }
        break;
    case MDC_BREAK_DRAW:
        work = EE_GET(struct MdcBreakWork *, sub->scratch.breakWork);
        Ch_TextureLoadImage(chr, -1);
        pc += 1;
        Ch_TextureLoadClut(chr, -1);
        opus_mdc_break_calc_draw(work, sub, th->localMatrix, th->screenMatrix, th->updatesPaused);
        MsEffectWaitFlag(1);
        sub->flags.mode |= OPUS_GLOBAL_PACKET;
        break;
    case MDC_BREAK_END:
        opu_code_name_print(th, pc);
        Ch_TextureSetImageBase(chr, -1, OWN_TEXTURE_BASE);
        Ch_TextureSetClutBase(chr, -1, OWN_TEXTURE_BASE);
        i = ((u8 *)EE_GET(struct MdcBreakWork *, sub->scratch.breakWork) - (u8 *)EE_ADDR(MDC_BREAK_BASE)) / MDC_BREAK_STRIDE;
        bit = 1;
        while (i > 0) {
            bit <<= 1;
            i--;
        }
        bit = ~(u8)bit;
        pool->breakSlots &= bit;
        sub->flags.mode &= ~OPUS_GLOBAL_PACKET;
        if (pool->breakSlots == 0) {
            MsEffectWaitFlag(0);
        }
        pc += 1;
        break;
    }
    return pc;
}

/* Matrix of a bone of the character, or with OPU_BONE_POINT of one of its named points.
 * Bug of the original: for a bone it also clears the 16 bytes behind the matrix. Behind the matrix of a unit stand the tasks of the
 * next unit (MATRIX_ETC_BONE). */
void opus_get_bone_matrix(void *dst, Chr *chr, int bone)
{
    Vec4 offset;
    float (*matrix)[4] = dst;

    if (bone & OPU_BONE_POINT) {
        Ch_ElemGetBaseMatrix(chr, Ch_OptposGetElement(chr, bone & 0xFF, &offset), matrix);
        op_apply_m_w1(matrix[3], matrix, &offset);
    } else {
        Ch_ElemGetBaseMatrix(chr, bone, dst);
        MMI_SQ_ZERO(0x40, matrix);
    }
}

/* The same, only the position */
void opus_get_bone_vertex(Vec4 *out, Chr *chr, int bone)
{
    Vec4 unused; /* DEBT(PADDING): the original frame has 16 more bytes, without them 9 instructions off */

    if (bone & OPU_BONE_POINT) {
        Ch_OptposGet(chr, bone & 0x7FFF, out);
    } else {
        Ch_ElemGetPos(chr, bone, 0, out);
    }
}

/* Matrix of the whole character: the one that a script gave it (opus_chara_matrix_jack), else its own */
void opus_chara_root_m_get(void *dst, Chr *chr)
{
    float *own = Ch_GetOrgMatrix(chr);

    if (own != 0) {
        op_m_copy(dst, own);
    } else {
        Ch_GetRootGlobalMatrix(chr, dst);
    }
}

/* The character uses matrix instead of its own and is not clipped any more, until opus_chara_matrix_jack_free */
void opus_chara_matrix_jack(Chr *chr, float *matrix) {
    if (chr != 0) {
        Ch_SetOrgMatrix(chr, matrix);
        Ch_EnClip(chr, 0);
    }
}

void opus_chara_matrix_jack_free(Chr *chr)
{
    if (chr != 0) {
        Ch_SetOrgMatrix(chr, 0);
        Ch_EnClip(chr, 1);
    }
}

void op_rot_m(void *dst, void *matrix, void *angles);
void op_trans_m(void *dst, void *matrix, void *position);
void op_rt_m(void *dst, void *matrix, void *angles, void *position);

/* Matrix with the size of the character, scale 256 is its own; angles and position may be 0 */
void opus_rt_m_chara(void *dst, int id, float scale, void *angles, void *position, int inBattle)
{
    Vec4 factors;
    Chr *chr = (Chr *)owu_chr_hd[id];

    if (inBattle != 0 && id < OP_BATTLE_HANDLES) {
        MsGetChrScale(id, &factors.x);
    } else {
        factors.x = Ch_GetScaleX(chr);
        factors.y = Ch_GetScaleY(chr);
        factors.z = Ch_GetScaleZ(chr);
    }
    op_xyz_scale((float *)&factors, (float *)&factors, Ch_GetDataScale(chr) * scale * CHARA_SCALE * (1.0f / OPU_FACTOR_ONE));
    op_unit_m_scale2(dst, &factors);
    if (angles != 0) {
        if (position != 0) {
            op_rt_m(dst, dst, angles, position);
            return;
        }
        op_rot_m(dst, dst, angles);
    }
    if (position != 0) {
        op_trans_m(dst, dst, position);
    }
}

#ifndef FFX_PARTIAL_EE
/* The bone command indexes three byte offsets in a four-byte row. */
u8 g_OpuVEnBoneAxisOrderTable[6 * 4] PAL_DATA("op_bone_axes") = {
    0, 1, 2, 0,   1, 0, 2, 0,   1, 2, 0, 0,
    0, 2, 1, 0,   2, 1, 0, 0,   2, 0, 1, 0
};
/* Script operands select the motion passed to MsEffectEndMotion. */
int g_OpuMotionIdTable[6] PAL_DATA("op_motion_ids") = { 1, 2, 0, 5, 4, 3 };
float g_OpuLocalEtcUpVec[4] PAL_DATA("op_camera_up") = { 0, 1, 0, 1 };
#endif
