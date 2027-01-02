/* The renderer "gs": the GS on the GPU, with compute shaders. See "The GPU renderer" in docs/RENDERER.md.
 *
 * The 4 MB of local memory are one buffer on the GPU, in the GS's own order of pixels. With a higher internal resolution the
 * buffer has gsScale * gsScale copies: each holds another sample of every pixel. The first one is what the PS2 would have.
 * Work is a list of steps that alternate:
 * blocks that the program sent, then primitives. A step may not read what the same step writes; whatever would do that begins a
 * new one. The steps are recorded in main memory and submitted at once, at a vertical blank or when somebody wants to read. */
#include "sdl.h"
#include "../graphics/gs.h"
#include "../graphics/texture.h"
#include "../graphics/interp.h"
#include "../graphics/shaders/generated/bloom_blur.hlsl.h"
#include "../graphics/shaders/generated/bloom_blur.msl.h"
#include "../graphics/shaders/generated/bloom_blur.spv.h"
#include "../graphics/shaders/generated/bloom_down.hlsl.h"
#include "../graphics/shaders/generated/bloom_down.msl.h"
#include "../graphics/shaders/generated/bloom_down.spv.h"
#include "../graphics/shaders/generated/display.hlsl.h"
#include "../graphics/shaders/generated/display.msl.h"
#include "../graphics/shaders/generated/display.spv.h"
#include "../graphics/shaders/generated/fullscreen.hlsl.h"
#include "../graphics/shaders/generated/fullscreen.msl.h"
#include "../graphics/shaders/generated/fullscreen.spv.h"
#include "../graphics/shaders/generated/interp.hlsl.h"
#include "../graphics/shaders/generated/interp.msl.h"
#include "../graphics/shaders/generated/interp.spv.h"
#include "../graphics/shaders/generated/post.hlsl.h"
#include "../graphics/shaders/generated/post.msl.h"
#include "../graphics/shaders/generated/post.spv.h"
#include "../graphics/shaders/generated/present.hlsl.h"
#include "../graphics/shaders/generated/present.msl.h"
#include "../graphics/shaders/generated/present.spv.h"
#include "../graphics/shaders/generated/raster.hlsl.h"
#include "../graphics/shaders/generated/raster.msl.h"
#include "../graphics/shaders/generated/raster.spv.h"
#include "../graphics/shaders/generated/upload.hlsl.h"
#include "../graphics/shaders/generated/upload.msl.h"
#include "../graphics/shaders/generated/upload.spv.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

enum { TILE_W = 16, TILE_H = 8, MEMORY_BYTES = GS_WORDS * 4, PAGE_BYTES = 8192, ENOUGH_STEPS = 512 };

static SDL_GPUDevice *s_Device;
static char s_Error[256];

/* ---- arrays that grow, and their copies on the GPU ---- */

typedef struct Array {
    u8 *data;
    u32 size, room;                       /* bytes */
    SDL_GPUBuffer *buffer;
    u32 bufferSize, sent;                 /* retain an uploaded prefix across submissions */
} Array;
enum { STATES, PALETTES, PRIMS, TILES, ENTRIES, BLOCKS, WORDS, ARRAYS };
static Array s_Arrays[ARRAYS];
/* Images and their palette tables are immutable once submitted. Append to
 * the same GPU buffer until it fills. Start over only between submissions. */
enum { IMAGE_BUFFER_BYTES = 32 * 1024 * 1024, HD_IMAGE_BUFFER_BYTES = 256 * 1024 * 1024 };
static struct {
    u64 serial;
    u32 offset;
    u32 hdOffset;
} s_Images[2048];

static void *append(int which, u32 bytes)
{
    Array *a = &s_Arrays[which];
    void *p;

    if (a->size + bytes > a->room) {
        a->room = (a->size + bytes) * 2;
        a->data = realloc(a->data, a->room);
        if (!a->data) {
            ffxFatal("out of memory");
        }
    }
    p = a->data + a->size;
    a->size += bytes;
    return p;
}

/* ---- steps ---- */

/* Pages, separately for the lower 24 bits of the words and the top byte: textures share pages with 24-bit buffers */
typedef struct Touched {
    GsPages low, high;
} Touched;

typedef struct Target {
    u32 fbp, fbw, fpsm, zbp, zpsm, writesZ;
} Target;

typedef struct GpuStep {
    u32 firstBlock, blocks;
    u32 firstTile, tiles;
    u32 feedback;
    Target target;
    GsPages copied;                       /* pages for the snapshot */
} GpuStep;

static GpuStep *s_Steps;
static u32 s_StepCount, s_StepRoom;
static Touched s_Reads, s_Writes;         /* by the primitives of the last step */
static u32 s_FirstPrim;                   /* primitives of the last step that have no tiles yet */
static u32 s_BlockAt[GS_BLOCKS];          /* 1 + index in the last step's blocks */
static GsPages s_Pending;                 /* uploads held on the host */
static GsPages s_Drawn;                   /* newer on the GPU than in gsMemory */
static GsPages s_Upper;                   /* drawn to in the high byte */
static GsPages s_Fine;                    /* drawn to: the copies differ */
static int s_Copies, s_PictureScale;

static SDL_GPUBuffer *s_Memory, *s_Snapshot;
static SDL_GPUTransferBuffer *s_Upload, *s_Download;
static u32 s_UploadSize;
static SDL_GPUComputePipeline *s_Raster, *s_BlockWriter, *s_Display;
static SDL_GPUGraphicsPipeline *s_Present, *s_BloomDown, *s_BloomBlur, *s_PostPipeline, *s_InterpPipeline;
static SDL_GPUSampler *s_LinearSampler;
static SDL_GPUTexture *s_Picture, *s_PostTex, *s_BloomA, *s_BloomB;
static SDL_GPUTexture *s_PrevFrame, *s_CurrFrame, *s_InterpOut;
static SDL_GPUTextureFormat s_BloomFormat;
static int s_BloomWidth, s_BloomHeight, s_PostScale, s_InterpScale, s_InterpValid, s_LastActW, s_LastActH;
static unsigned s_PostFrameId;
static u32 s_PostKey;
static int s_PostActW, s_PostActH;
static SDL_GPUTexture *s_PostSrc;
static u32 s_PostFrame, s_LastInterpFrame;
static SDL_GPUFence *s_Fences[2];
static int s_Open;
static struct {
    unsigned long long submits, steps, feedback, reads, tiles, entries, images, bindings, hdImages, hdBindings, deferred, restored;
} s_Stats;

static int meet(const Touched *a, const Touched *b)
{
    return gsPagesMeet(&a->low, &b->low) || gsPagesMeet(&a->high, &b->high);
}

static void addPages(GsPages *to, const GsPages *from)
{
    int i;

    for (i = 0; i < GS_PAGES / 64; i++) {
        to->bits[i] |= from->bits[i];
    }
}

static void addTouched(Touched *to, const GsPages *pages, u32 bits)
{
    if (bits & 0x00FFFFFF) {
        addPages(&to->low, pages);
    }
    if (bits & 0xFF000000u) {
        addPages(&to->high, pages);
    }
}

static GpuStep *lastStep(void)
{
    return &s_Steps[s_StepCount - 1];
}

static void makeTiles(void);

static GpuStep *newStep(void)
{
    GpuStep *s;

    if (s_StepCount) {
        makeTiles();
        s = lastStep();
        memset(s_BlockAt, 0, s->blocks ? sizeof(s_BlockAt) : 0);
    }
    if (s_StepCount == s_StepRoom) {
        s_StepRoom = s_StepRoom ? s_StepRoom * 2 : 256;
        s_Steps = realloc(s_Steps, s_StepRoom * sizeof(*s_Steps));
        if (!s_Steps) {
            ffxFatal("out of memory");
        }
    }
    s = &s_Steps[s_StepCount++];
    memset(s, 0, sizeof(*s));
    s->firstBlock = s_Arrays[BLOCKS].size / 16;
    s->firstTile = s_Arrays[TILES].size / 16;
    memset(&s_Reads, 0, sizeof(s_Reads));
    memset(&s_Writes, 0, sizeof(s_Writes));
    s_FirstPrim = s_Arrays[PRIMS].size / sizeof(GsPrim);
    return s;
}

/* The primitives of the last step, sorted into tiles */
typedef struct Cell {
    u32 count, first;
} Cell;

static int outside(s32 e, s32 ex, s32 ey, int dx, int dy)      /* the edge function is negative in the whole tile */
{
    s64 most = e + (s64)ex * dx + (s64)ey * dy + (ex > 0 ? (s64)ex * (TILE_W * gsScale - 1) : 0) + (ey > 0 ? (s64)ey * (TILE_H * gsScale - 1) : 0);

    /* The AA1 fringe can still cover a sample one pixel beyond the edge. For all
     * other primitives gsDraw discards any extra samples admitted here. */
    return most < 0 && most <= -(s64)abs(ex) * gsScale && most <= -(s64)abs(ey) * gsScale;
}

static int inTile(const GsPrim *p, int tx, int ty)
{
    int dx = tx * TILE_W * gsScale - p->x0, dy = ty * TILE_H * gsScale - p->y0;

    return !outside(p->e0, p->e0x, p->e0y, dx, dy) && !outside(p->e1, p->e1x, p->e1y, dx, dy) && !outside(p->e2, p->e2x, p->e2y, dx, dy);
}

