#ifndef FFX_OP_LIGHT_VU0_H
#define FFX_OP_LIGHT_VU0_H

/* Model lighting blocks of op_md_light.c: the asm that matches the original and the same operation in C. */
#include "vu0.h"
#include "op_md_scratch.h"


/* ---- C versions ---- */

#include "ffx/particle_work_ext.h"

#define LIGHT_LEVEL_UNIT (1.0f / 128.0f) /* of baseLevel and lightLevel in the request */
#define FOG_VALUE_MAX 255.0f             /* no fog */
#define UV_FRACTION 12                   /* texture coordinates in 4.12 */
#define UV_ONE (1 << UV_FRACTION)
/* ModelLightWork of op_2D0AF0.c */
#define LIGHT_WORK_REQUEST_DIRECTIONS 0x40
#define LIGHT_WORK_SCENE_COLORS 0x80
#define LIGHT_WORK_SCENE_DIRECTIONS 0xC0

/* rows[i][k] = component of the vector directions[k] along axis i, for four vectors. rows[3] = 0. */
static inline void opMdLightRows(Vu0Vec *rows, const Vu0Vec *directions, const Vu0Vec *axes)
{
    int axis, light;

    for (axis = 0; axis < 3; axis++) {
        for (light = 0; light < 4; light++) {
            rows[axis].f[light] = vu0m_dot3v(directions[light], axes[axis]);
        }
    }
    rows[3] = vu0m_vec(0.0f, 0.0f, 0.0f, 0.0f);
}

/* the same for the light at positions[k].xyz with strength positions[k].w that falls on a point:
 * direction / distance * strength */
static inline void opMdPointLightRows(Vu0Vec *rows, const Vu0Vec *positions, const Vu0Vec *axes, Vu0Vec point)
{
    Vu0Vec directions[4];
    int light;

    for (light = 0; light < 4; light++) {
        directions[light] = vu0m_subv(positions[light], point, 3);
        directions[light] = vu0m_scalev(vu0m_scalev(directions[light], positions[light].f[3], 3),
                                        vu0m_div(1.0f, vu0m_dot3v(directions[light], directions[light])), 3);
    }
    opMdLightRows(rows, directions, axes);
}

/* colour that the four lights with these directions give a normal */
static inline Vu0Vec opMdShade(const Vu0Vec *colors, const Vu0Vec *directions, Vu0Vec normal)
{
    Vu0Vec strength = vu0m_clampv(vu0m_xform(directions, normal.f[0], normal.f[1], normal.f[2], 1.0f), 0.0f, VU0_FLT_MAX, 4);

    return vu0m_clampv(vu0m_xform(colors, strength.f[0], strength.f[1], strength.f[2], strength.f[3]), 0.0f, VU0_FLT_MAX, 4);
}

static inline void opMdLoadAxes(Vu0Vec *axes, const void *matrix)
{
    int axis;

    for (axis = 0; axis < 3; axis++) {
        axes[axis] = vu0m_normalizev(vu0m_load((const Vu0Vec *)matrix + axis));
    }
}

static inline void opMdLight4Matrix(void *output, const void *input, const void *axes, float sign)
{
    Vu0Vec unitAxes[3], directions[4];
    int light;

    vu0m_load4(directions, input);
    for (light = 0; light < 4; light++) {
        directions[light] = vu0m_normalizev(vu0m_scalev(directions[light], sign, 3));
        directions[light] = vu0m_scalev(directions[light], directions[light].f[3], 3);
    }
    opMdLoadAxes(unitAxes, axes);
    opMdLightRows(output, directions, unitAxes);
}
#define OP_MD_LIGHT4_MATRIX(output, input, axes) \
    do { Vu0Vec rows_[4]; opMdLight4Matrix(rows_, input, axes, -1.0f); __builtin_memcpy(output, rows_, sizeof(rows_)); } while (0)
#define OP_MD_LIGHT4_MATRIX_NONEG(output, input, axes) \
    do { Vu0Vec rows_[4]; opMdLight4Matrix(rows_, input, axes, 1.0f); __builtin_memcpy(output, rows_, sizeof(rows_)); } while (0)

static inline void OP_MD_LIGHT_NORMALS_FFX(const OmdH *omd, const OpMdDrawReq *request, const ModelRenderScratch *scratch,
                                           const u8 *lightWork)
{
    Vu0Vec colors[4], directions[4], sceneColors[4], sceneDirections[4];
    const Vu0Vec *normals = (const Vu0Vec *)EE_GET(struct Vec4 *,request->geometry.normals);
    Vu0Vec *normalRows = (Vu0Vec *)EE_GET(u8 *,scratch->normals);
    float level = request->baseLevel * LIGHT_LEVEL_UNIT;
    int i;

    vu0m_load4(colors, EE_GET(struct Vec4 *, request->lightColors));
    vu0m_load4(directions, lightWork + LIGHT_WORK_REQUEST_DIRECTIONS);
    vu0m_load4(sceneColors, lightWork + LIGHT_WORK_SCENE_COLORS);
    vu0m_load4(sceneDirections, lightWork + LIGHT_WORK_SCENE_DIRECTIONS);
    for (i = 0; i < (u16)omd->nc; i++) {
        Vu0Vec normal = vu0m_scalev(vu0m_load(&normals[i]), -1.0f, 3);
        Vu0Vec light = vu0m_scalev(opMdShade(colors, directions, normal), level, 4);

        vu0m_store(&normalRows[i], vu0m_addv(light, vu0m_scalev(opMdShade(sceneColors, sceneDirections, normal), level, 4), 4));
    }
}

