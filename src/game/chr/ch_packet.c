/* tu_013 0x10ea50-0x110158: low; ~Sg (config/tu_map.tsv) */
/* Builds the VU1 draw packet of one character model. The setters at the top take the options of the next model:
 * culling, texture, shadow, specular light, color and alpha. The packet then gets the matrices, optional shadow and
 * specular data, and for each part of the model its material, texture and vertices, and goes out through the MFIFO.
 * The character renderer in ch_draw.c sets the options and calls the builder once per visible model. */
#include "common.h"
#include "ffx/gs_regs.h"
#include "ffx/ee_regs.h"
#include "ffx/chr_cmd.h"
#include "ffx/atel_chr_cmd.h"
#include "ffx/atel_actor_table.h"
#include "ffx/chr_gs_packet.h"
#include "ffx/globals.h"
#include "chr_packet.h"
#include "draw.h"
#include "ffx/dma_channel.h"
#include "game/main/sg_c.h"

/* DEBT(TYPE): global type guessed from the access width only */
void func_0010EA50(s32 v)
{
    D_0057EB58 = v;
}

void Ch_PacketSetCull(int vArg)
{
    s8 v = vArg;
    g_ChrPacketCull = v;
}

int Ch_PacketSetTexture(int vArg)
{
    s8 v = vArg;
    g_ChrPacketTexture = v;
    NO_RESULT;
}

int Ch_PacketSetShadow(int vArg)
{
    s8 v = vArg;
    g_ChrPacketShadow = v;
    NO_RESULT;
}

void Ch_PacketSetShadowSemi(u8 v)
{
    g_ChrPacketShadowSemi = v;
}

int Ch_PacketSetShadowColor(int a, int b, int c)
{
    g_ChrPacketShadowColorR = a;
    g_ChrPacketShadowColorG = b;
    g_ChrPacketShadowColorB = c;
    NO_RESULT;
}

int Ch_PacketSetShadowTexture(int vArg)
{
    s8 v = vArg;
    g_ChrPacketShadowTexture = v;
    NO_RESULT;
}

int Ch_PacketSetFSpecular(int vArg)
{
    s8 v = vArg;
    g_ChrPacketFSpecular = v;
    NO_RESULT;
}

void Ch_PacketSetSpecular(s8 v)
{
    g_ChrPacketSpecular = v;
}

void Ch_PacketSetSpecSize(float v)
{
    g_ChrPacketSpecSize = v;
}

void Ch_PacketSetSpecCoefficient(float v)
{
    g_ChrPacketSpecCoefficient = v;
}

void Ch_PacketSetSpecColor(int a, int b, int c, int d)
{
    g_ChrPacketSpecColorR = a;
    g_ChrPacketSpecColorG = b;
    g_ChrPacketSpecColorB = c;
    g_ChrPacketSpecColorA = d;
}

s32 Ch_IsShadowDrawDeferred(void)
{
    return (yiGetRenderStatus() >> 14) & 1;
}

void Ch_PacketSetName(u32 v)
{
    g_ChrPacketMaterialTable = v;
}

void Ch_EffectSetAlpha(float v)
{
    g_ChrEffectAlpha = (s32)(v * 128.0f);
}

void Ch_EffectSetColor(float a, float b, float c)
{
    g_ChrEffectColorR = a;
    g_ChrEffectColorG = b;
    g_ChrEffectColorB = c;
}

s32 *Ch_EffectPacketGetBuffer(void)
{
    return &g_ChrEffectPacket;
}

void Ch_EffectToggleTexLinear(void)
{
    g_ChrEffectTexLinear = (g_ChrEffectTexLinear + 1) & 1;
}

static int reloadPalette;
void yiGetFogParam(float *a, float *b, float *c);

