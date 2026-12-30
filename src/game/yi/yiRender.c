/* tu_124 0x174ff8-0x178648: low; ~yiRender (config/tu_map.tsv) */
/* yiDisp and yiDisp2 draw the map in two passes. Each draws type 1 objects first, then the others,
 * frustum culled and sorted from far to near. Textures and palettes still go through the MFIFO. */
#include "common.h"
#include "draw.h"
#include "file_source.h"
#include "ffx/dma_channel.h"
#include "ffx/gs_regs.h"
#include "ffx/yi_map.h"
#include "ffx/vif.h"
#include "ffx/chr_menu_ext.h"
#include "ffx/atel_movie.h"
#include "ffx/movie_work.h"
#include "ffx/yi_snd_req.h"
#include "ffx/yi_scene_ext.h"
#include "ffx/field_particle.h"
#include "vu0.h"
#include "ffx/host_hooks.h"

void yiTexSwap_copyClut(YiRenderWork *ctx, YiTexSwapFrame *c);

int yiGetMatrixChunkVec(float *out, int i)
{
    int k;

    if (i < g_YiRenderWork.vectorCount) {
        for (k = 0; k < 4; k++) {
            out[k] = g_YiRenderWork.vectors[i][k];
        }
        return 1;
    }
    return 0;
}

void yiSetPaletteHsvInt(int a, int b, int c, int d)
{
    g_YiRenderWork.palette.hsv[0] = a;
    g_YiRenderWork.palette.hsv[1] = b;
    g_YiRenderWork.palette.hsv[2] = c;
    g_YiRenderWork.palette.hsv[3] = d;
}

void yiSetRenderParam(int mode)
{
    yiRenderEnable(YI_RENDER_UPDATE_PALETTE);
    g_YiRenderWork.paletteMode = mode;
}

void yiSetPaletteHsv(float a, float b, float c, float d) {
    g_YiRenderWork.palette.hsv[0] = a;
    g_YiRenderWork.palette.hsv[1] = b;
    g_YiRenderWork.palette.hsv[2] = c;
    g_YiRenderWork.palette.hsv[3] = d;
}

void yiSetPaletteMulAdd(float mulR, float mulG, float mulB, float addR, float addG, float addB) {
    g_YiRenderWork.palette.mul[0] = mulR;
    g_YiRenderWork.palette.mul[1] = mulG;
    g_YiRenderWork.palette.mul[2] = mulB;
    g_YiRenderWork.palette.add[0] = addR;
    g_YiRenderWork.palette.add[1] = addG;
    g_YiRenderWork.palette.add[2] = addB;
}

void YiRenderStatus_clearBit8(void) {
    yiRenderDisable(YI_RENDER_UPDATE_PALETTE);
}

void yiApplyPaletteMulAdd(const float *mul, const float *add) {
    yiPalette_ApplyMulAddAll(&g_YiRenderWork, mul, add);
}

int yiSetColorDObj(u32 i, int *add, int *mul)
{
    if (i >= g_YiRenderWork.dobjCount) {
        return -1;
    }
    g_YiRenderWork.ent[i].colorAdd[0] = add[0];
    g_YiRenderWork.ent[i].colorAdd[1] = add[1];
    g_YiRenderWork.ent[i].colorAdd[2] = add[2];
    g_YiRenderWork.ent[i].colorAdd[3] = add[3];
    g_YiRenderWork.ent[i].colorMul[0] = mul[0];
    g_YiRenderWork.ent[i].colorMul[1] = mul[1];
    g_YiRenderWork.ent[i].colorMul[2] = mul[2];
    g_YiRenderWork.ent[i].colorMul[3] = mul[3];
    return 0;
}

int yiGetColorDObj(u32 i, int *add, int *mul)
{
    if (i >= g_YiRenderWork.dobjCount) {
        return -1;
    }
    add[0] = g_YiRenderWork.ent[i].colorAdd[0];
    add[1] = g_YiRenderWork.ent[i].colorAdd[1];
    add[2] = g_YiRenderWork.ent[i].colorAdd[2];
    add[3] = g_YiRenderWork.ent[i].colorAdd[3];
    mul[0] = g_YiRenderWork.ent[i].colorMul[0];
    mul[1] = g_YiRenderWork.ent[i].colorMul[1];
    mul[2] = g_YiRenderWork.ent[i].colorMul[2];
    mul[3] = g_YiRenderWork.ent[i].colorMul[3];
    return 0;
}

/* declared int (no value is returned): yiRender_draw allocates as after an int call, see there */
int yiRender_sendTagsToMFIFO(YiRenderWork *s)
{
    u_long128 *src;
    u_long128 *dst;
    u32 i;
    int n;
    int j;

    FlushCache(0);
    SYNC();
    SYNC_P();
    i = 0;
    dst = Sg_MFIFOGetSpadPtr();
    src = s->chain;
    while (i < s->chainCount) {
        n = s->chainCount - i;
        if (n > 0x200) {
            n = 0x200;
        }
        i += n;
        for (j = 0; j < n; j++) {
            *dst++ = *src++;
        }
        dst = Sg_MFIFOSendOrGetSpadPtr(dst);
    }
    NO_RESULT;
}

int yiGetVCount(void) {
    return g_SgVCount;
}

int yiGetFCount(void) {
    return g_SgFrameCount << 1;
}

