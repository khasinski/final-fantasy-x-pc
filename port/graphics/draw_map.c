/* Decode the mesh records stored in a PAL map. The material and the compressed
 * attributes live together in the file, including the optional animation stream. */
#include "draw.h"
#include "map_geometry.h"
#include "map_extra.h"
#include "ffx/host_hooks.h"
#include "ffx/types_save.h"
#include "interp.h"
#include "../platform/platform.h"
#include <math.h>
#include <stdlib.h>

/* Optional camera matrix smoother with automatic cut detection (disabled by default). */
static void smoothCameraMatrix(F4 out[4], const F4 in[4])
{
    static F4 prev[4];
    static F4 frameRawIn[4];
    static int valid;
    static unsigned int lastFrame;

    if (!ffxOptions.cameraSmooth) {
        memcpy(out, in, sizeof(F4) * 4);
        valid = 0;
        return;
    }
    /* Never smooth skybox/origin-locked layers (zero translation); pass them through untouched. */
    float transMag2 = in[3][0] * in[3][0] + in[3][1] * in[3][1] + in[3][2] * in[3][2];
    if (transMag2 < 1e-3f) {
        memcpy(out, in, sizeof(F4) * 4);
        return;
    }
    /* If another map node in the SAME frame uses a different camera matrix (e.g. parallax
     * background vs foreground terrain), pass it through untouched instead of overwriting it
     * with the first node's camera! */
    if (valid && ffxFrameCount == lastFrame) {
        float sameDiff = 0.0f;
        for (int col = 0; col < 4; col++) {
            for (int row = 0; row < 3; row++) {
                float d = in[col][row] - frameRawIn[col][row];
                sameDiff += d * d;
            }
        }
        if (sameDiff > 1e-4f) {
            memcpy(out, in, sizeof(F4) * 4);
            return;
        }
        memcpy(out, prev, sizeof(F4) * 4);
        return;
    }
    if (!valid) {
        memcpy(prev, in, sizeof(F4) * 4);
        memcpy(frameRawIn, in, sizeof(F4) * 4);
        memcpy(out, in, sizeof(F4) * 4);
        lastFrame = ffxFrameCount;
        valid = 1;
        return;
    }
    /* Detect camera cuts or fast pans via rotation/translation delta so cuts snap immediately
     * and terrain never desyncs from characters or CPU frustum culling. */
    float rotDiff = 0.0f, transDiff = 0.0f;
    for (int col = 0; col < 3; col++) {
        for (int row = 0; row < 3; row++) {
            float d = in[col][row] - prev[col][row];
            rotDiff += d * d;
        }
    }
    for (int row = 0; row < 3; row++) {
        float d = in[3][row] - prev[3][row];
        transDiff += d * d;
    }
    memcpy(frameRawIn, in, sizeof(F4) * 4);
    lastFrame = ffxFrameCount;
    if (rotDiff > 0.01f || transDiff > 16.0f) {
        memcpy(prev, in, sizeof(F4) * 4);
        memcpy(out, in, sizeof(F4) * 4);
        return;
    }
    const float alpha = 0.75f;
    for (int col = 0; col < 4; col++) {
        for (int row = 0; row < 4; row++) {
            prev[col][row] = prev[col][row] + (in[col][row] - prev[col][row]) * alpha;
        }
    }
    memcpy(out, prev, sizeof(F4) * 4);
}

SaveData *TkGetSaveEventAddress(void);

enum { MAX_VERTICES = 3 * 28 };
typedef struct MapGroup {
    u32 header[10][4];
    F4 streams[4 * MAX_VERTICES];
} MapGroup;

static F4 vector(const void *data)
{
    F4 v;

    memcpy(&v, data, sizeof(v));
    return v;
}