static void makeTiles(void)
{
    enum { ACROSS = 2048 / TILE_W, DOWN = 2048 / TILE_H, ACROSS_SHIFT = 7, ACROSS_MASK = ACROSS - 1 };
    static Cell cells[DOWN * ACROSS];
    static u32 used[DOWN * ACROSS];
    static struct Pair { u32 cell, prim; } *pairs;
    static u32 room;
    u32 last = s_Arrays[PRIMS].size / sizeof(GsPrim), i, count = 0, usedCount = 0, first, *entries;
    const GsPrim *prims = (const GsPrim *)s_Arrays[PRIMS].data;
    GpuStep *s = lastStep();

    if (s_FirstPrim == last) {
        return;
    }
    for (i = s_FirstPrim; i < last; i++) {
        const GsPrim *p = &prims[i];
        const int w = TILE_W * gsScale, h = TILE_H * gsScale;
        int tx, ty, tx0 = p->x0 / w, tx1 = (p->x1 - 1) / w, ty0 = p->y0 / h, ty1 = (p->y1 - 1) / h;
        int small = tx1 - tx0 < 2 && ty1 - ty0 < 2;

        for (ty = ty0; ty <= ty1; ty++) {
            u32 rowBase = (u32)ty << ACROSS_SHIFT;
            for (tx = tx0; tx <= tx1; tx++) {
                u32 cellIdx = rowBase + (u32)tx;
                Cell *c = &cells[cellIdx];

                if (!small && !inTile(p, tx, ty)) {
                    continue;
                }
                if (count == room) {
                    room = room ? room * 2 : 65536;
                    pairs = realloc(pairs, room * sizeof(*pairs));
                    if (!pairs) {
                        ffxFatal("out of memory");
                    }
                }
                if (!c->count++) {
                    used[usedCount++] = cellIdx;
                }
                pairs[count].cell = cellIdx;
                pairs[count++].prim = i;
            }
        }
    }
    first = s_Arrays[ENTRIES].size / 4;
    entries = append(ENTRIES, count * 4);
    s->firstTile = s_Arrays[TILES].size / 16;
    s->tiles = usedCount;
    {
        u32 (*tiles)[4] = append(TILES, usedCount * 16), at = 0;

        for (i = 0; i < usedCount; i++) {
            u32 u = used[i];
            Cell *c = &cells[u];

            tiles[i][0] = (u & ACROSS_MASK) * TILE_W;
            tiles[i][1] = (u >> ACROSS_SHIFT) * TILE_H;
            tiles[i][2] = first + at;
            tiles[i][3] = c->count;
            c->first = at;
            at += c->count;
            c->count = 0;
        }
    }
    for (i = 0; i < count; i++) {
        entries[cells[pairs[i].cell].first++] = pairs[i].prim;
    }
    s_FirstPrim = last;
    s_Stats.tiles += usedCount;
    s_Stats.entries += count;
}

/* ---- the device ---- */

SDL_GPUDevice *sdlDevice(void)
{
    static int tried;

    if (!tried) {
        tried = 1;
        if (!sdlWindowIsOpen()) {
            SDL_SetHint(SDL_HINT_MAC_BACKGROUND_APP, "1");
        }
        if (!SDL_Init(SDL_INIT_VIDEO)) {
            snprintf(s_Error, sizeof(s_Error), "SDL: %s", SDL_GetError());
            return 0;
        }
        s_Device = SDL_CreateGPUDevice(SDL_GPU_SHADERFORMAT_SPIRV | SDL_GPU_SHADERFORMAT_MSL | SDL_GPU_SHADERFORMAT_DXBC,
                                       getenv("FFX_GPU_DEBUG") != 0, 0);
        if (!s_Device) {
            snprintf(s_Error, sizeof(s_Error), "no GPU: %s", SDL_GetError());
        } else {
            ffxLog("GPU: %s", SDL_GetGPUDeviceDriver(s_Device));
        }
    }
    return s_Device;
}

const char *sdlDeviceError(void)
{
    return s_Error;
}

#ifdef _WIN32
#define COBJMACROS
#include <windows.h>
#include <d3dcompiler.h>
static void *compileHlsl(const char *text, const char *profile, size_t *size)
{
    static HMODULE library;

    if (!library) {
        library = LoadLibraryA("d3dcompiler_47.dll");
    }
    pD3DCompile compile = library ? (pD3DCompile)(void *)GetProcAddress(library, "D3DCompile") : 0;
    ID3DBlob *code = 0, *errors = 0;

    void *copy = 0;
    HRESULT result;

    if (!compile) {
        ffxLog("d3dcompiler_47: could not load D3DCompile (error %lu)", GetLastError());
        return 0;
    }
    result = compile(text, strlen(text), 0, 0, 0, "main", profile, 0, 0, &code, &errors);
    if (FAILED(result)) {
        ffxLog("D3DCompile %s failed (0x%08lX) %s", profile, (unsigned long)result,
               errors ? (const char *)ID3D10Blob_GetBufferPointer(errors) : "");
    } else {
        *size = ID3D10Blob_GetBufferSize(code);
        copy = malloc(*size);
        if (copy) {
            memcpy(copy, ID3D10Blob_GetBufferPointer(code), *size);
        }
    }
    if (code) {
        ID3D10Blob_Release(code);
    }
    if (errors) {
        ID3D10Blob_Release(errors);
    }
    return copy;
}
#else
static void *compileHlsl(const char *text, const char *profile, size_t *size)
{
    (void)text, (void)profile, (void)size;
    return 0;
}
#endif

void gpuShaderCode(SDL_GPUShaderCreateInfo *info, const unsigned int *spirv, size_t spirvSize, const char *msl,
                   const char *hlsl, const char *profile)
{
    SDL_GPUShaderFormat formats = SDL_GetGPUShaderFormats(s_Device);

    if (formats & SDL_GPU_SHADERFORMAT_MSL) {
        info->format = SDL_GPU_SHADERFORMAT_MSL;
        info->code = (const u8 *)msl;
        info->code_size = strlen(msl) + 1;
        info->entrypoint = "main0";
    } else if (formats & SDL_GPU_SHADERFORMAT_SPIRV) {
        info->format = SDL_GPU_SHADERFORMAT_SPIRV;
        info->code = (const u8 *)spirv;
        info->code_size = spirvSize;
        info->entrypoint = "main";
    } else {
        info->format = SDL_GPU_SHADERFORMAT_DXBC;
        info->code = compileHlsl(hlsl, profile, &info->code_size);
        info->entrypoint = "main";
    }
}

void gpuFreeCode(const SDL_GPUShaderCreateInfo *info)
{
    if (info->format == SDL_GPU_SHADERFORMAT_DXBC) {
        free((void *)info->code);
    }
}

static void shaderCode(SDL_GPUShaderCreateInfo *info, const unsigned int *spirv, size_t spirvSize, const char *msl,
                       const char *hlsl, const char *profile)
{
    gpuShaderCode(info, spirv, spirvSize, msl, hlsl, profile);
}

static void freeCode(const SDL_GPUShaderCreateInfo *info)
{
    gpuFreeCode(info);
}

static SDL_GPUComputePipeline *pipeline(const unsigned int *spirv, size_t spirvSize, const char *msl, const char *hlsl, u32 readOnly,
                                        u32 written, u32 images, u32 x, u32 y)
{
    SDL_GPUShaderCreateInfo code = { 0 };
    SDL_GPUComputePipelineCreateInfo info = {
        .num_readonly_storage_buffers = readOnly, .num_readwrite_storage_buffers = written, .num_readwrite_storage_textures = images,
        .num_uniform_buffers = 1, .threadcount_x = x, .threadcount_y = y, .threadcount_z = 1,
    };
    SDL_GPUComputePipeline *p;

    shaderCode(&code, spirv, spirvSize, msl, hlsl, "cs_5_1");
    if (!code.code) {
        return NULL;
    }
    info.format = code.format;
    info.entrypoint = code.entrypoint;
    info.code = code.code;
    info.code_size = code.code_size;
    p = SDL_CreateGPUComputePipeline(s_Device, &info);
    freeCode(&code);
    if (!p) {
        snprintf(s_Error, sizeof(s_Error), "shader: %s", SDL_GetError());
    }
    return p;
}

static SDL_GPUGraphicsPipeline *fullscreenPipeline(const unsigned int *spirv, size_t spirvSize, const char *msl,
                                                   const char *hlsl, u32 samplers, u32 storageBuffers,
                                                   SDL_GPUTextureFormat colorFormat)
{
    SDL_GPUShaderCreateInfo vertex = { .stage = SDL_GPU_SHADERSTAGE_VERTEX };
    SDL_GPUShaderCreateInfo fragment = {
        .stage = SDL_GPU_SHADERSTAGE_FRAGMENT, .num_samplers = samplers, .num_storage_buffers = storageBuffers,
        .num_uniform_buffers = 1,
    };
    SDL_GPUColorTargetDescription color = { .format = colorFormat };
    SDL_GPUGraphicsPipelineCreateInfo info = {
        .primitive_type = SDL_GPU_PRIMITIVETYPE_TRIANGLELIST,
        .target_info = { .color_target_descriptions = &color, .num_color_targets = 1 },
    };
    SDL_GPUGraphicsPipeline *result = NULL;

    shaderCode(&vertex, fullscreen_spv, sizeof(fullscreen_spv), fullscreen_msl, fullscreen_hlsl, "vs_5_1");
    shaderCode(&fragment, spirv, spirvSize, msl, hlsl, "ps_5_1");
    if (vertex.code && fragment.code) {
        info.vertex_shader = SDL_CreateGPUShader(s_Device, &vertex);
        if (info.vertex_shader) {
            info.fragment_shader = SDL_CreateGPUShader(s_Device, &fragment);
        }
        if (info.fragment_shader) {
            result = SDL_CreateGPUGraphicsPipeline(s_Device, &info);
        }
        if (!result) {
            snprintf(s_Error, sizeof(s_Error), "graphics pipeline: %s", SDL_GetError());
        }
        SDL_ReleaseGPUShader(s_Device, info.vertex_shader);
        SDL_ReleaseGPUShader(s_Device, info.fragment_shader);
    }
    freeCode(&vertex);
    freeCode(&fragment);
    return result;
}

