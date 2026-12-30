#ifndef FFX_RENDERER_H
#define FFX_RENDERER_H

/* Renderer modules, see docs/RENDERER.md. The front end (port/graphics/frontend.c) takes the program's packets apart and keeps the
 * state of the PS2's graphics path. The module that is switched on gets primitives and makes the picture. */
#include "common.h"
#include "ffx/types.h"
#include "backend.h"
#include "gs_state.h"

/* What the display controller shows: the registers of the GS */
typedef struct FfxDisplayState {
    u64 pmode, smode2, dispfb1, display1, dispfb2, display2, bgcolor;
    int aspect;                /* FFX_ASPECT_* of the frame */
    int field;                 /* 0 full picture, 1 keep even rows, 2 keep odd rows */
} FfxDisplayState;

typedef struct FfxPicture {
    int width, height;
    u32 *pixels;               /* 0xAABBGGRR; has room for a picture of the original resolution, a renderer may set another place */
    int stride;                /* pixels per row */
} FfxPicture;
enum { FFX_PICTURE_WIDTH = 720, FFX_PICTURE_HEIGHT = 576 };

/* A block of 64 words of the GS's local memory that the program wrote. mask has the bits that were written. */
typedef struct FfxBlockWrite {
    u32 block;
    const u32 *mask;           /* 64 words, or 0 if all bits were written */
} FfxBlockWrite;

/* 1 while the game copies a picture back to main memory. Other calls of read() are for palettes and copies inside GS memory. */
extern int gsHostRead;

typedef struct FfxRenderer {
    const char *name, *what;
    /* Begins to draw. The contents of gsMemory are up to date. Returns 0, or why it cannot. */
    const char *(*open)(void);
    /* Stops. If this module draws somewhere else, `read` was called for all pages before. */
    void (*close)(void);
    /* count primitives in this order. prims[i].state and .palette are indices into the arrays. */
    void (*draw)(const GsState *states, u32 stateCount, const u32 (*palettes)[256], u32 paletteCount, const GsPrim *prims, u32 count);
    /* The program wrote these blocks; the new contents are in gsMemory. */
    void (*written)(const FfxBlockWrite *blocks, u32 count);
    /* Bring gsMemory up to date for these pages (512 bits). */
    void (*read)(const u64 *pages);
    /* The picture that is on the screen now. Called at a vertical blank, if somebody wants to see it. */
    void (*show)(const FfxDisplayState *display, FfxPicture *picture);
    /* A vertical blank: a good time to hand over work */
    void (*vsync)(void);
    /* Prints numbers at the end of the program; may be 0 */
    void (*report)(void);
    /* Complete image pages held by the texture cache. If absent, use written. */
    void (*imagePages)(u32 first, u32 count);
    /* Pages whose current colours may include results of drawing. */
    const u64 *targets;
    /* Optional native hardware vertex path: receives raw screen-space GsVertex directly, bypassing gsSetup(). */
    void (*drawVertices)(const GsState *state, u32 stateGen, const u32 *palette, u32 paletteKey, int kind, const void *verts, int gouraud, const void *window);
    /* Optional native 3D static map batching path: transforms cached local-space triangles on GPU. */
    void (*drawStaticMap)(const GsState *state, u32 stateGen, const u32 *palette, u32 paletteKey, const void *window,
                          u64 meshKey, const void *verts3d, u32 vertCount,
                          const float mvp[16], const float envMat[16], const float fog[2], const float tint[4], const float bias[4],
                          float colorAnimWeight, int cull);
} FfxRenderer;

extern const FfxRenderer ffxRendererSoft;
#ifdef FFX_SDL
extern const FfxRenderer ffxRendererGpu;
extern const FfxRenderer ffxRendererHw;
#endif

/* Called by main.c. name is one of the modules, or 0 for the default. */
int ffxRendererSelect(const char *name);      /* 0 on success */
void ffxRendererNext(void);                   /* at the next vertical blank */
void ffxRendererWant(const char *name);       /* the same for a certain module */
const char *ffxRendererName(void);            /* the one that draws, or null */
void ffxRendererReport(void);

#endif
