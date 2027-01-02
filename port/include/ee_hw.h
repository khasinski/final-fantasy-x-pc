#ifndef EE_HW_H
#define EE_HW_H

/* Fixed addresses of the PS2 in game code, see "Memory and registers" in docs/PLATFORM.md.
 *   EE_ADDR(0x01B00000)   pointer into the memory image
 *   EE_ADDR(0x70000000)   pointer into the scratchpad
 *   EE_ADDR(0x1000A000)   pointer to the storage of a hardware register. Take it again for every access: the call also
 *                         completes what an earlier write to a register has started.
 *   EE_INT                the same as a number, for code that calculates with addresses
 * The offset may be one past the end of a region. */

#include "ee_data.h"
#include "ee_ptr.h"

/* Only development builds of the game use the second heap, symbol names
 * and model work buffers above the normal image. */
#define FFX_DEVKIT_END 0x08000000u
#define FFX_DEVKIT_SIZE (FFX_DEVKIT_END - FFX_IMAGE_SIZE)

#define FFX_SCRATCHPAD 0x70000000u
#define FFX_SCRATCHPAD_SIZE 0x4000u
#ifdef _WIN32
/* COFF sections cannot request 16 KiB alignment. */
extern unsigned char ffxDevkitStorage[];
#define ffxDevkit ((unsigned char *)(((__UINTPTR_TYPE__)ffxDevkitStorage + 0x3FFF) & ~(__UINTPTR_TYPE__)0x3FFF))
extern unsigned char ffxScratchStorage[];
#define ffxScratchpad ((unsigned char *)(((__UINTPTR_TYPE__)ffxScratchStorage + 0x3FFF) & ~(__UINTPTR_TYPE__)0x3FFF))
#else
extern unsigned char ffxDevkit[FFX_DEVKIT_SIZE];
extern unsigned char ffxScratchpad[];
#endif

#define FFX_REGISTERS_SIZE 0x30000u
extern unsigned char ffxRegisters[];
void *ffxRegister(unsigned int address);      /* the storage alone, 0 if the address is not a register */

void *ffxHardware(unsigned int address);      /* port/platform/hardware.c */

static __inline__ void *ffxFixedAddress(unsigned int address)
{
    if (address < FFX_IMAGE_SIZE) {
        return ffxImage + address;
    }
    if (address < FFX_DEVKIT_END) {
        return ffxDevkit + (address - FFX_IMAGE_SIZE);
    }
    if (ffxShadowMem && address - FFX_SHADOW_BASE < FFX_SHADOW_SIZE) {
        return ffxShadowMem + (address - FFX_SHADOW_BASE);
    }
    if (address - FFX_SCRATCHPAD <= FFX_SCRATCHPAD_SIZE) {
        return ffxScratchpad + (address - FFX_SCRATCHPAD);
    }
    if (address >= 0x10000000u && address < 0x13000000u) {
        return ffxHardware(address);
    }
    return (void *)(__UINTPTR_TYPE__)address;
}

#define EE_ADDR(address) ffxFixedAddress(address)
#define EE_INT(address) ((__UINTPTR_TYPE__)ffxFixedAddress(address))

/* For loops that wait for a variable which an interrupt handler changes. Without interrupts they would never end: time passes
 * in calls to the platform layer only. */
void ffxIdle(void);

/* An event script waits in this function of the script function tables (for the report) */
void ffxNoteScriptWait(unsigned int function, const void *actor);

#endif
