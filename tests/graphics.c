/* Disc-free tests of DMA packets and coverage. A VIF0 transfer must not write the GIF. */
#include "gs.h"
#include "movie_display.h"
#include "platform.h"
#include "vu0_math.h"
#include <stdlib.h>
#include <string.h>

FILE *gsTrace;
Vu0Vec vu0_data_mem[256];
unsigned char *ffxShadowMem;
static u32 direct;
static u32 code[1024];

void *ffxRegister(u32 address) { return &code[(address - 0x11000000) / 4]; }
void *ffxHostAddress(u32 address) { abort(); }
void ffxStubCalled(FfxStub *stub) { abort(); }
void ffxLog(const char *format, ...) { abort(); }
void ffxFatal(const char *format, ...) { abort(); }
unsigned int ffxVsyncCount;
static const FfxRenderer renderer;
const FfxRenderer *frontModule(void) { return &renderer; }
void gifWrite(int path, const void *data, u32 count)
{
    if (path != GIF_PATH2 || count != 1 || direct) {
        abort();
    }
    memcpy(&direct, data, sizeof(direct));
}

static GsState state;
static GsPrim prim;
#define S state
#define P prim
#define FN static inline
#define MEMORY(i) 0u
#define TEXEL(i) 0u
#define PALETTE(i) 0u
#include "gs_pixel.h"

#define CHECK(test) do { if (!(test)) { fprintf(stderr, "line %d: %s\n", __LINE__, #test); return 1; } } while (0)

static int movieFields(void)
{
    static u8 blocks[8][384];
    static u32 pixels[32][FFX_PICTURE_WIDTH];
    FfxPicture picture = { 0, 0, &pixels[0][0] };
    FfxDisplayState d = { .pmode = 0x42, .smode2 = 1, .dispfb2 = 0x8200,
                          .display2 = (31ull << 44) | (63ull << 32) };
    GsDisplay gpu;
    int i, j;

    /* Two different instants in a single upload. Next picture has a thin progressive line. */
    for (i = 0; i < 8; i++) {
        for (j = 0; j < 256; j++) {
            blocks[i][j] = j & 16 ? 220 : 40;
        }
    }
    ffxMovieUpload(blocks, 4, 2, 0, 1);
    for (i = 0; i < 8; i++) {
        for (j = 0; j < 256; j++) {
            blocks[i][j] = j / 16 == 6 ? 200 : 80;
        }
    }
    ffxMovieUpload(blocks, 4, 2, 32, 0);
    CHECK(gsMovieField(&d, 0) == 2 && gsMovieField(&d, 0x2000) == 1);
    d.dispfb2++;
    CHECK(!gsMovieField(&d, 0));
    d.dispfb2--;
    d.pmode = 0x8067;
    CHECK(!gsMovieField(&d, 0));
    d.pmode = 0x42;
    d.smode2 = 3;
    CHECK(!gsMovieField(&d, 0));
    d.smode2 = 1;
    ffxVsyncCount += 5;
    CHECK(!gsMovieField(&d, 0));

    gsWritePixel(PSMCT24, 0, 1, 0, 0, 0x0102FE);
    gsWritePixel(PSMCT24, 0, 1, 0, 1, 0xFE0103);
    gsWritePixel(PSMCT24, 0, 1, 0, 2, 0x0401FF);
    gsWritePixel(PSMCT24, 0, 1, 0, 30, 0x070503);
    gsReadDisplay(&d, &picture);
    CHECK(picture.height == 32 && pixels[1][0] == 0xFFFE0103);
    d.field = 1;
    gsDescribeDisplay(&gpu, &d);
    CHECK(gpu.uniforms[7] == 1);
    gsReadDisplay(&d, &picture);
    CHECK(pixels[0][0] == 0xFF0102FE && pixels[1][0] == 0xFF0302FF && pixels[31][0] == 0xFF070503);
    d.field = 2;
    gsReadDisplay(&d, &picture);
    CHECK(pixels[0][0] == 0xFFFE0103 && pixels[1][0] == pixels[0][0]);
    return 0;
}

/* Two adjacent intra macroblocks, constant Y/Cb/Cr 128. Table B-15,
 * zero DC differences, EOB, address increment one between blocks. */
static int intraPicture(void)
{
    static const u8 packed[16] = { 0xC6, 0x8D, 0x1A, 0x30, 0xC3, 0x71, 0xA3, 0x46, 0x8C, 0x30, 0xC0 };
    u32 packet[8] = { 0x70000001 };
    u32 control = 0x01200000, out[513] = { 0 };
    int i;

    ipuReset();
    memcpy(packet + 4, packed, sizeof(packed));
    vifDma(&(FfxDma){ FFX_DMA_TO_IPU, 1, 0, packet, 0 });
    ipuCommand(0x10010000, &control);
    CHECK((control & 0xC000) == 0x8000);
    ipuOutput(out, 128);
    for (i = 0; i < 512; i++) {
        CHECK(out[i] == 0x80828282);
    }
    CHECK(out[512] == 0);
    return 0;
}