static SDL_GPUGraphicsPipeline *presentPipeline(void)
{
    return fullscreenPipeline(present_spv, sizeof(present_spv), present_msl, present_hlsl, 0, 1,
                              SDL_GPU_TEXTUREFORMAT_R8G8B8A8_UNORM);
}

static int postEnabled(void)
{
    return ffxOptions.sharpen > 0 || ffxOptions.bloom > 0 || ffxOptions.colorGrade > 0 || ffxOptions.crt > 0 || ffxOptions.aa > 0;
}

static SDL_GPUBuffer *newBuffer(u32 size, u32 usage)
{
    SDL_GPUBufferCreateInfo info = {
        .usage = usage | SDL_GPU_BUFFERUSAGE_COMPUTE_STORAGE_READ | SDL_GPU_BUFFERUSAGE_COMPUTE_STORAGE_WRITE, .size = size,
    };
    SDL_GPUBuffer *b = SDL_CreateGPUBuffer(s_Device, &info);

    if (!b) {
        ffxFatal("GPU: %s", SDL_GetError());
    }
    return b;
}

static SDL_GPUTransferBuffer *newTransfer(u32 size, SDL_GPUTransferBufferUsage usage)
{
    SDL_GPUTransferBufferCreateInfo info = { .usage = usage, .size = size };
    SDL_GPUTransferBuffer *b = SDL_CreateGPUTransferBuffer(s_Device, &info);

    if (!b) {
        ffxFatal("GPU: %s", SDL_GetError());
    }
    return b;
}

/* ---- submitting ---- */

/* Copies the arrays to the GPU */
static void sendArrays(SDL_GPUCopyPass *pass)
{
    u32 total = 0, i;
    u8 *map;

    for (i = 0; i < ARRAYS; i++) {
        Array *a = &s_Arrays[i];

        if (a->size > a->bufferSize || !a->buffer) {
            u32 imageLimit = s_Stats.hdImages ? HD_IMAGE_BUFFER_BYTES : IMAGE_BUFFER_BYTES;

            if (a->buffer) {
                SDL_ReleaseGPUBuffer(s_Device, a->buffer);
            }
            a->bufferSize = a->size * 2 > 65536 ? a->size * 2 : 65536;
            if (i == PALETTES && (s_Stats.bindings || s_Stats.hdBindings) && a->bufferSize < imageLimit) {
                a->bufferSize = imageLimit;
            }
            a->buffer = newBuffer(a->bufferSize, 0);
            a->sent = 0;
        }
        total += (a->size - a->sent + 255) & ~255u;
    }
    if (total == 0) {
        return;
    }
    if (total > s_UploadSize) {
        if (s_Upload) {
            SDL_ReleaseGPUTransferBuffer(s_Device, s_Upload);
        }
        s_UploadSize = total * 2;
        s_Upload = newTransfer(s_UploadSize, SDL_GPU_TRANSFERBUFFERUSAGE_UPLOAD);
    }
    map = SDL_MapGPUTransferBuffer(s_Device, s_Upload, true);
    if (!map) {
        ffxFatal("GPU: %s", SDL_GetError());
    }
    for (i = 0, total = 0; i < ARRAYS; i++) {
        Array *a = &s_Arrays[i];
        u32 bytes = a->size - a->sent;

        if (bytes) {
            memcpy(map + total, a->data + a->sent, bytes);
            total += (bytes + 255) & ~255u;
        }
    }
    SDL_UnmapGPUTransferBuffer(s_Device, s_Upload);
    for (i = 0, total = 0; i < ARRAYS; i++) {
        Array *a = &s_Arrays[i];
        u32 bytes = a->size - a->sent;

        if (bytes) {
            SDL_GPUTransferBufferLocation from = { s_Upload, total };
            SDL_GPUBufferRegion to = { a->buffer, a->sent, bytes };

            SDL_UploadToGPUBuffer(pass, &from, &to, !a->sent);
            total += (bytes + 255) & ~255u;
        }
    }
}

static void takeSnapshot(SDL_GPUCommandBuffer *commands, const GsPages *pages, const GsPages *finePages)
{
    SDL_GPUCopyPass *pass = SDL_BeginGPUCopyPass(commands);
    u32 i, n, copy;

    for (i = 0; i < GS_PAGES; i += n) {
        if (!(pages->bits[i / 64] >> (i % 64) & 1)) {
            n = 1;
            continue;
        }
        int isFine = (int)(finePages->bits[i / 64] >> (i % 64) & 1);
        for (n = 1; i + n < GS_PAGES && (pages->bits[(i + n) / 64] >> ((i + n) % 64) & 1) &&
                    (int)(finePages->bits[(i + n) / 64] >> ((i + n) % 64) & 1) == isFine; n++) {
        }
        u32 copies = isFine ? (u32)s_Copies : 1u;
        for (copy = 0; copy < copies; copy++) {
            u32 at = copy * MEMORY_BYTES + i * PAGE_BYTES;
            SDL_GPUBufferLocation from = { s_Memory, at }, to = { s_Snapshot, at };

            SDL_CopyGPUBufferToBuffer(pass, &from, &to, n * PAGE_BYTES, false);
        }
    }
    SDL_EndGPUCopyPass(pass);
}

/* Records all steps that wait */
static void record(SDL_GPUCommandBuffer *commands)
{
    SDL_GPUStorageBufferReadWriteBinding memory = { .buffer = s_Memory, .cycle = false };
    SDL_GPUCopyPass *copy;
    SDL_GPUComputePass *pass;
    u32 i;

    if (!s_StepCount) {
        return;
    }
    makeTiles();
    copy = SDL_BeginGPUCopyPass(commands);
    sendArrays(copy);
    SDL_EndGPUCopyPass(copy);
    for (i = 0; i < s_StepCount; i++) {
        const GpuStep *s = &s_Steps[i];

        if (s->blocks) {
            SDL_GPUBuffer *in[2] = { s_Arrays[BLOCKS].buffer, s_Arrays[WORDS].buffer };
            u32 uniforms[4] = { s->firstBlock };

            pass = SDL_BeginGPUComputePass(commands, 0, 0, &memory, 1);
            SDL_BindGPUComputePipeline(pass, s_BlockWriter);
            SDL_BindGPUComputeStorageBuffers(pass, 0, in, 2);
            SDL_PushGPUComputeUniformData(commands, 0, uniforms, sizeof(uniforms));
            SDL_DispatchGPUCompute(pass, s->blocks, (u32)s_Copies, 1);
            SDL_EndGPUComputePass(pass);
        }
        if (s->tiles) {
            SDL_GPUBuffer *in[6] = { s_Snapshot, s_Arrays[STATES].buffer, s_Arrays[PALETTES].buffer, s_Arrays[PRIMS].buffer,
                                     s_Arrays[TILES].buffer, s_Arrays[ENTRIES].buffer };
            u32 anisoTaps = ffxOptions.aniso == 1 ? 4u : ffxOptions.aniso >= 2 ? 8u : 0u;
            u32 uniforms[12] = { s->firstTile, s->feedback, s->target.fbp, s->target.fbw, s->target.fpsm, s->target.zbp, s->target.zpsm,
                                s->target.writesZ, (u32)gsScale, anisoTaps };

            if (s->feedback) {
                takeSnapshot(commands, &s->copied, &s_Fine);
                s_Stats.feedback++;
            }
            pass = SDL_BeginGPUComputePass(commands, 0, 0, &memory, 1);
            SDL_BindGPUComputePipeline(pass, s_Raster);
            SDL_BindGPUComputeStorageBuffers(pass, 0, in, 6);
            SDL_PushGPUComputeUniformData(commands, 0, uniforms, sizeof(uniforms));
            SDL_DispatchGPUCompute(pass, s->tiles, (u32)s_Copies, 1);
            SDL_EndGPUComputePass(pass);
        }
    }
    s_Stats.steps += s_StepCount;
    s_Stats.submits++;
    s_StepCount = 0;
    s_FirstPrim = 0;
    for (i = 0; i < ARRAYS; i++) {
        Array *a = &s_Arrays[i];

        if (i == PALETTES && (s_Stats.bindings || s_Stats.hdBindings)) {
            u32 imageLimit = s_Stats.hdImages ? HD_IMAGE_BUFFER_BYTES : IMAGE_BUFFER_BYTES;

            if (a->size < imageLimit) {
                a->sent = a->size;
                continue;
            }
            memset(s_Images, 0, sizeof(s_Images));
        }
        a->size = a->sent = 0;
    }
    memset(s_BlockAt, 0, sizeof(s_BlockAt));
}

