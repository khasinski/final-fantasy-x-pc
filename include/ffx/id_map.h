#ifndef FFX_ID_MAP_H
#define FFX_ID_MAP_H

#include "ffx/types.h"

typedef struct GuideVtx {
    s16 x, y, z, pad6;
} GuideVtx;

typedef struct GuideTri {
    s16 v[3];
    s16 neighbor[3]; /* edges 01, 12, 20. A boundary has no neighbor (-1). */
    u32 surface;     /* low 7 bits select the surface, bits 17..31 hold RGB555 */
} GuideTri;

typedef struct GuideGrp {
    u8 pad0[8];
    s16 ntri;
    u8 padA[2];
    u32 tri; /* GuideTri[ntri] */
} GuideGrp;

/* The loader relocates the addresses of the vertex, group and triangle arrays in place, read them with DISC_PTR. */
typedef struct GuideSrc {
    u32 base;
    s16 version;
    s16 ngrp;
    u8 pad8[2];
    s16 nvtx;
    float scale;
    u8 pad10[8];
    u32 vtx; /* GuideVtx[nvtx] */
    u32 grp; /* GuideGrp[ngrp] */
} GuideSrc;

static inline int Sg_IdCanLand(s32 y, float positionY, GuideVtx *const vertices[3])
{
    /* Y increases downwards. Scaling a scripted landing back into collision
     * space can put it one float below a flat floor (Omega Ruins lift).
     * Keep the original integer cutoff for interpolated heights on slopes. */
    if (positionY <= (float)y) {
        return 1;
    }
    return vertices[0]->y == y && vertices[1]->y == y && vertices[2]->y == y &&
           positionY == __builtin_nextafterf((float)y, positionY);
}

/* Model a map-to-world division rounded toward zero locally. The product
 * of two binary32 values is exact in binary64, so we can detect a quotient
 * rounded away from zero without changing the host rounding mode. */
static inline float Sg_IdTruncatedPosition(float position, float scale)
{
    float map = position * scale;
    float world = map / scale;
    if (__builtin_fabs((double)world * scale) > __builtin_fabsf(map)) {
        return __builtin_nextafterf(world, 0.0f);
    }
    return world;
}

/* A newly placed actor has gone through one map conversion. Compare with
 * one extra conversion of the stationary actor to recover a direction only. */
static inline float Sg_IdOverlapDelta(float position, float scale)
{
    float first = Sg_IdTruncatedPosition(position, scale);
    return first - Sg_IdTruncatedPosition(first, scale);
}

#endif