void func_00175358(YiRenderDefaults *record)
{
    s32 remaining;
    s16 *value;

    record->w00 = 0;
    remaining = 3;
    record->w2C = 0;
    value = &record->values[3];
    record->w34 = 0;
    record->w24 = 0;
    record->w04 = 0;
    record->h1C = 0;
    record->w3C = 0;
    record->w40 = 0;
    record->w08 = 0;
    do
    {
        *value = 0;
        remaining -= 1;
        value -= 1;
    } while (remaining >= 0);
    record->scale = 1.0f;
    record->color[4] = record->color[5] = record->color[6] = record->color[7] =
        record->color[0] = record->color[1] = record->color[2] = record->color[3] = 0x80;
}

void yiRender_setfogparam(YiRenderWork *s)
{
    float f = s->scaleFactor[0] * 0.03125f * 32.0f;
    float far_f = f * s->fogFar;
    float near_f = f * s->fogNear;

    s->fogSlope = -EE_DIV(255.0f, far_f - near_f);
    s->fogMax = 255.0f - s->fogLimit;
    s->fogOffset = -near_f;
    s->fogPad = 0;
    if (s->renderFlags & YI_RENDER_IGNORE_FOG_LIMIT) {
        s->fogMax = 255.0f;
    }
}

typedef struct YiBlk10 {
    unsigned long long d[2];
} YiBlk10;

extern u64 g_YiRenderUnusedUnitXInit[2];
extern const float g_YiRenderBoundsMinInit;
extern const float g_YiRenderBoundsMaxInit;
void sceVu0ViewScreenMatrix(void *, float, float, float, float, float, float, float, float, float);
static void mapBounds(YiRenderWork *s);
static void saveMatrices(YiRenderWork *s);
void yiRender_setupparamGS(YiRenderWork *);
void yiImage_GSSInit(int, int);
void yiRender_initpacket(YiRenderWork *);
void yiClutAlloc_init(u32);

void yiRender_init(YiRenderWork *s, int readQwc, int packetQwc, int chainQwc)
{
    float v10[4];
    u64 v20[2];
    float m30[4][4];
    float m70[4][4];
    float mB0[4][4];
    s32 i;
    u8 *p;

    memset(v10, 0, sizeof(v10));
    v10[3] = 1.0f;
    v20[0] = g_YiRenderUnusedUnitXInit[0];
    v20[1] = g_YiRenderUnusedUnitXInit[1];
    memset(m30, 0, sizeof(m30));
    m30[0][0] = 1.0f;
    m30[1][1] = 1.0f;
    m30[2][2] = 1.0f;
    m30[3][3] = 1.0f;
    memset(m70, 0, sizeof(m70));
    m70[0][3] = 1.0f;
    m70[1][3] = 1.0f;
    m70[2][3] = 1.0f;
    m70[3][3] = 1.0f;
    memset(mB0, 0, sizeof(mB0));
    mB0[0][3] = 1.0f;
    mB0[1][3] = 1.0f;
    mB0[2][3] = 1.0f;
    mB0[3][3] = 1.0f;

    s->drawMask = 0xFFFFFFFF;
    s->renderFlags = 0;
    s->objectCount = 0;
    s->dobjCount = 0;
    s->nodeCount = 0;
    s->imageCount = 0;
    s->texturePageCount = 0;

    *(YiBlk10 *)s->v68150 = *(YiBlk10 *)v10;
    s->v68150[2] = 0.0f;
    s->v68150[3] = 0.0f;
    *(YiBlk10 *)s->v68160 = *(YiBlk10 *)v10;
    *(YiBlk10 *)s->v68170 = *(YiBlk10 *)v10;
    s->v68170[3] = -1.0f;

    sceVu0ViewScreenMatrix(&s->screenMatrix, 512.0f, 1.0f, 0.47f, 2048.0f, 2048.0f, 1.0f, 16777215.0f, 2.0f, 65536.0f);

    s->cameraMatrix = *(YiMatrix *)m30;
    s->cameraRotMatrix = *(YiMatrix *)m30;
    s->cameraMatrixAlt = *(YiMatrix *)m30;
    s->cameraMulMatrix = *(YiMatrix *)m30;
    s->lightMatrix = *(YiMatrix *)m70;
    s->lightColorMatrix = *(YiMatrix *)mB0;
    *(YiMatrix *)s->angleMatrix = *(YiMatrix *)m30;

    saveMatrices(s);

    s->clipCenter[0] = 2048.0f;
    s->clipCenter[1] = 2048.0f;
    s->clipCenter[2] = 8388608.0f;
    s->clipCenter[3] = 1.0f;
    s->clipScale[0] = 1.0f / 1983.0f;
    s->clipScale[1] = 1.0f / 1983.0f;
    s->clipScale[2] = 1.0f / 8388607.0f;
    s->clipScale[3] = 1.0f;
    s->scaleFactor[0] = s->scaleFactor[1] = s->scaleFactor[2] = s->scaleFactor[3] = 10.0f;
    s->colorMul[0] = s->colorMul[1] = s->colorMul[2] = s->colorMul[3] = 1.0f;
    s->colorAdd[0] = s->colorAdd[1] = s->colorAdd[2] = s->colorAdd[3] = 0.0f;
    s->boundsMin[0] = g_YiRenderBoundsMinInit;
    s->boundsMin[1] = g_YiRenderBoundsMinInit;
    s->boundsMin[2] = g_YiRenderBoundsMinInit;
    s->boundsMin[3] = 1.0f;
    s->boundsMax[0] = g_YiRenderBoundsMaxInit;
    s->boundsMax[1] = g_YiRenderBoundsMaxInit;
    s->boundsMax[2] = g_YiRenderBoundsMaxInit;
    s->boundsMax[3] = 1.0f;
    s->boundsSize[0] = 0.0f;
    s->boundsSize[1] = 0.0f;
    s->boundsSize[2] = 0.0f;
    s->boundsSize[3] = 1.0f;
    s->w681B4 = 1;
    s->w681B8 = 1;
    s->w681BC = 1;
    s->b68220[0] = 0x80;
    s->b68220[1] = 0x80;
    s->b68220[2] = 0x80;
    s->b68220[3] = 0x80;
    s->fogColor.c[0] = 0;
    s->fogColor.c[1] = 0;
    s->fogColor.c[2] = 0;
    s->fogColor.c[3] = 0x80;
    s->fogNear = 0.0f;
    s->fogFar = 0.0f;
    s->fogLimit = 0.0f;
    for (i = 0; i < 3; i++) {
        s->backColor[i].c[0] = s->backColor[i].c[1] = s->backColor[i].c[2] = s->backColor[i].c[3] = 0;
    }
    s->c683A4.c[0] = 0x80;
    s->c683A4.c[1] = 0x80;
    s->c683A4.c[2] = 0x80;
    s->c683A4.c[3] = 0x20;
    s->texturePageCount = 0;
    s->mapFile = 0;
    s->preBgData = 0;
    s->particleData = 0;
    s->ownedParticleData = 0;
    s->w9F1F0 = 0;
    s->w9F1F4 = 0;
    s->battleCenter[0] = s->battleCenter[1] = s->battleCenter[2] = 0.0f;
    s->battleCenter[3] = 1.0f;
    yiAnimInfo_init(&s->anim);
    s->texSwapCount = 0;
    s->w67F34 = 0;
    yiImage_GSSInit(0, 0);
    if (readQwc != 0) {
        s->readBuffer = DISC_ADDR(yiMalloc(readQwc << 4));
        s->readCursor = DISC_PTR(u8, s->readBuffer);
        s->readBufferQwc = readQwc;
        s->readBufferEnd = s->readCursor + (readQwc << 4);
    } else {
        s->readBuffer = 0;
        s->readCursor = 0;
        s->readBufferEnd = 0;
        s->readBufferQwc = 0;
    }
    s->palette.hsv[0] = s->palette.hsv[1] = s->palette.hsv[2] = 0.0f;
    s->palette.hsv[3] = 1.0f;
    s->palette.mul[2] = 1.0f;
    s->palette.mul[1] = 1.0f;
    s->palette.mul[0] = 1.0f;
    s->palette.add[0] = s->palette.add[1] = s->palette.add[2] = 0.0f;
    s->paletteMode = 0;

    s->packetBuffer = DISC_ADDR(yiMalloc(packetQwc << 4));
    s->packetCursor = DISC_PTR(u8, s->packetBuffer);
    s->packetBufferEnd = s->packetCursor + (packetQwc << 4);
    s->packetBufferQwc = packetQwc;

    s->chain = yiMalloc(chainQwc << 4);
    s->chainEnd = s->chain;
    s->chainCount = 0;
    s->chainCapacity = chainQwc;

    s->wC0E14 = 0;
    s->wC0E18 = 0;
    s->zbufferAddress = Sg_VramGetAddrZ();
    s->screenDepth = 1024.0f;
    s->vectorCount = 0;
    s->angleY = s->angleX = 0.0f;
    s->rippleArg = 0;
    s->loadedObjects = -1;
    s->loadedTextures = -1;
    s->clutPacketQwc = 0;
    s->screenCenterY = s->screenCenterX = 2048.0f;
    s->cullMargin = 0.0f;
    yiRender_initpacket(s);
    yiScreff_init(s);
    yiRender_initfog(s);
    yiClutAlloc_init(s->mode);
    yiClutAlloc_makepacket(s, 0, YI_PALETTE_COUNT, s->mode);
}

