/* Disc-free register tests. The IO processor only supplies RAM and records interrupt requests. */
#include "iop.h"
#include <stdio.h>

_Alignas(16) u8 iopRam[IOP_RAM];
static int irqs;

void iopInterrupt(int irq)
{
    if (irq == IRQ_SPU) {
        irqs++;
    }
}

#define CHECK(test) do { if (!(test)) { fprintf(stderr, "line %d: %s\n", __LINE__, #test); return 1; } } while (0)

int main(void)
{
    s16 out[2];

    /* Core 1. With reverb writes disabled, the final delay reads a constant
     * from RAM. The center tap of the upsampler passes it through unchanged.
     * EVOL is signed Q15, whereas MVOL is a fixed volume shifted left once. */
    spuReset();
    spuWrite(0x5AA, 0x3000);
    for (int i = 0; i < 128; ++i) {
        spuWrite(0x5AC, 16384);
    }
    spuWrite(0x6E2, 0x3000); /* ESA low */
    spuWrite(0x788, 0x2000);
    spuWrite(0x78A, 0x2000);
    spuWrite(0x78C, 0x3200);
    spuWrite(0x78E, 0xCE00);
    for (int i = 0; i < 65; ++i) {
        spuSample(out);
    }
    CHECK(out[0] == 3200 && out[1] == -3200);
    spuWrite(0x78C, 0x4000);
    spuWrite(0x78E, 0x8000);
    spuSample(out);
    spuSample(out);
    CHECK(out[0] == 4096 && out[1] == -8192);

    spuReset();
    spuWrite(0x19E, 0x3000);
    spuWrite(0x59E, 0x3001);
    spuWrite(0x1AA, 0x3000);
    spuWrite(0x1AC, 123);
    CHECK(!irqs);
    spuWrite(0x19A, 0x40);
    spuWrite(0x59A, 0x40);
    spuWrite(0x5AA, 0x3000);
    CHECK(spuRead(0x5AC) == 123 && irqs == 1 && spuRead(0x7C2) == 4);
    spuWrite(0x5AC, 456);
    CHECK(irqs == 2 && spuRead(0x7C2) == 12);
    spuWrite(0x1AA, 0x3000);
    spuDmaStart(0, 0, 4, 1);
    CHECK(irqs == 2);
    spuWrite(0x19A, 0);
    CHECK(spuRead(0x7C2) == 8);
    spuWrite(0x19A, 0x40);
    spuWrite(0x1AA, 0x2FFF);
    spuDmaStart(0, 0, 4, 1);
    CHECK(irqs == 3 && spuRead(0x7C2) == 12);

    spuReset();
    spuWrite(0x19E, 0x3007);
    spuWrite(0x19A, 0x40);
    spuWrite(0x5C2, 0x3000);
    spuWrite(0x5A0, 1);
    CHECK(irqs == 4 && spuRead(0x7C2) == 4);
    spuWrite(0x59E, 0x800);
    spuWrite(0x59A, 0x40);
    spuSample(out);
    CHECK(irqs == 5 && spuRead(0x7C2) == 12);

    /* A loop address written before the start is used, also when the sample has no loop mark. Without it: the start. */
    for (int set = 0; set < 2; set++) {
        spuReset();
        spuWrite(0x5AA, 0x3000);
        for (int block = 0; block < 3; block++) {
            spuWrite(0x5AC, block == 2 ? 0x0300 : 0);
            for (int w = 0; w < 7; w++) {
                spuWrite(0x5AC, 0);
            }
        }
        spuWrite(0x404, 0x1000);
        spuWrite(0x5C2, 0x3000);
        if (set) {
            spuWrite(0x5C4, 0);
            spuWrite(0x5C6, 0x3010);
        }
        spuWrite(0x5A0, 1);
        CHECK(spuRead(0x5C6) == (set ? 0x3010 : 0x3000));
        for (int s = 0; s < 3 * 28 + 4; s++) {
            spuSample(out);
        }
        CHECK((spuRead(0x5CA) & ~7) == (set ? 0x3010 : 0x3000));
    }

    /* Verify HQ 32-bit float mixing + cubic interpolation mode produces non-silent bounded output */
    spuReset();
    spuSetQuality(SPU_QUALITY_HQ);
    CHECK(spuGetQuality() == SPU_QUALITY_HQ);
    /* Write a simple looping ADPCM block at SPU2 halfword address 0x3000 */
    spuWrite(0x5AA, 0x3000);
    spuWrite(0x5AC, 0x0600); /* shift 0, filter 0, flags = loop+repeat */
    for (int w = 0; w < 7; w++) {
        spuWrite(0x5AC, 0x7070);
    }
    spuWrite(0x788, 0x3FFF); /* Core 1 MVOLL */
    spuWrite(0x78A, 0x3FFF); /* Core 1 MVOLR */
    spuWrite(0x598, 0x0C00); /* Core 1 MMIX: dry voice L+R */
    spuWrite(0x588, 0x0001); /* Core 1 VMIXL voice 0 */
    spuWrite(0x590, 0x0001); /* Core 1 VMIXR voice 0 */
    spuWrite(0x400, 0x3FFF); /* Core 1 voice 0 VOLL */
    spuWrite(0x402, 0x3FFF); /* Core 1 voice 0 VOLR */
    spuWrite(0x404, 0x0800); /* Core 1 voice 0 PITCH (0.5x to exercise interpolation) */
    spuWrite(0x406, 0x000F); /* Core 1 voice 0 ADSR1: fastest attack */
    spuWrite(0x408, 0x0000); /* Core 1 voice 0 ADSR2 */
    spuWrite(0x5C2, 0x3000); /* Core 1 voice 0 SSA */
    spuWrite(0x5A0, 0x0001); /* Core 1 KON voice 0 */
    int nonZero = 0;
    for (int s = 0; s < 64; s++) {
        spuSample(out);
        if (out[0] != 0 || out[1] != 0) {
            nonZero = 1;
        }
    }
    CHECK(nonZero);
    spuSetQuality(SPU_QUALITY_EXACT);
    CHECK(spuGetQuality() == SPU_QUALITY_EXACT);
    return 0;
}
