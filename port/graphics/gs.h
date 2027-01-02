#ifndef FFX_GS_H
#define FFX_GS_H

/* Internal interface of the emulated graphics path (docs/RENDERER.md):
 * vif.c (DMA chains, VIF0/1) -> gif.c (GIF, GS registers, vertices) -> gs_setup.c -> the renderer module. */
#include "common.h"
#include "ffx/types.h"
#include "backend.h"
#include "renderer.h"
#include <stdio.h>

enum { GS_WORDS = 0x100000, GS_PAGES = 512, GS_BLOCKS = 0x4000 };
typedef struct GsPages {
    u64 bits[GS_PAGES / 64];
} GsPages;

int gsMovieField(const FfxDisplayState *display, unsigned int csr);

/* ---- vif.c ---- */
void vifReset(void);
void vifDma(const FfxDma *transfer);                       /* a transfer on channel VIF0, VIF1 or GIF */
void vifFifo(const void *data, u32 quadwords);             /* more of the chain in the MFIFO */

typedef struct GeometryStats {
    unsigned long long triangles, clipped, characters, shadows, specular;
} GeometryStats;
extern GeometryStats geometryStats;

/* ---- gif.c ---- */
extern FILE *gsTrace;
enum { GIF_PATH2, GIF_PATH3 };
void gifReset(void);
void gifWrite(int path, const void *data, u32 quadwords);
void frontMarkSolid(void);
typedef struct HwMapVertex {
    float x, y, z;
    float u, v, w;
    u32 rgba;
    u32 rgba2;
} HwMapVertex;

void gsDrawSurface(u32 primitive, const void *vertices, u32 count, int perspective);
int gsDrawStaticMap(u32 primitive, u64 meshKey, const HwMapVertex *verts3d, u32 vertCount,
                    const float mvp[16], const float envMat[16], const float fog[2], const float tint[4], const float bias[4],
                    float colorAnimWeight, int cull);
void gsDrawShadow(u32 primitive, const void *vertices, u32 count, const u32 *colour, int semi);
void gsWriteRegister(u32 reg, u64 value);
void gsStoreImage(u64 bitbltbuf, u64 trxpos, u64 trxreg, void *out, u32 size);
void gsStoreCurrent(void *out, u32 size);                  /* the rectangle of the registers */
void gsTexturePages(const GsState *state, GsPages *pages);  /* adds the pages that a state can read as a texture */
void gsFlush(void);                                        /* hands everything that waits to the module */

/* ---- material.c ---- */
void materialBegin(void);
void materialEnd(void);
void materialUpload(const u8 *data, u32 length, u32 format, u32 bp, u32 bw, u32 x, u32 y, u32 w, u32 start, u32 pixels);
void materialStore(const void *data, u32 bp);
void materialCopy(u64 buf, u64 pos, u32 w, u32 h);
void materialClut(u32 index, u32 format, u32 bp, u32 bw, u32 x, u32 y);
void materialDraw(const GsState *s, const GsPrim *p, u32 key, int first);

/* ---- frontend.c ---- */
extern int gsScale;                                        /* the internal resolution of the module that draws: 1 to FFX_SCALES */
const FfxRenderer *frontModule(void);                      /* 0 while nobody draws */
void frontCount(u32 primitives);
void gsSqueeze(float width);        /* windows on a wide screen, FfxGraphics.squeeze */
void gsHudShift(int pixels);        /* temporary horizontal shift for squeezed HUD, FfxGraphics.hudShift */
int pngWrite(const char *path, const FfxPicture *picture); /* 0 on success */
int pngWritePixels(const char *path, const u32 *pixels, int width, int height, int stride);
int pngWriteRgba(const char *path, const u32 *pixels, int width, int height, int stride);
/* Decodes a PNG file into a malloc'd RGBA8888 buffer (width * height * 4 bytes), or NULL on error. */
u8 *pngReadPixels(const char *path, u32 *width, u32 *height);

/* ---- gs_memory.c ---- */
extern u32 *gsMemory;                                      /* 4 MB: what the program sent, and what was drawn if the pages are read */
u32 gsPixelAddress(u32 psm, u32 bp, u32 bw, u32 x, u32 y);  /* in units of 4 bits */
void gsReadRow(u32 psm, u32 bp, u32 bw, u32 x, u32 y, u32 count, u32 *out);      /* gsReadPixel for a piece of a line */
void gsPagesOf(GsPages *pages, u32 psm, u32 bp, u32 bw, u32 x, u32 y, u32 w, u32 h);      /* adds the pages of a rectangle */
void gsSurfacePages(GsPages *pages, u32 psm, u32 bp, u32 bw, u32 lines);      /* adds the pages of a buffer of bw * 64 pixels */
void gsTransferPages(GsPages *pages, u32 psm, u32 bp, u32 bw, u32 x, u32 y, u32 w, u32 h);
void gsSamplePages(GsPages *pages, const GsState *state, int direct);
int gsPagesMeet(const GsPages *a, const GsPages *b);
u32 gsReadPixel(u32 psm, u32 bp, u32 bw, u32 x, u32 y);
void gsWritePixel(u32 psm, u32 bp, u32 bw, u32 x, u32 y, u32 value);
int gsBitsPerPixel(u32 psm);                               /* in a transfer; 0 if there is no such format */
int gsKnownFormat(u32 psm);
/* What the display controller does with the registers; uniforms as in shaders/display.comp */
typedef struct GsDisplay {
    int width, height;
    s32 uniforms[32];
} GsDisplay;
void gsDescribeDisplay(GsDisplay *out, const FfxDisplayState *display);
void gsDisplayPages(GsPages *pages, const GsDisplay *display);
/* A picture for the display from local memory, 0xAABBGGRR. */
void gsReadDisplay(const FfxDisplayState *display, FfxPicture *picture);

/* ---- gs_setup.c ---- */
typedef struct GsVertex {
    s32 x, y;                  /* 12.4, without the offset of the window */
    u32 z;
    u8 rgba[4];
    float s, t, q;
    u16 u, v;
    u8 fog;
} GsVertex;
enum { GS_POINT, GS_LINE, GS_TRIANGLE, GS_SPRITE };
typedef struct GsWindow {
    s32 ofx, ofy;              /* 12.4 */
    int x0, y0, x1, y1;        /* scissor, x1 and y1 excluded */
    int scale;                 /* samples in a row of a pixel, 0 is 1 */
    int snap;                  /* a sprite made narrower: its sides go to whole samples */
} GsWindow;
/* 0 if nothing is left of the primitive */
int gsSetup(GsPrim *out, int kind, const GsVertex *v, int gouraud, const GsState *state, const GsWindow *window);

/* ---- ipu.c ---- */
void ipuReset(void);
u32 ipuCommand(u32 command, u32 *control);
void ipuInput(const void *data, u32 quadwords);
void ipuOutput(void *data, u32 quadwords);

#endif