static void saveMatrices(YiRenderWork *s)
{
    int i;

    s->drawScreen = s->screenMatrix;
    s->drawCamera = s->cameraMatrix;
    s->drawRotation = s->cameraRotMatrix;
    s->drawAlternate = s->cameraMatrixAlt;
    __builtin_memcpy(&s->drawTexture, s->angleMatrix, sizeof(s->drawTexture));
    sceVu0UnitMatrix(&s->drawScale);
    for (i = 0; i < 3; i++) {
        s->drawScale.m[i][i] = s->scaleFactor[i];
    }
}

void yiRender_destroy(YiRenderWork *s) {
    yiFree(DISC_PTR(void, s->readBuffer));
    yiFree(DISC_PTR(void, s->packetBuffer));
}

void yiRender_resettex(YiRenderWork *s) {
    ffxFilesForget(s->textureData, sizeof(s->textureData));
    ffxFilesForget(s->source, sizeof(s->source));
    ffxFilesForget(s->output, sizeof(s->output));
    s->texturePageCount = 0;
    s->wC0E14 = 0;
    s->wC0E18 = 0;
    s->loadedTextures = -1;
}

void yiRender_resetobj(YiRenderWork *s)
{
    int i;

    if (s->mapFile != 0) {
        yiFree(DISC_PTR(void, s->mapFile));
        s->mapFile = 0;
    }
    s->dobjCount = 0;
    s->nodeCount = 0;
    s->drawMask = 0;
    s->renderFlags = 0x10000;
    s->readCursor = DISC_PTR(u8, s->readBuffer);
    s->packetCursor = DISC_PTR(u8, s->packetBuffer);
    s->colorMul[0] = s->colorMul[1] = s->colorMul[2] = s->colorMul[3] = 1.0f;
    s->scaleFactor[0] = s->scaleFactor[1] = s->scaleFactor[2] = s->scaleFactor[3] = 1.0f;
    for (i = 0; i < 3; i++) {
        s->backColor[i].c[0] = s->backColor[i].c[1] = s->backColor[i].c[2] = s->backColor[i].c[3] = 0;
    }
    s->colorAdd[0] = s->colorAdd[1] = s->colorAdd[2] = s->colorAdd[3] = 0.0f;
    s->colorMul[0] = s->colorMul[1] = s->colorMul[2] = s->colorMul[3] = 1.0f;
    sceVu0UnitMatrix(&s->cameraMulMatrix);
    mapBounds(s);
    yiRender_setupparamGS(s);
    yiAnimInfo_init(&s->anim);
    yiTexSwap_init((struct S2ClrBig *)s);
    s->loadedObjects = -1;
}