#define OP_MD_KEEP_FOG(fogParam, scratch) ((void)(fogParam))
#define OP_MD_KEEP_FOG_FADE(fogParam, scratch) ((void)(fogParam))

/* Fog value of a vertex */
static inline float opMdFog(const OpFogCurve *curve, float depth)
{
    float fog = depth * curve->slope + curve->max;

    fog = fog < curve->max ? fog : curve->max;
    return fog > curve->min ? fog : curve->min;
}

static inline void OP_MD_POINT_LIGHT_FFX_FOG(const OmdH *omd, const OpMdDrawReq *request, const ModelRenderScratch *scratch,
                                             const u8 *lightWork, const u8 *vertexNormals)
{
    const OpFogCurve *curve = &g_OpFogParam.fog;
    const Vu0Vec *points = (const Vu0Vec *)EE_GET(struct Vec4 *,request->geometry.points), *normals = (const Vu0Vec *)EE_GET(struct Vec4 *,request->geometry.normals);
    struct { Vu0Vec pos; float unused[3]; s32 fog; } *vertex = (void *)EE_GET(u8 *,scratch->vertices);
    Vu0Vec *normalRows = (Vu0Vec *)EE_GET(u8 *,scratch->normals);
    const u16 *list = (const u16 *)vertexNormals;
    Vu0Vec projection[4], colors[4], positions[4], local[4], sceneColors[4], sceneDirections[4], axes[3];
    float baseLevel = request->baseLevel * LIGHT_LEVEL_UNIT, lightLevel = request->lightLevel * LIGHT_LEVEL_UNIT;
    int i, normalCount;

    vu0m_load4(projection, EE_GET(void *, request->matrix));
    vu0m_load4(colors, EE_GET(struct Vec4 *, request->lightColors));
    vu0m_load4(positions, EE_GET(struct Vec4 *, request->lightPositions));
    vu0m_load4(local, EE_GET(void *, request->localMatrix));
    vu0m_load4(sceneColors, lightWork + LIGHT_WORK_SCENE_COLORS);
    vu0m_load4(sceneDirections, lightWork + LIGHT_WORK_SCENE_DIRECTIONS);
    opMdLoadAxes(axes, EE_GET(void *, request->localMatrix));
    for (i = 0; i < (u16)omd->vc; i++, vertex++) {
        Vu0Vec directions[4], point;
        float inverseW;

        vu0m_apply(&point, local, &points[i]);
        opMdPointLightRows(directions, positions, axes, point);
        directions[3] = sceneDirections[3];  /* as in the original; it is zero */
        vu0m_apply(&point, projection, &points[i]);
        inverseW = vu0m_div(1.0f, point.f[3]);
        vertex->fog = vu0m_ftoi((FOG_VALUE_MAX - (FOG_VALUE_MAX - opMdFog(curve, point.f[3])) * baseLevel) * 16.0f /* 28.4 */);
        point = vu0m_scalev(point, inverseW, 3);
        point.f[3] = inverseW;
        vertex->pos = point;
        for (normalCount = *list++; normalCount > 0; normalCount--) {
            int index = *list++;
            Vu0Vec normal = vu0m_load(&normals[index]);
            Vu0Vec light = vu0m_scalev(opMdShade(colors, directions, normal), lightLevel, 4);

            normal = vu0m_scalev(normal, -1.0f, 3);
            vu0m_store(&normalRows[index],
                       vu0m_addv(light, vu0m_scalev(opMdShade(sceneColors, sceneDirections, normal), baseLevel, 4), 4));
        }
    }
}

#define OP_MD_POINT_LIGHT_LOAD(request) \
    (vu0m_load4(&vu0_regs.vf[16], EE_GET(void *, (request)->matrix)), vu0m_load4(&vu0_regs.vf[20], EE_GET(struct Vec4 *, (request)->lightColors)), \
     vu0m_load4(&vu0_regs.vf[24], EE_GET(struct Vec4 *, (request)->lightPositions)), vu0m_load4(&vu0_regs.vf[28], EE_GET(void *, (request)->localMatrix)))

/* (values[0], values[1], values[2]) / 2^fraction, w = 1 / 2^fraction */
static inline Vu0Vec opMdPackedVector(const s16 *values, int fraction)
{
    float unit = 1.0f / (float)(1 << fraction);

    return vu0m_vec(values[0] * unit, values[1] * unit, values[2] * unit, unit);
}

