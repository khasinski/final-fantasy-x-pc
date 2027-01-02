/* The program: options, loading of the data, the game's main function, and the report at the end. */
#include "platform.h"
#include "crash_report.h"
#include "atel_dbg.h"
#include "ffx_features.h"
#include "ffx_debug_menus.h"
#ifdef FFX_SDL
#include "sdl_host.h"
#include <SDL3/SDL.h>
#endif
#include "host.h"
#include "mods.h"
#include "renderer.h"
#include "sound.h"
#include "vu0_math.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

FfxOptions ffxOptions;
unsigned int ffxFrameCount;
volatile int ffxPaused;
Vu0Regs vu0_regs;

void Sg_Main(int argc, char **argv);

void ffxReport(void);

void ffxStop(const char *reason)
{
    ffxLog("stop: %s", reason);
    ffxAtelDbgShutdown();
    ffxReport();
    ffxStubSummary();
    ffxRendererReport();
    ffxSoundReport();
    fflush(stdout);
    fflush(stderr);
    _Exit(0);      /* other coroutines still have their stacks */
}

static void setupCrashFolder(char *out, size_t cap)
{
    const char *env = getenv("FFX_CRASH_DIR");
    char parent[1024];

    out[0] = 0;
    if (env && *env) {
        snprintf(out, cap, "%s", env);
        hostMakeDirectory(out);
        return;
    }
#ifdef _WIN32
    {
        const char *appdata = getenv("APPDATA");
        if (appdata && *appdata) {
            snprintf(parent, sizeof(parent), "%s\\ffx-pc", appdata);
            hostMakeDirectory(parent);
            snprintf(out, cap, "%s\\crashes", parent);
            hostMakeDirectory(out);
        }
    }
#elif defined(__APPLE__)
    {
        const char *home = getenv("HOME");
        if (home && *home) {
            snprintf(parent, sizeof(parent), "%s/Library/Application Support/ffx-pc", home);
            hostMakeDirectory(parent);
            snprintf(out, cap, "%s/crashes", parent);
            hostMakeDirectory(out);
        }
    }
#else
    {
        const char *home = getenv("HOME");
        if (home && *home) {
            snprintf(parent, sizeof(parent), "%s/.local/share/ffx-pc", home);
            hostMakeDirectory(parent);
            snprintf(out, cap, "%s/crashes", parent);
            hostMakeDirectory(out);
        }
    }
#endif
}

static void watch(void)
{
    static unsigned int last;
    static int seconds;
    unsigned int now = __atomic_load_n(&ffxVsyncCount, __ATOMIC_RELAXED);
    int paused = __atomic_load_n(&ffxPaused, __ATOMIC_RELAXED);

    seconds = now == last && !paused ? seconds + 1 : 0;
    last = now;
    if (seconds >= ffxOptions.hangSeconds) {
        ffxLog("hang: no vertical blank for %d seconds (vsync=%u, frame=%u)", seconds, now,
               __atomic_load_n(&ffxFrameCount, __ATOMIC_RELAXED));
        abort();
    }
}

static int ffxScaleSelect(const char *text)
{
    if (text[0] < '1' || text[0] > '0' + FFX_SCALES || text[1]) {
        return -1;
    }
    ffxOptions.scale = text[0] - '0';
    return 0;
}

static int parseLevel(const char *text, const char *const *names, int count)
{
    int i;

    if (text[0] >= '0' && text[0] < '0' + count && !text[1]) {
        return text[0] - '0';
    }
    for (i = 0; i < count; i++) {
        if (!strcmp(text, names[i])) {
            return i;
        }
    }
    return -1;
}