void yiRender_reset(YiRenderWork *p) {
    yiRender_resetobj(p);
    yiRender_resettex(p);
}

void yiRender_term(void *p)
{
    YiRenderWork *s = p;

    yiRender_reset(s);
    yiFree(DISC_PTR(void, s->readBuffer));
    yiFree(DISC_PTR(void, s->packetBuffer));
    s->readBuffer = 0;
    s->readCursor = 0;
    s->packetBuffer = 0;
    s->packetCursor = 0;
}

void yiRender_calcBounds(YiRenderWork *s)
{
    u32 i;
    u32 j;
    int k;
    int m;

    for (i = 0; i < s->objectCount; i++) {
        if (DISC_PTR(YiObj180618, s->objects[i])->w14 != 1) {
            for (j = 0; j < DISC_PTR(YiObj180618, s->objects[i])->count; j++) {
                YiSub180618 *sub = &DISC_PTR(YiSub180618, DISC_PTR(YiObj180618, s->objects[i])->subs)[j];
                for (k = 0; k < sub->pointCount; k++) {
                    for (m = 0; m < 3; m++) {
                        if (s->boundsMin[m] > sub->points[k][m]) {
                            s->boundsMin[m] = sub->points[k][m];
                        }
                        if (s->boundsMax[m] < sub->points[k][m]) {
                            s->boundsMax[m] = sub->points[k][m];
                        }
                    }
                }
            }
        }
    }
    s->boundsSize[0] = s->boundsMax[0] - s->boundsMin[0];
    s->boundsSize[1] = s->boundsMax[1] - s->boundsMin[1];
    s->boundsSize[2] = s->boundsMax[2] - s->boundsMin[2];
    s->boundsSize[3] = s->boundsMax[3] = s->boundsMin[3] = 1.0f;
}

double sqrt(double);

void yiRender_setfrustum(float a, float b)
{
    /* In widescreen (ffxWide < 1), widen the horizontal frustum generously so large map
     * structures (e.g. Dream Zanarkand towers) at 16:9 / 21:9 edges never pop in/out. */
    float widthX = ffxWide < 1.0f ? (b * 3.0f + 512.0f) / (ffxWide * 0.5f) + 256.0f : (b * 3.0f + 512.0f);

    g_YiFrustumRatioX = (widthX / 1.6f) / a;
    g_YiFrustumRatioY = ((b * 3.0f + 416.0f) / 1.6f) / a;
    g_YiFrustumCosX = sqrt(1.0f / (g_YiFrustumRatioX * g_YiFrustumRatioX + 1.0f));
    g_YiFrustumCosY = sqrt(1.0f / (g_YiFrustumRatioY * g_YiFrustumRatioY + 1.0f));
    g_YiFrustumNegCosX = -(1.0 / sqrt(g_YiFrustumRatioX * g_YiFrustumRatioX + 1.0f));
    g_YiFrustumNegCosY = -(1.0 / sqrt(g_YiFrustumRatioY * g_YiFrustumRatioY + 1.0f));
}

void func_00176360(void) {
}

typedef struct YiQw {
    u32 w[4];
} YiQw;

void yiRender_addDirectBlock(YiRenderWork *s, void *src0, u32 count)
{
    YiQw *src;
    YiQw *tag = (YiQw *)s->chainEnd;
    YiQw *p;
    u32 i;

    if ((uptr)s->packetCursor & 0x3F) {
        s->packetCursor += 0x40 - ((uptr)s->packetCursor & 0x3F);
    }
    p = (YiQw *)s->packetCursor;
    s->packetCursor = (u8 *)p + ((count << 4) + 0x10);
    if (s->packetBufferEnd < s->packetCursor) {
        YI_BREAK();
    }
    if (s->chainCount >= s->chainCapacity) {
        BREAK();
    }
    tag->w[1] = DISC_ADDR(p);
    tag->w[2] = 0;
    tag->w[0] = ((count + 1) & 0xFFFF) | 0x30000000;
    tag->w[3] = 0;
    s->chainEnd = (u_long128 *)(tag + 1);
    s->chainCount++;
    p->w[0] = VIF_FLUSH;
    p->w[1] = VIF_STMOD;
    p->w[2] = VIF_STCYCL_CODE(4, 4);
    p->w[3] = count | VIF_DIRECTHL;
    p++;
    src = (YiQw *)src0;
    for (i = 0; i < count; i++, p++, src++) {
        u32 *sub = (u32 *)src0 + (i * 4 + 1);
        p->w[0] = src->w[0];
        p->w[1] = sub[0];
        p->w[2] = sub[1];
        p->w[3] = src->w[3];
    }
}