static void *Ch_PacketBuildDrawSetup(QwPkt *pkt)
{
    ChrTextureInfo *p;

    pkt->d[1] = 0;
    pkt->d[0] = 0x10000009;
    pkt++;

    pkt->d[0] = 0;
    pkt->w[2] = 0x11000000;
    pkt->w[3] = 0x51000008;
    pkt++;

    pkt->d[0] = 0x1000000000008007ULL;
    pkt->d[1] = 0xE;
    pkt++;

    pkt->d[0] = 0x5000F;
    pkt->d[1] = GS_REG_TEST_1;
    pkt++;

    pkt->d[0] = 0x0000008000000068ULL;
    pkt->d[1] = GS_REG_ALPHA_1;
    pkt++;

    pkt->d[0] = 0;
    pkt->d[1] = GS_REG_PABE;
    pkt++;

    pkt->d[0] = 5;
    pkt->d[1] = GS_REG_TEX1_1;
    pkt++;

    pkt->d[1] = GS_REG_TEXFLUSH;
    pkt++;

    pkt->d[0] = 5;
    pkt->d[1] = GS_REG_CLAMP_1;
    p = Sg_TextureGetSpecular();
    pkt++;

    pkt->d[0] = p->tex0.value;
    pkt->d[1] = GS_REG_TEX0_1;
    reloadPalette = g_ChrPacketTexture != 0;
    return pkt + 1;
}

void *Ch_EffectPacketBuildSetup(QwPkt *pkt)
{
    pkt->q = 0;
    pkt->w[3] = 0x51000007;
    pkt++;
    pkt->d[0] = 0x6000000000008001UL;
    pkt->d[1] = 0x0EEEEEEE;
    pkt++;
    pkt->d[0] = 0x7000F;
    pkt->d[1] = GS_REG_TEST_2;
    pkt++;
    pkt->d[0] = 0x44;
    pkt->d[1] = GS_REG_ALPHA_2;
    pkt++;
    pkt->d[0] = 0;
    pkt->d[1] = GS_REG_PABE;
    pkt++;
    if (g_ChrEffectTexLinear) {
        pkt->d[0] = 0x25;
    } else {
        pkt->d[0] = 0x5;
    }
    pkt->d[1] = 0x15;
    pkt++;
    pkt->d[0] = 0;
    pkt->d[1] = 0x9;
    pkt++;
    pkt->d[0] = 0x1;
    pkt->d[1] = GS_REG_COLCLAMP;
    return pkt + 1;
}

void *Ch_DrawBuildSetupPacket(QwPkt *pkt) {
    Ch_EffectPacketBuildSetup((QwPkt *)&g_ChrEffectPacket);
    return Ch_PacketBuildDrawSetup(pkt);
}

QwPkt *Ch_PacketAppendFlush(QwPkt *pkt)
{
    pkt->d[0] = 0x10000001;
    pkt->w[2] = 0x11000000;
    pkt->w[3] = 0x11000000;
    pkt++;
    pkt->d[1] = 0x11000000;
    pkt->d[0] = 0;
    return pkt + 1;
}

static void materialColour(float *colour, int idx)
{
    u8 *p = DISC_PTR(u8, DISC_PTR(u32, g_ChrPacketMaterialTable)[idx]);

    colour[0] = (float)p[4] * g_ChrEffectColorR * 2.0f;
    colour[1] = (float)p[5] * g_ChrEffectColorG * 2.0f;
    colour[2] = (float)p[6] * g_ChrEffectColorB * 2.0f;
    colour[3] = (float)g_ChrEffectAlpha;
}

void sceVu0OuterProduct(void *a, void *b, void *c);

void Sg_VectorToMatrix(float (*m)[4], float *v, int axes)
{
    float a[4];
    float b[4];
    float c[4];
    float d[4];
    float up[4];
    int r;

    up[2] = 1.0f;
    up[0] = 0.0f;
    up[1] = 0.0f;
    sceVu0Normalize(c, v);
    sceVu0OuterProduct(a, up, c);
    sceVu0Normalize(b, a);
    sceVu0OuterProduct(a, b, c);
    sceVu0Normalize(d, a);
    sceVu0UnitMatrix(m);
    r = (axes >> 8) & 0xF;
    m[r][0] = b[0];
    m[r][1] = b[1];
    m[r][2] = b[2];
    r = (axes >> 4) & 0xF;
    m[r][0] = d[0];
    m[r][1] = d[1];
    m[r][2] = d[2];
    r = axes & 0xF;
    m[r][0] = c[0];
    m[r][1] = c[1];
    m[r][2] = c[2];
}

