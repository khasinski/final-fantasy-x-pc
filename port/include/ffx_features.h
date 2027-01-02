#ifndef FFX_FEATURES_H
#define FFX_FEATURES_H

/* Runtime Quality-of-Life features and optional original bugfixes.
 * Accessible from src/game/ (-std=gnu89), port/overlays/ (-std=gnu89), and port/ (-std=gnu11).
 *
 * All fields default to 0 (vanilla PS2 behavior) so deterministic regression tests
 * (--pad, --clock, headless) remain 100% bit-identical. In interactive --window play,
 * settings.ini populates these fields; CLI flags override settings.ini for the run. */

enum {
    FFX_ENCOUNTERS_NORMAL = 0,
    FFX_ENCOUNTERS_NONE   = 1,
    FFX_ENCOUNTERS_MORE   = 2,
    FFX_ENCOUNTERS_COUNT  = 3
};

typedef struct FfxFeatures {
    /* Quality of Life */
    int cutsceneSkip;       /* allow F5 / Start+Select cutscene fast-forward & dialogue skip */
    int encounters;         /* FFX_ENCOUNTERS_*: 0=Normal, 1=None, 2=More (3x) */
    int sharedAp;           /* all joined party members receive battle AP */
    int alwaysSensor;       /* always display enemy HP/MP/weaknesses in battle */
    int autosave;           /* write backup save on major map/event transitions */
    int pal60;              /* 60 Hz pacing for PAL disc (NTSC speed, pitch-correct audio) */
    int fastSphereGrid;     /* faster Sphere Grid cursor/node homing */
    int lightningHud;       /* show Thunder Plains lightning dodge streak on HUD */
    int capture10x;         /* Monster Arena capture counts 10 per fiend (max 10) */
    int boostDrops;         /* 100% post-battle item drop rate when enemy has a drop */
    int luluOverdriveFix;   /* lift Lulu Fury spell power penalty & allow Magic Booster */
    int forceHighPoly;      /* load high-poly cutscene models (c101-c108) for party + Seymour */
    int weddingYuna;        /* mod: replace Yuna with her Bevelle wedding dress model (c121) */
    int fieldYuna;          /* mod: play as Yuna on field maps (combines with weddingYuna) */
    int autoBattle;         /* auto-select physical attack on party turns in battle (F7 toggle) */

    /* Optional Original Bugfixes */
    int bugfixes;           /* master toggle: 0=Vanilla, 1=Recommended Fixes */
    int fixBlastPunch;      /* overlay 09230: detach particle node before re-init */
    int fixDeltaAttack;     /* overlays 09559/09655/09711/09712: pass actor instead of Chr* */
    int fixOpuVran;         /* opu_vran: keep w RNG state instead of restoring z seed */
    int fixMoviePack;       /* SaMovPackDecodedToU8: pack 12 groups (1 macroblock), not 24 */
    int fixUnderwaterSfx;   /* map 32 battle: keep se008028.sep in SndSepClearMask */
    int fixMiscBugs;        /* TOBtlDrawStatusWin, Sg_EventjumpInit, yiPalette_Update, MsScaleAboutPoint */
    int fixWidescreenChr;   /* widen character clip frustum & screen bounds in 16:9 / 21:9 */
    int fixFpuClamp;        /* EE-safe NaN/Inf/div-by-zero guards in cloth, polar math & geometry */
    int fixAuronPonytail;   /* c045 M3 Parts 2..5: shift ponytail UVs onto black hair strip */
    int fixHiddenWeapon;    /* event 325: hide Auron's bound weapon when Auron is event-hidden */
    int fixSeymourWedding;  /* c122 + c044 remap: keep high-poly jaw & fingers in rest pose */
    int fixKimahriPoint;    /* event 206: point Kimahri along the crystal path toward Yuna */
    int fixKimahriHair;     /* c004 M0 Part 10: hide two stray hair spike triangles (v=1379..1390) */
} FfxFeatures;