void yiRender_initpacket(YiRenderWork *s)
{
    R2Qw *p = (R2Qw *)s->textureHead;

    p->w[3] = VIF_DIRECTHL | 5;
    p->w[0] = 0;
    p->w[1] = 0;
    p->w[2] = 0;
    p++;
    p->w[0] = 4;
    p->w[1] = 0x10030000;
    p->w[2] = 0xE;
    p->w[3] = 0;
    p++;
    {
        R2Qw *q = p++;
        q->w[0] = 0;
        q->w[1] = 0x23C00;
        q->w[2] = 0x50;
        q->w[3] = 0;
    }
    {
        R2Qw *q = p++;
        q->w[0] = 0;
        q->w[1] = 0;
        q->w[2] = 0x51;
        q->w[3] = 0;
    }
    {
        R2Qw *q = p++;
        int addr = 0x52;
        q->w[0] = 0x80;
        q->w[1] = 0x200;
        q->w[2] = addr;
        q->w[3] = 0;
    }
    {
        R2Qw *q = p++;
        q->w[0] = 0;
        q->w[1] = 0;
        q->w[2] = 0x53;
        q->w[3] = 0;
    }
    p->w[3] = VIF_DIRECTHL | 0x4001;
    p->w[0] = 0;
    p->w[1] = 0;
    p->w[2] = 0;
    p++;
    p->w[0] = 0xC000;
    p->w[1] = 0x8000000;
    p->w[2] = 0;
    p->w[3] = 0;
}

void yiRender_addZbufTest2(YiRenderWork *s) {
    R2Qw pkt[16];

    {
        u32 *p = (u32 *)&pkt[0];
        p[1] = 0x10000000;
        p[2] = 0xE;
        p[3] = 0;
    }
    {
        u32 *p = (u32 *)&pkt[1];
        u64 v = (s->zbufferAddress >> 11) | 0x1000000;
        p[0] = v;
        p[1] = v >> 32;
        p[2] = 0x4F;
        p[3] = 0;
    }
    {
        u32 *p = (u32 *)&pkt[2];
        p[0] = 0x70000;
        p[1] = 0;
        p[2] = 0x48;
        p[3] = 0;
    }
    pkt[0].w[0] = 0x8002;
    yiRender_addDirectBlock(s, pkt, 3);
}

/* seen as returning int here, like yiRender_sendTagsToMFIFO: after a call whose int result is unused the allocator
 * starts the next temporaries in $v1, as the original does */

/* append one DMA ref tag (qwc quadwords at addr) to the chain */
static inline void yi_add_ref(YiRenderWork *s, void *addr, u32 qwc)
{
    YiQw *tag;

    if (s->chainCount >= s->chainCapacity) {
        BREAK();
    }
    tag = (YiQw *)s->chainEnd;
    tag->w[0] = (qwc & 0xFFFF) | 0x30000000;
    tag->w[1] = DISC_ADDR(addr);
    tag->w[2] = 0;
    tag->w[3] = 0;
    s->chainEnd = (u_long128 *)(tag + 1);
    s->chainCount++;
}
/* append a prebuilt packet: the low 16 bits of its first word are the quadword count, the data follows the first
 * quadword (the count is read as part of the u32 word, like the tag words that are written) */
static inline void yi_add_packet(YiRenderWork *s, void *pk)
{
    YiQw *tag;

    if (s->chainCount >= s->chainCapacity) {
        BREAK();
    }
    tag = (YiQw *)s->chainEnd;
    tag->w[0] = (*(u32 *)pk & 0xFFFF) | 0x30000000;
    tag->w[1] = DISC_ADDR((YiQw *)pk + 1);
    tag->w[2] = 0;
    tag->w[3] = 0;
    s->chainEnd = (u_long128 *)(tag + 1);
    s->chainCount++;
}

typedef float YiAlignedVec[4] __attribute__((aligned(16)));
typedef float YiAlignedMat[16] __attribute__((aligned(16)));

/* frustum test of one node; returns the distance, or -1 when it is outside */
static inline float yi_cull_node(float *pos, float *dv, float *sc, float *c, float *r, float *rad)
{
    float dist, nx, ny;

    YIR_CULL_XFORM(pos, rad, sc, c, r);
    if (c[2] + r[3] < 0.0f) {
        return -1.0f;
    }
    nx = -c[0];
    dist = g_YiFrustumNegCosX * (g_YiFrustumRatioX * c[2] + nx);
    if (r[3] < dist) {
        return -1.0f;
    }
    ny = -c[1];
    dist = g_YiFrustumNegCosY * (g_YiFrustumRatioY * c[2] + ny);
    if (r[3] < dist) {
        return -1.0f;
    }
    YIR_VF5_LENGTH(dv);
    return dv[0];
}

/* DEBT(FAKE): the two words are plain memory, sent as they are. The cast keeps the read of uvOffset[0] behind the read
 * of uvOffset[1]. The nearest form without volatile, an inline getter, reads uvOffset[0] first in one of the two places; 30
 * instructions differ in both together. */
#define YI_READ_IN_ORDER(field) (*(volatile u32 *)&(field))

static void submitNode(YiRenderWork *s, YiPacketNode *node, DrawMap *map)
{
    const YiDObj *object = &s->ent[node->dobj];

    map->model = (const float (*)[4])object->matrix;
    if (s->renderFlags & YI_RENDER_DOBJ_COLORS) {
        int i;

        for (i = 0; i < 4; i++) {
            map->bias[i] = (float)object->colorAdd[i] - 128;
            map->tint[i] = (float)object->colorMul[i] * 0.0078125f;
        }
    }
    map->guardBandReject = ((map->animation[0] & 0xFFFF) == 0) && ((node->flags & 0x100) != 0);
    drawMapMesh(node->packet, node->qwc * 16, map);
}