extern V2Vec4 g_ChrSpecLightMatrix[4];
extern V2Vec4 g_ChrSpecLightCamPos;
extern V2Vec4 g_ChrSpecLightDir;
float *Sg_CameraGetPos(float *out);
void sceVu0TransposeMatrix(void *, void *);

static void specularLight(void)
{
    float mat0[4][4];
    float mat1[4][4];

    sceVu0UnitMatrix(mat1);
    mat1[2][2] = 1000.0f;
    mat1[1][1] = 1000.0f;
    mat1[0][0] = 1000.0f;
    sceVu0MulMatrix(mat0, g_ChrPacketLocalWorldMatrix, mat1);
    Sg_CameraGetPos(g_ChrSpecLightCamPos.f);
    g_ChrSpecLightCamPos.f[0] -= mat0[3][0];
    g_ChrSpecLightCamPos.f[1] -= mat0[3][1];
    g_ChrSpecLightCamPos.f[2] -= mat0[3][2];
    g_ChrSpecLightDir = g_ChrSpecLightCamPos;
    sceVu0TransposeMatrix(mat0, mat0);
    sceVu0ApplyMatrix(g_ChrSpecLightCamPos.f, mat0, g_ChrSpecLightCamPos.f);
    g_ChrSpecLightCamPos.f[0] *= -1000.0f;
    g_ChrSpecLightCamPos.f[1] *= -1000.0f;
    g_ChrSpecLightCamPos.f[2] *= -1000.0f;
    sceVu0ApplyMatrix(g_ChrSpecLightDir.f, mat0, g_ChrSpecLightDir.f);
    sceVu0Normalize(g_ChrSpecLightDir.f, g_ChrSpecLightDir.f);
    Sg_VectorToMatrix((float (*)[4])g_ChrSpecLightMatrix, g_ChrSpecLightDir.f, 0x12);
    sceVu0TransposeMatrix(g_ChrSpecLightMatrix, g_ChrSpecLightMatrix);
    g_ChrSpecLightCamPos.f[3] = g_ChrPacketSpecSize;
    g_ChrSpecLightDir.f[3] = g_ChrPacketSpecCoefficient;
}

/* DEBT(TYPE): global type guessed from the access width only */
void func_0010F9E0(u8 v)
{
    D_0057EB74 = v;
}

static int s_FixAuronPonytailUV;
static int s_FixKimahriHairSpikes;

void Ch_PacketSetAuronPonytailFix(int on)
{
    s_FixAuronPonytailUV = on;
}

void Ch_PacketSetKimahriHairFix(int on)
{
    s_FixKimahriHairSpikes = on;
}

static void drawModelPart(const ChrModelPart *part, DrawMaterial *material, const DrawMatrices *matrices, const DrawLights *lights)
{
    const u8 *data = DISC_PTR(u8, part->data);
    int list = !(part->flags & 1);
    SgExpandedVertex vertices[60];
    u32 block;

    for (block = 0; block < (list ? 1 : part->count); block++) {
        const ChrStripBlock *strips = (const ChrStripBlock *)data;
        const SgPackedVertex *in = (const SgPackedVertex *)(data + (list ? 0 : strips->vertexOffset));
        u32 count = list ? part->count : strips->vertexCount;
        DrawMesh mesh = { vertices, count, list };
        u32 i;

        if (!count || count > 60) {
            BREAK();
        }
        for (i = 0; i < count; i++) {
            sgExpandVertex(vertices + i, in + i);
            if (s_FixAuronPonytailUV && part->texture == 1 &&
                vertices[i].s >= 480 && vertices[i].s <= 780 &&
                vertices[i].t >= 1460 && vertices[i].t <= 1920) {
                s32 su = (s32)vertices[i].s;
                vertices[i].s = (u32)(302 + ((su - 630) * 87) / 145);
            }
        }
        if (!list) {
            u32 at = 0;

            for (i = 0; i < strips->stripCount; i++) {
                if (!strips->lengths[i] || at + strips->lengths[i] > count) {
                    BREAK();
                }
                vertices[at].count = strips->lengths[i];
                at += strips->lengths[i];
            }
            if (at != count) {
                BREAK();
            }
            data += 16 * strips->quadwords;
        }
        if (s_FixKimahriHairSpikes && list && part->texture == 0 && count == 45 &&
            in[15].position == 1390 && in[20].position == 1387 &&
            in[22].position == 1384 && in[26].position == 1381) {
            for (i = 15; i < 27; i++) {
                vertices[i].position = vertices[15].position;
            }
        }
        drawMesh(&mesh, material, matrices, lights);
        material->bind = material->palette = 0;
    }
}