static SDL_GPUCommandBuffer *begin(void)
{
    SDL_GPUCommandBuffer *commands = SDL_AcquireGPUCommandBuffer(s_Device);

    if (!commands) {
        ffxFatal("GPU: %s", SDL_GetError());
    }
    return commands;
}

/* Keep at most two submissions in flight. SDL 3.4 Metal retires completed
 * commands during the next submit. Releasing the old fence before then lets
 * that submit reuse it, keeping the old commands and their buffers busy. */
static void sendCommands(SDL_GPUCommandBuffer *commands, int readback)
{
    SDL_GPUFence *oldest = s_Fences[0], *next;

    if (oldest && !SDL_WaitForGPUFences(s_Device, true, &oldest, 1)) {
        ffxFatal("GPU: %s", SDL_GetError());
    }
    next = SDL_SubmitGPUCommandBufferAndAcquireFence(commands);
    if (!next) {
        ffxFatal("GPU: %s", SDL_GetError());
    }
    if (oldest) {
        SDL_ReleaseGPUFence(s_Device, oldest);
    }
    s_Fences[0] = s_Fences[1];
    s_Fences[1] = next;
    if (readback && !SDL_WaitForGPUFences(s_Device, true, &next, 1)) {
        ffxFatal("GPU: %s", SDL_GetError());
    }
}

static void submit(void *unused)
{
    SDL_GPUCommandBuffer *commands;

    (void)unused;
    if (!s_StepCount) {
        return;
    }
    commands = begin();
    record(commands);
    sendCommands(commands, 0);
}

/* ---- the module ---- */

void gpuEnsurePostPipelines(void)
{
    if (!s_Device || s_LinearSampler) {
        return;
    }
    SDL_GPUSamplerCreateInfo samplerInfo = {
        .min_filter = SDL_GPU_FILTER_LINEAR, .mag_filter = SDL_GPU_FILTER_LINEAR,
        .mipmap_mode = SDL_GPU_SAMPLERMIPMAPMODE_NEAREST,
        .address_mode_u = SDL_GPU_SAMPLERADDRESSMODE_CLAMP_TO_EDGE,
        .address_mode_v = SDL_GPU_SAMPLERADDRESSMODE_CLAMP_TO_EDGE,
        .address_mode_w = SDL_GPU_SAMPLERADDRESSMODE_CLAMP_TO_EDGE,
    };
    s_LinearSampler = SDL_CreateGPUSampler(s_Device, &samplerInfo);
    s_BloomFormat = SDL_GPUTextureSupportsFormat(s_Device, SDL_GPU_TEXTUREFORMAT_R16G16B16A16_FLOAT, SDL_GPU_TEXTURETYPE_2D,
                                                 SDL_GPU_TEXTUREUSAGE_SAMPLER | SDL_GPU_TEXTUREUSAGE_COLOR_TARGET)
                        ? SDL_GPU_TEXTUREFORMAT_R16G16B16A16_FLOAT
                        : SDL_GPU_TEXTUREFORMAT_R8G8B8A8_UNORM;
    s_BloomDown = fullscreenPipeline(bloom_down_spv, sizeof(bloom_down_spv), bloom_down_msl, bloom_down_hlsl, 1, 0, s_BloomFormat);
    s_BloomBlur = fullscreenPipeline(bloom_blur_spv, sizeof(bloom_blur_spv), bloom_blur_msl, bloom_blur_hlsl, 1, 0, s_BloomFormat);
    s_PostPipeline = fullscreenPipeline(post_spv, sizeof(post_spv), post_msl, post_hlsl, 2, 0, SDL_GPU_TEXTUREFORMAT_R8G8B8A8_UNORM);
    s_InterpPipeline = fullscreenPipeline(interp_spv, sizeof(interp_spv), interp_msl, interp_hlsl, 2, 0, SDL_GPU_TEXTUREFORMAT_R8G8B8A8_UNORM);
    s_Error[0] = 0; /* post-processing & interpolation pipelines are optional */
}

static void openOnMain(void *result)
{
    const char **error = result;

    if (!sdlDevice()) {
        *error = s_Error;
        return;
    }
    if (!s_Raster) {
        s_Raster = pipeline(raster_spv, sizeof(raster_spv), raster_msl, raster_hlsl, 6, 1, 0, TILE_W, TILE_H);
    }
    if (s_Raster && !s_BlockWriter) {
        s_BlockWriter = pipeline(upload_spv, sizeof(upload_spv), upload_msl, upload_hlsl, 2, 1, 0, 64, 1);
    }
    if (s_BlockWriter && ffxOptions.nativeDisplay && !s_Present) {
        s_Present = presentPipeline();
        if (!s_Present) {
            ffxLog("GPU: native display pipeline unavailable (%s), falling back to compute display", s_Error);
            s_Error[0] = 0;
        }
    }
    if (s_BlockWriter && !s_Present && !s_Display) {
        s_Display = pipeline(display_spv, sizeof(display_spv), display_msl, display_hlsl, 1, 0, 1, 8, 8);
    }
    if (s_BlockWriter && !s_LinearSampler) {
        gpuEnsurePostPipelines();
    }
    if (!s_Raster || !s_BlockWriter || (!s_Display && !s_Present)) {
        *error = s_Error[0] ? s_Error : "a shader does not compile";
        return;
    }
    if (s_Copies != gsScale * gsScale) {
        SDL_ReleaseGPUBuffer(s_Device, s_Memory);
        SDL_ReleaseGPUBuffer(s_Device, s_Snapshot);
        s_Copies = gsScale * gsScale;
        s_Memory = newBuffer((u32)s_Copies * MEMORY_BYTES, s_Present ? SDL_GPU_BUFFERUSAGE_GRAPHICS_STORAGE_READ : 0);
        s_Snapshot = newBuffer((u32)s_Copies * MEMORY_BYTES, 0);
    }
    if (!s_Download) {
        s_Download = newTransfer(MEMORY_BYTES, SDL_GPU_TRANSFERBUFFERUSAGE_DOWNLOAD);
    }
    {      /* begin with what the front end has */
        SDL_GPUTransferBuffer *all = newTransfer(MEMORY_BYTES, SDL_GPU_TRANSFERBUFFERUSAGE_UPLOAD);
        SDL_GPUTransferBufferLocation from = { all, 0 };
        SDL_GPUBufferRegion to = { s_Memory, 0, MEMORY_BYTES };
        SDL_GPUCommandBuffer *commands = begin();
        SDL_GPUCopyPass *pass = SDL_BeginGPUCopyPass(commands);

        memcpy(SDL_MapGPUTransferBuffer(s_Device, all, false), gsMemory, MEMORY_BYTES);
        SDL_UnmapGPUTransferBuffer(s_Device, all);
        for (; to.offset < (u32)s_Copies * MEMORY_BYTES; to.offset += MEMORY_BYTES) {
            SDL_UploadToGPUBuffer(pass, &from, &to, false);
        }
        SDL_EndGPUCopyPass(pass);
        SDL_SubmitGPUCommandBuffer(commands);
        SDL_ReleaseGPUTransferBuffer(s_Device, all);
    }
    memset(&s_Pending, 0, sizeof(s_Pending));
    memset(&s_Drawn, 0, sizeof(s_Drawn));
    memset(&s_Fine, 0, sizeof(s_Fine));
    memset(&s_Upper, 0, sizeof(s_Upper));
}

static const char *gpuOpen(void)
{
    const char *error = 0;

    if (!sdlRunning()) {
        return "the program was not started with a window or this renderer";
    }
    sdlCall(openOnMain, &error);
    s_Open = !error;
    return error;
}

static void gpuClose(void)
{
    textureSuspend(&s_Fine, &s_Upper);
    s_StepCount = 0;
    s_FirstPrim = 0;
    for (u32 i = 0; i < ARRAYS; i++) {
        s_Arrays[i].size = 0;
        s_Arrays[i].sent = 0;
    }
    memset(s_BlockAt, 0, sizeof(s_BlockAt));
    memset(s_Images, 0, sizeof(s_Images));
    s_Open = 0;
}

/* Bits of the words that a state reads and writes */
static u32 textureBits(u32 psm)
{
    return psm == PSMT8H || psm == PSMT4HL || psm == PSMT4HH ? 0xFF000000u : psm == PSMCT24 || psm == PSMZ24 ? 0x00FFFFFFu : ~0u;
}

static u32 bindImage(const Texture *image)
{
    u32 i = image->serial % (sizeof(s_Images) / sizeof(s_Images[0]));

    if (s_Images[i].serial != image->serial) {
        s_Images[i].serial = image->serial;
        s_Images[i].offset = 0;
        s_Images[i].hdOffset = 0;
    }
    if (!s_Images[i].offset) {
        s_Images[i].offset = s_Arrays[PALETTES].size / 4 + 1;
        memcpy(append(PALETTES, image->bytes), image->pixels, image->bytes);
        s_Stats.images++;
    }
    s_Stats.bindings++;
    return s_Images[i].offset;
}