static void usage(void)
{
    puts("usage: ffx [options]\n"
         "  --disc PATH        disc image, or a folder that contains one          (FFX_DISC)\n"
         "  --exe PATH         override the game executable (PAL/USA/JP/JP-Intl/Intl) (FFX_EXE)\n"
         "  --card PATH        folder that serves as the memory card in slot 1     (FFX_CARD)\n"
         "  --pad PATH         script with button presses, see docs/PLATFORM.md    (FFX_PAD)\n"
         "  --clock TIME       fixed date and time, YYYYMMDDhhmmss\n"
         "  --frames N         stop after N frames\n"
         "  --vsyncs N         stop after N vertical blanks\n"
         "  --renderer NAME    hw: native GPU; gs: PS2 GS GPU; soft: CPU; null: none (FFX_RENDERER)\n"
         "  --sound NAME       iop: game driver; native: native C; null: silence   (FFX_SOUND)\n"
         "  --audio-hq         32-bit float SPU2 mixing and cubic interpolation    (FFX_AUDIO_HQ)\n"
         "  --mods PATH        folder with texture/audio/disc replacements         (FFX_MODS)\n"
         "  --dump-textures DIR  export decoded RGBA textures as PNGs for --mods   (FFX_DUMP_TEXTURES)\n"
         "  --trace-sound N    log calls and status of the sound driver from vertical blank N\n"
         "  --wav PATH         write the sound to a file\n"
         "  --window           show the picture; keys: see docs/RENDERER.md\n"
         "  --fullscreen       the same, on the whole screen\n"
         "  --aspect SHAPE     4:3, 16:10, 16:9, 21:9 or auto: scenes show more at the sides (FFX_ASPECT)\n"
         "  --wide-hud-edge    pin the field minimap to the widescreen edge (default: 4:3 safe area)\n"
         "  --scale N          internal resolution of the GPU renderer, 1 to 5 times the original   (FFX_SCALE)\n"
         "  --sharpen LEVEL    CAS sharpening: off, subtle, medium, strong (or 0-3)\n"
         "  --bloom LEVEL      bloom glow: off, subtle, medium, strong (or 0-3)\n"
         "  --color MODE       color polish: authentic, deband, subtle, vivid (or 0-3)\n"
         "  --crt MODE         CRT filter: off, scanlines, trinitron (or 0-2)\n"
         "  --aniso MODE       anisotropic texture filtering: off, 4x, 8x (or 0-2)\n"
         "  --aa MODE          anti-aliasing: off, fxaa, high (or 0-2)\n"
         "  --smooth-pacing    high-precision frame pacing for 60/120Hz displays\n"
         "  --camera-smooth    subtle camera matrix smoothing with cut detection\n"
         "  --fps-cap MODE     presentation refresh: original, 60, 120, 144, auto\n"
         "  --interpolate      interpolate camera and character transforms between logic ticks\n"
         "  --enhance          preset: --sharpen medium --bloom subtle --color subtle --aniso 8x\n"
         "  --fast             with a window: as fast as possible\n"
         "  --cutscene-skip    allow F5 / Start+Select to fast-forward cutscenes and dialogue\n"
         "  --encounters MODE  random encounters: normal, none or more (3x)\n"
         "  --shared-ap        all joined party members receive battle AP\n"
         "  --always-sensor    always show enemy HP, MP and weaknesses in battle\n"
         "  --autosave         write a backup save on map and event transitions\n"
         "  --pal60            run PAL disc at 60 Hz (NTSC speed)\n"
         "  --fast-sphere-grid faster Sphere Grid cursor and node homing\n"
         "  --lightning-hud    show Thunder Plains lightning dodge counter on HUD\n"
         "  --capture-10x      Monster Arena capture counts 10 per fiend (max 10)\n"
         "  --boost-drops      100% post-battle item drop rate when enemy has a drop\n"
         "  --lulu-overdrive   lift Lulu's Fury Overdrive damage penalty\n"
         "  --high-poly        use high-poly cutscene models (c101-c108) for party + Seymour\n"
         "  --bugfixes on|off  enable or disable optional fixes for original PS2 bugs\n"
         "  --fix-widescreen-chr  widen character clip frustum & screen bounds in 16:9 / 21:9\n"
         "  --fix-fpu          enable EE-safe NaN/Inf/div-by-zero guards in cloth & geometry\n"
         "  --menu N KEYS      with a window: open the Escape menu at vertical blank N, see docs/PLATFORM.md\n"
         "  --render-from N    draw nothing before vertical blank N\n"
         "  --screenshot N PATH    write the picture at vertical blank N as a PNG file\n"
         "  --screenshots N DIR    write a picture every N vertical blanks into a folder\n"
         "  --dump-video PATH      record MP4 video directly via ffmpeg\n"
         "  --video-from N         start --dump-video at vertical blank N (0)\n"
         "  --video-every N        capture every N vertical blanks for --dump-video (1 = 50fps)\n"
         "  --sparse           draw only what the pictures need: fast, but effects that need older frames are wrong\n"
         "  --list-textures N PATH  list texture and palette sources used from vertical blank N\n"
         "  --native-display   use a graphics pipeline for the final picture (default)\n"
         "  --no-native-display  use the compute shader for the final picture\n"
         "  --trace-gs N PATH  list what is drawn after vertical blank N in a file\n"
         "  --state-every N    report memory checksums at the first and every Nth vertical blank\n"
         "  --check-heap       stop as soon as the list of heap blocks is broken\n"
         "  --probe SPEC       list or try event:N, map:N or battle:N on a loaded save\n"
         "  --probe-at N       blank at which to start the probe (2050)\n"
         "  --probe-party      use the game's full debug party before a probe\n"
         "  --probe-max        max out party stats, abilities, aeons, items & gil before a probe\n"
         "  --debug-menu NAME  open an in-game debug menu or run a debug command (dev, boot, blitz, save, ...)\n"
         "  --blitz-cheats     enable Blitzball cheats (Lv 99 Aurochs, all 60 techs, max contracts)\n"
         "  --effects LIST     run these effects one after the other in a battle, see docs/OVERLAYS.md\n"
         "  --event-effects    ... as those of an event\n"
         "  --lose-battle      the party dies at --effect-start\n"
         "  --effect-actor N   ... as those of this fighter                         (0)\n"
         "  --effect-targets N ... for these fighters, one bit for each            (0x100000)\n"
         "  --effect-start N   ... from vertical blank N\n"
         "  --effect-time N    ... each for at most N vertical blanks              (7200)\n"
         "  --atel-debug       enable ATEL remote debug server on 127.0.0.1:19999 (FFX_ATEL_DEBUG)\n"
         "  --atel-debug-port N  enable ATEL remote debug server on 127.0.0.1:N   (FFX_ATEL_DEBUG_PORT)\n"
         "  --hang SECONDS     abort if no time passes for so long, 0: never       (30)");
}