static void submitGroup(const MapGroup *group, const MapMatrices *matrices, const MapPass *pass)
{
    const u32 (*h)[4] = group->header;
    u32 count = h[0][0] & 0xFFFF, animation = h[1][0] & 0xFFFF;
    u32 vertices = count * 3;
    MapVertex surface[MAX_VERTICES];
    MapMesh mesh = { count, animation, group->streams, group->streams + vertices, group->streams + 2 * vertices };

    if (!frontModule()) {
        return;
    }
    /* The first group can change the material. The following groups may reuse it. */
    if (h[2][0] & 0x7FFF) {
        gifWrite(GIF_PATH2, h + 2, 5);
    }
    mapProject(matrices, pass, &mesh, surface);
    gsDrawSurface(h[8][1] >> 15 & 0x7FF, surface, vertices, 1);
    geometryStats.triangles += count;
    if (((I4)pass->animation)[0] & 0xFFFF) {
        for (u32 first = 0; first < vertices; first += 3) {
            MapVertex polygon[MAP_POLYGON];
            int culled = 0;
            int n = mapClip(matrices, pass, &mesh, first, surface + first, polygon, &culled);

            if (n < 0) {
                ffxFatal("map polygon overflow");
            }
            if (n) {
                u32 primitive = h[9][1] >> 15 & 0x7FF;

                if (culled) {
                    gsWriteRegister(0, primitive);
                } else {
                    gsDrawSurface(primitive, polygon, n, 1);
                }
                geometryStats.clipped++;
            }
        }
    }
}

static const u32 *take(const u32 **cursor, const u32 *end, u32 words)
{
    const u32 *p = *cursor;

    if (end - p < words) {
        ffxFatal("truncated map node, expected %u more words", words);
    }
    *cursor += words;
    return p;
}

/* ---- Static 3D Map Node Cache (for native GPU 3D batching in hw_gpu) ----
 * Caches decoded local-space vertices + material headers per static map VIF buffer so
 * repeated frames skip VIF parsing, mapProject(), mapClip(), and gsDrawSurface() entirely. */

enum { MAP_NODE_CACHE_SIZE = 2048, MAP_NODE_CACHE_MASK = MAP_NODE_CACHE_SIZE - 1 };

typedef struct CachedMapCmd {
    u8 isGif;
    u8 hasMat;
    u8 environment;
    u8 colorAnim;
    u32 gifQwc;
    const void *gifPtr;
    u32 matHdr[5][4];
    u32 prim;
    u32 cull;
    u32 firstVert;
    u32 vertCount;
    u64 meshKey;
} CachedMapCmd;

typedef struct CachedMapNode {
    const void *data;
    u32 bytes;
    u64 contentHash;
    u8 valid;
    u8 cacheable;
    u8 hasEnv;
    CachedMapCmd *cmds;
    u32 cmdCount;
    HwMapVertex *verts;
    u32 vertCount;
} CachedMapNode;

static CachedMapNode s_MapNodeCache[MAP_NODE_CACHE_SIZE];

static u64 hashMapNode(const void *data, u32 bytes)
{
    const u32 *w = (const u32 *)data;
    u32 n = bytes / 4;
    u64 h = 14695981039346656037ull ^ (u64)bytes;

    if (n > 0) {
        u32 step = n > 16 ? n / 16 : 1;
        for (u32 i = 0; i < n; i += step) {
            h ^= w[i];
            h *= 10995981039346656037ull;
        }
        h ^= w[n - 1];
        h *= 1099511628211ull;
    }
    return h;
}