static u32 bindHdImage(const Texture *image)
{
    u32 i = image->serial % (sizeof(s_Images) / sizeof(s_Images[0]));
    u32 bytes;

    if (!image->hdPixels || !image->hdWidth || !image->hdHeight) {
        return 0;
    }
    bytes = image->hdWidth * image->hdHeight * 4;
    if (s_Images[i].serial != image->serial) {
        s_Images[i].serial = image->serial;
        s_Images[i].offset = 0;
        s_Images[i].hdOffset = 0;
    }
    if (!s_Images[i].hdOffset) {
        s_Images[i].hdOffset = s_Arrays[PALETTES].size / 4 + 1;
        memcpy(append(PALETTES, bytes), image->hdPixels, bytes);
        s_Stats.hdImages++;
    }
    s_Stats.hdBindings++;
    return s_Images[i].hdOffset;
}

/* A level of a patched atlas is a grid of linear images. Missing cells can
 * still be render targets, including in an otherwise file-backed material. */
static u32 bindTiles(const GsState *s, int direct, GsPages *packed)
{
    u32 table[7 + 7 * (1 + 16 * 32)] = { 0 }, next = 7, bound = 0;
    u32 high = s->tpsm == PSMT8H || s->tpsm == PSMT4HL || s->tpsm == PSMT4HH;
    u32 w = s->tpsm == PSMT8 || s->tpsm == PSMT4 ? 128 : 64;
    u32 h = s->tpsm == PSMT4 ? 128 : s->tpsm == PSMT8 || (s->tpsm & 7) == 2 ? 64 : 32;
    u32 u = s->wms < 2 ? (1u << s->tw) - 1 : s->minu | s->maxu;
    u32 v = s->wmt < 2 ? (1u << s->th) - 1 : s->minv | s->maxv;
    u32 first = direct && u < (1u << s->tw) && v < (1u << s->th);
    const GsPages *drawn = high ? &s_Upper : &s_Fine;

    for (u32 level = first; level <= (s->mmin >= 2 ? s->mxl : 0); level++) {
        u32 columns = (u >> level) / w + 1, rows = (v >> level) / h + 1;
        u32 base = (&s->tbp0)[level], stride = (&s->tbw0)[level] * 64 / w;

        table[level] = next;
        table[next++] = columns;
        for (u32 y = 0; y < rows; y++) {
            for (u32 x = 0; x < columns; x++) {
                u32 block = (base + (y * stride + x) * 32) % GS_BLOCKS;
                u32 a = block / 32, b = (block + 31) / 32 % GS_PAGES;
                const Texture *tile = NULL;

                if (!(drawn->bits[a / 64] >> (a % 64) & 1) && !(drawn->bits[b / 64] >> (b % 64) & 1)) {
                    tile = textureTile(block, s->tpsm);
                }
                if (tile) {
                    table[next] = bindImage(tile);
                    bound++;
                } else {
                    packed->bits[a / 64] |= 1ull << (a % 64);
                    packed->bits[b / 64] |= 1ull << (b % 64);
                }
                next++;
            }
        }
    }
    if (!bound) {
        return 0;
    }
    u32 offset = s_Arrays[PALETTES].size / 4 + 1;

    memcpy(append(PALETTES, next * 4), table, next * 4);
    return offset;
}

/* An image may be replaced again before anything reads its packed layout. */
static void gpuImagePages(u32 first, u32 count)
{
    s_Stats.deferred += count;
    for (u32 page = first; page < first + count; page++) {
        u64 bit = 1ull << page % 64;

        s_Pending.bits[page / 64] |= bit;
        s_Drawn.bits[page / 64] &= ~bit;
        s_Fine.bits[page / 64] &= ~bit;
        s_Upper.bits[page / 64] &= ~bit;
    }
}

static void writeBlocks(const FfxBlockWrite *blocks, u32 count);

static void uploadPending(const GsPages *pages)
{
    static FfxBlockWrite blocks[GS_BLOCKS];
    u32 count = 0;

    for (u32 i = 0; i < GS_PAGES / 64; i++) {
        u64 bits = pages->bits[i] & s_Pending.bits[i];

        s_Pending.bits[i] &= ~bits;
        for (u32 page = i * 64; bits; bits >>= 1, page++) {
            if (!(bits & 1)) {
                continue;
            }
            textureRestorePage(page);
            for (u32 j = 0; j < 32; j++) {
                blocks[count++].block = page * 32 + j;
            }
        }
    }
    if (count) {
        writeBlocks(blocks, count);
        s_Stats.restored += count / 32;
    }
}

static void gpuWritten(const FfxBlockWrite *blocks, u32 count)
{
    static FfxBlockWrite immediate[GS_BLOCKS];
    u32 n = 0;

    /* A patch to a host image is already in its tiles. Defer the merged
     * page until a target needs it. Rendered pages must keep the original
     * masks and update all the samples at the internal resolution. */
    for (u32 i = 0; i < count; i++) {
        u32 page = blocks[i].block / 32;
        u64 bit = 1ull << (page % 64);

        if ((s_Fine.bits[page / 64] | s_Drawn.bits[page / 64]) & bit) {
            immediate[n++] = blocks[i];
        } else if (!(s_Pending.bits[page / 64] & bit)) {
            s_Pending.bits[page / 64] |= bit;
            s_Stats.deferred++;
        }
    }
    if (n) {
        writeBlocks(immediate, n);
    }
}

static void gpuDraw(const GsState *states, u32 stateCount, const u32 (*palettes)[256], u32 paletteCount, const GsPrim *prims, u32 count)
{
    u32 firstState = s_Arrays[STATES].size / sizeof(GsState), firstPalette = s_Arrays[PALETTES].size / 4, i, n;

    GsState *batch = append(STATES, stateCount * sizeof(GsState));
    memcpy(batch, states, stateCount * sizeof(GsState));
    memcpy(append(PALETTES, paletteCount * 1024), palettes, paletteCount * 1024);
    for (i = 0; i < count; i += n) {
        const GsState *s = &states[prims[i].state];
        int depth = (s->flags & GS_Z_WRITE) || ((s->test >> 16 & 1) && (s->test >> 17 & 3) >= 2), single = (s->flags & GS_FEEDBACK) != 0;
        u32 j, y1 = 0;
        Touched reads, writes;
        GsPages texture = { 0 }, frame = { 0 }, z = { 0 };
        GpuStep *step;
        Target t = { s->fbp, s->fbw, s->fpsm, s->zbp, s->zpsm, (s->flags & GS_Z_WRITE) != 0 };
        GsPrim *out;
        int fine = 0;

        for (n = 1; !single && i + n < count && prims[i + n].state == prims[i].state; n++) {
        }
        for (j = 0; j < n; j++) {
            y1 = (u32)prims[i + j].y1 > y1 ? (u32)prims[i + j].y1 : y1;
        }
        y1 = (y1 + (u32)gsScale - 1) / (u32)gsScale;
        memset(&reads, 0, sizeof(reads));
        memset(&writes, 0, sizeof(writes));
        if (s->flags & GS_TEXTURE) {
            GsState *state = &batch[prims[i].state];
            GsPages packed = { 0 };
            /* The declared texture can overlap the destination even when
             * part of it is still an uploaded image. A single primitive
             * samples the state from before its draw. Multiple feedback
             * primitives share a state but need successive snapshots. */
            int shared = single && ((i && prims[i - 1].state == prims[i].state) ||
                                    (i + 1 < count && prims[i + 1].state == prims[i].state));

            gsTexturePages(s, &texture);
            fine = gsPagesMeet(&texture, &s_Fine);
            if (!shared && !fine) {
                const Texture *image = textureBound(s);

                if (!image) {
                    image = textureView(s);
                }
                if (image) {
                    state->image = bindImage(image);
                    if (image->hdPixels && image->hdWidth && image->hdHeight) {
                        state->hdImage = bindHdImage(image);
                        state->hdWidth = image->hdWidth;
                        state->hdHeight = image->hdHeight;
                    }
                } else {
                    const Texture *tile = textureTile(s->tbp0, s->tpsm);
                    if (tile && tile->hdPixels && tile->hdWidth && tile->hdHeight &&
                        tile->width == (1u << s->tw) && tile->height == (1u << s->th)) {
                        state->hdImage = bindHdImage(tile);
                        state->hdWidth = tile->hdWidth;
                        state->hdHeight = tile->hdHeight;
                    }
                }
            }
            if (!shared &&
                ((s->flags & GS_INDEXED) || s->tpsm == PSMCT16 || s->tpsm == PSMCT16S || s->tpsm == PSMCT32)) {
                state->atlas = bindTiles(s, state->image != 0, &packed);
            } else if (s_Stats.deferred) {
                gsSamplePages(&packed, s, state->image != 0);
            }
            if (s_Stats.deferred) {
                uploadPending(&packed);
            }
            addTouched(&reads, &texture, textureBits(s->tpsm));
        }
        gsPagesOf(&frame, s->fpsm, s->fbp, s->fbw, 0, 0, s->fbw * 64, y1);
        uploadPending(&frame);
        addTouched(&writes, &frame, (s->fpsm & 7) == 2 ? ~0u : ~s->fbmsk);
        addPages(&s_Drawn, &frame);
        addPages(&s_Fine, &frame);
        if (depth) {
            gsPagesOf(&z, s->zpsm, s->zbp, s->fbw, 0, 0, s->fbw * 64, y1);
            uploadPending(&z);
        }
        if (t.writesZ) {
            addTouched(&writes, &z, s->zpsm == PSMZ24 ? 0x00FFFFFFu : ~0u);
            addPages(&s_Drawn, &z);
            addPages(&s_Fine, &z);
        }
        addPages(&s_Upper, &writes.high);
        step = s_StepCount ? lastStep() : newStep();
        if (step->tiles || step->feedback || s_FirstPrim != s_Arrays[PRIMS].size / sizeof(GsPrim)) {
            const Target *old = &step->target;
            int same = old->fbp == t.fbp && old->fbw == t.fbw && old->fpsm == t.fpsm && (!depth || (old->zbp == t.zbp && old->zpsm == t.zpsm));

            if (single || step->feedback || !same || meet(&reads, &s_Writes) || meet(&writes, &s_Reads)) {
                step = newStep();
            }
        }
        if (s_FirstPrim == s_Arrays[PRIMS].size / sizeof(GsPrim)) {
            step->target = t;
            step->feedback = (u32)single;
            step->copied = texture;
        }
        step->target.writesZ |= t.writesZ;
        if (depth) {
            step->target.zbp = t.zbp;
            step->target.zpsm = t.zpsm;
        }
        if (!single) {
            addPages(&s_Reads.low, &reads.low);
            addPages(&s_Reads.high, &reads.high);
        }
        addPages(&s_Writes.low, &writes.low);
        addPages(&s_Writes.high, &writes.high);
        out = append(PRIMS, n * sizeof(GsPrim));
        memcpy(out, &prims[i], n * sizeof(GsPrim));
        for (j = 0; j < n; j++) {
            out[j].state += firstState;
            out[j].palette = firstPalette + out[j].palette * 256;
            out[j].exact &= (u32)fine;
        }
    }
    if (s_StepCount > ENOUGH_STEPS) {
        sdlCall(submit, 0);
    }
}

