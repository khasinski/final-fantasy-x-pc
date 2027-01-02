#ifndef FFX_PLATFORM_H
#define FFX_PLATFORM_H

/* Internal interface between the files of the platform layer. See docs/PLATFORM.md. */
#include "common.h"
#include "region.h"
#include "ffx/types.h"
#include "ffx/dma_channel.h"

/* ---- options (main.c) ---- */
typedef struct FfxShot {
    const char *path;          /* a PNG file, or a folder for files with the number as their name */
    unsigned int vsync, every; /* every: again after so many vertical blanks, 0: once */
} FfxShot;

typedef struct FfxOptions {
    const char *disc;          /* disc image */
    const char *executable;    /* SCES_504.90, if it is not taken from the disc */
    const char *card;          /* folder that serves as the memory card in slot 1 */
    const char *padScript;
    const char *clock;         /* fixed date and time, YYYYMMDDhhmmss */
    unsigned int frames;       /* stop after this many swaps of the display buffer, 0: never */
    unsigned int vsyncs;       /* stop after this many vertical blanks, 0: never */
    unsigned int stateEvery;   /* sample memory for replay comparisons, 0: off */
    int checkHeap;             /* walk the main heap at every vertical blank */
    const char *probe;         /* disc inventory or a single event, map or battle, tests/scenes.py */
    unsigned int probeAt;
    int probeParty;
    int probeMax;
    const char *debugMenu;     /* CLI --debug-menu NAME: trigger an original debug menu or cheat */
    const char *effects;       /* run these effects in the first battle after effectStart: "3,5-9" */
    int eventEffects;          /* as effects of an event, not of a character's command */
    unsigned int effectActor;
    int loseBattle;            /* the party dies at effectStart */
    unsigned int effectTargets; /* one bit for each fighter */
    unsigned int effectStart;  /* vertical blank */
    unsigned int effectTime;   /* vertical blanks until an effect must have ended */
    int hangSeconds;           /* report a hang after this time without a vertical blank, 0: never */
    const char *renderer;      /* a module of port/include/renderer.h, or null */
    const char *sound;         /* iop, native, or null, see port/include/sound.h */
    int audioHq;               /* 32-bit float SPU2 mixing + cubic interpolation */
    const char *mods;          /* mods/ directory override (FFX_MODS) */
    const char *dumpTextures;  /* dump decoded RGBA textures as PNGs (--dump-textures / FFX_DUMP_TEXTURES) */
    unsigned int traceSound;   /* list the calls and the status of the driver from this vertical blank, 0: never */
    const char *wave;          /* the sound goes to this file */
    unsigned int renderFrom;   /* the renderer is switched on at this vertical blank */
    FfxShot shots[32];         /* pictures to write */
    unsigned int shotCount;
    unsigned int sparse;       /* draw only so many vertical blanks before each picture, 0: always */
    int nativeDisplay;         /* compose the picture with a graphics pipeline (default 1 on SDL GPU) */
    int sharpen;               /* CAS sharpening: 0 off, 1 subtle, 2 medium, 3 strong */
    int bloom;                 /* bloom glow: 0 off, 1 subtle, 2 medium, 3 strong */
    int colorGrade;            /* 0 authentic PS2, 1 deband, 2 subtle vibrance, 3 vivid */
    int crt;                   /* 0 off, 1 scanlines, 2 trinitron */
    int aniso;                 /* anisotropic texture filtering: 0 off, 1 4x, 2 8x */
    int aa;                    /* anti-aliasing: 0 off, 1 FXAA, 2 FXAA High */
    int smoothPacing;          /* precision frame pacing & presentation smoothing */
    int cameraSmooth;          /* camera matrix smoothing with cut detection */
    int fpsCap;                /* 0 original (50/60 Hz), 1 60 FPS, 2 120 FPS, 3 144 FPS, 4 monitor refresh */
    int interpolate;           /* sub-frame camera/character interpolation between logic vsyncs */
    const char *dumpVideo;     /* record MP4 video directly via ffmpeg pipe */
    unsigned int videoFrom;    /* start vertical blank for --dump-video */
    unsigned int videoEvery;   /* capture every N vertical blanks (default 1 = 50fps) */
    const char *textureList;
    unsigned textureAt;
    const char *tracePath;     /* what is drawn in one frame, as text */
    unsigned int trace;
    int window, fullscreen;    /* with FFX_SDL */
    int fast;                  /* a window does not wait for the time of a television */
    const char *menuKeys;      /* open the Escape menu at vertical blank menuAt and press these keys there */
    unsigned int menuAt;
    int aspect;                /* FFX_ASPECT_*, the shape of the picture */
    int wideHudEdge;           /* pin field minimap to widescreen edge instead of 4:3 safe area */
    int scale;                 /* internal resolution of the GPU renderer, 1 to FFX_SCALES times the original, 0: not chosen */
    int atelDebug;             /* enable embedded ATEL remote debug server */
    int atelDebugPort;         /* TCP port for ATEL remote debug server (default 19999) */
} FfxOptions;
extern FfxOptions ffxOptions;
void ffxStop(const char *reason);      /* prints how far the program came and exits */
extern unsigned int ffxFrameCount;     /* swaps of the display buffer */
/* ---- wide screens (wide.c), see docs/RENDERER.md ---- */
enum { FFX_SCALES = 5 };
enum { FFX_ASPECT_4_3, FFX_ASPECT_16_10, FFX_ASPECT_16_9, FFX_ASPECT_21_9, FFX_ASPECT_AUTO, FFX_ASPECTS };
extern const char *const ffxAspectNames[FFX_ASPECTS];
extern const float ffxAspects[FFX_ASPECTS];      /* width divided by height */
float ffxAspectValue(int aspect);                /* effective ratio (window ratio for FFX_ASPECT_AUTO) */
void ffxSetWindowAspect(float aspect);           /* called by SDL window on create/resize/present */
int ffxAspectSelect(const char *name);           /* 0 on success */
int ffxWideSwap(void);                           /* at a swap: is the finished frame a wide one? */
extern volatile int ffxPaused;         /* the player has stopped the game: no hang */