static void drawModel(const ChrSlotData *model)
{
    const ChrModelPart *parts = DISC_PTR(ChrModelPart, model->parts);
    DrawMatrices matrices = {
        g_ChrPacketLocalScreenMatrix, g_ChrPacketLocalClipMatrix, g_ChrPacketShadowScreenMatrix, g_ChrPacketShadowClipMatrix
    };
    DrawLights lights = { .directions = g_ChrPacketLocalLightMatrix, .colours = g_SgLightColorMatrix };
    DrawMaterial material = {
        /* The pass setup decides whether the two contexts exchange palettes. */
        .reloadPalette = reloadPalette,
        .shadowColour = { (u8)g_ChrPacketShadowColorR, (u8)g_ChrPacketShadowColorG, (u8)g_ChrPacketShadowColorB, 255 },
        .shadow = g_ChrPacketShadow, .shadowSemi = (u8)g_ChrPacketShadowSemi,
        .shadowTexture = g_ChrPacketShadowTexture && !g_ChrPacketShadowColorR && !g_ChrPacketShadowColorG && !g_ChrPacketShadowColorB,
        .fog = !(yiGetRenderStatus() & 8)
    };
    float start, end, amount;
    int texture = -1;
    int i;

    yiGetFogParam(&start, &end, &amount);
    lights.fogScale = -(255.0f / (end - start));
    lights.fogMin = 255.0f - amount;
    if (g_ChrPacketSpecular) {
        specularLight();
        material.highlight = Sg_TextureGetSpecular();
        lights.eye = g_ChrSpecLightCamPos;
        lights.light = g_ChrSpecLightDir;
        lights.basis = g_ChrSpecLightMatrix;
        lights.specularColour[0] = (u8)g_ChrPacketSpecColorR;
        lights.specularColour[1] = (u8)g_ChrPacketSpecColorG;
        lights.specularColour[2] = (u8)g_ChrPacketSpecColorB;
        lights.specularColour[3] = (u8)g_ChrPacketSpecColorA;
    }
    for (i = 0; i < model->partCount; i++) {
        const ChrModelPart *part = parts + i;

        materialColour(material.colour, part->material);
        if (g_ChrPacketTexture && texture != part->texture) {
            texture = part->texture;
            material.texture = &g_ChrCurTextureLinks[texture];
            material.bind = 1;
        }
        material.textured = (part->flags & 2) && g_ChrPacketTexture;
        int cull = !(part->flags & 4) && g_ChrPacketCull;
        int specular = (part->flags & 8) && g_ChrPacketSpecular;

        material.palette = !i || material.bind || part->material != parts[i - 1].material ||
                           cull != material.cull || specular != material.specular;
        material.cull = cull;
        material.specular = specular;
        drawModelPart(part, &material, &matrices, &lights);
    }
}

void Ch_DrawModel(ChrEnt *arg)
{
    sg_setvtex_and_normal(arg->positions, arg->normals);
    if (g_ChrCurTextureLinks == 0) {
        g_ChrPacketTexture = 0;
        g_ChrPacketShadowTexture = 0;
    }
    if (g_ChrPacketFSpecular != 0) {
        g_ChrPacketSpecular = 1;
    }
    /* The preceding texture upload may still be waiting in the scratchpad. */
    sceDmaSync(sceDmaGetChan(8), 0, 0);
    drawModel(arg->data);
}

#ifndef FFX_PARTIAL_EE
s32 g_ChrEffectTexLinear PAL_DATA("chr_effect_linear") = 1;
#endif