static void writeBlocks(const FfxBlockWrite *blocks, u32 count)
{
    Touched writes;
    GpuStep *step = s_StepCount ? lastStep() : newStep();
    static u8 whole[GS_PAGES];
    u32 i, j;

    memset(&writes, 0, sizeof(writes));
    for (i = 0; i < count; i++) {
        u32 page = blocks[i].block / 32, low = !blocks[i].mask, high = low;

        for (j = 0; blocks[i].mask && j < 64; j++) {
            low |= blocks[i].mask[j] & 0x00FFFFFF;
            high |= blocks[i].mask[j] & 0xFF000000u;
        }
        writes.low.bits[page / 64] |= (u64)(low != 0) << page % 64;
        writes.high.bits[page / 64] |= (u64)(high != 0) << page % 64;
    }
    for (i = 0; i < count; i++) {      /* a page that is written completely is the same in all copies */
        u32 page = blocks[i].block / 32;

        whole[page] += !blocks[i].mask;
        if (whole[page] == 32) {
            s_Fine.bits[page / 64] &= ~(1ull << page % 64);
            s_Upper.bits[page / 64] &= ~(1ull << page % 64);
        }
    }
    for (i = 0; i < count; i++) {
        whole[blocks[i].block / 32] = 0;
    }
    /* the blocks of a step come before its primitives */
    if (meet(&writes, &s_Reads) || meet(&writes, &s_Writes) || step->feedback) {
        step = newStep();
    }
    for (i = 0; i < count; i++) {
        u32 block = blocks[i].block, (*b)[4];
        const u32 *words = &gsMemory[block * 64], *mask = blocks[i].mask;

        if (s_BlockAt[block]) {      /* again in the same step: they become one */
            u32 *old, *oldMask;

            b = (u32 (*)[4])s_Arrays[BLOCKS].data + step->firstBlock + s_BlockAt[block] - 1;
            old = (u32 *)s_Arrays[WORDS].data + (*b)[1];
            oldMask = (*b)[2] == ~0u ? 0 : (u32 *)s_Arrays[WORDS].data + (*b)[2];
            for (j = 0; j < 64; j++) {
                u32 m = mask ? mask[j] : ~0u;

                old[j] = (old[j] & ~m) | (words[j] & m);
                if (oldMask) {
                    oldMask[j] |= m;
                }
            }
            continue;
        }
        b = append(BLOCKS, 16);
        (*b)[0] = block;
        (*b)[1] = s_Arrays[WORDS].size / 4;
        memcpy(append(WORDS, 256), words, 256);
        (*b)[2] = ~0u;
        if (mask) {
            (*b)[2] = s_Arrays[WORDS].size / 4;
            memcpy(append(WORDS, 256), mask, 256);
        }
        (*b)[3] = 0;
        s_BlockAt[block] = ++step->blocks;
    }
}

static void readOnMain(void *arg)
{
    const GsPages *pages = arg;
    SDL_GPUCommandBuffer *commands = begin();
    SDL_GPUCopyPass *pass;
    const u8 *map;
    u32 i;

    record(commands);
    pass = SDL_BeginGPUCopyPass(commands);
    for (i = 0; i < GS_PAGES; i++) {
        if (pages->bits[i / 64] >> i % 64 & 1) {
            SDL_GPUBufferRegion from = { s_Memory, i * PAGE_BYTES, PAGE_BYTES };
            SDL_GPUTransferBufferLocation to = { s_Download, i * PAGE_BYTES };

            SDL_DownloadFromGPUBuffer(pass, &from, &to);
        }
    }
    SDL_EndGPUCopyPass(pass);
    sendCommands(commands, 1);
    map = SDL_MapGPUTransferBuffer(s_Device, s_Download, false);
    if (!map) {
        ffxFatal("GPU: %s", SDL_GetError());
    }
    for (i = 0; i < GS_PAGES; i++) {
        if (pages->bits[i / 64] >> i % 64 & 1) {
            memcpy((u8 *)gsMemory + i * PAGE_BYTES, map + i * PAGE_BYTES, PAGE_BYTES);
            s_Drawn.bits[i / 64] &= ~(1ull << i % 64);
        }
    }
    SDL_UnmapGPUTransferBuffer(s_Device, s_Download);
    s_Stats.reads++;
}

static void gpuRead(const u64 *pages)
{
    GsPages wanted;
    u64 any = 0;
    int i;

    for (i = 0; i < GS_PAGES / 64; i++) {
        wanted.bits[i] = pages[i] & s_Drawn.bits[i];
        any |= wanted.bits[i];
    }
    if (any) {
        sdlCall(readOnMain, &wanted);
    }
}

/* The picture in the internal resolution */
static void showOnMain(void *arg)
{
    static u32 *pixels;
    static SDL_GPUTransferBuffer *transfer;
    static int room;
    struct Show { const FfxDisplayState *display; FfxPicture *picture; } *show = arg;
    FfxPicture *p = show->picture;
    SDL_GPUCommandBuffer *commands = begin();
    SDL_GPUTexture *texture;
    int size;

    p->width = p->height = 0;
    texture = gpuDisplay(commands, show->display, &p->width, &p->height);
    size = p->width * p->height * 4;
    if (texture) {
        SDL_GPUTextureRegion from = { .texture = texture, .w = (u32)p->width, .h = (u32)p->height, .d = 1 };
        SDL_GPUTextureTransferInfo to = { 0 };
        SDL_GPUCopyPass *pass;

        if (size > room) {
            SDL_ReleaseGPUTransferBuffer(s_Device, transfer);
            transfer = newTransfer((u32)size, SDL_GPU_TRANSFERBUFFERUSAGE_DOWNLOAD);
            pixels = realloc(pixels, (size_t)size);
            room = size;
            if (!pixels) {
                ffxFatal("out of memory");
            }
        }
        to.transfer_buffer = transfer;
        pass = SDL_BeginGPUCopyPass(commands);
        SDL_DownloadFromGPUTexture(pass, &from, &to);
        SDL_EndGPUCopyPass(pass);
    }
    sendCommands(commands, 1);
    if (texture) {
        memcpy(pixels, SDL_MapGPUTransferBuffer(s_Device, transfer, false), (size_t)size);
        SDL_UnmapGPUTransferBuffer(s_Device, transfer);
        p->pixels = pixels;
        p->stride = p->width;
    }
}

/* Main memory gets the frame buffers, the rest is the same as for the software renderer. The window does not come here. */
static void gpuShow(const FfxDisplayState *display, FfxPicture *picture)
{
    GsDisplay d;
    GsPages pages = { 0 };

    if (s_Present || gsScale > 1 || postEnabled()) {
        struct { const FfxDisplayState *display; FfxPicture *picture; } show = { display, picture };

        sdlCall(showOnMain, &show);
        return;
    }
    gsDescribeDisplay(&d, display);
    gsDisplayPages(&pages, &d);
    textureRestore(&pages);
    gpuRead(pages.bits);
    gsReadDisplay(display, picture);
}

static void gpuVsync(void)
{
    if (!sdlWindowIsOpen()) {      /* with a window, the work goes along with the picture */
        sdlCall(submit, 0);
    }
}

