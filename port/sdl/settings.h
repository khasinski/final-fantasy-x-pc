#ifndef FFX_SETTINGS_H
#define FFX_SETTINGS_H

/* What the player sets in the Escape menu, and the file that keeps it. See "Escape menu" in docs/PLATFORM.md. */
#include <stdint.h>

enum { PAD_BUTTONS = 16, PAD_KEYS = PAD_BUTTONS + 8, SETTINGS_PATH = 1024 };
enum { VSYNC_AUTO, VSYNC_ON, VSYNC_OFF, VSYNC_COUNT };
enum { SCALING_SMOOTH, SCALING_SHARP, SCALING_PIXELS, SCALING_COUNT };
enum { SHARPEN_OFF, SHARPEN_SUBTLE, SHARPEN_MEDIUM, SHARPEN_STRONG, SHARPEN_COUNT };
enum { BLOOM_OFF, BLOOM_SUBTLE, BLOOM_MEDIUM, BLOOM_STRONG, BLOOM_COUNT };
enum { COLOR_AUTHENTIC, COLOR_DEBAND, COLOR_SUBTLE, COLOR_VIVID, COLOR_COUNT };
enum { CRT_OFF, CRT_SCANLINES, CRT_TRINITRON, CRT_COUNT };
enum { AA_OFF, AA_FXAA, AA_FXAA_HIGH, AA_COUNT };
enum { ANISO_OFF, ANISO_4X, ANISO_8X, ANISO_COUNT };
enum { FPS_ORIGINAL, FPS_60, FPS_120, FPS_144, FPS_MONITOR, FPS_COUNT };
enum { ASPECT_COUNT = 5, RESOLUTION_COUNT = 5 };
enum { SPEED_COUNT = 6, VOLUME_STEPS = 20, VIBRATION_STEPS = 4, ENCOUNTERS_COUNT = 3, FIXED_DAMAGE_COUNT = 3 };
enum { PROMPTS_AUTO, PROMPTS_PLAYSTATION, PROMPTS_XBOX, PROMPTS_NINTENDO, PROMPTS_KEYBOARD, PROMPTS_COUNT };
/* Entries of pads[] besides SDL_GamepadButton: the triggers and unbound sentinel */
enum { PAD_UNBOUND = -1, PAD_LEFT_TRIGGER = 1000, PAD_RIGHT_TRIGGER };

typedef struct Settings {
    int aspect;                 /* FFX_ASPECT_* of platform.h */
    int wideHudEdge;            /* pin field minimap to widescreen edge (default 0 / OFF) */
    int resolution;             /* times the original, minus 1 */
    int fullscreen, vsync, scaling, software, showFps;
    int sharpen, bloom, colorGrade, crt, aniso, aa;
    int smoothPacing, cameraSmooth, fpsCap, interpolate;
    int volume;                 /* 0 to VOLUME_STEPS */
    int musicVolume, voiceVolume, sfxVolume, fmvVolume; /* 0 to VOLUME_STEPS */
    int mute, muteInBackground, turboNormalAudio;
    int speed;                  /* index of settingsSpeeds */
    int pal60;
    int pauseInBackground;
    int checkUpdates;           /* 1: check GitHub at most once per day for a newer release */
    int64_t lastUpdateCheck;    /* Unix timestamp (seconds) of the last background update check */
    char lastUpdateTag[64];     /* cached newer release tag from the last successful check */
    int buttonPrompts;          /* PROMPTS_* */
    int vibration;              /* 0 to VIBRATION_STEPS */
    /* Quality of Life */
    int cutsceneSkip, encounters, sharedAp, alwaysSensor, autosave, fastSphereGrid, lightningHud;
    int capture10x, boostDrops, luluOverdriveFix, forceHighPoly, weddingYuna, fieldYuna, autoBattle;
    /* Optional Original Bugfixes */
    int bugfixes, fixBlastPunch, fixDeltaAttack, fixOpuVran, fixMoviePack, fixUnderwaterSfx, fixMiscBugs;
    int fixWidescreenChr, fixFpuClamp, fixAuronPonytail, fixHiddenWeapon, fixSeymourWedding, fixKimahriPoint, fixKimahriHair;
    /* Debug & Cheats (all default 0 / OFF) */
    int dbgEngineDebug, dbgEffectDebug, dbgMenuDebugHud;
    int dbgBlitzCheats, dbgInvincible, dbgFreeMp, dbgAlwaysCrit, dbgFixedDamage, dbgApGil100x, dbgRareSteal, dbgFirstStrike;
    int keys[PAD_KEYS];         /* scancodes: libpad's 16 buttons, then both ends of right x, right y, left x, left y */
    int pads[PAD_BUTTONS];      /* SDL_GamepadButton or PAD_*_TRIGGER */
    int softResetKey;           /* SDL_Scancode or 0 (unbound); hold ~0.5s for PS2 soft reset */
    int softResetPad;           /* SDL_GamepadButton, PAD_*_TRIGGER, or PAD_UNBOUND (-1) */
    char disc[SETTINGS_PATH];   /* "": ask */
} Settings;

extern const Settings settingsDefaults;
extern const int settingsSpeeds[SPEED_COUNT];           /* percent */
extern const char *const settingsPadNames[PAD_KEYS];

/* Lines "name = value". What the file does not name stays; what makes no sense is ignored. 0 if there is a file. */
int settingsLoad(Settings *s, const char *path);
int settingsSave(const Settings *s, const char *path);  /* 0 on success; the old file stays otherwise */

#endif