static CachedMapNode *buildCachedMapNode(CachedMapNode *slot, const void *data, u32 bytes, u64 contentHash)
{
    const u32 *p = data, *end = p + bytes / 4;
    MapGroup group;
    I4 row = { -1, -1, 0x1000, 0x3F800000 };
    u32 vertices = 0, attributes = 0, mask = 0;
    u32 cull = 0xA000;
    int ready = 0;
    u8 environment = 0;
    u8 hasEnv = 0;
    CachedMapCmd *cmds = NULL;
    u32 cmdCount = 0, cmdRoom = 0;
    HwMapVertex *verts = NULL;
    u32 vertCount = 0, vertRoom = 0;
    int cacheable = 1;

    free(slot->cmds);
    free(slot->verts);
    memset(slot, 0, sizeof(*slot));
    slot->data = data;
    slot->bytes = bytes;
    slot->contentHash = contentHash;
    slot->valid = 1;

    while (p < end) {
        u32 code = *p++, kind = code >> 24 & 0x7F;
        u32 n = code >> 16 & 255, offset = code & 0x3FF;

        switch (kind) {
        case 0x00: case 0x01: case 0x05: case 0x10: case 0x11:
            break;
        case 0x14:
            if (offset != 0 && offset != 2) {
                cacheable = 0;
                goto done;
            }
            environment = (offset == 2) ? 1 : 0;
            if (environment) {
                hasEnv = 1;
            }
            ready = 1;
            break;
        case 0x17: {
            if (!ready || !vertices) {
                cacheable = 0;
                goto done;
            }
            u32 animation = group.header[1][0] & 0xFFFF;
            u32 expectedAttr = (animation == 4) ? 15u : 7u;
            if ((animation != 0 && animation != 4) || (attributes & expectedAttr) != expectedAttr) {
                cacheable = 0;
                goto done;
            }
            if (vertCount + vertices > vertRoom) {
                vertRoom = vertRoom ? vertRoom * 2 : 256;
                while (vertRoom < vertCount + vertices) vertRoom *= 2;
                HwMapVertex *nv = realloc(verts, (size_t)vertRoom * sizeof(*verts));
                if (!nv) { cacheable = 0; goto done; }
                verts = nv;
            }
            u8 hasMat = (group.header[2][0] & 0x7FFF) != 0;
            u32 prim = (group.header[8][1] >> 15) & 0x7FF;
            u8 colorAnim = (animation == 4) ? 1 : 0;
            /* Unpack streams: [0..vertices) = colour, [vertices..2*vertices) = texture (st), [2*vertices..3*vertices) = position, [3*vertices..4*vertices) = next colour (anim==4) */
            const F4 *colS = group.streams;
            const F4 *stS = group.streams + vertices;
            const F4 *posS = group.streams + 2 * vertices;
            const F4 *col2S = colorAnim ? (group.streams + 3 * vertices) : colS;
            for (u32 i = 0; i < vertices; i++) {
                HwMapVertex *dst = &verts[vertCount + i];
                I4 colI = (I4)colS[i];
                I4 col2I = (I4)col2S[i];
                dst->x = posS[i][0];
                dst->y = posS[i][1];
                dst->z = posS[i][2];
                if (environment) {
                    dst->u = stS[i][0];
                    dst->v = stS[i][1];
                    dst->w = stS[i][2];
                } else {
                    I4 stI = (I4)stS[i];
                    dst->u = (float)stI[0] * (1.0f / 4096.0f);
                    dst->v = (float)stI[1] * (1.0f / 4096.0f);
                    dst->w = 0.0f;
                }
                u32 r = (u32)(colI[0] < 0 ? 0 : colI[0] > 255 ? 255 : colI[0]);
                u32 g = (u32)(colI[1] < 0 ? 0 : colI[1] > 255 ? 255 : colI[1]);
                u32 b = (u32)(colI[2] < 0 ? 0 : colI[2] > 255 ? 255 : colI[2]);
                u32 a = (u32)(colI[3] < 0 ? 0 : colI[3] > 255 ? 255 : colI[3]);
                dst->rgba = r | (g << 8) | (b << 16) | (a << 24);
                u32 r2 = (u32)(col2I[0] < 0 ? 0 : col2I[0] > 255 ? 255 : col2I[0]);
                u32 g2 = (u32)(col2I[1] < 0 ? 0 : col2I[1] > 255 ? 255 : col2I[1]);
                u32 b2 = (u32)(col2I[2] < 0 ? 0 : col2I[2] > 255 ? 255 : col2I[2]);
                u32 a2 = (u32)(col2I[3] < 0 ? 0 : col2I[3] > 255 ? 255 : col2I[3]);
                dst->rgba2 = r2 | (g2 << 8) | (b2 << 16) | (a2 << 24);
            }
            /* Merge consecutive VU1 28-triangle chunks that share material, prim, cull, env, and colorAnim into ONE GPU batch! */
            if (!hasMat && cmdCount > 0 && !cmds[cmdCount - 1].isGif &&
                cmds[cmdCount - 1].prim == prim && cmds[cmdCount - 1].cull == cull &&
                cmds[cmdCount - 1].environment == environment && cmds[cmdCount - 1].colorAnim == colorAnim) {
                cmds[cmdCount - 1].vertCount += vertices;
            } else {
                if (cmdCount == cmdRoom) {
                    cmdRoom = cmdRoom ? cmdRoom * 2 : 16;
                    CachedMapCmd *nc = realloc(cmds, (size_t)cmdRoom * sizeof(*cmds));
                    if (!nc) { cacheable = 0; goto done; }
                    cmds = nc;
                }
                CachedMapCmd *cg = &cmds[cmdCount];
                memset(cg, 0, sizeof(*cg));
                cg->isGif = 0;
                cg->hasMat = hasMat;
                cg->environment = environment;
                cg->colorAnim = colorAnim;
                if (hasMat) {
                    memcpy(cg->matHdr, group.header + 2, sizeof(cg->matHdr));
                }
                cg->prim = prim;
                cg->cull = cull;
                cg->firstVert = vertCount;
                cg->vertCount = vertices;
                cg->meshKey = contentHash ^ ((u64)(uintptr_t)data * 0x9E3779B97F4A7C15ull) ^ ((u64)cmdCount * 0xBF58476D1CE4E5B9ull);
                cmdCount++;
            }
            vertCount += vertices;
            vertices = attributes = 0;
            break;
        }
        case 0x20:
            if (end - p < 1) { cacheable = 0; goto done; }
            mask = *p++;
            break;
        case 0x30:
            if (end - p < 4) { cacheable = 0; goto done; }
            row = (I4)vector(p);
            p += 4;
            break;
        case 0x50: case 0x51: {
            u32 size = code & 0xFFFF;
            if ((u32)(end - p) < size * 4) { cacheable = 0; goto done; }
            if (cmdCount == cmdRoom) {
                cmdRoom = cmdRoom ? cmdRoom * 2 : 16;
                CachedMapCmd *nc = realloc(cmds, (size_t)cmdRoom * sizeof(*cmds));
                if (!nc) { cacheable = 0; goto done; }
                cmds = nc;
            }
            CachedMapCmd *cg = &cmds[cmdCount++];
            memset(cg, 0, sizeof(*cg));
            cg->isGif = 1;
            cg->gifPtr = p;
            cg->gifQwc = size;
            p += size * 4;
            break;
        }
        case 0x70:
            if (n != 1 || offset != 4 || end - p < 1) { cacheable = 0; goto done; }
            cull = (*p++) & 0xFFFF;
            break;
        case 0x6C:
            if (n != 10 || offset || end - p < 40) { cacheable = 0; goto done; }
            memcpy(group.header, p, sizeof(group.header));
            p += 40;
            vertices = (group.header[0][0] & 0xFFFF) * 3;
            if (!vertices || vertices > MAX_VERTICES || group.header[0][1] != 10) {
                cacheable = 0;
                goto done;
            }
            break;
        default: {
            if (!vertices || n != vertices || offset < 10 || (offset - 10) % n || offset - 10 >= 4 * n) {
                cacheable = 0;
                goto done;
            }
            attributes |= 1u << ((offset - 10) / n);
            F4 *out = group.streams + (offset - 10);
            if (kind == 0x6E) {
                if ((u32)(end - p) < n) { cacheable = 0; goto done; }
                const u8 *colour = (const u8 *)p;
                p += n;
                for (u32 i = 0; i < n; i++, colour += 4) {
                    out[i] = (F4)(I4){ colour[0], colour[1], colour[2], colour[3] };
                }
            } else if (kind == 0x75 && mask == 0x50) {
                if ((u32)(end - p) < n) { cacheable = 0; goto done; }
                const s16 *st = (const s16 *)p;
                p += n;
                for (u32 i = 0; i < n; i++, st += 2) {
                    out[i] = (F4)(I4){ st[0], st[1], row[2], row[3] };
                }
            } else if (kind == 0x78 && mask == 0x40) {
                if ((u32)(end - p) < n * 3) { cacheable = 0; goto done; }
                const s32 *xyz = (const s32 *)p;
                p += n * 3;
                for (u32 i = 0; i < n; i++, xyz += 3) {
                    out[i] = (F4)(I4){ xyz[0], xyz[1], xyz[2], row[3] };
                }
            } else {
                cacheable = 0;
                goto done;
            }
            break;
        }
        }
    }

done:
    if (!cacheable || !cmdCount || !vertCount) {
        free(cmds);
        free(verts);
        slot->cacheable = 0;
        return slot;
    }
    slot->cacheable = 1;
    slot->hasEnv = hasEnv;
    slot->cmds = cmds;
    slot->cmdCount = cmdCount;
    slot->verts = verts;
    slot->vertCount = vertCount;
    return slot;
}