static int displayPages(void)
{
    FfxDisplayState d = { .pmode = 1, .dispfb1 = (1ull << 9) | 2, .display1 = (31ull << 44) | (63ull << 32) };
    GsDisplay display;
    GsPages pages = { 0 };

    gsDescribeDisplay(&display, &d);
    gsDisplayPages(&pages, &display);
    CHECK(pages.bits[0] == 4 && !pages.bits[1]);
    d.pmode = 3;
    d.dispfb2 = d.dispfb1 | (1ull << 43);
    d.display2 = d.display1;
    gsScale = 3;
    gsDescribeDisplay(&display, &d);
    gsDisplayPages(&pages, &display);
    CHECK(pages.bits[0] == 12);
    gsScale = 1;
    d.pmode = 2;
    d.dispfb2 = 511 | (1ull << 9) | (2047ull << 32);
    pages = (GsPages){ 0 };
    gsDescribeDisplay(&display, &d);
    gsDisplayPages(&pages, &display);
    CHECK(pages.bits[0] == 1ull << 30 && pages.bits[7] == 1ull << 63);
    return 0;
}

static int samplePages(void)
{
    GsState s = { 0 };
    GsPages pages = { 0 };

    s.tpsm = PSMT8;
    s.tw = 7;
    s.th = 6;
    s.tbw0 = 2;
    s.tbp0 = GS_BLOCKS - 32;
    gsSamplePages(&pages, &s, 1);
    CHECK(!gsPagesMeet(&pages, &pages));
    s.mmin = 2;
    s.mxl = 1;
    s.tbp1 = 64;
    s.tbw1 = 2;
    gsSamplePages(&pages, &s, 1);
    CHECK(pages.bits[0] == 4 && !pages.bits[7]);
    s.wms = 3;
    s.minu = 127;
    s.maxu = 128;
    gsSamplePages(&pages, &s, 1);
    CHECK(pages.bits[0] == 5 && pages.bits[7] == 1ull << 63);
    return 0;
}

/* A row read through the page tables is what the pixels read one by one are, also across pages and the end of the memory. */
static int rows(void)
{
    static const u32 formats[] = { PSMCT32, PSMCT24, PSMCT16, PSMCT16S, PSMT8, PSMT4, PSMT8H, PSMT4HL, PSMT4HH, PSMZ32, PSMZ24, PSMZ16, PSMZ16S };
    static u32 row[600];

    for (u32 i = 0; i < GS_WORDS; i++) {
        gsMemory[i] = i * 2654435761u ^ i >> 7;
    }
    for (u32 f = 0; f < sizeof(formats) / sizeof(*formats); f++) {
        for (u32 n = 0; n < 200; n++) {
            u32 bp = n * 7919 % GS_BLOCKS, bw = n % 17, x = n * 37 % 300, y = n * 91 % 700, count = n * 3 + 1;

            gsReadRow(formats[f], bp, bw, x, y, count, row);
            for (u32 i = 0; i < count; i++) {
                CHECK(row[i] == gsReadPixel(formats[f], bp, bw, x + i, y));
            }
        }
    }
    memset(gsMemory, 0, GS_WORDS * 4);
    return 0;
}

int main(void)
{
    /* A V4-32 UNPACK spans transfers while VIF1 gets a separate command. */
    u32 start[] = { 0x01000101, 0x6C0200FF, 1, 2 };
    u32 other[] = { 0x01000101, 0x60010000, 7, 0x50000001, 42, 1, 2, 3 };
    u32 end[] = { 3, 4, 5, 6, 7, 8, 0, 0 };
    u32 chain[] = { 0x70000001, 0, 0, 0x4A0201FF, 10, 11, 12, 13 };
    GsWindow window = { 0, 0, 0, 0, 64, 64 };
    GsVertex vertices[] = { { 16, 24, 10, { 128, 0, 0, 128 } }, { 80, 24, 10 }, { 16, 88, 10 } };
    GsPixel old = { 0, 2 }, pixel;

    CHECK(!rows());
    CHECK(!samplePages());
    CHECK(!displayPages());
    CHECK(!movieFields());
    CHECK(!intraPicture());
    vifReset();
    vifDma(&(FfxDma){ FFX_DMA_VIF0, 0, 0, start, 1 });
    vifDma(&(FfxDma){ FFX_DMA_VIF1, 0, 0, other, 2 });
    vifDma(&(FfxDma){ FFX_DMA_VIF0, 0, 0, end, 2 });
    CHECK(vu0_data_mem[255].u[0] == 1 && vu0_data_mem[255].u[3] == 4);
    CHECK(vu0_data_mem[0].u[0] == 5 && vu0_data_mem[0].u[3] == 8 && direct == 42);
    vifDma(&(FfxDma){ FFX_DMA_VIF0, 1, 0, chain, 0, 1 });
    CHECK(code[1022] == 10 && code[1023] == 11 && code[0] == 12 && code[1] == 13);

    state.flags = GS_AA_LINE | GS_Z_WRITE;
    state.zpsm = PSMZ32;
    state.alpha = 0x44;      /* (source - destination) * source alpha + destination */
    vertices[1].rgba[0] = vertices[2].rgba[0] = 128;
    vertices[1].rgba[3] = vertices[2].rgba[3] = 128;
    CHECK(gsSetup(&prim, GS_LINE, vertices, 0, &state, &window));
    pixel = gsDraw(old, 2, 1);
    CHECK(pixel.color == 0x40000040 && pixel.z == old.z);
    CHECK(gsDraw(old, 2, 2).color == pixel.color);
    state.flags = GS_AA_TRIANGLE | GS_Z_WRITE;
    CHECK(gsSetup(&prim, GS_TRIANGLE, vertices, 0, &state, &window));
    pixel = gsDraw(old, 2, 1);
    CHECK(pixel.color == 0x40000040 && pixel.z == old.z);
    pixel = gsDraw(old, 2, 2);
    CHECK(pixel.color == 0x80000080 && pixel.z == 10);
    return 0;
}