/* ---- log (log.c) ---- */
#define FFX_PRINTF(a, b) __attribute__((format(__printf__, a, b)))
void ffxLog(const char *format, ...) FFX_PRINTF(1, 2);
void ffxFatal(const char *format, ...) FFX_PRINTF(1, 2) __attribute__((noreturn));
/* Something that has no implementation. Logged the first time, counted, and listed when the program stops. */
typedef struct FfxStub {
    const char *name, *what;
    unsigned int calls;
    struct FfxStub *next;
} FfxStub;
void ffxStubCalled(FfxStub *stub);
void ffxStubSummary(void);
#define FFX_STUB(name, what) do { static FfxStub stub = { name, what, 0, 0 }; ffxStubCalled(&stub); } while (0)

/* ---- threads and time (kernel.c) ---- */
extern unsigned int ffxVsyncCount;
void ffxPoll(void);            /* called by every function that game code may call in a loop to wait for something */
void ffxWaitVsync(void);       /* the calling thread waits for the next vertical blank without giving up its turn */
int ffxInInterrupt(void);
void ffxKernelDump(void);

/* ---- what happens at a vertical blank, in this order ---- */
void ffxHardwareVsync(void);
void ffxCdVsync(void);
void ffxSifVsync(void);
void ffxPadVsync(void);
void ffxWatchGame(void);
void ffxEffectTest(void);
void ffxSceneTest(void);

/* ---- hardware (hardware.c) ---- */
void ffxDmaStart(int channel, const void *data, u32 quadwords, int chain);
void *ffxDmaAddress(u32 address);      /* host pointer for a MADR or TADR value */

/* ---- disc (disc.c) ---- */
enum { DISC_SECTOR = 2048 };
int ffxDiscOpen(const char *path);                                   /* 0 on success */
int ffxDiscCheck(const char *path);                                  /* 0: can be used, 1: no image, 2: unsupported disc */
int ffxDiscRead(u32 sector, u32 count, void *buffer);                /* 0 on success */
int ffxDiscFind(const char *path, u32 *sector, u32 *size);           /* a file of the ISO 9660 file system; 0 if found */
int ffxDiscFindExecutable(char *pathOut, size_t pathCap, u32 *sector, u32 *size, const FfxRegion **regionOut);

#endif