static const char *value(int argc, char **argv, int *i)
{
    if (*i + 1 >= argc) {
        usage();
        exit(2);
    }
    return argv[++*i];
}

static void loadExecutable(void)
{
    u32 sector, size, sectors;
    void *data;
    const char *error;

    if (ffxOptions.executable) {
        error = ffxLoadExecutableFile(ffxOptions.executable);
    } else {
        char bootPath[256];

        if (ffxDiscFindExecutable(bootPath, sizeof(bootPath), &sector, &size, 0) != 0) {
            ffxFatal("no supported Final Fantasy X executable found on the disc");
        }
        sectors = (size + DISC_SECTOR - 1) / DISC_SECTOR;
        data = malloc((size_t)sectors * DISC_SECTOR);
        if (!data || ffxDiscRead(sector, sectors, data) != 0) {
            ffxFatal("cannot read %s from the disc", bootPath);
        }
        error = ffxLoadExecutable(data, size);
        free(data);
    }
    if (error) {
        fprintf(stderr, "ffx: %s\n", error);
        exit(1);
    }
    ffxLog("region: %s (%s, %u Hz)", ffxRegion->title, ffxRegion->elf, ffxRegion->vsyncHz);
}

static void game(void)
{
    static char name[64];
    static char *arguments[] = { name, 0 };

    snprintf(name, sizeof(name), "%s", ffxRegion->bootPath);
#ifdef FFX_SDL
    if (ffxOptions.window) {
        const char *error = sdlWindowOpen();

        if (error) {
            ffxFatal("no window: %s", error);
        }
    }
#endif
    Sg_Main(1, arguments);
    ffxStop("Sg_Main returned");
}