void yiRender_draw(void *p, int v)
{
    DrawMap params = { 0 };
    u32 *prm = params.animation;
    YiAlignedVec sc = { 1.0f, 1.0f, 1.0f, 1.0f };
    YiAlignedVec r;
    YiAlignedVec c;
    YiAlignedMat m90;
    YiAlignedVec dv;
    YiRenderWork *s = p;
    YiPacketNode *head;
    YiPacketNode *node;
    YiPacketNode *tail;
    YiPacketNode *spec;
    int i;
    int last;
    float zmin;
    float zmax;
    float d;
    float range;

    if (s->dobjCount == 0) {
        return;
    }
    if (!(s->renderFlags & YI_RENDER_ENABLED)) {
        return;
    }
    s->chainCount = 0;
    s->chainEnd = s->chain;
    if (v == 0) {
        saveMatrices(s);
        yiRender_setupparamGS(s);
        mapBounds(s);
        if (s->loadedObjects == s->loadedTextures) {
            for (i = 0; i < s->texSwapCount; i++) {
                if (s->grp[i].flags & 1) {
                    yi_add_ref(s, s->grp[i].frames[s->grp[i].frame].packet, s->grp[i].frames[s->grp[i].frame].qwc);
                    s->grp[i].flags ^= 1;
                    yiTexSwap_copyClut(s, &s->grp[i].frames[s->grp[i].frame]);
                }
            }
        }
    }
    yi_add_packet(s, g_YiVifFlushPacket);
    s->wC0E18 = 0x400;
    yi_add_ref(s, s->textureHead, 0x4008);
    if (s->renderFlags & YI_RENDER_UPDATE_PALETTE) {
        yiPalette_Update(s);
        yi_add_ref(s, s->outputHead, s->clutPacketQwc);
#ifdef FFX_TARGET_INTL
    } else if (s->renderFlags & YI_RENDER_REUSE_PALETTE) {
        /* Reuse the processed palette without recalculating it. */
        yi_add_ref(s, s->outputHead, s->clutPacketQwc);
#endif
    } else {
        yi_add_ref(s, s, s->clutPacketQwc);
    }
    yiRender_sendTagsToMFIFO(s);
    s->chainCount = 0;
    s->chainEnd = s->chain;
    yiRender_setfrustum(s->screenDepth, s->cullMargin);
    yi_add_packet(s, g_YiVifFlushPacket);
    yi_add_packet(s, s->gsParamPacket[v]);
    yiRender_sendTagsToMFIFO(s);
    sceDmaSync(sceDmaGetChan(8), 0, 0);
    s->chainCount = 0;
    s->chainEnd = s->chain;
    params.screen = s->drawScreen.m;
    params.local = s->drawScale.m;
    params.texture = s->drawTexture.m;
    params.centre = s->clipCenter;
    params.scale = s->clipScale;
    params.fog = &s->fogSlope;
    __builtin_memcpy(params.bounds, s->clipBounds, 16);
    __builtin_memcpy(params.tint, s->colorMul, 16);
    __builtin_memcpy(params.bias, s->colorAdd, 16);
    prm[0] = 0xFFFF;
    if (s->renderFlags & YI_RENDER_COLOR_TRANSFORM) {
        prm[1] = 1;
    } else {
        prm[1] = 0;
    }
    prm[2] = 0;
    prm[3] = 0;
    last = -1;
    if (s->renderFlags & YI_RENDER_DOBJ_FIRST_PASS) {
        for (i = 0; i < s->dobjCount; i++) {
            if (s->ent[i].kind != 1) {
                continue;
            }
            if (!(((s32)s->drawMask >> s->ent[i].maskBit) & 1)) { /* DEBT(CAST): srav here, but all writers store it unsigned (lui, ori) */
                continue;
            }
            node = s->ent[i].head;
            while (node != 0) {
                if (node->pass != v) {
                    node = node->next;
                    continue;
                }
                if (last != node->dobj) {
                    params.camera = s->ent[i].flags & 0x40 ? s->drawAlternate.m :
                                  s->ent[i].flags & 0x80 ? s->drawCamera.m : s->drawRotation.m;
                    prm[2] = YI_READ_IN_ORDER(s->ent[node->dobj].uvOffset[1]);
                    prm[3] = YI_READ_IN_ORDER(s->ent[node->dobj].uvOffset[0]);
                    last = node->dobj;
                }
                submitNode(s, node, &params);
                s->drawnWeight += node->drawWeight;
                node = node->next;
                s->drawnNodeCount++;
            }
        }
    }
    params.camera = s->drawCamera.m;
    tail = 0;
    head = 0;
    zmin = 3.402823466e+38f;
    zmax = -3.402823466e+38f;
    for (i = 0; i < 4; i++) {
        sc[i] = s->scaleFactor[0];
    }
    for (i = 0; i < s->dobjCount; i++) {
        if (s->ent[i].kind == 1) {
            continue;
        }
        if (!(((s32)s->drawMask >> s->ent[i].maskBit) & 1)) { /* DEBT(CAST): srav here, but all writers store it unsigned (lui, ori) */
            continue;
        }
        sceVu0MulMatrix(m90, s->ent[i].matrix, s->drawScale.m);
        sceVu0MulMatrix(m90, s->cameraMatrix.m, m90);
        VU0_LOAD_MATRIX_ROWS_NM(m90);
        node = s->ent[i].head;
        while (node != 0) {
            if (node->qwc > 0xFFFF) {
                BREAK();
            }
            if (node->pass != v) {
                node = node->next;
                continue;
            }
            d = yi_cull_node(node->center, dv, sc, c, r, node->radius);
            if (d < 0.0f) {
                node = node->next;
                continue;
            }
            node->depth = c[2];
            if (c[2] < zmin) {
                zmin = c[2];
            }
            if (zmax < c[2]) {
                zmax = c[2];
            }
            node->flags &= 0xFF;
            if (d - 128.0f - s->cullMargin < r[3]) {
                node->flags |= 0x100;
            }
            if (tail == 0) {
                head = node;
            } else {
                tail->link = node;
            }
            tail = node;
            node->link = 0;
            node = node->next;
        }
    }
    node = head;
    range = zmax - zmin;
    for (i = 0x1FF; i >= 0; i--) {
        g_YiRenderSortBuckets[i] = 0;
    }
    spec = 0;
    while (node != 0) {
        if (node->flags & 0x10) {
            if (spec != 0) {
                spec->link = node;
                node->prevDrawn = spec;
                spec = node;
            } else {
                spec = node;
                node->prevDrawn = 0;
            }
        } else {
            /* cvt.w.s at 0x17770c saturates even when a zero range overflowed the product. */
            int k = vu0m_ftoi(EE_DIV(node->depth - zmin, range) * 512.0f);
            YiPacketNode **slot;
            YiPacketNode *b;

            if (k >= 0x200) {
                k = 0x1FF;
            }
            if (k < 0) {
                k = 0;
            }
            slot = &g_YiRenderSortBuckets[k];
            b = *slot;
            if (b != 0) {
                b->link = node;
                node->prevDrawn = b;
                *slot = node;
            } else {
                *slot = node;
                node->prevDrawn = 0;
            }
        }
        tail = node;
        node = node->link;
        tail->link = 0;
    }
    for (i = 0x1FF; i >= 0; i--) {
        if (g_YiRenderSortBuckets[i] == 0) {
            continue;
        }
        for (node = g_YiRenderSortBuckets[i]; node != 0; node = node->prevDrawn) {
            if ((*(u64 *)&node->flags & 0x108) == 0x108) {
                prm[0] = 0xFFFF;
            } else {
                prm[0] = 0;
            }
            prm[2] = YI_READ_IN_ORDER(s->ent[node->dobj].uvOffset[1]);
            prm[3] = YI_READ_IN_ORDER(s->ent[node->dobj].uvOffset[0]);
            submitNode(s, node, &params);
            s->drawnWeight += node->drawWeight;
            s->drawnNodeCount++;
        }
    }
    if (!(s->renderFlags & YI_RENDER_SKIP_LAST_PASS) && spec) {
        node = spec;
        do {
            if ((*(u64 *)&node->flags & 0x108) == 0x108) {
                prm[0] = 0xFFFF;
            } else {
                prm[0] = 0;
            }
            prm[3] = YI_READ_IN_ORDER(s->ent[node->dobj].uvOffset[0]);
            submitNode(s, node, &params);
            s->drawnWeight += node->drawWeight;
            s->drawnNodeCount++;
        } while ((node = node->prevDrawn) != 0);
    }
    yiRender_addZbufTest2(s);
    yi_add_packet(s, g_YiVifFlushEndPacket);
    yiRender_sendTagsToMFIFO(s);
}