SDL_GPUTexture *gpuDisplay(SDL_GPUCommandBuffer *commands, const FfxDisplayState *display, int *width, int *height)
{
    GsDisplay d;
    GsPages pages = { 0 };
    SDL_GPUTexture *baseTex = NULL;

    if (hwGpuIsOpen()) {
        baseTex = hwGpuDisplay(commands, display, width, height);
        if (!baseTex) {
            return 0;
        }
    } else {
        if (!s_Open) {
            return 0;
        }
        gsDescribeDisplay(&d, display);
        gsDisplayPages(&pages, &d);
        uploadPending(&pages);
        record(commands);
        if (!d.width || !d.height) {
            return 0;
        }
        if (!s_Picture || s_PictureScale != gsScale) {
            SDL_GPUTextureCreateInfo info = {
                .type = SDL_GPU_TEXTURETYPE_2D, .format = SDL_GPU_TEXTUREFORMAT_R8G8B8A8_UNORM,
                .usage = SDL_GPU_TEXTUREUSAGE_SAMPLER | (s_Present ? SDL_GPU_TEXTUREUSAGE_COLOR_TARGET : SDL_GPU_TEXTUREUSAGE_COMPUTE_STORAGE_WRITE),
                .width = (u32)(FFX_PICTURE_WIDTH * gsScale), .height = (u32)(FFX_PICTURE_HEIGHT * gsScale), .layer_count_or_depth = 1, .num_levels = 1,
            };

            SDL_ReleaseGPUTexture(s_Device, s_Picture);
            s_PictureScale = gsScale;
            s_Picture = SDL_CreateGPUTexture(s_Device, &info);
            if (!s_Picture) {
                ffxFatal("GPU: %s", SDL_GetError());
            }
        }
        if (s_Present) {
            SDL_GPUColorTargetInfo target = {
                .texture = s_Picture, .load_op = SDL_GPU_LOADOP_DONT_CARE, .store_op = SDL_GPU_STOREOP_STORE, .cycle = true,
            };
            SDL_Rect area = { 0, 0, d.width * gsScale, d.height * gsScale };
            SDL_GPURenderPass *pass = SDL_BeginGPURenderPass(commands, &target, 1, NULL);

            SDL_BindGPUGraphicsPipeline(pass, s_Present);
            SDL_SetGPUScissor(pass, &area);
            SDL_BindGPUFragmentStorageBuffers(pass, 0, &s_Memory, 1);
            SDL_PushGPUFragmentUniformData(commands, 0, d.uniforms, sizeof(d.uniforms));
            SDL_DrawGPUPrimitives(pass, 3, 1, 0, 0);
            SDL_EndGPURenderPass(pass);
        } else {
            SDL_GPUStorageTextureReadWriteBinding to = { .texture = s_Picture, .cycle = true };
            SDL_GPUComputePass *pass = SDL_BeginGPUComputePass(commands, &to, 1, 0, 0);

            SDL_BindGPUComputePipeline(pass, s_Display);
            SDL_BindGPUComputeStorageBuffers(pass, 0, &s_Memory, 1);
            SDL_PushGPUComputeUniformData(commands, 0, d.uniforms, sizeof(d.uniforms));
            SDL_DispatchGPUCompute(pass, (u32)(d.width * gsScale + 7) / 8, (u32)(d.height * gsScale + 7) / 8, 1);
            SDL_EndGPUComputePass(pass);
        }
        *width = d.width * gsScale;
        *height = d.height * gsScale;
        baseTex = s_Picture;
    }
    if (postEnabled() && s_PostPipeline && s_LinearSampler) {
        int actW = *width, actH = *height;
        int texW = FFX_PICTURE_WIDTH * gsScale, texH = FFX_PICTURE_HEIGHT * gsScale;
        SDL_GPUTexture *bloomSource = baseTex;
        u32 postKey = ((u32)ffxOptions.sharpen) | ((u32)ffxOptions.bloom << 3) |
                      ((u32)ffxOptions.colorGrade << 6) | ((u32)ffxOptions.crt << 9) |
                      ((u32)ffxOptions.aa << 12);

        if (s_PostTex && s_PostScale == gsScale && s_PostFrameId == ffxFrameCount &&
            s_PostKey == postKey && s_PostActW == actW && s_PostActH == actH && s_PostSrc == baseTex) {
            goto capture_interp_post;
        }
        if (!s_PostTex || s_PostScale != gsScale) {
            SDL_GPUTextureCreateInfo info = {
                .type = SDL_GPU_TEXTURETYPE_2D, .format = SDL_GPU_TEXTUREFORMAT_R8G8B8A8_UNORM,
                .usage = SDL_GPU_TEXTUREUSAGE_SAMPLER | SDL_GPU_TEXTUREUSAGE_COLOR_TARGET,
                .width = (u32)texW, .height = (u32)texH, .layer_count_or_depth = 1, .num_levels = 1,
            };

            SDL_ReleaseGPUTexture(s_Device, s_PostTex);
            s_PostScale = gsScale;
            s_PostSrc = NULL;
            s_PostTex = SDL_CreateGPUTexture(s_Device, &info);
            if (!s_PostTex) {
                ffxFatal("GPU: %s", SDL_GetError());
            }
        }
        if (ffxOptions.bloom > 0 && s_BloomDown && s_BloomBlur) {
            /* Quarter-res bloom capped at 512px wide: 4x less GPU bandwidth at 4x scale with smoother glow. */
            int bw = (actW + 3) / 4, bh = (actH + 3) / 4;
            if (bw > 512) {
                bh = (int)((long long)bh * 512 / bw);
                bw = 512;
            }
            static const float thresholds[4] = { 1.0f, 0.74f, 0.66f, 0.56f };
            int bl = ffxOptions.bloom > 3 ? 3 : ffxOptions.bloom;

            if (bw < 1) bw = 1;
            if (bh < 1) bh = 1;
            if (!s_BloomA || !s_BloomB || bw != s_BloomWidth || bh != s_BloomHeight) {
                SDL_GPUTextureCreateInfo binfo = {
                    .type = SDL_GPU_TEXTURETYPE_2D, .format = s_BloomFormat,
                    .usage = SDL_GPU_TEXTUREUSAGE_SAMPLER | SDL_GPU_TEXTUREUSAGE_COLOR_TARGET,
                    .width = (u32)bw, .height = (u32)bh, .layer_count_or_depth = 1, .num_levels = 1,
                };

                SDL_ReleaseGPUTexture(s_Device, s_BloomA);
                SDL_ReleaseGPUTexture(s_Device, s_BloomB);
                s_BloomA = SDL_CreateGPUTexture(s_Device, &binfo);
                s_BloomB = SDL_CreateGPUTexture(s_Device, &binfo);
                s_BloomWidth = s_BloomA && s_BloomB ? bw : 0;
                s_BloomHeight = s_BloomA && s_BloomB ? bh : 0;
            }
            if (s_BloomA && s_BloomB) {
                /* Pass 1: Bright-pass extract + Karis downsample */
                SDL_GPUColorTargetInfo target = {
                    .texture = s_BloomA, .load_op = SDL_GPU_LOADOP_DONT_CARE, .store_op = SDL_GPU_STOREOP_STORE, .cycle = true,
                };
                SDL_GPUTextureSamplerBinding bind = { .texture = baseTex, .sampler = s_LinearSampler };
                /* bloom_down.frag computes center = gl_FragCoord.xy * 2.0 * params.xy;
                 * scale params.xy by (actW / (2*bw)) so quarter-res (and 512px-capped) bloom
                 * maps [0..bw, 0..bh] cleanly across the entire active [0..actW, 0..actH] area. */
                float downUniforms[8] = {
                    (float)actW / (2.0f * (float)bw * (float)texW),
                    (float)actH / (2.0f * (float)bh * (float)texH),
                    thresholds[bl], 0.25f,
                    (float)actW / (float)texW, (float)actH / (float)texH, 0.0f, 0.0f,
                };
                SDL_GPURenderPass *pass = SDL_BeginGPURenderPass(commands, &target, 1, NULL);

                SDL_BindGPUGraphicsPipeline(pass, s_BloomDown);
                SDL_BindGPUFragmentSamplers(pass, 0, &bind, 1);
                SDL_PushGPUFragmentUniformData(commands, 0, downUniforms, sizeof(downUniforms));
                SDL_DrawGPUPrimitives(pass, 3, 1, 0, 0);
                SDL_EndGPURenderPass(pass);

                /* Passes 2-5: Dual-radius separable Gaussian blur (H1, V1, H2, V2) */
                const float radii[2] = { 1.0f, 2.2f };
                for (int r = 0; r < 2; r++) {
                    float stepH[4] = { radii[r] / (float)bw, 0.0f, 1.0f / (float)bw, 1.0f / (float)bh };
                    float stepV[4] = { 0.0f, radii[r] / (float)bh, 1.0f / (float)bw, 1.0f / (float)bh };

                    target.texture = s_BloomB;
                    bind.texture = s_BloomA;
                    pass = SDL_BeginGPURenderPass(commands, &target, 1, NULL);
                    SDL_BindGPUGraphicsPipeline(pass, s_BloomBlur);
                    SDL_BindGPUFragmentSamplers(pass, 0, &bind, 1);
                    SDL_PushGPUFragmentUniformData(commands, 0, stepH, sizeof(stepH));
                    SDL_DrawGPUPrimitives(pass, 3, 1, 0, 0);
                    SDL_EndGPURenderPass(pass);

                    target.texture = s_BloomA;
                    bind.texture = s_BloomB;
                    pass = SDL_BeginGPURenderPass(commands, &target, 1, NULL);
                    SDL_BindGPUGraphicsPipeline(pass, s_BloomBlur);
                    SDL_BindGPUFragmentSamplers(pass, 0, &bind, 1);
                    SDL_PushGPUFragmentUniformData(commands, 0, stepV, sizeof(stepV));
                    SDL_DrawGPUPrimitives(pass, 3, 1, 0, 0);
                    SDL_EndGPURenderPass(pass);
                }
                bloomSource = s_BloomA;
            }
        }
        /* Final post-processing composite: CAS + Deband + Bloom + Vibrance + CRT */
        {
            static const float casTable[4] = { 0.0f, 0.35f, 0.65f, 0.90f };
            static const float bloomTable[4] = { 0.0f, 0.24f, 0.44f, 0.70f };
            int sh = ffxOptions.sharpen > 3 ? 3 : ffxOptions.sharpen;
            int bl = ffxOptions.bloom > 3 ? 3 : ffxOptions.bloom;
            SDL_GPUColorTargetInfo target = {
                .texture = s_PostTex, .load_op = SDL_GPU_LOADOP_DONT_CARE, .store_op = SDL_GPU_STOREOP_STORE, .cycle = true,
            };
            SDL_Rect area = { 0, 0, actW, actH };
            SDL_GPUTextureSamplerBinding binds[2] = {
                { .texture = baseTex, .sampler = s_LinearSampler },
                { .texture = bloomSource, .sampler = s_LinearSampler },
            };
            float postUniforms[16] = {
                1.0f / (float)texW, 1.0f / (float)texH, (float)actW / (float)texW, (float)actH / (float)texH,
                casTable[sh], bloomSource == s_BloomA ? bloomTable[bl] : 0.0f, (float)ffxOptions.colorGrade, (float)ffxOptions.crt,
                (float)gsScale, (float)actW, (float)actH, (float)(s_PostFrame++ & 0xFFFFu),
                (float)ffxOptions.aa, 0.0f, 0.0f, 0.0f,
            };
            SDL_GPURenderPass *pass = SDL_BeginGPURenderPass(commands, &target, 1, NULL);

            SDL_BindGPUGraphicsPipeline(pass, s_PostPipeline);
            SDL_SetGPUScissor(pass, &area);
            SDL_BindGPUFragmentSamplers(pass, 0, binds, 2);
            SDL_PushGPUFragmentUniformData(commands, 0, postUniforms, sizeof(postUniforms));
            SDL_DrawGPUPrimitives(pass, 3, 1, 0, 0);
            SDL_EndGPURenderPass(pass);
            s_PostFrameId = ffxFrameCount;
            s_PostKey = postKey;
            s_PostActW = actW;
            s_PostActH = actH;
            s_PostSrc = baseTex;
            goto capture_interp_post;
        }
    }
capture_interp_post:;
    {
        SDL_GPUTexture *finalTex = (postEnabled() && s_PostPipeline && s_LinearSampler && s_PostTex) ? s_PostTex : baseTex;

        if ((ffxOptions.interpolate || ffxOptions.fpsCap > 0) && s_LinearSampler) {
            int texW = FFX_PICTURE_WIDTH * gsScale, texH = FFX_PICTURE_HEIGHT * gsScale;

            if (!s_CurrFrame || s_InterpScale != gsScale) {
                SDL_GPUTextureCreateInfo iinfo = {
                    .type = SDL_GPU_TEXTURETYPE_2D, .format = SDL_GPU_TEXTUREFORMAT_R8G8B8A8_UNORM,
                    .usage = SDL_GPU_TEXTUREUSAGE_SAMPLER | SDL_GPU_TEXTUREUSAGE_COLOR_TARGET,
                    .width = (u32)texW, .height = (u32)texH, .layer_count_or_depth = 1, .num_levels = 1,
                };

                SDL_ReleaseGPUTexture(s_Device, s_PrevFrame);
                SDL_ReleaseGPUTexture(s_Device, s_CurrFrame);
                SDL_ReleaseGPUTexture(s_Device, s_InterpOut);
                s_PrevFrame = SDL_CreateGPUTexture(s_Device, &iinfo);
                s_CurrFrame = SDL_CreateGPUTexture(s_Device, &iinfo);
                s_InterpOut = SDL_CreateGPUTexture(s_Device, &iinfo);
                s_InterpScale = gsScale;
                s_InterpValid = 0;
            }
            if (s_CurrFrame && s_PrevFrame) {
                int newFrame = (s_InterpValid == 0) || (ffxFrameCount != s_LastInterpFrame);
                if (newFrame) {
                    SDL_GPUTexture *tmp = s_PrevFrame;
                    SDL_GPUBlitInfo copyBlit = {
                        .source = { .texture = finalTex, .w = (u32)*width, .h = (u32)*height },
                        .destination = { .texture = tmp, .w = (u32)*width, .h = (u32)*height },
                        .load_op = SDL_GPU_LOADOP_DONT_CARE, .filter = SDL_GPU_FILTER_NEAREST,
                    };

                    s_PrevFrame = s_CurrFrame;
                    s_CurrFrame = tmp;
                    SDL_BlitGPUTexture(commands, &copyBlit);
                    if (s_InterpValid < 2) {
                        s_InterpValid++;
                    }
                    s_LastInterpFrame = ffxFrameCount;
                }
                s_LastActW = *width;
                s_LastActH = *height;
                if (ffxOptions.interpolate && s_InterpValid >= 2) {
                    int cut = 0;
                    float fx = 0.0f, fy = 0.0f;
                    ffxInterpFrameMotion(&fx, &fy, &cut);
                    if (!cut) {
                        return s_PrevFrame;
                    }
                }
            }
        }
        return finalTex;
    }
}