static void drawNode(const void *data, u32 bytes, const DrawMap *map)
{
    /* Fast path for native GPU renderer (hw): cache static local-space map meshes and
     * transform/clip/fog them directly on the GPU without per-frame CPU projection. */
    if (frontModule() && frontModule()->drawStaticMap && !map->guardBandReject) {
        u64 h = hashMapNode(data, bytes);
        u32 idx = (u32)((uintptr_t)data >> 4 ^ h) & MAP_NODE_CACHE_MASK;
        CachedMapNode *node = &s_MapNodeCache[idx];
        if (!node->valid || node->data != data || node->bytes != bytes || node->contentHash != h) {
            node = buildCachedMapNode(node, data, bytes, h);
        }
        if (node->cacheable) {
            F4 cam[4];
            MapMatrices matrices;
            int adjustColour = (map->animation[1] & 0xFFFF) != 0;
            float fog2[2] = { map->fog[0], map->fog[1] };
            float tint4[4] = { 1.0f, 1.0f, 1.0f, 1.0f };
            float bias4[4] = { 0.0f, 0.0f, 0.0f, 0.0f };

            if (ffxOptions.interpolate) {
                ffxInterpRecordCamera(map->camera, ffxFrameCount);
            }
            smoothCameraMatrix(cam, (const F4 *)map->camera);
            mapMatrices(&matrices, (const F4 *)map->screen, cam, (const F4 *)map->local, map->model,
                        node->hasEnv ? (const F4 *)map->texture : NULL);
            if (adjustColour) {
                for (int j = 0; j < 4; j++) {
                    tint4[j] = map->tint[j];
                    bias4[j] = map->bias[j] * (1.0f / 255.0f);
                }
            }
            static const float kIdentTint[4] = { 1.0f, 1.0f, 1.0f, 1.0f };
            static const float kZeroBias[4] = { 0.0f, 0.0f, 0.0f, 0.0f };
            float animWeight = 0.0f;
            memcpy(&animWeight, &map->animation[3], sizeof(animWeight));
            for (u32 ci = 0; ci < node->cmdCount; ci++) {
                const CachedMapCmd *cg = &node->cmds[ci];
                if (cg->isGif) {
                    gifWrite(GIF_PATH2, cg->gifPtr, cg->gifQwc);
                    continue;
                }
                if (cg->hasMat) {
                    gifWrite(GIF_PATH2, cg->matHdr, 5);
                }
                if (!gsDrawStaticMap(cg->prim, cg->meshKey, node->verts + cg->firstVert, cg->vertCount,
                                     (const float *)matrices.screen,
                                     cg->environment ? (const float *)matrices.texture : NULL,
                                     fog2,
                                     cg->environment ? kIdentTint : tint4,
                                     cg->environment ? kZeroBias : bias4,
                                     cg->colorAnim ? animWeight : 0.0f,
                                     (cg->cull & 0x8000) != 0)) {
                    goto cpu_fallback;
                }
                geometryStats.triangles += cg->vertCount / 3;
            }
            return;
        }
    }

cpu_fallback:;
    const u32 *p = data, *end = p + bytes / 4;
    MapGroup group;
    MapMatrices matrices;
    MapPass pass = {
        .centre = vector(map->centre), .scale = vector(map->scale), .fog = vector(map->fog),
        .animation = vector(map->animation), .tint = vector(map->tint), .bias = vector(map->bias),
        .bounds = vector(map->bounds), .projection = (const F4 *)map->screen, .cull = 0xA000
    };
    I4 row = { -1, -1, 0x1000, 0x3F800000 };
    u32 vertices = 0, attributes = 0, mask = 0;
    int ready = 0;

    while (p < end) {
        u32 code = *p++, kind = code >> 24 & 0x7F;
        u32 n = code >> 16 & 255, offset = code & 0x3FF;

        switch (kind) {
        case 0x00: case 0x01: case 0x05: case 0x10: case 0x11:
            break;
        case 0x14: {
            F4 cam[4];

            if (offset != 0 && offset != 2) {
                ffxFatal("map transform %u", offset);
            }
            pass.environment = offset == 2;
            pass.adjustColour = !pass.environment && (map->animation[1] & 0xFFFF);
            if (ffxOptions.interpolate) {
                ffxInterpRecordCamera(map->camera, ffxFrameCount);
            }
            smoothCameraMatrix(cam, (const F4 *)map->camera);
            mapMatrices(&matrices, pass.projection, cam, (const F4 *)map->local,
                        map->model, pass.environment ? (const F4 *)map->texture : NULL);
            ready = 1;
            break;
        }
        case 0x17:
            if (!ready || !vertices) {
                ffxFatal("map group without transform or header");
            }
            u32 animation = group.header[1][0] & 0xFFFF;
            u32 expected = animation == 1 || animation == 3 || animation == 4 ? 15 : 7;

            if ((attributes & expected) != expected) {
                ffxFatal("incomplete map group, animation %u, streams %X", animation, attributes);
            }
            submitGroup(&group, &matrices, &pass);
            vertices = attributes = 0;
            break;
        case 0x20:
            mask = *take(&p, end, 1);
            break;
        case 0x30:
            row = (I4)vector(take(&p, end, 4));
            break;
        case 0x50: case 0x51: {
            u32 size = code & 0xFFFF;

            gifWrite(GIF_PATH2, take(&p, end, size * 4), size);
            break;
        }
        case 0x70:
            if (n != 1 || offset != 4) {
                ffxFatal("unknown map culling field %08X", code);
            }
            pass.cull = *take(&p, end, 1) & 0xFFFF;
            break;
        case 0x6C:
            if (n != 10 || offset) {
                ffxFatal("unknown map header %08X", code);
            }
            memcpy(group.header, take(&p, end, 40), sizeof(group.header));
            vertices = (group.header[0][0] & 0xFFFF) * 3;
            if (!vertices || vertices > MAX_VERTICES || group.header[0][1] != 10) {
                ffxFatal("map group of %u vertices, offset %u", vertices, group.header[0][1]);
            }
            break;
        default: {
            if (!vertices || n != vertices || offset < 10 || (offset - 10) % n || offset - 10 >= 4 * n) {
                ffxFatal("map attribute range %08X", code);
            }
            attributes |= 1u << ((offset - 10) / n);
            F4 *out = group.streams + (offset - 10);

            if (kind == 0x6E) {
                const u8 *colour = (const u8 *)take(&p, end, n);

                for (u32 i = 0; i < n; i++, colour += 4) {
                    out[i] = (F4)(I4){ colour[0], colour[1], colour[2], colour[3] };
                }
            } else if (kind == 0x75 && mask == 0x50) {
                const s16 *st = (const s16 *)take(&p, end, n);

                for (u32 i = 0; i < n; i++, st += 2) {
                    out[i] = (F4)(I4){ st[0], st[1], row[2], row[3] };
                }
            } else if (kind == 0x78 && mask == 0x40) {
                const s32 *xyz = (const s32 *)take(&p, end, n * 3);

                for (u32 i = 0; i < n; i++, xyz += 3) {
                    out[i] = (F4)(I4){ xyz[0], xyz[1], xyz[2], row[3] };
                }
            } else {
                ffxFatal("unknown map attribute %08X mask %08X", code, mask);
            }
        }
        }
    }
}