static void mapBounds(YiRenderWork *s)
{
    int dx;
    int dy;
    int max_v;
    int min_v;

    yiRender_setfogparam(s);
    dx = (int)(s->screenCenterX - 2048.0f);
    dy = (int)(s->screenCenterY - 2048.0f);
    max_v = 0;
    min_v = 0;
    if (dx > max_v) {
        max_v = dx;
    }
    if (dx < min_v) {
        min_v = dx;
    }
    if (dy > max_v) {
        max_v = dy;
    }
    if (dy < min_v) {
        min_v = dy;
    }
    s->clipBounds[0] = (float)(0x800 - max_v) - 128.0f;
    s->clipBounds[1] = (float)(-0x800 - min_v) + 128.0f;
    s->clipBounds[2] = 1.0f;
    s->cullMargin = 0.0f;
    if (s->cullMargin < (float)(dx < 0 ? -dx : dx)) {
        s->cullMargin = (float)(dx < 0 ? -dx : dx);
    }
    if (s->cullMargin < (float)(dy < 0 ? -dy : dy)) {
        s->cullMargin = (float)(dy < 0 ? -dy : dy);
    }
    if (s->screenMatrix.m[0][0] < s->screenMatrix.m[1][1]) {
        s->clipBounds[3] = s->screenMatrix.m[1][1];
    } else {
        s->clipBounds[3] = s->screenMatrix.m[0][0];
    }
}

static inline void yi_set_gs_reg(R2Qw *p, s64 val, int reg)
{
    p->w[0] = (u32)(val & 0xFFFFFFFFULL);
    p->w[1] = (u32)(val >> 32);
    p->w[2] = reg;
    p->w[3] = 0;
}