/* Bitmask of features explicitly set on the command line (so CLI overrides settings.ini). */
enum {
    FFX_CLI_CUTSCENE_SKIP      = 1 << 0,
    FFX_CLI_ENCOUNTERS         = 1 << 1,
    FFX_CLI_SHARED_AP          = 1 << 2,
    FFX_CLI_ALWAYS_SENSOR      = 1 << 3,
    FFX_CLI_AUTOSAVE           = 1 << 4,
    FFX_CLI_PAL60              = 1 << 5,
    FFX_CLI_FAST_SPHERE        = 1 << 6,
    FFX_CLI_LIGHTNING_HUD      = 1 << 7,
    FFX_CLI_BUGFIXES           = 1 << 8,
    FFX_CLI_CAPTURE_10X        = 1 << 9,
    FFX_CLI_BOOST_DROPS        = 1 << 10,
    FFX_CLI_LULU_OVERDRIVE     = 1 << 11,
    FFX_CLI_HIGH_POLY          = 1 << 12,
    FFX_CLI_FIX_WIDESCREEN_CHR = 1 << 13,
    FFX_CLI_FIX_FPU            = 1 << 14,
    FFX_CLI_WEDDING_YUNA       = 1 << 15,
    FFX_CLI_FIELD_YUNA         = 1 << 16,
    FFX_CLI_AUTO_BATTLE        = 1 << 17
};

extern FfxFeatures ffxFeatures;
extern unsigned int ffxCliFeatureMask;

/* Live runtime state updated during gameplay */
extern volatile int ffxCutsceneSkipActive;  /* 1 while actively skipping a cutscene */
extern volatile int ffxInCutscene;          /* 1 when currently in a skippable cutscene */
extern volatile int ffxPauseSkipPrompt;     /* 1 while TkMenuPause shows the Skip Cutscene prompt */
extern volatile int ffxInThunderPlains;     /* 1 when player is on a Thunder Plains lightning map */
extern volatile int ffxLightningTotal;      /* total lightning strikes dodged */
extern volatile int ffxLightningStreak;     /* current consecutive lightning dodge streak */
extern volatile int ffxLightningBest;       /* best consecutive lightning dodge streak */
extern volatile int ffxHudToastTicks;       /* remaining vsyncs to display ffxHudToastText */
extern char ffxHudToastText[64];            /* temporary HUD status message (e.g. QUICKSAVED) */
extern volatile int ffxFreeCamOn;           /* 1 while free-flight camera is active (F8 toggle) */
extern volatile int ffxPerfmonOn;           /* 1 while live performance telemetry HUD is active (F4 toggle) */
extern volatile int ffxPauseSpriteDraw;     /* 1 while TkMenuPause kicks the PAUSE sprite (0x1FD) */
extern volatile int ffxPauseSnapStrip;      /* 0..12 while TkMn2DrawScreenStrips kicks strip i, -1 otherwise */

void ffxHwCapturePauseScreen(unsigned int fbpPages);
void ffxHwReleasePauseScreen(void);

void ffxFeaturesSetBugfixes(int on);
int ffxFeaturesParseEncounters(const char *text);
void ffxHudToast(const char *text);
void ffxCutsceneSkipToggle(void);
void ffxCutsceneSkipStop(void);
void ffxCutsceneSkipUpdate(int eventId, int inBattle, int inMenu, int playerControlled);
void AtelCloseUnwaitedSubtitles(void);
void ffxSoundWantSpeechLevel(int on);
int ffxSoundGetSpeechLevel(void);
void ffxSoundSetMixVolumes(int music, int voice, int sfx, int fmv); /* 0..100 each */
void ffxAutosaveUpdate(int eventId, int mapId, int inBattle, int inMovie, int inMenu);
void ffxQuickSaveRequest(void);
void ffxQuickSaveUpdate(int eventId, int mapId, int inBattle, int inMovie, int inMenu);
void ffxQuickLoadRequest(void);
void ffxQuickLoadUpdate(void);
void ffxSaveSphereRequest(void);
void ffxSaveSphereUpdate(int eventId, int mapId, int inBattle, int inMovie, int inMenu);
void ffxAutoBattleToggle(void);
void ffxFreeCamToggle(void);
void ffxFreeCamDrive(float forward, float right, float up, float yawDelta, float pitchDelta, int speedStep);
int ffxFreeCamApply(float *m);
int ffxFreeCamPos(float *xyz);
void ffxLightningUpdate(int eventId);
int ffxHiPolyLoadSysMotions(unsigned int sector, unsigned int storedBytes, int compressed, const signed char tblIndex[8], unsigned int out[8][128]);

#endif