static inline Vu0Vec opMdPointLightVertex(const OpMdDrawReq *request, const Vu0Vec *axes, Vu0Vec point, Vu0Vec normal,
                                          Vu0Vec *outPos, Vu0Vec *outNormal)
{
    const Vu0Vec *projection = &vu0_regs.vf[16], *colors = &vu0_regs.vf[20];
    const Vu0Vec *positions = &vu0_regs.vf[24], *local = &vu0_regs.vf[28];
    float baseLevel = request->baseLevel * LIGHT_LEVEL_UNIT, lightLevel = request->lightLevel * LIGHT_LEVEL_UNIT;
    Vu0Vec directions[4], world, projected;
    float inverseW;
    int channel;

    vu0m_apply(&world, local, &point);
    opMdPointLightRows(directions, positions, axes, world);
    vu0m_apply(&projected, projection, &point);
    inverseW = vu0m_div(1.0f, projected.f[3]);
    projected = vu0m_scalev(projected, inverseW, 3);
    projected.f[3] = inverseW;
    vu0m_store(outPos, projected);
    normal = vu0m_scalev(opMdShade(colors, directions, normal), lightLevel, 4);
    for (channel = 0; channel < 4; channel++) {
        normal.f[channel] += baseLevel;
    }
    vu0m_store(outNormal, normal);
    return world;
}

static inline void opMdPointLight(const OmdH *omd, const OpMdDrawReq *request, const ModelRenderScratch *scratch, int packed)
{
    const Vu0Vec *local = &vu0_regs.vf[28];
    const u8 *points = (const u8 *)EE_GET(struct T6_LtPt *,request->geometry.points), *normals = EE_GET(void *, request->geometry.normals);
    Vu0Vec *vertexRows = (Vu0Vec *)EE_GET(u8 *,scratch->vertices), *normalRows = (Vu0Vec *)EE_GET(u8 *,scratch->normals);
    Vu0Vec axes[3];
    int i;

    opMdLoadAxes(axes, local);
    for (i = 0; i < (u16)omd->vc; i++) {
        Vu0Vec point, normal;

        if (packed) {
            point = opMdPackedVector((const s16 *)points + i * 3, 0);
            normal = opMdPackedVector((const s16 *)normals + i * 3, 12);
            /* the fourth row is zero, so the w of the normal does not matter */
        } else {
            point = vu0m_load((const Vu0Vec *)points + i);
            normal = vu0m_load((const Vu0Vec *)normals + i);
        }
        opMdPointLightVertex(request, axes, point, normal, &vertexRows[i], &normalRows[i]);
    }
}
#define OP_MD_POINT_LIGHT_S16(omd, request, scratch) opMdPointLight(omd, request, scratch, 1)
#define OP_MD_POINT_LIGHT_FLOAT(omd, request, scratch) opMdPointLight(omd, request, scratch, 0)

static inline void OP_MD_REFLECT_UV(const OmdH *omd, const OpMdDrawReq *request, void *uv, s32 width, s32 height)
{
    const Vu0Vec *points = (const Vu0Vec *)EE_GET(struct Vec4 *,request->geometry.points), *normals = (const Vu0Vec *)EE_GET(struct Vec4 *,request->geometry.normals);
    const u16 *list = omd->vna != 0 ? (const u16 *)((const u8 *)omd + omd->vna + 0x10) : 0;
    Vu0Vec *rows = uv;
    Vu0Vec axes[4], positionAxes[4];
    int i, normalCount, nextNormal = 0;

    vu0m_load4(axes, uv);
    vu0m_load4(positionAxes, rows + 4);
    axes[3] = positionAxes[3] = vu0m_vec(0.0f, 0.0f, 0.0f, 1.0f);
    for (i = 0; i < (u16)omd->vc; i++) {
        Vu0Vec point;
        s32 u, v;

        vu0m_apply(&point, positionAxes, &points[i]);
        u = vu0m_ftoi(point.f[0]) % width * (UV_ONE / width);
        v = vu0m_ftoi(point.f[1]) % height * (UV_ONE / height);
        for (normalCount = list != 0 ? *list++ : 1; normalCount > 0; normalCount--) {
            int index = list != 0 ? *list++ : nextNormal++;

            vu0m_apply_point(&point, axes, &normals[index]);
            point.f[0] = (point.f[0] + 3.0f) * 0.5f;
            point.f[1] = (point.f[1] + 3.0f) * 0.5f;
            point = vu0m_ftoiv(point, UV_FRACTION, 4);
            point.i[0] += u;
            point.i[1] += v;
            point.i[2] += u >> 31;  /* the original adds all four words, here the signs of u and v; only u and v are read later */
            point.i[3] += v >> 31;
            vu0m_store(&rows[index], point);
        }
    }
}


#endif