void yiRender_setupparamGS(YiRenderWork *s)
{
    R2Qw *p;
    float col[4];
    int i;

    p = (R2Qw *)s->gsParamPacket[0];
    p->w[0] = 0x2000000C;
    p->w[1] = 0;
    p->w[2] = 0;
    p->w[3] = 0;
    p++;
    p->w[0] = VIF_FLUSH;
    p->w[3] = VIF_DIRECTHL | 11;
    p->w[1] = 0;
    p->w[2] = 0;
    p++;
    p->w[0] = 0x800A;
    p->w[1] = 0x10000000;
    p->w[2] = 0xE;
    p->w[3] = 0;
    p++;
    yi_set_gs_reg(p++, 0, GS_REG_TEXFLUSH);
    yi_set_gs_reg(p++, 0x7000D, 0x48);
    yi_set_gs_reg(p++, 0x60, 0x15);
    yi_set_gs_reg(p++, 0x44, 0x43);
    yi_set_gs_reg(p++, 0, 0x4B);
    yi_set_gs_reg(p++, 0x2000000000000000ULL, GS_REG_FOG);
    if (s->renderFlags & YI_RENDER_COLOR_TRANSFORM) {
        col[0] = (float)s->fogColor.c[0];
        col[1] = (float)s->fogColor.c[1];
        col[2] = (float)s->fogColor.c[2];
        col[3] = (float)s->fogColor.c[3];
        for (i = 0; i < 4; i++) {
            col[i] = col[i] * s->colorMul[i] + s->colorAdd[i];
            if (col[i] < 0.0f) {
                col[i] = 0.0f;
            }
            if (col[i] > 255.0f) {
                col[i] = 255.0f;
            }
        }
        yi_set_gs_reg(p++, (u64)col[0] | ((u64)col[1] << 8) | ((u64)col[2] << 16), GS_REG_FOGCOL);
    } else {
        yi_set_gs_reg(p++, (u64)s->fogColor.c[0] | ((u64)s->fogColor.c[1] << 8) | ((u64)s->fogColor.c[2] << 16), 0x3D);
    }
    yi_set_gs_reg(p++, 0x0000008000000080ULL, 0x3B);
    yi_set_gs_reg(p++, 0, 0x49);
    if (s->renderFlags & YI_RENDER_KEEP_ZBUF) {
        p->w[0] = 0;
        p->w[1] = 0;
        p->w[2] = 0;
        p->w[3] = 0;
    } else {
        yi_set_gs_reg(p++, ((u32)s->zbufferAddress >> 11) | 0x1000000, 0x4F);
    }

    p = (R2Qw *)s->gsParamPacket[1];
    p->w[0] = 0x2000000C;
    p->w[1] = 0;
    p->w[2] = 0;
    p->w[3] = 0;
    p++;
    p->w[0] = VIF_FLUSH;
    p->w[3] = VIF_DIRECTHL | 11;
    p->w[1] = 0;
    p->w[2] = 0;
    p++;
    p->w[0] = 0x800A;
    p->w[1] = 0x10000000;
    p->w[2] = 0xE;
    p->w[3] = 0;
    p++;
    yi_set_gs_reg(p++, 0, GS_REG_TEXFLUSH);
    yi_set_gs_reg(p++, 0x5000D, 0x48);
    yi_set_gs_reg(p++, 0x60, 0x15);
    yi_set_gs_reg(p++, 0x44, 0x43);
    yi_set_gs_reg(p++, 0, 0x4B);
    yi_set_gs_reg(p++, 0x2000000000000000ULL, GS_REG_FOG);
    if (s->renderFlags & YI_RENDER_COLOR_TRANSFORM) {
        col[0] = (float)s->fogColor.c[0];
        col[1] = (float)s->fogColor.c[1];
        col[2] = (float)s->fogColor.c[2];
        col[3] = (float)s->fogColor.c[3];
        for (i = 0; i < 4; i++) {
            col[i] = col[i] * s->colorMul[i] + s->colorAdd[i];
            if (col[i] < 0.0f) {
                col[i] = 0.0f;
            }
            if (col[i] > 255.0f) {
                col[i] = 255.0f;
            }
        }
        yi_set_gs_reg(p++, (u64)col[0] | ((u64)col[1] << 8) | ((u64)col[2] << 16), GS_REG_FOGCOL);
    } else {
        yi_set_gs_reg(p++, (u64)s->fogColor.c[0] | ((u64)s->fogColor.c[1] << 8) | ((u64)s->fogColor.c[2] << 16), 0x3D);
    }
    yi_set_gs_reg(p++, 0x0000008000000080ULL, 0x3B);
    yi_set_gs_reg(p++, 0, 0x49);
    if (s->renderFlags & YI_RENDER_KEEP_ZBUF) {
        p->w[0] = 0;
        p->w[1] = 0;
        p->w[2] = 0;
        p->w[3] = 0;
    } else {
        yi_set_gs_reg(p++, ((u32)s->zbufferAddress >> 11) | 0x1000000, 0x4F);
    }
}

void yiTexSwap_copyClut(YiRenderWork *ctx, YiTexSwapFrame *c) {
    switch (c->colors) {
    case 0x10:
        yiClutAlloc_copy16(ctx, c->clut, c->clutIndex, c->csa);
        break;
    case 0x100:
        yiClutAlloc_copy256(ctx, c->clut, c->clutIndex);
        break;
    }
}

#ifndef FFX_PARTIAL_EE
#include "ffx/dma_channel.h"

/* yi_add_packet skips the NEXT tag and references a single quadword of VIF
 * commands. The opening and closing flush packets have separate addresses. */
u32 g_YiVifBaseOffsetPacket[8] PAL_DATA("yi_vif_base") = {
    DMA_TAG_NEXT(1), 0, 0, 0,
    VIF_FLUSH, VIF_MARK, VIF_BASE | 0x60, VIF_OFFSET | 0x1d0
};
u32 g_YiVifFlushPacket[8] PAL_DATA("yi_vif_flush") = {
    DMA_TAG_NEXT(1), 0, 0, 0,
    VIF_FLUSH, VIF_FLUSH, VIF_FLUSHE, VIF_FLUSHE
};
u32 g_YiVifFlushEndPacket[8] PAL_DATA("yi_vif_flush_end") = {
    DMA_TAG_NEXT(1), 0, 0, 0,
    VIF_FLUSH, VIF_FLUSH, VIF_FLUSHE, VIF_FLUSHE
};

/* No GIF loops, EOP set. Uploaded to VU1 address 0x2c. */
u32 g_YiEmptyGifTag[4] PAL_DATA("yi_empty_gif") = { 1 << 15, 0, 0, 0 };
#endif