SDL_GPUTexture *gpuDisplayInterpolated(SDL_GPUCommandBuffer *commands, float alpha, int *width, int *height)
{
    if ((!s_Open && !hwGpuIsOpen()) || !s_CurrFrame || !s_LastActW || !s_LastActH || s_InterpScale != gsScale) {
        return 0;
    }
    *width = s_LastActW;
    *height = s_LastActH;
    if (!ffxOptions.interpolate || !s_InterpPipeline || !s_LinearSampler || s_InterpValid < 2 || !s_PrevFrame || !s_InterpOut) {
        return s_CurrFrame;
    }
    int texW = FFX_PICTURE_WIDTH * gsScale, texH = FFX_PICTURE_HEIGHT * gsScale;
    int cut = 0;
    float flowX = 0.0f, flowY = 0.0f;
    ffxInterpFrameMotion(&flowX, &flowY, &cut);
    SDL_GPUColorTargetInfo target = {
        .texture = s_InterpOut, .load_op = SDL_GPU_LOADOP_DONT_CARE, .store_op = SDL_GPU_STOREOP_STORE, .cycle = true,
    };
    SDL_Rect area = { 0, 0, s_LastActW, s_LastActH };
    SDL_GPUTextureSamplerBinding binds[2] = {
        { .texture = s_PrevFrame, .sampler = s_LinearSampler },
        { .texture = s_CurrFrame, .sampler = s_LinearSampler },
    };
    float uniforms[8] = {
        1.0f / (float)texW, 1.0f / (float)texH, (float)s_LastActW / (float)texW, (float)s_LastActH / (float)texH,
        flowX, flowY, alpha, cut ? 1.0f : 0.0f,
    };
    SDL_GPUViewport viewport = { 0, 0, (float)s_LastActW, (float)s_LastActH, 0.0f, 1.0f };
    SDL_GPURenderPass *pass = SDL_BeginGPURenderPass(commands, &target, 1, NULL);

    SDL_BindGPUGraphicsPipeline(pass, s_InterpPipeline);
    SDL_SetGPUViewport(pass, &viewport);
    SDL_SetGPUScissor(pass, &area);
    SDL_BindGPUFragmentSamplers(pass, 0, binds, 2);
    SDL_PushGPUFragmentUniformData(commands, 0, uniforms, sizeof(uniforms));
    SDL_DrawGPUPrimitives(pass, 3, 1, 0, 0);
    SDL_EndGPURenderPass(pass);
    return s_InterpOut;
}

static void gpuReport(void)
{
    if (s_Stats.deferred) {
        fprintf(stderr, "ffx: GPU: uploaded %llu of %llu deferred pages\n", s_Stats.restored, s_Stats.deferred);
    }
    if (s_Stats.bindings) {
        fprintf(stderr, "ffx: GPU: %llu direct texture bindings, %llu images\n", s_Stats.bindings, s_Stats.images);
    }
    if (s_Stats.hdBindings) {
        fprintf(stderr, "ffx: GPU: %llu HD texture bindings, %llu HD images\n", s_Stats.hdBindings, s_Stats.hdImages);
    }
    if (s_Stats.submits) {
        fprintf(stderr, "ffx: GPU: %llu submits, %llu steps, %llu of them with feedback, %llu tiles, %llu entries, %llu reads\n", s_Stats.submits,
                s_Stats.steps, s_Stats.feedback, s_Stats.tiles, s_Stats.entries, s_Stats.reads);
    }
}

const FfxRenderer ffxRendererGpu = {
    "gs", "the PS2's graphics path on the GPU", gpuOpen, gpuClose, gpuDraw, gpuWritten, gpuRead, gpuShow, gpuVsync, gpuReport, gpuImagePages, s_Fine.bits,
};
