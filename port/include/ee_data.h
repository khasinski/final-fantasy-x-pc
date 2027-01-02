#ifndef EE_DATA_H
#define EE_DATA_H

/* The data of the original executable, and addresses of the PS2 on a host. See docs/DATA.md. */

/* 48 MB for addresses from 0: main memory, and the devkit memory above it that some debug code names. */
#define FFX_IMAGE_SIZE 0x3000000u
extern unsigned char ffxImage[];

/* Dedicated host-allocated shadow arena for detailed character models (outside PS2 32 MB RAM). */
#define FFX_SHADOW_BASE 0x08000000u
#define FFX_SHADOW_SIZE 0x01400000u /* 20 MB: 10 figures x 2 MB */
extern unsigned char *ffxShadowMem;
unsigned char *ffxShadowEnsure(void);

/* Fill the variables from the user's own copy of the executable. Returns 0, or a message if the file is not the PAL version. */
const char *ffxLoadExecutable(const void *file, unsigned long long size);
const char *ffxLoadExecutableFile(const char *path);

/* The host address for a 32-bit PS2 address and the other way round. Hardware addresses stay as they are. */
void *ffxHostAddress(unsigned int address);
unsigned int ffxEeAddress(const void *pointer);
int ffxFindEeAddress(const void *pointer, unsigned int *address);      /* the same; 0 if the pointer has none */

/* include/ffx/disc_ptr.h leaves these to the host. */
#define DISC_PTR(type, word) ((type *)ffxHostAddress((unsigned int)(word)))
#define DISC_ADDR(pointer) ffxEeAddress((const void *)(uptr)(pointer))

#endif