int main(int argc, char **argv)
{
    int i;

    ffxOptions = (FfxOptions){ .disc = getenv("FFX_DISC"), .executable = getenv("FFX_EXE"), .card = getenv("FFX_CARD"),
                               .padScript = getenv("FFX_PAD"), .effectTargets = 1u << 20, .effectTime = 7200, .probeAt = 2050, .hangSeconds = 30,
                               .renderer = getenv("FFX_RENDERER"), .sound = getenv("FFX_SOUND"), .nativeDisplay = 1, .videoEvery = 1,
                               .audioHq = getenv("FFX_AUDIO_HQ") && atoi(getenv("FFX_AUDIO_HQ")) != 0,
                               .mods = getenv("FFX_MODS"),
                               .dumpTextures = getenv("FFX_DUMP_TEXTURES"),
                               .atelDebug = getenv("FFX_ATEL_DEBUG") && atoi(getenv("FFX_ATEL_DEBUG")) != 0,
                               .atelDebugPort = getenv("FFX_ATEL_DEBUG_PORT") ? atoi(getenv("FFX_ATEL_DEBUG_PORT")) : 19999 };
    if (getenv("FFX_ATEL_DEBUG_PORT")) {
        ffxOptions.atelDebug = 1;
    }
    if (getenv("FFX_ASPECT") && ffxAspectSelect(getenv("FFX_ASPECT")) != 0) {
        fputs("ffx: FFX_ASPECT is none of 4:3, 16:10, 16:9, 21:9, auto\n", stderr);
        return 2;
    }
    if (getenv("FFX_SCALE") && ffxScaleSelect(getenv("FFX_SCALE")) != 0) {
        fputs("ffx: FFX_SCALE is not a number from 1 to 5\n", stderr);
        return 2;
    }
    int userArgs = 0;
    for (i = 1; i < argc; i++) {
        const char *a = argv[i];

#ifdef __APPLE__
        /* macOS LaunchServices passes -psn_0_... when launched from Finder/Dock. */
        if (!strncmp(a, "-psn_", 5)) {
            continue;
        }
#endif
        userArgs++;
        if (!strcmp(a, "--disc")) {
            ffxOptions.disc = value(argc, argv, &i);
        } else if (!strcmp(a, "--exe")) {
            ffxOptions.executable = value(argc, argv, &i);
        } else if (!strcmp(a, "--check-exe")) {
            const char *path = value(argc, argv, &i);
            const char *err = ffxLoadExecutableFile(path);

            if (err) {
                fprintf(stderr, "ffx: %s\n", err);
                return 1;
            }
            printf("region=%s title=\"%s\" elf=%s hz=%u audio_frames=%u field_ns=%u flags=0x%x\n",
                   ffxRegion->key, ffxRegion->title, ffxRegion->elf, ffxRegion->vsyncHz,
                   ffxRegion->audioFramesPerVsync, ffxRegion->fieldNs, ffxRegion->flags);
            return 0;
        } else if (!strcmp(a, "--card")) {
            ffxOptions.card = value(argc, argv, &i);
        } else if (!strcmp(a, "--pad")) {
            ffxOptions.padScript = value(argc, argv, &i);
        } else if (!strcmp(a, "--clock")) {
            ffxOptions.clock = value(argc, argv, &i);
        } else if (!strcmp(a, "--frames")) {
            ffxOptions.frames = (u32)strtoul(value(argc, argv, &i), 0, 0);
        } else if (!strcmp(a, "--vsyncs")) {
            ffxOptions.vsyncs = (u32)strtoul(value(argc, argv, &i), 0, 0);
        } else if (!strcmp(a, "--renderer")) {
            ffxOptions.renderer = value(argc, argv, &i);
        } else if (!strcmp(a, "--sound")) {
            ffxOptions.sound = value(argc, argv, &i);
        } else if (!strcmp(a, "--audio-hq")) {
            ffxOptions.audioHq = 1;
        } else if (!strcmp(a, "--mods")) {
            ffxOptions.mods = value(argc, argv, &i);
        } else if (!strcmp(a, "--dump-textures")) {
            ffxOptions.dumpTextures = value(argc, argv, &i);
        } else if (!strcmp(a, "--trace-sound")) {
            ffxOptions.traceSound = (u32)strtoul(value(argc, argv, &i), 0, 0);
        } else if (!strcmp(a, "--wav")) {
            ffxOptions.wave = value(argc, argv, &i);
        } else if (!strcmp(a, "--render-from")) {
            ffxOptions.renderFrom = (u32)strtoul(value(argc, argv, &i), 0, 0);
        } else if (!strcmp(a, "--screenshot") || !strcmp(a, "--screenshots")) {
            FfxShot *shot = &ffxOptions.shots[ffxOptions.shotCount++ % 32];

            shot->vsync = (u32)strtoul(value(argc, argv, &i), 0, 0);
            shot->every = a[12] ? shot->vsync : 0;
            shot->path = value(argc, argv, &i);
        } else if (!strcmp(a, "--window")) {
            ffxOptions.window = 1;
        } else if (!strcmp(a, "--fullscreen")) {
            ffxOptions.window = ffxOptions.fullscreen = 1;
        } else if (!strcmp(a, "--aspect")) {
            if (ffxAspectSelect(value(argc, argv, &i)) != 0) {
                usage();
                return 2;
            }
        } else if (!strcmp(a, "--wide-hud-edge")) {
            ffxOptions.wideHudEdge = 1;
        } else if (!strcmp(a, "--scale")) {
            if (ffxScaleSelect(value(argc, argv, &i)) != 0) {
                usage();
                return 2;
            }
        } else if (!strcmp(a, "--sharpen")) {
            static const char *const names[] = { "off", "subtle", "medium", "strong" };
            int v = parseLevel(value(argc, argv, &i), names, 4);

            if (v < 0) {
                usage();
                return 2;
            }
            ffxOptions.sharpen = v;
        } else if (!strcmp(a, "--bloom")) {
            static const char *const names[] = { "off", "subtle", "medium", "strong" };
            int v = parseLevel(value(argc, argv, &i), names, 4);

            if (v < 0) {
                usage();
                return 2;
            }
            ffxOptions.bloom = v;
        } else if (!strcmp(a, "--color")) {
            static const char *const names[] = { "authentic", "deband", "subtle", "vivid" };
            int v = parseLevel(value(argc, argv, &i), names, 4);

            if (v < 0) {
                usage();
                return 2;
            }
            ffxOptions.colorGrade = v;
        } else if (!strcmp(a, "--crt")) {
            static const char *const names[] = { "off", "scanlines", "trinitron" };
            int v = parseLevel(value(argc, argv, &i), names, 3);

            if (v < 0) {
                usage();
                return 2;
            }
            ffxOptions.crt = v;
        } else if (!strcmp(a, "--aniso")) {
            static const char *const names[] = { "off", "4x", "8x" };
            int v = parseLevel(value(argc, argv, &i), names, 3);

            if (v < 0) {
                usage();
                return 2;
            }
            ffxOptions.aniso = v;
        } else if (!strcmp(a, "--aa")) {
            static const char *const names[] = { "off", "fxaa", "high" };
            int v = parseLevel(value(argc, argv, &i), names, 3);

            if (v < 0) {
                usage();
                return 2;
            }
            ffxOptions.aa = v;
        } else if (!strcmp(a, "--smooth-pacing")) {
            ffxOptions.smoothPacing = 1;
        } else if (!strcmp(a, "--camera-smooth")) {
            ffxOptions.cameraSmooth = 1;
        } else if (!strcmp(a, "--fps-cap")) {
            const char *m = value(argc, argv, &i);
            static const char *const names[] = { "original", "60", "120", "144", "auto" };
            int v = !strcmp(m, "monitor") ? 4 : parseLevel(m, names, 5);

            if (v < 0) {
                usage();
                return 2;
            }
            ffxOptions.fpsCap = v;
        } else if (!strcmp(a, "--interpolate")) {
            ffxOptions.interpolate = 1;
        } else if (!strcmp(a, "--enhance") || !strcmp(a, "--enhanced")) {
            ffxOptions.sharpen = 2;
            ffxOptions.bloom = 1;
            ffxOptions.colorGrade = 2;
            ffxOptions.aniso = 2;
        } else if (!strcmp(a, "--dump-video")) {
            ffxOptions.dumpVideo = value(argc, argv, &i);
        } else if (!strcmp(a, "--video-from")) {
            ffxOptions.videoFrom = (u32)strtoul(value(argc, argv, &i), 0, 0);
        } else if (!strcmp(a, "--video-every")) {
            u32 every = (u32)strtoul(value(argc, argv, &i), 0, 0);
            ffxOptions.videoEvery = every ? every : 1;
        } else if (!strcmp(a, "--fast")) {
            ffxOptions.fast = 1;
        } else if (!strcmp(a, "--cutscene-skip")) {
            ffxFeatures.cutsceneSkip = 1;
            ffxCliFeatureMask |= FFX_CLI_CUTSCENE_SKIP;
        } else if (!strcmp(a, "--encounters")) {
            int mode = ffxFeaturesParseEncounters(value(argc, argv, &i));

            if (mode < 0) {
                usage();
                return 2;
            }
            ffxFeatures.encounters = mode;
            ffxCliFeatureMask |= FFX_CLI_ENCOUNTERS;
        } else if (!strcmp(a, "--shared-ap")) {
            ffxFeatures.sharedAp = 1;
            ffxCliFeatureMask |= FFX_CLI_SHARED_AP;
        } else if (!strcmp(a, "--always-sensor")) {
            ffxFeatures.alwaysSensor = 1;
            ffxCliFeatureMask |= FFX_CLI_ALWAYS_SENSOR;
        } else if (!strcmp(a, "--autosave")) {
            ffxFeatures.autosave = 1;
            ffxCliFeatureMask |= FFX_CLI_AUTOSAVE;
        } else if (!strcmp(a, "--pal60")) {
            ffxFeatures.pal60 = 1;
            ffxCliFeatureMask |= FFX_CLI_PAL60;
        } else if (!strcmp(a, "--fast-sphere-grid")) {
            ffxFeatures.fastSphereGrid = 1;
            ffxCliFeatureMask |= FFX_CLI_FAST_SPHERE;
        } else if (!strcmp(a, "--lightning-hud")) {
            ffxFeatures.lightningHud = 1;
            ffxCliFeatureMask |= FFX_CLI_LIGHTNING_HUD;
        } else if (!strcmp(a, "--capture-10x")) {
            ffxFeatures.capture10x = 1;
            ffxCliFeatureMask |= FFX_CLI_CAPTURE_10X;
        } else if (!strcmp(a, "--boost-drops")) {
            ffxFeatures.boostDrops = 1;
            ffxCliFeatureMask |= FFX_CLI_BOOST_DROPS;
        } else if (!strcmp(a, "--lulu-overdrive")) {
            ffxFeatures.luluOverdriveFix = 1;
            ffxCliFeatureMask |= FFX_CLI_LULU_OVERDRIVE;
        } else if (!strcmp(a, "--high-poly")) {
            ffxFeatures.forceHighPoly = 1;
            ffxCliFeatureMask |= FFX_CLI_HIGH_POLY;
        } else if (!strcmp(a, "--wedding-yuna")) {
            ffxFeatures.weddingYuna = 1;
            ffxCliFeatureMask |= FFX_CLI_WEDDING_YUNA;
        } else if (!strcmp(a, "--field-yuna")) {
            ffxFeatures.fieldYuna = 1;
            ffxCliFeatureMask |= FFX_CLI_FIELD_YUNA;
        } else if (!strcmp(a, "--auto-battle")) {
            ffxFeatures.autoBattle = 1;
            ffxCliFeatureMask |= FFX_CLI_AUTO_BATTLE;
        } else if (!strcmp(a, "--bugfixes")) {
            const char *mode = value(argc, argv, &i);

            if (!strcmp(mode, "on") || !strcmp(mode, "1")) {
                ffxFeaturesSetBugfixes(1);
            } else if (!strcmp(mode, "off") || !strcmp(mode, "0")) {
                ffxFeaturesSetBugfixes(0);
            } else {
                usage();
                return 2;
            }
            ffxCliFeatureMask |= FFX_CLI_BUGFIXES;
        } else if (!strcmp(a, "--fix-widescreen-chr")) {
            ffxFeatures.fixWidescreenChr = 1;
            ffxCliFeatureMask |= FFX_CLI_FIX_WIDESCREEN_CHR;
        } else if (!strcmp(a, "--fix-fpu")) {
            ffxFeatures.fixFpuClamp = 1;
            ffxCliFeatureMask |= FFX_CLI_FIX_FPU;
        } else if (!strcmp(a, "--menu")) {
            ffxOptions.menuAt = (u32)strtoul(value(argc, argv, &i), 0, 0);
            ffxOptions.menuKeys = value(argc, argv, &i);
        } else if (!strcmp(a, "--sparse")) {
            ffxOptions.sparse = 8;
        } else if (!strcmp(a, "--list-textures")) {
            ffxOptions.textureAt = (u32)strtoul(value(argc, argv, &i), 0, 0);
            ffxOptions.textureList = value(argc, argv, &i);
        } else if (!strcmp(a, "--native-display")) {
            ffxOptions.nativeDisplay = 1;
        } else if (!strcmp(a, "--no-native-display")) {
            ffxOptions.nativeDisplay = 0;
        } else if (!strcmp(a, "--trace-gs")) {
            ffxOptions.trace = (u32)strtoul(value(argc, argv, &i), 0, 0);
            ffxOptions.tracePath = value(argc, argv, &i);
        } else if (!strcmp(a, "--state-every")) {
            ffxOptions.stateEvery = (u32)strtoul(value(argc, argv, &i), 0, 0);
        } else if (!strcmp(a, "--check-heap")) {
            ffxOptions.checkHeap = 1;
        } else if (!strcmp(a, "--probe")) {
            ffxOptions.probe = value(argc, argv, &i);
        } else if (!strcmp(a, "--probe-at")) {
            ffxOptions.probeAt = (u32)strtoul(value(argc, argv, &i), 0, 0);
        } else if (!strcmp(a, "--probe-party")) {
            ffxOptions.probeParty = 1;
        } else if (!strcmp(a, "--probe-max")) {
            ffxOptions.probeParty = 1;
            ffxOptions.probeMax = 1;
        } else if (!strcmp(a, "--debug-menu")) {
            ffxOptions.debugMenu = value(argc, argv, &i);
        } else if (!strcmp(a, "--blitz-cheats")) {
            ffxDebugFlags.blitzCheats = 1;
        } else if (!strcmp(a, "--effects")) {
            ffxOptions.effects = value(argc, argv, &i);
        } else if (!strcmp(a, "--lose-battle")) {
            ffxOptions.loseBattle = 1;
        } else if (!strcmp(a, "--effect-actor")) {
            ffxOptions.effectActor = (u32)strtoul(value(argc, argv, &i), 0, 0);
        } else if (!strcmp(a, "--effect-targets")) {
            ffxOptions.effectTargets = (u32)strtoul(value(argc, argv, &i), 0, 0);
        } else if (!strcmp(a, "--effect-start")) {
            ffxOptions.effectStart = (u32)strtoul(value(argc, argv, &i), 0, 0);
        } else if (!strcmp(a, "--effect-time")) {
            ffxOptions.effectTime = (u32)strtoul(value(argc, argv, &i), 0, 0);
        } else if (!strcmp(a, "--event-effects")) {
            ffxOptions.eventEffects = 1;
        } else if (!strcmp(a, "--atel-debug")) {
            ffxOptions.atelDebug = 1;
        } else if (!strcmp(a, "--atel-debug-port")) {
            ffxOptions.atelDebug = 1;
            ffxOptions.atelDebugPort = atoi(value(argc, argv, &i));
        } else if (!strcmp(a, "--hang")) {
            ffxOptions.hangSeconds = atoi(value(argc, argv, &i));
        } else {
            usage();
            return 2;
        }
    }
#ifdef FFX_SDL
    /* started without a word, from a file manager: play */
    ffxOptions.window |= userArgs == 0;
    if (ffxOptions.window) {
        int interactive = !ffxOptions.padScript && !ffxOptions.clock;

        sdlSettingsStart(interactive);
        if (!ffxOptions.disc && interactive) {
            ffxOptions.disc = sdlAskDisc();
            if (!ffxOptions.disc) {
                return 1;
            }
        }
    }
#endif
    if (!ffxOptions.disc) {
        usage();
        return 2;
    }
    if (ffxOptions.shotCount > 32) {
        fputs("ffx: too many pictures, use --screenshots\n", stderr);
        return 2;
    }
    if (ffxRendererSelect(ffxOptions.renderer ? ffxOptions.renderer : ffxOptions.window ? "hw" : "null") != 0) {
        fprintf(stderr, "ffx: there is no renderer %s\n", ffxOptions.renderer);
        return 2;
    }
    if (ffxSoundSelect(ffxOptions.sound ? ffxOptions.sound : ffxOptions.window || ffxOptions.wave ? "iop" : "null") != 0) {
        fprintf(stderr, "ffx: there is no sound system %s\n", ffxOptions.sound);
        return 2;
    }
    ffxSoundSetHq(ffxOptions.audioHq);
    ffxModsInit(ffxOptions.mods, argc > 0 ? argv[0] : NULL);
    if (ffxModsEnabled()) {
        ffxLog("mods: active from %s", ffxModsDir());
    }
    if (ffxOptions.dumpTextures && *ffxOptions.dumpTextures) {
        ffxModTextureDumpInit(ffxOptions.dumpTextures);
        if (ffxModTextureDumpEnabled()) {
            atexit(ffxModTextureDumpReport);
            ffxLog("mods: dumping textures to %s/textures", ffxOptions.dumpTextures);
        }
    }
    if (ffxDiscOpen(ffxOptions.disc) != 0) {
        fprintf(stderr, "ffx: no disc image at %s\n", ffxOptions.disc);
        return 1;
    }
    if (ffxOptions.card && hostMakeDirectory(ffxOptions.card) != 0) {
        fprintf(stderr, "ffx: cannot create the folder %s\n", ffxOptions.card);
        return 1;
    }
    loadExecutable();
    if (ffxOptions.atelDebug && ffxAtelDbgInit(ffxOptions.atelDebugPort) != 0) {
        fprintf(stderr, "ffx: failed to start ATEL debug server on port %d\n", ffxOptions.atelDebugPort);
        return 1;
    }
    {
        char crashDir[1024], prevReport[1024], scaleText[16];

#ifndef FFX_VERSION
#define FFX_VERSION "dev"
#endif

        ffxCrashInstall(FFX_VERSION);
        setupCrashFolder(crashDir, sizeof(crashDir));
        if (crashDir[0]) {
            if (ffxCrashTakePreviousReport(crashDir, prevReport, (unsigned)sizeof(prevReport))) {
                ffxLog("previous crash report: %s", prevReport);
#ifdef FFX_SDL
                if (ffxOptions.window && !ffxOptions.padScript && !ffxOptions.clock) {
                    char msg[1280];
                    snprintf(msg, sizeof(msg),
                             "Final Fantasy X crashed during the previous run.\n\nCrash report saved to:\n%s\n\nPlease attach this file when reporting the issue.",
                             prevReport);
                    SDL_ShowSimpleMessageBox(SDL_MESSAGEBOX_INFORMATION, "Final Fantasy X — Previous Crash Report", msg, NULL);
                }
#endif
            }
            ffxCrashSetOutput(crashDir, NULL);
        }
        ffxCrashSetContext("Region", ffxRegion ? ffxRegion->title : "unknown");
        ffxCrashSetContext("ELF", ffxRegion ? ffxRegion->elf : "unknown");
        ffxCrashSetContext("Renderer", ffxOptions.renderer ? ffxOptions.renderer : (ffxOptions.window ? "hw" : "null"));
        ffxCrashSetContext("Sound", ffxOptions.sound ? ffxOptions.sound : (ffxOptions.window || ffxOptions.wave ? "iop" : "null"));
        snprintf(scaleText, sizeof(scaleText), "%dx", ffxOptions.scale ? ffxOptions.scale : 1);
        ffxCrashSetContext("Scale", scaleText);
        ffxCrashWatch("frame", &ffxFrameCount, (int)sizeof(ffxFrameCount), FFX_CRASH_WATCH_UNSIGNED);
        ffxCrashWatch("vsync", &ffxVsyncCount, (int)sizeof(ffxVsyncCount), FFX_CRASH_WATCH_UNSIGNED);
        ffxCrashWatch("event_id", (const void *)&ffxCrashEventId, (int)sizeof(ffxCrashEventId), FFX_CRASH_WATCH_SIGNED);
        ffxCrashWatch("map_id", (const void *)&ffxCrashMapId, (int)sizeof(ffxCrashMapId), FFX_CRASH_WATCH_SIGNED);
        ffxCrashWatch("battle_status", (const void *)&ffxCrashBattleStatus, (int)sizeof(ffxCrashBattleStatus), FFX_CRASH_WATCH_SIGNED);
        ffxCrashWatch("movie_mode", (const void *)&ffxCrashMovieMode, (int)sizeof(ffxCrashMovieMode), FFX_CRASH_WATCH_SIGNED);
        ffxCrashWatch("menu_mode", (const void *)&ffxCrashMenuMode, (int)sizeof(ffxCrashMenuMode), FFX_CRASH_WATCH_HEX);
        ffxCrashWatch("active_overlay", (const void *)&ffxCrashOverlayId, (int)sizeof(ffxCrashOverlayId), FFX_CRASH_WATCH_UNSIGNED);
        ffxCrashTestTrigger();
    }
    if (ffxOptions.hangSeconds > 0) {
        hostStartWatchdog(watch);
    }
    ffxLog("the memory of the PS2 begins at %p", (void *)ffxImage);
#ifdef FFX_SDL
    if (ffxOptions.window || (ffxOptions.renderer && (!strcmp(ffxOptions.renderer, ffxRendererGpu.name) ||
                                                      !strcmp(ffxOptions.renderer, ffxRendererHw.name)))) {
        sdlRun(game);
    }
#else
    if (ffxOptions.window) {
        fputs("ffx: this program was built without SDL, there is no window\n", stderr);
        return 2;
    }
#endif
    game();
    return 0;
}