/* The node again, moved or turned, with its colours shaded. */
static void drawExtra(const void *data, u32 bytes, const DrawMap *map, const MapExtra *extra)
{
    const F4 *local = (const F4 *)map->local;
    DrawMap copy = *map;
    F4 move[4] = { { 1, 0, 0, 0 }, { 0, 1, 0, 0 }, { 0, 0, 1, 0 }, { extra->x, extra->y, extra->z, 1 } };
    F4 placed[4];
    int i, r;

    if (extra->turn) {      /* about the vertical line through x, z */
        move[0] = (F4){ 0, 0, -1, 0 };
        move[2] = (F4){ 1, 0, 0, 0 };
        move[3] = (F4){ extra->x - extra->z, extra->y, extra->z + extra->x, 1 };
    }
    for (i = 0; i < 4; i++) {
        for (r = 0; r < 4; r++) {
            placed[i][r] = local[0][r] * move[i][0] + local[1][r] * move[i][1] + local[2][r] * move[i][2] + local[3][r] * move[i][3];
        }
    }
    copy.local = (const float (*)[4])placed;
    if (extra->shade != 1.0f) {
        int adjusted = copy.animation[1] & 0xFFFF;

        for (i = 0; i < 3; i++) {
            copy.tint[i] = (adjusted ? copy.tint[i] : 1.0f) * extra->shade;
            copy.bias[i] = adjusted ? copy.bias[i] * extra->shade : 0.0f;
        }
        if (!adjusted) {
            copy.tint[3] = 1.0f;
            copy.bias[3] = 0.0f;
        }
        copy.animation[1] = 1;
    }
    drawNode(data, bytes, &copy);
}

/* The camera in the units of the map, for a local transform that only scales. */
static void eyeOfMap(const DrawMap *map, float eye[3])
{
    int j;

    for (j = 0; j < 3; j++) {
        eye[j] = -(map->camera[3][0] * map->camera[j][0] + map->camera[3][1] * map->camera[j][1] +
                   map->camera[3][2] * map->camera[j][2]) / map->local[j][j];
    }
}

void drawMapMesh(const void *data, u32 bytes, const DrawMap *map)
{
    const SaveData *save;
    const MapExtra *extra;
    size_t count, i;
    u64 hash;
    float eye[3];

    if (ffxWide >= 1.0f) {
        drawNode(data, bytes, map);
        return;
    }
    hash = hashMapNode(data, bytes);
    eyeOfMap(map, eye);
    if (mapCut(hash, eye)) {
        return;
    }
    drawNode(data, bytes, map);
    save = TkGetSaveEventAddress();
    if (!save) {
        return;
    }
    extra = mapExtras(save->location.map, &count);
    for (i = 0; i < count; i++) {
        if (extra[i].node == hash) {
            drawExtra(data, bytes, map, &extra[i]);
        }
    }
}
